#!/usr/bin/env python3
"""ThreadOS: the first start (kernel/welcome.c), step by step.

A fresh disk starts in five steps on the whole screen - the language
and the keyboard, a network, the profile, the desktop's style, and what
was chosen - and only the last makes anything: the account, and the
settings written with it. Read off the screen where kernel/welcome.c
puts each thing (its #defines), on the design's 1440 x 900 and once on
800 x 600, where the smaller measures are used.

- the language changes every word at once, and the keyboard what Right
  Alt types in the field under it: ą with the Polish keyboard, a with
  the US one;
- the network step lists the networks 'wifi test' records (the boot
  word 'wifitest' puts them there: no shell can be reached before the
  first start is done) and opens a row's password under it, with the
  rows below moved down rather than covered; a join with no card says
  why it did not happen;
- the login follows the profile's name until it is typed over; two
  passwords that differ are said to, and stop Continue;
- the thread and the light are seen at once (the step's knot, the
  preview), the style on the button, and every choice in the summary,
  where Change goes back to its step;
- Start makes the account with all of it, and the next boot has every
  choice in its settings and no first start.
"""

import os
import sys
import tempfile
import time

sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
from ptest import *          # noqa: F401,F403
from ptest import check, summary

SW, SH = 1440, 900
CHARS = UiFont.CHARSET + POLISH
WHITE = (0xFF, 0xFF, 0xFF)


def M(name, w=SW, h=SH):
    return welcome_measure(name, w, h)


def centred(q, text, cx, base, px, face, fg, screen=None):
    """A text the first start centres on cx, as it is read there"""
    wd = ui_text_width(text, px, face)
    x0 = cx - wd // 2 - 8
    return q.find_ui(x0, x0 + wd + 16, base, px=px, face=face, fg=fg,
                     screen=screen, charset=CHARS)


def at_pen(q, text, x, base, px, face, fg, screen=None):
    """A text the first start begins at x, as it is read there"""
    wd = ui_text_width(text, px, face)
    return q.find_ui(x - 4, x + wd + 12, base, px=px, face=face, fg=fg,
                     screen=screen, charset=CHARS)


def wait_text(read, want, timeout=20):
    deadline = time.time() + timeout
    got = ""
    while time.time() < deadline:
        try:
            got = read()
            if want in got:
                return got
        except Exception:
            pass
        time.sleep(0.3)
    return got


def wait_loom(q, timeout=30):
    """Weave's desktop on the screen"""
    end = time.time() + timeout
    while time.time() < end:
        if q.loom_up(*q.screen_raw()):
            return True
        time.sleep(0.5)
    return False


def step_label(q, i, text, current):
    sw = M("WZ_STEP_W")
    col = sw // 5
    cx = (SW - sw) // 2 + col * i + col // 2
    return centred(q, text, cx, M("WZ_STEP_Y") + M("WZ_STEP_BASE"),
                   M("WZ_STEP_PX"), "interb" if current else "inter",
                   WHITE if current else welcome_rgb("C_FAINT"))


def try_field(q):
    """What the field under the keyboard holds"""
    cw = M("WZ_COL")
    y = (M("WZ_HERO_TOP") + M("WZ_LANG_H") + M("WZ_GAP") + M("WZ_KBD_H") +
         M("WZ_GAP"))
    fy = y + M("WZ_LABEL_DY")
    base = ui_font_baseline_in(M("WZ_TEXT_PX"), fy, M("WZ_FIELD_H"))
    return q.read_ui((SW - cw) // 2 + 12, base, width=cw - 30,
                     px=M("WZ_TEXT_PX"), face="inter",
                     fg=welcome_rgb("C_TEXT"), charset=CHARS)


def net_card():
    return (SW - M("WZ_NET_W")) // 2, M("WZ_TOP")


def net_row_text(q, text, row_top, fg="C_TEXT"):
    x, _ = net_card()
    base = ui_font_baseline_in(M("WZ_ROW_PX"), row_top, M("WZ_NET_ROW"))
    return at_pen(q, text, x + 62, base, M("WZ_ROW_PX"), "inter",
                  welcome_rgb(fg))


def you_form():
    fw, gap, pw = M("WZ_FORM_W"), M("WZ_FORM_GAP"), M("WZ_PREVIEW_W")
    return (SW - (fw + gap + pw)) // 2, M("WZ_TOP"), (fw - 14) // 2


def login_field(q, text):
    x, y, half = you_form()
    fy = y + M("WZ_LABEL_DY")
    base = ui_font_baseline_in(M("WZ_TEXT_PX"), fy, M("WZ_FIELD_H"))
    return at_pen(q, text, x + half + 14 + 12, base, M("WZ_TEXT_PX"),
                  "inter", welcome_rgb("C_TEXT"))


