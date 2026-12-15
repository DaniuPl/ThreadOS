#!/usr/bin/env python3
"""ThreadOS test: memory a program says what may be done with.

Java's virtual machine is built on mprotect(2): a guard zone under
every thread's stack, a page it makes unreadable when it wants every
thread to stop, reservations of address space taken PROT_NONE and
committed piece by piece with mmap(MAP_FIXED), and taken back the same
way. ThreadOS used to take all of it and do none of it: every page of
the mapping area stayed readable and writable, MAP_FIXED was refused,
and only memory asked for executable from the start could run.

libc/tests/mprot.c does each of those on a small scale and prints what
every touch did - a value read, or a SIGSEGV with its address (relative
to the range) and its si_code - and the kernel's word is kept per
address space (kernel64/vprot64.c), so a fork, a thread and a range
given back and taken again are in it too. The program is plain C and is
built on this machine against glibc first: Linux's answers are the ones
ThreadOS has to give, line for line.

It runs on two cores, so that a page a thread is to fault on was not
left open in another core's TLB, and with 512 MiB of memory: a gigabyte
reserved, given back and taken again must cost nothing until touched
(the C library used to clear a reused range by writing it).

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
from ptest import check, summary, make_iso64

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
PROMPT = "thread64>"


def host_mprot(work):
    """mprot built against this machine's glibc and run: its lines and
    exit code, or None when it does not build"""
    exe = os.path.join(work, "mprot-host")
    src = os.path.join(ROOT, "libc", "tests", "mprot.c")
    if subprocess.run(["gcc", "-O2", "-w", "-pthread", "-o", exe,
                       src]).returncode:
        return None
    p = subprocess.run([exe], cwd=work, capture_output=True, text=True,
                       timeout=120)
    return p.stdout.splitlines() + p.stderr.splitlines(), p.returncode


def run(q, command, timeout):
    """A program from the kernel's shell: what it printed, the exit code"""
    name = command.split()[1]
    seen = len(q.serial())
    q.type_line(command)
    out = q.wait_after(seen, f"[{name}] done, exit code", timeout, line=True)
    m = re.search(r"\[%s\] done, exit code (-?\d+)" % re.escape(name), out)
    lines = [l.strip("\r") for l in out.replace("\r", "").split("\n")]
    body = [l for l in lines[1:] if l and not l.startswith(
            (f"[{name}]", "[kernel]", "[ OK ]", "[ !! ]", PROMPT))]
    return body, int(m.group(1)) if m else None, out


def main():
    work = tempfile.mkdtemp()
    try:
        host = host_mprot(work)
        check("mprot builds and runs on this machine against glibc",
              host is not None)
        if host is None:
            return summary()
        want, host_code = host
        check(f"and there it ends with 'mprot: done' and code 0 "
              f"(code {host_code})",
              host_code == 0 and want and want[-1] == "mprot: done")

        iso = os.path.join(work, "t.iso")
        check("the disc with the 64-bit kernel builds",
              make_iso64(os.path.join(work, "iso"), iso))
        q = Qemu(KERNEL, INITRD, cdrom=iso,
                 serial=os.path.join(work, "serial.log"),
                 qemu="qemu-system-x86_64", cpus=2, ram_mib=512)
        try:
            q.wait_serial(PROMPT, timeout=90)
            got, code, raw = run(q, "run mprot", 180)
        finally:
            q.close()

        # The claims one by one, so that a failure says which
        def said(prefix):
            return next((l for l in got if l.startswith(prefix)), None)

        def same(prefix, what):
            w = next((l for l in want if l.startswith(prefix)), None)
            g = said(prefix)
            check(f"{what}: '{g}' (Linux: '{w}')", w is not None and g == w)

        same("read page 0:", "a PROT_NONE reservation faults on a read, "
             "at the byte touched, as SEGV_ACCERR")
        same("write page 2:", "and on a write")
        same("read page 1, its data kept:",
             "a page made PROT_NONE and opened again keeps its data")
        same("write page 1: fault", "a read-only page faults on a write")
        same("write its second page:",
             "a page written before it was made read-only faults on a write")
        same("MAP_FIXED commit of pages 4-7:",
             "mmap(MAP_FIXED) commits a piece of a reservation where asked")
        same("read page 8:", "and the rest of the reservation still faults")
        same("read page 4:", "MAP_FIXED PROT_NONE over it takes it back")
        same("read page 7, zeros now:",
             "committed again, it reads zeros")
        same("MAP_FIXED over memory in use:",
             "MAP_FIXED over memory in use leaves zeros where it lands, "
             "and the pages around it as they were")
        calls = [l for l in got if l.startswith("call it:")]
        wcalls = [l for l in want if l.startswith("call it:")]
        check(f"data made executable by mprotect runs; made writable alone "
              f"again it faults at the function; RWX it runs again "
              f"({calls}; Linux: {wcalls})", calls == wcalls)
        same("fork: the child", "a forked child inherits the guard page and "
             "its own read-only page faults")
        same("fork: the parent's page after",
             "the child's mprotect leaves the parent's page writable")
        same("thread: the byte below its stack:",
             "a thread's stack has a guard page below it")
        same("thread: a guard page lower down:",
             "four pages of it, as pthread_attr_setguardsize asked")
        same("a range with guards given back, taken again:",
             "a range given back with guards in it is ordinary memory, "
             "zeros, when it is handed out again")
        same("an address asked for, free:", "a free address asked for is given")
        same("a gigabyte taken again RW:",
             "a gigabyte reserved, given back and taken again costs no "
             "memory until it is touched")
        same("its middle page reads zero:",
             "and the page that was written in it reads zero")

        # And the whole of it
        first = next((i for i in range(max(len(got), len(want)))
                      if i >= len(got) or i >= len(want) or got[i] != want[i]),
                     None)
        check(f"mprot prints on ThreadOS exactly what it prints on Linux "
              f"({len(got)} lines, {len(want)} there"
              + ("" if first is None else
                 f"; first difference at line {first + 1}: "
                 f"'{got[first] if first < len(got) else ''}' against "
                 f"'{want[first] if first < len(want) else ''}'") + ")",
              first is None)
        check(f"and ends with code 0 (got {code})", code == 0)
        check("no fault the program did not expect, and nothing killed",
              "unexpected fault" not in raw and "killed" not in raw)
    finally:
        shutil.rmtree(work, ignore_errors=True)
    return summary()


sys.exit(main())
