#!/usr/bin/env python3
"""ThreadOS smoke test: the system as it is given to people.

The initrd the tests run on has their own programs in it, a third of it by
size, and the loader reads all of it into memory at every start. The disc,
the stick and a release carry the same initrd without them ('make shipped',
TESTS64 in the Makefile).

On the host, about the image made with that list from the one under test:

  what is in it is byte for byte what the other has, and what is not is
  exactly the list - which names every program built from libc/tests/
  no file of the system's own, kernel or program, names one of the left
  out: nothing that is given to people would start them
  the disc's and the stick's rules, and the release's workflow, take this
  image and not the other

And the machine started with it:

  at the shell, everything the kernel checks as it starts is said to be all
  right, and a program left out is not there
  with 128 MiB there is more memory free than with the tests' image, by
  about what was left out
  the desktop comes up, and a program of its dock opens its window

Run on its own or through scripts/run_tests.py.
"""

import glob
import os
import re
import struct
import subprocess
import sys
import tempfile
import time

sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
from ptest import *          # noqa: F401,F403
from ptest import check, summary, no64, make_iso64

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(
    os.path.abspath(__file__))))


def text(path):
    with open(os.path.join(ROOT, path), errors="replace") as fh:
        return fh.read()


def left_out():
    """TESTS64, as make reads it"""
    m = re.search(r"^TESTS64 := ((?:.*\\\n)*.*)$", text("Makefile"), re.M)
    return m.group(1).replace("\\\n", " ").split()


def files_of(path):
    """{name: contents}, read here rather than by what wrote it"""
    with open(path, "rb") as fh:
        d = fh.read()
    n = struct.unpack_from("<I", d, 4)[0]
    out = {}
    for i in range(n):
        name, at, size = struct.unpack_from("<16sII", d, 8 + 24 * i)
        out[name.split(b"\0")[0].decode()] = d[at:at + size]
    return out if d[:4] == b"TIRD" else {}


def rule(target):
    """The recipe of a target in the Makefile, its first line included"""
    m = re.search(r"^\$\(%s\):(?:.*\\\n)*.*\n(?:\t.*\n|\s*#.*\n)*" % target,
                  text("Makefile"), re.M)
    return m.group(0) if m else ""


