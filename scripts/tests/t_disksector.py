#!/usr/bin/env python3
"""The shell's 'disk' write test takes nothing from the disk it tests.

'disk' writes a pattern into the disk's last sector and reads it back:
the one way to know that writes reach the disk, rather than only that
the controller introduced itself. A disk with no table was thought to
have nothing there. But a blank disk becomes TFS4 from sector 0 at the
first start, and on a disk a whole number of its blocks long the last
sector is the tail of its last data block. Once a file owns that block,
'disk' replaced the file's last 512 bytes with the pattern. Nothing reported it: e2fsck cannot see changed data. So the
file's bytes themselves are compared here, as the system reads them in
the same start and as Linux reads them afterwards.

The second disk has a GPT whose main header is damaged. With no header
to read, the table looked like no table, and 'disk' wrote over the
copy at the end of the disk, the one thing that can mend the damaged
header.
"""

import hashlib
import os
import re
import subprocess
import sys
import tempfile

sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
from ptest import *          # noqa: F401,F403
from ptest import (check, summary, no64, e2fsprogs_missing, Ext2Image,
                   make_gpt_disk)

PATTERN = bytes((i + 7) & 0xFF for i in range(512))


def dumpe2fs(img):
    out = subprocess.run(["dumpe2fs", "-h", img], capture_output=True,
                         text=True).stdout
    blocks = re.search(r"Block count:\s+(\d+)", out)
    free = re.search(r"Free blocks:\s+(\d+)", out)
    return (int(blocks.group(1)) if blocks else None,
            int(free.group(1)) if free else None)


def indirect(n):
    """The blocks ext2 adds to hold a file of n data blocks: the single
    indirect block past 12, and past 12 + 1024 the double one with one
    more block for every 1024 after"""
    m = 1 if n > 12 else 0
    if n > 12 + 1024:
        m += 1 + (n - 12 - 1024 + 1023) // 1024
    return m


def guest_sha(q):
    """/fill.bin's SHA-256 as the system reads it, through its own
    file system and block cache"""
    out = q.command("run fswalk /", "END dirs=", timeout=120, line=True)
    m = re.search(r"F \d+ ([0-9a-f]{64}) /fill\.bin", out)
    return m.group(1) if m else None


def last_sector(img):
    with open(img, "rb") as fh:
        fh.seek(0, 2)
        fh.seek(fh.tell() - 512)
        return fh.read(512)


def full_disk(work):
    img = os.path.join(work, "full.img")
    with open(img, "wb") as fh:
        fh.truncate(DISK_SIZE)
    sectors = DISK_SIZE // 512

    q = Qemu(KERNEL, INITRD, img, sata=True, append=TEXT_MODE,
             serial=os.path.join(work, "boot1.log"))
    try:
        q.wait_serial("thread64>", timeout=120)
        check("a blank disk becomes TFS4 from sector 0",
              "an empty disk formatted" in q.serial())
    finally:
        q.close()

    # What makes the main check mean something: no table, so 'disk'
    # takes its write path, and a file system reaching the last sector
    with open(img, "rb") as fh:
        first = fh.read(512)
    check("sector 0 has no table on it (no 0x55AA)",
          first[510:512] != b"\x55\xaa")
    blocks, free = dumpe2fs(img)
    check("the file system's blocks cover the disk to its last sector "
          "(%s blocks of 4 KiB, %d sectors)" % (blocks, sectors),
          blocks is not None and blocks * 8 == sectors)
    if blocks is None or free is None:
        return

    # A file over every free block: first-fit gives it the last one too
    n = free
    while n + indirect(n) > free:
        n -= 1
    data = bytes(((i * 131) + (i >> 12)) & 0xFF for i in range(n * 4096))
    src = os.path.join(work, "fill.src")
    with open(src, "wb") as fh:
        fh.write(data)
    e = Ext2Image(img)
    e.debugfs("write %s fill.bin" % src, write=True)
    owner, _ = e.debugfs("icheck %d" % (blocks - 1))
    ino, _ = e.debugfs("stat fill.bin")
    m = re.search(r"Inode:\s+(\d+)", ino)
    check("the disk's last block belongs to the file",
          m is not None and
          re.search(r"^%d\s+%s\s*$" % (blocks - 1, m.group(1)), owner,
                    re.M) is not None)
    check("and the disk has no free block left", dumpe2fs(img)[1] == 0)
    want = hashlib.sha256(data).hexdigest()

    q = Qemu(KERNEL, INITRD, img, sata=True, append=TEXT_MODE,
             serial=os.path.join(work, "boot2.log"))
    try:
        q.wait_serial("thread64>", timeout=120)
        check("the system reads the file as it was written",
              guest_sha(q) == want)
        out = q.sudo("disk", "disk: sector", line=True)
        m = re.search(r"disk: sector (\d+) written and read back, "
                      r"differences (\d+)", out)
        # Still a real write test: on the last sector, and the pattern
        # came back
        check("'disk' still writes the last sector and reads it back "
              "(%s)" % (", ".join(m.groups()) if m else out[-200:]),
              m is not None and int(m.group(1)) == sectors - 1 and
              m.group(2) == "0")
        check("after 'disk' the system still reads the file as it was",
              guest_sha(q) == want)
    finally:
        q.close()

    after = Ext2Image(img).read("/fill.bin")
    check("Linux reads the file as it was written",
          after is not None and hashlib.sha256(after).hexdigest() == want)
    tail = last_sector(img)
    check("the disk's last sector holds the file's last 512 bytes, not "
          "the pattern", tail == data[-512:] and tail != PATTERN)


def damaged_gpt(work):
    img = os.path.join(work, "gpt.img")
    make_gpt_disk(img, mib=400)
    with open(img, "r+b") as fh:
        fh.seek(512)
        fh.write(b"\0" * 512)          # the main header gone
    before = last_sector(img)
    check("the copy of the header at the end is there before",
          before[:8] == b"EFI PART")

    q = Qemu(KERNEL, INITRD, img, sata=True, append=TEXT_MODE,
             serial=os.path.join(work, "boot3.log"))
    try:
        q.wait_serial("thread64>", timeout=120)
        seen = len(q.serial())
        q.sudo("disk", "Disk: ", line=True)
        out = q.wait_after(seen, ["I only read it", "written and read back"],
                           30, line=True)
        # Read only because of the boot signature: no table can be read
        check("'disk' on a disk whose GPT header is damaged only reads",
              "the boot signature" in out and "I only read it" in out and
              "written and read back" not in out)
    finally:
        q.close()
    check("and the copy of the header at the end is untouched",
          last_sector(img) == before)


def main():
    reason = no64()
    if reason:
        print("SKIPPED: " + reason)
        return summary()
    missing = e2fsprogs_missing()
    if missing:
        check("%s (e2fsprogs) is installed - the test needs it" % missing,
              False)
        return summary()
    work = tempfile.mkdtemp()
    try:
        full_disk(work)
        damaged_gpt(work)
    finally:
        for name in os.listdir(work):
            os.unlink(os.path.join(work, name))
        os.rmdir(work)
    return summary()


if __name__ == "__main__":
    sys.exit(main())
