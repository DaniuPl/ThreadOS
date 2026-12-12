#!/usr/bin/env python3
"""ThreadOS smoke test: the programs in the dock come from a file.

Nine programs, decided when the kernel was built. Adding one meant
editing kernel/desktop.c and building a kernel - which is the same as
saying that a person cannot add one.

The list is now a file on the disk, one line per icon:

    program  caption  picture-number

and nothing else. Plain text like everything else the system keeps: it
can be read with 'cat' and BUILT ON THE MACHINE ITSELF, with the shell
in the terminal and the redirections it already had -

    echo gterm Terminal 4 > /desktop.icons
    echo gweb Internet 5 >> /desktop.icons

which is what this test does, because a format nobody on the machine
can produce is a format for somebody else's machine. It is the
administrator's file (kernel/fs.c, system_file()): the desktop starts
what it names for whoever clicks a tile, an administrator included, so
the test signs in as one first.

What is checked: the file is really read (the kernel says so and the
dock has as many programs as the file has lines, with the names and
pictures the file gave them), the tiles still WORK (clicking one starts
its program), and a machine whose file says nothing usable keeps the
programs it was born with - a dock with nothing in it is a machine with
nothing to click, and no broken line should be able to do that.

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
from ptest import check, summary, font8x8

def picture_of(at, g, k):
    """The inside of the k-th tile in the dock"""
    tx, ty = g["tiles"][k]
    t = g["tile"]
    return tuple(at(tx + i, ty + j) for j in range(3, t - 3)
                 for i in range(3, t - 3))


def dock_captions():
    """The names of the programs in a dock nobody configured, in order
    (kernel/desktop.c's icons[])"""
    full = os.path.join(os.path.dirname(os.path.dirname(os.path.dirname(
        os.path.abspath(__file__)))), "kernel", "desktop.c")
    with open(full) as fh:
        body = re.search(r"icons\[ICON_MAX\] = \{(.*?)\n\};", fh.read(),
                         re.S).group(1)
    return re.findall(r'\{"([^"]+)", ', body)


def write_list(q, lines):
    """Builds the file with the ring 3 shell - '>' for the first line
    and '>>' for the rest, exactly as a person would."""
    q.type_line("run ush64")
    q.wait_serial("ush64$", timeout=20)
    for i, line in enumerate(lines):
        q.command("echo %s %s %d" % (line[0], line[1], line[2]) +
                  (" > " if i == 0 else " >> ") + "/desktop.icons",
                  "ush64$", timeout=15)
    q.command("exit", "[ush64] done", timeout=15)


def sign_in(q):
    q.wait_serial("thread64>", timeout=60)
    q.command("login admin", "password:", timeout=20)
    q.command("thread", "logged in as admin", timeout=20)


def main():
    disk = tempfile.mktemp(suffix=".img")
    with open(disk, "wb") as f:
        f.truncate(16 * 1024 * 1024)
    slog = tempfile.mktemp(suffix=".log")
    wanted = [("gterm", "Terminal", 4),
              ("gweb", "Internet", 5),
              ("gsettings", "Settings", 6)]

    try:
        q = Qemu(KERNEL, INITRD, disk, append=TEXT_MODE, serial=slog)
        try:
            sign_in(q)
            write_list(q, wanted)

            shown = q.command("cat /desktop.icons", "gsettings", timeout=30,
                              line=True)
            for app, label, art in wanted:
                check("the file has a line for '%s'" % app,
                      "%s %s %d" % (app, label, art) in shown)

            q.type_line("desktop")
            # Started from the console, the desktop picks a mode of its
            # own - measured, not assumed
            check("the desktop came up", q.wait_desktop())
            sw, sh = q.size()
            q.mouse_home()
            q.mouse_goto(560, 300)
            time.sleep(2)

            log = q.serial()
            check("the kernel read the icon list and says how many",
                  "icons from the file 'desktop.icons': 3" in log)

            check("the desktop starts with no application windows",
                  q.dock_windows(n_l=3) == 0)

            for k, (app, label, art) in enumerate(wanted):
                got = q.dock_hint(k, n_l=3)
                check("tile %d carries the name from the file ('%s')"
                      % (k, got), got == label)
            q.mouse_goto(560, 300)
            time.sleep(1.5)

            g = dock_geom(n_l=3, w=sw, h=sh)
            w, h, at = q.screen_raw()
            pics = [picture_of(at, g, k) for k in range(3)]
            check("and each has a different picture",
                  pics[0] != pics[1] and pics[1] != pics[2] and
                  pics[0] != pics[2])

            # The tiles still do what they are for
            q.click(*dock_tile(0, n_l=3, w=sw, h=sh))
            q.mouse_goto(560, 300)
            title = ""
            end = time.time() + 15
            while time.time() < end and not title.startswith("Terminal"):
                time.sleep(0.5)
                title = q.window_title(94, 54)
            check("a click on a tile from the file starts its program "
                  "('%s', %d window in the dock)"
                  % (title, q.dock_windows(n_l=3)),
                  title.startswith("Terminal") and q.dock_windows(n_l=3) == 1)
        finally:
            q.close()

        # --- a list that says nothing usable ---------------------------
        print("--- a file with no sensible lines ---")
        slog2 = tempfile.mktemp(suffix=".log")
        q2 = Qemu(KERNEL, INITRD, disk, append=TEXT_MODE, serial=slog2)
        try:
            sign_in(q2)
            # A file with nothing in it but a comment: the lines that
            # do not parse are passed over, and what is left is nothing
            # Its answer, to the end of the line: signed in as admin, the
            # prompt after it is 'thread64#' and never 'thread64>'
            out = q2.command("write /desktop.icons #only-a-comment",
                             "write: ", timeout=30, line=True)
            check("the list is written over (%s)" % out.strip()[-40:],
                  "written" in out)
            q2.type_line("desktop")
            check("the desktop came up again", q2.wait_desktop())
            q2.mouse_home()
            q2.mouse_goto(560, 300)
            time.sleep(2)

            check("the dock comes back to its own programs, no windows "
                  "among them", q2.dock_windows() == 0)
            # The first and the last tile where a dock of all of them
            # has them, with the names they were born with
            usual = dock_captions()
            ends = (q2.dock_hint(0), q2.dock_hint(DOCK_N - 1))
            check("and they are the usual ones, all %d of them (%s)"
                  % (DOCK_N, ends), ends == (usual[0], usual[-1]))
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
