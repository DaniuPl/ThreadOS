#!/usr/bin/env python3
"""ThreadOS test: the native libraries Minecraft loads besides LWJGL's
core - FreeType, jemalloc and JNA - from Java.

Minecraft 26.1 brings LWJGL's FreeType and jemalloc bindings and JNA
(for its system report and its narrator) in its jars, with native
libraries for every system but ThreadOS, which loads none: java
carries the three (the Makefile's `make java`) - FreeType whole, not
the JDK's trimmed copy; jemalloc with LWJGL's je_ names, which LWJGL
opens by the path the JDK names (apps/java/patches/
lwjgl-jemalloc-path.patch); JNA's jnidispatch, which JNA asks the JDK
for by name (apps/java/patches/jna-system-library.patch). The Java halves are
jars of the releases' sources (`make lwjgl jna`), a program bringing
its own as Minecraft does. scripts/tests/java/McNatives.java uses the
three as the game does, started as its launcher starts it
(--enable-native-access, java.library.path and jna.tmpdir its natives
directory), and the test holds what it says to another reading of the
same things here:

- FreeType: LWJGL finds every function it binds (counted in the
  binding's source), the release is the archive's; the face's family is
  what FreeType on this machine reads and its glyph count fontTools';
  characters map to the glyphs of fontTools' cmap through FreeType's
  cache, the face opened by a request back into Java; outlines in font
  units are fontTools' points, contours and on-curve flags, advances
  its hmtx; glyphs drawn unhinted at 48 pixels are, pixel for pixel,
  what FreeType on this machine (freetype-py) draws; a BDF font this
  test writes is read back - family, charset and bits;
- jemalloc: it is LWJGL's allocator; every function bound; its
  version the archive's VERSION; four arenas a core, and one for
  blocks over its oversize threshold (the source's); its size classes
  (100 bytes are 112, 5000 are 5120); a block aligned to 64 KiB; its
  statistics grow and fall by a 64 MiB block; four threads allocate,
  fill and check 80,000 blocks at once with not one byte wrong;
- JNA: its version and its native half's are the release's
  (common.xml), loaded from java itself with nothing unpacked; and
  through it the C library in java: getpid is the process's, snprintf
  with variable arguments formats as C does, qsort calls a Java
  comparator back and sorts, uname fills a Structure with ThreadOS's
  names (the C library's), a failed open throws with ENOENT, strlen
  reads native Memory;
- and with jemalloc's name set back to LWJGL's own, LWJGL gives
  jemalloc up and takes the C library's malloc, and with jna.nosys set
  back to JNA's default, JNA goes looking for a library to unpack and
  finds none - the JDK patches are what make each find java's.

Run on its own or through scripts/run_tests.py.
"""

import glob
import os
import re
import shutil
import subprocess
import sys
import tarfile
import tempfile

sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
from ptest import *          # noqa: F401,F403
from ptest import check, summary, no64

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
BUILD = os.path.dirname(os.path.abspath(KERNEL64 or "build/x"))
SDK = os.path.join(BUILD, "java-sdk")
LWJGL_JAR = os.path.join(BUILD, "lwjgl", "lwjgl.jar")
JNA_JAR = os.path.join(BUILD, "jna", "jna.jar")
LWJGL_M = glob.glob(os.path.join(BUILD, "lwjgl", "lwjgl3-*", "modules",
                                 "lwjgl"))
HOST_JDK = os.environ.get("BOOT_JDK", "/usr/lib/jvm/java-25-openjdk-amd64")
SRC = os.path.join(os.path.dirname(os.path.abspath(__file__)), "java",
                   "McNatives.java")
FONT = os.path.join(ROOT, "fonts", "sans.ttf")
PROMPT = "thread64>"
JAVA = "/usr/bin/java"
DONE = "[%s] done, exit code" % JAVA
CPUS = 2
# As Minecraft's launcher starts the game: its natives directory (/w/n)
# for java.library.path, JNA's and LWJGL's unpacking. The names are
# short: the shell takes a line of 255 characters at most
RUN = ("run %s --enable-native-access=ALL-UNNAMED "
       "-Djava.library.path=/w/n -Djna.tmpdir=/w/n "
       "-Dorg.lwjgl.system.SharedLibraryExtractPath=/w/n "
       "%s-cp /w/l.jar:/w/j.jar:/w McNatives /w/s.ttf /w/t.bdf %s")
