#!/usr/bin/env python3
"""ThreadOS smoke test: a C library (musl) and JavaScript (QuickJS),
64-bit kernel.

Up to now every ThreadOS program carried what little of a C library it
needed with it. musl is the real thing - stdio, malloc, strtod, printf
with every format, files, errno, fork and wait - built unchanged, with
only its system calls translated into ThreadOS's (libc/). On top of it
runs the first program nobody wrote for ThreadOS: Fabrice Bellard's
QuickJS, a whole JavaScript engine.

Both are checked from outside:

  libctest is plain portable C. It is built a second time on this
  machine against its own C library (glibc), run here, and the two
  outputs have to agree line for line - printf's rounding, strtod,
  the heap, files (truncating, appending, seeking from the end,
  renaming), errno and its messages, fork and an exit code

  abortwhere crashes three ways - abort() with no handler and with
  one, and a fault - and the line the C library leaves on each
  (libc/overlay/src/threados/crash.c) names the program's functions
  the crash came through, nearest first: their addresses the program
  prints, their sizes the object file's symbol table gives (nm)

  jitmem writes machine code into memory it asked for executable and
  runs it - as a JIT does (JavaScriptCore's): over again, after its
  page was thrown away, a gigabyte of it, a thread's, after fork - and
  memory not asked for so (a mapping, the heap, the stack) does not
  run; built on this machine too, it prints the same there

  memprot gives its memory rights and breaks them - PROT_NONE, read-only,
  a gigabyte reserved shut and a megabyte in it committed and uncommitted
  in place (MAP_FIXED), as HotSpot keeps its heap; a write barrier's
  handler giving a page write back; a fork's child; a thread's guard
  page - and every touch faults, or not, as on this machine

  preadrace reads one file from four threads at once through one
  descriptor with pread, and writes another from four with pwrite,
  checking every byte and that the descriptor's place stays where it
  was put - as HotSpot loads classes out of lib/modules; built on this
  machine too, it prints the same there

  js runs scripts whose output Node.js computes on this machine, and
  has to print exactly the same: number formatting, Unicode strings,
  regular expressions, JSON, sorting, classes, closures, generators,
  promises and timers in Node's order, console.log's formatting of
  objects and arrays - and the console takes lines typed on the
  keyboard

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
from ptest import check, summary, make_iso64, no64, Ext2Image, \
    check_abortwhere, host_jitmem, check_jitmem

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
PROMPT = "thread64>"


def host_libctest(work):
    """libctest built and run against this machine's own C library"""
    exe = os.path.join(work, "libctest")
    src = os.path.join(ROOT, "libc", "tests", "libctest.c")
    if subprocess.run(["gcc", "-O2", "-w", "-o", exe, src, "-lm"]).returncode:
        return None
    run = os.path.join(work, "run")
    os.makedirs(run)
    p = subprocess.run([exe, "arg1"], cwd=run, capture_output=True, text=True)
    return p.stdout.splitlines() + p.stderr.splitlines(), p.returncode


JS_DIR = os.path.join(ROOT, "scripts", "tests", "js")


def node(path):
    """What Node.js prints for a script, or None without Node.js"""
    if not shutil.which("node"):
        return None
    p = subprocess.run(["node", path], capture_output=True, text=True,
                       timeout=60)
    # (split at newlines only: U+2028 is a line break to Python, and
    # just a character to a terminal)
    return [l for l in p.stdout.split("\n") if l]


def wait_after(q, seen, text, timeout):
    """What arrived on the port after 'seen', once it holds the text and
    its line has ended - the same program's earlier end is further back
    in the log, and the exit code is the last thing on the line"""
    return q.wait_after(seen, text, timeout, line=True)


def fetch(q, port, name):
    """A file from the test's HTTP server onto the ThreadOS disk"""
    _, code = run(q, f"run httpget 10.0.2.2 {port} /{name} {name}")
    return code == 0


def run(q, command, timeout=60):
    """A program from the kernel's shell; what it printed, the exit code"""
    seen = len(q.serial())
    q.type_line(command)
    name = command.split()[1]
    out = wait_after(q, seen, f"[{name}] done, exit code", timeout)
    # (the port's log is read as bytes; what programs print is UTF-8)
    out = out.encode("latin1").decode("utf-8", "replace")
    m = re.search(r"\[%s\] done, exit code (-?\d+)" % re.escape(name), out)
    lines = [l.strip("\r") for l in out.replace("\r", "").split("\n")]
    # The echo of the command itself, and the kernel's line at the end
    body = [l for l in lines[1:] if l and not l.startswith(
            (f"[{name}]", "[kernel]", "[ OK ]", "[ !! ]", PROMPT))]
    if os.environ.get("LIBC_DEBUG"):
        print("\n".join(body))
    return body, int(m.group(1)) if m else None


