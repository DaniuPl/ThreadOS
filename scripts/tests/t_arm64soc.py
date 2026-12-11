#!/usr/bin/env python3
"""ThreadOS smoke test: devices under a bus, through its windows.

QEMU's virt machine puts every device straight under the root, and a
kernel that looks only there finds them. A phone's tree does not:
Qualcomm's puts the interrupt controller, the serial port and nearly
everything else under /soc@0, a "simple-bus" whose 'ranges' say how its
children's addresses become the CPU's - and other SoCs nest a bus
inside that one. A node's address is the CPU's only through the
windows of every node above it (Linux's of_translate_address); a node
with no 'ranges' keeps its children's addresses to itself, as /cpus
keeps the cores' MPIDRs.

The trees are QEMU's own (dumped for the same machine, with a GICv2
and with a GICv3) compiled back by dtc with nodes moved under buses:

  a bus with a window that moves addresses (GICv2): the interrupt
  controller and the serial port in it at offsets from 0x8000000 - the
  kernel finds the controller where it really is, its log arrives on
  the serial port, the timer ticks and the other core wakes.

  a bus inside Qualcomm's soc@0 (GICv3): soc@0's window is the CPU's
  addresses as they are, in two cells; the bus inside moves them. The
  controller and its redistributors are found through both.

  a bus with no 'ranges': the controller under it cannot be reached,
  and the kernel says it has none - and no timer - and goes on to the
  end (the serial port is left at the root to say so).

  a window over the distributor alone: the CPU interface is out of
  reach, so the controller is not taken half found.

Without the windows the first two find nothing - not even the serial
port to say so on.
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


def take(dts, name):
    """A child of the root, out of the tree: (the tree without it, the
    node's text)"""
    m = re.search(r"\n\t%s \{.*?\n\t\};\n" % re.escape(name), dts, re.S)
    if m is None:
        raise ValueError("QEMU's tree has no " + name)
    return dts.replace(m.group(0), "\n"), m.group(0)


def regs(text, tabs, fn):
    """Every 'reg' written at this indentation made fn(its cells)"""
    def one(m):
        cells = [int(c, 16) for c in m.group(2).split()]
        return "%s<%s>;" % (m.group(1),
                            " ".join("0x%x" % c for c in fn(cells)))
    return re.sub(r"(\n%sreg = )<([^>]*)>;" % ("\t" * tabs), one, text)


def two_to_one(base):
    """(address, size) pairs in two cells each, made one cell each and
    'base' less: the addresses the bus's window moves by 'base'"""
    def fn(cells):
        out = []
        for i in range(0, len(cells), 4):
            out += [(cells[i] << 32 | cells[i + 1]) - base,
                    cells[i + 2] << 32 | cells[i + 3]]
        return out
    return fn


def less(base):
    """(address, size) pairs in two cells each, still two, 'base' less"""
    def fn(cells):
        out = []
        for i in range(0, len(cells), 4):
            a = (cells[i] << 32 | cells[i + 1]) - base
            out += [a >> 32, a & 0xFFFFFFFF, cells[i + 2], cells[i + 3]]
        return out
    return fn


def indent(text, n):
    return "\n".join(("\t" * n + line) if line else line
                     for line in text.split("\n"))


def bus(name, cells, ranges, body):
    head = ("\n\t%s {\n\t\tcompatible = \"simple-bus\";\n"
            "\t\t#address-cells = <0x%x>;\n\t\t#size-cells = <0x%x>;\n"
            % (name, cells, cells))
    if ranges is not None:
        head += "\t\tranges = <%s>;\n" % ranges
    return head + body + "\n\t};\n"


def at_end(dts, text):
    """The tree with this node added as the root's last child"""
    i = dts.rstrip().rfind("};")
    return dts[:i] + text.lstrip("\n") + "\n" + dts[i:]


def offset_bus(v2):
    """GICv2: the controller and the serial port under a bus whose window
    puts its 0 at the CPU's 0x8000000, in one cell"""
    dts, intc = take(v2, "intc@8000000")
    dts, uart = take(dts, "pl011@9000000")
    intc = intc.replace("intc@8000000 {", "intc@0 {")
    intc = regs(intc, 2, two_to_one(0x8000000))
    # Its v2m frame, in the controller's own two cells and identity
    # window, is now in the bus's addresses too
    intc = regs(intc, 3, less(0x8000000))
    intc = re.sub(r"v2m@8020000", "v2m@20000", intc)
    uart = uart.replace("pl011@9000000 {", "pl011@1000000 {")
    uart = regs(uart, 2, two_to_one(0x8000000))
    dts = dts.replace('stdout-path = "/pl011@9000000"',
                      'stdout-path = "/soc/pl011@1000000"')
    body = indent(intc.strip("\n"), 1) + "\n\n" + indent(uart.strip("\n"), 1)
    return at_end(dts, bus("soc", 1, "0x0 0x0 0x8000000 0x2000000", body))


def qualcomm(v3):
    """GICv3: soc@0 as Qualcomm writes it, two cells and the CPU's
    addresses as they are; the serial port in it, and in it a bus of
    one cell whose 0 is the CPU's 0x8000000, holding the controller"""
    dts, intc = take(v3, "intc@8000000")
    dts, uart = take(dts, "pl011@9000000")
    intc = intc.replace("intc@8000000 {", "intc@0 {")
    intc = regs(intc, 2, two_to_one(0x8000000))
    intc = regs(intc, 3, less(0x8000000))
    intc = re.sub(r"its@8080000", "its@80000", intc)
    dts = dts.replace('stdout-path = "/pl011@9000000"',
                      'stdout-path = "/soc@0/pl011@9000000"')
    inner = bus("bus@8000000", 1, "0x0 0x0 0x8000000 0x1000000",
                indent(intc.strip("\n"), 1))
    body = indent(inner.strip("\n"), 1) + "\n\n" + \
        indent(uart.strip("\n"), 1)
    return at_end(dts, bus("soc@0", 2, "0x0 0x0 0x0 0x0 0x10 0x0", body))


def gic_only(v2, ranges):
    """GICv2: the controller alone under a bus of one cell, with these
    windows (None: no 'ranges'), at the addresses it has at the root"""
    dts, intc = take(v2, "intc@8000000")
    intc = regs(intc, 2, two_to_one(0))
    return at_end(dts, bus("soc", 1, ranges, indent(intc.strip("\n"), 1)))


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


def found(said, what, gic_line):
    check("%s: the log arrives on the serial port under the bus (%d lines)"
          % (what, said.count("\n")), "Device tree:" in said)
    check("%s: the interrupt controller where it really is ('%s')"
          % (what, said_line(said, "Interrupt controller")),
          gic_line in said.splitlines())
    took = re.search(r"^Timer: 100 ticks took (\d+) ms by the counter$",
                     said, re.M)
    check("%s: a hundred ticks, a second by the counter (%s)"
          % (what, said_line(said, "Timer: 100")),
          took is not None and 1000 <= int(took.group(1)) <= 1200)
    check("%s: the other core woken and the kernel at its end"
          % what, "Cores online: 2" in said and ARM64_READY in said)


def unreachable(said, what):
    line = said_line(said, "No interrupt controller")
    if "No interrupt controller" not in said:
        line = said_line(said, "Interrupt controller")
    check("%s: no interrupt controller taken ('%s')" % (what, line),
          "No interrupt controller this kernel knows - so no timer."
          in said.splitlines() and "Interrupt controller:" not in said)
    check("%s: so no timer, no threads, and the kernel at its end"
          % what, "No timer, so no threads and no other cores." in said and
          "Cores online" not in said and ARM64_READY in said)


def main():
    print("--- devices under a bus, through its windows ---")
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
        found(boot(work, "offset", offset_bus(v2), 2),
              "a bus whose window moves addresses",
              "Interrupt controller: GICv2, distributor 0x8000000, "
              "CPU interface 0x8010000")
        found(boot(work, "qcom", qualcomm(v3), 3),
              "a bus inside Qualcomm's soc@0",
              "Interrupt controller: GICv3, distributor 0x8000000, "
              "redistributors 0x80a0000")
        unreachable(boot(work, "noranges", gic_only(v2, None), 2),
                    "a bus with no ranges")
        unreachable(boot(work, "half", gic_only(
            v2, "0x8000000 0x0 0x8000000 0x10000"), 2),
            "a window over the distributor alone")
    finally:
        shutil.rmtree(work, ignore_errors=True)
    return summary()


if __name__ == "__main__":
    sys.exit(main())
