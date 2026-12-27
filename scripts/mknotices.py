#!/usr/bin/env python3
"""Builds LICENSES.txt: ThreadOS's own licence and the licence of every
third-party component in the tree, as the components' authors wrote them.

    mknotices.py <out>

Most of the libraries in third_party/ are linked into the programs of the
initrd, so every disc, stick image and update hands out their binaries -
and the MIT, BSD, Apache and zlib licences let that happen only with
their notices alongside, the LGPL only with its text and a note on where
the source is (docs/LICENSING.md). The texts are taken from the archives
themselves at build time rather than copied into the tree, so a library
updated to a release whose licence changed brings its new text with it.

The list of components is third_party/README.md's table - the record
every library must have anyway - and each of them needs an entry in
SOURCES below saying which files of it hold its licence. A component
without one, or an entry naming a file its archive no longer has, stops
the build: a library added without its licence must not ship quietly.
"""

import fnmatch
import hashlib
import os
import re
import sys
import tarfile
import zipfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
TP = os.path.join(ROOT, "third_party")

# Where each component's licence lives. The key is the component's
# directory in the README table with its version taken off (stem());
# each source is (where, pattern, how):
#   where   - an archive or a directory under third_party/; a pattern
#             with * picks several archives (gstreamer/*.tar.xz); an
#             archive kept in parts (llvm/...tar.xz.0, .1 ...) is
#             named as the archive they make;
#   pattern - a path inside it, below the archive's top directory;
#             fnmatch's * crosses '/', so Source/WTF/*LICENSE* finds
#             them all;
#   how     - "file" for the whole file, "comment" for the first
#             C comment of the file that names a copyright (licences
#             kept in a header rather than a file of their own),
#             "lines" for the comment lines a data file starts with,
#             "note" for a sentence of ours where the data itself says
#             nothing of its licence (the pattern is the sentence).
SOURCES = {
    "musl": [("musl", "COPYRIGHT", "file")],
    "quickjs": [("quickjs", "LICENSE", "file")],
    "litehtml": [("litehtml", "LICENSE", "file"),
                 ("litehtml", "src/gumbo/LICENSE", "file")],
    "ffmpeg": [("ffmpeg-*.tar.xz", "LICENSE.md", "file"),
               ("ffmpeg-*.tar.xz", "COPYING.LGPLv2.1", "file")],
    "zlib": [("zlib-*.tar.xz", "LICENSE", "file")],
    "curl": [("curl-*.tar.xz", "COPYING", "file")],
    "mbedtls": [("mbedtls-*.tar.bz2", "LICENSE", "file")],
    "cacert": [("cacert", "cacert.pem", "lines"),
               ("cacert", "Mozilla's certificate data is under the Mozilla "
                "Public License 2.0, https://mozilla.org/MPL/2.0/ - the "
                "system carries it unchanged, as curl.se publishes it.",
                "note")],
    "freetype": [("freetype-*.tar.xz", "LICENSE.TXT", "file"),
                 ("freetype-*.tar.xz", "docs/FTL.TXT", "file")],
    "harfbuzz": [("harfbuzz", "COPYING", "file")],
    "sqlite-amalgamation": [("sqlite-amalgamation-*.zip", "sqlite3.h",
                             "comment")],
    "acpica-unix": [("acpica-unix-*.tar.gz", "source/include/acpi.h",
                     "comment")],
    "webkit": [("webkit/wpewebkit-*.tar.xz", p, "file") for p in (
        "Source/JavaScriptCore/COPYING.LIB",
        "Source/JavaScriptCore/*LICENSE*",
        "Source/WTF/*LICENSE*",
        "Source/WTF/*COPYING*",
        "Source/bmalloc/*LICENSE*",
        "Source/WebCore/LICENSE-APPLE",
        "Source/WebCore/LICENSE-LGPL-2.1")],
    "icu": [("icu/icu4c-*-sources.tgz", "LICENSE", "file")],
    "glib": [("glib-[0-9]*.tar.xz", "COPYING", "file")],
    "libffi": [("libffi-*.tar.gz", "LICENSE", "file")],
    "pcre2": [("pcre2-*.tar.bz2", "LICENCE.md", "file")],
    "libpng": [("libpng-*.tar.xz", "LICENSE", "file")],
    "libjpeg-turbo": [("libjpeg-turbo-*.tar.gz", "LICENSE.md", "file"),
                      ("libjpeg-turbo-*.tar.gz", "README.ijg", "file")],
    "libxml2": [("libxml2-*.tar.xz", "Copyright", "file")],
    "fontconfig": [("fontconfig-*.tar.xz", "COPYING", "file")],
    "openssl": [("openssl-*.tar.gz", "LICENSE.txt", "file")],
    "nghttp2": [("nghttp2-*.tar.xz", "COPYING", "file")],
    "libpsl": [("libpsl-*.tar.gz", "COPYING", "file"),
               ("libpsl-*.tar.gz", "list/public_suffix_list.dat", "lines")],
    "libsoup": [("libsoup-*.tar.xz", "COPYING", "file")],
    "glib-networking": [("glib-networking-*.tar.xz", "COPYING", "file"),
                        ("glib-networking-*.tar.xz", "LICENSE_EXCEPTION",
                         "file")],
    "libwebp": [("libwebp-*.tar.gz", "COPYING", "file"),
                ("libwebp-*.tar.gz", "PATENTS", "file")],
    "libtasn1": [("libtasn1-*.tar.gz", "COPYING.LESSERv2", "file")],
    "libgpg-error": [("libgpg-error-*.tar.bz2", "COPYING.LIB", "file")],
    "libgcrypt": [("libgcrypt-*.tar.bz2", "COPYING.LIB", "file"),
                  ("libgcrypt-*.tar.bz2", "LICENSES", "file")],
    "libepoxy": [("libepoxy-*.tar.xz", "COPYING", "file")],
    "libxkbcommon": [("libxkbcommon-*.tar.gz", "LICENSE", "file")],
    "khronos": [("khronos", "KHR/khrplatform.h", "comment"),
                ("khronos", "EGL/egl.h", "comment")],
    "iwlwifi": [("iwlwifi", "LICENCE.iwlwifi_firmware", "file")],
    "gstreamer": [("gstreamer/*.tar.xz", "COPYING", "file")],
    "opus": [("opus/opus-*.tar.gz", "COPYING", "file")],
    "brotli-rfc7932": [("brotli-rfc7932", "README.md", "file")],
    # docs/license.rst says how Mesa is licensed: MIT, the core, and
    # each file's SPDX tag for the rest. Of what ThreadOS builds, BLAKE3
    # (src/util/blake3) is Apache-2.0, the C11 threads BSL-1.0 and the
    # soft floating point Berkeley's own; OSMesa, which Mesa dropped and
    # ThreadOS keeps (apps/mesa), is MIT, as its header says
    "mesa": [("mesa/mesa-*.tar.xz", p, "file") for p in (
        "docs/license.rst", "licenses/MIT", "licenses/Apache-2.0",
        "licenses/BSL-1.0")] + [
        ("mesa/mesa-*.tar.xz", "src/util/softfloat.c", "comment"),
        ("mesa/mesa-*.tar.xz", "OSMesa (apps/mesa/osmesa.c, from Mesa "
         "25.0.7): Copyright (c) 2013 Brian Paul, under the MIT licence "
         "above.", "note")],
    "glfw": [("glfw/glfw-*.zip", "LICENSE.md", "file"),
             ("glfw/glfw-*.zip", "GLFW's platform for ThreadOS "
              "(apps/glfw) is ThreadOS's own code; the line that adds it "
              "to GLFW's list (apps/glfw/patches) makes this an altered "
              "version of GLFW, as its licence asks to be said.", "note")],
    # OpenAL Soft's LGPL, and the licences of what it carries: the BSD
    # 3-clause parts (their authors in BSD-3Clause),
    # its PFFFT, {fmt} and Microsoft's GSL
    "openal-soft": [("openal-soft/openal-soft-*.tar.bz2", p, "file") for p in (
        "COPYING", "BSD-3Clause", "LICENSE-pffft", "fmt-11.2.0/LICENSE",
        "gsl/LICENSE")] + [
        ("openal-soft/openal-soft-*.tar.bz2", "OpenAL Soft's backend for "
         "ThreadOS's sound (apps/openal) is ThreadOS's own code; the lines "
         "that add it to OpenAL Soft's build and list of backends "
         "(apps/openal/patches) make this an altered version of the "
         "library, as the LGPL asks to be said. The HRTF data set built "
         "in is based on the KEMAR measurements MIT's Media Lab provides "
         "(docs/hrtf.txt in the archive).", "note")],
    # LWJGL's own licence, the Khronos notice of the OpenGL bindings and
    # tinyfd's; stb (each header, the same text) and miniz keep theirs
    # in their sources. What of the archive is built is linked into java
    "lwjgl": [("lwjgl/lwjgl3-*.tar.xz", p, h) for p, h in (
        ("LICENSE.md", "file"),
        ("modules/lwjgl/opengl/khronos_license.txt", "file"),
        ("modules/lwjgl/tinyfd/tinyfd_license.txt", "file"),
        ("modules/lwjgl/stb/src/main/c/stb_image.h", "comment"),
        ("modules/lwjgl/core/src/main/c/dependencies/miniz/miniz.c",
         "comment"))],
    "jemalloc": [("jemalloc/jemalloc-*.tar.bz2", "COPYING", "file")],
    # JNA is Apache-2.0 or LGPL-2.1, as LICENSE says; ThreadOS takes it
    # under the Apache licence, whose text is AL2.0
    "jna": [("jna/jna-*.tar.xz", "LICENSE", "file"),
            ("jna/jna-*.tar.xz", "AL2.0", "file")],
    "llvm": [("llvm/llvm-project-*.src.tar.xz", p, "file") for p in (
        "llvm/LICENSE.TXT",
        "llvm/lib/Support/COPYRIGHT.regex",
        "llvm/lib/Support/BLAKE3/LICENSE")],
    # LICENSE is the terms as the archive gives them; Doc/license.rst
    # adds the notices of what CPython took in (libmpdec, expat,
    # mimalloc, the Mersenne Twister, dtoa ...); the HACL* digests,
    # which it does not list, carry theirs in each file
    "python": [("python/Python-*.tar.xz", "LICENSE", "file"),
               ("python/Python-*.tar.xz", "Doc/license.rst", "file"),
               ("python/Python-*.tar.xz", "Modules/_hacl/Hacl_Hash_SHA2.c",
                "comment")],
    # LICENSE is GPL-2.0 with the Classpath Exception; each module's
    # legal/ has the notices of the libraries it carries (zlib, libpng,
    # FreeType, HarfBuzz, the Unicode data ...) - only those the Linux
    # build takes, not Windows' or macOS's
    "openjdk": [("openjdk/openjdk-*.tar.xz", p, "file") for p in (
        "LICENSE", "ASSEMBLY_EXCEPTION", "ADDITIONAL_LICENSE_INFO",
        "src/*/share/legal/*.md", "src/*/unix/legal/*.md",
        "src/*/linux/legal/*.md")],
    # SDL's zlib licence, and that of the YUV conversion it builds in;
    # hidapi's, whose code is not built, is left out
    "sdl": [("sdl/SDL2-*.tar.gz", "LICENSE.txt", "file"),
            ("sdl/SDL2-*.tar.gz", "src/video/yuv2rgb/LICENSE", "file"),
            ("sdl/SDL2-*.tar.gz", "SDL's video driver for ThreadOS "
             "(apps/sdl) is ThreadOS's own code; the lines that add it to "
             "SDL's build and list of drivers (apps/sdl/patches) make this "
             "an altered version of SDL, as its licence asks to be said.",
             "note")],
    # zstd is BSD or GPL-2.0; ThreadOS takes it under the BSD licence
    "zstd": [("zstd-*.tar.gz", "LICENSE", "file")],
    "libzip": [("libzip-*.tar.xz", "LICENSE", "file")],
    "libogg": [("libogg-*.tar.xz", "COPYING", "file")],
    "libvorbis": [("libvorbis-*.tar.xz", "COPYING", "file")],
    # LICENSE.txt is the media's licences and the code's (Luanti's LGPL
    # notice, IrrlichtMt's, JThread's, Lua's, the fonts'); then the
    # LGPL's text, and what the bundled libraries keep in their sources.
    # Minetest Game's own licence, and each of its mods'
    "luanti": [("luanti/luanti-*.tar.gz", p, h) for p, h in (
        ("LICENSE.txt", "file"), ("COPYING.LESSER", "file"),
        ("irr/LICENSE", "file"), ("lib/lua/COPYRIGHT", "file"),
        ("lib/lstrpack/LICENSE.txt", "file"),
        ("lib/gmp/mini-gmp.c", "comment"),
        ("lib/jsoncpp/jsoncpp.cpp", "comment"),
        ("lib/sha256/sha256.c", "comment"),
        ("lib/bitop/bit.cpp", "comment"),
        ("lib/tiniergltf/Readme.md", "file"),
        ("fonts/*-LICENSE.txt", "file"))] + [
        ("luanti/minetest_game-*.tar.gz", "LICENSE.txt", "file"),
        ("luanti/minetest_game-*.tar.gz", "mods/*/license.txt", "file"),
        ("luanti/luanti-*.tar.gz", "ThreadOS's copy of Luanti is changed "
         "(December 2026): with no HOME in its environment it keeps its "
         "worlds and settings in the signed-in person's /home/<name>, or "
         "with nobody signed in in /tmp; and its network settings ask for "
         "IPv4 by default, as ThreadOS has no IPv6. The "
         "changes are the patches in apps/luanti/patches of ThreadOS's source, "
         "applied to Luanti's release archive, which is in its "
         "third_party/luanti.", "note")],
    # The GPL's text, and the notice its section 5 asks of a copy that
    # was changed: what was, and where the changes are
    "portablemc": [
        ("portablemc/portablemc-*.tar.gz", "LICENSE", "file"),
        ("portablemc/portablemc-*.tar.gz", "ThreadOS's copy of PortableMC "
         "is changed (December 2026): it signs in to Microsoft with a code "
         "typed on another device, and takes the java of ThreadOS's java "
         "package without asking Mojang for theirs. The changes are the "
         "patches in apps/portablemc/patches of ThreadOS's source, applied "
         "to PortableMC's release archive, which is in its third_party/"
         "portablemc.", "note")],
}

