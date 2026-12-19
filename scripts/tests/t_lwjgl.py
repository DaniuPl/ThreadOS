#!/usr/bin/env python3
"""ThreadOS test: LWJGL - Minecraft's way to GLFW and OpenGL - from Java.

LWJGL 3.4.1 (third_party/lwjgl), the release Minecraft 26.1 runs on.
Its native code - liblwjgl and the OpenGL, stb and tinyfd bindings -
is linked into java with GLFW and OSMesa (apps/lwjgl; the Makefile's
`make java`), since nothing on ThreadOS loads a shared library; its
Java half is a jar of the release's sources built as LWJGL builds it
(`make lwjgl`), which a program brings along as Minecraft brings its
own. On Java 25 LWJGL calls native code through java.lang.foreign:
every GLFW and OpenGL call is a downcall, every callback an upcall
stub HotSpot makes. scripts/tests/java/LwjglTest.java is glfwtest
(libc/tests/glfwtest.c) again, in Java, as Minecraft writes it -
compiled here by the JDK the build ran on - and runs from a disk with
the JDK, started as Minecraft's launcher starts it
(--enable-native-access). The test reads it back:

- java says the system is Linux (os.name), the name LWJGL - and JNA,
  and Minecraft - choose their code by, with ThreadOS's own release
  as os.version (apps/java/patches/os-name-linux.patch);
- LWJGL's version is the jar's, and its native libraries load as
  java's own: not a word from the VM about them, no exception;
- stb_image (liblwjgl_stb, through JNI) decodes a PNG that the JDK's
  javax.imageio wrote, to the pixels the program set;
- and then everything t_glfw holds glfwtest to (t_glfw.exercise),
  with GLFW reached through dlopen("libglfw.so") and OpenGL through
  dlopen("libGL.so.1") on java itself: the monitor, llvmpipe's core
  profile, the clipboard, the picture pixel by pixel, the keys by
  GLFW's numbers, the pointer, the cursor disabled, the whole screen
  and back, the focus, Alt+F4 - each a Java callback GLFW called.

Run on its own or through scripts/run_tests.py.
"""

import os
import re
import shutil
import subprocess
import sys
import tempfile

sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
from ptest import *          # noqa: F401,F403
from ptest import check, summary, no64
from t_glfw import Events, exercise, glfw_constants

BUILD = os.path.dirname(os.path.abspath(KERNEL64 or "build/x"))
SDK = os.path.join(BUILD, "java-sdk")
JAR = os.path.join(BUILD, "lwjgl", "lwjgl.jar")
HOST_JDK = os.environ.get("BOOT_JDK", "/usr/lib/jvm/java-25-openjdk-amd64")
SRC = os.path.join(os.path.dirname(os.path.abspath(__file__)), "java",
                   "LwjglTest.java")
JAVA = "/usr/bin/java"
RUN = ("run %s --enable-native-access=ALL-UNNAMED -cp /w/lwjgl.jar:/w "
       "LwjglTest" % JAVA)
# LwjglTest.stb()'s pixels, 0xRRGGBB, left to right and top to bottom
PIXELS = [0x102030, 0x405060, 0x708090, 0xA0B0C0, 0xD0E0F0, 0x123456]


def compile_test(work):
    env = {k: v for k, v in os.environ.items()
           if k not in ("JAVA_TOOL_OPTIONS", "_JAVA_OPTIONS", "CLASSPATH")}
    out = os.path.join(work, "classes")
    os.mkdir(out)
    res = subprocess.run([os.path.join(HOST_JDK, "bin", "javac"),
                          "--release", "25", "-cp", JAR, "-d", out, SRC],
                         env=env, capture_output=True, text=True)
    if res.returncode:
        print(res.stdout + res.stderr)
    return out if res.returncode == 0 else None