OUTLINED = "ga@R"
DRAWN = "gR"
PIXELS = 48
# A BDF font of one glyph, and the rows of its bitmap
BDF_ROWS = [0x18, 0x24, 0x42, 0x7E, 0x42, 0x42, 0x42, 0x00]
BDF = """STARTFONT 2.1
FONT -ThreadOS-TestBDF-Medium-R-Normal--8-80-75-75-C-80-ISO10646-1
SIZE 8 75 75
FONTBOUNDINGBOX 8 8 0 0
STARTPROPERTIES 5
FAMILY_NAME "TestBDF"
CHARSET_REGISTRY "ISO10646"
CHARSET_ENCODING "1"
FONT_ASCENT 8
FONT_DESCENT 0
ENDPROPERTIES
CHARS 1
STARTCHAR A
ENCODING 65
SWIDTH 500 0
DWIDTH 8 0
BBX 8 8 0 0
BITMAP
%s
ENDCHAR
ENDFONT
""" % "\n".join("%02X" % r for r in BDF_ROWS)
CMAP_CHARS = "Minecraft \u00e9\u017c\u0142\u20ac\u4e00"


def bound_functions(path, lib):
    """The functions a LWJGL binding looks up when it loads, from its
    source: name, and whether it may be missing"""
    with open(path, encoding="utf-8") as f:
        src = f.read()
    return re.findall(r"^\s+\w+\s+= apiGetFunctionAddress(Optional)?\(%s, "
                      r"\"(\w+)\"\)" % lib, src, re.M)


def jna_versions():
    """JNA's version and its native half's, as its build file has them"""
    tar = glob.glob(os.path.join(ROOT, "third_party", "jna", "jna-*.tar.xz"))[0]
    with tarfile.open(tar) as t:
        m = [n for n in t.getnames() if n.endswith("/common.xml")][0]
        xml = t.extractfile(m).read().decode()
    p = dict(re.findall(r'<property name="([\w.]+)" value="([^"$]*)"', xml))
    return ("%s.%s.%s" % (p["jna.major"], p["jna.minor"], p["jna.revision"]),
            "%s.%s.%s" % (p["jni.major"], p["jni.minor"], p["jni.revision"]))


def jemalloc_file(name):
    tar = glob.glob(os.path.join(ROOT, "third_party", "jemalloc",
                                 "jemalloc-*.tar.bz2"))[0]
    with tarfile.open(tar) as t:
        m = [n for n in t.getnames()
             if n.split("/", 1)[-1] == name][0]
        return t.extractfile(m).read().decode()


def jemalloc_version():
    return jemalloc_file("VERSION").strip()


def jemalloc_oversize():
    m = re.search(r"#define OVERSIZE_THRESHOLD_DEFAULT \((\d+) << (\d+)\)",
                  jemalloc_file("include/jemalloc/internal/arena.h"))
    return int(m.group(1)) << int(m.group(2))


def freetype_release():
    tar = glob.glob(os.path.join(ROOT, "third_party", "freetype-*.tar.xz"))[0]
    return re.search(r"freetype-([\d.]+)\.tar", tar).group(1)


def uname_release():
    with open(os.path.join(ROOT, "libc", "overlay", "src", "threados",
                           "syscall.c"), encoding="utf-8") as f:
        return re.search(r'copy_name\(u->release, "([^"]+)"\)',
                         f.read()).group(1)


def font_expectations():
    """What fontTools and FreeType on this machine read of the font"""
    from fontTools.ttLib import TTFont
    import freetype
    tt = TTFont(FONT)
    glyf, hmtx = tt["glyf"], tt["hmtx"]
    cmap = tt.getBestCmap()
    want = {"num_glyphs": tt["maxp"].numGlyphs}
    want["cmap"] = " ".join("%04x:%d" % (ord(c), tt.getGlyphID(cmap[ord(c)])
                                         if ord(c) in cmap else 0)
                            for c in CMAP_CHARS)
    outlines = {}
    for ch in OUTLINED:
        name = cmap[ord(ch)]
        coords, ends, flags = glyf[name].getCoordinates(glyf)
        pts = ";".join("%d,%d,%d" % (x, y, f & 1)
                       for (x, y), f in zip(coords, flags))
        outlines[ch] = "advance %d ends %s points %s" % (
            hmtx[name][0], ",".join(str(e) for e in ends), pts)
    want["outlines"] = outlines
    face = freetype.Face(FONT)
    want["family"] = face.family_name.decode()
    face.set_pixel_sizes(0, PIXELS)
    bitmaps = {}
    for ch in DRAWN:
        face.load_char(ch, freetype.FT_LOAD_RENDER |
                       freetype.FT_LOAD_NO_HINTING)
        g = face.glyph
        bm = g.bitmap
        buf = bytes(bm.buffer)
        px = bytes(buf[y * bm.pitch + x] for y in range(bm.rows)
                   for x in range(bm.width))
        bitmaps[ch] = (bm.width, bm.rows, g.bitmap_left, g.bitmap_top, px)
    want["bitmaps"] = bitmaps
    return want


