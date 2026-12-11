#!/usr/bin/env python3
"""ThreadOS smoke test: the memory a phone's device tree describes.

QEMU's virt machine has one range of RAM and keeps nothing back. A
phone's tree has several ranges with holes between them, and memory
its firmware keeps: the /memreserve/ list in the tree's header and the
regions of /reserved-memory, some marked no-map - the modem's, the
secure world's - which the kernel may not even map, because the
processor reads ahead into anything mapped as normal memory and on a
Qualcomm phone a read of those resets it.

The tree here is QEMU's own (dumped for the same machine), compiled
back by dtc with such memory added, and handed to QEMU with -dtb:

  a second range of memory, 4 MiB at 0x70000000, a hole of 256 MiB
  above the 512 MiB QEMU has, and all of that range no-map (there is
  no RAM behind it);
  /memreserve/: 64 KiB right after the kernel, where the heap would
  otherwise start;
  splash: 2 MiB after that, kept but mapped;
  modem: 8 MiB at 0x44000000, no-map, whole 2 MiB blocks;
  odd: 12 KiB at 0x4a001000, no-map, single pages;
  a disabled region and one with only a size, which hold nothing back.

  what is said: the memory in two ranges, five regions and how much of
  them is left unmapped, computed here from the tree.

  the pages: of all the pages from the lowest address to the highest,
  the hole and the no-map regions are not RAM, and the kernel's, the
  tree's, the /memreserve/ range's and splash's are taken - to the
  page, computed here.

  not handed out: the 64 KiB and splash's 2 MiB are filled with a
  pattern before the kernel starts; once it is ready (its heap made
  and tested), QMP reads them back unchanged.

  not mapped: a read in the middle of odd is a translation fault at
  level 3, in modem one at level 2, and in the hole one at level 2;
  and a read in the disabled region, which is RAM like any other,
  reads.

Without the kernel reading /reserved-memory and /memreserve/, the
heap starts on the pattern, the page count is off, and the reads of
the no-map regions read.
"""

import json
import os
import re
import shutil
import socket
import subprocess
import sys
import tempfile
import time

sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
from ptest import *          # noqa: F401,F403
from ptest import (check, summary, noarm64, arm64_image_end, said_line,
                   ARM64_IMAGE, ARM64_READY)

MIB = 1 << 20
PAGE = 4096
RAM_MIB = 512
RAM = 0x40000000
MACHINE = ["-machine", "virt", "-cpu", "cortex-a72", "-m", str(RAM_MIB),
           "-smp", "2"]

UPPER, UPPER_SIZE = 0x70000000, 4 * MIB          # the second range
MODEM, MODEM_SIZE = 0x44000000, 8 * MIB
ODD, ODD_SIZE = 0x4a001000, 0x3000
OFF, OFF_SIZE = 0x4c000000, 4 * MIB              # status = "disabled"
KEEP_SIZE, SPLASH_SIZE = 64 * 1024, 2 * MIB


def up(v, a):
    return (v + a - 1) // a * a


def layout():
    """Where the regions go: the /memreserve/ range right after the
    kernel, splash right after that - where the heap goes when nothing
    holds them back"""
    keep = up(arm64_image_end(), 64 * 1024)
    return keep, keep + KEEP_SIZE


