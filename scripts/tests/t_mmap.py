#!/usr/bin/env python3
"""ThreadOS smoke test: files mapped into memory.

The ELF loader and the file system we joined earlier - a program can lie
on the disk. This is the other half of the same thought: a file can be
MEMORY. The program gets an address and reads the contents like an
ordinary array, without a single read call.

We check three things, each a different way:

  1. the bytes at the address match what lies in the file,
  2. the pages arrive UNDER YOUR FINGERS - touching one byte of a
     hundred-page file is to cost one page, not a hundred,
  3. the mapping is read-only and an attempted write is to kill the
     process rather than quietly vanish.

The kernel works the block numbers out once, when the mapping is set up,
and reads them afterwards through the block layer, bypassing the TFS
code - for the same reason as with page swapping: TFS has one shared
buffer for a block, and a page fault can land in the middle of any file
operation.

Along the way we check here the other area that grows under your
fingers: the stack. A program gets four pages, and a recursion goes
considerably deeper.
"""

import os
import re
import shutil
import subprocess
import sys
import tempfile

sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
from ptest import *          # noqa: F401,F403
from ptest import check, summary, make_iso64, no64

# The mapping area: 64 GiB from 512 GiB (USER64_MMAP_BASE and _MAX in
# kernel64/elf64.h)
MMAP_BASE = 512 << 30
MMAP_SIZE = 64 << 30


def pages_from_files(text):
    """How many pages the kernel read from mapped files - the shell gives
    that in the summary after every program."""
    m = re.search(r"from files (\d+)\)", text)
    return int(m.group(1)) if m else None


def main():
    print("--- files mapped into memory ---")

    reason = no64()
    if reason:
        print("SKIPPED: " + reason)
        return 0

    d = tempfile.mkdtemp()
    iso = tempfile.mktemp(suffix=".iso")
    slog = tempfile.mktemp(suffix=".log")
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

            # --- A small file: read whole through a mapping ---
            make_it = q.command("run mkmap64 map.txt 12", "exit code",
                               timeout=60, line=True)
            check("a file with the pattern was created on the disk",
                  "[mkmap64] wrote 12288 B of the pattern" in make_it)

            read_out = q.command("run mmapfile64 map.txt", "exit code",
                               timeout=90, line=True)
            addr = re.search(r"the file at address (\d+)", read_out)
            check("the file got an address in the mapping area",
                  addr is not None and
                  MMAP_BASE <= int(addr.group(1)) < MMAP_BASE + MMAP_SIZE)
            check("every byte of the file matches the pattern",
                  "the checked bytes match, and there were 12288" in read_out)
            check("trying to write to the mapping kills the process",
                  "writing to the mapping was refused" in read_out and
                  "killed: Page Fault" in read_out)
            check("the file's content after the refused write is untouched",
                  "WRONG" not in read_out)
            check("the file was read without a single read call",
                  "without a single read" in read_out)
            check("twelve kilobytes are exactly three pages off the disk",
                  pages_from_files(read_out) == 3)

            # --- A large file, one byte touched ---
            # This is the real proof of paging on demand: a mapping
            # costs as much as was taken from it
            q.command("run mkmap64 big.txt 400", "exit code",
                        timeout=120, line=True)
            one = q.command("run mmapfile64 big.txt 1", "exit code",
                            timeout=90, line=True)
            check("mapping a big file works",
                  "I never touched the rest of the file" in one)
            check("touching one byte costs one page, "
                  "and not the whole file", pages_from_files(one) == 1)

            # ...and reading the whole of it costs as much as it has pages
            many = q.command("run mmapfile64 big.txt", "exit code",
                               timeout=120, line=True)
            check("reading the whole file pulls in every one of its pages",
                  pages_from_files(many) == 400 * 1024 // 4096)

            # A mapping does not outlive the process: the memory
            # returns to the pool
            m = re.search(r"mmapfile64\] done, exit code 0 "
                          r"\(frames (\d+) -> (\d+)", many)
            check("once the program ended the frames came back to the pool",
                  m is not None and m.group(1) == m.group(2))

            # A file that does not exist is an error, not an empty address
            missing = q.command("run mmapfile64 nosuchthing",
                               "exit code", timeout=60, line=True)
            check("a file that is not there is reported as an error",
                  "the file cannot be mapped" in missing)

            # The stack grows under your fingers too. A program gets
            # four pages, and a recursion goes far deeper - and on the
            # way back it checks whether every frame is still its own.
            # Adding pages on top of overwriting somebody else's frames
            # would look the same halfway.
            stack = q.command("run deep64", "exit code", timeout=60, line=True)
            check("the stack grows on demand: the recursion goes past "
                  "four pages", "[deep64] I went down to level 40" in stack)
            check("and every frame survived untouched",
                  "every frame whole" in stack and "WRONG" not in stack)
            # Forty frames of four kilobytes, so at least thirty-six
            # pages beyond the four it started with - counted by the
            # kernel, not by the program
            m = re.search(r"deep64\] done, exit code 0 \(frames \d+ -> "
                          r"\d+, heap pages \d+, stack (\d+)", stack)
            check("the kernel added the pages to the stack (%s)"
                  % (m.group(1) if m else "?"),
                  m is not None and int(m.group(1)) >= 36)
        finally:
            q.close()
    finally:
        shutil.rmtree(d, ignore_errors=True)
        for f in (iso, slog, disk):
            if os.path.exists(f):
                os.unlink(f)

    return summary()


if __name__ == "__main__":
    sys.exit(main())
