#!/usr/bin/env python3
"""Makes market.txt - Market's signed catalogue of application packages.

    mkmarket.py OUT KEY.pem APPS.json

APPS.json says what Market shows of each app, and where its package is:

    {"featured": "loomflight",
     "apps": [{"id": "strand", "name": "Strand", "name_pl": "Strand",
               "version": 12, "label": "1.2", "section": "developers",
               "dye": "6A4FD6", "glyph": "S",
               "what": "...", "what_pl": "...", "summary": "...",
               "by": "ThreadOS", "works": "works with git repositories",
               "about": "...", "new": ["...", "..."],
               "uses": {"network": "to push and pull"},
               "licence": "MIT", "built": "7c1e04a",
               "libraries": "libgit2, zlib", "source": "https://...",
               "package": "build/strand.tapp"}]}

An app given no "version" takes its package's own, from the package's
manifest: the release's catalogue names the release's packages, whose
version is the release's number, and Market takes a package only when
it is the version the catalogue says.

The format is what user/umarket.h reads: a field a line, an app's
lines after its "app ID", and last a signature - ECDSA P-256 over the
SHA-256 of everything before its line, by the key that signs ThreadOS
(the release workflow's secret; tests make keys of their own), made
with the openssl command as update.txt's is (mkupdate.py). Each
package is named with its size and SHA-256, so Market takes from the
server only the bytes this file promised. The packages go on the
server next to market.txt, under their own file names.
"""

import hashlib
import json
import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from mkupdate import sign  # noqa: E402
from mktapp import parse_manifest, unpack  # noqa: E402

FIELDS = ("name", "name_pl", "version", "label", "section", "dye", "glyph",
          "what", "what_pl", "summary", "by", "works", "about", "licence",
          "built", "libraries", "source")
KEYS = {"name_pl": "name.pl", "what_pl": "what.pl"}


def one_line(text):
    """A field is one line: what the JSON wrapped is joined again"""
    return " ".join(str(text).split())


def package_version(data):
    """The version a package's manifest says"""
    entries = unpack(data)
    if not entries or entries[0][0] != "manifest":
        raise SystemExit("error: a package whose first entry is not its "
                         "manifest")
    _, off, size = entries[0]
    return int(parse_manifest(data[off:off + size])["version"])


def catalogue(desc, base):
    lines = ["ThreadOS market 1"]
    if desc.get("featured"):
        lines.append("featured " + desc["featured"])
    for app in desc["apps"]:
        path = app["package"]
        if not os.path.isabs(path):
            path = os.path.join(base, path)
        data = open(path, "rb").read()
        if "version" not in app:
            app = dict(app, version=package_version(data))
        lines += ["", "app " + app["id"]]
        for f in FIELDS:
            if f in app:
                lines.append("%s %s" % (KEYS.get(f, f), one_line(app[f])))
        for item in app.get("new", []):
            lines.append("new " + one_line(item))
        for use, why in app.get("uses", {}).items():
            lines.append(("uses %s %s" % (use, one_line(why))).rstrip())
        lines.append("file %s %d %s" % (os.path.basename(path), len(data),
                                        hashlib.sha256(data).hexdigest()))
    return ("\n".join(lines) + "\n\n").encode()


def main():
    if len(sys.argv) != 4:
        print(__doc__)
        return 2
    out, key, src = sys.argv[1:]
    desc = json.load(open(src))
    body = catalogue(desc, os.path.dirname(os.path.abspath(src)))
    with open(out, "wb") as fh:
        fh.write(body + b"signature " + sign(body, key).hex().encode() + b"\n")
    print("market.txt: %d apps" % len(desc["apps"]))
    return 0


if __name__ == "__main__":
    sys.exit(main())
