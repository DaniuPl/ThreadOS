#!/usr/bin/env python3
"""ThreadOS test: memory handed out while a file is being mapped.

sys_mmap_file asks the file system for the disk block under every block
of the file before it returns, and the file system's lock may be held by
another thread's read: the mapping thread sleeps there, and the other
threads of its process go on with their own system calls. The kernel
used to take the mapping's address before those questions and set it
aside only after them, so an anonymous sys_mmap from another thread in
the meantime got the same address - the file's range and that thread's
pages were one range - and the file's end, written over the counter
last, sent the next address back inside what the other thread had.

user64/mapfilerace64.c maps a 4 MiB file three times while one thread
writes and syncs over and over - a sync holds the file system's lock
while the disk writes - and another takes pages with sys_mmap.

Run on its own or through scripts/run_tests.py.
"""

import os
import re
import shutil
import sys
import tempfile

sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
from ptest import *          # noqa: F401,F403
from ptest import check, summary, make_iso64, no64

# A round shows something only where the mapping waited for the file
# system's lock while the taker called: runs until 20 such calls came
ATTEMPTS = 5
ENOUGH = 20


def main():
    print("--- memory handed out while a file is being mapped ---")

    reason = no64()
    if reason:
        print("SKIPPED: " + reason)
        return summary()

    d = tempfile.mkdtemp()
    iso = tempfile.mktemp(suffix=".iso")
    slog = tempfile.mktemp(suffix=".log")
    disk = tempfile.mktemp(suffix=".img")
    with open(disk, "wb") as fh:
        fh.truncate(64 * 1024 * 1024)
    try:
        check("the disc with the 64-bit kernel builds", make_iso64(d, iso))
        if not os.path.exists(iso):
            return summary()

        q = Qemu(KERNEL, INITRD, cdrom=iso, serial=slog, disk=disk,
                 sata=True, cpus=4, qemu="qemu-system-x86_64")
        try:
            q.wait_serial("thread64>", timeout=90)
            q.wait_serial("TFS ready", timeout=30)
            made = q.command("run mkmap64 big.txt 4096", "exit code",
                             timeout=300, line=True)
            check("a 4 MiB file of the pattern",
                  "[mkmap64] wrote 4194304 B of the pattern" in made)

            results = []
            for attempt in range(ATTEMPTS):
                seen = len(q.serial())
                # runw: the threads may use any core
                q.type_line("runw mapfilerace64 big.txt")
                out = q.wait_after(seen, "[mapfilerace64] mapped", 300,
                                   line=True)
                q.wait_after(seen, "process 'mapfilerace64' has ended", 60)
                m = re.search(r"mapped (\d+) times, (\d+) B; while it "
                              r"mapped, the taker got (\d+) pages; inside "
                              r"the file's range (\d+); the next address "
                              r"fell back (\d+) times; pages unlike the "
                              r"file (\d+)", out)
                if not m:
                    print("the program said: " + out[-600:])
                    results.append(None)
                    break
                results.append(tuple(int(x) for x in m.groups()))
                if sum(r[2] for r in results) >= ENOUGH:
                    break
        finally:
            q.close()

        got = [r for r in results if r]
        check("the program mapped the file three times a run (%s)"
              % [(r[0], r[1]) for r in got],
              bool(got) and all(r[0] == 3 and r[1] == 4194304 for r in got))
        during = sum(r[2] for r in got)
        check("another thread was handed pages while the mapping was being "
              "made (%d, in %d run(s); at least %d)"
              % (during, len(got), ENOUGH), during >= ENOUGH)
        check("none of the other thread's pages inside the file's range (%d)"
              % sum(r[3] for r in got),
              bool(got) and sum(r[3] for r in got) == 0)
        check("and the next address handed out never fell back among "
              "addresses already given (%d)" % sum(r[4] for r in got),
              bool(got) and sum(r[4] for r in got) == 0)
        check("the mapping shows the file on every page (%d unlike it)"
              % sum(r[5] for r in got),
              bool(got) and sum(r[5] for r in got) == 0)
    finally:
        shutil.rmtree(d, ignore_errors=True)
        for f in (iso, slog, disk):
            if os.path.exists(f):
                os.unlink(f)

    return summary()


if __name__ == "__main__":
    sys.exit(main())
