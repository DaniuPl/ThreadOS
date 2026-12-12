#!/usr/bin/env python3
"""ThreadOS smoke test: writing through a file mapped into memory.

Mappings were one-way so far: a file could be read like memory, but not
written. Now the road goes both ways - the program changes bytes at an
address and they land in the file on disk.

Along the way we check four things that are easy to get wrong:

  1. We flush ONLY what changed. The program reads the whole file and
     writes over two pages - and two pages are to go back to the disk.
     Which ones is said by the processor: it sets the "dirty" bit itself
     on a write. A second sys_msync in a row is to flush zero.
  2. The changes can be seen with an ORDINARY read, and after a machine
     restart on the disk too - not only in the memory that held them.
  3. The program does not have to ask: what it did not manage to flush
     itself is flushed by the kernel when the process ends.
  4. A writable mapping after a fork is SHARED, not copied on write. Both
     processes write into one file, so a private copy in the child would
     mean its writes never go beyond its own memory.
  5. A write another thread makes while msync is sending the page back
     reaches the file. msync used to copy the page first and clear its
     dirty bit after: a write that came after the copy left the page
     looking clean, and it never reached the disk.

Run on its own or through scripts/run_tests.py, which starts all the
groups in parallel.
"""

import os
import re
import shutil
import sys
import tempfile

sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
from ptest import *          # noqa: F401,F403
from ptest import check, summary, make_iso64, no64, Ext2Image


def race(iso):
    """Two cores: one thread calls msync, another writes the page once
    while it runs (user64/msyncrace64.c)"""
    slog = tempfile.mktemp(suffix=".log")
    disk = tempfile.mktemp(suffix=".img")
    with open(disk, "wb") as fh:
        fh.truncate(DISK_SIZE)
    try:
        q = Qemu(KERNEL, INITRD, cdrom=iso, serial=slog, disk=disk,
                 sata=True, cpus=2, qemu="qemu-system-x86_64")
        try:
            q.wait_serial("thread64>", timeout=90)
            q.wait_serial("TFS ready", timeout=30)
            made = q.command("run mkmap64 race.txt 4", "exit code",
                             timeout=60, line=True)
            check("a one-page file to race on",
                  "[mkmap64] wrote 4096 B of the pattern" in made)
            # runw: its threads may run on any core, and it does not wait
            seen = len(q.serial())
            q.type_line("runw msyncrace64 race.txt")
            out = q.wait_after(seen, "[msyncrace64] the mapping holds", 600,
                               line=True)
            q.wait_after(seen, "process 'msyncrace64' has ended", 60)
        finally:
            q.close()

        m = re.search(r"rounds (\d+), written during msync (\d+), "
                      r"after its copy (\d+) \(from another core (\d+)\), "
                      r"lost (\d+)", out)
        held = re.search(r"the mapping holds 0x([0-9a-f]{16})", out)
        rounds, during, late, apart, lost = \
            (int(x) for x in m.groups()) if m else (0, 0, 0, 0, -1)
        # A write before the copy goes out with it whatever the order;
        # only one that comes after the copy, while msync is still in the
        # kernel, can be lost - without those, from a core of their own,
        # the check below says nothing
        check("writes from another core landed after msync had copied the "
              "page (%d of %d rounds, %d during msync, at least 20)"
              % (apart, rounds, during), apart >= 20)
        check("none of them was lost (%d lost)" % lost, lost == 0)
        # The disk read by Linux, after the kernel sent back what the
        # process left: the last write, not the one msync saw
        data = Ext2Image(disk).read("/race.txt")
        want = int(held.group(1), 16) if held else None
        got = int.from_bytes(data[:8], "little") if data else None
        check("the file on the disk holds what the mapping held (%s, %s)"
              % (hex(got) if got is not None else None,
                 hex(want) if want is not None else None),
              want is not None and got == want)
    finally:
        for f in (slog, disk):
            if os.path.exists(f):
                os.unlink(f)


