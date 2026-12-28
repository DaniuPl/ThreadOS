#!/usr/bin/env python3
"""ThreadOS smoke test: TFS4's block cache - written back, in order, and
on the disk when asked.

TFS4 used to write every block through to the disk as it changed; now
kernel/bcache.c keeps them and writes them back later, in an order that
leaves the disk one e2fsck finds whole wherever the power goes (the
orders themselves are proved by scripts/fuzz_parsers.py, which stops a
run after every write). What only a whole machine shows is checked
here, the disk counted by QEMU (query-blockstats) and read by Linux's
e2fsck and debugfs on the host - all of it twice, on a disk of 64 MiB,
which has a journal (t_tfs4crash is about that), and on one of 32, too
small for it, which is kept whole by the order of its writes alone:

  3000 appends of 14 bytes (libc/tests/fssync) reach a SATA disk as a
  few dozen writes, not thousands; fsync sends the disk a FLUSH CACHE
  and says 0, for a file and for a directory (programs sync one after
  a rename); fsync of a descriptor closed or never opened is EBADF
  the shell's 'sync' sends a flush too, and the disk cut off right
  after it (QEMU killed) holds everything, whole by e2fsck - and
  marked as in use, as it was when the power went
  the next start says so and puts the free counts, made wrong on the
  host, right again - out of the journal, or, without one, from the
  bitmaps; a file written and left alone
  reaches the disk within seconds, no sync asked; the power button
  writes everything back, marks the volume clean and switches off, and
  the start after that has nothing to recount
  an NVMe disk gets its Flush command at 'sync' as well

Mappings of files filled from the cache and stored back into it by
msync are t_mmap's and t_mmapwrite's, which run on TFS4 too.

Run on its own or through scripts/run_tests.py.
"""

import os
import shutil
import struct
import subprocess
import sys
import tempfile
import time

sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from ptest import *          # noqa: F401,F403
from ptest import check, summary, no64
from t_tfs4write import e2fsck

PROMPT = "thread64>"
APPENDS = 3000
NOTE = "the-note-written-before-the-power-went"
IDLE = "written-and-left-alone"
UNCLEAN = "TFS4: not unmounted cleanly"


def stats(q, dev):
    """QEMU's counters for the drive with id 'dev'"""
    for d in q.cmd({"execute": "query-blockstats"})["return"]:
        if d.get("device") == dev:
            return d["stats"]
    return {}


def debugfs_cat(img, path):
    run = subprocess.run(["debugfs", "-R", "cat " + path, img],
                         capture_output=True)
    return run.stdout


def clean_flag(img):
    """The superblock's s_state: bit 0 set when the volume was left
    clean (it is the whole disk: 'format' on a blank one)"""
    with open(img, "rb") as f:
        f.seek(1024 + 58)
        return struct.unpack("<H", f.read(2))[0] & 1


def miscount(img):
    """The free counts in the superblock and group 0's descriptor made
    wrong, as a power cut between a bitmap and its counts leaves them"""
    with open(img, "r+b") as f:
        f.seek(1024)
        sb = bytearray(f.read(1024))
        bs = 1024 << struct.unpack_from("<I", sb, 24)[0]
        first = struct.unpack_from("<I", sb, 20)[0]
        for off, by in ((12, 7), (16, 3)):
            v = struct.unpack_from("<I", sb, off)[0]
            struct.pack_into("<I", sb, off, v - by)
        f.seek(1024)
        f.write(sb)
        gdt = (first + 1) * bs
        f.seek(gdt)
        gd = bytearray(f.read(32))
        for off, by in ((12, 7), (14, 3)):
            v = struct.unpack_from("<H", gd, off)[0]
            struct.pack_into("<H", gd, off, v - by)
        f.seek(gdt)
        f.write(gd)


def fsck_clean(img, work, what):
    code, report = e2fsck(img, work)
    check("%s: e2fsck -fn finds nothing to fix (exit %d)%s"
          % (what, code, "" if code == 0 and "? no" not in report
             else "\n" + report[-1500:]),
          code == 0 and "? no" not in report)


def boot(img, slog, **kw):
    q = Qemu(KERNEL, INITRD, img, append=TEXT_MODE, serial=slog, **kw)
    q.wait_serial(PROMPT, timeout=90)
    return q


