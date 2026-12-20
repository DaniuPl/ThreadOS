#!/usr/bin/env python3
"""ThreadOS smoke test: our own UEFI boot loader (threadboot).

The system is started here by nothing borrowed. On the disk there is an
EFI system partition with three files - our loader, the kernel and the
initrd - and no GRUB anywhere. The firmware runs BOOTX64.EFI, and from
there on everything is our code: reading the files, the graphics mode,
the ACPI pointer, the Multiboot 2 tag table, leaving long mode and the
jump into the kernel.

Run on its own or through scripts/run_tests.py.
"""

import os
import re
import shutil
import struct
import subprocess
import sys
import tempfile
import time

sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
from ptest import *          # noqa: F401,F403
from ptest import check, summary
from t_ginstal import BG, installer_up

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(
    os.path.abspath(__file__))))
# The loader of the build under test (ptest.uefi_loader), found when
# main() starts
LOADER = None

OVMF_CODE = "/usr/share/OVMF/OVMF_CODE_4M.fd"
OVMF_VARS = "/usr/share/OVMF/OVMF_VARS_4M.fd"


def pe_says(path):
    """What the file itself says it is: a PE32+ EFI application for
    x86-64. The firmware will not start anything else, so it is worth
    reading it out of the bytes rather than trusting the compiler."""
    with open(path, "rb") as fh:
        head = fh.read(4096)
    if head[:2] != b"MZ":
        return None
    off = struct.unpack_from("<I", head, 0x3C)[0]
    if head[off:off + 4] != b"PE\0\0":
        return None
    machine = struct.unpack_from("<H", head, off + 4)[0]
    magic = struct.unpack_from("<H", head, off + 24)[0]
    subsys = struct.unpack_from("<H", head, off + 24 + 68)[0]
    return machine, magic, subsys