def compile_test(work):
    env = {k: v for k, v in os.environ.items()
           if k not in ("JAVA_TOOL_OPTIONS", "_JAVA_OPTIONS", "CLASSPATH")}
    out = os.path.join(work, "classes")
    os.mkdir(out)
    res = subprocess.run([os.path.join(HOST_JDK, "bin", "javac"),
                          "--release", "25", "-cp",
                          LWJGL_JAR + ":" + JNA_JAR, "-d", out, SRC],
                         env=env, capture_output=True, text=True)
    if res.returncode:
        print(res.stdout + res.stderr)
    return out if res.returncode == 0 else None


def make_disk(work, classes):
    tree = os.path.join(work, "tree")
    os.mkdir(tree)
    # cp -a keeps the symbolic link /usr/bin/java
    subprocess.run(["cp", "-a", os.path.join(SDK, "usr"), tree], check=True)
    for d in ("tmp", "w", "w/n"):
        os.mkdir(os.path.join(tree, d))
        os.chmod(os.path.join(tree, d), 0o1777)
    w = os.path.join(tree, "w")
    shutil.copy(LWJGL_JAR, os.path.join(w, "l.jar"))
    shutil.copy(JNA_JAR, os.path.join(w, "j.jar"))
    shutil.copy(FONT, os.path.join(w, "s.ttf"))
    with open(os.path.join(w, "t.bdf"), "w") as f:
        f.write(BDF)
    for f in os.listdir(classes):
        shutil.copy(os.path.join(classes, f), os.path.join(w, f))
    size = int(subprocess.run(["du", "-sm", tree], check=True,
                              capture_output=True, text=True).stdout.split()[0])
    img = os.path.join(work, "disk.img")
    subprocess.run(["truncate", "-s", "%dM" % (size + 256), img], check=True)
    subprocess.run(["mke2fs", "-q", "-F", "-t", "ext2", "-b", "4096",
                    "-L", "ThreadOS", "-d", tree, img], check=True)
    shutil.rmtree(tree)
    return img


def code_of(out):
    m = re.search(r"\[%s\] done, exit code (-?\d+)" % re.escape(JAVA), out)
    return int(m.group(1)) if m else None


def said(out):
    """McNatives' lines, by what they start with"""
    lines = {}
    for l in out.split("\n"):
        l = l.strip()
        if l.startswith("[mcnatives] "):
            l = l[len("[mcnatives] "):]
            key = " ".join(l.split(" ")[:2])
            if key.startswith(("freetype outline", "freetype bitmap")):
                key = " ".join(l.split(" ")[:3])
            lines[key] = l
    return lines


def run_part(q, part, props=""):
    cmd = RUN % (JAVA, props, part)
    assert len(cmd) <= 255, cmd
    out = q.command(cmd, DONE, timeout=600, line=True)
    out = out.replace("\r", "")
    if code_of(out) != 0 or "Exception" in out or "Error" in out:
        print("\n".join(out.split("\n")[-30:]))
    return out


