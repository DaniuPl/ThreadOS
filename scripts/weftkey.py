#!/usr/bin/env python3
"""What Weft's programs are built from, as one key.

WebKit takes hours on four cores. A release builds it only when this
key changes (.github/workflows/release.yml) and otherwise takes the
programs a build with the same key made - from GitHub's cache, or from
the last release, which publishes them under the key's name - and only
makes and signs the package around them.

The key covers what WebKit and the libraries under it are built from:

  apps/webkit/, our patches and programs;
  every file in third_party/ that Weft's three programs are made from,
  found in make's own rules, transitively from the programs - so a
  library added to WebKit's chain counts without anyone listing it,
  and Python, Java or Mesa do not;
  the WebKit section of the Makefile, from WEBKIT_TAR to the webkit
  target: the options WebKit is configured and built with.

Left out on purpose: libc/ and user64/ - the C library and the system
calls, which change with most releases and which programs built before
keep working with, since the kernel keeps its calls - and the rest of
the Makefile. A release with a change there that Weft should have is
run with rebuild_weft.

make is asked only for its rules (-p, with -q and a goal that does not
exist): nothing is built, nothing is run, and the build directory is a
temporary one, since reading the Makefile writes its version file
there.

Usage: weftkey.py          prints the key (16 hex digits)
       weftkey.py --list   prints what it covers, one line each
"""

import hashlib
import os
import shutil
import subprocess
import sys
import tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
PROGRAMS = ("weft", "wpewebproc", "wpenetproc")


def rules(build):
    """make's rules, as {target: [prerequisites]}"""
    out = subprocess.run(["make", "-pq", "BUILD=" + build,
                          ".weftkey-no-such-goal"],
                         cwd=ROOT, capture_output=True, text=True).stdout
    if "\n# Files\n" not in out:
        sys.exit("weftkey: make printed no rules")
    deps = {}
    files = out.split("\n# Files\n", 1)[1]
    for line in files.split("\n"):
        if not line or line[0] in "#\t " or ":" not in line:
            continue
        if ":=" in line or "::=" in line or line.startswith("."):
            continue
        targets, _, prereqs = line.partition(":")
        # Order-only ones too: WebKit takes its libraries that way, and
        # they are linked into the programs
        prereqs = prereqs.lstrip("&:").replace("|", " ")
        for t in targets.split():
            deps.setdefault(t, []).extend(prereqs.split())
    return deps


def covered():
    build = tempfile.mkdtemp(prefix="weftkey.")
    try:
        deps = rules(build)
    finally:
        shutil.rmtree(build, ignore_errors=True)
    todo = ["%s/user64/%s.elf" % (build, p) for p in PROGRAMS]
    if not all(t in deps for t in todo):
        sys.exit("weftkey: make has no rule for Weft's programs")
    seen = set()
    while todo:
        t = todo.pop()
        if t in seen:
            continue
        seen.add(t)
        todo.extend(deps.get(t, []))
    paths = {p for p in seen if p.startswith("third_party/")}
    tracked = subprocess.run(["git", "ls-files", "-s", "--", "apps/webkit"]
                             + sorted(paths), cwd=ROOT, capture_output=True,
                             text=True, check=True).stdout
    blobs = {}
    for line in tracked.splitlines():
        meta, path = line.split("\t", 1)
        blobs[path] = meta.split()[1]
    missing = sorted(p for p in paths if p not in blobs)
    if missing:
        sys.exit("weftkey: not in git: " + " ".join(missing))
    return blobs


def makefile_section():
    """The Makefile from WEBKIT_TAR to the webkit target"""
    lines = open(os.path.join(ROOT, "Makefile")).read().split("\n")
    start = next(i for i, l in enumerate(lines) if l.startswith("WEBKIT_TAR"))
    end = next(i for i, l in enumerate(lines)
               if l.startswith("webkit:") and i > start)
    return "\n".join(lines[start:end + 1])


def main():
    blobs = covered()
    if sys.argv[1:] == ["--list"]:
        for path in sorted(blobs):
            print(blobs[path], path)
        print("Makefile: WEBKIT_TAR to webkit:")
        return 0
    h = hashlib.sha256()
    for path in sorted(blobs):
        h.update(("%s %s\n" % (blobs[path], path)).encode())
    h.update(makefile_section().encode())
    print(h.hexdigest()[:16])
    return 0


sys.exit(main())
