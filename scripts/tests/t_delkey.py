#!/usr/bin/env python3
"""ThreadOS smoke test: the Delete key, and the chords of a USB keyboard.

It typed nothing: the keyboard drivers had no code for it, and Files, which
waited for ASCII's own (0x7F), would have heard the key that mutes the
sound - had the desktop not kept that one to itself.

On a desktop, once from a PS/2 keyboard and once from a USB one (the two
have a table each, kernel/kbdmap.c and kernel/hidin.c):

  in the Terminal, the letter the cursor stands on goes, a Polish one with
  both its bytes, and the command that runs is what is left; at the end of
  the line nothing goes - Backspace's letter least of all
  in Files, it asks the question the Trash button asks, Esc keeps the file,
  and Enter moves it, by what the kernel's own shell finds
  Ctrl+Alt+Delete there asks nothing

and with the PS/2 one, in the Editor: a letter in the middle of a line; at
a line's end, the line below comes up; at the end of the text nothing;
Ctrl+Z puts it back; and the file is what the shell reads off the disk.

With the USB one, the keys that say something to the desktop, which PS/2's
table had and the USB one did not: Alt+Tab to the other window, Ctrl+Insert
and Shift+Insert to carry a line from one to the other, Ctrl+Alt with an
arrow to the next desktop and back, Print Screen, and Alt+F4 - with which
both keyboards close the Terminal here.

What the key does in Code, in Notes and in Files under Weave is checked
where those are (t_gcode, t_notes, t_filesweave), and that the sound's key
still works in t_session and t_island.

Run on its own or through scripts/run_tests.py.
"""

import os
import sys
import tempfile
import time

sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
from ptest import *          # noqa: F401,F403
from ptest import check, summary, _kernel_define

ED = "user/gedit.c"
# The only window, in slot 2 of the cascade, and its content
X, Y = 94, 54
CX, CY = X + 1, Y + CONTENT_DY


def until(read, good, timeout=15):
    end = time.time() + timeout
    got = read()
    while not good(got) and time.time() < end:
        time.sleep(0.4)
        got = read()
    return got


def terminal(q, said):
    """The line is read as the program that runs it was given it"""
    q.launch_dock("gterm")
    q.wait_focus(X, Y, timeout=20)
    until(lambda: q.term_rows(CX, CY, TERM_COLS, TERM_ROWS),
          lambda r: any(r), 15)

    def rows():
        return [r.strip() for r in q.term_rows(CX, CY, TERM_COLS, TERM_ROWS)]

    # the letter under the cursor, in the middle
    q.type_line("echo abXcd", enter=False)
    for _ in range(3):
        q.sendkey("left")
    q.sendkey("delete")
    q.sendkey("ret")
    got = until(rows, lambda r: "abcd" in r)
    said("abcd" in got, "in the Terminal, Delete takes the letter the cursor "
         "is on (%s)" % [r for r in got if r][-3:])

    # one of two bytes, and then its neighbour
    q.type_line("echo k", enter=False)
    q.sendkey("alt_r-l")
    q.type_line("QRS", enter=False)
    for _ in range(4):
        q.sendkey("left")
    q.sendkey("delete")
    q.sendkey("delete")
    q.sendkey("ret")
    got = until(rows, lambda r: "kRS" in r)
    said("kRS" in got, "a Polish letter goes whole, and the next press takes "
         "the next (%s)" % [r for r in got if r][-3:])

    # nothing after the cursor: nothing goes
    q.type_line("echo wxyz", enter=False)
    q.sendkey("delete")
    q.sendkey("delete")
    q.sendkey("ret")
    got = until(rows, lambda r: "wxyz" in r)
    said("wxyz" in got, "at the end of the line there is nothing to take (%s)"
         % [r for r in got if r][-3:])
    q.sendkey("alt-f4")
    left = until(lambda: q.window_title(X, Y), lambda t: not t)
    said(not left, "Alt+F4 closes it (%s)" % left)
    q.n_win -= 1


def chords(q, said):
    """A Terminal, and an Editor in front of it"""
    q.launch_dock("gterm")
    q.wait_focus(X, Y, timeout=20)
    q.launch_dock("gedit")
    ex, ey = X + 12, Y + 12
    said(q.wait_focus(ex, ey, timeout=20), "two windows, the Editor in front")
    time.sleep(1)
    q.type_line("carried over", enter=False)
    q.sendkey("ctrl-insert")
    q.sendkey("alt-tab")
    said(q.wait_focus(X, Y, timeout=10), "Alt+Tab: the Terminal is in front")
    q.type_line("echo ", enter=False)
    q.sendkey("shift-insert")
    q.sendkey("ret")
    got = until(lambda: [r.strip() for r in
                         q.term_rows(CX, CY, TERM_COLS, TERM_ROWS)],
                lambda r: "carried over" in r)
    said("carried over" in got, "the line Ctrl+Insert took, Shift+Insert puts "
         "there (%s)" % [r for r in got if r][-3:])

    q.sendkey("ctrl-alt-right")
    gone = until(lambda: q.window_title(X, Y), lambda t: not t)
    said(not gone, "Ctrl+Alt+Right: a desktop with no window on it")
    q.sendkey("ctrl-alt-left")
    back = until(lambda: q.window_title(X, Y), bool)
    said(back.startswith("Terminal"), "Ctrl+Alt+Left: back to them (%s)" % back)

    q.sendkey("print")
    q.click_desktop()
    end = time.time() + 40
    listing = ""
    while time.time() < end and "shot1.psc" not in listing:
        time.sleep(1)
        listing = q.command("fls", "Used:", timeout=10)
    said("shot1.psc" in listing, "Print Screen saves what is on the screen")