def check_freetype(out, want):
    got = said(out)
    fns = bound_functions(os.path.join(
        LWJGL_M[0], "freetype", "src", "generated", "java", "org", "lwjgl",
        "util", "freetype", "FreeType.java"), "FREETYPE")
    n = len(fns)
    check("FreeType: LWJGL finds all %d functions its binding looks up (%s)"
          % (n, got.get("freetype functions")),
          n > 200 and got.get("freetype functions") ==
          "freetype functions %d %d" % (n, n))
    rel = freetype_release()
    check("FreeType is the archive's release, %s (%s)" %
          (rel, got.get("freetype version")),
          got.get("freetype version") == "freetype version " + rel)
    check("the face: family %s, as FreeType here reads it, %d glyphs, as "
          "fontTools counts them (%s)" % (want["family"], want["num_glyphs"],
                                          got.get("freetype face")),
          got.get("freetype face") == "freetype face %s %d" %
          (want["family"], want["num_glyphs"]))
    cm = got.get("freetype cmap") or ""
    check("characters to glyphs through FreeType's cache are fontTools' "
          "cmap, the face opened once by the cache's request back into "
          "Java, the face's own lookup the same (%s)" % cm,
          cm == "freetype cmap %s requests 1 same true" % want["cmap"])
    for ch in OUTLINED:
        g = got.get("freetype outline " + ch) or ""
        w = "freetype outline %s %s" % (ch, want["outlines"][ch])
        check("the outline of '%s' in font units is fontTools': advance, "
              "contours, every point and its on-curve flag (%d points)" %
              (ch, w.count(";") + 1), g == w)
        if g != w:
            print("  ThreadOS: " + g[:300] + "\n  fontTools: " + w[:300])
    for ch in DRAWN:
        g = (got.get("freetype bitmap " + ch) or "").split(" ")
        ww, wh, wl, wt, wpx = want["bitmaps"][ch]
        ok = len(g) == 8 and g[3:7] == [str(ww), str(wh), str(wl), str(wt)]
        px = bytes.fromhex(g[7]) if ok and len(g[7]) == 2 * ww * wh else None
        diff = max(abs(a - b) for a, b in zip(px, wpx)) if px else None
        same = sum(1 for a, b in zip(px, wpx) if a == b) if px else 0
        check("'%s' drawn unhinted at %d pixels is what FreeType here draws: "
              "%dx%d at %d,%d, %d of %d pixels the same, none off by more "
              "than one level (%s)" % (ch, PIXELS, ww, wh, wl, wt, same,
                                       ww * wh, diff),
              px is not None and diff <= 1 and sum(wpx) > 0)
    bits = "".join("%02x" % r for r in BDF_ROWS)
    check("a BDF font: its family, charset ISO10646-1 and the bits of its "
          "glyph (%s)" % got.get("freetype bdf"),
          got.get("freetype bdf") ==
          "freetype bdf TestBDF ISO10646-1 8x8 " + bits)


def check_jemalloc(out):
    got = said(out)
    check("jemalloc is LWJGL's allocator (%s)" % got.get("jemalloc allocator"),
          got.get("jemalloc allocator") ==
          "jemalloc allocator org.lwjgl.system.jemalloc.JEmallocAllocator")
    fns = bound_functions(os.path.join(
        LWJGL_M[0], "jemalloc", "src", "generated", "java", "org", "lwjgl",
        "system", "jemalloc", "JEmalloc.java"), "JEMALLOC")
    n = len(fns)
    check("LWJGL finds all %d jemalloc functions its binding looks up (%s)"
          % (n, got.get("jemalloc functions")),
          n >= 20 and got.get("jemalloc functions") ==
          "jemalloc functions %d %d" % (n, n))
    v = jemalloc_version()
    check("its version is the archive's, %s" % v,
          got.get("jemalloc version") == "jemalloc version " + v)
    # jemalloc spreads threads over four arenas a core and keeps one
    # more for blocks over its threshold (jemalloc_init.c)
    big = jemalloc_oversize()
    check("four arenas a core, %d cores, and one for blocks over %d MiB "
          "(%s)" % (CPUS, big >> 20, got.get("jemalloc arenas")),
          big >= 1 << 20 and got.get("jemalloc arenas") ==
          "jemalloc arenas %d auto %d oversize %d cpus %d"
          % (4 * CPUS + 1, 4 * CPUS, big, CPUS))
    check("its size classes: 100 bytes are 112, 5000 are 5120 (%s)" %
          got.get("jemalloc usable"),
          got.get("jemalloc usable") == "jemalloc usable 100 112 5000 5120")
    check("a block aligned to 64 KiB", got.get("jemalloc aligned") ==
          "jemalloc aligned 65536 true")
    check("its statistics grow by a 64 MiB block and fall by it (%s)" %
          got.get("jemalloc stats"),
          got.get("jemalloc stats") == "jemalloc stats grew 64 MiB, fell 64 MiB")
    check("four threads allocate, fill and check 80000 blocks at once, "
          "not one wrong (%s)" % got.get("jemalloc threads"),
          got.get("jemalloc threads") ==
          "jemalloc threads 4 allocations 80000 wrong 0")


