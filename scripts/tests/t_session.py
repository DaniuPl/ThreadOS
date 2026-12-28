#!/usr/bin/env python3
"""ThreadOS smoke test: the menu's system part - locking, logging out,
restarting and shutting down.

Under a line at the bottom of the menu that starts the programs: Lock
Screen, Sleep, Log Out..., Restart... and Shut Down... The three with
dots end something, and what is asserted is what that promises:

  the entries are there, read off the screen, and the one under the
  pointer answers on the accent

  each of the three asks first, in words read off the screen - and
  Cancel, Esc, and a click that misses the buttons all leave the
  machine running with everything on it

  Lock Screen locks; Log Out closes the programs that were open (their
  tiles leave the dock), and the lock that is left says it is a log in

  Sleep sends the machine to sleep at once, and what wakes it is a key
  pressed later, not the hand that is still leaving the mouse

  Restart really restarts the machine and Shut Down really switches it
  off - QEMU runs with -no-reboot, so either way it ends, and the
  serial port says which of the two it was

Run on its own or through scripts/run_tests.py.
"""

import os
import re
import sys
import tempfile
import time

sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
from ptest import *          # noqa: F401,F403
from ptest import check, summary, _bar_room

DARK = theme("dark")


def lay_out(q):
    """Where the question card and its buttons are: in the middle of the
    screen the machine really has - GRUB gives the desktop 800x600, not
    the 640x480 these were once worked out for"""
    global W, H, AX, AY, BTN_Y, DO_X, NO_X
    W, H = q.size()
    AX, AY = (W - ASK_W) // 2, (H - ASK_H) // 2
    BTN_Y = AY + ASK_H - ASK_PAD - ASK_BTN_H
    DO_X = AX + ASK_W - ASK_PAD - ASK_BTN_W
    NO_X = DO_X - ASK_BTN_GAP - ASK_BTN_W


def entry(q, name):
    """An entry read the way a person reads a menu - with the pointer on
    it: then it stands on the accent, one colour, instead of on glass
    that is whatever lies under the menu, blurred"""
    q.mouse_goto(MENU_X0 + MENU_W - 12, session_y(name))
    time.sleep(0.6)
    top = session_y(name) - SESS_ROW // 2
    return q.read_ui(MENU_X0 + 10 + MENU_ICON + 10,
                     ui_font_baseline_in(MENU_PX, top, SESS_ROW),
                     width=120, px=MENU_PX, fg=DARK["accent_text"])


