#!/usr/bin/env python3
"""Makes pkg's packages and their signed catalogue, packages.txt.

    mkpkg.py OUTDIR KEY.pem PACKAGES.json [VERSION]

PACKAGES.json names each package and the tree it is made of:

    {"packages": [{"id": "python", "version": 1, "label": "3.15.3",
                   "arch": "x86_64",
                   "summary": "The Python programming language",
                   "about": "...", "licence": "PSF-2.0",
                   "source": "https://www.python.org/",
                   "depends": [],
                   "tree": "build/python-sdk"}]}

The tree holds usr/ and nothing else, as it is to lie on the disk
(make python leaves Python's so). Each package goes into OUTDIR as
ID-LABEL-VERSION-ARCH.tpkg, and packages.txt beside them names them,
with the size and SHA-256 of each, then a signature by KEY.pem - the
format user/upkg.h reads, signed as update.txt and market.txt are
(mkupdate.py). An entry with "package" in place of "tree" names a
.tpkg made already; it is copied as it is.

VERSION, when given, is every package's version in place of the one
PACKAGES.json says: a release's number (.github/workflows/release.yml).
A package is built again for each release, against that release's C
library and kernel, and pkg upgrade takes only a higher version - so a
rebuild that mended something reaches the systems that have it.

The archive is the same bytes each time it is made from the same
tree: names in order, owners zero, gzip without a date. A file keeps
the time it was last changed - Python holds its bytecode against the
time of the source it was compiled from, and would make it again on
a system it may not write to - and a directory and a link have none.
"""

import gzip
import hashlib
import io
import json
import os
import stat
import sys
import tarfile

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from mkupdate import sign  # noqa: E402

FIELDS = ("version", "label", "arch", "summary", "about", "licence",
          "source")


def one_line(text):
    """A field is one line: what the JSON wrapped is joined again"""
    return " ".join(str(text).split())


def _info(name, kind, mode, size=0, link="", mtime=0):
    ti = tarfile.TarInfo(name)
    ti.type = kind
    ti.mode = mode
    ti.size = size
    ti.linkname = link
    ti.mtime = mtime
    ti.uid = ti.gid = 0
    ti.uname = ti.gname = ""
    return ti


def link_ok(inside, to):
    """user/upkg.h's pk_target_ok: some ways up from the link's own
    directory, no further than usr/, then names - at least one"""
    parts = to.split("/")
    ups = 0
    while ups < len(parts) - 1 and parts[ups] == "..":
        ups += 1
    rest = parts[ups:]
    return (ups <= inside.count("/") - 1 and
            all(p not in ("", ".", "..") and "\\" not in p and
                not any(ord(c) < 0x20 or ord(c) == 0x7F for c in p)
                for p in rest))


def archive(tree):
    """The .tpkg of a tree: (bytes, bytes its files take)

    Built entry by entry rather than with TarFile.add: add would write a
    second name of a file as a hard link, which pkg does not take."""
    top = os.listdir(tree)
    if top != ["usr"]:
        raise SystemExit("mkpkg: %s must hold usr/ and nothing else (it "
                         "holds %s)" % (tree, ", ".join(sorted(top))))
    raw = io.BytesIO()
    files = 0
    with tarfile.open(fileobj=raw, mode="w", format=tarfile.USTAR_FORMAT) as t:
        for here, dirs, names in os.walk(tree):
            dirs.sort()
            rel = os.path.relpath(here, tree)
            if rel != ".":
                t.addfile(_info(rel, tarfile.DIRTYPE, 0o755))
            linked = [d for d in dirs if os.path.islink(os.path.join(here, d))]
            for name in sorted(names + linked):
                path = os.path.join(here, name)
                inside = rel + "/" + name
                st = os.lstat(path)
                if stat.S_ISLNK(st.st_mode):
                    to = os.readlink(path)
                    if not link_ok(inside, to):
                        raise SystemExit("mkpkg: %s points at %s - a link "
                                         "may point only inside usr/, by "
                                         "a path from its own directory"
                                         % (inside, to))
                    t.addfile(_info(inside, tarfile.SYMTYPE, 0o777, link=to))
                elif stat.S_ISREG(st.st_mode):
                    mode = 0o755 if st.st_mode & 0o111 else 0o644
                    with open(path, "rb") as fh:
                        t.addfile(_info(inside, tarfile.REGTYPE, mode,
                                        st.st_size,
                                        mtime=int(st.st_mtime)), fh)
                    files += st.st_size
                else:
                    raise SystemExit("mkpkg: %s is neither a file, a "
                                     "directory nor a link" % inside)
            # a link to a directory is a link, not a directory to go into
            dirs[:] = [d for d in dirs if d not in linked]
    packed = io.BytesIO()
    with gzip.GzipFile(fileobj=packed, mode="wb", mtime=0, filename="") as g:
        g.write(raw.getvalue())
    return packed.getvalue(), files


def package_name(p):
    return "%s-%s-%d-%s.tpkg" % (p["id"], p.get("label", p["version"]),
                                 p["version"], p["arch"])


def catalogue(packages):
    """packages.txt's body (without its signature) from (description,
    file name, archive bytes, installed size) of each package"""
    lines = ["ThreadOS packages 1"]
    for p, name, data, size in packages:
        lines += ["", "package " + p["id"]]
        for f in FIELDS:
            if f in p:
                lines.append("%s %s" % (f, one_line(p[f])))
        lines.append("size %d" % size)
        if p.get("depends"):
            lines.append("depends " + " ".join(p["depends"]))
        lines.append("file %s %d %s" % (name, len(data),
                                        hashlib.sha256(data).hexdigest()))
    return ("\n".join(lines) + "\n\n").encode()


def signed(body, key):
    return body + b"signature " + sign(body, key).hex().encode() + b"\n"


def main():
    if len(sys.argv) not in (4, 5):
        print(__doc__)
        return 2
    out, key, src = sys.argv[1:4]
    base = os.path.dirname(os.path.abspath(src))
    desc = json.load(open(src))
    if len(sys.argv) == 5:
        for p in desc["packages"]:
            p["version"] = int(sys.argv[4])
    os.makedirs(out, exist_ok=True)
    made = []
    for p in desc["packages"]:
        if "tree" in p:
            tree = p["tree"]
            if not os.path.isabs(tree):
                tree = os.path.join(base, tree)
            data, size = archive(tree)
            name = p.get("file", package_name(p))
        else:
            path = p["package"]
            if not os.path.isabs(path):
                path = os.path.join(base, path)
            data = open(path, "rb").read()
            size = p.get("size", 0)
            name = p.get("file", os.path.basename(path))
        with open(os.path.join(out, name), "wb") as fh:
            fh.write(data)
        made.append((p, name, data, size))
        print("%s: %d B packed, %d B on the disk" % (name, len(data), size))
    with open(os.path.join(out, "packages.txt"), "wb") as fh:
        fh.write(signed(catalogue(made), key))
    print("packages.txt: %d packages" % len(made))
    return 0


if __name__ == "__main__":
    sys.exit(main())
