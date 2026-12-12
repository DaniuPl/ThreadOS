#!/usr/bin/env python3
"""ThreadOS smoke test: the terminal in a window.

What was there before ran one command and drew what it printed. Every
command wiped out the one before it, the window was 240x150 whatever
the person did with it, there was no cursor, no history, no way back to
what had scrolled past and no way to change directory. It proved that a
program in ring 3 can start another one and read its output. It was not
a terminal.

A terminal is a session, and that is what is checked here - by READING
the window. Every assertion below decodes the pixels of the terminal's
window through the same 8x8 font the kernel draws with, so what is
tested is what a person would see, not what the program believes:

  the prompt and the command are echoed, and stay above the next one
  the output appears under its own command, in order
  the arrows bring back what was typed before
  the cursor can be moved and typing inserts where it stands
  'cd' changes the directory AND the prompt
  'a | b' is a pipe, and the right-hand side's output is what is shown
  a program that does not exist says so instead of doing nothing
  PgUp goes back to what scrolled away, and says that it did
  the window's size decides how much is visible - maximising it shows
  more lines, because the terminal asked the window and not a constant

Run on its own or through scripts/run_tests.py, which starts all the
groups in parallel.
"""

import os
import re
import sys
import tempfile
import time

sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
from ptest import *          # noqa: F401,F403
from ptest import check, summary

# The window opens in slot 2 - the compositor cascades at (70+12i,
# 30+12i) - and asks for 400x240 of content, so the content starts at
# (95,65). The terminal pads by 4 and puts its rows 10 apart.
WX, WY = 94, 54
CX, CY = WX + 1, WY + CONTENT_DY
PAD, ROW_H = TERM_PAD, TERM_ROW_H
COLS, ROWS = TERM_COLS, TERM_ROWS



def read_rows(q, ox, oy, cols, rows):
    """The terminal's text, read off the screen in the lettering it is
    drawn in: a grid of cells, each read on its own (ptest.read_cells)"""
    return q.read_cells(ox, oy, cols, rows, cell=TERM_CELL, row_h=ROW_H,
                        base=TERM_BASE, px=TERM_PX)


def text(rows):
    return "\n".join(rows)

def command_echo(rows, command):
    return any(row.startswith("/") and any(
        row.split(prompt, 1)[1] == command
        for prompt in ("> ", "# ") if prompt in row) for row in rows)


def wait_for_line(q, want, tries=20, **kw):
    """Waits for a WHOLE line to be exactly that text.

    The command is echoed the moment it is typed and its output arrives
    afterwards - the program runs while the terminal goes on drawing -
    so waiting for a substring can catch the echo and read the screen
    before the output is on it."""
    seen = []
    for _ in range(tries):
        seen = read_rows(q, **kw)
        if any(r == want for r in seen):
            return seen
        time.sleep(0.5)
    return seen


def wait_for_row(q, want, tries=15, **kw):
    """Waits until some row holds the text - the command runs in another
    process, so it is not there the moment Enter is pressed."""
    seen = []
    for _ in range(tries):
        seen = read_rows(q, **kw)
        if any(want in r for r in seen):
            return seen
        time.sleep(0.5)
    return seen


