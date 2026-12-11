#!/usr/bin/env python3
"""ThreadOS smoke test: the kernel's log on the screen a bootloader left lit.

A phone has no serial port to read, and writing to one that is not
there - QEMU virt's PL011 address, on a phone some other device or
nothing - can hang it. What it has, after its bootloader's logo, is a
panel still showing a framebuffer in RAM: a simple-framebuffer node in
its device tree, or an address given on the command line. So the
kernel keeps what it says in memory until a console turns up, writes
to a serial port only where the tree names one, and draws the log on
that framebuffer.

The trees are QEMU's own (dumped for the same machine) compiled back
by dtc with a framebuffer added; QEMU's virt has no such screen, so the
"screen" is plain RAM, read back through QMP and read here with the
kernel's own font (scripts/ptest.py font8x8()).

  a phone: no PL011 in the tree, a 720x1280 a8r8g8b8 framebuffer under
  /chosen inside a no-map splash region, the "logo" (a pattern) put
  there before the kernel starts. Not one byte is written to the
  serial port; the screen comes to show the log from its first line to
  "ready", in 45 x 80 characters of 2x2-pixel dots, every pixel the ink
  or black - the logo gone; and the pages are the RAM less the splash
  region, counted once.

  smaller screens, each format: 360x240 r5g6b5 and 120x64 r8g8b8 and
  x8b8g8r8 with rows wider than the pixels (stride), the PL011 kept.
  The screen holds exactly what the serial port got, wrapped at the
  screen's width and moved up half a screen at a time - computed here
  from that serial text - in the exact ink bytes of the format, and
  the bytes past each row's pixels are untouched.

  the command line: fb=0x5c000000,720x1280 and no node: the screen is
  used and its 900 pages are not RAM to hand out.

  not used: a framebuffer whose node is disabled, and one given over
  the kernel itself.

Without the kernel reading simple-framebuffer the screen stays the
logo; without it holding back the PL011, the serial log of the phone
is not empty.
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
from ptest import (check, summary, noarm64, said_line, font8x8,
                   ARM64_IMAGE, ARM64_READY)

PAGE = 4096
RAM_MIB = 512
RAM_PAGES = RAM_MIB * 1024 * 1024 // PAGE
MACHINE = ["-machine", "virt", "-cpu", "cortex-a72", "-m", str(RAM_MIB),
           "-smp", "2"]
FB = 0x5c000000
SPLASH_SIZE = 4 << 20

# The ink fbcon.c draws in, as each format stores it
INK = (0xE8, 0xD8, 0xC0)


def ink_bytes(fmt):
    r, g, b = INK
    if fmt in ("a8r8g8b8", "x8r8g8b8"):
        return bytes((b, g, r, 0xFF))
    if fmt in ("a8b8g8r8", "x8b8g8r8"):
        return bytes((r, g, b, 0xFF))
    if fmt == "r8g8b8":
        return bytes((b, g, r))
    v = (r >> 3) << 11 | (g >> 2) << 5 | b >> 3
    return bytes((v & 0xFF, v >> 8))


def dumped_tree(work):
    """QEMU's tree for this machine, as source"""
    out = os.path.join(work, "virt.dtb")
    subprocess.run(["qemu-system-aarch64"] + MACHINE +
                   ["-machine", "virt,dumpdtb=" + out, "-display", "none"],
                   check=True, stdout=subprocess.DEVNULL,
                   stderr=subprocess.DEVNULL)
    return subprocess.run(["dtc", "-q", "-I", "dtb", "-O", "dts", out],
                          check=True, capture_output=True, text=True).stdout


def cells(a, s):
    return "<0x%x 0x%x 0x%x 0x%x>" % (a >> 32, a & 0xFFFFFFFF,
                                      s >> 32, s & 0xFFFFFFFF)


def fb_node(w, h, stride, fmt, extra=""):
    return """framebuffer@%x {
			compatible = "simple-framebuffer";
			reg = %s;
			width = <%d>;
			height = <%d>;
			stride = <%d>;
			format = "%s";
			%s
		};""" % (FB, cells(FB, stride * h), w, h, stride, fmt, extra)


def compile_tree(work, name, base, added):
    """'base' (QEMU's tree) with 'added' merged over its root"""
    src = os.path.join(work, name + ".dts")
    out = os.path.join(work, name + ".dtb")
    with open(src, "w") as f:
        f.write(base + "\n/ {\n" + added + "\n};\n")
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