def crashes(q):
    """Where a crash ended a program, in the C library's own words"""
    got, code = run(q, "run abortwhere", timeout=90)
    check_abortwhere("\n".join(got), os.path.join(
        os.path.dirname(os.path.abspath(KERNEL)), "libc64", "abortwhere.o"),
        "nm", "PC", "signal 9")
    check(f"and the program that watched them ends with 0 (got {code})",
          code == 0)


def jit_memory(q, work):
    """Code a program writes and runs, against glibc's build"""
    want = host_jitmem(work)
    got, code = run(q, "run jitmem", timeout=90)
    check_jitmem("PC", got, code, want)


def host_memprot(work):
    """memprot (libc/tests/memprot.c) built against this machine's own C
    library and run: its lines, or None when it does not build"""
    exe = os.path.join(work, "memprot-host")
    src = os.path.join(ROOT, "libc", "tests", "memprot.c")
    if subprocess.run(["gcc", "-O2", "-w", "-pthread", "-o", exe,
                       src]).returncode:
        return None
    p = subprocess.run([exe], cwd=work, capture_output=True, text=True,
                       timeout=120)
    return p.stdout.splitlines() + p.stderr.splitlines()


def mem_rights(q, work):
    """The rights a program gives its memory, against glibc's build: what
    HotSpot reserves PROT_NONE and commits with MAP_FIXED, what a write
    barrier makes read-only, a thread's guard page"""
    want = host_memprot(work)
    check("memprot builds and runs on this machine", want is not None)
    if want is None:
        return
    got, code = run(q, "run memprot", timeout=90)
    diff = [(w, g) for w, g in zip(want, got) if w != g]
    check(f"memprot prints what glibc's build on Linux prints, line for "
          f"line ({len(got)} lines; first differences: {diff[:4]}; "
          f"ThreadOS's last: {got[-3:]})",
          not diff and len(want) == len(got))
    faults = sum(l.count("SIGSEGV at that byte, SEGV_ACCERR") for l in got)
    check(f"and the comparison is not empty: a shut or read-only page "
          f"faulted, where it was touched, {faults} times (14 expected)",
          faults == 14)
    check("a reservation's piece committed and uncommitted in place "
          "(MAP_FIXED), as HotSpot's heap",
          "a gigabyte PROT_NONE; a megabyte in it committed with "
          "MAP_FIXED: there" in got and
          "committed again: there, and it reads zeros" in got)
    check("a fork's child has the parent's rights",
          "fork: the child found the parent's rights (exit 42)" in got)
    check(f"memprot ends with 0 (got {code})", code == 0)


def host_preadrace(work):
    """preadrace (libc/tests/preadrace.c) built against glibc and run
    here: its lines, or None when it does not build"""
    exe = os.path.join(work, "preadrace-host")
    src = os.path.join(ROOT, "libc", "tests", "preadrace.c")
    if subprocess.run(["gcc", "-O2", "-w", "-pthread", "-o", exe,
                       src]).returncode:
        return None
    p = subprocess.run([exe], cwd=work, capture_output=True, text=True,
                       timeout=120)
    return p.stdout.splitlines() + p.stderr.splitlines()


def pread_threads(q, work):
    """pread and pwrite from four threads through one descriptor,
    against glibc's build"""
    want = host_preadrace(work)
    check("preadrace builds and runs on this machine", want is not None)
    if want is None:
        return
    got, code = run(q, "run preadrace", timeout=180)
    diff = [(w, g) for w, g in zip(want, got) if w != g]
    check(f"preadrace prints what glibc's build on Linux prints, line for "
          f"line ({len(got)} lines; first differences: {diff[:4]})",
          not diff and len(want) == len(got))
    check("four threads' preads each got the bytes of the offset asked for",
          "pread: 4 threads, 3000 reads each of up to 9000 bytes: 0 wrong"
          in got)
    check("and the descriptor's place stayed where it was put",
          got.count("the descriptor's place after them: 12345") == 1 and
          got.count("the descriptor's place after them: 777") == 1)
    check("four threads' pwrites each landed where they were asked to",
          "pwrite: 4 threads, each its quarter in pieces: 0 failed, "
          "0 wrong bytes in the file" in got)
    check(f"preadrace ends with 0 (got {code})", code == 0)