def on_the_host(shipped):
    names = left_out()
    made = subprocess.run(
        [sys.executable, os.path.join(ROOT, "scripts", "mkinitrd.py"),
         shipped, "--from", INITRD, "--without"] + names,
        capture_output=True, text=True)
    check("the image is made: %s" % (made.stdout + made.stderr).strip()[-80:],
          made.returncode == 0)
    if made.returncode:
        return False
    full, less = files_of(INITRD), files_of(shipped)
    check("what is not in it is the %d programs on the list"
          % len(names), set(full) - set(less) == set(names) and len(names) > 60)
    check("what is in it is what the tests' image has",
          less and all(full.get(n) == data for n, data in less.items()))
    ours = {os.path.splitext(os.path.basename(p))[0]
            for p in glob.glob(os.path.join(ROOT, "libc", "tests", "*.c*"))}
    check("no program of libc/tests/ is in it (%s)" % sorted(ours & set(less)),
          len(ours & set(full)) > 30 and not ours & set(less))
    size = os.path.getsize(INITRD) - os.path.getsize(shipped)
    check("it is %d MB smaller" % (size // 1000000), size > 25000000)

    # A program is started by its name, so the name would be there in quotes
    named = set()
    for pat in ("kernel/*.c", "kernel/rust/*.rs", "kernel64/*.c", "user/*.[ch]",
                "user64/*.[ch]", "apps/browser/*.cpp", "apps/webkit/*.c*"):
        for path in glob.glob(os.path.join(ROOT, pat)):
            if os.path.splitext(os.path.basename(path))[0] in names:
                continue
            for q in re.findall(r'"([^"\n]*)"', text(path)):
                word = re.sub(r"^run ", "", q).split(" ")[0]
                if word in names:
                    named.add("%s in %s" % (word, os.path.basename(path)))
    check("nothing in the system starts one of them (%s)" % sorted(named),
          not named)

    disc, stick = rule("ISO64"), rule("STICK")
    check("the disc and the stick are made with it",
          "$(SHIPPED64)" in disc and "$(INITRD64)" not in disc and
          "$(SHIPPED64)" in stick and "$(INITRD64)" not in stick)
    flow = text(".github/workflows/release.yml")
    signed = re.search(r"mkupdate\.py build(?:.*\\\n)*.*", flow).group(0)
    sent = re.search(r"gh release create(?:.*\\\n)*.*", flow).group(0)
    check("a release signs it and sends it",
          all(" build/shipped/initrd64.img" in part and
              " build/initrd64.img" not in part for part in (signed, sent)))
    return True


def start(work, name, initrd, text_mode):
    """A machine with that initrd, off a disc of its own"""
    iso = os.path.join(work, name + ".iso")
    if not make_iso64(os.path.join(work, name), iso, graphics=not text_mode,
                      text=text_mode, cmdline="" if text_mode else "desktop",
                      initrd=initrd):
        raise RuntimeError("no disc for " + name)
    disk = os.path.join(work, name + ".img")
    with open(disk, "wb") as fh:
        fh.truncate(16 << 20)
    return Qemu(KERNEL, initrd, disk=disk, cdrom=iso, ram_mib=128,
                serial=os.path.join(work, name + ".log"))


def at_the_shell(work, name, initrd):
    """What the kernel said as it started, how many KiB are free then, and
    what the shell says to a program that is only for the tests"""
    q = start(work, name, initrd, True)
    try:
        q.wait_serial("thread64>", timeout=90)
        said = q.serial().replace("\r", "")
        out = q.command("mem", "KiB free", timeout=20, line=True)
        m = re.search(r"\((\d+) KiB free\)", out)
        tried = q.command("run libctest", "libctest'",
                          timeout=20, line=True)
        return said, int(m.group(1)) if m else 0, tried
    finally:
        q.close()


def on_the_desktop(work, shipped):
    q = start(work, "desktop", shipped, False)
    try:
        check("the desktop comes up", q.wait_desktop())
        q.mouse_home()
        q.launch_dock("gcode")
        end = time.time() + 30
        n = 0
        while time.time() < end and n < 1:
            time.sleep(0.5)
            n = q.dock_windows()
        check("and a program from its dock opens its window", n == 1)
    finally:
        q.close()


def main():
    reason = no64()
    if reason:
        print("SKIPPED: " + reason)
        return 0
    work = tempfile.mkdtemp()
    shipped = os.path.join(work, "initrd64.img")
    try:
        if not on_the_host(shipped):
            return summary()
        said, free, tried = at_the_shell(work, "less", shipped)
        wrong = [ln for ln in said.split("\n") if ln.startswith("[ !! ]")]
        check("the kernel's own checks, with programs of the initrd, are all "
              "right (%d of them, %s)" % (said.count("[ OK ]"), wrong),
              said.count("[ OK ]") > 30 and not wrong and
              "The system survived the programs dying" in said)
        check("a program of the tests' is not there",
              "there is no program 'libctest'" in tried)
        _, less, there = at_the_shell(work, "full", INITRD)
        out = (os.path.getsize(INITRD) - os.path.getsize(shipped)) // 1024
        check("(it is there with the tests' own image)",
              "Program 'libctest' from initrd" in there)
        check("of 128 MiB, %d KiB are free and %d with the tests' image: the "
              "%d KiB that were left out" % (free, less, out),
              abs(free - less - out) < 1024)
        on_the_desktop(work, shipped)
    finally:
        subprocess.run(["rm", "-rf", work])
    return summary()


if __name__ == "__main__":
    sys.exit(main())
