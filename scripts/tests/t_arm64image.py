#!/usr/bin/env python3
"""ThreadOS smoke test: the ARM64 kernel as a Linux Image, run where it
is put.

A phone's bootloader does not load ELF files. It takes a Linux arm64
Image - the kernel's bytes with a 64-byte header saying how much memory
it needs and that it may go at any 2 MiB boundary - puts it where it
has room, and jumps to its first word with the device tree's address in
x0. `make kernelarm64` makes threados-arm64.img next to the ELF file
for that: the same kernel, position-independent, which moves the
addresses kept in its data by however far it was put from where it was
linked (boot.S).

  the header: `file` (libmagic) calls it a Linux kernel ARM64 boot
  executable Image; its code0 branches past the header; the size it
  gives is the ELF file's, .bss and all, and no less than the file

  moved up: QEMU's loader puts the Image 126 MiB above where it was
  linked and starts it there with nothing in x0, the device tree at
  the start of RAM as for an ELF file - the kernel says where it is,
  wakes all four cores through PSCI (their entry is an address it
  worked out), runs its threads on them, and does not keep the memory
  below it for itself

  moved down, as Linux: QEMU given the Image with its text_offset made
  0x80000 starts it the way a bootloader starts Linux, 1.5 MiB below
  where it was linked, the tree in x0 with a command line in it - and
  a program from the initrd runs at EL0 and ends with its code

Without the moving, the Image put anywhere but where it was linked
said nonsense on its first lines (entered at EL0, a CPU with no name)
and stopped.
"""

import os
import re
import shutil
import struct
import subprocess
import sys
import tempfile

sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
from ptest import *          # noqa: F401,F403
from ptest import (check, summary, noarm64, arm64_boot, ARM64_IMAGE,
                   ARM64_INITRD, ARM64_READY)

IMAGE = ARM64_IMAGE[:-len(".elf")] + ".img"
LINKED = 0x40200000
MAGIC = 0x644D5241               # "ARM\x64"


def elf_span(path):
    """The ELF file's loaded memory: (lowest address, end with .bss,
    end of what the file holds)"""
    data = open(path, "rb").read()
    phoff, = struct.unpack_from("<Q", data, 0x20)
    phentsize, phnum = struct.unpack_from("<HH", data, 0x36)
    low, end, filled = None, 0, 0
    for i in range(phnum):
        p_type, _, _, vaddr, _, filesz, memsz, _ = struct.unpack_from(
            "<IIQQQQQQ", data, phoff + i * phentsize)
        if p_type != 1:                 # PT_LOAD
            continue
        low = vaddr if low is None else min(low, vaddr)
        end = max(end, vaddr + memsz)
        if filesz:
            filled = max(filled, vaddr + filesz)
    return low, end, filled


def header():
    body = open(IMAGE, "rb").read()
    (code0, code1, text_offset, image_size, flags, _, _, _, magic,
     _) = struct.unpack_from("<IIQQQQQQII", body, 0)
    low, end, filled = elf_span(ARM64_IMAGE)
    what = subprocess.run(["file", "-b", IMAGE], capture_output=True,
                          text=True).stdout.strip()
    check(f"libmagic calls it what a bootloader wants ({what!r})",
          what.startswith("Linux kernel ARM64 boot executable Image, "
                          "little-endian, 4K pages"))
    # B: 0b000101 and a signed 26-bit count of words
    jump = (code0 & 0x3FFFFFF) * 4 if code0 >> 26 == 0b000101 else None
    check(f"its first word branches past the 64-byte header (to {jump})",
          jump is not None and 64 <= jump < len(body))
    check(f"magic {magic:#x}, text_offset {text_offset:#x}, flags "
          f"{flags:#x}: little-endian, 4 KiB pages, anywhere in RAM",
          magic == MAGIC and text_offset == 0 and flags == 0xA)
    check(f"the size it asks for is the ELF file's with its .bss "
          f"({image_size:#x}; ELF {end - low:#x}), the file no larger "
          f"({len(body):#x}) and every byte the ELF loads in it "
          f"({filled - low:#x})",
          low == LINKED and image_size == end - low and
          len(body) <= image_size and len(body) == filled - low)
    return body


