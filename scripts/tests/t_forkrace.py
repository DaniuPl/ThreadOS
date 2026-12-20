#!/usr/bin/env python3
"""ThreadOS test: a program's other threads at work while one forks.

Weft died now and then as it started, in musl's malloc, with a heap
that made no sense. Weft starts its helpers with posix_spawn from a
program that already runs a dozen threads, on every core - and each of
four faults found on the way there is one mode of libc/tests/forkrace.c:

  touch  threads read the same fresh page at nearly the same moment. A
         core that lost the race to bring it found the page there by the
         time it looked; the kernel took the fault for one it could not
         explain and killed the program (kernel64/isr64.c).
  count  threads count in their own slots of shared pages while the main
         thread forks. The shootdown that takes write permission away
         never reached the highest core, which went on writing into the
         frame that became the child's: the thread lost its own writes
         (kernel/tlb.c).
  peek   both sides of each fork write the same pages while the parent's
         other threads read them. A split page gave its old frame up
         before the parent's cores had forgotten it, the child took the
         frame for its own, and the parent's readers read the child's
         memory (kernel64/paging64.c).
  spawn  threads map memory and set signal handlers while the main one
         forks and spawns. The C library's lock, held by one of them at
         the moment of the fork, stayed held in the child for good; the
         child hung on it, and the parent waiting for its exec with it
         (libc/overlay/src/threados/syscall.c). The program's own
         watchdog ends it after 30 s without progress and says where.
  tls    a thread starts 4000 threads eight at a time, and forks
         125 children, while a thread on each other core yields in a
         loop, as a Java VM's spinning threads do; each new thread and
         child uses errno and a __thread variable at once. A thread is
         ready to run before its creator has given it its thread
         pointer, and a yielding core that switched one in then loaded
         none: it went to ring 3 without one and died at its first use
         of it (kernel64/task64.c, trampoline).

forkrace is plain portable C and runs on this machine against glibc
first, where every mode has to pass: what it checks is the program's
claim, not ThreadOS's. On ThreadOS the threads have to have run on more
than one core, and in peek the child on another core than the parent's
writer - a race that ran on one core proved nothing. spawn runs once
more on a single core, where the child's copy of a held lock had no
other core to wait for.

The same program runs on the ARM64 kernel too (when it is built): its
fork is its own, its C library the same overlay. There two threads
writing to one page shared since a fork ended the program - the second,
finding the page split by the first while it waited, took that for a
fault (kernelarm64/mmu.c).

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
from ptest import check, summary, make_iso64, no64
from ptest import arm64_boot, ARM64_INITRD, ARM64_READY

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
PROMPT = "thread64>"
MODES = ["touch", "count", "peek", "spawn", "tls"]
# tls has not been run on the ARM64 kernel yet: its threads are made by
# kernelarm64/proc.c, not by the code tls was written against
ARM_MODES = ["touch", "count", "peek", "spawn"]


def host_runs(work):
    """forkrace built against this machine's glibc: what each mode says"""
    exe = os.path.join(work, "forkrace")
    src = os.path.join(ROOT, "libc", "tests", "forkrace.c")
    if subprocess.run(["gcc", "-O2", "-w", "-pthread", "-o", exe,
                       src]).returncode:
        return None
    said = {}
    for mode in MODES:
        p = subprocess.run([exe, mode], cwd=work, capture_output=True,
                           text=True, timeout=120)
        said[mode] = (p.returncode, p.stdout)
    return said


def run(q, mode, timeout):
    """'run forkrace <mode>' in the kernel's shell: its lines and exit code"""
    seen = len(q.serial())
    q.type_line(f"run forkrace {mode}")
    # To the end of the shell's line: the exit code is on it
    out = q.wait_after(seen, "[forkrace] done, exit code", timeout, line=True)
    out = out.replace("\r", "")
    m = re.search(r"\[forkrace\] done, exit code (-?\d+)", out)
    return out, int(m.group(1)) if m else None


