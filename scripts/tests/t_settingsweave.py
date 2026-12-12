#!/usr/bin/env python3
"""ThreadOS test: Settings, drawn in Weave, and the thread colour.

user/gsettings.c draws itself as docs/weave/canvas/Settings.dc.html and
SettingsPro.dc.html have it when the style is Weave: the sections down a
wider side, a dye and a letter each, Find a setting over them; the open
section's name in large type and a line under it; its settings as rows
on a card, the name at the left and what sets it at the right; and
Appearance with the themes as pictures of themselves and the six thread
colours. The thread colour is a setting of its own ('thread'), and under
Weave the desktop wears it: the selvedge, the loom, the knots. On an
ext2 disk, on a screen the size of the design's:

  Settings opens on Appearance in the design's window: its name, the
  sections down the side with Appearance lit, the three themes
  Woad chosen as the thread colour: the selvedge on the window in front
  turns woad, as look.h has the dye
  Linen chosen: the window turns Linen, and the selvedge is the light
  woad
  Find a setting: "pointer" leaves Mouse, "mute" Sound; Enter opens it,
  and its rows stand on the card - the name at the left, a switch for
  Natural scrolling at the right, which a click turns on
  read from the disk image afterwards, system.cfg holds theme=light,
  thread=woad and natural=1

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
from ptest import (check, summary, LOOK, _kernel_define, Ext2Image, UiFont,
                   rgb)

L = LOOK
SRC = "user/gsettings.c"
SW, SH = 1440, 900
GROUP_ENDS = (2, 3, 8, 11)        # Network, Sound, Screen Lock, Region


def d(name):
    return _kernel_define(SRC, name)


def width(s, face, px):
    f = UiFont.shared(px, face)
    return (sum(f.glyph(c)[0] for c in s) + 63) >> 6


def baseline(top, h, px):
    return top + (h + (px * 73 + 50) // 100) // 2


def main():
    print("--- Settings in Weave ---")
    work = tempfile.mkdtemp()
    try:
        tree = os.path.join(work, "tree")
        os.makedirs(os.path.join(tree, "tmp"))
        os.makedirs(os.path.join(tree, "home/admin"))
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
        cfg = (Ext2Image(img).read("/system.cfg") or b"").decode(
            errors="replace")
        got = {k: v for k, v in re.findall(r"^(\w+)=(.*)$", cfg, re.M)}
        check(f"read from the disk image, system.cfg holds the choices "
              f"(theme={got.get('theme')}, thread={got.get('thread')}, "
              f"natural={got.get('natural')})",
              got.get("theme") == "light" and got.get("thread") == "woad"
              and got.get("natural") == "1")
    finally:
        subprocess.run(["rm", "-rf", work])
    return summary()


def run(q):
    check("the desktop came up", q.wait_desktop())
    W, H = q.size()
    away = (W - 4, H // 2)
    q.click_desktop()
    check("'layout weave'", "saved" in q.sudo("set layout weave", "saved"))
    end = time.time() + 10
    while time.time() < end and "the Weave style" not in q.serial():
        time.sleep(0.3)
    time.sleep(2)
    R = L["WEAVE_WIN_R"]

    def front(acc, timeout=30):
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
            time.sleep(0.12)

    def confirm(seen, name):
        """The change is written - after the admin's password when the
        window asks for it (a session that has just used sudo may not be
        asked)"""
        out = ""
        end = time.time() + 10
        while time.time() < end:
            out = q.serial()[seen:]
            if "[settings] set " + name + "=" in out:
                # the value and ': saved' follow in writes of their own
                return wait_after(seen, "[settings] set " + name + "=", 15)
            if "asks for the password" in out:
                typed("thread")
                q.sendkey("ret")
                return wait_after(seen, "[settings] set " + name + "=", 15)
            time.sleep(0.2)
        return out

    q.type_line("runw gsettings --section Appearance")
    out = wait_after(0, "[settings] weave", 60)
    m = re.search(r"\[settings\] weave (\d+) (\d+)", out)
    cw, ch = (int(m.group(1)), int(m.group(2))) if m else (0, 0)
    fw = front(rgb(L["NIGHT_ACCENT"]))
    check(f"Settings opens in Weave, the design's window ({cw}x{ch} at {fw})",
          fw and (cw, ch) == (d("WV_W"), d("WV_H")))
    if not fw:
        return
    ox, oy = fw[0] + 1, fw[1] + L["WEAVE_TITLE_H"] + 1
    time.sleep(1)

    def at(x, y):
        return ox + x, oy + y

    def read(x, y, w, px, face="inter", scr=None):
        return q.read_ui(ox + x, oy + y, w, px=px, face=face, screen=scr)

    def sec_top(i):
        gaps = sum(1 for g in GROUP_ENDS if i > g)
        return (d("WV_SEC_Y0") + i * (d("WV_SEC_H") + d("WV_SEC_GAP")) +
                gaps * d("WV_GROUP_GAP"))

    # --- Appearance -------------------------------------------------------
    scr = q.screen_raw()
    head = read(d("WV_CARD_X"), d("WV_HEAD_BASE"), 300, d("WV_HEAD_PX"),
                "interb", scr)
    side = []
    for i in range(15):
        b = baseline(sec_top(i), d("WV_SEC_H"), d("WV_SEC_PX"))
        x = 20 + d("WV_GLYPH") + 10
        side.append(read(x, b, 180, d("WV_SEC_PX"), scr=scr) or
                    read(x, b, 180, d("WV_SEC_PX"), "interb", scr))
    lit = read(20 + d("WV_GLYPH") + 10, baseline(sec_top(5), d("WV_SEC_H"),
                                                  d("WV_SEC_PX")), 180,
               d("WV_SEC_PX"), "interb", scr)
    check(f"its name in large type ({head!r}); the sections down the side, "
          f"Appearance lit ({lit!r}; {side})",
          head == "Appearance" and lit == "Appearance" and
          side[0] == "Wi-Fi" and side[14] == "Updates" and
          side[6] == "Desktop & Dock")
    w = cw - d("WV_RIGHT") - d("WV_CARD_X")
    cwid = (w - 2 * 16) // 3
    ty = d("WV_PANE_Y0") - 12 + 24
    lb = ty + 10 + d("WV_THEME_H") + 10 + 13
    names = []
    for k in range(3):
        cx = d("WV_CARD_X") + k * (cwid + 16) + 10
        # the chosen one (Night) after its dot, in bold
        x0 = cx + 16 if k == 1 else cx
        names.append(q.find_ui(ox + x0, ox + cx + cwid - 20, oy + lb,
                               px=d("WV_LABEL_PX"),
                               face="interb" if k == 1 else "inter",
                               screen=scr))
    check(f"the three themes, as pictures ({names})",
          names[0] == "Linen" and names[1] == "Night" and
          names[2].startswith("Follow the sun"))

    # --- Woad -------------------------------------------------------------
    dy = ty + 10 + d("WV_THEME_H") + 10 + 18 + 8 + 26 + 24
    dx = d("WV_CARD_X")
    cells = {}
    for name in ("Indigo", "Woad", "Weld", "Saffron", "Madder", "Cochineal"):
        cellw = max(width(name, "inter", 12), d("WV_DYE"))
        cells[name] = dx + cellw // 2
        dx += cellw + 16
    seen = len(q.serial())
    q.click(*at(cells["Woad"], dy + d("WV_DYE") // 2))
    q.mouse_goto(*away)
    out = confirm(seen, "thread")
    check("Woad, chosen as the thread colour",
          "[settings] set thread=woad: saved" in out)
    woad = rgb(L["DYE_WOAD_N"])
    sel = None
    end = time.time() + 15
    while time.time() < end and sel != woad:
        time.sleep(0.5)
        _, _, px = q.screen_raw()
        sel = px(fw[0] + R + 60, fw[1] + 1)
    check(f"the selvedge on the window in front turns woad ({sel}, "
          f"DYE_WOAD_N {woad})", sel == woad)

    # --- Linen ------------------------------------------------------------
    seen = len(q.serial())
    q.click(*at(d("WV_CARD_X") + cwid // 2, ty + 60))
    q.mouse_goto(*away)
    out = confirm(seen, "theme")
    lwoad, linen = rgb(L["DYE_WOAD_L"]), rgb(L["LINEN_WIN_BG"])
    sel = ground = None
    end = time.time() + 15
    while time.time() < end and (sel != lwoad or ground != linen):
        time.sleep(0.5)
        _, _, px = q.screen_raw()
        sel = px(fw[0] + R + 60, fw[1] + 1)
        ground = px(ox + cw - 6, oy + ch - 6)
    check(f"Linen: the window turns Linen ({ground}) and the selvedge is "
          f"the light woad ({sel})", "[settings] set theme=light: saved"
          in out and sel == lwoad and ground == linen)

    # --- Find a setting ---------------------------------------------------
    seen = len(q.serial())
    q.click(*at(120, d("WV_FIND_Y") + d("WV_FIND_H") // 2))
    typed("pointer")
    out = wait_after(seen, "[settings] find pointer:", 10)
    m = re.findall(r"\[settings\] find pointer:(.*)", out)
    check(f"Find a setting: 'pointer' leaves Mouse ({m[-1].strip() if m else None})",
          m and m[-1].strip() == "Mouse")
    for _ in range(7):
        q.sendkey("backspace")
        time.sleep(0.1)
    seen = len(q.serial())
    typed("mute")
    out = wait_after(seen, "[settings] find mute:", 10)
    m = re.findall(r"\[settings\] find mute:(.*)", out)
    check(f"'mute' leaves Sound ({m[-1].strip() if m else None})",
          m and m[-1].strip() == "Sound")
    for _ in range(4):
        q.sendkey("backspace")
        time.sleep(0.1)
    typed("pointer")
    seen = len(q.serial())
    q.sendkey("ret")
    out = wait_after(seen, "[settings] at", 10)
    time.sleep(1)
    scr = q.screen_raw()
    head = read(d("WV_CARD_X"), d("WV_HEAD_BASE"), 300, d("WV_HEAD_PX"),
                "interb", scr)
    px0 = d("WV_CARD_X") + d("WV_CARD_PAD")
    y0 = d("WV_PANE_Y0")
    row = read(px0, baseline(y0 - 4, d("ROW_H"), d("WV_LABEL_PX")), 200,
               d("WV_LABEL_PX"), "interb", scr)
    ny = y0 + d("ROW_H")
    nat = read(px0, baseline(ny - 4, d("CHIP_H") + 8, d("WV_LABEL_PX")), 200,
               d("WV_LABEL_PX"), scr=scr)
    check(f"Enter opens it ({head!r}); its rows on the card, the name at "
          f"the left ({row!r}, {nat!r})", "[settings] at Mouse" in out and
          head == "Mouse" and row == "Pointer speed" and
          nat == "Natural scrolling")
    sx = cw - d("WV_RIGHT") - d("WV_CARD_PAD") - 40
    seen = len(q.serial())
    q.click(*at(sx + 20, ny + 12))
    q.mouse_goto(*away)
    out = confirm(seen, "natural")
    time.sleep(1)
    _, _, px = q.screen_raw()
    knob = px(ox + sx + 40 - 3 - 8, oy + ny + 1 + 11)
    check(f"the switch at the right turns Natural scrolling on (its knob "
          f"{knob} white, at the right)", "[settings] set natural=1: saved"
          in out and knob == (255, 255, 255))
    q.sendkey("alt-f4")
    time.sleep(2)


if __name__ == "__main__":
    sys.exit(main())
