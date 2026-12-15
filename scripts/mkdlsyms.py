#!/usr/bin/env python3
"""The table a static program finds its own symbols in with dlsym.

ThreadOS programs are static, and musl's static dlsym finds nothing.
Java's launcher and virtual machine, built as one static program, still
look themselves up by name: the launcher JNI_CreateJavaVM, the virtual
machine every native method (Java_<class>_<method>) and each built-in
library's JNI_OnLoad_<name>. The C library looks such a name up in a
table the program carries (libc/overlay/src/ldso/__dlsym.c); this writes
that table, as C, from the program's own symbols after a first link -
the program is then linked again with it. Its addresses are the
linker's to fill in, so the second link may move everything.

Only the names a program can be asked for go in: those with the
prefixes given, and the names given one by one - a table of all fifty
thousand of a JDK's symbols would be megabytes of names nobody asks for.
A name given with --extern goes in whether the first link has it or not:
a function of the C library the program only ever asks dlsym for (Java's
virtual machine asks for pthread_condattr_setclock that way) is in no
first link, and naming it here brings it into the second.

  mkdlsyms.py NM PROGRAM OUT.c [--prefix P]... [--name N]... [--extern N]...
"""

import subprocess
import sys


def main():
    args = sys.argv[1:]
    if len(args) < 3:
        print(__doc__, file=sys.stderr)
        return 2
    nm, program, out = args[:3]
    prefixes, names, extern = [], set(), set()
    rest = args[3:]
    while rest:
        opt = rest.pop(0)
        if opt == "--prefix" and rest:
            prefixes.append(rest.pop(0))
        elif opt == "--name" and rest:
            names.add(rest.pop(0))
        elif opt == "--extern" and rest:
            extern.add(rest.pop(0))
        else:
            print(f"mkdlsyms: unknown argument {opt}", file=sys.stderr)
            return 2

    listing = subprocess.run([nm, "-g", "--defined-only", program],
                             capture_output=True, text=True, check=True)
    found = set()
    for line in listing.stdout.splitlines():
        parts = line.split()
        if len(parts) != 3:
            continue
        kind, name = parts[1], parts[2]
        # Functions and data; not absolute symbols the linker made up
        if kind not in "TtDdBbRrWwVv" or not name:
            continue
        if name in names or any(name.startswith(p) for p in prefixes):
            found.add(name)
    missing = sorted(names - found)
    if missing:
        print("mkdlsyms: not in the program: " + " ".join(missing),
              file=sys.stderr)

    # strcmp order is byte order
    table = sorted(found | extern, key=lambda s: s.encode())
    with open(out, "w") as fh:
        fh.write("/* Written by scripts/mkdlsyms.py: the names this program "
                 "can find\n   in itself with dlsym "
                 "(libc/overlay/src/ldso/dlsyms.h) */\n\n")
        fh.write("struct __tos_dlsym { const char *name; void *addr; };\n\n")
        for i, name in enumerate(table):
            fh.write(f'extern char __tos_dl{i}[] __asm__("{name}");\n')
        fh.write("\nconst struct __tos_dlsym __tos_dlsyms[] = {\n")
        for i, name in enumerate(table):
            fh.write(f'\t{{ "{name}", __tos_dl{i} }},\n')
        fh.write("};\n\n")
        fh.write(f"const unsigned long __tos_ndlsyms = {len(table)};\n")
    print(f"mkdlsyms: {len(table)} names -> {out}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
