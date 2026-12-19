#!/usr/bin/env python3
"""ThreadOS test: LWJGL - Minecraft's way to GLFW, OpenGL and OpenAL -
from Java.

LWJGL 3.4.1 (third_party/lwjgl), the release Minecraft 26.1 runs on.
Its native code - liblwjgl and the OpenGL, stb and tinyfd bindings -
is linked into java with GLFW, OSMesa and OpenAL Soft (apps/lwjgl;
the Makefile's `make java`), since nothing on ThreadOS loads a shared
library; its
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
- OpenAL, through dlopen("libopenal.so") on java itself: OpenAL Soft
  refuses a device it has not got (its backend throws, it catches -
  C++ exceptions inside java, libc/libceh.ld), opens ThreadOS's sound
  at the stream's 48 kHz, reports a call made wrong, and plays a tone
  to its end - which QEMU's HDA, writing what it plays into a file,
  plays: 600 Hz, a second and a half, resampled from 22050 Hz;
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
import time

sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
from ptest import *          # noqa: F401,F403
from ptest import check, summary, no64, wav_tone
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
# What LwjglTest.openal() says, in order, when LWJGL finds OpenAL Soft
# in java and it plays on ThreadOS's sound (the answers are those of
# the OpenAL 1.1 specification; altest, t_openal, has them from C)
OPENAL = [
    "openal another device refused ALC_INVALID_VALUE",
    "openal device ThreadOS Sound at 48000 Hz, OpenAL Soft 1.1 ALSOFT 1.25.2",
    "openal a source that is not there AL_INVALID_NAME",
    "openal played to the end, the offset moved, AL_NO_ERROR",
    "openal closed true",
]
TONE_HZ = 600


def played(wav, since, timeout=20):
    """What QEMU wrote of the sound from byte 'since' on, once it has
    written all that was played. OpenAL says a source has stopped when
    its mixer has taken the last samples, and closing the device lets
    the stream play them out; QEMU writes the file on its own timer,
    and only while a stream runs. So: once the file has not grown for
    a second and a half."""
    end = time.time() + timeout
    last, still = -1, time.time()
    while time.time() < end:
        size = os.path.getsize(wav) if os.path.exists(wav) else 0
        if size != last:
            last, still = size, time.time()
        elif time.time() - still >= 1.5:
            break
        time.sleep(0.25)
    return wav_tone(wav, since) if os.path.exists(wav) else None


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
        wav = os.path.join(work, "out.wav")
        q = Qemu(KERNEL, INITRD, img, sata=True, cpu_model="max", cpus=2,
                 ram_mib=2048, serial=os.path.join(work, "s.log"), audio=wav)
        try:
            check("the desktop came up", q.wait_desktop())
            W, H = q.size()
            q.mouse_home()
            q.mouse_goto(W - 60, H // 2)
            q.click_desktop()
            ev = Events(q, "lwjgltest")
            # command(), with the sound read between: the tone plays
            # before the window opens, and is heard to its end before
            # the program goes on to the window
            q.shells_up()
            start = len(q.serial())
            before = max(os.path.getsize(wav) - 44, 0) \
                if os.path.exists(wav) else 0
            q.type_line(RUN)
            q.wait_after(start, ["[lwjgltest] openal closed",
                                 "[%s] done, exit code" % JAVA],
                         timeout=600, line=True)
            tone = played(wav, before)
            out = q.wait_after(start, ["[lwjgltest] drawn",
                                       "[%s] done, exit code" % JAVA],
                               timeout=600)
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
            said = [l.strip()[len("[lwjgltest] "):]
                    for l in out.split("\n")
                    if l.strip().startswith("[lwjgltest] openal ")]
            for want in OPENAL:
                check("OpenAL: " + want[len("openal "):], want in said)
            check("... in that order, and nothing else (%d lines)" %
                  len(said), said == OPENAL)
            if said != OPENAL:
                print("\n".join("  said: " + l for l in said))
            peak, ms, hz = tone if tone else (0, 0, 0)
            check("QEMU played the tone: %.1f Hz for %.0f ms, peak %d" %
                  (hz, ms, peak),
                  tone is not None and abs(hz - TONE_HZ) <= 12 and
                  1300 <= ms <= 1800 and peak >= 2000)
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