def check_jna(out):
    got = said(out)
    v, n = jna_versions()
    check("JNA %s, its native half %s (%s)" % (v, n, got.get("jna version")),
          got.get("jna version") ==
          "jna version %s native %s pointer 8" % (v, n))
    check("loaded from java itself, nothing unpacked (%s)" %
          got.get("jna loaded"),
          got.get("jna loaded") == "jna loaded from java itself, unpacked 0")
    m = re.match(r"jna getpid (\d+) (\d+)$", got.get("jna getpid") or "")
    check("getpid through JNA is the process's (%s)" % got.get("jna getpid"),
          m is not None and m.group(1) == m.group(2) and int(m.group(1)) > 0)
    s = "%d %s %.2f %d" % (42, "abc", 3.14159, -7)
    check("snprintf with variable arguments formats as C does (%s)" %
          got.get("jna snprintf"),
          got.get("jna snprintf") == "jna snprintf %d %s" % (len(s), s))
    check("qsort calls a Java comparator back and sorts 1000 numbers (%s)"
          % got.get("jna qsort"),
          got.get("jna qsort") == "jna qsort 1000 sorted true calls more "
          "than 1000")
    check("uname fills a Structure with the C library's names (%s)" %
          got.get("jna uname"),
          got.get("jna uname") == "jna uname 0 ThreadOS %s x86_64" %
          uname_release())
    check("a failed open throws with errno ENOENT (%s)" % got.get("jna errno"),
          got.get("jna errno") == "jna errno 2")
    check("strlen reads a string in native Memory",
          got.get("jna strlen") == "jna strlen 8")


def main():
    print("--- FreeType, jemalloc and JNA in Java on ThreadOS ---")
    reason = no64()
    if reason:
        print("SKIPPED: " + reason)
        return summary()
    for need, how in ((os.path.join(SDK, "done.stamp"), "make java"),
                      (LWJGL_JAR, "make lwjgl"), (JNA_JAR, "make jna")):
        if not os.path.exists(need):
            print("SKIPPED: no %s - %s" % (need, how))
            return summary()
    try:
        want = font_expectations()
    except ImportError as e:
        print("SKIPPED: %s - pip install freetype-py fonttools" % e)
        return summary()

    work = tempfile.mkdtemp()
    try:
        classes = compile_test(work)
        check("McNatives.java compiles against the jars of LWJGL's and "
              "JNA's releases", classes is not None)
        if classes is None:
            return summary()
        img = make_disk(work, classes)
        q = Qemu(KERNEL, INITRD, img, sata=True, append=TEXT_MODE,
                 cpu_model="max", cpus=CPUS, ram_mib=2048,
                 serial=os.path.join(work, "s.log"))
        try:
            q.wait_serial(PROMPT, timeout=120)
            # Each library in a java of its own, so that one that fails
            # does not hide the others
            outs = {}
            for part in ("freetype", "jemalloc", "jna"):
                outs[part] = out = run_part(q, part)
                check("the %s part runs to its end, java ending with 0, no "
                      "word of trouble" % part,
                      "[mcnatives] done" in out and code_of(out) == 0 and
                      "WARNING" not in out and "Exception" not in out and
                      "Error" not in out)
            check_freetype(outs["freetype"], want)
            check_jemalloc(outs["jemalloc"])
            check_jna(outs["jna"])

            # LWJGL's own name for it: found in the system, then asked
            # for its path with memory LWJGL cannot allocate yet
            out = run_part(q, "jemalloc",
                           "-Dorg.lwjgl.system.jemalloc.libname=jemalloc ")
            check("with jemalloc's name back at LWJGL's own, LWJGL gives it "
                  "up and allocates with the C library's malloc (%s)"
                  % said(out).get("jemalloc allocator"),
                  said(out).get("jemalloc allocator") ==
                  "jemalloc allocator org.lwjgl.system.MemoryManage$"
                  "StdlibAllocator" and
                  "NullPointerException" in out and
                  "SharedLibraryUtil.getLibraryPath" in out)

            out = run_part(q, "jna", "-Djna.nosys=true ")
            check("with jna.nosys back at JNA's default it looks for a "
                  "library to unpack and finds none (exit %s)" % code_of(out),
                  code_of(out) not in (0, None) and
                  "UnsatisfiedLinkError" in out and
                  "libjnidispatch.so) not found in resource path" in out)
        finally:
            q.close()
    finally:
        shutil.rmtree(work, ignore_errors=True)
    return summary()


if __name__ == "__main__":
    sys.exit(main())
