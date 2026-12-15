#!/usr/bin/env python3
"""ThreadOS test: Java - OpenJDK 25 built for ThreadOS - compiles and
runs programs.

make openjdk's JDK (Makefile: one static java with HotSpot's server VM
and every native library, the classes in lib/modules) is put on the
disk this test boots from the way pkg's package lays it out: the JDK in
/usr/lib/jvm/jdk-25, java, javac and jar linked from /usr/bin. Then,
typed into the shell on ThreadOS:

  java -version, through the link in /usr/bin, finds the JDK it belongs
  to and names the release the machine's own OpenJDK 25 names

  javac compiles scripts/tests/java/JProg.java, and the class it
  writes, read off the disk, is byte for byte the class the same
  release's javac writes on this machine

  java runs it - numbers to the last digit, text, collections, records
  and patterns, reflection, code hot enough for both JIT compilers, a
  null and a division by zero in compiled code, a stack overflow
  caught, the garbage collector, threads (a pool, locks, a parallel
  stream, virtual threads), files, zip and gzip, hashes, AES-GCM,
  ECDSA, time zones, TCP to a server on this machine and a server
  socket - and prints, line for line, what OpenJDK 25 prints running
  it here, on Linux; the file it writes is the file it writes here;
  and the JIT's log, read off the disk, has C2's compile of the hot
  method in it

  javac and jar make a jar of a program in a package, java -jar runs
  it, and Python's zipfile reads the jar off the disk

  java runs a program from its source file; one that fails is pointed
  at by file and line with the exception, and java ends with code 1

  javac says of a file it cannot compile what the machine's javac says

Run on its own or through scripts/run_tests.py.
"""

import glob
import os
import re
import shutil
import socket
import socketserver
import subprocess
import sys
import tempfile
import threading
import zipfile

sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
from ptest import *          # noqa: F401,F403
from ptest import check, summary, Ext2Image

BUILD = os.path.dirname(os.path.abspath(KERNEL64 or "build/x"))
SDK = os.path.join(BUILD, "jdk-sdk")
SRC = os.path.join(os.path.dirname(os.path.abspath(__file__)), "java")
PROMPT = "thread64>"
HOME = "/usr/lib/jvm/jdk-25"
# The machine's own JDK 25, the one OpenJDK was built with (BOOT_JDK in
# the Makefile): the independent half
HOST_JDK = (glob.glob("/usr/lib/jvm/java-25-openjdk-*") or [None])[0]
# Two cores, which QEMU runs in turns on one thread of the host. Each
# on a thread of its own (QEMU's default here, with no KVM) a Java
# virtual machine now and then ends with its heap or its profile data
# broken - in G1's or Serial's young collection, in C1 reading a
# method's profile - on ThreadOS (3 runs of javac in 20) and on Linux
# 6.8 with the machine's own JDK under the same QEMU (G1's evacuation,
# 1 in 15): the emulation's doing, not either system's. In turns, 30
# runs on ThreadOS went through.
ACCEL = "tcg,thread=single"
# What a JDK on this machine would pick up from the environment and
# print a word about
QUIET = {k: v for k, v in os.environ.items()
         if k not in ("JAVA_TOOL_OPTIONS", "_JAVA_OPTIONS",
                      "JDK_JAVA_OPTIONS", "CLASSPATH")}


class Echo(socketserver.StreamRequestHandler):
    def handle(self):
        try:
            self.wfile.write(self.rfile.readline())
        except OSError:
            pass


class Server(socketserver.ThreadingTCPServer):
    daemon_threads = True
    allow_reuse_address = True


def closed_port():
    """A port on this machine nothing listens on"""
    s = socket.socket()
    s.bind(("127.0.0.1", 0))
    port = s.getsockname()[1]
    s.close()
    return port


def host(tool, *args, cwd=None):
    return subprocess.run([os.path.join(HOST_JDK, "bin", tool)] + list(args),
                          capture_output=True, env=QUIET, cwd=cwd,
                          timeout=600)