# Not under third_party/, so not in its table, but handed out all the same
EXTRA = [
    ("DejaVu fonts (fonts/sans.ttf, bold.ttf, mono.ttf)", "2.37",
     "Bitstream Vera licence and public domain changes",
     "https://dejavu-fonts.github.io/",
     [os.path.join(ROOT, "fonts", "LICENSE-DejaVu.txt")]),
    ("Inter (fonts/inter.ttf, interb.ttf)", "4.1",
     "SIL Open Font Licence 1.1",
     "https://github.com/rsms/inter",
     [os.path.join(ROOT, "fonts", "LICENSE-Inter.txt")]),
    ("JetBrains Mono (fonts/jbmono.ttf)", "2.304",
     "SIL Open Font Licence 1.1",
     "https://github.com/JetBrains/JetBrainsMono",
     [os.path.join(ROOT, "fonts", "LICENSE-JetBrainsMono.txt")]),
    ("Source Serif 4, cut as ThreadOS Serif (fonts/serif.ttf, serifb.ttf)",
     "4.005", "SIL Open Font Licence 1.1",
     "https://github.com/adobe-fonts/source-serif",
     [os.path.join(ROOT, "fonts", "LICENSE-SourceSerif4.txt")]),
    # In the kernel with the drivers of kernel/rust/, as the compiler
    # brings it: nothing of it is in this tree but its licence
    ("Rust's core library (in the kernel's drivers written in Rust)",
     "the one of the compiler that built this system",
     "MIT or Apache-2.0, at your choice; here MIT",
     "https://github.com/rust-lang/rust",
     [os.path.join(ROOT, "kernel", "rust", "LICENSE-core.txt")]),
]

