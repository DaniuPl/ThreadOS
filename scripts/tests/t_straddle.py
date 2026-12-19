#!/usr/bin/env python3
"""ThreadOS test: code rewritten across a page boundary, as a JIT does.

HotSpot rewrites the operands of compiled code it has already run - the
address of an object a method embeds, once the GC has moved the object;
the target of a call. QEMU's TCG (8.2.2, Ubuntu 24.04's, which these
tests and many a ThreadOS user run on) translates an x86 instruction
that begins on one page and ends on the next, and a store that reaches
only the second page leaves the translation in place: the old operand
goes on being used. Java on ThreadOS returned an object from where it had
been before the first GC and crashed on it, or threw a MatchException
out of a switch whose table it read through a stale address
(docs/JOURNAL.md). apps/java/patches/qemu-code-patching.patch has HotSpot
follow each store into its code with an atomic or of zero into the byte
before the page - which QEMU does notice - and libc/tests/straddle.c is
that store alone. It writes `movabs $imm, %rax; ret` with its first byte,
or two, the last of a page and its immediate on the next, then writes
another immediate and runs it, 200 times over:

- with the byte before the page touched after each store, the new
  immediate runs every time: from the program's thread, and from another
  thread while that one waits, as a GC thread rewrites a stopped
  program's code;
- an instruction wholly on one page needs nothing;
- without the touch, the old immediate comes back - on this QEMU nearly
  every time (that is what the touch is for: if it ever stops, QEMU has
  been mended and the patch may go);

on one core and on two, and the same program built for this machine
prints the same lines.

Run on its own or through scripts/run_tests.py.
"""

import os
import re
import subprocess
import sys
import tempfile

sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
from ptest import *          # noqa: F401,F403
from ptest import check, summary

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
LINE = re.compile(r"^(~ )?straddle: (.*): (\d+) of (\d+) old$")


def lines(text):
    return [l.strip() for l in text.replace("\r", "").split("\n")
            if LINE.match(l.strip())]


def host(work):
    """straddle built for this machine and run on its processor: its
    lines, or None when it does not build"""
    exe = os.path.join(work, "straddle-host")
    src = os.path.join(ROOT, "libc", "tests", "straddle.c")
    if subprocess.run(["gcc", "-O2", "-w", "-pthread", "-o", exe,
                       src]).returncode:
        return None
    p = subprocess.run([exe], capture_output=True, text=True, timeout=60)
    return lines(p.stdout)


def one(cpus, want):
    work = tempfile.mkdtemp()
    disk = os.path.join(work, "disk.img")
    with open(disk, "wb") as fh:
        fh.truncate(16 * 1024 * 1024)
    q = Qemu(KERNEL, INITRD, disk, serial=os.path.join(work, "s.log"),
             cpus=cpus if cpus > 1 else None, append="nodesktop")
    try:
        q.wait_serial("The 64-bit system is ready", timeout=90)
        out = q.command("run straddle", "[straddle] done, exit code",
                        timeout=120, line=True)
    finally:
        q.close()
    got = lines(out)
    ours = [l for l in got if not l.startswith("~")]
    stale = {LINE.match(l).group(2): int(LINE.match(l).group(3))
             for l in got if l.startswith("~")}
    check(f"({cpus} core(s)) straddle ran and ended with code 0",
          "[straddle] done, exit code 0" in out)
    touched = [l for l in ours if "touched" in l and "not touched" not in l]
    check(f"({cpus} core(s)) with the byte before the page touched after "
          f"each store, the new immediate ran every time ({touched})",
          len(touched) == 3 and all(l.endswith(" 0 of 200 old")
                                    for l in touched))
    whole = [l for l in ours if "wholly" in l]
    check(f"({cpus} core(s)) an instruction wholly on one page needs no "
          f"touch ({whole})",
          len(whole) == 2 and all(l.endswith(" 0 of 200 old") for l in whole))
    if want is not None:
        check(f"({cpus} core(s)) the lines are the ones straddle prints "
              f"built for this machine", ours == want)
    # What the touch is there for. Not a property of ThreadOS - of the
    # emulator under it - so it is said, not required.
    print(f"    ({cpus} core(s)) without the touch, QEMU ran the old "
          f"immediate: {stale}")
    return stale


def main():
    print("--- code rewritten across a page boundary ---")
    work = tempfile.mkdtemp()
    want = host(work)
    if want is not None:
        want = [l for l in want if not l.startswith("~")]
    for cpus in (1, 2):
        one(cpus, want)
    return summary()


sys.exit(main())