def libc(q, work):
    host = host_libctest(work)
    check("libctest builds and runs on this machine too", host is not None)
    if host is None:
        return
    want, want_code = host
    got, code = run(q, "run libctest arg1", timeout=90)
    plain_w = [l for l in want if not l.startswith("~")]
    plain_g = [l for l in got if not l.startswith("~")]
    # The two sides print stderr at different moments (it is not
    # buffered, stdout is) - so the comparison is of the lines, each
    # in its place among the others of its kind
    diff = [(w, g) for w, g in zip(sorted(plain_w), sorted(plain_g)) if w != g]
    check("libctest prints exactly what glibc's build prints, line for line "
          f"({len(plain_g)} lines; first differences: {diff[:6]})",
          not diff and len(plain_w) == len(plain_g))
    check("in the same order", [l for l in plain_g if not l.startswith("stderr")]
          == [l for l in plain_w if not l.startswith("stderr")])
    check(f"and ends with main's return value, 3 (got {code})",
          code == want_code == 3)
    tagged = {l.split(":")[0]: l.split(":", 1)[1].strip()
              for l in got if l.startswith("~")}
    check(f"the date comes from the machine's clock ({tagged.get('~date')})",
          tagged.get("~date") == RTC_DATE)
    check(f"uname says ThreadOS ({tagged.get('~uname')})",
          tagged.get("~uname") == "ThreadOS x86_64")
    check("standard output on the console is a terminal",
          tagged.get("~isatty") == "1")


def js_against_node(q, port, name, timeout=240):
    want = node(os.path.join(JS_DIR, name))
    if want is None:
        print(f"SKIPPED: no Node.js to compare {name} with")
        return
    check(f"{name} reaches the ThreadOS disk", fetch(q, port, name))
    got, code = run(q, f"run js {name}", timeout=timeout)
    first = next((i for i, (w, g) in enumerate(zip(want, got)) if w != g),
                 None)
    where = (f"first difference at line {first + 1}: node {want[first]!r}, "
             f"ThreadOS {got[first]!r}" if first is not None else
             f"node {len(want)} lines, ThreadOS {len(got)}")
    check(f"js {name} prints exactly what Node.js prints ({where})",
          got == want)
    check(f"and ends with code 0 (got {code})", code == 0)
    return got


def javascript(q, port):
    lang = js_against_node(q, port, "lang.js")
    if lang:
        check("(the comparison is not empty: the script printed "
              f"{len(lang)} lines, among them a sieve's count of primes)",
              len(lang) > 60 and any(l.startswith("2262 ") for l in lang))
    js_against_node(q, port, "async.js")

    # Files on the ThreadOS disk, and what the kernel itself sees in
    # them afterwards
    check("files.js reaches the disk", fetch(q, port, "files.js"))
    got, code = run(q, "run js files.js one two", timeout=90)
    text = "Zażółć gęślą jaźń\nline two\n"
    check("writeFile writes the UTF-8 bytes and says how many "
          f"({[l for l in got if l.startswith('written')]})",
          f"written {len(text.encode())}" in got)
    check("readFile gives the same string back",
          f"read back the same true {len(text)}" in got)
    check("JSON through a file", "json sum 10" in got)
    check("a missing file is an exception with the C library's reason",
          "missing: TypeError readFile 'nope.txt': No such file or directory"
          in got)
    check("the script's arguments, its own name first (as in QuickJS's qjs)",
          "args [ 'files.js', 'one', 'two' ]" in got)
    check(f"exit(4) is the program's exit code (got {code})", code == 4)
    seen = len(q.serial())
    q.type_line("cat pl.txt")
    # Its second line is the last thing cat prints
    raw = q.wait_after(seen, "line two", 30)
    raw = raw.encode("latin1").decode("utf-8", "replace")
    check("the kernel's own 'cat' shows the file the script wrote",
          "Zażółć gęślą jaźń" in raw and "line two" in raw)

    # One line of code from the command line; an exception nobody
    # caught is exit code 1
    got, code = run(q, "run js -e console.log([6*7, 'x'.repeat(3)])")
    check(f"js -e runs the rest of the line ({got[:1]})",
          "[ 42, 'xxx' ]" in got and code == 0)
    got, code = run(q, "run js -e null.x")
    check(f"an uncaught exception is reported, exit code 1 ({got[:1]}, {code})",
          any(l.startswith("Uncaught TypeError") for l in got) and code == 1)