SOURCE_NOTE = """\
Where the source is

ThreadOS is free software under the MIT licence below. The complete
source code of this release - ThreadOS's own code, the build system
that links the programs, and every third-party component listed here,
in the archive its authors published - is the "Source code" archive
on this release's page:

    https://github.com/DaniuPl/ThreadOS/releases

Several of the components (FFmpeg, GLib, libsoup, glib-networking,
GStreamer, libgcrypt, libgpg-error, libtasn1 and parts of WebKit) are
under the GNU Lesser General Public License. You may change them and
build the system again with your changed copies: `make` in that source
tree links every program anew against the libraries it builds there.
"""


def stem(directory):
    """'ffmpeg-9.0.tar.xz' -> 'ffmpeg', 'webkit/wpewebkit-...' -> 'webkit'"""
    directory = directory.strip("`").strip()
    if "/" in directory:
        return directory.split("/")[0]
    return re.split(r"-[0-9]", directory, maxsplit=1)[0].split(".")[0]


def table():
    """The rows of third_party/README.md's table, as dicts"""
    rows = []
    with open(os.path.join(TP, "README.md"), encoding="utf-8") as fh:
        for line in fh:
            if not line.startswith("| `"):
                continue
            cols = [c.strip() for c in line.strip().strip("|").split("|")]
            if len(cols) < 5:
                sys.exit("mknotices: a row of third_party/README.md has "
                         "fewer than five columns: " + line.strip())
            rows.append({"dir": cols[0].strip("`"), "what": cols[1],
                         "version": cols[2], "licence": cols[3],
                         "from": cols[4]})
    return rows


