#!/usr/bin/env python3
"""ThreadOS smoke test: TFS4 on several cores at once, and out from
under the big kernel lock.

The file system used to keep the rest of the kernel out by turning
interrupts off around each of its calls, under the big kernel lock
every system call takes - so a sync that wrote for a second held every
core that wanted the kernel for that second. Now it has a lock of its
own (a sleeping one, kernel64/kmutex64.c), the disk has another
(kernel/blk.c), and a program's read, write and sync let go of the big
lock while the file system works. Two things follow, and both are
checked here, on a four-core machine with a SATA disk, from the outside
(user/fspar):

  two processes on two cores write a file each and make, rename and
  remove small files in one shared directory at once; each reads its
  file back whole, the disk cut off after their sync is whole by
  e2fsck, and debugfs finds both files byte for byte and exactly the
  names that were to be left
  while one process writes 24 MiB and syncs it, two more ask the
  kernel something that is not about files - one of them, at least,
  on a core the syncing one was not on - and another opens and reads a
  small file already in memory; none waits for anything like the
  whole sync - the first two not at all for it, the reader a batch of
  the sync's writes at most

And one thing the work brought to light: with a call able to sleep
for the file system's lock, the boot core is left with nothing to run
far more often, and its idle task held the big lock while it waited
for its next tick - every kernel call on the other cores waited for
that tick. Processes ask the kernel something over and over for a
second on the other cores while the boot core has nothing to do;
together they must make thousands of calls, not one a tick.

The disk's lock had a second fault, found by Mend's test: a stick's
answer is waited for with the core given to others, and the disk layer
held a spinlock with interrupts off across that wait - the next task to
want a disk spun on the one core its holder needed. On a machine with
one core, one process reads a file off a USB stick four times over
while another writes 1 MiB on the system disk and syncs it, round after
round: both must finish, the stick's bytes as the host wrote them, and
the last round on the system disk whole, read back there and by
debugfs here.

The serial log must not say a lock was taken twice by the task already
holding it.

Run on its own or through scripts/run_tests.py.
"""

import os
import re
import shutil
import subprocess
import sys
import tempfile

sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from ptest import *          # noqa: F401,F403
from ptest import (check, summary, no64, make_mbr_fat_disk, fat_put)
from t_tfs4write import e2fsck

PROMPT = "thread64>"
CORES = 4
CHUNK, CHUNKS, NAMES = 4096, 512, 64
STALL_MIB = 24
DOUBLE = "kmutex"            # the start of the line a re-entered lock prints
# Kernel calls a second off an idle boot core: tens of thousands and
# more when its idle task lets the big lock be, about a hundred (one a
# tick) when it keeps it
IDLE_RATE = 5000
STICK_CHUNKS = 128           # the stick's /BIG.DAT: 512 KiB
STICK_PASSES = 4             # as user/fspar.c reads it
DISK_CHUNKS = 256            # /stick.dat, a round of user/fspar.c's


def boot(img, slog, cpus=CORES, **more):
    q = Qemu(KERNEL, INITRD, img, append=TEXT_MODE, serial=slog, sata=True,
             cpus=cpus, ram_mib=1024, **more)
    q.wait_serial(PROMPT, timeout=90)
    # a program started from the shell is the shell's user's: as the
    # guest it may not make files in the root
    q.command("login admin", "password:", timeout=20)
    q.command("thread", "logged in as", timeout=30)
    return q


def blank(work, name):
    img = os.path.join(work, name)
    subprocess.run(["truncate", "-s", "128M", img], check=True)
    return img


def debugfs(img, request):
    return subprocess.run(["debugfs", "-R", request, img],
                          capture_output=True).stdout


def pattern(tag, chunk):
    """What user/fspar.c writes into a chunk of its file"""
    base = chunk * 13 + ord(tag)
    return bytes((i * 7 + base) & 0xFF for i in range(CHUNK))


