#!/usr/bin/env python3
"""A system on TFS3 keeps reading and writing its own disk, and the
installer leaves the machine on it.

TFS3 reached the disk through blk_read and blk_write, which mean
"whichever disk the block layer is pointed at", and never wrote down
the disk it was mounted from. The installer points the block layer at
the disk it installs onto - it used to leave it there, and it still
does for each of its steps. A step writing to a USB stick waits for the
stick with the kernel let go, and a program's file calls run
meanwhile: a system still on TFS3 (one whose move to TFS4 could not
start, or one 'format3' made) read its files from the stick then and
wrote new ones there - into the GPT's entry array and into the files
the installer was putting on the EFI partition. Its own disk got
nothing. A mapped file read the wrong disk the same way.

The installer must not leave the block layer on the stick after it
either: everything that means "the disk in use" would take the stick
for the system's own - 'disks' marked it in use, and 'format' offered
to erase the disk ThreadOS had just been put beside.

And the plan it carries out is the one the person confirmed: looking
is open to any program, and a look by another one while the installer
waits for its YES used to become the plan the installer then carried
out - here, the whole of the system's own disk.

Here the live system turns its disk into TFS3, writes a file and maps
another; a program looks at the whole of that disk while the shell's
installer waits, and the confirmed install must write nothing. Then it
installs alongside onto the stick with a program writing a file of the
first disk over and over, and reads, writes and maps again.
Afterwards the host reads both disks: the new files on the first, and
the stick as the installer left it.

A look in the middle of a step was the same thing from the other side.
A step gives the kernel up each time it waits for the stick, and a look
by any program then made the plan anew, unmounted the volume the step
was writing to, and took the stick - the disk the block layer pointed
at just then - for "the disk in use", to go back to: the machine stayed
on the stick. Looks and steps (and every other user of the one FAT
volume) now take turns. In a second boot a program installs onto a
fresh stick a step at a time while a child of it looks at a disk that
is not there, over and over, from inside the initrd's step: that step
has to finish, the initrd on the stick has to be whole, and the first
disk has to be the one in use afterwards.
"""

import os
import re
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

# Big enough for the whole-disk way, which another program asks about
FIRST_MIB = 320
# How long instlook waits before it looks: the shell's installer has
# put its question by then
LOOK_MS = 8000
# fsdrip's rounds, through the install and past it
DRIP_ROUNDS = 1500
DRIP_MS = 20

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


def usb_disk_number(listing):
    """The stick's number in 'disks': booting through UEFI off a disk of
    QEMU's own puts that disk on the list too"""
    m = re.search(r"disk (\d+): USB", listing)
    return int(m.group(1)) if m else 0


def race(work):
    """A look from inside a step waits for the step"""
    esp = os.path.join(work, "racestick")
    make_stick(esp)
    first = os.path.join(work, "racefirst.img")
    second = os.path.join(work, "racesecond.img")
    with open(first, "wb") as fh:
        fh.truncate(64 << 20)
    make_gpt_disk(second, 400, 100)
    check("the second stick's EFI partition gets a FAT32",
          fat_format(second, 2048, 100 * 2048, fat32=True, label="ESP"))
    nvram = os.path.join(work, "racevars.fd")
    shutil.copy(OVMF_VARS, nvram)
    slog = os.path.join(work, "race.log")
    q = Qemu(KERNEL, INITRD, esp=esp, disk=first, usbdisk=second, sata=True,
             serial=slog, qemu="qemu-system-x86_64", uefi=(OVMF_CODE, nvram))
    try:
        q.wait_serial("thread64>", timeout=180)
        stick = usb_disk_number(q.to_prompt("disks", "disk 1: ", timeout=30))
        check("the stick is on the list of disks (disk %d)" % stick,
              stick > 0)
        out = q.command("runw instlook race %d thread" % stick,
                        "looks while the steps ran", timeout=900, line=True)
        m = re.search(r"instlook: step answers((?: -?\d+)*); (\d+) looks", out)
        answers = [int(a) for a in m.group(1).split()] if m else []
        looks = int(m.group(2)) if m else 0
        check("a program installs onto the stick a step at a time while "
              "its child looks at another disk from inside the initrd's "
              "step: every step up to the initrd's finishes (answers %s, "
              "%d looks)" % (answers, looks),
              len(answers) > 3 and answers[:4] == [0, 0, 0, 0] and looks > 0)
        out = q.to_prompt("disks", "disk 1: ", timeout=30)
        inuse = re.findall(r"disk (\d+): [^\n]*<- in use", out)
        check("and afterwards the first disk is the one in use, not the "
              "stick (in use: %s)" % inuse, inuse == ["1"])
        line = next((l.strip() for l in q.serial().splitlines()
                     if "kmutex" in l), "")
        check("no lock was taken twice by its holder%s"
              % (" ('%s')" % line if line else ""), not line)
    finally:
        q.close()
    check("the initrd on the stick is whole: the step was not cut short",
          fat_get(second, 2048, "/EFI/ThreadOS/initrd64.img") ==
          blob(INITRD64))


