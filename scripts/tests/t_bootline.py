#!/usr/bin/env python3
"""ThreadOS smoke test: what the loader hands over survives the start.

GRUB writes its Multiboot 2 information - the boot line, a copy of the
ACPI pointer (RSDP) - into memory nothing reserves: the lowest gap it
fits in, which for a block too big for the gaps between the kernel and
its modules is right after the last module. The kernel lays the frames'
owner counts over the first free memory past the modules
(kernel/pmm.c, make_counts), and the first allocations follow. The boot
line is read again after that ('noacpica', 'installed', 'live'), and so
is the RSDP, which under UEFI is the only way to the ACPI tables.
kernel/mb2.c copies both before memory is touched.

The test puts the block there on purpose. A filler module ends 64 bytes
short of a page, and the boot line is over 4 KiB, so the block fits in
no gap below and begins those 64 bytes before the first free page. The
word 'noacpica', 200 bytes into the line, and the RSDP near the block's
end lie in that page. A kernel that read them where GRUB left them ran
the firmware's AML in spite of the word, and found no RSDP where the
loader pointed (under BIOS it then searched the BIOS areas; under UEFI
there is nothing to search).
"""

import os
import shutil
import subprocess
import sys
import tempfile

sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
from ptest import *          # noqa: F401,F403
from ptest import check, summary, no64

PAGE = 4096
# Where the word lies: past the end of the filler's last page
BEFORE = 200
# Makes the whole block bigger than a page: no gap below can take it
AFTER = 4200


def main():
    print("--- the boot line and the ACPI pointer outlive the start ---")
    reason = no64()
    if reason:
        print("SKIPPED: " + reason)
        return 0
    if shutil.which("grub-mkrescue") is None:
        print("SKIPPED: no grub-mkrescue "
              "(apt install grub-pc-bin grub-common xorriso)")
        return 0

    d = tempfile.mkdtemp()
    iso = tempfile.mktemp(suffix=".iso")
    slog = tempfile.mktemp(suffix=".log")
    try:
        os.makedirs(d + "/boot/grub")
        shutil.copy(KERNEL64, d + "/boot/threados64.bin")
        shutil.copy(INITRD64, d + "/boot/initrd64.img")
        # GRUB starts every module on a page; this one ends 64 bytes
        # before the next, where the block then begins
        with open(d + "/boot/filler", "wb") as fh:
            fh.write(b"\xAA" * (3 * PAGE - 64))
        line = "x" * BEFORE + " noacpica " + "y" * AFTER
        with open(d + "/boot/grub/grub.cfg", "w") as fh:
            fh.write("set timeout=0\nset default=0\n"
                     'menuentry "ThreadOS 64" {\n'
                     "    multiboot2 /boot/threados64.bin " + line + "\n"
                     "    module2 /boot/initrd64.img initrd64\n"
                     "    module2 /boot/filler filler\n}\n")
        made = subprocess.run(["grub-mkrescue", "-o", iso, d],
                              stdout=subprocess.DEVNULL,
                              stderr=subprocess.DEVNULL).returncode == 0
        check("the disc with a filler module and a long boot line builds",
              made)
        if not made:
            return summary()

        q = Qemu(KERNEL, INITRD, cdrom=iso, serial=slog,
                 qemu="qemu-system-x86_64")
        try:
            # Both are printed before this line, in the start itself
            q.wait_serial("The 64-bit system is ready", timeout=120)
            out = q.serial()
            check("the loader gave an ACPI pointer",
                  "ACPI pointer from the loader:" in out)
            check("the ACPI tables are read through the loader's pointer",
                  "ACPI: tables from '" in out
                  and "no RSDP where the loader pointed" not in out)
            check("'noacpica', read late in the start, is still on the "
                  "boot line",
                  "[ -- ] ACPI: the firmware's AML is left alone "
                  "('noacpica')" in out)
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
