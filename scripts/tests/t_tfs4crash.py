#!/usr/bin/env python3
"""ThreadOS smoke test: TFS4's journal - the machine switched off at any
moment, and nothing on the disk is in the middle of anything.

A program (libc/tests/fscrash) changes files without a pause: writes
them anew and renames them over the old, appends to a log, cuts a file
in the middle of a block and fills it up again, renames a directory to
and fro, makes files and removes them - and says now and then up to
which step everything was synced. A dozen times, at a moment of the
seeded random generator's choosing, QEMU is killed under it. Then:

  Linux's e2fsck replays the journal on a copy of the disk; it finds
  nothing to fix after that - not a block leaked, not a count wrong,
  which is what a disk without a journal is always left with
  the next start of ThreadOS replays it as well, and says so; after a
  'sync' e2fsck finds nothing to fix on that disk either
  on both, read by debugfs: every file renamed over is one step's, whole;
  the log ends at a step and has all of them in order; the file cut and
  filled is the beginning of its pattern (never the old length with
  zeros in it); the directory has exactly one of its two names, its file
  in it; and nothing that was synced is missing

At the end the power button: the journal is empty and the disk says it
needs no replay. And a disk made before there were journals gets one at
its first mount, its files as they were - one of 1.5 TiB as well, whose
counts alone are more than a small cache could hold for a transaction;
one too small for a journal is used without.

The orders in which a disk may have done what it was given - the caches
of real disks reorder, a killed QEMU does not - are gone through by
scripts/fuzz_parsers.py, on the same code.

Run on its own or through scripts/run_tests.py.
"""

import os
import random
import re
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
from t_tfs4sync import debugfs_cat, format_disk

PROMPT = "thread64>"
KILLS = 12
CUT = 10000
REPLAYED = re.compile(r"TFS4: not unmounted cleanly; (\d+) transaction\(s\) "
                      r"of its journal replayed \((\d+) blocks\)")


