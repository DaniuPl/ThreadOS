#!/usr/bin/env python3
"""ThreadOS smoke test: GLFW, on ThreadOS's windows.

GLFW 3.4 (third_party/glfw, `make glfw`) with a platform of ThreadOS's
own (apps/glfw): a window is a desktop window taking its keys and the
pointer as they are (SYS64_WIN_INPUT), its OpenGL context is OSMesa's
(Mesa's llvmpipe), and a swap copies the picture into the window.
glfwtest (libc/tests/glfwtest.c) is a GLFW program as a game is one:
it asks for a 3.3 core profile, forward compatible - Minecraft's
context - finds OpenGL's functions through glfwGetProcAddress, draws,
and writes each callback GLFW makes on the serial port. The test
works the program through QEMU and reads it back:

- the monitor GLFW reports is the screen QEMU gives the system;
- the context is a core profile of 3.3 or later, llvmpipe's, and the
  clipboard GLFW sets is the desktop's to read back;
- the picture: the window one colour, the quarter that is bottom left
  in OpenGL's coordinates another - read off the screen pixel by
  pixel, so a picture upside down, mirrored or with red and blue
  swapped is caught;
- the keys, by GLFW's own numbers, read from glfw3.h, and the
  scancodes, the USB HID usages (the specification's, as t_wininput);
  the characters they type; Shift in the modifiers of a key pressed
  with it;
- the pointer: entering, where it is, the three buttons, the wheel,
  and leaving;
- the cursor disabled (C), as a game turns its view: the movement
  adds up past where the screen's edge would have stopped a pointer,
  and R gives the pointer back;
- F11: the whole screen, the picture drawn again at its size, every
  pixel of it - and back;
- the focus, lost and back, and the window closed with Alt+F4: the
  close callback, and the program ending well.

Run on its own or through scripts/run_tests.py.
"""

import os
import re
import shutil
import sys
import tempfile
import time

sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
from ptest import *          # noqa: F401,F403
from ptest import check, summary, no64, start_http_server, SERVED

BUILD = os.path.dirname(os.path.abspath(KERNEL64 or "build/x"))
GLFWTEST = os.path.join(BUILD, "user64", "glfwtest.elf")
GLFW3_H = os.path.join(BUILD, "libs64", "include", "GLFW", "glfw3.h")

GROUND = (0x20, 0x60, 0xA0)   # libc/tests/glfwtest.c's GROUND_*
CORNER = (0xE0, 0x40, 0x10)   # ... and CORNER_*
CW, CH = 320, 200             # ... its WIDTH and HEIGHT

# QEMU's name for a key: GLFW's name for it, and its usage in the USB
# HID Usage Tables (1.5), 10 "Keyboard/Keypad Page (0x07)"
KEYS = {
    "a": ("GLFW_KEY_A", 0x04), "w": ("GLFW_KEY_W", 0x1A),
    "z": ("GLFW_KEY_Z", 0x1D), "1": ("GLFW_KEY_1", 0x1E),
    "0": ("GLFW_KEY_0", 0x27), "ret": ("GLFW_KEY_ENTER", 0x28),
    "esc": ("GLFW_KEY_ESCAPE", 0x29), "backspace": ("GLFW_KEY_BACKSPACE", 0x2A),
    "tab": ("GLFW_KEY_TAB", 0x2B), "spc": ("GLFW_KEY_SPACE", 0x2C),
    "minus": ("GLFW_KEY_MINUS", 0x2D), "slash": ("GLFW_KEY_SLASH", 0x38),
    "f3": ("GLFW_KEY_F3", 0x3C), "f12": ("GLFW_KEY_F12", 0x45),
    "home": ("GLFW_KEY_HOME", 0x4A), "delete": ("GLFW_KEY_DELETE", 0x4C),
    "left": ("GLFW_KEY_LEFT", 0x50), "up": ("GLFW_KEY_UP", 0x52),
    "kp_enter": ("GLFW_KEY_KP_ENTER", 0x58), "kp_5": ("GLFW_KEY_KP_5", 0x5D),
    "ctrl": ("GLFW_KEY_LEFT_CONTROL", 0xE0),
    "shift": ("GLFW_KEY_LEFT_SHIFT", 0xE1),
    "ctrl_r": ("GLFW_KEY_RIGHT_CONTROL", 0xE4),
}