def make_disk(work, classes):
    tree = os.path.join(work, "tree")
    os.mkdir(tree)
    # cp -a keeps the symbolic link /usr/bin/java
    subprocess.run(["cp", "-a", os.path.join(SDK, "usr"), tree], check=True)
    for d in ("tmp", "w"):
        os.mkdir(os.path.join(tree, d))
        os.chmod(os.path.join(tree, d), 0o1777)
    shutil.copy(JAR, os.path.join(tree, "w", "lwjgl.jar"))
    for f in os.listdir(classes):
        shutil.copy(os.path.join(classes, f), os.path.join(tree, "w", f))
    size = int(subprocess.run(["du", "-sm", tree], check=True,
                              capture_output=True, text=True).stdout.split()[0])
    img = os.path.join(work, "disk.img")
    subprocess.run(["truncate", "-s", "%dM" % (size + 128), img], check=True)
    subprocess.run(["mke2fs", "-q", "-F", "-t", "ext2", "-b", "4096",
                    "-L", "ThreadOS", "-d", tree, img], check=True)
    shutil.rmtree(tree)
    return img


def main():
    print("--- LWJGL in Java on ThreadOS ---")
    reason = no64()
    if reason:
        print("SKIPPED: " + reason)
        return summary()
    for need, how in ((os.path.join(SDK, "done.stamp"), "make java"),
                      (JAR, "make lwjgl")):
        if not os.path.exists(need):
            print("SKIPPED: no %s - %s" % (need, how))
            return summary()
    G = glfw_constants()

    work = tempfile.mkdtemp()
    try:
        classes = compile_test(work)
        check("LwjglTest.java compiles against the jar of LWJGL's release",
              classes is not None)
        if classes is None:
            return summary()
        img = make_disk(work, classes)
        q = Qemu(KERNEL, INITRD, img, sata=True, cpu_model="max", cpus=2,
                 ram_mib=2048, serial=os.path.join(work, "s.log"))
        try:
            check("the desktop came up", q.wait_desktop())
            W, H = q.size()
            q.mouse_home()
            q.mouse_goto(W - 60, H // 2)
            q.click_desktop()
            ev = Events(q, "lwjgltest")
            out = q.command(RUN, ["[lwjgltest] drawn",
                                  "[%s] done, exit code" % JAVA], timeout=600)
            out = out.replace("\r", "")
            if "[lwjgltest] drawn" not in out:
                print(out[-4000:])

            def line(prefix):
                m = re.search(r"^\[lwjgltest\] %s ?(.*)$" % prefix, out, re.M)
                return m.group(1) if m else None

            v = line("lwjgl") or ""
            m = re.match(r"(\S+) java (\S+) on (.+) (\S+)$", v)
            check("LWJGL is the jar's, %s (%s)" % ("3.4.1+threados", v),
                  m is not None and m.group(1) == "3.4.1+threados")
            check("on ThreadOS's Java 25 (%s)" % (m.group(2) if m else None),
                  m is not None and m.group(2).startswith("25.") and
                  m.group(2).endswith("-threados"))
            check("which says the system is Linux, ThreadOS's release its "
                  "version (os.name %s, os.version %s)" %
                  (m.group(3) if m else None, m.group(4) if m else None),
                  m is not None and m.group(3) == "Linux" and
                  m.group(4) == "1.0")
            want = "3x2 3 " + "".join("%06x" % p for p in PIXELS)
            check("stb_image, through JNI, decodes the PNG javax.imageio "
                  "wrote: 3x2, RGB, the pixels set (%s)" % line("stb"),
                  line("stb") == want)
            check("LWJGL's native libraries load as java's own: no word "
                  "from the VM, no exception",
                  "WARNING" not in out and "Exception" not in out and
                  "Error" not in out)
            exercise(q, ev, out, "lwjgltest", JAVA, G)
        finally:
            q.close()
    finally:
        shutil.rmtree(work, ignore_errors=True)
    return summary()


if __name__ == "__main__":
    sys.exit(main())
