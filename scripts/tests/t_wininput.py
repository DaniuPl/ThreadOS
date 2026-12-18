#!/usr/bin/env python3
"""ThreadOS smoke test: a window's own input (SYS64_WIN_INPUT).

A program that is typed at hears characters and clicks. A game needs
more: each key going down and coming up, the pointer as it moves with
no button held, and - to turn a view - the pointer to itself, hidden
and kept in its window, with the hand's movement told as movement.
user64/wininput.c asks for these and writes each event it hears on its
output, which reaches the serial port; this test presses keys and moves
the pointer through QEMU and reads what the window was told:

- the keys, as HID usages: QEMU makes the PS/2 scancodes (set 2,
  turned into set 1 by the 8042) and the kernel turns them into the
  usages of the USB HID Usage Tables' keyboard page; the expected
  numbers below are the specification's, not the kernel's table. Each
  key goes down, types its character, comes up, in that order; Shift
  held is in the modifiers of the key pressed with it;
- the pointer: where it is in the content as it moves, the buttons
  going down and up where they did, and a drag out of the window still
  the window's while the button is held - and nothing once it is not;
- the pointer held (c asks for it, r gives it back): the arrow is not
  drawn over the window (read off the screen), the movement adds up to
  exactly what QEMU sent - past where the screen's edge would have
  stopped a pointer - and a click is the window's alone (no WEV_CLICK
  from the desktop);
- the pointer leaving: let go outside after a drag, or moved off the
  window, the window is told it left (WEV_LEAVE);
- the focus: a click on the desktop takes the keys away (WEV_FOCUS 0)
  and a key then is not the window's; a click in it gives them back;
- the lock screen: locked, the window is told it lost the keys, and a
  key typed at the lock is not the window's;
- and the keys again from a USB keyboard, whose reports say which keys
  are held, not which went down or came up.

Run on its own or through scripts/run_tests.py.
"""

import os
import re
import sys
import tempfile
import time

sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
from ptest import *          # noqa: F401,F403
from ptest import check, summary

FILL = (0x30, 0x6C, 0x9A)    # user64/wininput.c's FILL
CW, CH = 240, 160            # ... its W and H

# The USB HID Usage Tables (1.5), 10 "Keyboard/Keypad Page (0x07)": the
# usage of each key, by QEMU's name for it
USAGE = {
    "a": 0x04, "z": 0x1D, "1": 0x1E, "minus": 0x2D, "esc": 0x29,
    "tab": 0x2B, "spc": 0x2C, "f5": 0x3E, "home": 0x4A, "delete": 0x4C,
    "up": 0x52, "kp_enter": 0x58, "kp_5": 0x5D, "ctrl_r": 0xE4,
    "shift": 0xE1, "b": 0x05, "q": 0x14,
}


def near(a, b, tol=2):
    return all(abs(x - y) <= tol for x, y in zip(a, b))


def find_window(q, timeout=20):
    """The content's top left corner: where the FILL is, CW x CH of it
    (its bottom corners are rounded with the window's, so the box is
    the bounds of all of it). Exactly the colour: the wallpaper has
    pixels a step away from it."""
    end = time.time() + timeout
    while time.time() < end:
        w, h, at = q.screen_raw()
        xs, ys = [], []
        for y in range(h):
            for x in range(w):
                if at(x, y) == FILL:
                    xs.append(x)
                    ys.append(y)
        if xs and (max(xs) - min(xs) + 1, max(ys) - min(ys) + 1) == (CW, CH):
            return min(xs), min(ys)
        time.sleep(0.5)
    return None


def arrow_over(q, x0, y0, cx, cy):
    """Whether anything but the window's own colour is drawn in the
    16x16 square from (cx, cy) of its content - the arrow, there"""
    w, h, at = q.screen_raw()
    return any(not near(at(x0 + cx + i, y0 + cy + j), FILL)
               for j in range(16) for i in range(12))


