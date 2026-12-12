#!/usr/bin/env python3
"""ThreadOS smoke test: notifications, and the search.

Two things the desktop offers that are not windows.

A notification is the island at the top growing into it: who sent it,
a title and a line, for five seconds - the newest shown, the others
waiting behind it, the island saying how many. The shell sends one
('notify'), a program sends one (sys_notify), the desktop sends one
when it saves a picture of the screen. The test reads them in the
lettering they are written in, sees the newest shown with "+1" for the
one behind it, sees a click send it away and the older one come out,
and sees them go by themselves.

The search is Ctrl+Space: a field under the bar, and what is typed is
looked for among the programs, the windows, the settings and the files
at the top of the disk - the names that begin with it first. Enter takes
what is picked, the arrows pick something else, Esc closes it. The test
types, reads what was found, and takes it: a program starts, a window
comes up out of the dock, a file opens in the editor.

Run on its own or through scripts/run_tests.py.
"""

import os
import sys
import tempfile
import time

sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
from ptest import *          # noqa: F401,F403
from ptest import check, summary, _kernel_define

DARK = theme("dark")


def note_x(w=SCREEN_W):
    return (w - ISL_NOTE_W) // 2


def search_x(w=SCREEN_W):
    return (w - SEARCH_W) // 2


def row_y(i):
    return SEARCH_Y + SEARCH_FIELD_H + 8 + i * SEARCH_ROW


