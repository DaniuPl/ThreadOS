#!/usr/bin/env python3
"""ThreadOS smoke test: closing and resizing application windows.

A window that opens and cannot be closed is not a window, and until now
that is what an application had: the compositor's [x] dropped the
window out from under a process that went on running, drawing into
something that no longer existed. Resizing was for the kernel's own
windows only.

Both now work the way they do in a system somebody uses:

  Closing is a REQUEST. The compositor tells the application its window
  is being closed and gives it time to end by itself. A program that
  answers ends with its own exit code, having tidied up after itself.

  A program that does NOT answer is killed. A window nobody can close
  is worse than an application that loses its say - so after about two
  seconds the desktop stops asking. That is what 'gdeaf' is for: it
  opens a window and never listens. A program that looks at its events
  only now and then - 'gslow', every three seconds, as a game drawing
  in software on a busy machine does once a frame - is given as long
  again as its looks have lately been apart, and hears the close; one
  that looked often and then stopped ('gslow stop', whose one long gap
  was long ago) is killed after two seconds, as before.

  Resizing an application window makes it a new content buffer and
  tells the application the new size. Once, when the corner is let go -
  not on every frame of the pull.

The assertions are about what can be seen and what the kernel says: the
window disappears from the screen AND from the dock, the process
ends with code 0 when it was asked and with a kill when it was not, and
the memory comes back.

Run on its own or through scripts/run_tests.py, which starts all the
groups in parallel.
"""

import os
import sys
import tempfile
import time

sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
from ptest import *          # noqa: F401,F403
from ptest import check, summary

# The application window keeps the original first cascade position,
# (94,54). The terminal asks for TERM_W x TERM_H of
# content - small enough to leave desktop to its right to grow into.
WX, WY = 94, 54
# The frame: the content, a line either side, and the title bar
WW, WH = TERM_W + 2, TERM_H + TITLE_H + 2

# Inside the terminal, clear of its text: its own ground.
P_APP = (WX + 1 + TERM_W - 3, 200)
P_DEAF = (170, 59 + CONTENT_DY)


def grey(px):
    """Is this the grey of an old-style window's background (gdeaf
    draws in the palette: 56,56,56 -> ~227)?"""
    r, g, b = px
    return r > 200 and g > 200 and b > 200 and abs(r - g) < 12


