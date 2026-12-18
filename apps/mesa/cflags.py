#!/usr/bin/env python3
"""Print the flags Mesa's own build compiles its state tracker with.

apps/mesa/osmesa.c reaches into Mesa's internals (the state tracker,
gallium, the generated format tables), as the frontends in Mesa's tree
do, so it is compiled as Mesa compiles state_tracker/st_manager.c: the
same include paths - several of them in the build directory, where
Mesa's generated headers are - and the same configuration macros,
read from the compile_commands.json meson writes.

usage: cflags.py BUILD_DIR
"""

import json
import os
import shlex
import sys


def main():
    build = os.path.abspath(sys.argv[1])
    with open(os.path.join(build, "compile_commands.json")) as f:
        entries = json.load(f)
    for e in entries:
        if e["file"].endswith("state_tracker/st_manager.c"):
            break
    else:
        sys.exit("cflags.py: no state_tracker/st_manager.c in the build")
    args = shlex.split(e["command"])[1:]
    out, skip = [], False
    for a in args:
        if skip:
            skip = False
            continue
        if a in ("-o", "-MQ", "-MF"):
            skip = True
            continue
        if a in ("-c", "-MD") or a == e["file"] or a.endswith(".c"):
            continue
        if a.startswith("-W") or a == "-fdiagnostics-color=always":
            continue    # Mesa's warning choices are its own
        if a.startswith("-I") and not os.path.isabs(a[2:]):
            a = "-I" + os.path.normpath(os.path.join(e["directory"], a[2:]))
        out.append(a)
    print(" ".join(shlex.quote(a) for a in out))


if __name__ == "__main__":
    main()