def run(work):
    esp = os.path.join(work, "stick")
    make_stick(esp)
    first = os.path.join(work, "first.img")
    second = os.path.join(work, "second.img")
    with open(first, "wb") as fh:
        fh.truncate(FIRST_MIB << 20)
    make_gpt_disk(second, 400, 100)
    check("the stick's EFI partition gets a FAT32",
          fat_format(second, 2048, 100 * 2048, fat32=True, label="ESP"))
    with open(second, "rb") as fh:
        table = fh.read(2048 * 512)      # the table and the gap after it
    nvram = os.path.join(work, "vars.fd")
    shutil.copy(OVMF_VARS, nvram)

    # The disk installed onto is a USB stick: a step that writes to it
    # waits for the stick with the kernel let go, and a program writing
    # files meanwhile runs while the machine is pointed at the stick
    q = Qemu(KERNEL, INITRD, esp=esp, disk=first, usbdisk=second, sata=True,
             serial=os.path.join(work, "serial.log"),
             qemu="qemu-system-x86_64", uefi=(OVMF_CODE, nvram))
    drip = None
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
        stick = usb_disk_number(q.to_prompt("disks", "disk 1: ", timeout=30))
        check("the stick is on the list of disks (disk %d)" % stick,
              stick > 0)

        # Another program asks the installer about the whole of the
        # first disk while the shell's installer waits for its YES. The
        # look is anybody's to make; the install the person then
        # confirms must not become that one.
        since = len(q.serial())
        q.to_prompt("runw instlook whole 1 %d" % LOOK_MS, "runw instlook",
                    timeout=20)
        out = q.sudo("install text %d" % stick, "Type YES", timeout=90)
        check("the installer offers to go alongside on the stick",
              ("Disk %d of" % stick) in out
              and "EFI partition: number 1" in out)
        out = q.wait_after(since, "instlook: looked", LOOK_MS // 1000 + 60,
                           line=True)
        offered = out.find("Type YES")
        looked = out.find("instlook: looked")
        check("meanwhile a program looks at the whole of the first disk, "
              "and the look could go ahead (%s)"
              % out[looked:].split("\n")[0].strip(),
              0 <= offered < looked and
              "whole of disk 1, answer 1" in out[looked:])
        seen = len(q.serial())
        q.type_line("YES")
        out = q.wait_after(seen, ["Done", "I cannot write",
                                  "nothing was written"], 600, line=True)
        check("the confirmed install does not carry out the other "
              "program's plan: it stops before writing anything",
              "I cannot write" in out and " - done" not in out
              and "Done" not in out)
        check("and the first disk's files are still there",
              BEFORE in cat(q, "before.txt"))

        # Now the install itself, with a program writing and reading a
        # file of the first disk all through it
        since = len(q.serial())
        q.to_prompt("runw fsdrip %d %d" % (DRIP_ROUNDS, DRIP_MS),
                    "runw fsdrip", timeout=20)
        out = q.sudo("install text %d" % stick, "Type YES", timeout=90)
        seen = len(q.serial())
        q.type_line("YES")
        out = q.wait_after(seen, ["Done", "I cannot write",
                                  "nothing was written"], 900, line=True)
        check("and installs", "Done" in out)
        out = q.wait_after(since, "fsdrip done", 600, line=True)
        drip = re.search(r"fsdrip: (\d+) rounds, (\d+) read back wrong",
                         out)
        started = out.find("fsdrip: started")
        installing = out.find("Type YES")
        check("a program wrote a file of the first disk over and over "
              "through the install, and read every round back as written "
              "(%s)" % (drip.group(0) if drip else "not over"),
              drip is not None and drip.group(1) == str(DRIP_ROUNDS)
              and drip.group(2) == "0" and 0 <= started < installing)

        # The install is over and the machine runs from the first disk
        # still: 'disks' says so, and 'format', which erases the disk in
        # use, is about the first one - not the disk installed onto. No
        # FAT is left mounted on the stick either.
        out = q.to_prompt("disks", "disk 1: ", timeout=30)
        inuse = re.findall(r"disk (\d+): [^\n]*<- in use", out)
        check("after the install 'disks' has the first disk in use, the "
              "one the system runs from (in use: %s)" % inuse,
              inuse == ["1"])
        out = q.sudo("format", "Type YES", timeout=40)
        size = re.search(r"Disk: [^\n]*?, (\d+) MiB", out)
        check("and 'format' is about the first disk, of %d MiB, not the "
              "one installed onto (%s MiB)"
              % (FIRST_MIB, size.group(1) if size else "?"),
              size is not None and size.group(1) == str(FIRST_MIB))
        out = q.command("no", "format:", timeout=20, line=True)
        check("which it leaves alone when told no",
              "nothing was erased" in out)
        out = q.to_prompt("fatls /", "fatls", timeout=20)
        check("and the stick's EFI partition is not left mounted",
              "nothing is mounted" in out)

        check("after the install the file written before reads back",
              BEFORE in cat(q, "before.txt"))
        q.command("write after.txt " + AFTER, "written", timeout=30)
        out = mapped(q)
        held = MAPPED_OK in out and "WRONG" not in out
        check("and the mapped file still holds its bytes%s"
              % ("" if held else " (%s)" % out[-300:].strip()), held)
    finally:
        q.close()

    # From outside: the first disk got the files, the stick was not
    # written outside the files the installer put there
    try:
        img = TfsImage(first, 0)
        got = img.read("/after.txt")
        before = img.read("/before.txt")
        dripped = img.read("/drip.txt")
    except ValueError:
        got = before = dripped = None
    # 'write' ends what it writes with a newline
    check("the file written after the install is on the first disk",
          got == (AFTER + "\n").encode())
    check("and the one written before is still there",
          before == (BEFORE + "\n").encode())
    check("and the file written through the install holds its last round",
          dripped == ("drip %d\n" % (DRIP_ROUNDS - 1)).encode())
    with open(second, "rb") as fh:
        now = fh.read(2048 * 512)
    changed = [i // 512 for i in range(0, len(table), 512)
               if table[i:i + 512] != now[i:i + 512]]
    check("the stick's table was not written (sectors %s)" % changed[:8],
          not changed)
    ok, parts, why = gpt_read(second)
    check("and holds together for a firmware%s" % ("" if ok else ": " + why),
          ok and len(parts) == 3)
    for name, want in [("/EFI/ThreadOS/initrd64.img", blob(INITRD64)),
                       ("/EFI/ThreadOS/threados64.bin", blob(KERNEL64))]:
        check("%s on the stick is what was installed" % name,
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
        race(work)
    finally:
        shutil.rmtree(work, ignore_errors=True)
    return summary()


if __name__ == "__main__":
    sys.exit(main())