class Machine:
    """The kernel on a tree, with its serial port in a file and QMP to
    read its memory"""

    def __init__(self, work, dtb, append=None, logo=None):
        self.log = os.path.join(work, "serial.log")
        self.qmp = os.path.join(work, "qmp.sock")
        for p in (self.log, self.qmp):
            if os.path.exists(p):
                os.unlink(p)
        cmd = (["qemu-system-aarch64"] + MACHINE +
               ["-display", "none", "-no-reboot", "-monitor", "none",
                "-serial", "file:" + self.log, "-kernel", ARM64_IMAGE,
                "-dtb", dtb,
                "-qmp", "unix:%s,server=on,wait=off" % self.qmp])
        if append:
            cmd += ["-append", append]
        if logo:
            cmd += ["-device", "loader,file=%s,addr=0x%x,force-raw=on"
                    % logo]
        self.p = subprocess.Popen(cmd, stdout=subprocess.DEVNULL,
                                  stderr=subprocess.DEVNULL)
        self.sock = None
        deadline = time.time() + 10
        while not os.path.exists(self.qmp) and time.time() < deadline:
            time.sleep(0.05)
        self.sock = socket.socket(socket.AF_UNIX)
        self.sock.connect(self.qmp)
        self.f = self.sock.makefile("r")
        self.f.readline()                                # the greeting
        qmp_call(self.sock, self.f, "qmp_capabilities")

    def serial(self):
        if not os.path.exists(self.log):
            return ""
        with open(self.log, "rb") as f:
            return f.read().decode(errors="replace").replace("\r", "")

    def read(self, at, size, work):
        out = os.path.join(work, "mem.bin")
        if os.path.exists(out):
            os.unlink(out)
        qmp_call(self.sock, self.f, "pmemsave",
                 {"val": at, "size": size, "filename": out})
        with open(out, "rb") as f:
            return f.read()

    def stop(self):
        qmp_call(self.sock, self.f, "stop")

    def close(self):
        try:
            if self.sock:
                self.sock.close()
        finally:
            if self.p.poll() is None:
                self.p.kill()
            self.p.wait()

    def until_serial(self, text, timeout=60):
        deadline = time.time() + timeout
        while time.time() < deadline and self.p.poll() is None:
            said = self.serial()
            if text in said or "stopping" in said:
                return said
            time.sleep(0.2)
        return self.serial()


class Screen:
    """A framebuffer's bytes read as the kernel's console: the cells of
    8x8 dots, each dot 'dot' pixels square"""

    def __init__(self, data, w, h, stride, fmt, dot):
        self.data, self.w, self.h, self.stride = data, w, h, stride
        self.ink = ink_bytes(fmt)
        self.bpp = len(self.ink)
        self.dot = dot
        self.cols, self.rows = w // (8 * dot), h // (8 * dot)

    def pixel(self, x, y):
        at = y * self.stride + x * self.bpp
        return self.data[at:at + self.bpp]

    def rows_text(self):
        """Each row's characters; a cell that is no character of the
        font, or a dot neither ink nor black, reads as \\x00"""
        font = font8x8()
        black = bytes(self.bpp)
        out = []
        for row in range(self.rows):
            line = []
            for col in range(self.cols):
                pattern = []
                bad = False
                for r in range(8):
                    bits = 0
                    for c in range(8):
                        px = self.pixel((col * 8 + c) * self.dot,
                                        (row * 8 + r) * self.dot)
                        if px == self.ink:
                            bits |= 1 << c
                        elif px != black:
                            bad = True
                    pattern.append(bits)
                ch = font.get(tuple(pattern))
                line.append("\0" if bad or ch is None else ch)
            out.append("".join(line))
        return out

    def stray_pixels(self):
        """Pixels that are neither ink nor black, or differ from the
        rest of their dot: (count, the first)"""
        black = bytes(self.bpp)
        n, first = 0, None
        for y in range(self.h):
            for x in range(self.w):
                px = self.pixel(x, y)
                corner = self.pixel(x - x % self.dot, y - y % self.dot)
                if (px != self.ink and px != black) or px != corner:
                    n += 1
                    if first is None:
                        first = (x, y, px.hex())
        return n, first


def lines_of(rows, cols):
    """The rows of a screen joined back into the lines they were: a row
    filled to its last column goes on into the next"""
    text, cur = [], ""
    for row in rows:
        if len(row.rstrip(" ")) == cols:
            cur += row
        else:
            text.append(cur + row.rstrip(" "))
            cur = ""
    if cur:
        text.append(cur)
    while text and not text[-1]:
        text.pop()
    return text


