#!/usr/bin/env python3
"""ThreadOS smoke test: taking the whole disk.

The other way of installing. Not three files into somebody's EFI
partition, but a disk made ours from nothing: a new partition table, a
new EFI partition with a FAT32 on it, a partition for ThreadOS - and
everything that was on that disk gone.

So this group is mostly about what a table has to be for a firmware to
believe it. The table is read back HERE, in Python, the way a firmware
reads one: the protective MBR, both headers, both CRCs, and the copy at
the end of the disk that has to match the one at the front. A table
that is merely consistent with the code that wrote it is a table that
boots nothing.

Run on its own or through scripts/run_tests.py.
"""

import os
import re
import shutil
import subprocess
import sys
import tempfile
import time

sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
from ptest import *          # noqa: F401,F403
from ptest import _kernel_define
from ptest import (check, summary, no64, make_gpt_disk, mtools_ok, fat_format,
                   fat_mkdirs, fat_put, fat_get, fat_dir, fat_kind, gpt_read,
                   GUID_ESP4, GUID_TFS4, Ext2Image)

# The EFI partition the installer makes (kernel/install.c)
ESP_MIB = _kernel_define("kernel/install.c", "ESP_MIB")

ESP_START = 2048
ESP_SECTORS = 204800

OVMF_CODE = "/usr/share/OVMF/OVMF_CODE_4M.fd"
OVMF_VARS = "/usr/share/OVMF/OVMF_VARS_4M.fd"
ROOT = os.path.dirname(os.path.dirname(os.path.dirname(
    os.path.abspath(__file__))))
# The loader of the same build as the kernel under test - which is not
# always build/ (make BUILD=...)
BUILD = os.path.dirname(os.path.abspath(KERNEL64))
LOADER = os.path.join(BUILD, "BOOTX64.EFI")


def blob(path):
    with open(path, "rb") as fh:
        return fh.read()


