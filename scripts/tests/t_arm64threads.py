#!/usr/bin/env python3
"""ThreadOS smoke test: the ARM64 kernel's third stage - memory, threads
and every core.

Three machines - one core; two cores woken through PSCI's hvc; four
cores started in EL2, so PSCI's call is smc - and on each:

  the pages: as many as the RAM QEMU was given, every one free but
  the device tree's (as big as QEMU's own copy of it says) and the
  kernel's with its .bss (as the ELF file says) - the gap QEMU leaves
  between them is memory like any other. Between the 256 MiB and the
  1 GiB machine the free pages must differ by exactly the 768 MiB
  between them, 196608 pages - a count from the wrong range, or pages
  lost to the allocator, would not
  the heap (kernel/heap.c, the x86 kernels' own): 2000 blocks of many
  sizes, each filled with its own byte and read back, none overlapping,
  and nothing left in use when all are freed
  the cores: every one the device tree lists comes up through PSCI,
  by the conduit the tree names
  the threads: one more than there are cores, that never yield, so
  only the timer can take a core from them and one always waits; each
  must get a real share of the time (two fifths of a fair one, never
  under a tenth), each must have run on every core while they all
  wanted one - the timer handing the cores round, which a scheduler
  that let a core keep its thread would not do - together they must
  have run on every core there is, the main thread's half-second sleep
  must end on time though nobody yields to it, and once joined they
  must give back every byte of the heap

With only as many spinners as cores nobody waited: each kept the core
it started on, and its count measured how much of the host QEMU's
thread for that core got - under a loaded host, a tenth of a share.

Needs qemu-system-aarch64 and the image from `make kernelarm64`.
"""

import os
import re
import struct
import subprocess
import sys
import tempfile

sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
from ptest import *          # noqa: F401,F403
from ptest import check, summary

MACHINES = [
    # machine, cpu, MiB, cores, PSCI conduit
    ("virt", "cortex-a72", 256, 1, "hvc"),
    ("virt", "cortex-a72", 256, 2, "hvc"),
    ("virt,virtualization=on", "cortex-a53", 1024, 4, "smc"),
]


def tree_pages(machine, cpu, mib, cores):
    """The pages of the device tree QEMU makes for this machine, from
    QEMU's own copy of it (dumpdtb): its header's total size"""
    path = tempfile.mktemp(suffix=".dtb")
    subprocess.run(["qemu-system-aarch64", "-machine",
                    machine + ",dumpdtb=" + path, "-cpu", cpu, "-m",
                    str(mib), "-smp", str(cores), "-display", "none"],
                   capture_output=True)
    try:
        size, = struct.unpack_from(">I", open(path, "rb").read(), 4)
    except (OSError, struct.error):
        return None
    finally:
        if os.path.exists(path):
            os.unlink(path)
    return (size + 4095) // 4096


def free_pages(said):
    m = re.search(r"^Pages: (\d+) free of (\d+), (\d+) under", said, re.M)
    return tuple(int(g) for g in m.groups()) if m else (None, None, None)


def main():
    print("--- the ARM64 kernel: memory, threads, every core ---")
    why = noarm64()
    if why:
        print("SKIPPED: " + why)
        return 0

    # The kernel, .bss and all, must never be handed out: counted here
    # from the ELF file, not from the kernel. It is loaded where it was
    # linked, 2 MiB into RAM.
    end = arm64_image_end()
    kernel = (end - 0x40200000 + 4095) // 4096 if end else None

    pages = {}
    for machine, cpu, mib, cores, conduit in MACHINES:
        what = "%d MiB, %d core%s" % (mib, cores, "s" if cores > 1 else "")
        said = arm64_boot(machine, cpu, mib, cores)

        free, total, reserved = free_pages(said)
        tree = tree_pages(machine, cpu, mib, cores)
        under = kernel + tree if kernel and tree else None
        pages[mib] = free
        check("[%s] the page count is the RAM's (%s pages of 4 KiB)"
              % (what, total), total == mib * 256)
        check("[%s] the device tree's pages and the kernel's are kept "
              "back, no more (%s; QEMU's tree %s, the ELF file %s)"
              % (what, reserved, tree, kernel),
              reserved == under and free == total - reserved)
        check("[%s] the heap hands out 2000 blocks without overlap or loss "
              "('%s')" % (what, said_line(said, "Heap: 2000")),
              "Heap: 2000 allocations, 0 refused, 0 overlapping, 0 bytes "
              "still in use after freeing them all" in said.splitlines())
        check("[%s] and refuses sizes its arithmetic would wrap on, and "
              "more than it has ('%s')"
              % (what, said_line(said, "Heap: impossible")),
              "Heap: impossible sizes given 0 times of 3" in said.splitlines())

        want = "Cores online: %d (started through PSCI, %s)" % (cores, conduit)
        check("[%s] every core comes up ('%s')"
              % (what, said_line(said, "Cores online")),
              want in said.splitlines())

        n = cores + 1
        m = re.search(r"^Threads: shares((?: \d+%)+)$", said, re.M)
        shares = [int(s) for s in m.group(1).replace("%", "").split()] \
            if m else []
        least = max(10, -(-40 // n))
        check("[%s] %d threads that never yield all get a share, at "
              "least %d%% each (%s)" % (what, n, least, shares),
              len(shares) == n and min(shares) >= least)
        m = re.search(r"^Threads: cores each ran on:((?: \d+)+)$", said, re.M)
        each = [int(s) for s in m.group(1).split()] if m else []
        # The turn-taking itself: what the guest decided, whatever the
        # host gave each core
        check("[%s] the timer hands every core round: each ran on all "
              "%d (%s)" % (what, cores, each),
              len(each) == n and all(c == cores for c in each))
        want = "Threads ran on cores: " + " ".join(str(c)
                                                   for c in range(cores))
        check("[%s] and between them ran on every core ('%s')"
              % (what, said_line(said, "Threads ran on")),
              want in said.splitlines())
        m = re.search(r"woke after (\d+) ms by the counter", said)
        slept = int(m.group(1)) if m else None
        # Woken by the first tick after the deadline, then waiting at
        # most a turn behind each spinner
        check("[%s] the main thread's 500 ms sleep ends on time (%s ms)"
              % (what, slept), slept is not None and 500 <= slept <= 650)
        check("[%s] all %d joined and the heap given back ('%s')"
              % (what, n, said_line(said, "Threads: all")),
              "Threads: all %d joined, 0 bytes of the heap not given back"
              % n in said.splitlines())
        check("[%s] the kernel gets to the end" % what, ARM64_READY in said)

    diff = (pages[1024] - pages[256]) if None not in pages.values() else None
    check("the 1 GiB machine has exactly 768 MiB more free pages (%s)"
          % diff, diff == 768 * 256)

    return summary()


if __name__ == "__main__":
    sys.exit(main())
