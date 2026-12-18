#!/usr/bin/env python3
"""ThreadOS test: Java - OpenJDK built for ThreadOS - runs programs.

OpenJDK's release, built against musl as the static JDK - one program,
java, with HotSpot and every native library of the JDK inside (Makefile:
`make java`) - is put on the disk this test boots from the way it lies
on an installed system: /usr/lib/jvm/java-25, and /usr/bin/java a link
into it. Then, typed into the shell on ThreadOS:

  java -version names the release and the server VM; java finds its
  home through the link it was started by (/proc/self/exe and dladdr,
  which the C library answers without a /proc or a dynamic linker)

  java runs scripts/tests/java/JProg.java from its source - javac
  compiles it in memory first - and every line it prints is the line
  the same release of OpenJDK prints running it here, on Linux and
  glibc: big integers and floating point to the last digit, Unicode,
  regular expressions, streams, records and pattern matching, method
  handles; loops hot enough for both JIT compilers; the exceptions the
  VM finds through a fault (a null, a division by zero, a stack
  overflown twice - its guard pages, which mprotect keeps); eight
  threads under a lock, a pool, a thousand virtual threads; the
  garbage collector through 400 MiB; SHA-2, SHA-3, HMAC, AES-GCM,
  Ed25519, CRC32 and gzip; dates in the JDK's own zone rules; files
  and directories; a TCP connection to a server on this machine. So
  is the file it writes, read off the disk afterwards

  a program that throws is pointed at by file and line, with the
  exception's name and message, and java ends with code 1

Run on its own or through scripts/run_tests.py.
"""

import os
import re
import shutil
import socketserver
import subprocess
import sys
import tempfile
import threading

sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
from ptest import *          # noqa: F401,F403
from ptest import check, summary, Ext2Image

BUILD = os.path.dirname(os.path.abspath(KERNEL64 or "build/x"))
SDK = os.path.join(BUILD, "java-sdk")
# The JDK the build was made with (the Makefile's BOOT_JDK): the same
# release, built for Linux by its distribution
HOST_JDK = os.environ.get("BOOT_JDK", "/usr/lib/jvm/java-25-openjdk-amd64")
SRC = os.path.join(os.path.dirname(os.path.abspath(__file__)), "java")
PROMPT = "thread64>"
JAVA = "/usr/bin/java"
DONE = "[%s] done, exit code" % JAVA
VERSION = "25.0.5.1"


class Echo(socketserver.StreamRequestHandler):
    """A line back as it came"""

    def handle(self):
        try:
            self.wfile.write(self.rfile.readline())
        except OSError:
            pass


class Server(socketserver.ThreadingTCPServer):
    daemon_threads = True
    allow_reuse_address = True


def make_disk(work):
    tree = os.path.join(work, "tree")
    os.mkdir(tree)
    # cp -a keeps the symbolic link /usr/bin/java
    subprocess.run(["cp", "-a", os.path.join(SDK, "usr"), tree], check=True)
    for d in ("tmp", "w"):
        os.mkdir(os.path.join(tree, d))
        os.chmod(os.path.join(tree, d), 0o1777)
    for s in ("JProg.java", "JBad.java"):
        shutil.copy(os.path.join(SRC, s), os.path.join(tree, "w", s))
    size = int(subprocess.run(["du", "-sm", tree], check=True,
                              capture_output=True, text=True).stdout.split()[0])
    img = os.path.join(work, "disk.img")
    subprocess.run(["truncate", "-s", "%dM" % (size + 128), img], check=True)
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


def java_on(q, args, timeout=900):
    out = q.command("run %s %s" % (JAVA, args), DONE, timeout=timeout,
                    line=True)
    return out.replace("\r", "")


def code_of(out):
    m = re.search(r"\[%s\] done, exit code (-?\d+)" % re.escape(JAVA), out)
    return int(m.group(1)) if m else None


