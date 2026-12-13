#!/usr/bin/env python3
"""ThreadOS test: exec in a program that has other threads, 64-bit kernel.

exec replaced the address space of the thread that called it and freed
the old one - while the program's other threads still ran in it. They
went on in freed page tables, on frames the kernel was handing out
again, and when the program ended each of them freed the old space a
second time. A thread other than the first one calling exec was worse
still: the new image ran as a thread nobody waits for, and the program's
parent saw it end when the old first thread was stopped.

execthr shows both from inside (libc/tests/execthr.c): the old image's
other thread writes into a pipe the new image inherits, and the new
image counts what arrives after it has started - nothing, if the old
threads are gone. It also says whether its thread is now the program's
first, as Linux makes the thread that execs. It is built on this
machine against glibc and run here too: the outputs have to agree line
for line, and the program ends with the new image's code, 7. A third
way has two threads exec at the same moment: the second one into the
kernel has already been told to end by the first, and has to give way
- were it to wait for the first to end, as the first waits for it, the
program would hang there for good. That race wants two cores, and is
run a few times on four. A fourth has the other thread fork a child and
then wait for a pipe nobody writes to, with no end in sight: exec has
to wake it to end it, and the child, a child of a thread exec ended,
has to be the new image's to wait for.

execsys64 (user64/) does the same with a thread of the kernel's own
kind (SYS64_THREAD), which is waited for like a child: the thread exec
ends must leave no exit record for the new image's wait to collect,
and no line saying a program has ended.

Once on four cores, where the old thread runs beside the exec, and
once on one, where it runs whenever the exec gives the core up.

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
MODES = ("main", "thread", "both", "fork")
# Two execs at once: runs of it on the machine of four cores
RACES = 4
# What execsys64 prints, from the old image's last line on - besides
# the old thread's "still here", which may come before the exec
SYS_WANT = {
    "main": ["the first thread execs while the other runs"],
    "thread": ["the other thread execs while the first runs"],
}
for _m in SYS_WANT:
    SYS_WANT[_m] += [f"new image ({_m}): started",
                     "new image: wait finds no child: yes",
                     "new image: ends with 7"]


def host_output(work):
    """execthr built and run against this machine's glibc: per mode, the
    lines it printed and its exit code"""
    exe = os.path.join(work, "execthr")
    src = os.path.join(ROOT, "libc", "tests", "execthr.c")
    if subprocess.run(["gcc", "-O2", "-w", "-pthread", "-o", exe, src]).returncode:
        return None
    out = {}
    for mode in MODES:
        p = subprocess.run([exe, mode], cwd=work, capture_output=True,
                           text=True, timeout=60)
        out[mode] = (p.stdout.splitlines(), p.returncode)
    return out


def run(q, command, timeout):
    """A program from the kernel's shell; what it printed, the exit code"""
    seen = len(q.serial())
    q.type_line(command)
    name = command.split()[1]
    # To the end of the shell's line: the exit code is on it
    out = q.wait_after(seen, f"[{name}] done, exit code", timeout, line=True)
    m = re.search(r"\[%s\] done, exit code (-?\d+)" % re.escape(name), out)
    lines = [l.strip("\r") for l in out.replace("\r", "").split("\n")]
    body = [l for l in lines[1:] if l and not l.startswith(
            (f"[{name}]", "[kernel]", "[ OK ]", "[ !! ]", PROMPT))]
    return body, int(m.group(1)) if m else None, out


def tasks_named(q, name):
    """How many tasks 'ps' lists with this name"""
    return sum(1 for l in q.ps().split("\n")
               if re.search(r"\b%s\b" % name, l))


def ends(raw):
    """Every 'has ended' line of the kernel's in a run: name and code"""
    return re.findall(r"process '([^']*)' has ended \(code (-?\d+)\)", raw)


def no_leftovers(q, cpus, what, threads_before, name):
    check(f"{cpus} core(s), {what}: no task of the program is left once "
          f"it has ended (ps lists {threads_before} 'thread' task(s) "
          f"before, {tasks_named(q, 'thread')} after; "
          f"{tasks_named(q, name)} '{name}')",
          tasks_named(q, "thread") == threads_before and
          tasks_named(q, name) == 0)


