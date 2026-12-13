#!/usr/bin/env python3
"""ThreadOS smoke test: a device's registers above 512 GiB, and the
programs' mapping area in the same top-level entry.

A program's mappings - anonymous memory, files, shared memory, its
threads' stacks - lie in a 64 GiB area from 512 GiB: the second entry
of the top page table (PAGING64_MMAP_PML4, kernel64/paging64.h), each
program's own. The kernel reaches a device's registers at their own
address, and a firmware may put a 64-bit BAR above 512 GiB - OVMF puts
qemu-xhci's at 768 GiB. The kernel's table under that second entry was
then copied into every program's space with the rest of its top table,
so every program's mappings went into the one table the kernel had
made for the controller: two programs asking for memory got the same
pages, and the first to end gave the table's frame back to the pool
while the kernel and every other program still used it. Seen as a
program killed on the first touch of a mapped file after an install
onto a USB stick (t_tfs3disk).

Twice, on OVMF with a USB stick behind qemu-xhci, where QMP must find
the controller's registers for the test to mean anything:

  at 768 GiB, past the mapping area (OVMF's own choice): a program maps
  memory and fills it, and holds it for a while; meanwhile a second
  one maps memory - at the same address, as every program starts its
  mapping area at the same place - and must find zeros there, and its
  writes must not reach the first; after it has ended a third does the
  same and finds zeros again; the first finds its bytes as it wrote
  them, nobody is killed, and the controller under it all still
  works: the stick's file reads back
  at 512 GiB, in the mapping area itself (OVMF's 64-bit window made
  512 GiB large, so that it starts there): the kernel cannot reach
  them at their own address without a program's pages standing there
  instead, so it says it leaves them alone, the stick goes unused, and
  the programs keep their memory as above - before, the controller's
  table was where the first program's memory went

Run on its own or through scripts/run_tests.py.
"""

import os
import re
import shutil
import subprocess
import sys
import tempfile

sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
from ptest import *          # noqa: F401,F403
from ptest import (check, summary, no64, mtools_ok, make_mbr_fat_disk,
                   fat_put)

OVMF_CODE = "/usr/share/OVMF/OVMF_CODE_4M.fd"
OVMF_VARS = "/usr/share/OVMF/OVMF_VARS_4M.fd"
ROOT = os.path.dirname(os.path.dirname(os.path.dirname(
    os.path.abspath(__file__))))
BUILD = os.path.dirname(os.path.abspath(KERNEL64))
LOADER = os.path.join(BUILD, "BOOTX64.EFI")

# The mapping area's top-level entry: 512 GiB to 1 TiB; the area itself
# is its first 64 GiB (USER64_MMAP_BASE and _MAX, kernel64/elf64.h)
SLOT_LO = 512 << 30
SLOT_HI = 1024 << 30
AREA_HI = SLOT_LO + (64 << 30)
# How long 'hold' keeps its memory: two 'peek's and their checks fit
HOLD_MS = 15000
STICK_TEXT = b"the stick reads back through the controller\n"


def make_esp(esp):
    os.makedirs(os.path.join(esp, "EFI", "BOOT"))
    shutil.copy(LOADER, os.path.join(esp, "EFI", "BOOT", "BOOTX64.EFI"))
    shutil.copy(KERNEL64, os.path.join(esp, "threados64.bin"))
    shutil.copy(INITRD64, os.path.join(esp, "initrd64.img"))
    # The shell with no desktop in front of it: this group types there
    with open(os.path.join(esp, "cmdline.txt"), "w") as fh:
        fh.write("live\n")


def high_bars(info):
    """The 64-bit memory BARs 'info pci' lists in the mapping area's
    top-level entry"""
    found = []
    for m in re.finditer(r"64 bit (?:prefetchable )?memory at "
                         r"0x([0-9a-f]+)", info):
        at = int(m.group(1), 16)
        if SLOT_LO <= at < SLOT_HI:
            found.append(at)
    return found


def gist(out):
    """The lines of a program's run that tell what happened to it"""
    keep = [ln.strip() for ln in out.replace("\r", "").split("\n")
            if re.search(r"mapapart|killed|exception", ln)]
    return " | ".join(keep)[-400:] or out[-200:].strip()


def usb_disk_number(listing):
    m = re.search(r"disk (\d+): USB", listing)
    return int(m.group(1)) if m else 0