def names_left(tag):
    """Every k makes <tag>-<k>, renamed to <tag>-r<k> when k % 4 == 3;
    every k with k % 3 == 2 removes the one made before it"""
    left = set()
    for k in range(NAMES):
        removed = k % 3 == 1 and k + 1 < NAMES
        if not removed:
            left.add("%s-%s%d" % (tag, "r" if k % 4 == 3 else "", k))
    return left


def no_double(serial, what):
    line = next((l.strip() for l in serial.splitlines() if DOUBLE in l), "")
    check("%s: no lock taken twice by its holder%s"
          % (what, " ('%s')" % line if line else ""), not line)


def race(work):
    img = blank(work, "race.img")
    slog = os.path.join(work, "race.log")
    q = boot(img, slog)
    masks = {}
    try:
        check("the blank disk becomes TFS4 at the start",
              "an empty disk formatted" in q.serial())
        out = q.command("runw fspar race", "race done", timeout=300, line=True)
        for tag in "ab":
            m = re.search(r"\[fspar\] %s: read back (\S+)[^,]*, names (\S+ ?\S*),"
                          r" cores (\d+)" % tag, out)
            masks[tag] = int(m.group(3)) if m else 0
            check("process %s reads its 2 MiB back whole and makes its "
                  "names ('%s')" % (tag, m.group(0) if m else out[-300:]),
                  m is not None and m.group(1) == "whole" and
                  m.group(2) == "all made")
        both = masks.get("a", 0) | masks.get("b", 0)
        check("they ran on more than one core (masks %s)" % masks,
              bin(both).count("1") >= 2)
        check("and both ended well, synced", "race done, both whole" in out)
        no_double(q.serial(), "race")
    finally:
        # the power cut off right after the sync
        q.close(settle=False)

    code, report = e2fsck(img, work)
    check("the disk cut off after the race: e2fsck -fn finds nothing to "
          "fix (exit %d)%s" % (code, "" if code == 0 else
                               "\n" + report[-1500:]),
          code == 0 and "? no" not in report)
    for tag in "ab":
        got = debugfs(img, "cat /race/%s.dat" % tag)
        want = b"".join(pattern(tag, c) for c in range(CHUNKS))
        first = next((i for i in range(min(len(got), len(want)))
                      if got[i] != want[i]), None)
        check("/race/%s.dat is on the disk byte for byte (%d of %d bytes%s)"
              % (tag, len(got), len(want),
                 "" if first is None else ", first wrong at %d" % first),
              got == want)
    listing = debugfs(img, "ls -l /race").decode(errors="replace")
    there = set(re.findall(r"\s([ab]-r?\d+)\s*$", listing, re.M))
    want = names_left("a") | names_left("b")
    check("the shared directory holds exactly the names left (%d of %d%s)"
          % (len(there & want), len(want),
             "" if there == want else "; missing %s, extra %s"
             % (sorted(want - there)[:5], sorted(there - want)[:5])),
          there == want)


