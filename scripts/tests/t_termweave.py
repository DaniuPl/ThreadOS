#!/usr/bin/env python3
"""ThreadOS test: Terminal, drawn in Weave, with sessions and the
commands that took a while.

user/gterm.c draws itself as docs/weave/canvas/TermW.dc.html has it
when the style is Weave: the sessions as tabs along its top, each with
its own lines, directory and program; the letters in JetBrains Mono on
a grid; and on the right the commands that took a while. A command
running longer than ten seconds goes onto that list and onto the
shuttle, and a note tells Threads when it ends. On an ext2 disk, on a
screen the size of the design's:

  Term opens in the design's window; 'cd /home/admin/work' and 'cat
  notes.txt' show the note's words under the command, in JetBrains
  Mono; the tab says where the session stands, ~/work
  + opens a second session, which stands where the first did; 'cd
  /tmp' and 'pwd' there say /tmp, and its tab says so; the first tab
  brings the first session back, its lines as they were
  'spin' runs past ten seconds: it is on the list as running; Ctrl+C
  stops it, the list says stopped, and the note riding the shuttle
  says "spin stopped"

Run on its own or through scripts/run_tests.py.
"""

import os
import re
import subprocess
import sys
import tempfile
import time

sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
from ptest import *          # noqa: F401,F403
from ptest import (check, summary, LOOK, _kernel_define, UiFont, rgb)

L = LOOK
SRC = "user/gterm.c"
SW, SH = 1440, 900


def d(name):
    return _kernel_define(SRC, name)


def width(s, face, px):
    f = UiFont.shared(px, face)
    return (sum(f.glyph(c)[0] for c in s) + 63) >> 6