def tree(work, keep, splash):
    """QEMU's tree for this machine, with the phone's memory added"""
    dumped = os.path.join(work, "virt.dtb")
    subprocess.run(["qemu-system-aarch64"] + MACHINE +
                   ["-machine", "virt,dumpdtb=" + dumped, "-display", "none"],
                   check=True, stdout=subprocess.DEVNULL,
                   stderr=subprocess.DEVNULL)
    dts = subprocess.run(["dtc", "-q", "-I", "dtb", "-O", "dts", dumped],
                         check=True, capture_output=True,
                         text=True).stdout

    def reg(a, s):
        return "<0x%x 0x%x 0x%x 0x%x>" % (a >> 32, a & 0xFFFFFFFF,
                                          s >> 32, s & 0xFFFFFFFF)
    added = """
	ram@%x {
		device_type = "memory";
		reg = %s;
	};

	reserved-memory {
		#address-cells = <0x02>;
		#size-cells = <0x02>;
		ranges;
		odd@%x {
			reg = %s;
			no-map;
		};
		modem@%x {
			reg = %s;
			no-map;
		};
		splash@%x {
			reg = %s;
		};
		off@%x {
			reg = %s;
			no-map;
			status = "disabled";
		};
		pool {
			compatible = "shared-dma-pool";
			size = <0x00 0x400000>;
			reusable;
		};
		firmware@%x {
			reg = %s;
			no-map;
		};
	};
""" % (UPPER, reg(UPPER, UPPER_SIZE), ODD, reg(ODD, ODD_SIZE),
       MODEM, reg(MODEM, MODEM_SIZE), splash, reg(splash, SPLASH_SIZE),
       OFF, reg(OFF, OFF_SIZE), UPPER, reg(UPPER, UPPER_SIZE))
    end = dts.rstrip().rindex("};")
    dts = dts[:end] + added + "};\n"
    dts = dts.replace("/dts-v1/;", "/dts-v1/;\n\n/memreserve/ 0x%x 0x%x;"
                      % (keep, KEEP_SIZE), 1)
    src, out = os.path.join(work, "phone.dts"), os.path.join(work, "phone.dtb")
    with open(src, "w") as f:
        f.write(dts)
    subprocess.run(["dtc", "-q", "-I", "dts", "-O", "dtb", "-o", out, src],
                   check=True)
    return out


def qmp_call(sock, f, cmd, args=None):
    msg = {"execute": cmd}
    if args:
        msg["arguments"] = args
    sock.sendall(json.dumps(msg).encode() + b"\n")
    while True:
        reply = json.loads(f.readline())
        if "return" in reply or "error" in reply:
            return reply


def boot(dtb, append=None, pattern=None, dump=None, timeout=60):
    """The kernel on that tree until it is ready or stopping; with
    'pattern' put in RAM before it starts and 'dump' = (address, size,
    file) read out through QMP before QEMU is stopped"""
    log = tempfile.mktemp(suffix=".log")
    qmp = tempfile.mktemp(suffix=".qmp")
    cmd = (["qemu-system-aarch64"] + MACHINE +
           ["-display", "none", "-no-reboot", "-monitor", "none",
            "-serial", "file:" + log, "-kernel", ARM64_IMAGE, "-dtb", dtb,
            "-qmp", "unix:%s,server=on,wait=off" % qmp])
    if append:
        cmd += ["-append", append]
    if pattern:
        cmd += ["-device", "loader,file=%s,addr=0x%x,force-raw=on"
                % pattern]
    p = subprocess.Popen(cmd, stdout=subprocess.DEVNULL,
                         stderr=subprocess.PIPE)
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
        if dump and p.poll() is None and os.path.exists(qmp):
            s = socket.socket(socket.AF_UNIX)
            s.connect(qmp)
            f = s.makefile("r")
            f.readline()                                 # the greeting
            qmp_call(s, f, "qmp_capabilities")
            qmp_call(s, f, "stop")
            qmp_call(s, f, "pmemsave", {"val": dump[0], "size": dump[1],
                                        "filename": dump[2]})
            s.close()
    finally:
        if p.poll() is None:
            p.kill()
        p.wait()
        if os.path.exists(log):
            with open(log, "rb") as f:
                text = f.read().decode(errors="replace")
            os.unlink(log)
        if os.path.exists(qmp):
            os.unlink(qmp)
    return text.replace("\r", "")


def pages_of(a, size):
    return (a + size + PAGE - 1) // PAGE - a // PAGE