def password_line(q, text, fg):
    """The line under the passwords: how they stand"""
    x, y, _ = you_form()
    row = M("WZ_LABEL_DY") + M("WZ_FIELD_H") + M("WZ_FIELD_GAP")
    base = y + 2 * row + 12
    return at_pen(q, text, x + 14, base, M("WZ_NOTE_PX"), "inter",
                  welcome_rgb(fg))


def button_label(q, labels, which):
    """The text of one of the buttons along the bottom, given all of
    them as (label, primary) - they are centred together"""
    px, bh = M("WZ_BTN_PX"), M("WZ_BTN_H")
    widths = [ui_text_width(t, px, "interb") +
              2 * (M("WZ_BTN_PAD") if primary else M("WZ_BTN_PAD2"))
              for t, primary in labels]
    gap = M("WZ_BTN_GAP")
    x = (SW - (sum(widths) + gap * (len(labels) - 1))) // 2
    for i in range(which):
        x += widths[i] + gap
    text, primary = labels[which]
    tw = ui_text_width(text, px, "interb")
    y = SH - M("WZ_BTN_BOTTOM") - bh
    return at_pen(q, text, x + (widths[which] - tw) // 2,
                  ui_font_baseline_in(px, y, bh), px,
                  "interb" if primary else "inter",
                  WHITE if primary else welcome_rgb("C_TEXT"))


def summary_box():
    sw, kw, kg = M("WZ_SUM_W"), M("WZ_KNOW_W"), M("WZ_KNOW_GAP")
    return (SW - (sw + kg + kw)) // 2, M("WZ_DONE_TOP"), sw


def summary_value(q, row, text):
    x, y, _ = summary_box()
    rh = M("WZ_SUM_ROW")
    mid = y + M("WZ_SUM_PAD") + row * rh + rh // 2
    return at_pen(q, text, x + 44, mid + M("WZ_SUM_PX") + 1, M("WZ_SUM_PX"),
                  "interb", welcome_rgb("C_TEXT"))


def wait_log(q, text, timeout=30):
    deadline = time.time() + timeout
    while time.time() < deadline:
        if text in q.serial():
            return True
        time.sleep(0.3)
    return False