def first_comment(text):
    """The first C comment that names a copyright, or one that disclaims it"""
    for m in re.finditer(r"/\*.*?\*/", text, re.S):
        block = m.group(0)
        if re.search(r"copyright|disclaims", block, re.I):
            return block
    return None


def leading_lines(text):
    """The comment lines a data file starts with (## in the CA bundle,
    // in the public suffix list)"""
    out = []
    for line in text.splitlines():
        if line.startswith(("##", "//")) or (out and not line.strip()
                                              and len(out) < 3):
            out.append(line)
        elif out:
            break
    return "\n".join(out).strip() + "\n" if out else None


def shape(text, how, where):
    if how == "file":
        return text
    got = first_comment(text) if how == "comment" else leading_lines(text)
    if not got:
        sys.exit("mknotices: no licence comment in " + where)
    return got + "\n"


class _Parts:
    """An archive kept in parts (third_party/llvm: no file on GitHub may
    be over 100 MB), read as the one stream they were cut from"""

    def __init__(self, paths):
        self.paths = list(paths)
        self.fh = None

    def read(self, n=-1):
        out = b""
        while n < 0 or len(out) < n:
            if self.fh is None:
                if not self.paths:
                    break
                self.fh = open(self.paths.pop(0), "rb")
            got = self.fh.read(-1 if n < 0 else n - len(out))
            if not got:
                self.fh.close()
                self.fh = None
                continue
            out += got
        return out

    def close(self):
        if self.fh:
            self.fh.close()