def cores_of(out, mode):
    m = re.search(r"^%s: workers ran on cores([ \d]*)$" % mode, out, re.M)
    return [int(c) for c in m.group(1).split()] if m else []


def four_cores(work):
    iso = os.path.join(work, "t4.iso")
    check("the disc with the 64-bit kernel builds (4 cores)",
          make_iso64(os.path.join(work, "iso4"), iso))
    q = Qemu(KERNEL, INITRD, cdrom=iso, serial=os.path.join(work, "s4.log"),
             qemu="qemu-system-x86_64", cpus=4)
    try:
        q.wait_serial(PROMPT, timeout=90)
        time.sleep(1)

        out, code = run(q, "touch", 180)
        cores = cores_of(out, "touch")
        check(f"touch: every thread's first read of a page found it empty "
              f"and every write is there (exit {code})",
              "touch: 16384 of 16384 writes found, 0 fresh pages not empty"
              in out and "forkrace: touch ok" in out and code == 0)
        check("touch: no thread was killed for a page another core brought",
              "killed" not in out and "exception 14" not in out)
        check(f"touch: the threads ran on more than one core ({cores})",
              len(cores) >= 2)

        out, code = run(q, "count", 300)
        cores = cores_of(out, "count")
        check(f"count: no thread lost a write of its own over 300 forks, "
              f"and no write crossed between parent and child (exit {code})",
              "count: 300 of 300 children saw their own snapshot, 0 wrong"
              in out and "forkrace: count ok" in out and code == 0)
        check(f"count: the counting threads ran on the highest core too, "
              f"the one the shootdown left out ({cores})", 3 in cores)

        out, code = run(q, "peek", 300)
        apart = re.search(r"child wrote on another core than the parent in "
                          r"(\d+) of (\d+) forks", out)
        check(f"peek: the parent's readers never read the child's memory, "
              f"over 400 forks (exit {code})",
              "peek: 400 of 400 children ended, 0 wrong (the readers read)"
              in out and "forkrace: peek ok" in out and code == 0)
        check(f"peek: the child and the parent's writer ran at the same time "
              f"on different cores ({apart.group(0) if apart else None})",
              apart is not None and int(apart.group(1)) >= 200)

        out, code = run(q, "spawn", 240)
        check(f"spawn: 200 children forked and spawned while threads held "
              f"the library's lock, every one came back (exit {code})",
              "spawn: 200 of 200 children ended with 7 (100 spawned, "
              "100 forked)" in out and "forkrace: spawn ok" in out
              and code == 0)
        check("spawn: no child hung on a lock it was born holding",
              "stuck at child" not in out)
        check(f"spawn: the threads ran on more than one core "
              f"({cores_of(out, 'spawn')})", len(cores_of(out, "spawn")) >= 2)

        out, code = run(q, "tls", 300)
        check(f"tls: 4000 threads, started eight at a time, each found its "
              f"own thread block at its first instruction (exit {code})",
              "tls: 4000 of 4000 threads found their own thread block, "
              "0 wrong" in out and "forkrace: tls ok" in out and code == 0)
        check("tls: and the 125 children forked meanwhile the forking "
              "thread's", "tls: 125 of 125 children found theirs" in out)
        check("tls: no thread was killed for a thread pointer it was "
              "not given", "killed" not in out and "exception 14" not in out)
        for line in out.splitlines():
            if "exception" in line or "killed" in line:
                print("      " + line.strip())
        check(f"tls: the threads ran on more than one core "
              f"({cores_of(out, 'tls')})", len(cores_of(out, "tls")) >= 2)
        check("tls: a thread yielded on each of the 3 other cores",
              "tls: 3 threads yielded on the other cores" in out)

        # The words come back at once in the echo of the keys typed:
        # twice, then - the shell's answer to the line has them too
        seen = len(q.serial())
        q.type_line("echo still here")
        end = time.time() + 20
        while q.serial()[seen:].count("still here") < 2 and \
                time.time() < end:
            time.sleep(0.3)
        check("4 cores: the system goes on afterwards",
              q.serial()[seen:].count("still here") >= 2)
    finally:
        q.close()