def host_java(args, cwd):
    env = {k: v for k, v in os.environ.items()
           if k not in ("JAVA_TOOL_OPTIONS", "_JAVA_OPTIONS", "CLASSPATH")}
    return subprocess.run([os.path.join(HOST_JDK, "bin", "java")] + args,
                          cwd=cwd, env=env, capture_output=True, text=True,
                          timeout=600)


def main():
    print("--- Java on ThreadOS ---")
    if not os.path.exists(os.path.join(SDK, "done.stamp")):
        print("SKIPPED: no " + SDK + " - make java")
        return summary()

    work = tempfile.mkdtemp()
    try:
        srv = Server(("127.0.0.1", 0), Echo)
        threading.Thread(target=srv.serve_forever, daemon=True).start()
        port = srv.server_address[1]

        # The independent half: the same release on this machine's Linux
        here = os.path.join(work, "here")
        os.mkdir(here)
        res = host_java([os.path.join(SRC, "JProg.java"), "127.0.0.1",
                         str(port), here], here)
        want = [l for l in res.stdout.splitlines() if l.strip()]
        if res.returncode:
            print(res.stderr[-2000:])
        check("OpenJDK %s on this machine runs JProg.java to its end "
              "(%d lines)" % (VERSION, len(want)),
              res.returncode == 0 and want and want[-1] == "the end")
        with open(os.path.join(here, "jprog.out"), encoding="utf-8") as f:
            want_file = f.read()
        bad = host_java([os.path.join(SRC, "JBad.java")], here)
        want_bad = [l.strip() for l in (bad.stdout + bad.stderr).splitlines()
                    if l.strip()]
        check("and JBad.java fails there, with code 1 and a trace (%d lines)"
              % len(want_bad), bad.returncode == 1 and len(want_bad) >= 4)

        img = make_disk(work)
        q = Qemu(KERNEL, INITRD, img, sata=True, append=TEXT_MODE,
                 cpu_model="max", ram_mib=2048,
                 serial=os.path.join(work, "s.log"))
        try:
            q.wait_serial(PROMPT, timeout=120)

            out = java_on(q, "-version")
            if code_of(out) != 0:
                print(out[-3000:])
            check("java -version runs on ThreadOS and names its release "
                  "and VM", 'openjdk version "%s' % VERSION in out and
                  "OpenJDK 64-Bit Server VM" in out and code_of(out) == 0)

            out = java_on(q, "-XshowSettings:properties -version")
            m = re.search(r"java\.home = (\S+)", out)
            check("it finds its home through the link it was started by "
                  "(java.home = %s)" % (m.group(1) if m else None),
                  m is not None and m.group(1) == "/usr/lib/jvm/java-25")

            out = java_on(q, "/w/JProg.java 10.0.2.2 %d /tmp" % port)
            missing = in_order(want, out)
            if missing:
                print("ThreadOS's run, to its end:\n" +
                      "\n".join(out.split("\n")[-40:]))
            check("JProg.java prints, line for line, what OpenJDK on Linux "
                  "prints (%d lines; first missing: %s)" %
                  (len(want), missing),
                  missing is None and code_of(out) == 0)
            check("and no word of trouble from the VM",
                  "fatal error" not in out and "Warning" not in out and
                  "warning" not in out)

            out = java_on(q, "/w/JBad.java")
            got = [l.strip() for l in out.split("\n")]
            missing = in_order(want_bad, "\n".join(got))
            if missing:
                print(out[-2000:])
            check("a program that throws is pointed at by file and line, "
                  "with the exception's name and message (first missing: "
                  "%s)" % missing, missing is None)
            check("and java ends with code 1 (%s)" % code_of(out),
                  code_of(out) == 1)
            q.command("sync", PROMPT, timeout=60)
        finally:
            q.close()
            srv.shutdown()

        data = Ext2Image(img).read("/tmp/jprog.out")
        got = data.decode("utf-8", "replace") if data else None
        check("jprog.out, read off the disk, is the file OpenJDK on Linux "
              "wrote (%s B)" % (len(data) if data else "no file"),
              got == want_file)
    finally:
        shutil.rmtree(work, ignore_errors=True)
    return summary()


sys.exit(main())