def console(q):
    """js with no file is a console, typed into from the keyboard"""
    seen = len(q.serial())
    q.type_line("run js")
    wait_after(q, seen, "Type \".help\"", 40)
    answers = []
    for line, want in [("1 + 2 * 3", "7"),
                       ("let xs = [3, 1, 2]", "undefined"),
                       ("xs.sort()", "[ 1, 2, 3 ]"),
                       ("'gęś'.toUpperCase()", "'GĘŚ'"),
                       ("xs.map(v => v * 10)", "[ 10, 20, 30 ]"),
                       ("Math.sqrt(2)", "1.4142135623730951")]:
        mark = len(q.serial())
        if "ę" in line:
            # (AltGr is how the keyboard makes Polish letters)
            q.type_line("'g", enter=False)
            q.sendkey("alt_r-e")
            q.sendkey("alt_r-s")
            q.type_line("'.toUpperCase()")
        else:
            q.type_line(line)
        # Until the answer is a line of its own, ended: a fixed wait
        # is too short for a loaded host
        deadline = time.time() + 20
        while True:
            out = q.serial()[mark:].encode("latin1")
            out = out.decode("utf-8", "replace").replace("\r", "")
            ok = want in out.split("\n")[:-1]
            if ok or time.time() > deadline:
                break
            time.sleep(0.3)
        answers.append((line, want, ok))
    bad = [a for a in answers if not a[2]]
    check(f"the console answers each line typed ({len(answers) - len(bad)} of "
          f"{len(answers)}; wrong: {bad})", not bad)
    mark = len(q.serial())
    q.type_line("nosuch")
    # For both words: "Uncaught " is written on its own, before the
    # error's name
    said = q.wait_after(mark, "Uncaught ReferenceError", 20)
    check("a mistake is reported and the console goes on",
          "Uncaught ReferenceError" in said)
    q.type_line(".exit")
    out = wait_after(q, seen, "[js] done, exit code", 30)
    check("and .exit leaves it", "[js] done, exit code 0" in out)


def unlinked_after_crash(work, iso, disk):
    """What the disk holds after libctest's run - every file it
    unlinked, open or not, gone with its blocks - and after a crash
    with an unlinked file still open: the file is on the disk without
    a name, and the next mount frees it"""
    img = Ext2Image(disk)
    orphans = img.orphans()
    check("the file unlinked while held open is still on the disk, "
          "nameless (on the superblock's orphan list, no links), when the "
          f"machine is switched off ({len(orphans)}; "
          f"{[(n, st['size'], st['links']) for n, st in orphans]})",
          len(orphans) == 1 and orphans[0][1]["size"] == 5000 and
          orphans[0][1]["links"] == 0)
    left = [p for p in img.tree() if os.path.basename(p).startswith("libc_")]
    check(f"and no other file libctest unlinked is left: {left}", not left)
    q = Qemu(KERNEL, INITRD, cdrom=iso, disk=disk, sata=True,
             serial=os.path.join(work, "serial2.log"),
             qemu="qemu-system-x86_64")
    try:
        q.wait_serial(PROMPT, timeout=90)
        q.wait_acpica()
        q.wait_serial("] Disk ", timeout=30)
    finally:
        q.close()
    img = Ext2Image(disk)
    check("the next boot frees it", not img.orphans())
    clean, problems = img.fsck()
    check("and every block the bitmap marks as taken belongs to a file, "
          "none past a file's end - e2fsck -fn finds nothing to fix "
          f"({problems[:3]})", clean)


def main():
    reason = no64()
    if reason:
        print("SKIPPED: " + reason)
        return summary()

    http_port, http_stop = start_http_server()
    for name in ("lang.js", "async.js", "files.js"):
        with open(os.path.join(JS_DIR, name), "rb") as fh:
            SERVED["/" + name] = fh.read()
    work = tempfile.mkdtemp()
    iso = os.path.join(work, "t.iso")
    slog = os.path.join(work, "serial.log")
    disk = os.path.join(work, "disk.img")
    with open(disk, "wb") as fh:
        fh.write(b"\0" * DISK_SIZE)
    try:
        check("the disc with the 64-bit kernel builds",
              make_iso64(os.path.join(work, "iso"), iso))
        q = Qemu(KERNEL, INITRD, cdrom=iso, serial=slog, disk=disk,
                 sata=True, qemu="qemu-system-x86_64")
        try:
            q.wait_serial(PROMPT, timeout=90)
            q.wait_acpica()
            q.wait_serial("] Disk ", timeout=30)
            libc(q, work)
            crashes(q)
            jit_memory(q, work)
            mem_rights(q, work)
            pread_threads(q, work)
            q.wait_serial("[net] DHCP", timeout=40)
            javascript(q, http_port)
            console(q)
            # Last: a file unlinked while open, and the machine switched
            # off while the program still holds it
            seen = len(q.serial())
            q.type_line("run libctest hold")
            wait_after(q, seen, "holding an unlinked file", 60)
        finally:
            q.close()
        unlinked_after_crash(work, iso, disk)
    finally:
        http_stop()
        shutil.rmtree(work, ignore_errors=True)
    return summary()


sys.exit(main())