def model(text, cols, rows):
    """What fbcon.c shows after 'text', and how many times it moved up:
    wrapped at the last column (a line exactly that long takes no empty
    row after it), moved up by half the rows when the last row is
    passed"""
    grid = [[" "] * cols for _ in range(rows)]
    st = {"x": 0, "y": 0, "wrap": False, "moved": 0}

    def new_line():
        st["x"], st["wrap"] = 0, False
        st["y"] += 1
        if st["y"] < rows:
            return
        keep = rows // 2
        moved = [list(r) for r in grid[rows - keep:rows]]
        for i in range(rows):
            grid[i] = moved[i] if i < keep else [" "] * cols
        st["y"] = keep
        st["moved"] += 1

    def put(ch):
        if st["wrap"]:
            new_line()
        grid[st["y"]][st["x"]] = ch if " " <= ch <= "~" else "?"
        st["x"] += 1
        if st["x"] == cols:
            st["x"], st["wrap"] = cols - 1, True

    for ch in text:
        if ch == "\n":
            new_line()
        elif ch == "\r":
            st["x"], st["wrap"] = 0, False
        elif ch == "\t":
            put(" ")
            while st["x"] % 8 and not st["wrap"]:
                put(" ")
        else:
            put(ch)
    return ["".join(r) for r in grid], st["moved"]


def pages(said):
    m = re.search(r"^Pages: (\d+) free of (\d+),", said, re.M)
    return int(m.group(2)) if m else None


