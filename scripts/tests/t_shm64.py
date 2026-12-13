#!/usr/bin/env python3
"""ThreadOS smoke test: shared memory in the 64-bit kernel.

Until now every process saw only its own memory and that was intended -
that is the point of separate address spaces. Shared memory is an
exception made deliberately: the same physical frames enter several
spaces at once, because both processes asked for the same key.

Each sees them at ITS OWN address - a virtual address is a matter of the
space, not of the memory - and that is exactly what we check first,
because if the addresses had to match, this would be no sharing at all
but a coincidence.

The road goes both ways: the writer writes a pattern, the reader reads
it and writes back into the same place, and the writer sees the answer.
The writer forks the reader off, and both roads have to go through the
region after the fork too: the writer writes one more word after it,
and only then does the answer come back. The region was once mapped as
the program's own memory, so the writer's first write after the fork
gave it a copy of its own, and neither word got across.

A region lives until the system stops, whoever mapped it. Mapped as the
program's own, its frames went back to the pool with the first process
to end, and the next program got them as its own memory; so a program
here takes every free frame there is and writes over each, and the
region still has to hold what the writer wrote.

A region is as long as the first call for its key made it, and a call
for more of it than that is refused: mapped anyway, the pages past the
region are frames the program does not own - the kernel's, or another
program's. So is a size whose bytes do not fit 32 bits: four gigabytes
and a page were once one page to the region and a million to the
mapping. A region asked for properly after those refusals must have
every page, the same at a second address.
"""

import os
import re
import shutil
import subprocess
import sys
import tempfile

sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
from ptest import *          # noqa: F401,F403
from ptest import check, summary, make_iso64, no64, _kernel_define

# The mapping area: 64 GiB from 512 GiB (USER64_MMAP_BASE and _MAX in
# kernel64/elf64.h)
MMAP_BASE = 512 << 30
MMAP_SIZE = 64 << 30

# The region 'shmread64 sizes' makes, and keeps after it ends
SIZED_PAGES = _kernel_define("user64/shmread64.c", "SIZED_PAGES")


def main():
    print("--- shared memory (the 64-bit kernel) ---")

    reason = no64()
    if reason:
        print("SKIPPED: " + reason)
        return 0

    d = tempfile.mkdtemp()
    iso = tempfile.mktemp(suffix=".iso")
    slog = tempfile.mktemp(suffix=".log")
    try:
        check("the disc with the 64-bit kernel builds", make_iso64(d, iso))
        if not os.path.exists(iso):
            return summary()

        q = Qemu(KERNEL, INITRD, cdrom=iso, serial=slog,
                 qemu="qemu-system-x86_64")
        try:
            q.wait_serial("thread64>", timeout=60)
            out = q.command("run shmwrite64", "done, exit code",
                              timeout=40, line=True)
            print(out)

            check("the writer got a region of shared memory",
                  "[shmwrite64] I wrote 12345" in out)
            check("the reader - a separate process - sees the same value",
                  "[shmread64] value=12345" in out)
            check("the reader confirms it is the same memory",
                  "two processes, one memory" in out)
            check("the writer wrote one more word after its fork",
                  "[shmwrite64] after the fork I wrote 12347" in out)
            check("the reader sees the word written after the fork",
                  "[shmread64] after the fork=12347" in out)
            check("the reader's answer comes back to the writer the same way",
                  "the reader answered through the same memory" in out)
            check("both processes finished with no error",
                  "done, exit code 0" in out and "WRONG" not in out)

            # The region lies in the mapping area (64 GiB from 512 GiB,
            # USER64_MMAP_BASE in kernel64/elf64.h), not in the heap or
            # on the stack - and that can be seen from the address
            addresses = re.findall(r"the region at address (\d+)", out)
            check("both processes got an address from the mapping area",
                  len(addresses) == 2 and
                  all(MMAP_BASE <= int(a) < MMAP_BASE + MMAP_SIZE
                      for a in addresses))
            # The writer mapped a region on the side earlier, so it sees
            # the shared one higher up than the reader does. The same
            # bytes at two different addresses - that is the point.
            check("each sees the same memory at ITS OWN address",
                  len(addresses) == 2 and addresses[0] != addresses[1])

            # Every process that mapped the region has ended. A program
            # asking for more than the machine has takes every free
            # frame, writes to each and is stopped when there is none
            # left (there is no swap file here); a frame of the region's
            # that had gone back to the pool went to it as well
            hog = q.command("run swaptest64 200", "done, exit code",
                            timeout=120)
            check("a program took every free frame there was and was "
                  "stopped for it",
                  "[swaptest64] writing 200 MiB" in hog
                  and "pages came back whole" not in hog)
            print(hog)
            again = q.command("run shmread64", "done, exit code", timeout=40)
            print(again)
            check("the region still holds what the writer wrote before",
                  "[shmread64] value=12345" in again)
            out = q.command("run shmwrite64", "done, exit code", timeout=40,
                            line=True)
            print(out)
            check("and both roads still go through it",
                  "[shmread64] after the fork=12347" in out
                  and "the reader answered through the same memory" in out
                  and "done, exit code 0" in out and "WRONG" not in out)

            sz = q.command("run shmread64 sizes", "done, exit code",
                           timeout=60, line=True)
            print(sz)
            check("64 pages of key 42's one: the call is refused",
                  "[shmread64] 64 pages of key 42's one: refused" in sz)
            check("4 GiB and a page - one page in 32 bits of bytes: "
                  "the call is refused",
                  "[shmread64] 4 GiB and a page: refused" in sz)
            whole = re.search(r"pages of 64 seen at a second address: (\d+)",
                              sz)
            check("asked for 64 pages afterwards, the key is a region of "
                  "64, every one the same at a second address",
                  whole is not None and int(whole.group(1)) == 64)
            shorter = re.search(r"pages of 32 seen through a shorter "
                                r"mapping: (\d+)", sz)
            check("a mapping of its first 32 pages sees those 32",
                  shorter is not None and int(shorter.group(1)) == 32)
            check("65 pages of its 64: the call is refused",
                  "[shmread64] 65 pages of key 4242's 64: refused" in sz)
            # Regions stay, mappings go: after the program the frames in
            # use are those before and the new region's. A mapping that
            # had pages past its region gave back owners it never took
            frames = re.search(r"\[shmread64\] done, exit code \d+ "
                               r"\(frames (\d+) -> (\d+)", sz)
            check("afterwards the frames in use are those before and the "
                  "new region's %d" % SIZED_PAGES,
                  frames is not None and
                  int(frames.group(2)) - int(frames.group(1)) == SIZED_PAGES)
            check("the program ends well",
                  "done, exit code 0" in sz and "WRONG" not in sz)
        finally:
            q.close()
    finally:
        shutil.rmtree(d, ignore_errors=True)
        for f in (iso, slog):
            if os.path.exists(f):
                os.unlink(f)

    return summary()


if __name__ == "__main__":
    sys.exit(main())
