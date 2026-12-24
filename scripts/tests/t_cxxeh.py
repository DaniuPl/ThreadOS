#!/usr/bin/env python3
"""ThreadOS test: C++ exceptions, thrown and caught.

C++ programs on ThreadOS were built without exceptions, and a throw
anywhere ended the program. Libraries that report their errors by
throwing - OpenAL Soft does, for every one - need the real thing: GCC's
unwinder (libgcc_eh) going up the stack through the program's unwinding
tables, which libc/libceh.ld keeps and _dl_find_object
(libc/overlay/src/ldso/dl_find_object.c) points it at, and libstdc++'s
own throwing __throw_* and personality routine (libc/cxx/cxxrt.cpp built
with THREADOS_CXX_EXCEPTIONS). libc/tests/cxxeh.cpp throws as such a
library and the programs around it do: by type, through a thousand
frames running their destructors, rethrown, nested, out of the standard
library (at(), stoi, a failed allocation, a bad cast, an error_code's
message), from constructors, through std::function, between threads in
an exception_ptr, and from eight threads at once. It also reads numbers
from a stream: libstdc++, built for glibc, skips the spaces between them
by the character table it reads out of a glibc locale, which musl's
locale has not - every such read was a fault until cxxrt.cpp made the
library's locales in glibc's shape.

- every line it prints on ThreadOS, on two cores, is the line the same
  source built for this machine prints here;
- a throw nothing catches ends it through std::terminate, which says
  what was thrown, as here, and the program dies of SIGABRT;
- the tables are where the program needs them, and only there: cxxeh
  carries them, a C++ program built without exceptions (fonttest) does
  not, nor a C program (straddle).

Run on its own or through scripts/run_tests.py.
"""

import os
import re
import subprocess
import sys
import tempfile

sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
from ptest import *          # noqa: F401,F403
from ptest import check, summary, crash_reports

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
BUILD = os.path.dirname(os.path.abspath(KERNEL or "build/x"))
SRC = os.path.join(ROOT, "libc", "tests", "cxxeh.cpp")
TERMINATE = ("terminate called after throwing an instance of "
             "'std::runtime_error'")
WHAT = "what():  nobody catches this"


def said(text):
    return [l.strip() for l in text.replace("\r", "").split("\n")
            if l.strip().startswith("cxxeh: ")]


def host(work):
    """cxxeh built for this machine and run here: (its lines, what
    'uncaught' printed on both streams, its return code), or None when
    it does not build"""
    exe = os.path.join(work, "cxxeh-host")
    if subprocess.run(["g++", "-std=gnu++17", "-O2", "-w", "-pthread",
                       "-o", exe, SRC]).returncode:
        return None
    p = subprocess.run([exe], capture_output=True, text=True, timeout=120)
    u = subprocess.run([exe, "uncaught"], capture_output=True, text=True,
                       timeout=60)
    return said(p.stdout), u.stdout + u.stderr, u.returncode


def sections(elf):
    """The names of an ELF file's sections and their sizes"""
    p = subprocess.run(["readelf", "-SW", elf], capture_output=True,
                       text=True)
    got = {}
    for m in re.finditer(r"\]\s+(\.\S+)\s+\S+\s+[0-9a-f]+\s+[0-9a-f]+\s+"
                         r"([0-9a-f]+)", p.stdout):
        got[m.group(1)] = int(m.group(2), 16)
    return got


def main():
    print("--- C++ exceptions ---")
    work = tempfile.mkdtemp()
    ref = host(work)
    check("cxxeh builds for this machine and runs there to its end "
          f"({ref and len(ref[0])} lines)",
          ref is not None and len(ref[0]) >= 25 and
          ref[0][-1] == "cxxeh: 0 guards alive at the end")

    elf = os.path.join(BUILD, "user64", "cxxeh.elf")
    s = sections(elf)
    check("cxxeh carries its unwinding tables: the index the unwinder "
          f"searches, the frames, the handlers ({s.get('.eh_frame_hdr')}, "
          f"{s.get('.eh_frame')}, {s.get('.gcc_except_table')} bytes)",
          s.get(".eh_frame_hdr", 0) > 0 and s.get(".eh_frame", 0) > 0 and
          s.get(".gcc_except_table", 0) > 0)
    for other in ("fonttest", "straddle"):
        o = sections(os.path.join(BUILD, "user64", other + ".elf"))
        check(f"{other}, built without exceptions, carries none "
              f"({sorted(n for n in o if 'eh_frame' in n or 'except' in n)})",
              len(o) > 0 and not any("eh_frame" in n or "except" in n
                                     for n in o))

    disk = os.path.join(work, "disk.img")
    with open(disk, "wb") as fh:
        fh.truncate(16 * 1024 * 1024)
    q = Qemu(KERNEL, INITRD, disk, serial=os.path.join(work, "s.log"),
             cpus=2, append="nodesktop")
    try:
        q.wait_serial("The 64-bit system is ready", timeout=90)
        out = q.command("run cxxeh", "[cxxeh] done, exit code",
                        timeout=180, line=True)
        bad = q.command("run cxxeh uncaught", "[cxxeh] done, exit code",
                        timeout=120, line=True)
    finally:
        q.close()

    got = said(out)
    check("cxxeh ran to its end and exited with code 0",
          "[cxxeh] done, exit code 0" in out)
    if ref is not None:
        diff = [(w, g) for w, g in zip(ref[0], got) if w != g]
        check(f"every line is the one it prints built for this machine "
              f"({len(got)} of {len(ref[0])}; first differing: "
              f"{diff[:1]})", got == ref[0])
    for want in ("cxxeh: through 1000 frames: from the bottom, 0 guards left",
                 "cxxeh: error_code(ENOENT): No such file or directory",
                 "cxxeh: read from a stream: 42 -17 3.25 31 word 7 (good)",
                 "cxxeh: toupper, tolower: MIXED CASE 123, mixed case 123",
                 "cxxeh: exception_ptr: from another thread, code 11",
                 "cxxeh: 8 threads, 2000 throws each: 16000 caught"):
        check(f"... among them: {want!r}", want in got)

    lines = [l.strip() for l in bad.replace("\r", "").split("\n")]
    check("a throw nothing catches: std::terminate says what it was "
          f"({[l for l in lines if 'terminate' in l or 'what()' in l]})",
          "cxxeh: throwing what nobody catches" in lines and
          TERMINATE in lines and WHAT in lines)
    if ref is not None:
        check(f"... as it does here ({ref[2]}; "
              f"{[l.strip() for l in ref[1].splitlines()]})",
              ref[2] == -6 and TERMINATE in ref[1] and WHAT in ref[1])
    rep = [r for r in crash_reports(bad.replace("\r", "")).values()
           if r[0] == "cxxeh"]
    check(f"... and the program dies of SIGABRT ({[r[:2] for r in rep]})",
          len(rep) == 1 and rep[0][1] == "SIGABRT" and
          "[cxxeh] done, exit code 0" not in bad)
    return summary()


sys.exit(main())