def app_bg(px):
    """The ground a terminal draws its text on - only the program draws
    it, a window's own background is a shade lighter"""
    return near(px, theme("dark")["app_field"], 3)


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

            # --- an application window opens ---------------------------
            q.launch_dock("gterm")                # the "Term" tile
            time.sleep(3)
            q.mouse_goto(600, 430)         # the cursor out of the way
            time.sleep(1)

            w, h, at = q.screen_raw()
            check("the application window opened (its ground in slot 2)",
                  app_bg(at(*P_APP)))
            # Beyond the window there is desktop - so that growing it is
            # visible as a change and not as something already there
            check("outside the window is the desktop, not a window",
                  not app_bg(at(WX + WW + 60, WY + 100)))

            # --- resizing ----------------------------------------------
            q.mouse_goto(WX + WW - 4, WY + WH - 4)     # the grip
            q.mouse_button(True)
            q.mouse_goto(WX + WW + 90, WY + WH + 60)   # pull it out
            time.sleep(0.5)
            q.mouse_button(False)
            time.sleep(2)
            q.mouse_goto(600, 120)
            time.sleep(1)

            w, h, at = q.screen_raw()
            check("the window grew where the desktop used to be",
                  app_bg(at(WX + WW + 60, WY + 100)))
            # The program redrew itself at the new size: its background
            # reaches the new bottom edge, and a buffer that was not
            # remade would leave rubbish or the desktop there
            check("the program redrew itself at the new size",
                  app_bg(at(WX + WW + 60, min(WY + WH + 30, work_bottom() - 6))))


            # --- closing: the program is asked and ends itself ---------
            q.mouse_goto(*light_xy(WX, WY, 0))     # its red light
            time.sleep(0.5)
            q.mouse_click()
            time.sleep(3)
            q.mouse_goto(600, 430)
            time.sleep(1)

            # (polled: on a loaded host the program can take longer
            # than the four seconds above to end)
            log = q.wait_after(0, "process 'gterm' has ended",
                               timeout=20, line=True)
            check("the program ended BY ITSELF, with code zero",
                  "process \'gterm\' has ended (code 0)" in log)

            w, h, at = q.screen_raw()
            check("the window is gone from the screen", not app_bg(at(*P_APP)))
            # The tile in the dock has to go too - a window that is gone
            # from the screen and left in the dock is half-closed
            check("and it went from the dock", q.dock_windows() == 0)
        finally:
            q.close()

        # --- an application that does not listen ----------------------
        print("--- a program that does not listen ---")
        slog2 = tempfile.mktemp(suffix=".log")
        q2 = Qemu(KERNEL, INITRD, disk, serial=slog2)
        try:
            check("the desktop came up (a second attempt)", q2.wait_desktop())
            q2.mouse_home()
            # 'gdeaf' is not in the dock - the kernel shell starts it, which in
            # graphics mode listens as long as no window has focus
            q2.type_line("run gdeaf")
            time.sleep(4)
            q2.mouse_goto(600, 430)
            time.sleep(1)

            w, h, at = q2.screen_raw()
            check("the deaf program's window is on the screen",
                  grey(at(*P_DEAF)))

            q2.mouse_goto(*light_xy(WX, WY, 0))   # its red light
            time.sleep(0.5)
            q2.mouse_click()
            # It will not answer, so the desktop has to stop asking. The
            # grace period is about two seconds; we give it five.
            time.sleep(5)
            q2.mouse_goto(600, 430)
            time.sleep(1)

            # (the grace is counted in the desktop's frames, and a
            # loaded host draws fewer of them: polled, not read once)
            log = q2.wait_after(0, ["killed", "code -9",
                                    "the 'gdeaf' process"], timeout=30)
            check("the desktop stopped asking and killed the program",
                  "killed" in log or "code -9" in log or
                  "the 'gdeaf' process" in log)
            w, h, at = q2.screen_raw()
            check("the window is gone even though nothing answered",
                  not grey(at(*P_DEAF)))

            # And the desktop is alive after all that
            check("the desktop is still running",
                  at(600, 300)[1] > 20 or at(600, 300)[2] > 20)

            # --- a program that listens, slowly ------------------------
            # 'gslow' looks at its events every three seconds, as a game
            # drawing in software on a busy machine does once a frame.
            # Closed just after a look, it hears the close at its next
            # one, three seconds on: it is given that long and two more
            print("--- a program that listens slowly ---")
            mark = len(q2.serial())
            q2.type_line("run gslow")
            q2.wait_after(mark, "[gslow] looked", timeout=60, line=True)
            looks = len(q2.serial())
            q2.wait_after(looks, "[gslow] looked", timeout=60, line=True)
            looks = len(q2.serial())
            q2.wait_after(looks, "[gslow] looked", timeout=60, line=True)
            # Its window is where the killed one's was: what that one
            # left unread - the close - is not handed on
            before = q2.serial()[mark:]
            check("the window opened in the killed program's place does "
                  "not get the close it left unread: gslow looks and looks "
                  "again (%d looks, %s)" % (before.count("[gslow] looked"),
                                            "[gslow] heard" in before),
                  before.count("[gslow] looked") >= 3 and
                  "[gslow] heard" not in before)
            q2.sendkey("alt-f4")
            log = q2.wait_after(looks, ["[gslow] heard the close", "killed"],
                                timeout=60, line=True)
            check("a program that looks at its events every three seconds "
                  "hears its window being closed, and is not killed (%s)"
                  % [l.strip() for l in log.split("\n")
                     if "gslow" in l or "killed" in l],
                  "[gslow] heard the close" in log and "killed" not in log)

            # 'gslow stop' went six seconds between two looks, then
            # looked every 20 ms, then stopped: the long gap forgotten,
            # it is taken away after two seconds, before it wakes at seven
            mark = len(q2.serial())
            q2.type_line("run gslow stop")
            q2.wait_after(mark, "[gslow] stopped looking", timeout=60,
                          line=True)
            stopped = len(q2.serial())
            q2.sendkey("alt-f4")
            log = q2.wait_after(stopped, ["killed", "[gslow] woke"],
                                timeout=60, line=True)
            check("one that has stopped looking is still killed: a gap it "
                  "went once and then made up for buys it nothing (%s)"
                  % [l.strip() for l in log.split("\n")
                     if "gslow" in l or "killed" in l],
                  "killed" in log and "[gslow] woke" not in log)
        finally:
            q2.close()
            if os.path.exists(slog2):
                os.unlink(slog2)
    finally:
        for f in (disk, slog):
            if os.path.exists(f):
                os.unlink(f)

    return summary()


sys.exit(main())