def glfw_constants():
    """GLFW's numbers, from its own header"""
    with open(GLFW3_H) as fh:
        text = fh.read()
    names = {m.group(1): int(m.group(2), 0) for m in
             re.finditer(r"^#define\s+(GLFW_\w+)\s+(0x[0-9A-Fa-f]+|-?\d+)\b",
                         text, re.M)}
    # and the names that are other names (GLFW_MOUSE_BUTTON_LEFT)
    for m in re.finditer(r"^#define\s+(GLFW_\w+)\s+(GLFW_\w+)\s*$",
                         text, re.M):
        if m.group(2) in names:
            names[m.group(1)] = names[m.group(2)]
    return names


class Events:
    """glfwtest's lines on the port, from a point on"""

    def __init__(self, q):
        self.q = q
        self.since = len(q.serial())

    def mark(self):
        self.since = len(self.q.serial())

    def lines(self):
        fresh = self.q.serial()[self.since:].replace("\r", "")
        return [m.group(1) for m in
                re.finditer(r"\[glfwtest\] ([^\n]*)\n", fresh)]

    def wait(self, want, timeout=15):
        """Until every line in 'want' has come, in that order (other
        lines may come between them); the lines that came"""
        end = time.time() + timeout
        while True:
            got = self.lines()
            if in_order(got, want) or time.time() > end:
                return got
            time.sleep(0.2)

    def wait_for(self, pred, timeout=15):
        end = time.time() + timeout
        while True:
            got = self.lines()
            if pred(got) or time.time() > end:
                return got
            time.sleep(0.2)


def in_order(got, want):
    k = 0
    for line in got:
        if k < len(want) and line == want[k]:
            k += 1
    return k == len(want)


def find_window(q, timeout=30):
    """The content's top left corner: the bounds of the ground colour,
    CW x CH of it (the quarter in the other colour is inside them)"""
    end = time.time() + timeout
    while time.time() < end:
        w, h, at = q.screen_raw()
        xs, ys = [], []
        for y in range(h):
            for x in range(w):
                if at(x, y) == GROUND:
                    xs.append(x)
                    ys.append(y)
        if xs and (max(xs) - min(xs) + 1, max(ys) - min(ys) + 1) == (CW, CH):
            return min(xs), min(ys)
        time.sleep(0.5)
    return None


def picture(q, x0, y0, w, h, skip=lambda x, y: False):
    """Every pixel of a w x h picture at (x0, y0) against what glfwtest
    draws: the bottom left quarter CORNER, the rest GROUND. -> (pixels
    checked, pixels wrong, the first few wrong)"""
    sw, sh, at = q.screen_raw()
    checked, wrong, first = 0, 0, []
    for y in range(h):
        for x in range(w):
            if skip(x, y):
                continue
            want = CORNER if x < w // 2 and y >= h - h // 2 else GROUND
            got = at(x0 + x, y0 + y)
            checked += 1
            if got != want:
                wrong += 1
                if len(first) < 4:
                    first.append((x, y, got))
    return checked, wrong, first


def window_corners(x, y):
    """The window's bottom corners are rounded, the content's with them"""
    return y >= CH - 8 and (x < 8 or x >= CW - 8)


def wait_picture(q, x0, y0, w, h, skip, timeout=30):
    end = time.time() + timeout
    while True:
        res = picture(q, x0, y0, w, h, skip)
        if res[1] == 0 or time.time() > end:
            return res
        time.sleep(0.5)