def make_disk(work):
    tree = os.path.join(work, "tree")
    os.mkdir(tree)
    # cp -a keeps the links in /usr/bin
    subprocess.run(["cp", "-a", os.path.join(SDK, "usr"), tree], check=True)
    for d in ("tmp", "w"):
        os.mkdir(os.path.join(tree, d))
        os.chmod(os.path.join(tree, d), 0o1777)
    shutil.copytree(SRC, os.path.join(tree, "w"), dirs_exist_ok=True)
    size = int(subprocess.run(["du", "-sm", tree], check=True,
                              capture_output=True, text=True).stdout.split()[0])
    img = os.path.join(work, "disk.img")
    subprocess.run(["truncate", "-s", "%dM" % (size + 256), img], check=True)
    subprocess.run(["mke2fs", "-q", "-F", "-t", "ext2", "-b", "4096",
                    "-L", "ThreadOS", "-d", tree, img], check=True)
    return img


def in_order(want, out):
    """Every line of want in out, one after another: the first one that
    is not, or None"""
    at = 0
    for line in want:
        i = out.find(line, at)
        if i < 0:
            return line
        at = i + len(line)
    return None


def on(q, prog, args, timeout=900):
    """What prog printed - the serial port's bytes as the UTF-8 they
    are - and the code it ended with"""
    out = q.command("run %s %s" % (prog, args),
                    "[%s] done, exit code" % prog, timeout=timeout, line=True)
    out = out.encode("latin-1", "replace").decode("utf-8", "replace")
    m = re.search(r"\[%s\] done, exit code (-?\d+)" % re.escape(prog), out)
    return out.replace("\r", ""), (int(m.group(1)) if m else None)