def first_boot(q):
    q.wait_serial("The desktop is starting", timeout=90)
    check("a fresh disk starts in the first start, in English",
          q.wait_welcome_heading("Welcome to ThreadOS", "hero", timeout=60))
    check("the steps are named along the top, the first one current",
          "Language" in step_label(q, 0, "Language", True) and
          "Ready" in step_label(q, 4, "Ready", False))

    # --- the language and the keyboard ---
    q.sendkey("right")
    check("Polski changes the words at once",
          q.wait_welcome_heading("Witamy w ThreadOS", "hero", timeout=15))
    check("... the steps' names too",
          "Język" in wait_text(lambda: step_label(q, 0, "Język", True),
                               "Język", 10))
    q.sendkey("tab")
    q.sendkey("tab")
    q.type_line("x", enter=False)
    q.sendkey("alt_r-a")
    got = wait_text(lambda: try_field(q), "xą", 10)
    check("with the Polish keyboard Right Alt and a type ą (%r)" % got,
          "xą" in got)
    for _ in range(3):              # Continue, the language, the keyboard
        q.sendkey("tab")
    q.sendkey("left")               # US
    q.sendkey("tab")
    q.sendkey("alt_r-a")
    got = wait_text(lambda: try_field(q), "xąa", 10)
    check("with the US keyboard the same keys type a (%r)" % got,
          "xąa" in got and "xąą" not in got)
    q.sendkey("ret")
    check("Enter goes on, in the language chosen",
          q.wait_welcome_heading("Połącz się z siecią", timeout=15))
    q.sendkey("esc")
    check("Escape goes back a step",
          q.wait_welcome_heading("Witamy w ThreadOS", "hero", timeout=15))
    q.sendkey("left")
    check("English again", q.wait_welcome_heading("Welcome to ThreadOS",
                                                  "hero", timeout=15))
    q.sendkey("ret")
    check("the second step: a network",
          q.wait_welcome_heading("Connect to a network", timeout=15))

    # --- a network ---
    x, y = net_card()
    got = wait_text(lambda: at_pen(
        q, "Cable: connected", x + 50,
        ui_font_baseline_in(M("WZ_ROW_PX"), y, M("WZ_NET_CABLE")),
        M("WZ_ROW_PX"), "inter", welcome_rgb("C_TEXT")),
        "Cable: connected", 40)
    check("the cable's row says it is connected (%r)" % got,
          "Cable: connected" in got)
    rows = y + M("WZ_NET_CABLE") + M("WZ_NET_HEAD")
    rh = M("WZ_NET_ROW")
    check("the recorded networks are listed, the loudest first",
          "ThreadOS-Test" in net_row_text(q, "ThreadOS-Test", rows) and
          "Guest" in net_row_text(q, "Guest", rows + rh))
    check("... and the one that hides its name says so",
          "Hidden network" in net_row_text(q, "Hidden network",
                                           rows + 2 * rh, "C_DIM"))
    q.sendkey("down")
    q.sendkey("ret")
    opened = rows + rh
    fy = opened + M("WZ_NET_OPEN") - 12 - M("WZ_FIELD_H")
    label = "Password for ThreadOS-Test"
    got = wait_text(lambda: at_pen(q, label, x + 62, fy - 7,
                                   M("WZ_LABEL_PX"), "inter",
                                   welcome_rgb("C_SUB")), label, 10)
    check("Enter opens the row with its password under it (%r)" % got,
          label in got)
    check("... and the rows below move down, not under it",
          "Guest" in net_row_text(q, "Guest", opened + M("WZ_NET_OPEN")))
    q.type_line("secret12", enter=False)
    q.sendkey("ret")
    said = "Not joined: there is no Wi-Fi card in this machine"
    got = wait_text(lambda: at_pen(q, said, x + 62,
                                   opened + M("WZ_NET_OPEN") + 14,
                                   M("WZ_NOTE_PX"), "inter",
                                   welcome_rgb("C_DANGER_TEXT")), said, 15)
    check("a join with no card says why it did not happen (%r)" % got,
          said in got)
    check("... in a line of its own, the rows below moved down again",
          "Guest" in net_row_text(q, "Guest",
                                  opened + M("WZ_NET_OPEN") + 22))
    q.sendkey("esc")                # the row closes
    q.sendkey("tab")                # Back
    q.sendkey("tab")                # Skip for now
    q.sendkey("ret")
    check("Skip for now goes on to the profile",
          q.wait_welcome_heading("Make it yours", timeout=15))

    # --- the profile ---
    q.type_line("Ada Lovelace", enter=False)
    check("the login follows the profile's name",
          "adalovelace" in wait_text(lambda: login_field(q, "adalovelace"),
                                     "adalovelace", 10))
    q.sendkey("tab")
    q.type_line("ada", enter=False)
    got = wait_text(lambda: login_field(q, "ada"), "ada", 10)
    check("typing into it replaces what was made (%r)" % got,
          "ada" in got and "adalovelace" not in got)
    q.sendkey("tab")
    q.type_line("thread", enter=False)
    q.sendkey("tab")
    q.type_line("threax", enter=False)
    check("two passwords that differ are said to",
          "The two do not match" in wait_text(
              lambda: password_line(q, "The two do not match",
                                    "C_DANGER_TEXT"),
              "The two do not match", 10))
    q.sendkey("ret")
    check("... and Continue is refused",
          wait_log(q, "[welcome] the profile is not ready", 10) and
          "The two passwords do not match." in wait_text(
              lambda: password_line(q, "The two passwords do not match.",
                                    "C_DANGER_TEXT"),
              "The two passwords do not match.", 10))
    q.sendkey("backspace")
    q.type_line("d", enter=False)
    check("the same two say so",
          "The two match" in wait_text(
              lambda: password_line(q, "The two match", "C_GOOD_TEXT"),
              "The two match", 10))
    q.sendkey("tab")                # the thread
    for _ in range(4):
        q.sendkey("right")          # Woad, Weld, Saffron, Madder
    q.sendkey("tab")                # the light
    q.sendkey("right")              # Linen
    time.sleep(1)
    w, h, at = q.screen_raw()
    sw = M("WZ_STEP_W")
    knot = ((SW - sw) // 2 + (sw // 5) * 2 + sw // 10,
            M("WZ_STEP_Y") + M("WZ_STEP_DOT") // 2)
    madder = LOOK["DYE_MADDER_N"]
    check("the thread chosen is the thread of the steps at once (%s)"
          % (at(*knot),),
          at(*knot) == ((madder >> 16) & 0xFF, (madder >> 8) & 0xFF,
                        madder & 0xFF))
    fx, fy0, _ = you_form()
    corner = (fx + M("WZ_FORM_W") + M("WZ_FORM_GAP") + 24, fy0 + 24)
    check("the light chosen is the preview's at once (%s)" % (at(*corner),),
          at(*corner) == (0xE6, 0xE1, 0xD6))
    q.sendkey("ret")
    check("the fourth step: the desktop's style",
          q.wait_welcome_heading("How should your desktop work?",
                                 timeout=15))

    # --- the style ---
    labels = [("Back", False), ("Continue with Weave", True)]
    got = wait_text(lambda: button_label(q, labels, 1),
                    "Continue with Weave", 10)
    check("ThreadOS's own style is the one chosen until another is (%r)"
          % got, "Continue with Weave" in got)
    q.sendkey("left")               # Taskbar
    labels = [("Back", False), ("Continue with Taskbar", True)]
    got = wait_text(lambda: button_label(q, labels, 1),
                    "Continue with Taskbar", 10)
    check("the button says which style it goes on with (%r)" % got,
          "Continue with Taskbar" in got)
    q.sendkey("ret")
    check("the last step greets the profile by its name",
          q.wait_welcome_heading("All set, Ada Lovelace", "done",
                                 timeout=15))

    # --- what was chosen ---
    for row, want in enumerate(["English · US", "Cable",
                                "Ada Lovelace (ada), with a password",
                                "Madder · Linen", "Taskbar"]):
        got = wait_text(lambda: summary_value(q, row, want), want, 10)
        check("the summary has %r (%r)" % (want, got), want in got)
    sx, sy, sw = summary_box()
    rh = M("WZ_SUM_ROW")
    q.mouse_home()
    q.click(sx + sw - 40, sy + M("WZ_SUM_PAD") + 4 * rh + rh // 2)
    check("Change goes back to its step",
          q.wait_welcome_heading("How should your desktop work?",
                                 timeout=15))
    q.sendkey("left")               # Bar and dock
    q.sendkey("ret")
    q.wait_welcome_heading("All set, Ada Lovelace", "done", timeout=15)
    check("... and the summary has the new choice",
          "Bar and dock" in wait_text(
              lambda: summary_value(q, 4, "Bar and dock"), "Bar and dock",
              10))
    q.sendkey("ret")
    check("Start makes the account with every choice",
          wait_log(q, "[welcome] made ada: language en, keyboard us, "
                   "thread madder, light light, style mac", 60))
    check("... and the desktop takes the style chosen",
          q.wait_style("Mac", 30))
    time.sleep(1)
    check("the first start is gone",
          "All set" not in q.welcome_heading("All set, Ada Lovelace",
                                             "done"))


def main():
    disk = tempfile.mktemp(suffix=".img")
    log = tempfile.mktemp(suffix=".log")
    small_disk = tempfile.mktemp(suffix=".img")
    small_log = tempfile.mktemp(suffix=".log")
    for path in (disk, small_disk):
        with open(path, "wb") as fh:
            fh.truncate(16 * 1024 * 1024)
    try:
        print("--- the first start on 1440 x 900 ---")
        q = Qemu(KERNEL, INITRD, disk, serial=log, edid=(SW, SH),
                 append="wifitest")
        try:
            first_boot(q)
        finally:
            q.close()

        print("--- the next boot ---")
        q = Qemu(KERNEL, INITRD, disk, serial=log, append=TEXT_MODE)
        try:
            q.wait_serial("thread64>", timeout=90)
            out = q.command("set", "usage:", timeout=30)
            for line in ("language = en", "keyboard = us",
                         "thread = madder", "theme = light",
                         "layout = mac"):
                check("the settings keep '%s'" % line, line in out)
        finally:
            q.close()

        print("--- the first start on 800 x 600 ---")
        q = Qemu(KERNEL, INITRD, small_disk, serial=small_log)
        try:
            q.wait_serial("The desktop is starting", timeout=90)
            check("on 800 x 600 it opens with the smaller measures",
                  q.wait_welcome_heading("Welcome to ThreadOS", "hero",
                                         timeout=60))
            seen = q.drive_welcome("Test Admin", "admin", "thread",
                                   style="weave")
            check("... and Enter alone, the profile aside, takes it to a "
                  "desktop in the Weave style",
                  seen and
                  wait_log(q, "[welcome] made admin: language en, keyboard "
                           "pl, thread indigo, light dark, style weave", 60)
                  and wait_loom(q) and
                  "[desktop] the Mac style" not in q.serial())
        finally:
            q.close()
    finally:
        for path in (disk, log, small_disk, small_log):
            if os.path.exists(path):
                os.unlink(path)
    return summary()


sys.exit(main())