def _parts(path):
    """The parts of an archive cut into path.0, path.1 ..., in order"""
    import glob
    found = glob.glob(glob.escape(path) + ".[0-9]*")
    return sorted(found, key=lambda p: int(p.rsplit(".", 1)[1]))


_read = {}


def from_archive(path, pattern, patterns=None):
    """(name, text) of the members matching the pattern, below the
    archive's top directory. The archives are large, LLVM's above all,
    so one pass reads every member any of patterns (all a component's
    patterns for this archive) asks for, and the rest are answered from
    what it kept."""
    patterns = tuple(patterns or (pattern,))
    key = (path, patterns)
    if key not in _read:
        _read[key] = _from_archive(path, patterns)
    return [(n, d) for n, d, inner in _read[key]
            if fnmatch.fnmatch(inner, pattern)]


def _from_archive(path, patterns):
    found = []

    def inner_of(name):
        return name.split("/", 1)[1] if "/" in name else ""

    def want(name):
        inner = inner_of(name)
        return inner and any(fnmatch.fnmatch(inner, p) for p in patterns)

    def stream():
        if os.path.exists(path):
            return tarfile.open(path, "r|*")
        return tarfile.open(fileobj=_Parts(_parts(path)), mode="r|*")

    if path.endswith(".zip"):
        with zipfile.ZipFile(path) as z:
            for name in z.namelist():
                if want(name) and not name.endswith("/"):
                    found.append((name, z.read(name)))
    else:
        # A licence can be a link to the file that holds it (GLib's
        # COPYING points into LICENSES/): those are read in a second pass
        links = {}
        with stream() as t:
            for m in t:
                if m.isfile() and want(m.name):
                    found.append((m.name, t.extractfile(m).read()))
                elif m.issym() and want(m.name):
                    target = os.path.normpath(os.path.join(
                        os.path.dirname(m.name), m.linkname))
                    links[target] = m.name
        if links:
            with stream() as t:
                for m in t:
                    if m.isfile() and m.name in links:
                        found.append((links[m.name],
                                      t.extractfile(m).read()))
    return [(n, d, inner_of(n)) for n, d in found]