class Events:
    """The program's lines on the port, from a point on"""

    def __init__(self, q):
        self.q = q
        self.since = len(q.serial())

    def mark(self):
        self.since = len(self.q.serial())

    def lines(self):
        fresh = self.q.serial()[self.since:]
        return [m.group(1) for m in
                re.finditer(r"\[wininput\] ([^\r\n]*)\n", fresh)]

    def wait(self, want, timeout=10):
        """Until every line in 'want' has come, in that order (other
        lines may come between them); the lines that came"""
        end = time.time() + timeout
        while True:
            got = self.lines()
            k = 0
            for line in got:
                if k < len(want) and line == want[k]:
                    k += 1
            if k == len(want) or time.time() > end:
                return got
            time.sleep(0.2)


def key_events(got):
    """The key lines without their modifiers: what a modifier's own
    key carries is the state before it (Ctrl let go: Ctrl was held, as
    X11 says it), and that is Shift+a's check below"""
    return [" ".join(l.split()[:2]) for l in got
            if l.startswith(("keydown", "keyup"))]


def in_order(got, want):
    k = 0
    for line in got:
        if k < len(want) and line == want[k]:
            k += 1
    return k == len(want)


def usb():
    """The same keys from a USB keyboard (kernel/usbkbd.c's boot reports:
    a modifier byte and six keys held, which say nothing of what came
    up - that is what is missing from the next report)"""
    q = Qemu(KERNEL, INITRD, usbkbd="xhci",
             serial=tempfile.mktemp(suffix=".log"))
    try:
        check("(USB) the desktop came up", q.wait_desktop())
        W, H = q.size()
        q.mouse_home()
        q.mouse_goto(W - 60, H // 2)
        q.click_desktop()
        out = q.command("run wininput", "[wininput] ready", timeout=40)
        check("(USB) the program has its window", "[wininput] ready" in out)
        ev = Events(q)
        ev.since = q.serial().find("[wininput] ready")
        ev.wait(["focus 1"])
        for key in ("a", "up", "kp_enter", "ctrl_r", "f5"):
            ev.mark()
            q.sendkey(key)
            u = USAGE[key]
            got = ev.wait(["keydown %d 0" % u])
            end = time.time() + 10
            while time.time() < end and "keyup %d" % u not in key_events(got):
                time.sleep(0.2)
                got = ev.lines()
            check("(USB) %s: down and up as usage 0x%02X, and no other key "
                  "(%s)" % (key, u, got),
                  key_events(got) == ["keydown %d" % u, "keyup %d" % u] and
                  "keydown %d 0" % u in got)
        ev.mark()
        q.sendkey("shift-a")
        got = ev.wait(["keydown 225 0", "keydown 4 256", "key 65 256"])
        check("(USB) Shift+a: Shift down first, then a with Shift held, "
              "typing A (%s)" % got,
              in_order(got, ["keydown 225 0", "keydown 4 256", "key 65 256"]))
        ups = []
        end = time.time() + 10
        while time.time() < end and len(ups) < 2:
            ups = sorted(l.split()[1] for l in ev.lines()
                         if l.startswith("keyup"))
            time.sleep(0.2)
        check("(USB) ... and both come up (%s)" % ups, ups == ["225", "4"])
    finally:
        q.close()


def main():
    print("--- a window's own input: keys, the pointer, the pointer held ---")
    slog = tempfile.mktemp(suffix=".log")
    disk = tempfile.mktemp(suffix=".img")
    with open(disk, "wb") as fh:
        fh.truncate(16 * 1024 * 1024)
    q = Qemu(KERNEL, INITRD, disk, serial=slog)
    try:
        check("the desktop came up", q.wait_desktop())
        W, H = q.size()
        q.mouse_home()
        q.mouse_goto(W - 60, H // 2)
        q.click_desktop()
        out = q.command("run wininput", "[wininput] ready", timeout=40)
        check("the program has its window and its input ('ready')",
              "[wininput] ready" in out)
        check("a flag nobody defined is refused (-1)",
              "[wininput] bad flags -1" in out)
        ev = Events(q)
        ev.since = q.serial().find("[wininput] ready")
        got = ev.wait(["focus 1"])
        check("the new window is told it has the keys (WEV_FOCUS 1)",
              "focus 1" in got)
        at = find_window(q)
        check("its window is on the screen, %dx%d (at %s)" % (CW, CH, at),
              at is not None)
        if at is None:
            return summary()
        x0, y0 = at

        # --- the keys -------------------------------------------------
        for key in ("a", "z", "1", "minus", "esc", "tab", "spc", "f5",
                    "home", "delete", "up", "kp_enter", "kp_5", "ctrl_r"):
            ev.mark()
            q.sendkey(key)
            u = USAGE[key]
            got = ev.wait(["keydown %d 0" % u])
            end = time.time() + 10
            while time.time() < end and "keyup %d" % u not in key_events(got):
                time.sleep(0.2)
                got = ev.lines()
            check("%s: down and up as usage 0x%02X, and no other key (%s)"
                  % (key, u, got),
                  key_events(got) == ["keydown %d" % u, "keyup %d" % u] and
                  "keydown %d 0" % u in got)
        ev.mark()
        q.sendkey("a")
        got = ev.wait(["keydown 4 0", "key 97 0", "keyup 4 0"])
        check("a: the key down, then its character, then the key up (%s)"
              % got, in_order(got, ["keydown 4 0", "key 97 0", "keyup 4 0"]))
        ev.mark()
        q.sendkey("shift-a")
        got = ev.wait(["keydown 225 0", "keydown 4 256", "key 65 256"])
        check("Shift+a: Shift down first, then a with Shift in its "
              "modifiers, typing A (%s)" % got,
              in_order(got, ["keydown 225 0", "keydown 4 256", "key 65 256"]))
        ups = []
        end = time.time() + 10
        while time.time() < end and len(ups) < 2:
            ups = sorted(l.split()[1] for l in ev.lines()
                         if l.startswith("keyup"))
            time.sleep(0.2)
        check("... and both come up (%s)" % ups, ups == ["225", "4"])

        # --- the pointer ----------------------------------------------
        ev.mark()
        q.mouse_goto(x0 + 50, y0 + 30)
        got = ev.wait(["move 50 30"])
        check("the pointer over the window: where it is in the content "
              "(move 50 30; %s)" % got[-3:], "move 50 30" in got)
        ev.mark()
        q.mouse_button(True)
        q.mouse_button(False)
        got = ev.wait(["button 129 50 30", "button 1 50 30"])
        check("the left button: down (1|0x80) and up, where it was (%s)"
              % got, in_order(got, ["button 129 50 30", "button 1 50 30"]))
        ev.mark()
        q.mouse_button(True, "right")
        q.mouse_button(False, "right")
        got = ev.wait(["button 130 50 30", "button 2 50 30"])
        check("the right button: down and up (%s)" % got,
              in_order(got, ["button 130 50 30", "button 2 50 30"]))
        ev.mark()
        q.mouse_button(True)
        q.mouse_goto(x0 - 20, y0 + 30)
        time.sleep(0.5)
        q.mouse_button(False)
        got = ev.wait(["button 129 50 30", "move -20 30", "button 1 -20 30"])
        check("a drag out of the window is still the window's while the "
              "button is held (%s)" % got,
              in_order(got, ["button 129 50 30", "move -20 30",
                             "button 1 -20 30"]))
        got = ev.wait(["button 1 -20 30", "leave"])
        check("... and let go out there, the window is told the pointer "
              "left it (%s)" % got[-2:],
              in_order(got, ["button 1 -20 30", "leave"]) and
              "leave" not in got[:got.index("button 1 -20 30")])
        ev.mark()
        q.mouse_goto(x0 - 40, y0 + 30)
        time.sleep(1.5)
        check("... and the pointer outside, no button held, is not (%s)"
              % ev.lines(), not any(l.startswith("move") for l in ev.lines()))

        # --- the pointer held -----------------------------------------
        cx, cy = CW // 2, CH // 2
        q.mouse_goto(x0 + cx, y0 + cy)
        ev.wait(["move %d %d" % (cx, cy)])
        check("the arrow is drawn over the window before it holds the "
              "pointer", arrow_over(q, x0, y0, cx, cy))
        ev.mark()
        q.sendkey("c")
        got = ev.wait(["capture 0"])
        check("the window asks for the pointer (%s)" % got, "capture 0" in got)
        hidden = False
        end = time.time() + 5
        while time.time() < end and not hidden:
            hidden = not arrow_over(q, x0, y0, cx, cy)
            time.sleep(0.3)
        check("held, the arrow is not drawn over the window", hidden)
        ev.mark()
        q.mouse_move(37, -21)
        got = ev.wait(["motion 37 -21"])
        check("the movement is told as movement: 37, -21 (%s)" % got[-2:],
              got[-1:] == ["motion 37 -21"])
        # Far past the screen's edge from the middle of the window: a
        # pointer would have stopped there, the hand does not
        q.mouse_move(-(W + 300), H + 200)
        want = "motion %d %d" % (37 - (W + 300), -21 + H + 200)
        got = ev.wait([want], timeout=15)
        check("... all of it, past where the screen's edge would stop a "
              "pointer (%s; %s)" % (want, got[-1:]), got[-1:] == [want])
        check("held, the pointer is not a WEV_MOVE",
              not any(l.startswith("move") for l in got))
        ev.mark()
        q.mouse_button(True)
        q.mouse_button(False)
        got = ev.wait(["button 129 %d %d" % (cx, cy), "button 1 %d %d" % (cx, cy)])
        check("a click while held is the window's, at the middle (%s)" % got,
              in_order(got, ["button 129 %d %d" % (cx, cy),
                             "button 1 %d %d" % (cx, cy)]))
        check("... and not the desktop's: no WEV_CLICK came with it",
              not any(l.startswith("click") for l in got))
        ev.mark()
        q.sendkey("r")
        got = ev.wait(["release 0"])
        shown = False
        end = time.time() + 5
        while time.time() < end and not shown:
            shown = arrow_over(q, x0, y0, cx, cy)
            time.sleep(0.3)
        check("given back, the arrow is there again - in the middle of "
              "the window, where it was kept (%s)" % got,
              "release 0" in got and shown)
        q.mx, q.my = x0 + cx, y0 + cy

        # --- the focus ------------------------------------------------
        ev.mark()
        q.click_desktop()
        got = ev.wait(["leave", "focus 0"])
        check("the pointer off the window, no button held: it is told so "
              "(leave; %s)" % got, "leave" in got)
        check("a click on the desktop: the window is told it lost the keys "
              "(%s)" % got, "focus 0" in got)
        ev.mark()
        q.sendkey("b")
        time.sleep(1.5)
        check("... and a key then is not the window's (%s)" % ev.lines(),
              "keydown %d 0" % USAGE["b"] not in ev.lines())
        ev.mark()
        q.click(x0 + 10, y0 + 10)
        got = ev.wait(["focus 1"])
        check("a click in it gives them back (%s)" % got, "focus 1" in got)
        ev.mark()
        q.sendkey("b")
        got = ev.wait(["keydown 5 0"])
        check("... and its keys with them", "keydown 5 0" in got)

        # --- the lock screen ------------------------------------------
        ev.mark()
        q.sendkey("ctrl-alt-l")
        got = ev.wait(["focus 0"])
        check("locked, the window is told it lost the keys (%s)" % got,
              "focus 0" in got)
        ev.mark()
        q.sendkey("q")
        time.sleep(1.5)
        check("... and a key typed at the lock is not the window's (%s)"
              % ev.lines(),
              not any(l.startswith("keydown") for l in ev.lines()))
    finally:
        q.close()
        for p in (slog, disk):
            if os.path.exists(p):
                os.unlink(p)
    usb()
    return summary()


if __name__ == "__main__":
    sys.exit(main())