def apart(q, where):
    """A program holds memory while two more map theirs at the same
    address one after the other: each sees only its own"""
    since = len(q.serial())
    q.to_prompt("runw mapapart hold %d" % HOLD_MS, "runw mapapart",
                timeout=20)
    out = q.wait_after(since, "mapapart: holding at", 30, line=True)
    m = re.search(r"holding at (\d+)", out)
    check("%s: a program maps memory and fills it (%s)"
          % (where, m.group(0) if m else gist(out)), m is not None)
    held_at = int(m.group(1)) if m else -1

    for nth in ("a second", "a third"):
        out = q.command("run mapapart peek", "exit code", timeout=30,
                        line=True)
        p = re.search(r"peeked at (\d+), (\d+) bytes not zero", out)
        check("%s: %s program maps memory at the same address, and finds "
              "zeros there (%s)"
              % (where, nth, p.group(0) if p else gist(out)),
              p is not None and int(p.group(1)) == held_at
              and p.group(2) == "0" and "done, exit code 0" in out)

    out = q.wait_after(since, "mapapart: held at", HOLD_MS // 1000 + 30,
                       line=True)
    h = re.search(r"held at (\d+), (\d+) bytes changed", out)
    check("%s: the first finds its memory as it wrote it (%s)"
          % (where, h.group(0) if h else gist(out)),
          h is not None and h.group(2) == "0")
    killed = re.findall(r"task \d+ \(\w+\) killed[^\n]*",
                        q.serial()[since:])
    check("%s: and none of them was killed (%s)"
          % (where, "; ".join(k.strip() for k in killed) or "none"),
          not killed)


def boot(work, name, window_mib=None):
    """OVMF with the stick behind qemu-xhci; 'window_mib' sizes the
    firmware's 64-bit window, which moves where it starts"""
    esp = os.path.join(work, name + "-esp")
    make_esp(esp)
    stick = os.path.join(work, name + "-stick.img")
    ok, start = make_mbr_fat_disk(stick, 32, fat32=False, label="HIGHBAR")
    check("%s: mtools makes the stick with a file on it" % name,
          ok and fat_put(stick, start, STICK_TEXT, "/HIGHBAR.TXT"))
    nvram = os.path.join(work, name + "-vars.fd")
    shutil.copy(OVMF_VARS, nvram)
    more = []
    if window_mib:
        more = ["-fw_cfg", "name=opt/ovmf/X-PciMmio64Mb,string=%d"
                % window_mib]
    q = Qemu(KERNEL, INITRD, esp=esp, usbdisk=stick,
             serial=os.path.join(work, name + "-serial.log"),
             qemu="qemu-system-x86_64", uefi=(OVMF_CODE, nvram),
             devices=more)
    q.wait_serial("thread64>", timeout=180)
    return q


def bars_listed(q):
    return high_bars(q.hmp("info pci").get("return", ""))


def past_area(work):
    """The controller's registers at 768 GiB, past the mapping area but
    in its top-level entry: both have to work"""
    where = "registers at 768 GiB"
    q = boot(work, "past")
    try:
        bars = bars_listed(q)
        check("%s: the firmware put the controller's registers in the "
              "mapping area's top-level entry, past the area (%s)"
              % (where, ", ".join("%#x" % b for b in bars) or "none"),
              any(b >= AREA_HI for b in bars))
        apart(q, where)
        listing = q.to_prompt("disks", "disk 1: ", timeout=30)
        usbno = usb_disk_number(listing)
        q.command("fat 1 %d" % usbno, "cluster", timeout=30)
        out = q.command("fatcat /highbar.txt", "controller", timeout=20,
                        line=True)
        check("%s: and the controller still works: the stick's file "
              "reads back" % where, STICK_TEXT.decode().strip() in out)
    finally:
        q.close()


def in_area(work):
    """A 64-bit window of 512 GiB starts at 512 GiB, and the controller's
    registers lie in the mapping area itself: the kernel leaves them
    alone, and the programs keep their memory"""
    where = "registers at 512 GiB"
    q = boot(work, "in", window_mib=512 * 1024)
    try:
        bars = bars_listed(q)
        check("%s: the firmware put the controller's registers in the "
              "mapping area itself (%s)"
              % (where, ", ".join("%#x" % b for b in bars) or "none"),
              any(b < AREA_HI for b in bars))
        boot_log = q.serial()
        check("%s: the kernel says it leaves them unmapped"
              % where, "lie where programs map their memory" in boot_log)
        apart(q, where)
        listing = q.to_prompt("disks", "disk 1: ", timeout=30)
        check("%s: and the stick behind that controller is not used"
              % where, usb_disk_number(listing) == 0)
    finally:
        q.close()


def run(work):
    past_area(work)
    in_area(work)


def main():
    print()
    print("--- a device above 512 GiB and the programs' mappings ---")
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
