#!/usr/bin/env python3
"""ThreadOS test: Java with a heap the size a game asks for.

Minecraft's launcher starts java with -Xmx2G and up. The kernel managed
4 GiB of physical addresses at most, and on a PC the last of those are
the devices', not RAM: whatever the machine had, programs got about
3 GiB together. It manages up to 64 GiB now, a program's pages taking
frames above 4 GiB (kernel/pmm.c), which the kernel reaches through its
map of all RAM (kernel64/paging64.h).

On a machine with 6 GiB - 3 below 4 GiB, 3 above - with the JDK on its
disk as t_java puts it there:

  'mem' says nearly all 6 GiB are free

  java -Xmx4g runs scripts/tests/java/BigHeap.java (compiled by the
  host's javac of the same release): 3 GiB of arrays reachable at
  once, each with words of its own, every one read back - then again
  after a full collection has moved them, and after a quarter of them
  was made anew with the rest kept; java ends with code 0

  the machine has those gigabytes back once java has ended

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
from ptest import check, summary

BUILD = os.path.dirname(os.path.abspath(KERNEL64 or "build/x"))
SDK = os.path.join(BUILD, "java-sdk")
HOST_JDK = os.environ.get("BOOT_JDK", "/usr/lib/jvm/java-25-openjdk-amd64")
SRC = os.path.join(os.path.dirname(os.path.abspath(__file__)), "java",
                   "BigHeap.java")
PROMPT = "thread64>"
JAVA = "/usr/bin/java"
DONE = "[%s] done, exit code" % JAVA
RAM_MIB = 6144
HEAP_MIB = 3072
WANT = [
    "the heap may grow to at least %d MiB: yes" % HEAP_MIB,
    "%d MiB in %d arrays, all reachable at once: yes" % (HEAP_MIB,
                                                         HEAP_MIB * 8),
    "every array holds what it was given: yes",
    "and still does after a full collection: yes",
    "and after a quarter of them was made anew: yes",
]


def compile_test(work):
    env = {k: v for k, v in os.environ.items()
           if k not in ("JAVA_TOOL_OPTIONS", "_JAVA_OPTIONS", "CLASSPATH")}
    out = os.path.join(work, "classes")
    os.mkdir(out)
    res = subprocess.run([os.path.join(HOST_JDK, "bin", "javac"),
                          "--release", "25", "-d", out, SRC],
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


def free_kib(q):
    m = re.search(r"\((\d+) KiB free\)", q.command("mem", "free)",
                                                   timeout=20))
    return int(m.group(1)) if m else None


def java_on(q, args, timeout=900):
    out = q.command("run %s %s" % (JAVA, args), DONE, timeout=timeout,
                    line=True)
    return out.replace("\r", "")


def code_of(out):
    m = re.search(r"\[%s\] done, exit code (-?\d+)" % re.escape(JAVA), out)
    return int(m.group(1)) if m else None


def main():
    print("--- Java with a heap of gigabytes ---")
    if not os.path.exists(os.path.join(SDK, "done.stamp")):
        print("SKIPPED: no " + SDK + " - make java")
        return summary()

    work = tempfile.mkdtemp()
    try:
        classes = compile_test(work)
        check("BigHeap.java compiles with the host's javac", classes is not None)
        if classes is None:
            return summary()
        img = make_disk(work, classes)
        q = Qemu(KERNEL, INITRD, img, sata=True, append=TEXT_MODE,
                 cpu_model="max", cpus=4, ram_mib=RAM_MIB,
                 serial=os.path.join(work, "s.log"))
        try:
            q.wait_serial(PROMPT, timeout=120)
            free = free_kib(q)
            check("'mem' says nearly all of the %d MiB are free, not the "
                  "3 GiB below the devices (%s KiB)" % (RAM_MIB, free),
                  free is not None and free > (RAM_MIB - 160) * 1024)

            # The JDK read from the disk once first: what the disk's
            # cache keeps of it is not the heap's to give back
            out = java_on(q, "-version")
            check("java -version runs", code_of(out) == 0)
            before = free_kib(q)

            out = java_on(q, "-Xmx4g -cp /w BigHeap %d" % HEAP_MIB)
            got = [l.strip() for l in out.split("\n")
                   if l.strip().endswith((": yes", ": no"))]
            for l in out.split("\n"):
                if l.strip().startswith("~"):
                    print("   ", l.strip())
            if got != WANT:
                print(out[-3000:])
            check("java -Xmx4g holds %d MiB of arrays at once, every one "
                  "intact, through a full collection and young ones (%s)"
                  % (HEAP_MIB, [g for g in got if g not in WANT] or
                     ("all yes" if got == WANT else "missing lines")),
                  got == WANT)
            check("and java ends with code 0 (%s)" % code_of(out),
                  code_of(out) == 0)

            after = free_kib(q)
            check("the machine has it all back once java has ended "
                  "(%s -> %s KiB free)" % (before, after),
                  before is not None and after is not None and
                  abs(before - after) < 4096)
        finally:
            q.close()
    finally:
        shutil.rmtree(work, ignore_errors=True)
    return summary()


sys.exit(main())
