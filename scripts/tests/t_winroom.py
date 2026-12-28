#!/usr/bin/env python3
"""ThreadOS smoke test: no window under the dock, or under the loom.

The dock (or the taskbar, or Weave's loom) is drawn above the windows,
so what a window has under it cannot be seen or clicked. A maximised
window always ended where the dock begins; every other one could go
under it, and in Weave most of the system's own programs did as soon as
they opened: they are taller than what a laptop's 768 rows leave above
the loom, and had their foot under it. What is checked, off the screen:

  a window pulled into the bottom left corner by its title stops above
  the dock, and one pulled larger by its corner as well

  one that fills its room goes back to where the dock begins when the
  dock is made larger

  in Weave the same above the loom - and to the very top of the screen,
  where there is no bar: it used to stop short of it, by the height of
  the other style's bar, which was too far for the top edge to take it.
  Let go there, it fills the room

  with the dock at the left, a window pulled at it stops beside it

  on 1360x768 in Weave: Files, Settings and Monitor open whole, from
  their frame's top to its last line, above the loom; and the program
  knows how much it got - along the foot of the window Files writes how
  full the disk is, which was the line under the loom

Run on its own or through scripts/run_tests.py.
"""

import os
import re
import sys
import tempfile
import time

sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
from ptest import *          # noqa: F401,F403
from ptest import check, summary, _kernel_define, LOOK, UiFont

L = LOOK
DARK = theme("dark")
NIGHT = theme("night")
FRAME_H = TERM_H + TITLE_H + 2
COL = 30                # a column beside the dock, clear of a round corner


def drag(q, x0, y0, x1, y1):
    q.mouse_goto(x0, y0)
    time.sleep(0.4)
    q.mouse_button(True)
    time.sleep(0.4)
    q.mouse_goto(x1, y1)
    time.sleep(0.5)
    q.mouse_goto(x1, y1)
    time.sleep(0.5)
    q.mouse_button(False)


def ground_ends(at, x, y0, h):
    """The last row of the terminal's own ground in a column, or None:
    only the program draws that colour, and it draws all of its window
    with it. (What is written there is passed over.)"""
    rows = [y for y in range(y0, h) if near(at(x, y), DARK["app_field"], 3)]
    return rows[-1] if rows else None


def settled(read, want, timeout=8):
    """Reads until it is what is wanted, or for as long as that takes;
    what was read last, either way"""
    end = time.time() + timeout
    got = read()
    while got != want and time.time() < end:
        time.sleep(0.4)
        got = read()
    return got


def frames(at, w, h):
    """In Weave: the window in front, by the line round it, which is one
    opaque colour - (left, top, right, last row), or None. The top is
    the selvedge's, three rows of the accent between the corners; the
    last row is looked for above the loom, which hides what is under it
    and has a line of that colour round itself."""
    acc, line, r = NIGHT["accent"], NIGHT["win_line"], L["WEAVE_WIN_R"]
    for y in range(0, h - 60):
        for x in range(0, w - 100, 5):
            if not (at(x, y) == acc and at(x + 99, y) == acc and
                    at(x, y + 2) == acc and at(x, y + 3) != acc):
                continue
            x0 = x
            while x0 > 0 and at(x0 - 1, y) == acc:
                x0 -= 1
            x1 = x
            while x1 < w - 1 and at(x1 + 1, y) == acc:
                x1 += 1
            last = None
            for yy in range(y + L["WEAVE_TITLE_H"] + 2,
                            h - L["LOOM_GAP"] - L["LOOM_H"]):
                if all(at(x0 + k, yy) == line for k in range(0, 60, 3)):
                    last = yy
            return x0 - r, y, x1 + r, last
    return None


def set_and_wait(q, key, value, said=None):
    seen = len(q.serial())
    q.click_desktop()
    ok = "saved" in q.sudo("set %s %s" % (key, value), "saved")
    if said:
        end = time.time() + 10
        while time.time() < end and said not in q.serial()[seen:]:
            time.sleep(0.3)
        ok = ok and said in q.serial()[seen:]
    return ok


