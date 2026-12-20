#!/usr/bin/env python3
"""ThreadOS smoke test: the Wi-Fi networks in Settings, and joining one.

Settings' Wi-Fi page shows what the driver (kernel/iwlwifi.c) has, in
three parts that never overlap: the figures (the card, its status, its
address), a line with Networks and Search, and the networks on a card
of their own - the loudest first, a row each with the signal in four
bars, the name (or "Hidden network") and the protection at the right.
QEMU has no Intel Wireless 3160, so the networks come from 'wifi test':
frames of the shape 802.11 gives them, pushed through the same two
handlers a scan uses, one of them with a broken checksum. What the page
shows is read off the screen:

  ThreadOS-Test, WPA2, -52 dBm: four bars
  Guest, open, -74 dBm (a probe response): two bars
  a hidden WPA2 network, -81 dBm: one bar
  and no "Broken": its checksum was wrong
  and ThreadOS-Test once: heard again from a second access point (its
  5 GHz radio, -67 dBm, louder than Guest), it is one network, not a
  second row with the same name

Joining: a click on a network brings up a sheet in the middle of the
window - "Join a network", its name, its protection - with the password
field, Show, and Cancel and Join. It is the one thing to answer: a
click on another network beside it does nothing. Six letters are not a
WPA password, and the sheet says so without asking the driver; eight
show as eight dots, and Show spells them out. Join asks the driver,
which answers that there is no card - and the sheet says "Not joined"
and why, and the password is gone. Escape puts the sheet away, and the
reason stays under the list. An open network's sheet has no password
and says what open means; a hidden one's says it cannot be joined by
name yet and has no Join.

All of it in the classic look (the window of 500x362), then the list,
the sheet and the failed join again under Weave, on a screen the size of
the design's.

Run on its own or through scripts/run_tests.py.
"""

import os
import subprocess
import sys
import tempfile
import time

sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
from ptest import *          # noqa: F401,F403
from ptest import check, summary, _kernel_define, LOOK, rgb

_GS = "user/gsettings.c"


def d(name):
    return _kernel_define(_GS, name)


SEC_WIFI = GSET_SECTIONS.index("Wi-Fi")
DARK = theme("dark")
NIGHT = theme("night")             # Weave's dark colours: not the classic ones
SHEET_W, SHEET_H = d("WIFI_SHEET_W"), d("WIFI_SHEET_H")
FIELD_Y, FIELD_H = d("WIFI_SHEET_FIELD_Y"), d("WIFI_SHEET_FIELD_H")
SAY_Y, SHOW_W = d("WIFI_SHEET_SAY_Y"), d("WIFI_SHOW_W")
BTN_W, BTN_H = d("WIFI_SHEET_BTN_W"), d("WIFI_SHEET_BTN_H")


class Page:
    """Where the page's parts are, in the window's own pixels, for one
    look: the classic one or Weave's"""

    def __init__(self, weave, cw, ch):
        self.weave = weave
        self.cw, self.ch = cw, ch
        if weave:
            self.pane_x = d("WV_CARD_X") + d("WV_CARD_PAD")
            self.x1 = cw - d("WV_RIGHT")
            self.rx1 = self.x1 - d("WV_CARD_PAD")
            self.ly, self.rh = d("WV_WIFI_LIST_Y"), d("WV_WIFI_ROW_H")
            self.px = d("WV_LABEL_PX")
            self.sans, self.bold = "inter", "interb"
            self.pad = 6
        else:
            self.pane_x = GSET_PANE_X
            self.x1 = cw - 10
            self.rx1 = self.x1 - 8
            self.ly, self.rh = d("WIFI_LIST_Y"), d("WIFI_ROW_H")
            self.px = UD_PX
            self.sans, self.bold = "sans", "bold"
            self.pad = 4
        self.c = NIGHT if weave else DARK
        self.sx = (cw - SHEET_W) // 2
        self.sy = (ch - SHEET_H) // 2