def one_core(work):
    iso = os.path.join(work, "t1.iso")
    check("the disc with the 64-bit kernel builds (1 core)",
          make_iso64(os.path.join(work, "iso1"), iso))
    q = Qemu(KERNEL, INITRD, cdrom=iso, serial=os.path.join(work, "s1.log"),
             qemu="qemu-system-x86_64")
    try:
        q.wait_serial(PROMPT, timeout=90)
        time.sleep(1)
        out, code = run(q, "spawn", 240)
        check(f"1 core: spawn: all 200 children came back (exit {code})",
              "spawn: 200 of 200 children ended with 7 (100 spawned, "
              "100 forked)" in out and "forkrace: spawn ok" in out
              and code == 0)
        check("1 core: spawn: no child hung on a lock it was born holding",
              "stuck at child" not in out)
    finally:
        q.close()


def arm_run(mode, cores):
    """forkrace on the ARM64 kernel (run= on its command line): what it
    printed and its exit code"""
    said = arm64_boot(cores=cores, mib=512, initrd=ARM64_INITRD, timeout=240,
                      append="run=forkrace," + mode)
    start = re.search(r"^\[proc\] forkrace started, pid \d+$", said, re.M)
    end = re.search(r"^\[proc\] forkrace \(pid \d+\) ended with code "
                    r"(-?\d+)$", said, re.M)
    body = said[start.end():end.end()] if start and end else said
    return body, int(end.group(1)) if end else None


def arm64():
    """The same program on the ARM64 kernel, whose fork is its own
    (kernelarm64/mmu.c) and whose C library is the same overlay"""
    if not os.path.exists(ARM64_INITRD):
        print("(no ARM64 initrd - make kernelarm64 - so not on ARM64)")
        return
    print("--- on the ARM64 kernel ---")
    want = {
        "touch": "touch: 16384 of 16384 writes found, 0 fresh pages not empty",
        "count": "count: 300 of 300 children saw their own snapshot, 0 wrong",
        "peek": "peek: 400 of 400 children ended, 0 wrong (the readers read)",
        "spawn": "spawn: 200 of 200 children ended with 7 (100 spawned, "
                 "100 forked)",
    }
    for mode in ARM_MODES:
        out, code = arm_run(mode, 4)
        # Two threads writing to one page shared since a fork: the second,
        # finding it split, was taken for a fault and ended the program
        check(f"ARM64, 4 cores: {mode} passes (exit {code})",
              want[mode] in out and f"forkrace: {mode} ok" in out
              and code == 0)
        check(f"ARM64, 4 cores: {mode}: no fault ended it",
              "permission fault" not in out and "Stopped after a fault"
              not in out)
        check(f"ARM64, 4 cores: {mode}: the threads ran on more than one "
              f"core ({cores_of(out, mode)})", len(cores_of(out, mode)) >= 2)
        if mode == "peek":
            apart = re.search(r"in (\d+) of 400 forks", out)
            check(f"ARM64, 4 cores: peek: the child and the parent's writer "
                  f"wrote at the same time in "
                  f"{apart.group(1) if apart else None} forks",
                  apart is not None and int(apart.group(1)) >= 50)
    out, code = arm_run("spawn", 1)
    check(f"ARM64, 1 core: spawn: all 200 children came back (exit {code})",
          want["spawn"] in out and code == 0 and "stuck at child" not in out)


def main():
    reason = no64()
    if reason:
        print("SKIPPED: " + reason)
        return summary()

    work = tempfile.mkdtemp()
    try:
        host = host_runs(work)
        check("forkrace builds against glibc on this machine",
              host is not None)
        if host is None:
            return summary()
        for mode in MODES:
            code, out = host[mode]
            check(f"glibc: forkrace {mode} passes on Linux, so its checks "
                  f"hold of a correct system (exit {code})",
                  code == 0 and f"forkrace: {mode} ok" in out)
        four_cores(work)
        one_core(work)
        arm64()
    finally:
        shutil.rmtree(work, ignore_errors=True)
    return summary()


sys.exit(main())