def one_machine(work, want, cpus):
    iso = os.path.join(work, f"t{cpus}.iso")
    slog = os.path.join(work, f"serial{cpus}.log")
    disk = os.path.join(work, f"disk{cpus}.img")
    with open(disk, "wb") as fh:
        fh.write(b"\0" * DISK_SIZE)
    check(f"the disc with the 64-bit kernel builds ({cpus} core(s))",
          make_iso64(os.path.join(work, f"iso{cpus}"), iso))
    q = Qemu(KERNEL, INITRD, cdrom=iso, serial=slog, disk=disk, sata=True,
             qemu="qemu-system-x86_64", cpus=cpus if cpus > 1 else None)
    try:
        q.wait_serial(PROMPT, timeout=90)
        # ACPICA's 'ACPI: ...' lines must not land among execthr's
        q.wait_acpica()
        q.wait_serial("] Disk ", timeout=30)
        threads_before = tasks_named(q, "thread")
        runs = [m for m in MODES if m != "both"] + \
               ["both"] * (RACES if cpus > 1 else 1)
        for n, mode in enumerate(runs):
            lines, wcode = want[mode]
            what = mode if mode != "both" or cpus == 1 else \
                f"both, run {runs[:n + 1].count('both')} of {RACES}"
            got, code, raw = run(q, f"run execthr {mode}", timeout=60)
            first = next((i for i, (w, g) in enumerate(zip(lines, got))
                          if w != g), None)
            where = (f"first difference: glibc {lines[first]!r}, ThreadOS "
                     f"{got[first]!r}" if first is not None else
                     f"glibc {len(lines)} lines, ThreadOS {len(got)}")
            check(f"{cpus} core(s), {what}: execthr prints exactly what "
                  f"glibc's build prints ({where})", got == lines)
            check(f"{cpus} core(s), {what}: the program ends with the new "
                  f"image's code, {wcode} (got {code})", code == wcode)
            # the child the other thread forked is a process of its own:
            # its end is reported, before the new image's wait returns
            want_ends = ([("child", "5")] if mode == "fork" else []) + \
                [("execthr", str(wcode))]
            after = ", after its child's" if mode == "fork" else ""
            check(f"{cpus} core(s), {what}: its end is reported once, with "
                  f"{wcode}{after} (ends reported: {ends(raw)})",
                  ends(raw) == want_ends)
            check(f"{cpus} core(s), {what}: nothing was killed and no CPU "
                  "exception was taken on the way",
                  "killed" not in raw and "CPU EXCEPTION" not in raw)
            if code is None:
                return              # a run that never ended holds the shell
            no_leftovers(q, cpus, what, threads_before, "execthr")
        for mode, lines in SYS_WANT.items():
            got, code, raw = run(q, f"run execsys64 {mode}", timeout=60)
            start = f"new image ({mode}): started"
            late = got[got.index(start):].count("old image: still here") \
                if start in got else None
            check(f"{cpus} core(s), execsys64 {mode}: the old image's "
                  f"thread says nothing once the new image has started "
                  f"({late} line(s) after it)", late == 0)
            said = [l for l in got if l != "old image: still here"]
            check(f"{cpus} core(s), execsys64 {mode}: it prints what it "
                  f"should, its wait finding no child ({said})",
                  said == lines)
            check(f"{cpus} core(s), execsys64 {mode}: the program ends with "
                  f"7 (got {code})", code == 7)
            check(f"{cpus} core(s), execsys64 {mode}: its end is the only "
                  f"one reported - none for the thread exec ended "
                  f"(ends reported: {ends(raw)})",
                  ends(raw) == [("execsys64", "7")])
            check(f"{cpus} core(s), execsys64 {mode}: nothing was killed "
                  "and no CPU exception was taken on the way",
                  "killed" not in raw and "CPU EXCEPTION" not in raw)
            if code is None:
                return
            no_leftovers(q, cpus, f"execsys64 {mode}", threads_before,
                         "execsys64")
        # And the kernel's own shell still answers: the words come back
        # in the echo of the keys typed, then in the shell's answer
        seen = len(q.serial())
        q.type_line("echo still here")
        end = time.time() + 20
        while q.serial()[seen:].count("still here") < 2 and \
                time.time() < end:
            time.sleep(0.3)
        check(f"{cpus} core(s): the system goes on afterwards",
              q.serial()[seen:].count("still here") >= 2)
    finally:
        q.close()


def main():
    reason = no64()
    if reason:
        print("SKIPPED: " + reason)
        return summary()

    work = tempfile.mkdtemp()
    try:
        host = host_output(work)
        check("execthr builds and runs against glibc on this machine",
              host is not None)
        if host is None:
            return summary()
        # The reference itself says what is being held to: no byte from
        # the old image after exec through a pipe that works, the
        # exec'ing thread the program's first, the new image's code -
        # and in 'both' one new image, not two
        for mode in MODES:
            lines, code = host[mode]
            check(f"(glibc, {mode}: the old image wrote nothing after exec, "
                  f"the thread is the first, one new image, the code is 7)",
                  "new image: bytes written by the old image after exec: 0"
                  in lines and
                  "new image: the inherited pipe works: yes" in lines and
                  "new image: its thread is the program's first: yes"
                  in lines and
                  sum(l.startswith("new image (") for l in lines) == 1 and
                  (mode != "fork" or "new image: wait collects the child "
                   "the other thread forked, code 5" in lines) and
                  code == 7)
        one_machine(work, host, 4)
        one_machine(work, host, 1)
    finally:
        shutil.rmtree(work, ignore_errors=True)
    return summary()


sys.exit(main())