def main():
    print("--- Java on ThreadOS ---")
    if not os.path.exists(os.path.join(SDK, "done.stamp")):
        print("SKIPPED: no " + SDK + " - make openjdk")
        return summary()
    if not HOST_JDK:
        print("SKIPPED: no JDK 25 on this machine to compare with")
        return summary()

    work = tempfile.mkdtemp()
    try:
        srv = Server(("127.0.0.1", 0), Echo)
        threading.Thread(target=srv.serve_forever, daemon=True).start()
        port, closed = srv.server_address[1], closed_port()

        # The independent half: the machine's own OpenJDK 25
        here = os.path.join(work, "here")
        for d in ("classes", "out", "broken"):
            os.makedirs(os.path.join(here, d))
        jprog = os.path.join(SRC, "JProg.java")
        res = host("javac", "-d", os.path.join(here, "classes"), jprog)
        check("javac on this machine compiles JProg.java",
              res.returncode == 0)
        with open(os.path.join(here, "classes", "JProg.class"), "rb") as f:
            want_class = f.read()
        res = host("java", "-cp", os.path.join(here, "classes"), "JProg",
                   "127.0.0.1", str(port), str(closed),
                   os.path.join(here, "out"))
        text = res.stdout.decode("utf-8", "replace")
        want = [l for l in text.splitlines() if l.strip()]
        if res.returncode:
            print(res.stderr.decode(errors="replace")[-2000:])
        check("OpenJDK 25 on this machine runs JProg to its end (%d lines)"
              % len(want), res.returncode == 0 and want[-1:] == ["the end"])
        with open(os.path.join(here, "out", "jprog.out"), "rb") as f:
            want_file = f.read()
        version = host("java", "-version").stderr.decode().splitlines()
        # the file's path is the one thing in javac's message that differs
        broken = host("javac", "-d", os.path.join(here, "broken"),
                      os.path.join(SRC, "Broken.java"))
        want_broken = broken.stderr.decode().replace(
            os.path.join(SRC, "Broken.java"), "/w/Broken.java")

        img = make_disk(work)
        q = Qemu(KERNEL, INITRD, img, sata=True, append=TEXT_MODE,
                 cpu_model="max", ram_mib=2048, cpus=2, accel=ACCEL,
                 serial=os.path.join(work, "s.log"))
        try:
            q.wait_serial(PROMPT, timeout=120)

            out, code = on(q, "/usr/bin/java", "-version")
            check("java -version, through /usr/bin, names the release the "
                  "machine's OpenJDK names ('%s')" % version[0],
                  version[0] in out and "OpenJDK 64-Bit Server VM" in out
                  and code == 0)

            out, code = on(q, "/usr/bin/javac", "-d /tmp/c /w/JProg.java")
            if code != 0:
                print(out[-3000:])
            check("javac compiles JProg.java (exit code %s)" % code,
                  code == 0)

            out, code = on(q, "/usr/bin/java",
                           "-Xlog:jit+compilation=debug:file=/tmp/jit.log "
                           "-cp /tmp/c JProg 10.0.2.2 %d %d /tmp"
                           % (port, closed))
            missing = in_order(want, out)
            if missing:
                print("ThreadOS's run, to its end:\n" +
                      "\n".join(out.split("\n")[-30:]))
            check("JProg prints, line for line, what OpenJDK on Linux "
                  "prints (%d lines; first missing: %s)"
                  % (len(want), missing), missing is None and code == 0)

            out, code = on(q, "/usr/bin/javac", "-d /tmp/h /w/hello/Hello.java")
            out2, code2 = on(q, "/usr/bin/jar",
                             "--create --file /tmp/hello.jar "
                             "--main-class hello.Hello -C /tmp/h .")
            check("javac and jar make a jar of a program in a package "
                  "(exit codes %s, %s)" % (code, code2),
                  code == 0 and code2 == 0)
            out, code = on(q, "/usr/bin/java", "-jar /tmp/hello.jar one two")
            check("java -jar runs it", "Hello from a jar: one two" in out and
                  code == 0)

            out, code = on(q, "/usr/bin/java", "/w/JBad.java")
            if code != 1:
                print(out[-1500:])
            check("java runs a program from its source file",
                  "weighing" in out)
            check("one that fails is pointed at by file and line, with the "
                  "exception",
                  'Exception in thread "main" java.lang.ArithmeticException: '
                  "/ by zero" in out and
                  "\tat JBad.weigh(JBad.java:7)" in out and
                  "\tat JBad.main(JBad.java:12)" in out)
            check("and java ends with code 1 (%s)" % code, code == 1)

            out, code = on(q, "/usr/bin/javac", "-d /tmp/b /w/Broken.java")
            if want_broken not in out:
                print(out[-1500:])
            check("javac's message for a file it cannot compile is the "
                  "machine's javac's, and code 1 (%s)" % code,
                  "error: ';' expected" in want_broken and
                  want_broken in out and code == 1)
            q.command("sync", PROMPT, timeout=60)
        finally:
            q.close()

        disk = Ext2Image(img)
        got = disk.read("/tmp/c/JProg.class")
        check("the class javac wrote, read off the disk, is the one the "
              "machine's javac writes (%s B, %d B)"
              % (len(got) if got else "no file", len(want_class)),
              got == want_class)
        got = disk.read("/tmp/jprog.out")
        check("so is the file JProg wrote (%s B)"
              % (len(got) if got else "no file"), got == want_file)
        log = (disk.read("/tmp/jit.log") or b"").decode(errors="replace")
        c2 = re.search(r"\s4\s+JProg::mix \(", log)
        check("the JIT's log has C2's compile of JProg.mix (%d lines)"
              % len(log.splitlines()), c2 is not None)
        jar = disk.read("/tmp/hello.jar")
        names, manifest = [], ""
        if jar:
            jp = os.path.join(work, "hello.jar")
            with open(jp, "wb") as f:
                f.write(jar)
            with zipfile.ZipFile(jp) as z:
                names = z.namelist()
                manifest = z.read("META-INF/MANIFEST.MF").decode()
        check("Python's zipfile reads the jar: its class and its main class "
              "(%s)" % names,
              "hello/Hello.class" in names and
              "Main-Class: hello.Hello" in manifest)
    finally:
        shutil.rmtree(work, ignore_errors=True)
    return summary()


if __name__ == "__main__":
    sys.exit(main())