def main():
    disk = tempfile.mktemp(suffix=".img")
    with open(disk, "wb") as f:
        f.truncate(16 * 1024 * 1024)
    slog = tempfile.mktemp(suffix=".log")
    geom = dict(ox=CX + PAD, oy=CY + PAD, cols=COLS, rows=ROWS)

    try:
        q = Qemu(KERNEL, INITRD, disk, serial=slog)
        try:
            check("the desktop came up", q.wait_desktop())
            q.mouse_home()

            q.launch_dock("gterm")                # the "Term" tile
            time.sleep(3)
            q.mouse_goto(CX + 200, CY + 150)
            q.mouse_click()                # focus, so keys go here
            time.sleep(1)
            q.mouse_goto(600, 380)         # the cursor out of the window
            time.sleep(1)

            rows = read_rows(q, **geom)
            check("the terminal opened and says hello",
                  "terminal" in text(rows))
            check("and it shows a prompt with the directory",
                  any(r.startswith("/") and r.rstrip().endswith((">", "#"))
                      for r in rows))

            # --- hardware inventory from the desktop terminal --------
            q.type_line("lspci")
            rows = wait_for_row(q, "class", **geom)
            check("lspci runs from the terminal and prints PCI class IDs",
                  any("class " in r and ":" in r for r in rows))
            q.type_line("hardware")
            rows = wait_for_row(q, "Network devices use class 02", **geom)
            body = text(rows)
            check("hardware is an alias for the PCI inventory",
                  "Network devices use class 02" in body
                  and "[code -1]" not in body)
            q.type_line("ifconfig")
            rows = wait_for_row(q, "Network configuration", **geom)
            body = text(rows)
            check("ifconfig runs from the desktop terminal",
                  "Network configuration" in body
                  and "[code -1]" not in body)

            # --- a command, its echo and its output --------------------
            q.type_line("seq 3")
            rows = wait_for_line(q, "3", **geom)
            body = text(rows)
            check("the command was echoed together with the prompt",
                  command_echo(rows, "seq 3"))
            check("and under it is its output",
                  "1" in rows and "2" in rows and "3" in rows)

            # --- the session stays -------------------------------------
            q.type_line("date")
            rows = wait_for_row(q, "2030-", **geom)
            body = text(rows)
            check("the date is printed (the machine's clock)", "2030-06-13" in body)
            check("and the previous command is STILL above it - a session, "
                  "not one output", command_echo(rows, "seq 3"))

            # --- history ------------------------------------------------
            q.sendkey("up")
            q.sendkey("up")
            time.sleep(1)
            rows = read_rows(q, **geom)
            last = next((r for r in reversed(rows)
                         if command_echo([r], "seq 3")), "")
            check("the up arrow recalls the previous command ('%s')"
                  % last, last.strip().endswith("seq 3"))

            q.sendkey("ret")               # and it can be run again
            # The first run's "3" is on the screen already, and the
            # recalled line, still on the line being edited, is a second
            # "seq 3" before Enter is even taken: what shows that it ran
            # is a second "3" of its own
            rows = []
            for _ in range(20):
                rows = read_rows(q, **geom)
                if rows.count("3") >= 2:
                    break
                time.sleep(0.5)
            check("a recalled command can be run",
                  sum(command_echo([r], "seq 3") for r in rows) >= 2
                  and rows.count("3") >= 2)

            # --- moving inside the line and inserting -------------------
            # 'eq 4' with the cursor sent home and an 's' typed in front
            # of it is 'seq 4' - which only works if the cursor really
            # moves and typing really inserts
            for ch in "eq 4":
                q.sendkey({" ": "spc"}.get(ch, ch))
            q.sendkey("home")
            q.sendkey("s")
            time.sleep(0.5)
            rows = read_rows(q, **geom)
            last = next((r for r in reversed(rows)
                         if command_echo([r], "seq 4")), "")
            check("the cursor went back and the character landed IN THE MIDDLE of the line ('%s')"
                  % last.strip(), last.strip().endswith("seq 4"))
            q.sendkey("ret")
            rows = wait_for_line(q, "4", **geom)
            check("and a command put together that way works", "4" in rows)

            # --- cd changes the directory and the prompt ---------------
            q.type_line("mkdir dir")
            time.sleep(2)
            q.type_line("cd dir")
            rows = wait_for_row(q, "/dir", **geom)
            check("cd changed the directory, and the prompt says so at once",
                  any(r.rstrip().endswith(("/dir>", "/dir#"))
                      for r in rows))
            q.type_line("cd /")
            time.sleep(2)

            # --- a pipe --------------------------------------------------
            # (wc is core's: lines, words, bytes - nine lines of one
            # digit and a newline each)
            q.type_line("seq 9 | wc")
            rows = wait_for_row(q, "18", **geom)
            check("the pipe 'a | b' counts what the left side printed",
                  any(r.split() == ["9", "9", "18"] for r in rows))

            # --- a program that is not there ---------------------------
            q.type_line("nosuchprogram")
            rows = wait_for_row(q, "no such program", **geom)
            check("an unknown program ends with a message, not with silence",
                  "no such program" in text(rows))

            # --- scrolling back ------------------------------------------
            q.type_line("seq 40")
            rows = wait_for_line(q, "40", **geom)
            check("long output ends on the last line",
                  "40" in rows)
            check("and the start of the output scrolled out of the window", "1" not in rows)

            # One PgUp is half a screen, so it takes a few to get back
            # past forty lines of output to the command that made them -
            # how many depends on how tall the window is
            pressed = 0
            for _ in range(10):
                q.sendkey("pgup")
                pressed += 1
                time.sleep(0.6)
                rows = read_rows(q, **geom)
                if command_echo(rows, "seq 3"):
                    break
            check("PgUp goes back to what scrolled away - as far as the first "
                  "the session's commands", command_echo(rows, "seq 3"))
            check("and the terminal says we are not looking at the end",
                  "scrolled back" in text(rows))

            for _ in range(pressed + 2):   # and back down to the end
                q.sendkey("pgdn")
                time.sleep(0.3)
            time.sleep(1)
            rows = read_rows(q, **geom)
            check("PgDn comes back to the end of the session",
                  "40" in rows and "scrolled back" not in text(rows))

            # --- the window's size decides how much is visible ---------
            # The green light zooms; the terminal asks the window for
            # its size, so it must show more lines than before
            before = len([r for r in read_rows(q, **geom) if r])
            q.mouse_goto(*light_xy(WX, WY, 2))
            time.sleep(0.5)
            q.mouse_click()
            time.sleep(3)
            q.mouse_goto(600, 380)
            time.sleep(2)

            w, h, at = q.screen_raw()
            # Zoomed, the window is the room between the bar and the dock
            zh = work_bottom() - BAR_H
            big = dict(ox=1 + PAD, oy=BAR_H + CONTENT_DY + PAD,
                       cols=(w - 2 - 8) // 8,
                       rows=(zh - (TITLE_H + 2) - 8) // ROW_H)
            rows = read_rows(q, **big)
            after = len([r for r in rows if r])
            check("once the window is stretched MORE session lines show "
                  "(%d against %d)" % (after, before), after > before)
            # (36 rows between the bar and the dock: the bottom of what
            # 'seq 40' printed, and the prompt after it)
            check("and it is still the same session - what was printed before "
                  "the resize is in place (%s)" % [r for r in rows if r][-6:],
                  any(r.split()[:1] == ["40"] for r in rows)
                  and any(r.split()[:1] == ["30"] for r in rows))
            # The mouse pointer sits inside the zoomed window and smears
            # noise at the end of the row, so only its start is matched.
            check("the prompt is at the bottom edge of the bigger window (%s)"
                  % rows[-3:],
                  any(re.match(r"/\S*[>#](\s|$)", r) for r in rows[-2:]))

            # Three files for the Tab test, made from the terminal itself:
            # once a desktop session is logged in, keys typed with no window
            # focused no longer reach the kernel's shell, and the terminal
            # runs programs rather than shell commands such as 'write'.
            # (fileio64 writes 'zring3' and reads it back)
            q.type_line("fileio64")
            wait_for_row(q, "match byte for byte", **big)
            for name in ("fileone", "filetwo", "other"):
                q.type_line("cp zring3 " + name)
                time.sleep(1.5)

            # --- Tab finishes what is being typed -----------------------
            # A terminal where a file name has to be typed out in full,
            # correctly, every time is a terminal one types slowly at.
            q.type_line("cat oth", enter=False)
            time.sleep(0.5)
            q.sendkey("tab")
            time.sleep(1.5)
            q.sendkey("ret")
            rows = wait_for_row(q, "written from ring 3", **big)
            check("Tab finishes a name when only one matches "
                  "(cat oth -> other)",
                  any("cat other" in r for r in rows))

            # Two names that start alike: as far as they agree, and the
            # candidates written out - going further would be guessing
            q.type_line("cat file", enter=False)
            time.sleep(0.5)
            q.sendkey("tab")
            time.sleep(2)
            rows = read_rows(q, **big)
            check("with several matches it lists the candidates (%s)"
                  % [r for r in rows if "fileone" in r][:1],
                  any("fileone" in r and "filetwo" in r for r in rows))

            # And what it added is the part they agree on: pressing
            # Enter now runs 'cat file', which has no such file
            q.sendkey("ret")
            time.sleep(2)
            rows = read_rows(q, **big)
            check("and it added only what they share (still 'cat file')",
                  any(row.endswith(("> cat file", "# cat file"))
                      for row in rows))

            # --- and the window says where it stands --------------------
            # The window is zoomed by now, its corner under the bar
            titled = q.window_title(0, BAR_H, SCREEN_W)
            check("the terminal window says which directory it stands in ('%s')"
                  % titled, titled.startswith("Terminal: /"))
        finally:
            q.close()
    finally:
        for f in (disk, slog):
            if os.path.exists(f):
                os.unlink(f)

    return summary()


sys.exit(main())