def main():
    print("--- GLFW on ThreadOS windows ---")
    reason = no64()
    if reason:
        print("SKIPPED: " + reason)
        return summary()
    if not os.path.exists(GLFWTEST):
        print("SKIPPED: no glfwtest - make glfw, then make " + GLFWTEST)
        return summary()
    G = glfw_constants()
    PRESS, RELEASE = G["GLFW_PRESS"], G["GLFW_RELEASE"]
    SHIFT = G["GLFW_MOD_SHIFT"]

    work = tempfile.mkdtemp()
    try:
        SERVED["/glfwtest"] = open(GLFWTEST, "rb").read()
        port, stop = start_http_server()
        disk = os.path.join(work, "disk.img")
        with open(disk, "wb") as fh:
            fh.truncate(160 * 1024 * 1024)
        q = Qemu(KERNEL, INITRD, disk, serial=os.path.join(work, "s.log"),
                 cpus=2, ram_mib=1024)
        try:
            check("the desktop came up", q.wait_desktop())
            q.wait_serial("[net] DHCP", timeout=60)
            out = q.command(f"run httpget 10.0.2.2 {port} /glfwtest glfwtest",
                            "[httpget] done", timeout=240, line=True)
            check("glfwtest reaches ThreadOS's disk",
                  "[httpget] done, exit code 0" in out)
            W, H = q.size()
            q.mouse_home()
            q.mouse_goto(W - 60, H // 2)
            q.click_desktop()
            ev = Events(q)
            out = q.command("run glfwtest", "[glfwtest] drawn", timeout=300)
            out = out.replace("\r", "")

            def line(prefix):
                m = re.search(r"^\[glfwtest\] %s ?(.*)$" % prefix, out, re.M)
                return m.group(1) if m else None

            v = line("version")
            check("GLFW 3.4 with ThreadOS's platform (%s)" % v,
                  v is not None and v.startswith("3.4.0 ThreadOS"))
            m = line("monitor")
            check("the monitor is the screen QEMU shows, %dx%d, 8 bits a "
                  "channel (%s)" % (W, H, m),
                  m is not None and
                  m.startswith("ThreadOS screen %dx%d 8-8-8 " % (W, H)))
            r = line("renderer")
            check("the context is Mesa's llvmpipe (%s)" % r,
                  r is not None and r.startswith("llvmpipe (LLVM "))
            gl = line("gl") or ""
            mv = re.match(r"(\d+)\.(\d+) \(Core Profile\) Mesa ", gl)
            check("asked for 3.3 core, forward compatible: a core profile "
                  "of 3.3 or later (%s)" % gl,
                  mv is not None and
                  (int(mv.group(1)), int(mv.group(2))) >= (3, 3))
            c = line("context") or ""
            check("... and GLFW says so too (%s)" % c,
                  re.match(r"\d+\.\d+ profile core ", c) is not None)
            check("glfwGetProcAddress found OpenGL's functions, and no "
                  "GLFW error came",
                  "[glfwtest] no " not in out and
                  "[glfwtest] error" not in out)
            check("the clipboard GLFW sets is the desktop's to read back "
                  "(%s)" % line("clipboard"),
                  line("clipboard") == "glfwtest clipboard 42")
            check("the window is %dx%d and has the keys (%s)"
                  % (CW, CH, line("ready")),
                  line("ready") == "%d %d focused 1" % (CW, CH))
            check("the first frame drawn without an OpenGL error (%s)"
                  % line("drawn"),
                  line("drawn") == "%d %d error 0" % (CW, CH))

            at = find_window(q)
            check("the window is on the screen, %dx%d of the ground colour "
                  "(at %s)" % (CW, CH, at), at is not None)
            if at is None:
                return summary()
            x0, y0 = at
            n, bad, first = wait_picture(q, x0, y0, CW, CH, window_corners)
            check("the picture: the bottom left quarter in its colour, the "
                  "rest in the ground's - every pixel (%d checked, %d "
                  "wrong %s)" % (n, bad, first),
                  bad == 0 and n >= CW * CH - 2 * 8 * 8)

            # --- the keys ---------------------------------------------
            for key, (name, usage) in KEYS.items():
                k = G[name]
                ev.mark()
                q.sendkey(key)
                got = ev.wait(["key %d %d %d 0" % (k, usage, PRESS)])
                got = ev.wait_for(lambda g: any(
                    l.startswith("key %d %d %d " % (k, usage, RELEASE))
                    for l in g))
                keys = [" ".join(l.split()[:4]) for l in got
                        if l.startswith("key ")]
                check("%s: %s (%d), scancode 0x%02X, pressed and released, "
                      "and no other key (%s)" % (key, name, k, usage, keys),
                      keys == ["key %d %d %d" % (k, usage, PRESS),
                               "key %d %d %d" % (k, usage, RELEASE)] and
                      "key %d %d %d 0" % (k, usage, PRESS) in got)
            A = G["GLFW_KEY_A"]
            ev.mark()
            q.sendkey("a")
            got = ev.wait(["key %d 4 %d 0" % (A, PRESS), "char 97",
                           "key %d 4 %d 0" % (A, RELEASE)])
            check("a types its character between its press and its release "
                  "(%s)" % got,
                  in_order(got, ["key %d 4 %d 0" % (A, PRESS), "char 97",
                                 "key %d 4 %d 0" % (A, RELEASE)]))
            LS = G["GLFW_KEY_LEFT_SHIFT"]
            ev.mark()
            q.sendkey("shift-a")
            want = ["key %d 225 %d 0" % (LS, PRESS),
                    "key %d 4 %d %d" % (A, PRESS, SHIFT), "char 65"]
            got = ev.wait(want)
            check("Shift+a: Shift first, then a with GLFW_MOD_SHIFT, typing "
                  "A (%s)" % got, in_order(got, want))
            ev.wait_for(lambda g: sum(l.startswith("key ") and
                                      l.split()[3] == str(RELEASE)
                                      for l in g) >= 2)

            # --- the pointer ------------------------------------------
            ev.mark()
            q.mouse_goto(x0 + 50, y0 + 30)
            got = ev.wait(["enter 1", "cursor 50 30"])
            check("the pointer comes in: entered, then where it is in the "
                  "content (%s)" % got[-3:],
                  in_order(got, ["enter 1", "cursor 50 30"]))
            for qname, gname in (("left", "GLFW_MOUSE_BUTTON_LEFT"),
                                 ("right", "GLFW_MOUSE_BUTTON_RIGHT"),
                                 ("middle", "GLFW_MOUSE_BUTTON_MIDDLE")):
                b = G[gname]
                ev.mark()
                q.mouse_button(True, qname)
                q.mouse_button(False, qname)
                want = ["button %d %d 0 at 50 30" % (b, PRESS),
                        "button %d %d 0 at 50 30" % (b, RELEASE)]
                got = ev.wait(want)
                check("the %s button: %s (%d) pressed and released where it "
                      "was (%s)" % (qname, gname, b, got),
                      in_order(got, want))

            def scrolled(g):
                return sum(int(l.split()[2]) for l in g
                           if l.startswith("scroll 0 "))
            ev.mark()
            q.mouse_wheel(2)
            got = ev.wait_for(lambda g: scrolled(g) >= 2)
            check("the wheel away from the person: 2 up (%s)" % got,
                  scrolled(got) == 2)
            ev.mark()
            q.mouse_wheel(-3)
            got = ev.wait_for(lambda g: scrolled(g) <= -3)
            check("... and towards: 3 down (%s)" % got, scrolled(got) == -3)

            ev.mark()
            q.mouse_goto(x0 - 30, y0 + 30)
            got = ev.wait(["enter 0"])
            check("the pointer off the window: it left (%s)" % got,
                  "enter 0" in got)
            ev.mark()
            q.mouse_goto(x0 + 40, y0 + 60)
            got = ev.wait(["enter 1", "cursor 40 60"])
            check("... and back (%s)" % got[-2:],
                  in_order(got, ["enter 1", "cursor 40 60"]))

            # --- the cursor disabled ----------------------------------
            cx, cy = CW // 2, CH // 2
            ev.mark()
            q.mouse_goto(x0 + cx, y0 + cy)
            ev.wait(["cursor %d %d" % (cx, cy)])
            q.sendkey("c")
            got = ev.wait(["cursor disabled 1"])
            check("C: the cursor disabled (%s)" % got,
                  "cursor disabled 1" in got)
            ev.mark()
            q.mouse_move(37, -21)
            got = ev.wait(["cursor %d %d" % (cx + 37, cy - 21)])
            check("the hand's movement moves the cursor GLFW keeps: "
                  "37, -21 (%s)" % got[-2:],
                  got[-1:] == ["cursor %d %d" % (cx + 37, cy - 21)])
            fx, fy = cx + 37 - (W + 300), cy - 21 + H + 200
            q.mouse_move(-(W + 300), H + 200)
            got = ev.wait(["cursor %d %d" % (fx, fy)], timeout=20)
            check("... all of it, past where the screen's edge would stop "
                  "a pointer (cursor %d %d; %s)" % (fx, fy, got[-1:]),
                  got[-1:] == ["cursor %d %d" % (fx, fy)])
            check("... and the pointer never left the window",
                  "enter 0" not in got)
            ev.mark()
            q.mouse_button(True)
            q.mouse_button(False)
            L = G["GLFW_MOUSE_BUTTON_LEFT"]
            want = ["button %d %d 0 at %d %d" % (L, PRESS, fx, fy),
                    "button %d %d 0 at %d %d" % (L, RELEASE, fx, fy)]
            got = ev.wait(want)
            check("a click while disabled: the window's, where GLFW's "
                  "cursor is (%s)" % got, in_order(got, want))
            ev.mark()
            q.sendkey("r")
            got = ev.wait(["cursor normal"])
            check("R: the pointer given back (%s)" % got,
                  "cursor normal" in got)
            # the desktop keeps the held pointer in the window's middle
            q.mx, q.my = x0 + cx, y0 + cy

            # --- the whole screen -------------------------------------
            ev.mark()
            q.sendkey("f11")
            want = ["size %d %d" % (W, H), "fullscreen 1",
                    "drawn %d %d error 0" % (W, H)]
            got = ev.wait(want, timeout=30)
            check("F11: the whole screen, and the picture drawn at its "
                  "size (%s)" % got, in_order(got, want))
            mx, my = q.mx, q.my

            def arrow(x, y):
                return mx - 2 <= x < mx + 18 and my - 2 <= y < my + 24
            n, bad, first = wait_picture(q, 0, 0, W, H, arrow)
            check("... every pixel of the screen the picture's - no bar, "
                  "no dock, the quarter where it belongs (%d checked, %d "
                  "wrong %s)" % (n, bad, first),
                  bad == 0 and n >= W * H - 20 * 26)
            ev.mark()
            q.sendkey("f11")
            want = ["size %d %d" % (CW, CH), "fullscreen 0",
                    "drawn %d %d error 0" % (CW, CH)]
            got = ev.wait(want, timeout=30)
            check("F11 again: the window back at its size, drawn again "
                  "(%s)" % got, in_order(got, want))
            at = find_window(q)
            check("... on the screen (at %s)" % (at,), at is not None)
            if at is not None:
                x0, y0 = at
                n, bad, first = wait_picture(
                    q, x0, y0, CW, CH,
                    lambda x, y: window_corners(x, y) or
                    arrow(x0 + x, y0 + y))
                check("... with its picture (%d checked, %d wrong %s)"
                      % (n, bad, first), bad == 0 and n >= 60000)

            # --- the focus, and the end -------------------------------
            ev.mark()
            q.click_desktop()
            got = ev.wait(["focus 0"])
            check("a click on the desktop: the focus lost (%s)" % got[-3:],
                  "focus 0" in got)
            ev.mark()
            q.sendkey("z")
            time.sleep(1.5)
            check("... and a key then is not the window's (%s)" % ev.lines(),
                  not any(l.startswith("key ") for l in ev.lines()))
            ev.mark()
            q.click(x0 + 10, y0 + 10)
            got = ev.wait(["focus 1"])
            check("a click in it gives the focus back (%s)" % got[-3:],
                  "focus 1" in got)
            ev.mark()
            q.sendkey("alt-f4")
            got = ev.wait(["close", "done 0"], timeout=30)
            check("Alt+F4: GLFW's close callback, and the program's loop "
                  "ends (%s)" % got[-3:],
                  in_order(got, ["close", "done 0"]))
            check("glfwtest ended well",
                  q.wait_serial("[glfwtest] done, exit code 0", timeout=30))
        finally:
            q.close()
            stop()
    finally:
        shutil.rmtree(work, ignore_errors=True)
    return summary()


if __name__ == "__main__":
    sys.exit(main())