def row(q, o, p, i, shot):
    """Row i of the list: (its name, dimmed when hidden; its protection,
    at the row's right end; how many bars are lit)"""
    cx, cy = o
    top = cy + p.ly + i * p.rh
    base = ui_font_baseline_in(p.px, top, p.rh)
    name = q.read_ui(cx + p.pane_x + 28, base, 190, px=p.px, face=p.sans,
                     fg=p.c["app_text"], screen=shot)
    if not name:
        name = "(dim) " + q.read_ui(cx + p.pane_x + 28, base, 190, px=p.px,
                                    face=p.sans, fg=p.c["app_dim"],
                                    screen=shot)
    sec = q.find_ui(cx + p.rx1 - 70, cx + p.rx1 + 2, base, px=p.px,
                    face=p.sans, fg=p.c["app_dim"], screen=shot)
    _, _, at = shot
    by = top + (p.rh - 15) // 2 + 14
    bars = sum(1 for k in range(4)
               if at(cx + p.pane_x + 5 * k + 1, by) == p.c["app_text"])
    return name, sec, bars


def sheet_title(q, o, p, shot=None):
    cx, cy = o
    return q.read_ui(cx + p.sx + 74, cy + p.sy + 52, SHEET_W - 94, px=15,
                     face=p.bold, fg=p.c["app_text"], screen=shot)


def sheet_line(q, o, p, dy, colour, bold=False, shot=None, x=20):
    """A line of the sheet's 12-pixel lettering, dy below its top"""
    cx, cy = o
    return q.read_ui(cx + p.sx + x, cy + p.sy + dy, SHEET_W - 40, px=12,
                     face=p.bold if bold else p.sans, fg=colour, screen=shot)


def dots(o, p, shot):
    """How many dots the sheet's password field shows: discs of the
    text's colour on its middle line, each a run of lit pixels with
    unlit ones between - not the cursor, a line taller than a dot"""
    cx, cy = o
    _, _, at = shot
    txt = p.c["app_text"]
    y = cy + p.sy + FIELD_Y + FIELD_H // 2

    def lit(x, yy):
        c = at(x, yy)
        return sum(abs(a - b) for a, b in zip(c, txt)) < 60

    n, run = 0, 0
    x0 = cx + p.sx + 20 + 4
    for x in range(x0, cx + p.sx + SHEET_W - 20 - SHOW_W):
        if lit(x, y) and lit(x, y - 2) and not lit(x, y - 6):
            run += 1
        else:
            if run >= 3:
                n += 1
            run = 0
    return n


def sheet_wait(q, o, p, want, timeout=8):
    end = time.time() + timeout
    got = ""
    while time.time() < end:
        got = sheet_title(q, o, p)
        if got == want:
            return got
        time.sleep(0.3)
    return got


def say_wait(q, o, p, want, colour, bold, timeout=10, dy=SAY_Y):
    end = time.time() + timeout
    got = ""
    while time.time() < end:
        got = sheet_line(q, o, p, dy, colour, bold)
        if got == want:
            return got
        time.sleep(0.3)
    return got


def click_in(q, o, x, y):
    q.click(o[0] + x, o[1] + y)


