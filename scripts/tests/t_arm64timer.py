#!/usr/bin/env python3
"""ThreadOS smoke test: the timer's interrupt, as the device tree gives it.

Every ARM core has a generic timer, and the kernel preempts with its
virtual timer - but which private interrupt that raises is the board's
wiring. QEMU and Arm's base system requirements put it at PPI 11 (ID
27); an older Qualcomm phone at PPI 3 (ID 19). The tree says which: the
third of the arm,armv8-timer node's interrupts (Linux's order: secure,
non-secure physical, virtual, hypervisor). A kernel listening on 27
whatever the tree says never hears a tick on such a phone, and waiting
for the first one, it says nothing more, ever.

The trees are QEMU's own (dumped for the same machine, with a GICv2 and
with a GICv3) compiled back by dtc with the timer's interrupts changed:

  QEMU's numbers: interrupt 27, a hundred ticks, the other core woken.

  only the virtual timer's number right (1, 2, 11, 0): the third entry
  is the one taken, so the kernel still ticks.

  a Qualcomm phone's numbers (1, 2, 3, 0), on both controllers: the
  kernel listens on 19, which QEMU never raises. Not a hang: after
  three seconds it says that no interrupt 19 came, that the timer did
  fire, and which of the core's own interrupts is pending - 27, the
  one the tree should have named - and goes on to the end without
  threads.

  no timer node: 27, said to be the kernel's own choice, and it ticks.

Without the tree's number the Qualcomm trees tick as if nothing were
wrong; without the bounded wait they never reach the end.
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
from ptest import check, summary, noarm64, said_line, ARM64_IMAGE, ARM64_READY


def machine(gic):
    return ["-machine", "virt,gic-version=%d" % gic, "-cpu", "cortex-a72",
            "-m", "512", "-smp", "2"]


def dumped(work, gic):
    out = os.path.join(work, "virt%d.dtb" % gic)
    subprocess.run(["qemu-system-aarch64"] + machine(gic) +
                   ["-machine", "dumpdtb=" + out, "-display", "none"],
                   check=True, stdout=subprocess.DEVNULL,
                   stderr=subprocess.DEVNULL)
    return subprocess.run(["dtc", "-q", "-I", "dtb", "-O", "dts", out],
                          check=True, capture_output=True, text=True).stdout


def with_timer(dts, ppis):
    """QEMU's tree with the timer's four interrupts made these PPIs, in
    the flags QEMU wrote; or with no timer node when ppis is None"""
    m = re.search(r"\n\ttimer \{.*?\n\t\};\n", dts, re.S)
    if m is None:
        return None
    node = m.group(0)
    if ppis is None:
        return dts.replace(node, "\n")
    flags = re.search(r"interrupts = <0x01 0x[0-9a-f]+ (0x[0-9a-f]+)",
                      node).group(1)
    spec = " ".join("0x01 0x%02x %s" % (p, flags) for p in ppis)
    new = re.sub(r"interrupts = <[^>]*>;", "interrupts = <%s>;" % spec,
                 node)
    return dts.replace(node, new)


def boot(work, name, dts, gic, timeout=60):
    src = os.path.join(work, name + ".dts")
    dtb = os.path.join(work, name + ".dtb")
    with open(src, "w") as f:
        f.write(dts)
    subprocess.run(["dtc", "-q", "-I", "dts", "-O", "dtb", "-o", dtb, src],
                   check=True)
    log = os.path.join(work, name + ".log")
    p = subprocess.Popen(["qemu-system-aarch64"] + machine(gic) +
                         ["-display", "none", "-no-reboot", "-monitor",
                          "none", "-serial", "file:" + log, "-kernel",
                          ARM64_IMAGE, "-dtb", dtb],
                         stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    text = ""
    try:
        deadline = time.time() + timeout
        while time.time() < deadline and p.poll() is None:
            if os.path.exists(log):
                with open(log, "rb") as f:
                    text = f.read().decode(errors="replace")
                if ARM64_READY in text or "stopping" in text:
                    break
            time.sleep(0.2)
    finally:
        if p.poll() is None:
            p.kill()
        p.wait()
    if os.path.exists(log):
        with open(log, "rb") as f:
            text = f.read().decode(errors="replace")
    return text.replace("\r", "")


def ticks(said, what, irq, note=""):
    line = said_line(said, "Timer: a ")
    check("%s: the timer on interrupt %d%s ('%s')" % (what, irq, note, line),
          re.match(r"Timer: a \d+ Hz counter, 100 ticks a second, "
                   r"interrupt %d%s$" % (irq, re.escape(note)), line)
          is not None)
    took = re.search(r"^Timer: 100 ticks took (\d+) ms by the counter$",
                     said, re.M)
    # Never less than the hundred intervals; more only by how late the
    # last interrupt was answered (t_arm64core's bounds)
    check("%s: a hundred ticks, a second by the counter (%s)"
          % (what, said_line(said, "Timer: 100")),
          took is not None and 1000 <= int(took.group(1)) <= 1200)
    check("%s: the other core woken and the kernel at its end"
          % what, "Cores online: 2" in said and ARM64_READY in said)


def silent(said, what):
    check("%s: the timer on interrupt 19 ('%s')"
          % (what, said_line(said, "Timer: a ")),
          re.match(r"Timer: a \d+ Hz counter, 100 ticks a second, "
                   r"interrupt 19$", said_line(said, "Timer: a "))
          is not None)
    line = said_line(said, "Timer: no interrupt")
    m = re.match(r"Timer: no interrupt 19 in (\d+) ms; the timer fired; "
                 r"pending at the interrupt controller: 27$", line)
    check("%s: no interrupt 19 in three seconds, the timer fired, and 27 "
          "pending - the number the tree should have given ('%s')"
          % (what, line), m is not None and int(m.group(1)) >= 3000)
    check("%s: no threads, no other core, and the kernel at its end"
          % what, "No timer, so no threads and no other cores." in said and
          "Cores online" not in said and ARM64_READY in said)


def main():
    print("--- the timer's interrupt, as the device tree gives it ---")
    why = noarm64()
    if why:
        print("SKIPPED: " + why)
        return summary()
    if shutil.which("dtc") is None:
        print("SKIPPED: no dtc to build the trees with "
              "(apt install device-tree-compiler)")
        return summary()
    work = tempfile.mkdtemp()
    try:
        v2, v3 = dumped(work, 2), dumped(work, 3)
        check("QEMU's trees have a timer node to change",
              with_timer(v2, (13, 14, 11, 10)) is not None and
              with_timer(v3, (13, 14, 11, 10)) is not None)
        if with_timer(v2, (13, 14, 11, 10)) is None:
            return summary()
        ticks(boot(work, "qemu", with_timer(v2, (13, 14, 11, 10)), 2),
              "QEMU's numbers", 27)
        ticks(boot(work, "third", with_timer(v2, (1, 2, 11, 0)), 2),
              "only the virtual timer's number right", 27)
        silent(boot(work, "qcom2", with_timer(v2, (1, 2, 3, 0)), 2),
               "a Qualcomm phone's numbers on a GICv2")
        silent(boot(work, "qcom3", with_timer(v3, (1, 2, 3, 0)), 3),
               "a Qualcomm phone's numbers on a GICv3")
        ticks(boot(work, "none", with_timer(v3, None), 3),
              "no timer node", 27, " (the tree names no timer)")
    finally:
        shutil.rmtree(work, ignore_errors=True)
    return summary()


if __name__ == "__main__":
    sys.exit(main())