def line(said, start):
    for l in said.splitlines():
        if l.startswith(start):
            return l
    return None


def moved_up():
    at = 0x48000000
    said = arm64_boot(mib=256, cores=4, timeout=60, load=[
        "-device", f"loader,file={IMAGE},addr={at:#x},cpu-num=0,"
        "force-raw=on"])
    where = line(said, "Kernel:")
    check(f"put 126 MiB above where it was linked, it says so ({where})",
          where == f"Kernel: at {at:#x}, linked at {LINKED:#x}")
    tree = line(said, "Device tree:")
    check(f"with nothing in x0 it reads the tree at the start of RAM "
          f"({tree})", tree is not None and
          tree.endswith("at 0x40000000 (found at the start of RAM)"))
    cores = line(said, "Cores online:")
    ran = line(said, "Threads ran on cores:")
    check(f"it wakes the other three cores and its threads run on all "
          f"four ({cores}; {ran})",
          cores == "Cores online: 4 (started through PSCI, hvc)" and
          ran == "Threads ran on cores: 0 1 2 3")
    pages = re.search(r"Pages: (\d+) free of (\d+), (\d+) under",
                      said)
    check(f"the 128 MiB below it are memory to hand out, not held back "
          f"({pages.group(0) if pages else None})",
          pages is not None and int(pages.group(3)) < 2048)
    check("and it gets to the end", ARM64_READY in said)
    if ARM64_READY not in said:
        print(said[-1500:])


def moved_down(work):
    # The Image as a Linux of before 5.8 would have it: QEMU puts such
    # a kernel at RAM's start plus text_offset, which is below where
    # this one was linked
    body = bytearray(open(IMAGE, "rb").read())
    struct.pack_into("<Q", body, 8, 0x80000)
    image = os.path.join(work, "low.img")
    open(image, "wb").write(body)
    said = arm64_boot(mib=512, cores=2, timeout=90, initrd=ARM64_INITRD,
                      append="run=hello,one,two", load=["-kernel", image])
    where = line(said, "Kernel:")
    check(f"started as Linux, 1.5 MiB below where it was linked ({where})",
          where == f"Kernel: at 0x40080000, linked at {LINKED:#x}")
    tree = line(said, "Device tree:")
    cmd = line(said, "Command line:")
    check(f"the tree from x0, with the command line in it ({tree}; {cmd})",
          tree is not None and tree.endswith("(found at x0)") and
          cmd == "Command line: run=hello,one,two")
    hello = line(said, "hello from EL0")
    end = line(said, "[proc] hello (pid")
    check(f"a program from the initrd runs at EL0 and ends with its code "
          f"({hello}; {end})",
          hello == "hello from EL0, pid 1, args hello one two" and
          end == "[proc] hello (pid 1) ended with code 7" and
          ARM64_READY in said)
    if ARM64_READY not in said:
        print(said[-1500:])


def main():
    print("--- the ARM64 kernel as a Linux Image, run where it is put ---")
    why = noarm64()
    if why:
        print("SKIPPED: " + why)
        return summary()
    if not os.path.exists(IMAGE) or not os.path.exists(ARM64_INITRD):
        print("SKIPPED: no threados-arm64.img (make kernelarm64)")
        return summary()
    if not shutil.which("file"):
        print("SKIPPED: no file(1) to hold the header against")
        return summary()
    work = tempfile.mkdtemp()
    try:
        header()
        moved_up()
        moved_down(work)
    finally:
        shutil.rmtree(work, ignore_errors=True)
    return summary()


if __name__ == "__main__":
    sys.exit(main())