def phone(work, base):
    """No serial port in the tree; the screen under /chosen, in a no-map
    splash region, with a logo on it"""
    w, h, stride, fmt = 720, 1280, 2880, "a8r8g8b8"
    dtb = compile_tree(work, "phone", base, """
	/delete-node/ pl011@9000000;

	reserved-memory {
		#address-cells = <0x02>;
		#size-cells = <0x02>;
		ranges;
		splash@%x {
			reg = %s;
			no-map;
		};
	};

	chosen {
		#address-cells = <0x02>;
		#size-cells = <0x02>;
		ranges;
		%s
	};
""" % (FB, cells(FB, SPLASH_SIZE), fb_node(w, h, stride, fmt)))
    logo = os.path.join(work, "logo.bin")
    with open(logo, "wb") as f:
        f.write(bytes((i * 13 + (i >> 11)) & 0xFF | 0x01
                      for i in range(stride * h)))
    m = Machine(work, dtb, logo=(logo, FB))
    rows, data = [], b""
    try:
        deadline = time.time() + 60
        while time.time() < deadline and m.p.poll() is None:
            data = m.read(FB, stride * h, work)
            rows = Screen(data, w, h, stride, fmt, 2).rows_text()
            if any(r.startswith(ARM64_READY) or r.startswith("stopping")
                   for r in rows):
                break
            time.sleep(0.5)
        m.stop()
        data = m.read(FB, stride * h, work)
        serial = m.serial()
    finally:
        m.close()
    scr = Screen(data, w, h, stride, fmt, 2)
    rows = scr.rows_text()
    lines = lines_of(rows, scr.cols)
    said = "\n".join(lines)
    check("not one byte to a serial port the tree does not have (%d bytes "
          "in QEMU's: %r)" % (len(serial), serial[:80]), serial == "")
    check("the screen is 45 x 80 characters", (scr.cols, scr.rows) == (45, 80))
    check("it starts where the log does: an empty row, then '%s'"
          % rows[1].rstrip(),
          rows[0].strip() == "" and rows[1].rstrip() == "ThreadOS on ARM64")
    want = ("Console: on the bootloader's screen, 720x1280 a8r8g8b8 at "
            "0x%x, 45 x 80 characters" % FB)
    check("it says which screen it is on ('%s')" % said_line(said, "Console:"),
          said_line(said, "Console:") == want)
    check("and goes on to the end ('%s')" % (lines[-1] if lines else ""),
          bool(lines) and lines[-1] == ARM64_READY)
    check("every line before it reads in the font (%d unreadable cells)"
          % sum(r.count("\0") for r in rows),
          not any("\0" in r for r in rows))
    n, first = scr.stray_pixels()
    check("every pixel is the ink or black, in dots of 2x2 - the logo "
          "gone (%d other pixels%s)"
          % (n, "" if first is None else ", the first at %d,%d: %s" % first),
          n == 0)
    total = pages(said)
    check("the pages: the RAM less the 4 MiB splash region, the screen in "
          "it not counted twice (%s; want %d)"
          % (said_line(said, "Pages:"), RAM_PAGES - SPLASH_SIZE // PAGE),
          total == RAM_PAGES - SPLASH_SIZE // PAGE)
    return lines


def small(work, base, w, h, stride, fmt):
    """A screen at the tree's root, the serial port kept: the screen is
    the serial text as fbcon shows it"""
    dtb = compile_tree(work, "small", base, "\t" + fb_node(w, h, stride, fmt))
    pad = os.path.join(work, "pad.bin")
    with open(pad, "wb") as f:
        f.write(b"\xA5" * (stride * h))
    m = Machine(work, dtb, logo=(pad, FB))
    try:
        m.until_serial(ARM64_READY)
        m.stop()
        data = m.read(FB, stride * h, work)
        serial = m.serial()
    finally:
        m.close()
    scr = Screen(data, w, h, stride, fmt, 1)
    rows = scr.rows_text()
    want, moved = model(serial, scr.cols, scr.rows)
    wrong = [i for i in range(scr.rows) if rows[i] != want[i]]
    check("%dx%d %s: the screen holds the serial port's text as %d x %d "
          "characters show it, moved up %d times and wrapped (%s)"
          % (w, h, fmt, scr.cols, scr.rows, moved,
             "every row" if not wrong else "row %d is %r, want %r"
             % (wrong[0], rows[wrong[0]], want[wrong[0]])),
          ARM64_READY in serial and not wrong and moved > 0)
    used = w * len(ink_bytes(fmt))
    padding = b"".join(data[y * stride + used:(y + 1) * stride]
                       for y in range(h))
    check("%s: the bytes past each row's pixels untouched (%d of %d)"
          % (fmt, padding.count(0xA5), len(padding)),
          len(padding) > 0 and padding == b"\xA5" * len(padding))
    check("%s: the console says what it is on ('%s')"
          % (fmt, said_line(serial, "Console:")),
          said_line(serial, "Console:") ==
          "Console: on the bootloader's screen, %dx%d %s at 0x%x, %d x %d "
          "characters" % (w, h, "a8b8g8r8" if fmt == "x8b8g8r8" else fmt,
                          FB, scr.cols, scr.rows))


def by_args(work, base):
    """fb= on the command line, no node: used, and its pages kept"""
    dtb = compile_tree(work, "plain", base, "")
    m = Machine(work, dtb, append="fb=0x%x,720x1280" % FB)
    try:
        said = m.until_serial(ARM64_READY)
        m.stop()
        data = m.read(FB, 720 * 4 * 1280, work)
    finally:
        m.close()
    rows = Screen(data, 720, 1280, 2880, "a8r8g8b8", 2).rows_text()
    check("fb= on the command line: the console is there ('%s')"
          % said_line(said, "Console:"),
          said_line(said, "Console:").startswith(
              "Console: on the bootloader's screen, 720x1280 a8r8g8b8 at "
              "0x%x" % FB) and rows[1].rstrip() == "ThreadOS on ARM64")
    want = RAM_PAGES - 720 * 4 * 1280 // PAGE
    check("and its 900 pages are not RAM to hand out (%s; want %d)"
          % (said_line(said, "Pages:"), want), pages(said) == want)
    m = re.search(r"^Kernel: at (0x[0-9a-f]+)", said, re.M)
    return int(m.group(1), 16) if m else None


def unused(work, base, kernel):
    dtb = compile_tree(work, "off", base, "\t" + fb_node(
        720, 1280, 2880, "a8r8g8b8", 'status = "disabled";'))
    m = Machine(work, dtb)
    try:
        said = m.until_serial(ARM64_READY)
    finally:
        m.close()
    check("a disabled framebuffer is not used ('%s', %s pages)"
          % (said_line(said, "Console:"), pages(said)),
          "Console:" not in said and pages(said) == RAM_PAGES and
          ARM64_READY in said)
    if kernel is None:
        check("the kernel's address is known", False)
        return
    dtb = compile_tree(work, "plain", base, "")
    m = Machine(work, dtb, append="fb=0x%x,64x64" % kernel)
    try:
        said = m.until_serial(ARM64_READY)
    finally:
        m.close()
    check("a framebuffer over the kernel is not used ('%s')"
          % said_line(said, "Console:"),
          said_line(said, "Console:") ==
          "Console: the screen at 0x%x is not used - it lies over the "
          "kernel, its tree or its ramdisk" % kernel and
          ARM64_READY in said)


def main():
    print("--- the kernel's log on the bootloader's screen ---")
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
        base = dumped_tree(work)
        phone(work, base)
        small(work, base, 360, 240, 768, "r5g6b5")
        small(work, base, 120, 64, 384, "r8g8b8")
        small(work, base, 120, 64, 512, "x8b8g8r8")
        kernel = by_args(work, base)
        unused(work, base, kernel)
    finally:
        shutil.rmtree(work, ignore_errors=True)
    return summary()


if __name__ == "__main__":
    sys.exit(main())