def baseline(top, h, px):
    return top + (h + (px * 73 + 50) // 100) // 2


def main():
    print("--- Term in Weave ---")
    work = tempfile.mkdtemp()
    try:
        tree = os.path.join(work, "tree")
        os.makedirs(os.path.join(tree, "tmp"))
        os.makedirs(os.path.join(tree, "home/admin/work"))
        open(os.path.join(tree, "home/admin/work/notes.txt"), "w").write(
            "the linen, folded\n")
        img = os.path.join(work, "disk.img")
        subprocess.run(["truncate", "-s", "64M", img], check=True)
        subprocess.run(["mke2fs", "-q", "-F", "-t", "ext2", "-b", "4096",
                        "-L", "ThreadOS", "-d", tree, img], check=True)
        q = Qemu(KERNEL, INITRD, img, sata=True, ram_mib=1024, edid=(SW, SH),
                 serial=os.path.join(work, "s.log"))
        try:
            run(q)
        finally:
            q.close()
    finally:
        subprocess.run(["rm", "-rf", work])
    return summary()


def run(q):
    check("the desktop came up", q.wait_desktop())
    W, H = q.size()
    away = (W - 4, H // 2)
    q.click_desktop()
    check("'layout weave'", "saved" in q.sudo("set layout weave", "saved"))
    q.wait_style("Weave")
    time.sleep(2)
    R = L["WEAVE_WIN_R"]
    acc = rgb(L["NIGHT_ACCENT"])

    def front(timeout=30):
        last = None
        end = time.time() + timeout
        while time.time() < end:
            q.mouse_goto(*away)
            _, _, at = q.screen_raw()
            got = None
            for y in range(0, H - 200):
                for x in range(0, W - 100, 2):
                    if at(x, y) == acc and at(x + 99, y) == acc and \
                            at(x, y + 2) == acc and at(x, y + 3) != acc:
                        got = (x - R, y)
                        break
                if got:
                    break
            if got and got == last:
                return got
            last = got
            time.sleep(0.5)
        return None

    def wait_after(seen, text, timeout=20):
        # To the end of the line: what a program says about a
        # step - figures, names - follows the words waited for
        return q.wait_after(seen, text, timeout, line=True)

    def typed(text):
        for ch in text:
            q.sendkey(Qemu.KEYNAMES.get(ch, ch))
            time.sleep(0.1)

    q.type_line("runw gterm")
    out = wait_after(0, "[term] weave", 60)
    fw = front()
    check(f"Term opens in Weave ({fw})", "[term] weave" in out and fw)
    if not fw:
        return
    ox, oy = fw[0] + 1, fw[1] + L["WEAVE_TITLE_H"] + 1
    cw = d("WV_W")
    cell = width("M", "jbmono", d("WV_TERM_PX"))
    cols = (cw - 2 * d("WV_PAD_X") - d("WV_ASIDE_W")) // cell
    pad_y = d("WV_TAB_H") + d("WV_PAD_Y")
    nrows = (d("WV_H") - pad_y - d("WV_PAD_Y")) // d("WV_ROW_H")

    def screen_rows():
        return q.read_cells(ox + d("WV_PAD_X"), oy + pad_y, cols, nrows,
                            cell=cell, row_h=d("WV_ROW_H"),
                            base=d("WV_TERM_BASE"), px=d("WV_TERM_PX"),
                            face="jbmono")

    def until_row(want, timeout=20):
        rows = []
        end = time.time() + timeout
        while time.time() < end:
            rows = screen_rows()
            if any(want in r for r in rows):
                return rows
            time.sleep(0.5)
        return rows

    def tab_name(x0, w):
        # only within the tab: a lit tab's ground, the strip and the +
        # beyond it are not its letters; ~ is not among the letters
        # read by default
        b = baseline(d("WV_TAB_H") - d("WV_TAB_IN"), d("WV_TAB_IN"),
                     d("WV_TAB_PX"))
        return q.read_ui(ox + x0 + 14 + 8 + 8, oy + b, w - 14 - 8 - 8 - 6,
                         px=d("WV_TAB_PX"), face="jbmono",
                         charset=UiFont.CHARSET + "~")

    def tab_w(name):
        return 14 + 8 + 8 + width(name, "jbmono", d("WV_TAB_PX")) + 14

    # --- the first session ------------------------------------------------
    typed("cd /home/admin/work\n")
    time.sleep(1)
    typed("cat notes.txt\n")
    rows = until_row("the linen, folded")
    at = max((i for i, r in enumerate(rows) if r.endswith("/home/admin/work# cat notes.txt")),
             default=-1)
    check(f"the note's words under the command, in JetBrains Mono "
          f"({rows[at:at + 2] if at >= 0 else rows[-4:]})",
          at >= 0 and at + 1 < len(rows) and
          rows[at + 1] == "the linen, folded")
    name0 = tab_name(10, tab_w("~/work"))
    check(f"the tab says where the session stands ({name0!r})", name0 == "~/work")

    # --- a second session -------------------------------------------------
    plus = 10 + tab_w("~/work") + 2 + 2
    seen = len(q.serial())
    q.click(ox + plus + 15, oy + d("WV_TAB_H") - d("WV_TAB_IN") // 2)
    q.mouse_goto(*away)
    out = wait_after(seen, "[term] tab", 10)
    check("+ opens a second session where the first stands",
          "[term] tab /home/admin/work" in out)
    typed("cd /tmp\n")
    time.sleep(1)
    typed("pwd\n")
    until_row("/tmp# pwd")
    # the prompt after the answer: before it, the answer may be missing
    # for no other reason than that it is still on its way
    end = time.time() + 20
    while True:
        rows = screen_rows()
        if any(r.endswith("/tmp#") for r in rows) or time.time() > end:
            break
        time.sleep(0.5)
    at = max((i for i, r in enumerate(rows) if r.endswith("/tmp# pwd")),
             default=-1)
    gone = not any("the linen, folded" in r for r in rows)
    name1 = tab_name(10 + tab_w("~/work") + 2, tab_w("/tmp"))
    check(f"there 'pwd' says /tmp ({rows[at:at + 2] if at >= 0 else None}), "
          f"the first one's lines are not there, and its tab says /tmp "
          f"({name1!r})", at >= 0 and at + 1 < len(rows) and
          rows[at + 1] == "/tmp" and gone and name1 == "/tmp")
    seen = len(q.serial())
    q.click(ox + 10 + 20, oy + d("WV_TAB_H") - d("WV_TAB_IN") // 2)
    q.mouse_goto(*away)
    out = wait_after(seen, "[term] chose", 10)
    rows = until_row("the linen, folded", 10)
    check("the first tab brings the first session back, its lines as they "
          "were", "[term] chose /home/admin/work" in out and
          any("the linen, folded" in r for r in rows))

    # --- a command that takes a while -------------------------------------
    seen = len(q.serial())
    typed("spin\n")
    out = wait_after(seen, "[term] long: spin", 40)
    time.sleep(1)
    ax = cw - d("WV_ASIDE_W") + 14
    cy = d("WV_TAB_H") + 14 + 24
    scr = q.screen_raw()
    cmd = q.read_ui(ox + ax + 12, oy + cy + 20, 200, px=12, face="jbmono",
                    screen=scr)
    state = q.read_ui(ox + ax + 25, oy + cy + 40, 200, px=11, face="inter",
                      screen=scr)
    check(f"past ten seconds it is on the list, running ({cmd!r}, "
          f"{state!r})", "[term] long: spin" in out and cmd == "spin" and
          state.startswith("running"))
    seen = len(q.serial())
    q.sendkey("ctrl-c")
    out = wait_after(seen, "[term] ended", 15)
    # the note riding the shuttle
    loom = H - L["LOOM_GAP"] - L["LOOM_H"]
    nx = (W - L["SHT_NOTE_W"]) // 2
    ny = loom - L["SHT_LIFT"] - L["SHT_NOTE_H"]
    line = ""
    end = time.time() + 8
    while time.time() < end and line != "spin stopped":
        line = q.read_ui(nx + L["SHT_TEXT_X"], ny + L["SHT_LINE2_Y"], 260,
                         px=14, face="interb")
        time.sleep(0.3)
    # (a busy host can be caught between the list's ground and its words)
    state = ""
    end = time.time() + 8
    while time.time() < end and state != "stopped":
        state = q.read_ui(ox + ax + 25, oy + cy + 40, 200, px=11,
                          face="inter")
        time.sleep(0.3)
    check(f"Ctrl+C stops it: the list says stopped ({state!r}) and the note "
          f"on the shuttle says so ({line!r})",
          "[term] ended: spin stopped" in out and state == "stopped" and
          line == "spin stopped")
    q.sendkey("alt-f4")
    time.sleep(1)


if __name__ == "__main__":
    sys.exit(main())