def gather(component, sources):
    texts = []
    asked = {}
    for where, pattern, how in sources:
        if how != "note":
            asked.setdefault(where, []).append(pattern)
    for where, pattern, how in sources:
        if how == "note":
            texts.append(("note", pattern + "\n"))
            continue
        places = sorted(p for p in _glob(where))
        if not places:
            sys.exit("mknotices: %s: nothing in third_party/ matches %s"
                     % (component, where))
        for place in places:
            rel = os.path.relpath(place, ROOT)
            if os.path.isdir(place):
                found = []
                for dirpath, _, files in os.walk(place):
                    for f in files:
                        full = os.path.join(dirpath, f)
                        if fnmatch.fnmatch(os.path.relpath(full, place),
                                           pattern):
                            with open(full, "rb") as fh:
                                found.append((os.path.relpath(full, ROOT),
                                              fh.read()))
            else:
                found = [(rel + ": " + n, d)
                         for n, d in from_archive(place, pattern,
                                                  asked[where])]
            if not found:
                sys.exit("mknotices: %s: %s has no %s" % (component, rel,
                                                          pattern))
            for name, data in sorted(found):
                text = data.decode("utf-8", errors="replace")
                texts.append((name, shape(text, how, name)))
    return texts


def _glob(where):
    """What where names: the files and directories its pattern matches,
    and an archive kept in parts (name.0, name.1 ...) as its name"""
    import glob
    found = glob.glob(os.path.join(TP, where))
    for first in glob.glob(os.path.join(TP, where) + ".0"):
        found.append(first[:-2])
    return found


def main():
    if len(sys.argv) != 2:
        sys.exit(__doc__)
    out = sys.argv[1]

    rows = table()
    missing = [r["dir"] for r in rows if stem(r["dir"]) not in SOURCES]
    if missing:
        sys.exit("mknotices: no licence source for %s - add it to SOURCES "
                 "in scripts/mknotices.py" % ", ".join(missing))
    stale = set(SOURCES) - {stem(r["dir"]) for r in rows}
    if stale:
        sys.exit("mknotices: SOURCES names %s, which third_party/README.md "
                 "does not list" % ", ".join(sorted(stale)))

    components = []
    for r in rows:
        components.append((r["what"], r["version"], r["licence"], r["from"],
                           gather(r["dir"], SOURCES[stem(r["dir"])])))
    for what, version, licence, url, files in EXTRA:
        texts = []
        for f in files:
            with open(f, encoding="utf-8", errors="replace") as fh:
                texts.append((os.path.relpath(f, ROOT), fh.read()))
        components.append((what, version, licence, url, texts))

    # The same text (the LGPL, Apache-2.0) is printed once and referred
    # to by number - GStreamer's five archives carry one LGPL between them
    numbered, order = {}, []

    def number(text):
        key = hashlib.sha256(text.encode()).hexdigest()
        if key not in numbered:
            numbered[key] = len(order) + 1
            order.append(text)
        return numbered[key]

    lines = []
    # The first line is what Settings -> About reads the count from
    lines.append("ThreadOS contains %d third-party components; "
                 "their licences follow." % len(components))
    lines.append("")
    lines.append(SOURCE_NOTE)
    lines.append("=" * 72)
    lines.append("ThreadOS")
    with open(os.path.join(ROOT, "LICENSE"), encoding="utf-8") as fh:
        lines.append("")
        lines.append(fh.read().rstrip())
    lines.append("")

    body = []
    for what, version, licence, url, texts in components:
        refs = []
        for name, text in texts:
            refs.append("[%d] %s" % (number(text), name))
        body.append("=" * 72)
        body.append(re.sub(r"`", "", what))
        body.append("Version: " + re.sub(r"`", "", version))
        body.append("Licence: " + re.sub(r"`", "", licence))
        body.append("Source:  " + re.sub(r"`", "", url))
        body.append("Texts:   " + ("\n         ".join(refs)))
        body.append("")
    lines += body

    for i, text in enumerate(order, 1):
        lines.append("=" * 72)
        lines.append("[%d]" % i)
        lines.append("")
        lines.append(text.rstrip())
        lines.append("")

    data = "\n".join(lines) + "\n"
    tmp = out + ".tmp"
    with open(tmp, "w", encoding="utf-8") as fh:
        fh.write(data)
    os.replace(tmp, out)


if __name__ == "__main__":
    main()
