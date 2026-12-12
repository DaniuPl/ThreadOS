#!/usr/bin/env python3
"""A system on TFS3 keeps reading and writing its own disk.

TFS3 reached the disk through blk_read and blk_write, which mean
"whichever disk the block layer is pointed at", and never wrote down
the disk it was mounted from. The installer points the block layer at
the disk it installs onto and leaves it there. So after an install
alongside another system on disk 2, a system still on TFS3 (one whose
move to TFS4 could not start, or one 'format3' made) read its files
from disk 2 and wrote new ones there: into the GPT's entry array and
into the files the installer had just put on the EFI partition. Its own
disk got nothing. A mapped file read the wrong disk the same way.

Here the live system turns its disk into TFS3, writes a file and maps
another, installs alongside onto a second disk, and then reads, writes
and maps again. Afterwards the host reads both disks: the new file on
the first, and the second as the installer left it.
"""

import os
import shutil
import subprocess
import sys
import tempfile

sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
from ptest import *          # noqa: F401,F403
from ptest import (check, summary, no64, mtools_ok, make_gpt_disk,
                   fat_format, fat_get, gpt_read, neighbours_intact,
                   TfsImage)

OVMF_CODE = "/usr/share/OVMF/OVMF_CODE_4M.fd"
OVMF_VARS = "/usr/share/OVMF/OVMF_VARS_4M.fd"
ROOT = os.path.dirname(os.path.dirname(os.path.dirname(
    os.path.abspath(__file__))))
BUILD = os.path.dirname(os.path.abspath(KERNEL64))
LOADER = os.path.join(BUILD, "BOOTX64.EFI")

BEFORE = "BEFORE-MARK-123"
AFTER = "AFTER-MARK-456"
MAPPED_OK = "the checked bytes match"


def blob(path):
    with open(path, "rb") as fh:
        return fh.read()


def make_stick(esp):
    os.makedirs(os.path.join(esp, "EFI", "BOOT"))
    shutil.copy(LOADER, os.path.join(esp, "EFI", "BOOT", "BOOTX64.EFI"))
    shutil.copy(KERNEL64, os.path.join(esp, "threados64.bin"))
    shutil.copy(INITRD64, os.path.join(esp, "initrd64.img"))
    # The shell with no desktop in front of it: this group types there
    with open(os.path.join(esp, "cmdline.txt"), "w") as fh:
        fh.write("live\n")


def cat(q, name):
    """What 'cat name' prints, to the prompt after it"""
    return q.to_prompt("cat " + name, "cat " + name, timeout=30)


def mapped(q):
    return q.command("run mmapfile64 map.txt", "exit code", timeout=90,
                     line=True)


def run(work):
    esp = os.path.join(work, "stick")
    make_stick(esp)
    first = os.path.join(work, "first.img")
    second = os.path.join(work, "second.img")
    with open(first, "wb") as fh:
        fh.truncate(200 << 20)
    make_gpt_disk(second, 400, 100)
    check("the second disk's EFI partition gets a FAT32",
          fat_format(second, 2048, 100 * 2048, fat32=True, label="ESP"))
    with open(second, "rb") as fh:
        table = fh.read(2048 * 512)      # the table and the gap after it
    nvram = os.path.join(work, "vars.fd")
    shutil.copy(OVMF_VARS, nvram)

    q = Qemu(KERNEL, INITRD, esp=esp, disk=first, disk2=second, sata=True,
             serial=os.path.join(work, "serial.log"),
             qemu="qemu-system-x86_64", uefi=(OVMF_CODE, nvram))
    try:
        q.wait_serial("thread64>", timeout=180)
        q.sudo("format3", "Type YES", timeout=40)
        out = q.command("YES", "TFS3 now", timeout=240, line=True)
        check("'format3' leaves the first disk on TFS3",
              "the whole disk is a ThreadOS TFS3 now" in out)

        q.command("write before.txt " + BEFORE, "written", timeout=30)
        check("a file written there reads back", BEFORE in cat(q, "before.txt"))
        q.command("run mkmap64 map.txt 12", "exit code", timeout=90,
                  line=True)
        check("and a mapped file holds its bytes (before the install)",
              MAPPED_OK in mapped(q))

        out = q.sudo("install text 2", "Type YES", timeout=90)
        check("the installer offers to go alongside on disk 2",
              "Disk 2 of" in out and "EFI partition: number 1" in out)
        seen = len(q.serial())
        q.type_line("YES")
        out = q.wait_after(seen, ["Done", "I cannot write",
                                  "nothing was written"], 600, line=True)
        check("and installs", "Done" in out)

        # The block layer is left pointing at disk 2 by now
        check("after the install the file written before reads back",
              BEFORE in cat(q, "before.txt"))
        q.command("write after.txt " + AFTER, "written", timeout=30)
        out = mapped(q)
        check("and the mapped file still holds its bytes",
              MAPPED_OK in out and "WRONG" not in out)
    finally:
        q.close()

    # From outside: the first disk got the file, the second was not
    # written outside the files the installer put there
    try:
        img = TfsImage(first, 0)
        got = img.read("/after.txt")
        before = img.read("/before.txt")
    except ValueError:
        got = before = None
    # 'write' ends what it writes with a newline
    check("the file written after the install is on the first disk",
          got == (AFTER + "\n").encode())
    check("and the one written before is still there",
          before == (BEFORE + "\n").encode())
    with open(second, "rb") as fh:
        now = fh.read(2048 * 512)
    changed = [i // 512 for i in range(0, len(table), 512)
               if table[i:i + 512] != now[i:i + 512]]
    check("the second disk's table was not written (sectors %s)" % changed[:8],
          not changed)
    ok, parts, why = gpt_read(second)
    check("and holds together for a firmware%s" % ("" if ok else ": " + why),
          ok and len(parts) == 3)
    for name, want in [("/EFI/ThreadOS/initrd64.img", blob(INITRD64)),
                       ("/EFI/ThreadOS/threados64.bin", blob(KERNEL64))]:
        check("%s on the second disk is what was installed" % name,
              fat_get(second, 2048, name) == want)
    check("the Windows partition is untouched",
          neighbours_intact(second, 400, which=(1,)))


def main():
    print()
    print("--- a system on TFS3 and the disk it installs onto ---")
    reason = no64()
    if reason:
        print("SKIPPED: " + reason)
        return summary()
    if not mtools_ok():
        print("SKIPPED: no mtools")
        return summary()
    if not os.path.exists(LOADER):
        subprocess.run(["make", "BUILD=" + BUILD, "efi"], cwd=ROOT,
                       stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    if not os.path.exists(LOADER):
        print("SKIPPED: no build/BOOTX64.EFI (apt install clang lld)")
        return summary()
    if not os.path.exists(OVMF_CODE) or not os.path.exists(OVMF_VARS):
        print("SKIPPED: no OVMF firmware")
        return summary()
    work = tempfile.mkdtemp()
    try:
        run(work)
    finally:
        shutil.rmtree(work, ignore_errors=True)
    return summary()


if __name__ == "__main__":
    sys.exit(main())