def kept(work, dtb, keep, splash):
    size = KEEP_SIZE + SPLASH_SIZE
    pattern = os.path.join(work, "pattern.bin")
    want = bytes((i * 7 + (i >> 12)) & 0xFF for i in range(size))
    with open(pattern, "wb") as f:
        f.write(want)
    got_file = os.path.join(work, "after.bin")
    said = boot(dtb, pattern=(pattern, keep),
                dump=(keep, size, got_file))

    line = said_line(said, "Memory:")
    total_mib = (RAM_MIB * MIB + UPPER_SIZE) // MIB
    check("the memory is two ranges, up to the second's end ('%s')" % line,
          line == "Memory: %d MiB at 0x%x, in 2 ranges up to 0x%x"
          % (total_mib, RAM, UPPER + UPPER_SIZE))
    regions = [(keep, KEEP_SIZE, False), (ODD, ODD_SIZE, True),
               (MODEM, MODEM_SIZE, True), (splash, SPLASH_SIZE, False),
               (UPPER, UPPER_SIZE, True)]
    line = said_line(said, "Reserved:")
    want_line = ("Reserved: %d regions, %d KiB, %d KiB of it not mapped"
                 % (len(regions), sum(r[1] for r in regions) // 1024,
                    sum(r[1] for r in regions if r[2]) // 1024))
    check("five regions kept, the disabled one and the one with only a "
          "size not among them ('%s'; want '%s')" % (line, want_line),
          line == want_line)

    # Every page from the lowest address to the highest, less what is
    # not RAM: the hole between the ranges and the no-map regions
    span = (UPPER + UPPER_SIZE - RAM) // PAGE
    hole = (UPPER - (RAM + RAM_MIB * MIB)) // PAGE
    nomap = sum(pages_of(a, s) for a, s, n in regions if n)
    want_total = span - hole - nomap
    dt = re.search(r"Device tree: (\d+) bytes at (0x[0-9a-f]+)", said)
    kern = re.search(r"Kernel: at (0x[0-9a-f]+)", said)
    want_used = None
    if dt and kern:
        at = int(kern.group(1), 16)
        want_used = (pages_of(at, arm64_image_end() - at) +
                     pages_of(int(dt.group(2), 16), int(dt.group(1))) +
                     pages_of(keep, KEEP_SIZE) +
                     pages_of(splash, SPLASH_SIZE))
    pages = re.search(r"^Pages: (\d+) free of (\d+), (\d+) under the device "
                      r"tree and the kernel and the reserved regions$",
                      said, re.M)
    got = tuple(int(g) for g in pages.groups()) if pages else None
    check("the pages: %s of RAM, %s taken - the kernel, the tree, the "
          "/memreserve/ range and splash (%s)"
          % (want_total, want_used, said_line(said, "Pages:")),
          got is not None and got[1] == want_total and
          got[2] == want_used and got[0] == want_total - want_used)
    check("the kernel gets to the end", ARM64_READY in said)
    after = open(got_file, "rb").read() if os.path.exists(got_file) else b""
    diff = next((i for i in range(min(len(after), size))
                 if after[i] != want[i]), None)
    check("the /memreserve/ range and splash are as they were put there, "
          "after the heap was made and tested (%d bytes read back%s)"
          % (len(after), "" if diff is None else
             ", the first change 0x%x in" % (keep + diff)),
          len(after) == size and after == want)
    if ARM64_READY not in said:
        print(said[-1500:])


def unmapped(dtb):
    for what, a, level in (("odd, a no-map region of pages", ODD +
                            ODD_SIZE // 2, 3),
                           ("modem, a no-map region of 2 MiB blocks",
                            MODEM + MODEM_SIZE // 2, 2),
                           ("the hole between the two ranges",
                            RAM + RAM_MIB * MIB + 64 * MIB, 2)):
        said = boot(dtb, append="peek=0x%x" % a)
        line = said_line(said, "Data abort")
        check("a read in %s is a translation fault at level %d ('%s')"
              % (what, level, line),
              re.match(r"Data abort: reading 0x%x, translation fault at "
                       r"level %d\b" % (a, level), line) is not None and
              "without a fault" not in said)
    a = OFF + OFF_SIZE // 2
    said = boot(dtb, append="peek=0x%x" % a)
    check("a read in the disabled region, RAM like any other, reads ('%s')"
          % said_line(said, "Read 0x"),
          re.search(r"^Read 0x%x without a fault" % a, said, re.M) is not None
          and ARM64_READY in said)


def main():
    print("--- the memory a phone's device tree describes ---")
    why = noarm64()
    if why:
        print("SKIPPED: " + why)
        return summary()
    if shutil.which("dtc") is None:
        print("SKIPPED: no dtc to build the tree with "
              "(apt install device-tree-compiler)")
        return summary()
    work = tempfile.mkdtemp()
    try:
        keep, splash = layout()
        dtb = tree(work, keep, splash)
        kept(work, dtb, keep, splash)
        unmapped(dtb)
    finally:
        shutil.rmtree(work, ignore_errors=True)
    return summary()


if __name__ == "__main__":
    sys.exit(main())