def format_disk(q):
    q.command("sudo format", "password:", timeout=20)
    q.command("thread", "Type YES", timeout=20)
    out = q.command("YES", PROMPT, timeout=120)
    return "TFS4: formatted" in out and "is a ThreadOS TFS4 now" in out


def in_use(img, journal):
    """Whether the superblock says the volume was not put away: with a
    journal, that there may be something in it (needs_recovery), else
    that it is not clean"""
    with open(img, "rb") as f:
        f.seek(1024 + 96)
        recover = struct.unpack("<I", f.read(4))[0] & 4
    return bool(recover) if journal else clean_flag(img) == 0


def written_back(work, journal):
    """Part one: the cache, fsync and sync on a SATA disk, then the
    power cut off"""
    mib = 64 if journal else 32
    print("  - a disk of %d MiB, %s a journal"
          % (mib, "with" if journal else "without"))
    img = os.path.join(work, "sata%d.img" % mib)
    slog = os.path.join(work, "a%d.log" % mib)
    subprocess.run(["truncate", "-s", "%dM" % mib, img], check=True)
    q = boot(img, slog, sata=True)
    try:
        check("'format' makes the SATA disk TFS4", format_disk(q))
        check("which %s a journal" % ("gets" if journal
                                      else "is too small for"),
              ("TFS4: a journal made" in q.serial()) == journal)
        before = stats(q, "sata0")
        out = q.command("run fssync append /log.txt %d" % APPENDS,
                        "exit code", timeout=120)
        after = stats(q, "sata0")
        writes = after.get("wr_operations", 0) - before.get(
            "wr_operations", 0)
        flushes = after.get("flush_operations", 0) - before.get(
            "flush_operations", 0)
        check("fssync appends %d records one write() each ('%s')"
              % (APPENDS, next((l.strip() for l in out.splitlines()
                                if "records appended" in l), out[-300:])),
              "ok: every record appended" in out)
        # 42 kB is eleven 4 KiB blocks; the inode, its bitmaps and the
        # group's counts a few more - writing through, every append
        # would be a write of its data block and of its inode
        check("they reach the disk as %d writes, not one or two for each "
              "of the %d appends" % (writes, APPENDS),
              0 < writes < APPENDS // 20)
        check("fsync says 0 (%s)" % next(
            (l.strip() for l in out.splitlines() if "fsync:" in l), "-"),
              "ok: fsync says the file is on the disk" in out)
        check("and has the disk flush its cache (%d FLUSH CACHE)" % flushes,
              flushes >= 1)

        out = q.command("run fssync badfd /log.txt", "exit code",
                        timeout=60)
        for want in ("fsync of an open directory: 0",
                     "fsync and fdatasync of an open file: 0",
                     "fsync of a file closed: EBADF",
                     "fsync of a directory closed: EBADF",
                     "fdatasync of one never opened: EBADF",
                     "sync returns"):
            check("fssync: " + want, "ok: " + want in out)

        q.command("write /note.txt " + NOTE, PROMPT)
        before = stats(q, "sata0")
        out = q.command("sync", PROMPT, timeout=30)
        after = stats(q, "sata0")
        said = next((l.strip() for l in out.splitlines()
                     if l.strip().startswith("sync:")), "")
        check("the shell's sync says the disk is up to date ('%s')" % said,
              said.startswith("sync: on the disk; the cache holds"))
        check("and sends the disk a flush (%d)" % (
            after.get("flush_operations", 0) -
            before.get("flush_operations", 0)),
              after.get("flush_operations", 0) >
              before.get("flush_operations", 0))
    finally:
        # the power cut off: nothing written back on the way out
        q.close(settle=False)

    fsck_clean(img, work, "the disk cut off after sync")
    got = debugfs_cat(img, "/note.txt")
    check("the note written before the sync is there (%r)" % got[:60],
          got.strip() == NOTE.encode())
    log = debugfs_cat(img, "/log.txt")
    want = b"".join(b"record %06d\n" % i for i in range(APPENDS))
    check("the appended file is there, record by record (%d bytes of %d)"
          % (len(log), len(want)), log == want)
    check("and the volume is marked in use, as the power found it",
          in_use(img, journal))
    return img


def started_again(img, work, journal):
    """Part two: the start after the cut, the flusher, the power
    button"""
    miscount(img)
    code, report = e2fsck(img, work)
    check("the free counts made wrong on the host: e2fsck says so",
          "Free blocks count wrong" in report and
          "Free inodes count wrong" in report)
    slog = os.path.join(work, "b%d.log" % journal)
    q = boot(img, slog, sata=True)
    try:
        said = q.serial()
        line = next((l.strip() for l in said.splitlines()
                     if UNCLEAN in l), "")
        check("the start sees it was not unmounted cleanly and %s ('%s')"
              % ("replays the journal" if journal else
                 "takes the counts from the bitmaps", line),
              ("of its journal replayed" if journal else
               "free counts taken from the bitmaps") in line)
        out = q.command("cat /note.txt", PROMPT)
        check("the note reads back", NOTE in out)

        q.command("write /idle.txt " + IDLE, PROMPT)
        # nothing asked of it: the flusher writes back a second after
        # the last change. QEMU's raw file is read as it is now.
        got, deadline = b"", time.time() + 30
        while time.time() < deadline and got.strip() != IDLE.encode():
            time.sleep(0.5)
            got = debugfs_cat(img, "/idle.txt")
        check("a file written and left alone is on the disk within "
              "seconds, no sync asked (%r)" % got[:40],
              got.strip() == IDLE.encode())

        start = len(q.serial())
        settled = q.settle()
        check("the power button: the disk written back ('%s')"
              % q.SETTLED, settled)
        check("and with no desktop to ask, the machine switched off",
              q.wait_exit(20) and
              "no desktop to ask: switching off" in q.serial()[start:])
    finally:
        q.close(settle=False)
    fsck_clean(img, work, "the disk after the power button")
    check("the volume is marked clean",
          clean_flag(img) == 1 and not in_use(img, journal))
    check("and the file left alone is there",
          debugfs_cat(img, "/idle.txt").strip() == IDLE.encode())

    slog = os.path.join(work, "c%d.log" % journal)
    q = boot(img, slog, sata=True)
    try:
        check("the start after a clean stop has nothing to put right",
              "TFS4:" in q.serial() and UNCLEAN not in q.serial())
    finally:
        q.close()


def nvme(work):
    """Part three: the same flush through NVMe's Flush command. QEMU's
    NVMe controller does not count flushes in its statistics; its trace
    event for one does (pci_nvme_flush_ns, into a log of its own)."""
    img = os.path.join(work, "nvme.img")
    slog = os.path.join(work, "d.log")
    trace = os.path.join(work, "nvme-trace.log")
    subprocess.run(["truncate", "-s", "64M", img], check=True)

    def flushes():
        if not os.path.exists(trace):
            return 0
        with open(trace, errors="replace") as f:
            return f.read().count("pci_nvme_flush_ns")
    q = boot(img, slog, nvme=True,
             devices=["-trace", "pci_nvme_flush_ns", "-D", trace])
    try:
        check("'format' makes the NVMe disk TFS4", format_disk(q))
        q.command("write /nvme.txt on-an-nvme-disk", PROMPT)
        before = flushes()
        out = q.command("sync", PROMPT, timeout=30)
        after = flushes()
        check("sync on NVMe: the disk up to date and flushed (%d Flush "
              "commands)" % (after - before),
              "sync: on the disk" in out and after > before)
    finally:
        q.close(settle=False)
    check("and the file is on it",
          debugfs_cat(img, "/nvme.txt").strip() == b"on-an-nvme-disk")


def main():
    print("--- TFS4's block cache: written back, in order, on the disk ---")
    reason = no64()
    if reason:
        print("SKIPPED: " + reason)
        return summary()
    for tool in ("e2fsck", "debugfs"):
        if not shutil.which(tool):
            check("%s (e2fsprogs) is installed - the test needs it" % tool,
                  False)
            return summary()
    work = tempfile.mkdtemp()
    try:
        for journal in (True, False):
            img = written_back(work, journal)
            started_again(img, work, journal)
        nvme(work)
    finally:
        shutil.rmtree(work, ignore_errors=True)
    return summary()


if __name__ == "__main__":
    sys.exit(main())