def files(q, said):
    q.click_desktop()
    q.command("write doomed.txt gone", "doomed.txt", timeout=15)
    q.type_line("run gfiles /home/admin")
    until(lambda: q.window_title(X, Y), lambda t: t.endswith("/home/admin"), 20)

    def names():
        return [r[0] for r in q.gfiles_rows(CX, CY)]
    got = until(names, lambda n: "doomed.txt" in n)
    said("doomed.txt" in got, "Files shows a file (%s)" % got)
    if "doomed.txt" not in got:
        return
    q.click(CX + GFILES_ROW_X, CY + gfiles_row_y(got.index("doomed.txt")))
    q.mouse_goto(600, 430)

    def question():
        return q.ug_question(CX, CY, GFILES_H)

    q.sendkey("ctrl-alt-delete")
    time.sleep(2)
    said(question() == "", "Ctrl+Alt+Delete asks for no file ('%s')"
         % question())

    q.sendkey("delete")
    asked = until(question, bool)
    said("Move" in asked and "doomed.txt" in asked,
         "Delete asks what the Trash button asks ('%s')" % asked)
    q.sendkey("esc")
    gone = until(question, lambda s: not s)
    said(gone == "" and "doomed.txt" in names(), "Esc keeps the file")

    q.sendkey("delete")
    until(question, bool)
    q.sendkey("ret")
    left = until(names, lambda n: "doomed.txt" not in n)
    said("doomed.txt" not in left, "Enter moves it: it is off the list (%s)"
         % left)
    q.click(*light_xy(X, Y, 0))
    q.wait_serial("[gfiles] done", timeout=15)
    q.click_desktop()
    old = q.command("cat /home/admin/doomed.txt", ["there is no file", "gone"],
                    timeout=15, line=True)
    new = q.command("cat /home/admin/.Trash/doomed.txt",
                    ["there is no file", "gone"], timeout=15, line=True)
    said("there is no file" in old and "gone" in new.split("\n", 1)[-1],
         "and in the Trash, by the kernel's shell")


def editor(q, said):
    pad, row_h = _kernel_define(ED, "PAD"), _kernel_define(ED, "ROW_H")
    ch, status_h = _kernel_define(ED, "H0"), _kernel_define(ED, "STATUS_H")

    def page(n=4):
        got = q.read_cells(CX + _kernel_define(ED, "TEXT_X"), CY + pad, 30, n,
                           cell=_kernel_define(ED, "CELL"), row_h=row_h,
                           base=_kernel_define(ED, "TEXT_BASE"),
                           px=_kernel_define(ED, "TEXT_PX"))
        return [r.rstrip() for r in got]

    def holds(want):
        got = until(lambda: page(len(want)), lambda r: r == want)
        return got == want, got

    q.launch_dock("gedit")
    q.wait_focus(X, Y, timeout=20)
    q.click(CX + 200, CY + 100)
    q.mouse_goto(600, 430)
    q.type_line("one two")
    q.type_line("three")
    q.type_line("four", enter=False)
    ok, got = holds(["one two", "three", "four"])
    said(ok, "in the Editor, three lines (%s)" % got)

    q.sendkey("delete")
    q.sendkey("up")
    q.sendkey("up")
    q.sendkey("home")
    for _ in range(3):
        q.sendkey("right")
    q.sendkey("delete")
    ok, got = holds(["onetwo", "three", "four"])
    said(ok, "Delete takes the letter after the caret, and at the end of the "
         "text it took none (%s)" % got)
    q.sendkey("end")
    q.sendkey("delete")
    ok, got = holds(["onetwothree", "four", ""])
    said(ok, "at a line's end the next one comes up (%s)" % got)
    q.type_line("-", enter=False)
    ok, got = holds(["onetwo-three", "four", ""])
    said(ok, "and the caret stays where they met (%s)" % got)
    for _ in range(3):
        q.sendkey("ctrl-z")
    ok, got = holds(["one two", "three", "four"])
    said(ok, "Ctrl+Z puts it all back (%s)" % got)

    # (undoing leaves the caret after the letter it put back)
    q.sendkey("home")
    q.sendkey("delete")
    q.sendkey("ctrl-s")
    time.sleep(1)
    q.type_line("edited.txt")
    base = CY + ui_font_baseline_in(11, ch - status_h, status_h)
    until(lambda: q.read_ui(CX + 10, base, 300, px=11, face="sans",
                            fg=theme("dark")["app_text"]),
          lambda s: "edited.txt" in s and "edited.txt*" not in s)
    q.sendkey("alt-f4")
    until(lambda: q.window_title(X, Y), lambda t: not t)
    q.click_desktop()
    out = q.command("cat /home/admin/edited.txt", ["four", "there is no file"],
                    timeout=15, line=True).replace("\r", "")
    said("ne two\nthree\nfour" in out and "one two" not in out,
         "the file on the disk is what was left (%r)" % out[-60:])


def machine(what, usbkbd):
    print("--- %s ---" % what)

    def said(ok, text):
        check("%s: %s" % (what, text), ok)

    disk = tempfile.mktemp(suffix=".img")
    slog = tempfile.mktemp(suffix=".log")
    with open(disk, "wb") as f:
        f.truncate(16 * 1024 * 1024)
    try:
        q = Qemu(KERNEL, INITRD, disk, serial=slog, usbkbd=usbkbd)
        try:
            check("%s: the desktop came up" % what, q.wait_desktop())
            q.mouse_home()
            terminal(q, said)
            files(q, said)
            (chords if usbkbd else editor)(q, said)
        finally:
            q.close()
    finally:
        for f in (disk, slog):
            if os.path.exists(f):
                os.unlink(f)


def main():
    machine("a PS/2 keyboard", False)
    machine("a USB keyboard", "xhci")
    return summary()


if __name__ == "__main__":
    sys.exit(main())
