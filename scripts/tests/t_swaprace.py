#!/usr/bin/env python3
"""ThreadOS test: a program's threads at work while its pages go to disk.

t_swap64 sends a program's pages to the swap file and back with one
thread running. Here libc/tests/swaprace.c runs four threads on four
cores while the memory runs short, in two ways:

  sweep  the program asks for more than the machine has free and its
         threads write all of it, round after round. Threads faulting at
         once had the kernel make room for each of them at once, two
         sweeps over the same page tables: the program died at once, on
         a table of its pages written over (kernel64/task64.c).
  hot    writers that own a few pages and do nothing but write them,
         while another process sweeps more memory than is free. The
         kernel took a page being written, copied it to disk while its
         writer's core still reached it, and only then made the cores
         forget it: writes landed after the copy and were lost, and the
         freed frame was still being written (kernel64/paging64.c).

Each page says whose it is and how many times it was written; the
program checks every read against what the thread wrote last, finds
fresh pages all zeros and, at the end, reads every page once more.
swaprace is plain portable C and runs on this machine against glibc
first, where it has to pass: what it checks is the program's claim, not
ThreadOS's. On ThreadOS the threads have to have run on more than one
core, and the kernel has to have really sent pages to disk and fetched
them back - without that the race was never run.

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

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
PROMPT = "thread64>"
# As t_swap64: the initrd takes much of a small machine, and what the
# program asks for is reckoned from what 'mem' says is free
RAM_MIB = 128
OVER_MIB = 5
THREADS = 4
ROUNDS = 3


def host_run(work):
    """swaprace built against this machine's glibc: what it says"""
    exe = os.path.join(work, "swaprace")
    src = os.path.join(ROOT, "libc", "tests", "swaprace.c")
    if subprocess.run(["gcc", "-O2", "-w", "-pthread", "-o", exe,
                       src]).returncode:
        return None, ""
    p = subprocess.run([exe, "32", str(THREADS), str(ROUNDS)], cwd=work,
                       capture_output=True, text=True, timeout=120)
    return p.returncode, p.stdout


def swap_line(text):
    m = re.search(r"Swap: (\d+)/\d+ pages on disk "
                  r"\(evicted (\d+), fetched (\d+)\)", text)
    return tuple(int(g) for g in m.groups()) if m else None