def main():
    print()
    print("--- our own UEFI boot loader (threadboot) ---")

    if KERNEL64 is None or not os.path.exists(KERNEL64):
        print("SKIPPED: no 64-bit image (make kernel64)")
        return summary()
    if INITRD64 is None or not os.path.exists(INITRD64):
        print("SKIPPED: no 64-bit initrd")
        return summary()
    global LOADER
    LOADER = uefi_loader()
    if not LOADER:
        print("SKIPPED: no BOOTX64.EFI next to the kernel, and nothing to "
              "build one with (apt install clang lld)")
        return summary()
    if not os.path.exists(OVMF_CODE) or not os.path.exists(OVMF_VARS):
        print("SKIPPED: no OVMF firmware (apt install ovmf)")
        return summary()
    if shutil.which("qemu-system-x86_64") is None:
        print("SKIPPED: no qemu-system-x86_64")
        return summary()

    said = pe_says(LOADER)
    check("the boot loader is a PE32+ file for x86-64",
          said is not None and said[0] == 0x8664 and said[1] == 0x20b)
    check("and it has the EFI application subsystem (10)",
          said is not None and said[2] == 10)

    esp = tempfile.mkdtemp()
    slog = tempfile.mktemp(suffix=".log")
    nvram = tempfile.mktemp(suffix=".fd")
    try:
        os.makedirs(os.path.join(esp, "EFI", "BOOT"))
        shutil.copy(LOADER, os.path.join(esp, "EFI", "BOOT", "BOOTX64.EFI"))
        shutil.copy(KERNEL64, os.path.join(esp, "threados64.bin"))
        shutil.copy(INITRD64, os.path.join(esp, "initrd64.img"))
        kbytes = os.path.getsize(KERNEL64)
        ibytes = os.path.getsize(INITRD64)

        shutil.copy(OVMF_VARS, nvram)
        q = Qemu(KERNEL, INITRD, esp=esp, serial=slog,
                 qemu="qemu-system-x86_64", uefi=(OVMF_CODE, nvram))
        try:
            out = q.wait_serial("threadboot: ThreadOS", timeout=60)
            check("the firmware starts our boot loader",
                  "threadboot: ThreadOS" in out)
            # No GRUB was put on this disk, so anything that starts had
            # better be ours
            check("there is no other loader on this disc",
                  "GRUB" not in out and "grub" not in out)

            head = q.wait_serial_line("ACPI:", timeout=30)
            m = re.search(r"kernel:\s+(\d+) B", head)
            check(f"the loader reads the kernel off the EFI partition "
                  f"({m.group(1) if m else '?'} B, the file is {kbytes} B)",
                  m is not None and int(m.group(1)) == kbytes)
            m = re.search(r"initrd:\s+(\d+) B", head)
            check(f"the loader reads the initrd "
                  f"({m.group(1) if m else '?'} B, the file is {ibytes} B)",
                  m is not None and int(m.group(1)) == ibytes)
            m = re.search(r"screen:\s+(\d+)x(\d+), buffer 0x([0-9a-f]+)", head)
            check("the loader sets a graphics mode itself through GOP"
                  + (f" ({m.group(1)}x{m.group(2)})" if m else ""),
                  m is not None and int(m.group(1)) >= 640
                  and int(m.group(2)) >= 400 and int(m.group(3), 16) != 0)
            loader_w = int(m.group(1)) if m else 0
            loader_h = int(m.group(2)) if m else 0
            m = re.search(r"ACPI:\s+0x([0-9a-f]+) \((1\.0|2\.0)\)", head)
            check("the loader takes the ACPI pointer out of the configuration table"
                  + (f" ({m.group(2)})" if m else ""),
                  m is not None and int(m.group(1), 16) != 0)

            # ExitBootServices and the way down from long mode: after
            # this line there is no firmware left to complain, so the
            # next word can only come from the kernel
            gone = q.wait_serial("handing the machine to the kernel", timeout=30)
            check("the loader says goodbye to the firmware (ExitBootServices)",
                  "threadboot: handing the machine to the kernel" in gone)

            boot = q.wait_serial_line("Multiboot OK", timeout=60)
            check("the kernel starts after leaving long mode and coming back to it",
                  "The kernel is running in long mode" in boot)
            check("the kernel recognises the Multiboot 2 tags from our loader",
                  "Multiboot OK (Multiboot 2)" in boot)

            # Three modules: the initrd, which the kernel has always
            # taken by position, and behind it the kernel image and the
            # loader itself - handed over by name, because a system
            # that may be asked to install itself has to have the
            # FILES, and the kernel in memory is loaded segments
            mods = q.wait_serial_line("Modules from the loader:", timeout=30)
            check("the initrd, the kernel image and the loader itself arrive as modules",
                  "Modules from the loader: 3" in mods)

            fb = q.wait_serial_line("Framebuffer:", timeout=30)
            m = re.search(r"Framebuffer: (\d+)x(\d+), (\d+) bits", fb)
            check(f"the kernel gets the same framebuffer the loader set "
                  f"({loader_w}x{loader_h})",
                  m is not None and int(m.group(1)) == loader_w
                  and int(m.group(2)) == loader_h)

            acpi = q.wait_serial_line("ACPI pointer", timeout=30)
            check("the ACPI pointer passes through a tag to the kernel",
                  re.search(r"ACPI pointer from the loader: [0-9a-f]+",
                            acpi) is not None)

            mem = q.wait_serial_line("Physical memory:", timeout=30)
            m = re.search(r"Physical memory: (\d+) KiB RAM", mem)
            check(f"the UEFI memory map turned into Multiboot 2 makes sense"
                  + (f" ({m.group(1)} KiB)" if m else ""),
                  m is not None and int(m.group(1)) > 64 * 1024)

            # The sharpest check of the memory map: the kernel and the
            # initrd sit in memory the loader took for itself. If those
            # pages went into the map as free, the allocator would hand
            # them out and the program from the initrd would be rubbish
            # by the time anyone ran it.
            elf = q.wait_serial_line("ELF64 from the initrd:", timeout=60)
            m = re.search(r"ELF64 from the initrd: ring (\d), exit code "
                          r"(\d+)", elf)
            check("a program from the initrd runs - the loader did not give away its own memory",
                  m is not None and m.groups() == ("3", "7"))

            q.wait_serial("The 64-bit system is ready", timeout=60)
            # From \EFI\BOOT - a stick - the loader asks for the
            # installer; the installed system's own start (desktop
            # installed) is t_install's to boot
            started = q.wait_serial("The installer is starting", timeout=30)
            check("a loader started from a stick asks for the installer, "
                  "not a desktop",
                  "The installer is starting" in started
                  and "The desktop is starting" not in started)
            w, h, at = q.screen_raw()
            check(f"the screen resolution matches the loader's ({w}x{h})",
                  w == loader_w and h == loader_h)
            # The installer is a bare window on the whole screen (the
            # Weave design, t_ginstal): its ground along both edges and
            # in the far corner, which a screen set up for another size
            # would leave black or the kiosk's aurora
            corner = (w - 1, h - 1)
            name, _, ground, _, n = installer_up(q, 60)
            # (installer_up leaves the pointer in that corner, where the
            # installer draws nothing; it goes to the opposite one)
            q.mouse_goto(4, 4)
            end = time.time() + 10
            _, _, at = q.screen_raw()
            while time.time() < end and at(*corner) != BG:
                time.sleep(0.5)
                _, _, at = q.screen_raw()
            check("and the installer's screen fills it, to the corner "
                  "('%s', its ground %d/%d along the edges, %s in the "
                  "corner)" % (name, ground, n, at(*corner)),
                  name == "ThreadOS" and n and ground == n and
                  at(*corner) == BG)
        finally:
            q.close()

        # --- A machine with 6 GiB, the way a laptop has it. The first
        # one ThreadOS was installed on (a Lenovo, InsydeH2O, 8 GiB)
        # started over and over right after the loader: the firmware
        # gave the highest free pages below the four gigabytes the
        # loader asked for, so the initrd and the tags lay at 3 GiB,
        # outside the 512 MiB the kernel reaches, and it loaded this
        # loader itself above 4 GiB, where the 32-bit way into the
        # kernel cannot run. OVMF does both with this much memory.
        shutil.copy(OVMF_VARS, nvram)
        q = Qemu(KERNEL, INITRD, esp=esp, serial=slog, ram_mib=6144,
                 qemu="qemu-system-x86_64", uefi=(OVMF_CODE, nvram))
        try:
            seen = len(q.serial())
            q.wait_serial("The 64-bit system is ready", timeout=120)
            out = q.serial()[seen:]
            m = re.search(r"at:\s+0x([0-9a-f]+)", out)
            at_addr = int(m.group(1), 16) if m else 0
            check(f"(6 GiB) the firmware puts the loader above 4 GiB "
                  f"(0x{at_addr:x}) - the case that has to work",
                  at_addr >= 1 << 32)
            mods = re.search(r"initrd: (\d+) files", out)
            check("(6 GiB) and the kernel still finds its initrd and starts "
                  "programs from it",
                  "outside managed memory" not in out and
                  "CPU EXCEPTION" not in out and
                  "ELF64 from the initrd:" in out)
            # UEFI's map, passed on as the firmware keeps it, comes in a
            # hundred and more pieces, the RAM above 4 GiB last
            m = re.search(r"Physical memory: (\d+) KiB RAM", out)
            kib = int(m.group(1)) if m else 0
            check(f"(6 GiB) and it has all of the memory, the RAM above "
                  f"4 GiB at the end of the firmware's map included "
                  f"({kib} KiB)", kib > (6144 - 200) * 1024)
        finally:
            q.close()

        # --- An initrd larger than the memory there is: the loader
        # says so, rather than that it found no initrd - the file is
        # right there, and a person looking for it would look in vain.
        # (A file of holes: nothing is written, and the firmware reads
        # it only once it has the room, which it never gets.)
        with open(os.path.join(esp, "initrd64.img"), "wb") as fh:
            fh.truncate(384 * 1024 * 1024)
        shutil.copy(OVMF_VARS, nvram)
        q = Qemu(KERNEL, INITRD, esp=esp, serial=slog,
                 qemu="qemu-system-x86_64", uefi=(OVMF_CODE, nvram))
        try:
            seen = len(q.serial())
            # To the end of the loader's line: what there is not enough
            # memory for follows the words
            out = q.wait_after(seen, "threadboot: There is", 90, line=True)
            check("an initrd bigger than the memory: the loader says there "
                  "is not enough memory for it, not that there is none",
                  "There is not enough memory for initrd64.img" in out and
                  "I found no initrd64.img" not in out)
        finally:
            q.close()

        # --- A damaged kernel: a segment whose memory is smaller than
        # its file. The loader cleared memsz - filesz bytes after it,
        # which wrapped round to nearly 2^64 - all memory, until the
        # firmware died. It has to say so and stop instead.
        shutil.copy(INITRD64, os.path.join(esp, "initrd64.img"))
        with open(KERNEL64, "rb") as fh:
            elf = bytearray(fh.read())
        phoff, = struct.unpack_from("<Q", elf, 32)
        phent, phnum = struct.unpack_from("<HH", elf, 54)
        for i in range(phnum):
            at = phoff + i * phent
            kind, = struct.unpack_from("<I", elf, at)
            filesz, memsz = struct.unpack_from("<QQ", elf, at + 32)
            if kind == 1 and filesz > 16:
                struct.pack_into("<Q", elf, at + 40, filesz - 16)
                break
        with open(os.path.join(esp, "threados64.bin"), "wb") as fh:
            fh.write(elf)
        shutil.copy(OVMF_VARS, nvram)
        q = Qemu(KERNEL, INITRD, esp=esp, serial=slog,
                 qemu="qemu-system-x86_64", uefi=(OVMF_CODE, nvram))
        try:
            try:
                out = q.wait_serial("does not fit its file", timeout=90)
            except RuntimeError:
                out = q.serial()
            check("a kernel segment with less memory than file: the loader "
                  "says so and stops, rather than clearing memory",
                  "a segment of the kernel does not fit its file" in out and
                  "handing the machine" not in out)
        finally:
            q.close()
    finally:
        shutil.rmtree(esp, ignore_errors=True)
        for f in (slog, nvram):
            if os.path.exists(f):
                os.unlink(f)

    return summary()


if __name__ == "__main__":
    sys.exit(main())