def pick(q, name):
    q.open_menu()
    q.click(MENU_X0 + 60, session_y(name))
    q.mouse_goto(W // 2, AY - 40)
    time.sleep(1)


def question(q):
    """The question on the card, its button, and Cancel - '' when there
    is no card"""
    scr = q.screen_raw()
    title = q.read_ui(AX + ASK_PAD + 40 + 14, AY + ASK_TITLE_Y, 260, px=15,
                      face="bold", fg=DARK["app_text"], screen=scr)
    base = ui_font_baseline_in(UI_PX, BTN_Y, ASK_BTN_H)
    act = q.find_ui(DO_X + 2, DO_X + ASK_BTN_W - 2, base, px=UI_PX,
                    face="bold", fg=DARK["accent_text"], screen=scr)
    no = q.find_ui(NO_X + 2, NO_X + ASK_BTN_W - 2, base, px=UI_PX,
                   fg=DARK["app_text"], screen=scr)
    return title, act, no


def under(x, y):
    return gfx_mix((0, 0, 0), aurora_px(x, y, W, H), 90)


def lock_says(q):
    fy = H * 2 // 3 - LOCK_FIELD_H
    return q.find_ui(80, W - 80, fy + LOCK_FIELD_H + 22, px=UI_PX,
                     fg=(0xD8, 0xD8, 0xDC), under=under)


def lock_profile(q):
    w, h, at = q.screen_raw()
    fy = h * 2 // 3 - LOCK_FIELD_H
    return q.find_ui(80, w - 80, fy - 70, px=15, face="bold",
                     fg=(0xFF, 0xFF, 0xFF), under=under, screen=(w, h, at))


def typed(q, text):
    for ch in text:
        q.sendkey(Qemu.KEYNAMES.get(ch, ch))
        time.sleep(0.12)


def desktop_unlocked(q):
    return lock_says(q) == ""


def session(slog, disk):
    # A disk, so that the profile is one the first-run wizard saves
    # (wait_desktop names it Test Admin) rather than the built-in admin
    # a diskless machine signs in as
    q = Qemu(KERNEL, INITRD, disk, serial=slog)
    try:
        check("the desktop came up", q.wait_desktop())
        lay_out(q)
        q.mouse_home()
        q.open_menu()
        q.mouse_goto(400, 300)
        time.sleep(0.6)
        got = [entry(q, n) for n in SESSION_ITEMS]
        q.mouse_goto(400, 300)
        time.sleep(0.6)
        scr = q.screen_raw()
        check("under the programs, the system's entries (%s)" % (got,),
              got == ["About ThreadOS", "Lock Screen", "Sleep",
                      "Log Out...", "Restart...", "Shut Down..."])
        _, _, at = scr
        # under the programs' column - however many rows the menu put
        # them in, from wherever it hangs (as session_y() finds them)
        foot = menu_top() + MENU_PAD + menu_per_col(_bar_room()) * MENU_ROW
        line = at(MENU_X0 + MENU_W // 2, foot + MENU_SEP // 2)
        below = at(MENU_X0 + MENU_W // 2, foot + 1)
        check("with a line between them and the programs (%s on %s)"
              % (line, below), line != below)
        q.mouse_goto(MENU_X0 + 60, session_y("Restart..."))
        time.sleep(0.6)
        _, _, at = q.screen_raw()
        check("the entry under the pointer answers on the accent",
              near(at(MENU_X0 + 8, session_y("Restart...")), DARK["accent"], 6))
        q.click_desktop()

        # The keys: the Windows key opens the menu with its first entry
        # chosen, the arrows choose, Enter does, Esc closes
        q.mouse_goto(400, 300)
        time.sleep(0.5)
        q.sendkey("meta_l")
        time.sleep(1)
        _, _, at = q.screen_raw()
        check("the Windows key opens the menu, its first entry chosen",
              near(at(MENU_X0 + 8, menu_y(MENU_ITEMS[0])), DARK["accent"], 6))
        q.sendkey("down")
        q.sendkey("down")
        time.sleep(0.8)
        _, _, at = q.screen_raw()
        check("Down twice chooses the third ('%s')" % MENU_ITEMS[2],
              near(at(MENU_X0 + 8, menu_y(MENU_ITEMS[2])), DARK["accent"], 6)
              and not near(at(MENU_X0 + 8, menu_y(MENU_ITEMS[0])),
                           DARK["accent"], 6))
        before = q.dock_windows()
        q.sendkey("ret")
        time.sleep(4)
        check("and Enter starts it (%d -> %d windows)"
              % (before, q.dock_windows()), q.dock_windows() == before + 1)
        q.click_desktop()
        time.sleep(0.5)
        q.mouse_goto(400, 300)
        time.sleep(0.5)
        q.sendkey("meta_l")
        time.sleep(0.5)
        q.sendkey("up")
        time.sleep(0.8)
        _, _, at = q.screen_raw()
        check("Up from the first goes round to the last ('Shut Down...')",
              near(at(MENU_X0 + 8, session_y("Shut Down...")),
                   DARK["accent"], 6))
        q.sendkey("esc")
        time.sleep(0.8)
        _, _, at = q.screen_raw()
        check("and Esc closes it, having done nothing",
              not near(at(MENU_X0 + 8, session_y("Shut Down...")),
                       DARK["accent"], 6) and q.proc.poll() is None)
        # (the program started from the keys goes again - the only
        # window there is)
        q.click(*dock_window(0, 1, w=W, h=H))
        time.sleep(0.5)
        q.sendkey("alt-f4")
        time.sleep(2)

        # The loudness keys a laptop has on Fn: the island at the top
        # says how loud it is now (t_island has the rest of it), and
        # the setting keeps it
        def loudness():
            return island_volume(q, w=W)
        q.mouse_goto(400, 300)
        q.sendkey("volumeup")
        q.sendkey("volumeup")
        time.sleep(0.8)
        said = loudness()
        check("Volume Up twice: the island says 90%% ('%s')" % said,
              said == "90%")
        check("and the setting keeps it",
              "volume = 90" in q.command("set", "slower", timeout=10))
        q.sendkey("audiomute")
        time.sleep(0.8)
        said = loudness()
        check("Mute: the island says Off ('%s')" % said, said == "Off")
        q.sendkey("volumedown")
        time.sleep(0.8)
        said = loudness()
        check("and Volume Down brings the sound back, a step lower ('%s')"
              % said, said == "85%")
        # A second and a half of frames - counted in frames, so on a
        # busy host it is longer than that in seconds: waited for, not
        # assumed
        deadline = time.time() + 10
        while loudness() != "" and time.time() < deadline:
            time.sleep(0.5)
        check("the island goes after a moment", loudness() == "")

        # About: what the machine is, said on a card - against what the
        # test knows it started (one processor, the screen GRUB set, the
        # memory QEMU was given)
        pick(q, "About ThreadOS")
        ay = (H - ABOUT_H) // 2
        tx = AX + ASK_PAD + 40 + 14
        scr = q.screen_raw()
        about = [q.read_ui(tx, ay + ASK_TITLE_Y, 260, px=15, face="bold",
                           fg=DARK["app_text"], screen=scr)]
        about += [q.read_ui(tx, ay + ABOUT_LINE_Y + i * ABOUT_LINE_DY, 260,
                            px=UI_PX, fg=DARK["app_dim"], screen=scr)
                  for i in range(4)]
        check("About ThreadOS says what the machine is (%s)" % (about,),
              about[0] == "ThreadOS" and
              about[1] == "64-bit kernel, 1 processor" and
              re.match(r"Memory: \d+ MiB, \d+ MiB free$", about[2]) and
              about[3] == "Screen: %dx%d at 100%%" % (W, H) and
              about[4].startswith("Up for "))
        q.sendkey("ret")
        time.sleep(1)
        check("and Enter closes it",
              q.read_ui(tx, ay + ASK_TITLE_Y, 260, px=15, face="bold",
                        fg=DARK["app_text"]) == "" and desktop_unlocked(q))

        # Each of the three asks first
        for name, want, act in (("Log Out...", "Log out?", "Log Out"),
                                ("Restart...", "Restart the computer?",
                                 "Restart"),
                                ("Shut Down...", "Shut down the computer?",
                                 "Shut Down")):
            pick(q, name)
            got = question(q)
            check("'%s' asks first: %s" % (name, got),
                  got == (want, act, "Cancel"))
            q.click(NO_X + ASK_BTN_W // 2, BTN_Y + ASK_BTN_H // 2)
            q.mouse_goto(W // 2, AY - 40)
            time.sleep(1)
            check("and Cancel leaves everything as it was ('%s' gone, the "
                  "window there)" % question(q)[0],
                  question(q)[0] == "" and desktop_unlocked(q) and
                  q.proc.poll() is None)

        # Neither Esc nor a click beside the buttons is a yes
        pick(q, "Shut Down...")
        q.click(AX + 30, AY + ASK_H - 20)
        q.click(40, 420)
        q.mouse_goto(W // 2, AY - 40)
        time.sleep(1)
        check("a click beside the buttons answers nothing ('%s' still asked)"
              % question(q)[0],
              question(q)[0] == "Shut down the computer?" and
              q.proc.poll() is None)
        seen = len(q.serial())
        typed(q, "x")
        q.sendkey("esc")
        time.sleep(1)
        # A key that got past the card would reach the kernel's shell,
        # which echoes it and runs nothing until Enter: the echo, a lone
        # "x", is what would show ("Unknown command" never could, and is
        # capitalised)
        check("Esc is Cancel, and the key before it went nowhere",
              question(q)[0] == "" and q.proc.poll() is None and
              not re.search(r"(?<![\w'])x(?!\w)", q.serial()[seen:]))

        # Lock Screen locks
        pick(q, "Lock Screen")
        said = lock_says(q)
        check("Lock Screen locks ('%s')" % said,
              "to unlock" in said)
        typed(q, "thread\n")
        time.sleep(2)
        q.mouse_goto(600, 300)
        time.sleep(1)
        check("and the password opens it", desktop_unlocked(q))

        # Sleep: asked nothing, and the hand that clicked - the button
        # goes up after the machine is asleep, and the mouse is pushed
        # away - does not wake it. A key pressed later does.
        q.open_menu()
        q.mouse_goto(MENU_X0 + 60, session_y("Sleep"))
        time.sleep(0.6)
        seen = len(q.serial())
        q.mouse_button(True)
        out = q.wait_after(seen, "[acpi] asleep", 20, line=True)
        q.mouse_button(False)
        for _ in range(3):
            q.mouse_move(15, 5)
            time.sleep(0.15)
        time.sleep(3)
        w, h, at = q.screen_raw()
        dark = all(at(x, y) == (0, 0, 0) for x in range(5, w, 40)
                   for y in range(5, h, 40))
        check("Sleep: the machine sleeps, with nothing on the screen (%s)"
              % out.strip()[-40:], "asleep: asked to" in out and dark)
        check("and the hand leaving the mouse does not wake it",
              "awake" not in q.serial()[seen:])
        q.sendkey("a")
        out = q.wait_after(seen, "[acpi] awake", 20, line=True)
        end = time.time() + 10
        lit = False
        while time.time() < end and not lit:
            time.sleep(0.5)
            _, _, at = q.screen_raw()
            lit = at(w // 2, h // 2) != (0, 0, 0)
        check("a key wakes it, and the desktop is back, not locked and with "
              "no question on it (%s)" % out.strip()[-60:],
              "awake: somebody is here" in out and lit and
              desktop_unlocked(q) and question(q)[0] == "")
        q.mouse_home()                  # (it was pushed, not led)

        # Log Out: the programs end and the profile locks
        q.click_desktop()
        q.type_line("run gclock")
        time.sleep(3)
        q.mouse_goto(600, 300)
        time.sleep(1)
        check("before: a program is open (1 window in the dock)",
              q.dock_windows() == 1)
        pick(q, "Log Out...")
        q.sendkey("ret")
        time.sleep(2)
        said = lock_says(q)
        check("Enter logs out, and the lock says it is a log in ('%s')"
              % said, "Enter signs in" in said and not desktop_unlocked(q))
        name = lock_profile(q)
        check("the logged-out screen shows the saved profile name ('%s')"
              % name, name == "Test Admin")
        typed(q, "thread\n")
        time.sleep(2)
        q.mouse_goto(600, 300)
        time.sleep(1)
        check("logged in again: the program was closed (no windows in the "
              "dock)",
              q.dock_windows() == 0 and desktop_unlocked(q))

        # Restart, for real
        pick(q, "Restart...")
        seen = len(q.serial())
        # The press is the click here, as everywhere on this desktop -
        # and after it there is no machine left to release the button on
        q.mouse_goto(DO_X + ASK_BTN_W // 2, BTN_Y + ASK_BTN_H // 2)
        time.sleep(0.3)
        try:
            q.mouse_button(True)
        except (OSError, RuntimeError):
            pass    # gone before the press was said its second time
        ended = q.wait_exit(timeout=20)
        check("Restart restarts the machine (QEMU ended: %s)" % ended,
              ended and "Restarting" in q.serial()[seen:])
    finally:
        q.close()


def shutdown(slog):
    q = Qemu(KERNEL, INITRD, serial=slog)
    try:
        check("the desktop came up again", q.wait_desktop())
        lay_out(q)
        q.mouse_home()
        pick(q, "Shut Down...")
        seen = len(q.serial())
        q.sendkey("ret")
        ended = q.wait_exit(timeout=20)
        check("Shut Down switches it off (QEMU ended: %s)" % ended,
              ended and "Powering off" in q.serial()[seen:])
    finally:
        q.close()


def main():
    slog = tempfile.mktemp(suffix=".log")
    slog2 = tempfile.mktemp(suffix=".log")
    disk = tempfile.mktemp(suffix=".img")
    with open(disk, "wb") as fh:
        fh.truncate(DISK_SIZE)
    try:
        session(slog, disk)
        shutdown(slog2)
    finally:
        for f in (slog, slog2, disk):
            if os.path.exists(f):
                os.unlink(f)
    return summary()


sys.exit(main())