def main():
    print("--- writing through a mapping ---")

    reason = no64()
    if reason:
        print("SKIPPED: " + reason)
    else:
        d = tempfile.mkdtemp()
        iso = tempfile.mktemp(suffix=".iso")
        slog = tempfile.mktemp(suffix=".log")
        slog2 = tempfile.mktemp(suffix=".log")
        disk = tempfile.mktemp(suffix=".img")
        with open(disk, "wb") as fh:
            fh.truncate(DISK_SIZE)
        try:
            check("the disc with the 64-bit kernel builds", make_iso64(d, iso))
            if not os.path.exists(iso):
                return summary()

            q = Qemu(KERNEL, INITRD, cdrom=iso, serial=slog, disk=disk,
                     sata=True, qemu="qemu-system-x86_64")
            try:
                q.wait_serial("thread64>", timeout=90)
                q.wait_serial("TFS ready", timeout=30)

                make_it = q.command("run mkmap64 written.txt 12", "exit code",
                                   timeout=60, line=True)
                check("a file with the pattern was created on the disk",
                      "[mkmap64] wrote 12288 B of the pattern" in make_it)

                write_it = q.command("run mmapzap64 written.txt write",
                                   "exit code", timeout=90, line=True)
                check("the whole file can be read through the mapping "
                      "for writing",
                      "the old pattern was read, bytes 12288" in write_it)
                check("only the pages written to are sent back",
                      "pages sent back: 2" in write_it)
                check("a page that was sent back stops being dirty",
                      "the second msync sent back: 0" in write_it)
                check("sending it to the disk does not touch the content in memory",
                      "writing through memory is done" in write_it and "WRONG" not in write_it)

                probe = q.command("run mmapzap64 written.txt check",
                                  "exit code", timeout=90, line=True)
                check("an ordinary read sees what the memory wrote",
                      "an ordinary read sees what" in probe and "WRONG" not in probe)

                # Without an explicit msync - the kernel flushes it at
                # the end of the process
                q.command("run mkmap64 nosync.txt 12", "exit code",
                            timeout=60, line=True)
                without = q.command("run mmapzap64 nosync.txt nosync",
                                  "exit code", timeout=60, line=True)
                check("a program may end without asking for a flush",
                      "ending with no msync" in without)
                probe2 = q.command("run mmapzap64 nosync.txt check2",
                                   "exit code", timeout=60, line=True)
                check("the kernel sends dirty pages back as the process ends",
                      "reached the disk as the process ended" in probe2)

                # After a fork the mapping is shared, not copied
                q.command("run mkmap64 shared.txt 12", "exit code",
                            timeout=60, line=True)
                visible = q.command("run mmapzap64 shared.txt shared",
                                    "exit code", timeout=60, line=True)
                check("the parent sees the child's write - the mapping is shared",
                      "the mapping is shared" in visible and "WRONG" not in visible)
            finally:
                q.close()

            # The strongest proof: THE SAME disk image, a new kernel,
            # new memory. If the changes sat only in the process's
            # pages, there would be no trace of them here.
            q2 = Qemu(KERNEL, INITRD, cdrom=iso, serial=slog2, disk=disk,
                      sata=True, qemu="qemu-system-x86_64")
            try:
                boot = q2.wait_serial_line("+ TFS", timeout=90)
                check("a second boot on the same disk (with no formatting)",
                      "+ TFS ready" in boot and "formatted" not in boot)
                q2.wait_serial("thread64>", timeout=40)

                after = q2.command("run mmapzap64 written.txt check",
                                   "exit code", timeout=90, line=True)
                check("the writes through memory survived the machine "
                      "restarting",
                      "an ordinary read sees what" in after
                      and "WRONG" not in after)
                po2 = q2.command("run mmapzap64 nosync.txt check2",
                                 "exit code", timeout=60, line=True)
                check("the bytes sent back as the process ended survived "
                      "the restart too",
                      "reached the disk as the process ended" in po2)
            finally:
                q2.close()

            race(iso)
        finally:
            shutil.rmtree(d, ignore_errors=True)
            for f in (iso, slog, slog2, disk):
                if os.path.exists(f):
                    os.unlink(f)

    return summary()


if __name__ == "__main__":
    sys.exit(main())