def open_classic(q):
    W, H = q.size()
    q.launch_dock("gsettings")
    end = time.time() + 15
    while time.time() < end:
        for slot in range(8):
            x, y = cascade(slot, GSET_W + 2, GSET_H + TITLE_H + 2, w=W, h=H)
            if q.window_title(x, y, GSET_W + 2) == "Settings":
                cx, cy = x + 1, y + CONTENT_DY
                q.click(cx + GSET_SIDE_W // 2,
                        cy + GSET_SIDE_Y0 + SEC_WIFI * GSET_SIDE_H +
                        GSET_SIDE_H // 2)
                q.mouse_goto(W - 20, H // 2)
                time.sleep(1.5)
                return cx, cy
        time.sleep(0.3)
    return None


def wifi_test(q):
    q.click_desktop()
    out = q.command("wifi test", "networks read", timeout=20, line=True)
    check("'wifi test' reads three networks out of five frames, one of "
          "them heard from two access points",
          "networks read: 3 (4 access points)" in out)


def the_list(q, o, p, what):
    shot = q.screen_raw()
    rows = [row(q, o, p, i, shot) for i in range(4)]
    check("%s: the loudest first, ThreadOS-Test, WPA2, four bars (%s)"
          % (what, rows[0],), rows[0] == ("ThreadOS-Test", "WPA2", 4))
    check("%s: then Guest, open, two bars (%s)" % (what, rows[1],),
          rows[1] == ("Guest", "open", 2))
    check("%s: then the hidden one, by what it is, one bar (%s)"
          % (what, rows[2],), rows[2] == ("(dim) Hidden network", "WPA2", 1))
    check("%s: and nothing of the frame with the broken checksum (%s)"
          % (what, rows[3],), rows[3][0] in ("", "(dim) ") and
          "Broken" not in str(rows))


def failed_join(q, o, p, what, seen):
    """ThreadOS-Test's sheet, a short password, eight letters, Join - and
    the driver's answer in the sheet"""
    W, H = q.size()
    away = (W - 4, H // 2)
    click_in(q, o, p.pane_x + 60, p.ly + p.rh // 2)
    q.mouse_goto(*away)
    title = sheet_wait(q, o, p, "ThreadOS-Test")
    shot = q.screen_raw()
    asks = sheet_line(q, o, p, 32, p.c["app_dim"], shot=shot, x=74)
    kind = sheet_line(q, o, p, 70, p.c["app_dim"], shot=shot, x=74)
    check("%s: a click on ThreadOS-Test brings up the sheet over the page: "
          "'%s', its name '%s', '%s'" % (what, asks, title, kind),
          asks == "Join a network" and title == "ThreadOS-Test" and
          kind.startswith("WPA2"))
    q.type_line("hunter", enter=False)
    q.sendkey("ret")
    got = say_wait(q, o, p, "A WPA password is 8 to 63 characters.",
                   p.c["app_danger"], False)
    check("%s: six letters are not a WPA password, and the sheet says so "
          "('%s')" % (what, got),
          got == "A WPA password is 8 to 63 characters.")
    check("%s: ...without asking the driver"
          % what, "wifi not joined" not in q.serial()[seen:])
    q.type_line("22", enter=False)
    time.sleep(1)
    n = dots(o, p, q.screen_raw())
    check("%s: what is typed goes into the password field, a dot a letter "
          "(%d dots for 8 letters)" % (what, n), n == 8)
    fx = p.sx + 20
    fy = p.sy + FIELD_Y
    click_in(q, o, fx + SHEET_W - 40 - SHOW_W // 2, fy + FIELD_H // 2)
    q.mouse_goto(*away)
    shown = ""
    end = time.time() + 5
    while time.time() < end and shown != "hunter22":
        time.sleep(0.3)
        shown = q.read_ui(o[0] + fx + 12,
                          o[1] + ui_font_baseline_in(UD_PX, fy, FIELD_H), 200,
                          px=UD_PX, face=p.sans, fg=p.c["app_text"])
    check("%s: Show spells the password out ('%s')" % (what, shown),
          shown == "hunter22")
    click_in(q, o, fx + SHEET_W - 40 - SHOW_W // 2, fy + FIELD_H // 2)
    q.mouse_goto(*away)
    time.sleep(1)
    n = dots(o, p, q.screen_raw())
    check("%s: and Hide makes it dots again (%d)" % (what, n), n == 8)
    q.sendkey("ret")
    said = q.wait_after(seen, "[settings] wifi not joined:", 15, line=True)
    check("%s: Enter asks the driver, which says why it cannot"
          % what, "there is no Wi-Fi card in this machine" in said)
    got = say_wait(q, o, p, "Not joined", p.c["app_danger"], True)
    why = sheet_line(q, o, p, SAY_Y + 15, p.c["app_dim"])
    check("%s: the sheet says so: '%s' - '%s'" % (what, got, why),
          got == "Not joined" and
          why == "there is no Wi-Fi card in this machine")
    n = dots(o, p, q.screen_raw())
    check("%s: the password is gone from the field (%d dots)" % (what, n),
          n == 0)


def main():
    slog = tempfile.mktemp(suffix=".log")
    q = Qemu(KERNEL, INITRD, serial=slog)
    try:
        check("the desktop came up", q.wait_desktop())
        q.mouse_home()
        o = open_classic(q)
        check("Settings opens on Wi-Fi", o is not None)
        if o is None:
            return summary()
        p = Page(False, GSET_W, GSET_H)
        shot = q.screen_raw()
        before = row(q, o, p, 0, shot)
        check("before 'wifi test' there is no list on a machine with no card "
              "(%s)" % (before,), before[0] in ("", "(dim) "))

        seen = len(q.serial())
        wifi_test(q)
        W, H = q.size()
        away = (W - 20, H // 2)
        q.mouse_goto(*away)
        card = ""
        end = time.time() + 10             # the page redraws once a second
        while time.time() < end and card != "none in this machine":
            time.sleep(0.5)
            card = q.gset_info(o[0], o[1], 0)
        status = q.gset_info(o[0], o[1], 1)
        check("the figures say there is no card ('%s'), and the status what "
              "the list is ('%s')" % (card, status),
              card == "none in this machine" and
              status == "recorded networks ('wifi test')")
        head = q.read_ui(o[0] + p.pane_x,
                         o[1] + ui_font_baseline_in(UD_PX, d("WIFI_HEAD_Y"),
                                                    GSET_CHIP_H),
                         160, px=UD_PX, face="bold", fg=DARK["app_text"])
        check("Networks heads the list, on a line of its own ('%s')" % head,
              head == "Networks")
        the_list(q, o, p, "classic")

        # A click on ThreadOS-Test, the sheet, and a click beside it
        shot0 = q.screen_raw()
        failed_join(q, o, p, "classic", seen)
        shot = q.screen_raw()
        _, _, at = shot
        _, _, at0 = shot0
        gx, gy = o[0] + p.x1 - 4, o[1] + p.ly + p.rh + p.rh // 2
        check("what is behind the sheet is dimmed (%s, was %s)"
              % (at(gx, gy), at0(gx, gy)),
              sum(at(gx, gy)) < sum(at0(gx, gy)) - 20)
        mark = len(q.serial())
        q.click(gx, gy)                    # Guest's row, beside the sheet
        q.mouse_goto(*away)
        time.sleep(1.5)
        check("the sheet is the one thing to answer: a click on Guest's row "
              "beside it does nothing ('%s')" % sheet_title(q, o, p),
              sheet_title(q, o, p) == "ThreadOS-Test" and
              "wifi sheet" not in q.serial()[mark:])
        q.sendkey("esc")
        end = time.time() + 5
        while time.time() < end and sheet_title(q, o, p):
            time.sleep(0.3)
        check("Escape puts the sheet away", sheet_title(q, o, p) == "")
        by = p.ly + 3 * p.rh + p.pad + 22
        said = q.read_ui(o[0] + p.pane_x + 16, o[1] + by, 200, px=12,
                         face="bold", fg=DARK["app_text"])
        why = q.read_ui(o[0] + p.pane_x + 16, o[1] + by + 16, 300, px=12,
                        face="sans", fg=DARK["app_dim"])
        check("under the list, on lines of their own: '%s' - '%s'"
              % (said, why), said == "Not joined" and
              why == "there is no Wi-Fi card in this machine")

        # Guest: open - no password, and what open means
        click_in(q, o, p.pane_x + 60, p.ly + p.rh + p.rh // 2)
        q.mouse_goto(*away)
        title = sheet_wait(q, o, p, "Guest")
        shot = q.screen_raw()
        kind = sheet_line(q, o, p, 70, DARK["app_dim"], shot=shot, x=74)
        note = sheet_line(q, o, p, FIELD_Y - 7, DARK["app_dim"], shot=shot)
        check("Guest's sheet: '%s', '%s', no password but what open means "
              "('%s')" % (title, kind, note),
              title == "Guest" and kind.startswith("open") and
              note == "An open network: anyone nearby can see")
        bx = p.sx + SHEET_W - 20 - BTN_W - 10 - BTN_W
        click_in(q, o, bx + BTN_W // 2, p.sy + SHEET_H - 16 - BTN_H // 2)
        q.mouse_goto(*away)
        end = time.time() + 5
        while time.time() < end and sheet_title(q, o, p):
            time.sleep(0.3)
        check("Cancel puts it away", sheet_title(q, o, p) == "")

        # The hidden one: no name to join it by, and no Join
        click_in(q, o, p.pane_x + 60, p.ly + 2 * p.rh + p.rh // 2)
        q.mouse_goto(*away)
        title = sheet_wait(q, o, p, "Hidden network")
        shot = q.screen_raw()
        note = sheet_line(q, o, p, FIELD_Y - 7, DARK["app_dim"], shot=shot)
        _, _, at = shot
        jx = o[0] + p.sx + SHEET_W - 20 - BTN_W
        jy = o[1] + p.sy + SHEET_H - 16 - BTN_H
        accent = sum(1 for x in range(jx, jx + BTN_W, 4)
                     if at(x, jy + 4) == DARK["accent"])
        check("the hidden network's sheet says why it cannot be joined, and "
              "has no Join ('%s', '%s', %d accent pixels)"
              % (title, note, accent),
              title == "Hidden network" and
              note == "This network does not say its name," and accent == 0)
        q.sendkey("esc")
    finally:
        q.close()
        if os.path.exists(slog):
            os.unlink(slog)

    # --- under Weave ---------------------------------------------------------
    # The layout is a setting, and settings are kept on a disk: without one
    # 'set' has nowhere to write it
    SW, SH = 1440, 900
    work = tempfile.mkdtemp()
    tree = os.path.join(work, "tree")
    os.makedirs(os.path.join(tree, "tmp"))
    os.makedirs(os.path.join(tree, "home/admin"))
    img = os.path.join(work, "disk.img")
    subprocess.run(["truncate", "-s", "64M", img], check=True)
    subprocess.run(["mke2fs", "-q", "-F", "-t", "ext2", "-b", "4096",
                    "-L", "ThreadOS", "-d", tree, img], check=True)
    q = Qemu(KERNEL, INITRD, img, sata=True, ram_mib=1024, edid=(SW, SH),
             serial=slog)
    try:
        check("Weave: the desktop came up", q.wait_desktop())
        q.click_desktop()
        check("'layout weave'", "saved" in q.sudo("set layout weave", "saved"))
        end = time.time() + 10
        while time.time() < end and "the Weave style" not in q.serial():
            time.sleep(0.3)
        time.sleep(2)
        seen = len(q.serial())
        wifi_test(q)
        q.type_line("runw gsettings --section Wi-Fi")
        out = q.wait_after(seen, "[settings] weave", 60, line=True)
        import re
        m = re.search(r"\[settings\] weave (\d+) (\d+)", out)
        cw, ch = (int(m.group(1)), int(m.group(2))) if m else (0, 0)
        acc = rgb(LOOK["NIGHT_ACCENT"])
        R = LOOK["WEAVE_WIN_R"]
        away = (SW - 4, SH // 2)
        fw = None
        end = time.time() + 30
        last = None
        while time.time() < end and fw is None:
            q.mouse_goto(*away)
            _, _, at = q.screen_raw()
            got = None
            for y in range(0, SH - 200):
                for x in range(0, SW - 100, 2):
                    if at(x, y) == acc and at(x + 99, y) == acc and \
                            at(x, y + 2) == acc and at(x, y + 3) != acc:
                        got = (x - R, y)
                        break
                if got:
                    break
            if got and got == last:
                fw = got
            last = got
            time.sleep(0.5)
        check("Weave: Settings opens in the design's window (%dx%d at %s)"
              % (cw, ch, fw), fw is not None and cw > 0)
        if not fw:
            return summary()
        o = (fw[0] + 1, fw[1] + LOOK["WEAVE_TITLE_H"] + 1)
        p = Page(True, cw, ch)
        end = time.time() + 10
        rows = None
        while time.time() < end:
            rows = row(q, o, p, 0, q.screen_raw())
            if rows[0] == "ThreadOS-Test":
                break
            time.sleep(0.5)
        the_list(q, o, p, "Weave")
        failed_join(q, o, p, "Weave", seen)
        q.sendkey("esc")
    finally:
        q.close()
        if os.path.exists(slog):
            os.unlink(slog)
        subprocess.run(["rm", "-rf", work])
    return summary()


sys.exit(main())