def found(q):
    """What the search lists: (name, kind, picked) per row"""
    w, h, at = scr = q.screen_raw()
    x = search_x()
    out = []
    for i in range(SEARCH_ROWS):
        y = row_y(i)
        picked = near(at(x + 12, y + SEARCH_ROW // 2), DARK["accent"], 6)
        base = ui_font_baseline_in(MENU_PX, y, SEARCH_ROW)
        ink = DARK["accent_text"] if picked else DARK["menu_text"]
        name = q.read_ui(x + 16 + SEARCH_ICON + 12, base, 260, px=MENU_PX,
                         fg=ink, screen=scr)
        if not name:
            break
        kind = q.find_ui(x + SEARCH_W - 90, x + SEARCH_W - 10, base,
                         px=UI_PX, fg=ink if picked else DARK["title_dim"],
                         screen=scr)
        out.append((name, kind, picked))
    return out


def typed(q):
    return q.read_ui(search_x() + SEARCH_TEXT_X,
                     ui_font_baseline_in(SEARCH_PX, SEARCH_Y, SEARCH_FIELD_H),
                     300, px=SEARCH_PX, fg=DARK["menu_text"])


def search(q, text):
    """Ctrl+Space, and the text typed once the search is up - the keys
    go to it only from then on - and until it shows what was typed (or
    a few seconds, for a test that wants to see it not do so)"""
    q.sendkey("ctrl-spc")
    x, y = search_x() + SEARCH_W // 2, SEARCH_Y + SEARCH_FIELD_H // 2
    end = time.time() + 8
    while time.time() < end:
        w, h, at = q.screen_raw()
        if at(x, y) != aurora_px(x, y):
            break
        time.sleep(0.3)
    for c in text:
        q.sendkey({" ": "spc", ".": "dot"}.get(c, c))
        time.sleep(0.15)
    end = time.time() + 5
    while time.time() < end and typed(q) != text:
        time.sleep(0.3)
    time.sleep(0.5)


def main():
    disk = tempfile.mktemp(suffix=".img")
    with open(disk, "wb") as f:
        f.truncate(16 * 1024 * 1024)
    slog = tempfile.mktemp(suffix=".log")
    try:
        q = Qemu(KERNEL, INITRD, disk, serial=slog)
        try:
            check("the desktop came up", q.wait_desktop())
            q.mouse_home()
            q.mouse_goto(300, 300)
            # A file in the account's home, where the shell behind the
            # desktop stands. Named so no program is: "notes" would find
            # the Notes program first - of two as good, a program comes
            # before a file
            q.command("write letter.txt a line to find", "written",
                      timeout=20)

            # --- notifications --------------------------------------------
            # A program's first: it comes from ring 3. ('runw', which
            # does not wait for the program to end: the shell is wanted
            # again below, and udtest keeps its window open.)
            q.type_line("runw udtest")
            got = ("", "")
            end = time.time() + 15
            while time.time() < end and got[0] != "udtest":
                time.sleep(0.5)
                got = island_note(q)
            check("a program's notification is in the island, from ring 3 "
                  "(%s)" % (got,), got == ("udtest", "drawn and measured"))

            # Two from the shell, the newest shown. (Short: typing is a
            # tenth of a second a key, and a note lives five seconds.)
            # The program's has had its time first.
            q.click_desktop()             # the keys back to the shell
            end = time.time() + 15
            while time.time() < end and island_note(q) != ("", ""):
                time.sleep(0.5)
            time.sleep(0.5)
            q.type_line("notify First")
            q.type_line("notify Second")
            end = time.time() + 10
            got = island_note(q)
            while time.time() < end and got != ("Shell", "Second"):
                time.sleep(0.3)
                got = island_note(q)
            more = island_more(q)
            check("the shell's, the newest shown (%s)" % (got,),
                  got == ("Shell", "Second"))
            check("with '+1' for the older one behind it ('%s')" % more,
                  more == "+1")

            q.click(SCREEN_W // 2, ISL_TOP + ISL_NOTE_H // 2)
            q.mouse_goto(300, 300)
            end = time.time() + 5
            got = island_note(q)
            while time.time() < end and got != ("Shell", "First"):
                time.sleep(0.3)
                got = island_note(q)
            more = island_more(q)
            check("a click sends it away, and the one behind it comes out "
                  "(%s), with nothing more behind ('%s')" % (got, more),
                  got == ("Shell", "First") and more == "")
            # A note lives five seconds' worth of frames from when it is
            # shown - on a desktop slowed down by a busy host that is
            # longer, so it is watched until it goes rather than looked
            # for once. Where the island was, the wallpaper comes back
            # (from its middle rightwards: udtest's window and the
            # screen's icons reach its left end) - under the bar, which
            # now stays at the top
            x0, x1 = SCREEN_W // 2 - 60, SCREEN_W // 2 + 160
            y0, y1 = BAR_H, ISL_TOP + ISL_NOTE_H
            points = ((x1 - x0) // 4) * ((y1 - y0) // 4)
            bare = 0
            t0 = time.time()
            end = t0 + 20
            while time.time() < end and bare != points:
                time.sleep(1)
                w, h, at = q.screen_raw()
                bare = sum(1 for x in range(x0, x1 - 3, 4)
                           for y in range(y0, y1 - 3, 4)
                           if at(x, y) == aurora_px(x, y))
            check("after five seconds it goes by itself, and the island "
                  "with it (%d of %d points the bare background)"
                  % (bare, points), bare == points)

            q.sendkey("print")              # Print Screen
            got = ("", "")
            # Writing the whole screen to the disk takes a while, and
            # the desktop draws nothing in the meantime
            end = time.time() + 40
            while time.time() < end:
                time.sleep(0.5)
                got = island_note(q)
                if got[0]:
                    break
            check("a picture of the screen says it was saved (%s)" % (got,),
                  got[0] == "Screenshot" and "saved" in got[1])

            # --- the search -------------------------------------------------
            q.click_desktop()
            time.sleep(0.5)
            search(q, "cl")
            check("Ctrl+Space opens the search, and it shows what is typed "
                  "('%s')" % typed(q), typed(q) == "cl")
            rows = found(q)
            check("what begins with it comes first, and is picked (%s)"
                  % rows, rows[:1] == [("Clock", "Program", True)])
            q.sendkey("ret")
            time.sleep(3)
            check("Enter starts the program", q.dock_windows() == 2)
            w, h, at = q.screen_raw()
            check("and the search is gone", typed(q) == "")

            # A window: the clock is minimised, and found by its name
            q.click(*light_xy(*cascade(3, GCLOCK_W + 2, GCLOCK_H + TITLE_H + 2),
                              1))
            time.sleep(1.5)
            search(q, "clo")
            rows = found(q)
            check("an open window is found too (%s)" % rows,
                  ("Clock", "Window", False) in rows)
            q.sendkey("down")
            time.sleep(0.6)
            rows = found(q)
            check("the arrow picks the next one (%s)" % rows,
                  rows[1:2] == [("Clock", "Window", True)])
            q.sendkey("ret")
            time.sleep(2)
            cx, cy = cascade(3, GCLOCK_W + 2, GCLOCK_H + TITLE_H + 2)
            got = q.gclock_time(cx + 1, cy + CONTENT_DY)
            check("and taking it brings the window back out of the dock "
                  "('%s')" % got, got.count(":") == 2)

            # Esc closes it, and the keys go where they went before
            search(q, "zzz")
            check("nothing matches nonsense", found(q) == [])
            q.sendkey("esc")
            time.sleep(0.8)
            check("Esc closes the search", typed(q) == "")

            # A setting, and a file
            q.click_desktop()
            time.sleep(0.5)
            search(q, "moti")
            rows = found(q)
            check("a setting is found by its name (%s)" % rows,
                  ("motion", "Setting", True) in rows)
            q.sendkey("esc")
            time.sleep(0.5)
            before = q.dock_windows()
            search(q, "letter")
            rows = found(q)
            check("a file in the account's home is found (%s)" % rows,
                  ("letter.txt", "File", True) in rows)
            q.sendkey("ret")
            time.sleep(4)
            check("and taking it opens it in a window of its own",
                  q.dock_windows() == before + 1)
            # The editor, by the name on its window - and it was given
            # the file's whole path: a program started from the desktop
            # does not stand in the home
            ex, ey = cascade(4, _kernel_define("user/gedit.c", "W0") + 2,
                             _kernel_define("user/gedit.c", "H0") +
                             TITLE_H + 2)
            title = q.window_title(ex, ey)
            check("in the editor ('%s')" % title, title.startswith("Editor"))
            check("and the editor has that file open ('%s')" % title,
                  "letter.txt" in title)
        finally:
            q.close()
    finally:
        for f in (disk, slog):
            if os.path.exists(f):
                os.unlink(f)
    return summary()


sys.exit(main())