def pattern(n, size):
    """fscrash's bytes of step n"""
    return bytes(33 + (n * 31 + i + i // 251) % 90 for i in range(size))


def step_file(n):
    """What step n writes into its f<n % 5>"""
    size = 500 + ((n * 2654435761 & 0xFFFFFFFF) >> 16) % 30000
    return b"%08d %08d\n" % (n, size) + pattern(n, size)[18:]


def dump(img, work, name):
    """/crash as debugfs copies it out: path -> bytes, None a directory"""
    out = os.path.join(work, name)
    shutil.rmtree(out, ignore_errors=True)
    os.makedirs(out)
    subprocess.run(["debugfs", "-R", "rdump /crash " + out, img],
                   capture_output=True)
    got = {}
    for top, dirs, names in os.walk(out):
        for d in dirs:
            got[os.path.relpath(os.path.join(top, d), out)] = None
        for n in names:
            with open(os.path.join(top, n), "rb") as f:
                got[os.path.relpath(os.path.join(top, n), out)] = f.read()
    shutil.rmtree(out, ignore_errors=True)
    return got


def torn(got, first, safe):
    """What in /crash is not as some step left it, or older than what was
    synced: 'first' is this run's first step, 'safe' the last one said
    to be on the disk (0: none was)"""
    bad = []
    if not safe and not got:
        return bad                       # killed before anything was
    for k in range(5):
        data = got.get("crash/f%d" % k)
        due = max([n for n in range(max(first, safe - 4), safe + 1)
                   if n % 5 == k], default=0) if safe else 0
        if data is None:
            if due:
                bad.append("f%d, synced at step %d, is not there" % (k, due))
            continue
        head = re.match(rb"(\d{8}) (\d{8})\n", data)
        n = int(head.group(1)) if head else -1
        if n < 0 or n % 5 != k or data != step_file(n):
            bad.append("f%d (%d bytes, %r...) is no step's file"
                       % (k, len(data), data[:24]))
        elif n < due:
            bad.append("f%d is step %d's, though %d's was synced"
                       % (k, n, due))
    log = got.get("crash/log")
    steps = [int(x) for x in (log or b"").split()] \
        if re.fullmatch(rb"(\d{8}\n)*", log or b"") else None
    if steps is None:
        bad.append("the log does not hold together (%d bytes, ends %r)"
                   % (len(log), log[-30:]))
    else:
        # one step after another, with a gap only where a run began
        gaps = [(a, b) for a, b in zip(steps, steps[1:])
                if b != a + 1 and b % 100000 != 1]
        if gaps:
            bad.append("the log goes from step %d to %d" % gaps[0])
        if safe and (not steps or steps[-1] < safe):
            bad.append("the log ends at step %s, though %d was synced"
                       % (steps[-1] if steps else "-", safe))
    cut = got.get("crash/cut")
    if cut is None:
        if safe:
            bad.append("cut is not there")
    elif cut != pattern(0, CUT)[:len(cut)] or (cut and len(cut) < 1000):
        at = next((i for i, (a, b) in enumerate(zip(cut, pattern(0, CUT)))
                   if a != b), len(cut))
        bad.append("cut (%d bytes) is not its pattern from byte %d on"
                   % (len(cut), at))
    dirs = [d for d in ("d0", "d1") if "crash/" + d in got]
    if safe and len(dirs) != 1:
        bad.append("the directory renamed to and fro is there as %s" % dirs)
    if safe and dirs and got.get("crash/%s/in" % dirs[0]) != pattern(1, 5000):
        bad.append("the file in it is not what it was")
    for k in range(3):
        data = got.get("crash/r%d" % k)
        if data and not any(data == pattern(n, 9000)[:len(data)]
                            for n in range(90)):   # it repeats after 90
            bad.append("r%d (%d bytes) is nobody's" % (k, len(data)))
    return bad


def say_torn(what, got, first, safe):
    bad = torn(got, first, safe)
    check("%s: every file is whole, and all that was synced is there%s"
          % (what, "".join("\n    " + b for b in bad)), not bad)


def judged(img, work, what):
    code, report = e2fsck(img, work)
    check("%s: e2fsck -fn finds nothing to fix (exit %d)%s"
          % (what, code, "" if code == 0 and "? no" not in report
             else "\n" + report[-1500:]),
          code == 0 and "? no" not in report)


def feature(img, word, base=0):
    """One of the superblock's three words of features"""
    with open(img, "rb") as f:
        f.seek(base + 1024 + word)
        return struct.unpack("<I", f.read(4))[0]


def has_journal(img):
    return bool(feature(img, 92) & 4)


def needs_replay(img):
    return bool(feature(img, 96) & 4)


def boot(img, slog, **kw):
    q = Qemu(KERNEL, INITRD, img, append=TEXT_MODE, serial=slog, sata=True,
             **kw)
    q.wait_serial(PROMPT, timeout=90)
    return q


def switched_off(work):
    img = os.path.join(work, "disk.img")
    linux = os.path.join(work, "linux.img")
    ours = os.path.join(work, "ours.img")
    slog = os.path.join(work, "serial.log")
    rng = random.Random(20261228)
    subprocess.run(["truncate", "-s", "96M", img], check=True)
    q = boot(img, slog)
    first, safe, replays, synced = 1, 0, 0, 0
    try:
        check("'format' makes the disk TFS4", format_disk(q))
        check("with a journal, and the kernel says so",
              "TFS4: a journal made, of 1024 blocks" in q.serial())
        for kill in range(1, KILLS + 1):
            start = len(q.serial())
            q.type_line("run fscrash %d" % first)
            check("kill %d: fscrash writes from step %d on" % (kill, first),
                  q.wait_serial("[fscrash] from step %d" % first, timeout=60))
            time.sleep(rng.uniform(0.2, 6.0))
            q.close(settle=False)
            said = q.serial()[start:]
            safe = max([int(x) for x in re.findall(
                r"\[fscrash\] safe (\d+)\n", said)] or [0])
            synced += bool(safe)
            check("it had come to no error (synced up to step %d)" % safe,
                  "[fscrash] FAIL" not in said)

            shutil.copy(img, linux)
            run = subprocess.run(["e2fsck", "-y", "-E", "journal_only",
                                  linux], capture_output=True, text=True)
            check("e2fsck takes the journal ('%s')" % next(
                (l for l in run.stdout.splitlines() if "journal" in l), "-"),
                  "recovering journal" in run.stdout)
            judged(linux, work, "replayed by e2fsck")
            say_torn("replayed by e2fsck", dump(linux, work, "l"), first,
                     safe)

            slog = os.path.join(work, "serial%d.log" % kill)
            q = boot(img, slog)
            m = REPLAYED.search(q.serial())
            replays += bool(m)
            check("the next start replays it ('%s')" % (
                m.group(0) if m else "nothing said"),
                  bool(m) or "TFS4:" in q.serial())
            q.command("sync", PROMPT, timeout=60)
            shutil.copy(img, ours)
            judged(ours, work, "replayed by ThreadOS")
            say_torn("replayed by ThreadOS", dump(ours, work, "o"), first,
                     safe)
            check("that disk is marked in use", needs_replay(ours))
            first += 100000
        check("a journal with something in it was found at most of the "
              "starts (%d of %d), and %d of the runs had synced"
              % (replays, KILLS, synced),
              replays >= KILLS * 2 // 3 and synced >= KILLS // 3)
        check("the power button: the disk written back", q.settle())
        check("and the machine off", q.wait_exit(20))
    finally:
        q.close(settle=False)
    judged(img, work, "the disk after the power button")
    check("it needs no replay", has_journal(img) and not needs_replay(img))


def older(work):
    """A disk from before there were journals, 128 MiB: mke2fs without
    has_journal is what TFS4's own format wrote until now, byte for byte
    where it matters. And one of 32 MiB, too small for a journal."""
    tree = os.path.join(work, "tree")
    os.makedirs(os.path.join(tree, "sub"))
    with open(os.path.join(tree, "sub", "old.txt"), "wb") as f:
        f.write(pattern(7, 300000))
    for mib, journal in ((128, True), (32, False), (1536 * 1024, True)):
        img = os.path.join(work, "old%d.img" % mib)
        subprocess.run(["truncate", "-s", "%dM" % mib, img], check=True)
        subprocess.run(["mke2fs", "-q", "-F", "-t", "ext2", "-b", "4096",
                        "-O", "none,filetype,sparse_super,large_file", "-L",
                        "ThreadOS", "-d", tree] +
                       # few inodes: their tables are the size of the test
                       (["-i", "16777216"] if mib > 1024 else []) + [img],
                       check=True)
        # anybody makes files in the root, as TFS4's own format has it
        subprocess.run(["debugfs", "-w", "-R",
                        "set_inode_field <2> mode 041777", img],
                       capture_output=True, check=True)
        check("%d MiB, made without a journal" % mib, not has_journal(img))
        q = boot(img, os.path.join(work, "old%d.log" % mib))
        try:
            check("the first mount %s" % (
                "makes it one" if journal else "leaves it without"),
                  ("TFS4: a journal made" in q.serial()) == journal)
            q.command("write /new.txt written-after", PROMPT)
            out = q.command("sync", PROMPT, timeout=60)
            check("what is written %s" % (
                "goes through it" if journal else "goes without"),
                  "sync: on the disk" in out and
                  bool(re.search(r"journal: [1-9]\d* transactions", out))
                  == journal)
            check("switched off", q.settle() and q.wait_exit(20))
        finally:
            q.close(settle=False)
        judged(img, work, "%d MiB" % mib)
        check("its superblock %s" % ("has the journal" if journal
                                     else "still has none"),
              has_journal(img) == journal)
        check("the files on it are what they were, and the new one is there",
              debugfs_cat(img, "/sub/old.txt") == pattern(7, 300000) and
              debugfs_cat(img, "/new.txt").strip() == b"written-after")


def main():
    print("--- TFS4's journal: switched off at any moment ---")
    reason = no64()
    if reason:
        print("SKIPPED: " + reason)
        return summary()
    for tool in ("e2fsck", "debugfs", "mke2fs"):
        if not shutil.which(tool):
            check("%s (e2fsprogs) is installed - the test needs it" % tool,
                  False)
            return summary()
    work = tempfile.mkdtemp()
    try:
        switched_off(work)
        older(work)
    finally:
        shutil.rmtree(work, ignore_errors=True)
    return summary()


if __name__ == "__main__":
    sys.exit(main())