def main():
    print()
    print("--- the whole disk for ThreadOS ---")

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
    if shutil.which("qemu-system-x86_64") is None:
        print("SKIPPED: no qemu-system-x86_64")
        return summary()

    esp = tempfile.mkdtemp()
    target = tempfile.mktemp(suffix=".img")
    slog = tempfile.mktemp(suffix=".log")
    slog2 = tempfile.mktemp(suffix=".log")
    slog3 = tempfile.mktemp(suffix=".log")
    nvram = tempfile.mktemp(suffix=".fd")

    want_loader = blob(LOADER)
    want_kernel = blob(KERNEL64)
    want_initrd = blob(INITRD64)

    try:
        os.makedirs(os.path.join(esp, "EFI", "BOOT"))
        shutil.copy(LOADER, os.path.join(esp, "EFI", "BOOT", "BOOTX64.EFI"))
        shutil.copy(KERNEL64, os.path.join(esp, "threados64.bin"))
        shutil.copy(INITRD64, os.path.join(esp, "initrd64.img"))
        stick_starts_live(esp)       # this group types at the shell
        # An application package on the stick, in \apps, which this
        # disk is too small to take: the EFI partition that would hold
        # it (ESP_MIB_APPS) and our partition behind it do not fit in
        # 800 MiB. The system goes on without it, at the usual size.
        # Where it does fit is t_appsinst.
        os.makedirs(os.path.join(esp, "apps"))
        apps = os.path.join(esp, "apps", "probe.tapp")
        data = os.path.join(esp, "pattern.bin")
        with open(data, "wb") as fh:
            fh.write(b"apps" * 65536)
        made = subprocess.run([sys.executable,
                               os.path.join(ROOT, "scripts", "mktapp.py"),
                               apps, "--id", "probe", "--name", "Probe",
                               "--version", "1", "--arch", "x86_64",
                               "--exec", "pattern.bin",
                               "pattern.bin=" + data],
                              capture_output=True).returncode == 0
        check("the stick carries an application package too", made)

        # A disk that belongs to somebody else, with a table of its own
        # and data in its partitions. All of it is going away, and the
        # test says so before it happens.
        make_gpt_disk(target)
        fat_format(target, ESP_START, ESP_SECTORS, fat32=True, label="OLD")
        fat_mkdirs(target, ESP_START, ["/EFI", "/EFI/Microsoft"])
        fat_put(target, ESP_START, b"MZ-somebody-elses" * 400,
                "/EFI/Microsoft/bootmgfw.efi")
        ok, before, why = gpt_read(target)
        check("the foreign machine's disk has a correct GPT of its own (%d "
              "partitions)" % len(before), ok and len(before) == 3)

        shutil.copy(OVMF_VARS, nvram)
        q = Qemu(KERNEL, INITRD, esp=esp, disk=target, sata=True,
                 serial=slog, qemu="qemu-system-x86_64",
                 uefi=(OVMF_CODE, nvram))
        try:
            q.wait_serial("The 64-bit system is ready", timeout=120)
            # threadboot starts the desktop, and its shell takes the
            # keys no window wants once somebody has signed in
            check("the stick's system reaches its desktop",
                  q.wait_desktop())

            out = q.command("install text whole", "Type ERASE",
                            timeout=40)
            check("the plan says outright that it will erase the whole disk",
                  "THIS WHOLE DISK WILL BE ThreadOS" in out
                  and "It will lose EVERYTHING" in out)
            check("and it lists what it will do",
                  "a GPT" in out
                  and "an EFI partition of %d MiB (FAT32)" % ESP_MIB in out
                  and "partition (TFS4)" in out)
            check("the word is different from the one for installing beside",
                  "Type ERASE" in out and "Type YES" not in out)
            check("and it says the package does not fit on a disk this size",
                  "/EFI/ThreadOS/apps/probe.tapp  %d B  DOES NOT FIT"
                  % os.path.getsize(apps) in out and
                  "the disk is too small for an EFI partition to hold them"
                  in out)

            # A word that is not the word - and the disk still has its
            # old table afterwards
            out = q.command("no", "install:", timeout=20, line=True)
            check("without the word ERASE nothing happens",
                  "nothing was written" in out)
            ok, still, _ = gpt_read(target)
            check("and the old table is untouched",
                  ok and len(still) == 3 and still[0][3] == before[0][3])

            q.command("install text whole", "Type ERASE", timeout=40)
            out = q.command("ERASE", "Done", timeout=180, line=True)
            check("after ERASE it makes a table, partitions and a filesystem",
                  "partition table (GPT) - done" in out
                  and "EFI partition (FAT32) - done" in out
                  and "ThreadOS partition (TFS4) - done" in out)
            check("and it writes the files onto them",
                  "/EFI/ThreadOS/threados64.bin - done" in out
                  and "/EFI/BOOT/BOOTX64.EFI - done" in out)
            check("and puts ThreadOS FIRST in the firmware's boot menu - "
                  "the disk holds nothing else to boot",
                  "boot menu entry (UEFI) - done" in out
                  and re.search(r"boot menu as Boot[0-9A-F]{4}, first", out))
        finally:
            q.close()

        # --- the table, read the way a firmware reads one
        ok, parts, why = gpt_read(target)
        check("the GPT holds together (a protective MBR, both headers, "
              "both checksums)%s" % ("" if ok else ": " + why), ok)
        check("there are exactly two partitions (%d)" % len(parts),
              len(parts) == 2)
        if len(parts) == 2:
            check("the first is the EFI partition, and it says so with its GUID",
                  parts[0][0] == GUID_ESP4)
            check("the second is ours and says so with its GUID too (%s)"
                  % parts[1][0].decode("latin1"),
                  parts[1][0] == GUID_TFS4)
            check("the partition names: '%s' and '%s'" % (parts[0][3], parts[1][3]),
                  parts[0][3] == "EFI" and parts[1][3] == "ThreadOS")
            check("the EFI partition starts at 2048 and is %d MiB (%d "
                  "sectors)" % (ESP_MIB, parts[0][2] - parts[0][1] + 1),
                  parts[0][1] == 2048
                  and parts[0][2] - parts[0][1] + 1 == ESP_MIB * 2048)
            check("our partition starts where that one ends",
                  parts[1][1] == parts[0][2] + 1)
            size = os.path.getsize(target) // 512
            check("and it does not run into the table's copy at the end of the disk",
                  parts[1][2] <= size - 34)

        # --- the filesystem on it, read by somebody else
        check("the EFI partition holds a FAT32 (%s)" % fat_kind(target, 2048),
              fat_kind(target, 2048) == "FAT32")
        listing = fat_dir(target, 2048)
        check("mtools reads the directories we made off it",
              "ThreadOS" in listing and "BOOT" in listing)
        for path, want in (("/EFI/ThreadOS/BOOTX64.EFI", want_loader),
                           ("/EFI/ThreadOS/threados64.bin", want_kernel),
                           ("/EFI/ThreadOS/initrd64.img", want_initrd),
                           ("/EFI/BOOT/BOOTX64.EFI", want_loader)):
            got = fat_get(target, 2048, path)
            check("%s byte for byte (%d B)" % (path, len(want)),
                  got is not None and got == want)

        # --- and the thing this mode is FOR: the old disk is gone.
        #
        # Gone means the table and the filesystems are gone, not that
        # every byte has been scrubbed - no installer zeroes a disk,
        # and pretending otherwise here would be asserting something
        # that is not true of any system. What must be true is that
        # nothing of the old shape is left: the partitions the old
        # table described are not described by anything any more.
        old_starts = [e[1] for e in before]
        new_starts = [e[1] for e in parts]
        check("not one of the old partitions left an entry in the table",
              not any(x in new_starts for x in old_starts[1:]))
        check("the image was left out, as the plan said",
              fat_get(target, 2048, "/EFI/ThreadOS/apps/probe.tapp") is None)
        check("and somebody else's bootmgfw.efi can no longer be read",
              fat_get(target, 2048, "/EFI/Microsoft/bootmgfw.efi") is None)

        # --- the proof: it boots - on the same firmware, whose boot
        # menu now starts with the entry the installer made
        q2 = Qemu(KERNEL, INITRD, disk=target, sata=True, serial=slog2,
                  qemu="qemu-system-x86_64", uefi=(OVMF_CODE, nvram))
        try:
            out = q2.wait_serial("threadboot: ThreadOS", timeout=60)
            check("the firmware picks our loader out of the table we "
                  "made ourselves", "threadboot" in out)
            out = q2.wait_serial("The 64-bit system is ready", timeout=120)
            check("and the system on that disk comes up",
                  "Multiboot OK (Multiboot 2)" in out)
            check("and the TFS on our partition is ready to use",
                  "TFS" in out and "OUT OF REACH" not in out.split(
                      "Settings:")[0].split("Disk ")[-1])
            # A fresh filesystem: the first-run wizard makes the profile,
            # and the shell behind the desktop works in its home
            check("and it starts at its desktop, past the first-run wizard",
                  q2.wait_desktop())
            # wait_desktop goes past a Welcome only if one is there, so
            # the account it made is the proof that the installed
            # system started with one
            check("the installed system began with the Welcome, which "
                  "made the profile", "[welcome] made admin" in q2.serial())
            out = q2.command("write kept.txt on-our-partition", "write:",
                             timeout=20, line=True)
            check("and a file can be kept on it", "written" in out)
        finally:
            q2.close()

        # ...and is there, read off the partition by the host
        if len(parts) == 2:
            part = Ext2Image(target, parts[1][1],
                             parts[1][2] - parts[1][1] + 1)
            kept = part.read("/home/admin/kept.txt")
            check("the file lies in our partition's TFS4, as the host "
                  "(Linux's debugfs) reads it (%r)" % kept,
                  kept == b"on-our-partition\n")
            clean, problems = part.fsck()
            check("and e2fsck -fn finds nothing to fix in the partition "
                  "(%s)" % problems[:3], clean)
            part.close()

        # --- and once the firmware has forgotten that entry - its
        # settings reset or updated, or the disk moved to another
        # machine - it starts the disk by the name it falls back to,
        # \EFI\BOOT\BOOTX64.EFI, which is our loader as well. What
        # comes up must be the system that is there, with its account
        # and its file, not the installer over it.
        shutil.copy(OVMF_VARS, nvram)
        q3 = Qemu(KERNEL, INITRD, disk=target, sata=True, serial=slog3,
                  qemu="qemu-system-x86_64", uefi=(OVMF_CODE, nvram))
        try:
            out = q3.wait_serial("threadboot: ThreadOS", timeout=60)
            check("with no boot entry the firmware falls back to our loader",
                  "threadboot" in out)
            out = q3.wait_serial("is starting", timeout=120)
            check("which starts the installed system, not the installer",
                  "The desktop is starting" in out
                  and "The installer is starting" not in out)
            check("with the TFS on our partition mounted",
                  "+ TFS ready" in out)
            check("and it reaches the desktop, through the account the "
                  "Welcome made", q3.wait_desktop())
            check("without a second Welcome",
                  "[welcome]" not in q3.serial())
            out = q3.command("cat /home/admin/kept.txt",
                             ["on-our-partition", "there is no file"],
                             timeout=20)
            check("and the file kept on the first start is there",
                  "on-our-partition" in out)
        finally:
            q3.close()
    finally:
        shutil.rmtree(esp, ignore_errors=True)
        for f in (target, slog, slog2, slog3, nvram):
            if os.path.exists(f):
                os.unlink(f)

    return summary()


if __name__ == "__main__":
    sys.exit(main())