def by_hand():
    print("--- windows moved and made larger ---")
    disk = tempfile.mktemp(suffix=".img")
    with open(disk, "wb") as fh:
        fh.truncate(16 * 1024 * 1024)
    try:
        q = Qemu(KERNEL, INITRD, disk)
        try:
            check("the desktop came up", q.wait_desktop())
            W, H = q.size()
            q.mouse_home()
            q.launch_dock("gterm")
            away = (W - 6, 200)
            q.mouse_goto(*away)
            wx, wy = cascade(2, TERM_W + 2, FRAME_H, w=W, h=H)

            def ends(x):
                q.mouse_goto(*away)
                _, _, at = q.screen_raw()
                return ground_ends(at, x, BAR_H + TITLE_H, H)

            # The content ends a line above the frame's last row
            check("a terminal opens (its ground down to row %s)"
                  % settled(lambda: ends(wx + 200), wy + FRAME_H - 2),
                  ends(wx + 200) == wy + FRAME_H - 2)

            # By its title, into the corner. (Its place there is read
            # beside the dock, which is in the middle of the screen)
            floor = work_bottom(h=H)
            dock = dock_geom(n_w=1, w=W, h=H)
            check("(the column read, %d, is beside the dock, which starts "
                  "at %d)" % (COL, dock["x"]), COL < dock["x"] - 20)
            drag(q, wx + 200, wy + 4, 200, H - 3)
            got = settled(lambda: ends(COL), floor - 2)
            check("pulled into the bottom left corner it stops above the "
                  "dock: its ground ends at row %s of %d" % (got, floor - 2),
                  got == floor - 2)

            # Its title bar is a window's height above that
            top = floor - FRAME_H
            drag(q, 200, top + 4, 200, BAR_H + 40)
            top = BAR_H + 36
            got = settled(lambda: ends(COL), top + FRAME_H - 2)
            check("moved up again (row %s)" % got, got == top + FRAME_H - 2)
            drag(q, TERM_W, top + FRAME_H - 2, W - 2, H - 2)
            got = settled(lambda: ends(COL), floor - 2)
            check("pulled larger by its corner it stops there too (row %s)"
                  % got, got == floor - 2)
            q.mouse_goto(*away)
            _, _, at = q.screen_raw()
            check("and has grown to the screen's side, where there is no "
                  "dock", near(at(W - 20, 300), DARK["app_field"], 3))

            # Filling its room, with a dock that grows
            q.mouse_goto(200, top + 4)
            time.sleep(0.4)
            q.double_click()
            got = settled(lambda: ends(COL), floor - 2)
            check("filling the room it ends there (row %s)" % got,
                  got == floor - 2)
            large = work_bottom(want=DOCK_TILE_L, h=H)
            check("a large dock takes more of the screen (%d, %d)"
                  % (floor, large), large < floor)
            # (no desktop is left to click on, so the keys go to the
            # terminal and not to the kernel's shell)
            for ch in "sudo set dock 2\n":
                q.sendkey(Qemu.KEYNAMES.get(ch, ch))
            time.sleep(1.5)
            for ch in "thread\n":
                q.sendkey(Qemu.KEYNAMES.get(ch, ch))
            got = settled(lambda: ends(COL), large - 2, 15)
            check("the dock made larger, the window ends above it again "
                  "(row %s of %d)" % (got, large - 2), got == large - 2)
            q.mouse_goto(200, BAR_H + 4)
            time.sleep(0.4)
            q.double_click()
            time.sleep(1.5)
            q.sendkey("alt-f4")
            time.sleep(1.5)
            check("the dock as it was", set_and_wait(q, "dock", "1"))

            # A dock at the side
            check("the dock moves to the left",
                  set_and_wait(q, "dockpos", "left",
                               "the dock moves to the left"))
            q.type_line("runw gterm")
            time.sleep(1)
            got = settled(lambda: ends(wx + 200), wy + FRAME_H - 2)
            check("another terminal (row %s)" % got,
                  got == wy + FRAME_H - 2)
            drag(q, wx + 200, wy + 4, 100, wy + 4)
            room = DOCK_TILE_M + 2 * DOCK_PAD + 2 * DOCK_BOTTOM

            def left():
                q.mouse_goto(*away)
                _, _, at = q.screen_raw()
                return next((x for x in range(W) if
                             near(at(x, wy + FRAME_H - 6),
                                  DARK["app_field"], 3)), None)
            got = settled(left, room + 1)
            check("pulled at the dock on the left it stops beside it: its "
                  "ground from column %s of %d" % (got, room + 1),
                  got == room + 1)
            q.sendkey("alt-f4")
            time.sleep(1.5)
            check("and back at the bottom",
                  set_and_wait(q, "dockpos", "bottom",
                               "the dock moves to the bottom"))

            # Weave: the loom at the bottom, and nothing at the top
            check("'layout weave'", set_and_wait(q, "layout", "weave",
                                                 "the Weave style"))
            time.sleep(1.5)
            q.type_line("runw gcalc")

            def front():
                q.mouse_goto(W - 3, H // 2)
                _, _, at = q.screen_raw()
                return frames(at, W, H)
            end = time.time() + 30
            fr, last = None, 0
            while time.time() < end and (fr is None or fr != last):
                last = fr
                time.sleep(0.5)
                fr = front()
            check("in Weave, a program (its frame: %s)" % (fr,),
                  fr is not None and fr[3] is not None)
            if not fr or fr[3] is None:
                return
            tall = fr[3] - fr[1] + 1
            loom = H - 2 * L["LOOM_GAP"] - L["LOOM_H"]
            # (in the middle: at the left edge it would take that half)
            drag(q, fr[0] + 80, fr[1] + 20, W // 2, H - 3)
            got = settled(lambda: (front() or [None] * 4)[1::2],
                          (loom - tall, loom - 1))
            check("pulled down onto the loom it stops above it: "
                  "rows %s, and the loom's room ends at %d"
                  % (got, loom), got == (loom - tall, loom - 1))
            drag(q, W // 2, loom - tall + 20, W // 2, 4)
            got = settled(lambda: (front() or [None] * 4)[1::2],
                          (0, loom - 1))
            check("let go at the very top it fills the room: rows %s of "
                  "0 to %d" % (got, loom - 1), got == (0, loom - 1))
        finally:
            q.close()
    finally:
        os.unlink(disk)


def as_opened():
    print("--- a laptop's screen in Weave ---")
    SW, SH = 1360, 768        # (the card's modes go by eights)
    disk = tempfile.mktemp(suffix=".img")
    with open(disk, "wb") as fh:
        fh.truncate(16 * 1024 * 1024)
    try:
        q = Qemu(KERNEL, INITRD, disk, ram_mib=1024, edid=(SW, SH))
        try:
            check("the desktop came up", q.wait_desktop())
            W, H = q.size()
            check("on %dx%d" % (W, H), (W, H) == (SW, SH))
            check("'layout weave'", set_and_wait(q, "layout", "weave",
                                                 "the Weave style"))
            time.sleep(1.5)
            loom = H - 2 * L["LOOM_GAP"] - L["LOOM_H"]
            room = loom - L["WEAVE_TITLE_H"] - 2

            for prog, src in (("gfiles", "user/gfiles.c"),
                              ("gsettings", "user/gsettings.c"),
                              ("gmon", "user/gmon.c")):
                ww, wh = (_kernel_define(src, k) for k in ("WV_W", "WV_H"))
                q.click_desktop()
                q.type_line("runw " + prog)
                fr, last, end = None, 0, time.time() + 40
                while time.time() < end and (fr is None or fr != last):
                    last = fr
                    time.sleep(0.7)
                    q.mouse_goto(W - 3, H // 2)
                    _, _, at = q.screen_raw()
                    fr = frames(at, W, H)
                check("%s, which asks for %d rows where there are %d, opens "
                      "whole above the loom: as wide as it asked, its last "
                      "row %d (%s)" % (prog, wh, room, loom - 1, fr),
                      wh > room and fr is not None and
                      fr[2] - fr[0] + 1 == ww + 2 and fr[1] >= 0 and
                      fr[3] == loom - 1)
                if prog == "gfiles" and fr:
                    fh = _kernel_define(src, "WV_FOOT_H")
                    px = _kernel_define(src, "WV_FOOT_PX")
                    top = loom - 1 - fh
                    base = top + (fh + (px * 73 + 50) // 100) // 2
                    foot = settled(lambda: re.sub(
                        r"[\d.]+", "#", q.read_ui(
                            fr[0] + 1 + 14, base, 300, px=px, face="inter",
                            charset=UiFont.CHARSET + "·")),
                        "# folder · # MiB used of # MiB", 6)
                    check("the line along its foot is in sight, so Files "
                          "knows how tall it is ('%s')" % foot,
                          re.match(r"# \w+ · # \w+ used of # \w+$",
                                   foot or "") is not None)
                q.sendkey("alt-f4")
                time.sleep(2)
        finally:
            q.close()
    finally:
        os.unlink(disk)


def main():
    which = sys.argv[3] if len(sys.argv) > 3 else ""
    if which in ("", "by_hand"):
        by_hand()
    if which in ("", "as_opened"):
        as_opened()
    return summary()


sys.exit(main())