def main():
    print("--- a program's threads while its pages go to disk ---")

    reason = no64()
    if reason:
        print("SKIPPED: " + reason)
        return 0

    work = tempfile.mkdtemp()
    try:
        code, out = host_run(work)
        print(out)
        check(f"glibc: swaprace finds every write it made (exit {code})",
              code == 0 and "swaprace: ok" in out
              and ", 0 lost, 0 fresh pages not empty" in out)

        iso = os.path.join(work, "t.iso")
        check("the disc with the 64-bit kernel builds",
              make_iso64(os.path.join(work, "iso"), iso))
        if not os.path.exists(iso):
            return summary()
        disk = os.path.join(work, "disk.img")
        with open(disk, "wb") as fh:
            fh.truncate(64 * 1024 * 1024)

        q = Qemu(KERNEL, INITRD, cdrom=iso, serial=os.path.join(work, "s.log"),
                 disk=disk, sata=True, ram_mib=RAM_MIB, cpus=THREADS,
                 qemu="qemu-system-x86_64")
        try:
            start = q.wait_serial_line("Page swapping:", timeout=90)
            check("the swap file was created on the disk",
                  re.search(r"Page swapping: \d+ KiB on the disk", start)
                  is not None)
            q.wait_serial(PROMPT, timeout=30)
            time.sleep(1)

            m = re.search(r"\((\d+) KiB free\)",
                          q.command("mem", PROMPT, timeout=20))
            free_kib = int(m.group(1)) if m else RAM_MIB * 1024
            request = -(-free_kib // 1024) + OVER_MIB

            seen = len(q.serial())
            q.type_line(f"run swaprace {request} {THREADS} {ROUNDS}")
            # To the end of the shell's line: the exit code is on it
            out = q.wait_after(seen, "[swaprace] done, exit code", 900,
                               line=True)
            out = out.replace("\r", "")
            print(out)
            m = re.search(r"\[swaprace\] done, exit code (-?\d+)", out)
            code = int(m.group(1)) if m else None

            check(f"the program asked for more than the machine had free "
                  f"({request} MiB, {free_kib} KiB free)",
                  m is not None and f"swaprace: {request * 256 // THREADS * THREADS} "
                  f"pages ({request} MiB) written by {THREADS} threads" in out)
            lost = re.search(r"swaprace: (\d+) of (\d+) reads found what was "
                             r"written, (\d+) lost, (\d+) fresh pages not "
                             r"empty", out)
            check(f"no thread lost a write while its pages went to disk and "
                  f"back ({lost.group(0) if lost else None})",
                  lost is not None and lost.group(1) == lost.group(2)
                  and lost.group(3) == "0")
            check("no fresh page held another page's writes",
                  lost is not None and lost.group(4) == "0")
            last = re.search(r"the last look found (\d+) of (\d+) pages as "
                             r"written", out)
            check(f"at the end every page held its last write "
                  f"({last.group(0) if last else None})",
                  last is not None and last.group(1) == last.group(2))
            check(f"swaprace ended well (exit {code})",
                  "swaprace: ok" in out and code == 0)
            check("no thread was killed on the way",
                  "killed" not in out and "exception 14" not in out)
            cores = re.search(r"^swaprace: workers ran on cores([ \d]*)$",
                              out, re.M)
            cores = [int(c) for c in cores.group(1).split()] if cores else []
            check(f"the threads ran on more than one core ({cores})",
                  len(cores) >= 2)

            # Without this the race was never run: the pages have to
            # have gone to disk and come back, many of them
            stats = swap_line(q.command("mem", PROMPT, timeout=20))
            check(f"the kernel sent pages to disk and fetched them back "
                  f"(in use, evicted, fetched: {stats})",
                  stats is not None and stats[1] > 2000 and stats[2] > 2000)
            check("once the program ends the swap file is empty",
                  stats is not None and stats[0] == 0)

            # hot: a program whose few pages are all being written, while
            # another process makes the memory run short
            seen = len(q.serial())
            q.type_line(f"run swaprace hot {request}")
            # To the end of the shell's line: the exit code is on it
            out = q.wait_after(seen, "[swaprace] done, exit code", 900,
                               line=True)
            out = out.replace("\r", "")
            print(out)
            m = re.search(r"\[swaprace\] done, exit code (-?\d+)", out)
            code = int(m.group(1)) if m else None
            check(f"hot: the other process pushed {request} MiB through, "
                  f"more than the machine had free, and ended well",
                  f"hot: the other process pushed {request} MiB through and "
                  f"ended with 0" in out and "press: ok" in out)
            lost = re.search(r"hot: (\d+) of (\d+) reads found what was "
                             r"written, (\d+) lost, (\d+) fresh pages not "
                             r"empty", out)
            check(f"hot: no write was lost by the threads whose pages were "
                  f"taken as they wrote ({lost.group(0) if lost else None})",
                  lost is not None and lost.group(1) == lost.group(2)
                  and lost.group(3) == "0" and lost.group(4) == "0")
            check("hot: at the end every page held its last write",
                  "hot: the last look found 32 of 32 pages as written" in out)
            check(f"hot: swaprace ended well (exit {code})",
                  "hot: ok" in out and code == 0 and "killed" not in out)
            cores = re.search(r"^hot: writers ran on cores([ \d]*)$", out,
                              re.M)
            cores = [int(c) for c in cores.group(1).split()] if cores else []
            check(f"hot: the writers ran on more than one core ({cores})",
                  len(cores) >= 2)
            after = swap_line(q.command("mem", PROMPT, timeout=20))
            check(f"hot: pages went to disk and came back meanwhile "
                  f"({stats} -> {after})",
                  stats is not None and after is not None
                  and after[1] - stats[1] > 2000
                  and after[2] - stats[2] > 2000 and after[0] == 0)

            # The words come back at once in the echo of the keys
            # typed: twice, then - the shell's answer to the line has
            # them too
            seen = len(q.serial())
            q.type_line("echo still here")
            end = time.time() + 20
            while q.serial()[seen:].count("still here") < 2 and \
                    time.time() < end:
                time.sleep(0.3)
            check("the system goes on afterwards",
                  q.serial()[seen:].count("still here") >= 2)
        finally:
            q.close()
    finally:
        shutil.rmtree(work, ignore_errors=True)

    return summary()


if __name__ == "__main__":
    sys.exit(main())