def stall(work):
    img = blank(work, "stall.img")
    slog = os.path.join(work, "stall.log")
    q = boot(img, slog)
    try:
        out = q.command("runw fspar stall %d" % STALL_MIB, "stall done",
                        timeout=300)
        no_double(q.serial(), "stall")
        idle = q.command("runw fspar idle", "idle done", timeout=120)
    finally:
        q.close()
    i = re.search(r"off the boot core: (\d+) kernel calls in (\d+) ms, "
                  r"cores (\d+)", idle)
    check("fspar idle measured (%s)" % (i.group(0) if i else idle[-300:]),
          i is not None)
    if i:
        calls, ms, cores = int(i.group(1)), int(i.group(2)), int(i.group(3))
        rate = calls * 1000 // max(ms, 1)
        check("with the boot core idle, the calls ran on the others only "
              "(cores %d, %d ms)" % (cores, ms),
              cores != 0 and not cores & 1 and ms >= 500)
        check("and the boot core's idle task did not keep the big lock: "
              "%d calls a second (%d in %d ms), at least %d"
              % (rate, calls, ms, IDLE_RATE), rate >= IDLE_RATE)
    m = re.search(r"written in (\d+) ms, synced in (\d+) us \(sync says "
                  r"(\S+)\), cores (\d+)", out)
    k = re.search(r"kernel call: longest (\d+) us of (\d+) calls, cores (\d+)",
                  out)
    f = re.search(r"file read: longest (\d+) us of (\d+) calls, cores (\d+)",
                  out)
    check("fspar measured it all (%s)" % (out[-400:] if not (m and k and f)
                                          else "ok"),
          m is not None and k is not None and f is not None)
    if not (m and k and f):
        return
    synced, kernel, read = int(m.group(2)), int(k.group(1)), int(f.group(1))
    mine, kcores, fcores = int(m.group(4)), int(k.group(3)), int(f.group(3))
    check("the %d MiB sync says 0 and takes long enough to be seen "
          "(%d ms)" % (STALL_MIB, synced // 1000),
          m.group(3) == "0" and synced >= 50000)
    check("while the sync ran, the kernel calls ran on a core it did not "
          "(%d, %d)" % (kcores, mine), kcores & ~mine != 0)
    check("a kernel call on another core never waits for the sync: "
          "longest %d us against the sync's %d us (%s calls)"
          % (kernel, synced, k.group(2)), kernel * 4 < synced)
    check("a read of a file in memory waits a batch at most: longest "
          "%d us against the sync's %d us (%s calls, cores %d)"
          % (read, synced, f.group(2), fcores), read * 4 < synced)


def stick(work):
    img = blank(work, "system.img")
    usb = os.path.join(work, "usb.img")
    ok, start = make_mbr_fat_disk(usb, 64, fat32=False, label="FSPARSTICK")
    data = b"".join(pattern("s", c) for c in range(STICK_CHUNKS))
    check("mtools makes the stick with /BIG.DAT on it",
          ok and fat_put(usb, start, data, "/BIG.DAT"))
    slog = os.path.join(work, "stick.log")
    q = boot(img, slog, cpus=1, usbdisk=usb)
    m = None
    try:
        out = q.command("runw fspar stick", "stick done", timeout=240)
        m = re.search(r"stick: (\d+) chunks read, (\d+) wrong; disk: (\d+) "
                      r"rounds written and synced, (\d+) failed, read back "
                      r"(\S+)", out)
        check("on one core, a process reads the USB stick while another "
              "writes and syncs the system disk, and both finish (%s)"
              % (m.group(0) if m else "not over: " + out[-300:]),
              m is not None)
        if m:
            check("the stick's file was read %d times over, every chunk as "
                  "the host wrote it (%s chunks, %s wrong)"
                  % (STICK_PASSES, m.group(1), m.group(2)),
                  int(m.group(1)) == STICK_PASSES * STICK_CHUNKS and
                  m.group(2) == "0")
            check("the system disk's file was written and synced in %s "
                  "rounds, none failed, the last read back whole"
                  % m.group(3),
                  int(m.group(3)) >= 2 and m.group(4) == "0" and
                  m.group(5) == "whole")
        no_double(q.serial(), "stick")
    finally:
        q.close()
    if not m:
        return
    last = int(m.group(3)) - 1
    got = debugfs(img, "cat /stick.dat")
    want = b"".join(pattern("d", c + last) for c in range(DISK_CHUNKS))
    check("and debugfs finds the last round's /stick.dat byte for byte "
          "(%d of %d bytes)" % (len(got), len(want)), got == want)


def main():
    if no64():
        return summary()
    print("--- TFS4 on several cores, its lock and the big one ---")
    work = tempfile.mkdtemp(prefix="tfs4cores-")
    try:
        race(work)
        stall(work)
        stick(work)
    finally:
        shutil.rmtree(work, ignore_errors=True)
    return summary()


if __name__ == "__main__":
    sys.exit(main())
