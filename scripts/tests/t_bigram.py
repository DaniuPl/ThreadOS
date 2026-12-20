#!/usr/bin/env python3
"""ThreadOS smoke test: memory above the low gigabyte.

The kernel managed 512 MiB of RAM at most, whatever the machine had:
it reached every frame at its own address, and programs lie at 1 GiB.
Now it manages more (4 GiB first, 64 GiB now). The low gigabyte stays
identity-mapped for what only it can hold - page tables, the heap,
buffers devices are given by address - and the frames above go to
programs' pages, which the kernel reaches through a second map of all
memory in the top half of the address space (kernel/pmm.c,
kernel64/paging64.h).

On a machine with 3 GiB:

  'mem' says nearly all of it is free, not 512 MiB of it

  libc/tests/bigram.c writes 2 GiB - twice the low gigabyte - with
  words of each page's own and reads every page back; a forked child
  reads it all and writes into every 32nd page, so copies on write go
  from high frames to high frames, and the parent's memory stays as it
  was; a memfd of 256 MiB written through a mapping reads back through
  read(); the machine had the 2 GiB in use at once

  the machine has all of it back afterwards

On a machine with 6 GiB the same, with 4.5 GiB: the kernel managed
4 GiB of physical addresses, and on a PC the last of those are the
devices', so programs got about 3 GiB whatever the machine had. It
manages up to 64 GiB now, and the RAM above 4 GiB is in the second
map as well: 4.5 GiB do not fit below the gap, so this time a third
of the pages at least lie above 4 GiB.

And on a machine with 1.5 GiB, where the firmware's ACPI tables lie in
the gigabyte that is a program's address range, ACPI still reads them
(through the second map) and a program runs beside them.

Run on its own or through scripts/run_tests.py.
"""

import os
import re
import shutil
import sys
import tempfile

sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
from ptest import *          # noqa: F401,F403
from ptest import check, summary

def want(mib):
    return [
        f"{mib} MiB written, every page read back intact: yes",
        "the machine had it all in memory at once: yes",
        f"a forked child read it all, and its writes ({mib * 256 // 32} "
        "pages copied) read back: yes",
        "and the parent's memory is as it was: yes",
        "a memfd of 256 MiB written through a mapping reads back through "
        "read(): yes",
    ]


def free_kib(text):
    m = re.search(r"\((\d+) KiB free\)", text)
    return int(m.group(1)) if m else None


def machine(mib, cpus, work):
    disk = os.path.join(work, f"disk{mib}.img")
    with open(disk, "wb") as fh:
        fh.truncate(16 * 1024 * 1024)
    return Qemu(KERNEL, INITRD, disk, serial=os.path.join(work, f"s{mib}.log"),
                ram_mib=mib, cpus=cpus, append="nodesktop")


def fill(ram, mib, work, says):
    """bigram filling 'mib' MiB on a machine with 'ram' MiB, which 'mem'
    must say has more than 'says' MiB free"""
    q = machine(ram, 4, work)
    name = f"({ram // 1024} GiB)" if ram % 1024 == 0 else f"({ram} MiB)"
    try:
        check(f"{name} the system came up",
              q.wait_serial("The 64-bit system is ready", timeout=120))
        before = free_kib(q.command("mem", "free)", timeout=20))
        check(f"{name} 'mem' says nearly all of it is free "
              f"({before} KiB)", before is not None and before > says * 1024)
        out = q.command(f"run bigram {mib}", "[bigram] done, exit code",
                        timeout=600, line=True)
        got = [l.strip() for l in out.replace("\r", "").split("\n")
               if l.strip().endswith((": yes", ": no", "refused"))]
        missing = len([w for w in want(mib) if w not in got])
        detail = "all yes" if got == want(mib) else \
            [g for g in got if g not in want(mib)] or f"{missing} missing"
        check(f"{name} bigram fills {mib} MiB and says yes to every "
              f"question ({detail})", got == want(mib))
        check(f"{name} and ends with code 0",
              "[bigram] done, exit code 0" in out)
        for l in out.replace("\r", "").split("\n"):
            if l.strip().startswith("~"):
                print("   ", l.strip())
        after = free_kib(q.command("mem", "free)", timeout=20))
        check(f"{name} the machine has all of it back afterwards "
              f"({before} -> {after} KiB free)",
              before is not None and after is not None and
              abs(before - after) < 256)
    finally:
        q.close()


def acpi_in_the_programs_gigabyte(work):
    q = machine(1536, None, work)
    try:
        check("(1.5 GiB) the system came up",
              q.wait_serial("The 64-bit system is ready", timeout=120))
        # ACPICA reads the tables in a thread of its own, beside the
        # shell: its lines can come after the system says it is ready
        q.wait_acpica()
        log = q.serial()
        rsdt = re.search(r"ACPI: RSDT 0x([0-9A-F]+)", log)
        at = int(rsdt.group(1), 16) if rsdt else 0
        check(f"(1.5 GiB) the ACPI tables lie in the gigabyte at 1 GiB, a "
              f"program's addresses (RSDT at {at:#x})",
              (1 << 30) <= at < (2 << 30))
        check("(1.5 GiB) and ACPI read them: the firmware's AML runs",
              "the firmware's AML runs" in log)
        out = q.command("run bigram 512", "[bigram] done, exit code",
                        timeout=300, line=True)
        check("(1.5 GiB) a program fills 512 MiB beside them and ends with "
              "code 0", "[bigram] done, exit code 0" in out and
              "512 MiB written, every page read back intact: yes" in out)
    finally:
        q.close()


def main():
    print("--- memory above the low gigabyte ---")
    work = tempfile.mkdtemp()
    try:
        # not 512 MiB of it
        fill(3072, 2048, work, 2900)
        # not the 3 GiB below the devices' gap
        fill(6144, 4608, work, 5900)
        acpi_in_the_programs_gigabyte(work)
    finally:
        shutil.rmtree(work, ignore_errors=True)
    return summary()


sys.exit(main())
