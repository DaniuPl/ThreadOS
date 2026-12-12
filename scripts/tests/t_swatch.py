#!/usr/bin/env python3
"""ThreadOS smoke test: Swatch, ProtonUI v2's own catalogue.

user64/gswatch.c (docs/weave/canvas/Swatch.dc.html): down the left
every control user/ugui.h has, in the middle the chosen one in its
states as the toolkit draws them and one to try, under them the lines
of C that make it and what it sends; Night or Linen in the title bar; on
the right, Start a program. Read off the screen under Weave - Inter and
the mono face through FreeType, colours against ugui.h's own numbers -
and the serial port:

  the list is the catalogue in gswatch.c, in the mono face, the chosen
  one (pu_switch) marked
  pu_switch's heading, its four states - off, on in the accent, focused
  with the thread round it, unavailable at two fifths - and its first
  line of C, as gswatch.c writes it
  the one to try, clicked, says PU_CHANGED 0 and is off on the screen
  pu_button: pressed in ugui.h's pressed indigo; pu_field: wrong, its
  stitch madder and why under it; pu_card, pu_avatar, pu_side drawn
  the theme bar: started from the menu, the desktop gives Swatch
  --theme-bar and its window has the system's two themes in the title
  bar (Dark | Light in the Mac style); started by name without the flag
  it has none and Night | Linen stays on the preview, where it works;
  with the flag, under Weave, Night | Linen in the title bar as the
  design has it, beside the title's two parts, and not on the preview;
  Linen clicked there is filled, and the preview's ground is Linen's,
  the window's still Night's; in the Windows style's lower bar Dark |
  Light, smaller, and a click there chooses too
  pu_menu: a right click on the one to try opens the toolkit's menu,
  and its second line comes back as PU_CHOSEN 1
  pu_sheet: the question over the window with a madder selvedge and
  its title; its madder yes comes back as PU_PRESSED 1
  Start a program: the Settings-like template, Make it - the project in
  ~/Projects with its main.c from the template, named, Run set to build
  it with clang and start it (t_swatchbuild does, with clang on the
  disk), first among Code's projects, and Code running

Run on its own or through scripts/run_tests.py.
"""

import os
import re
import sys
import tempfile
import time

sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
from ptest import *          # noqa: F401,F403
from ptest import check, summary, no64, LOOK, _kernel_define

L = LOOK
N = theme("night")
SRC = "user64/gswatch.c"
UG = "user/ugui.h"
ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(
    __file__))))
WHITE = (255, 255, 255)


def d(name, src=SRC):
    return _kernel_define(src, name)


def hexdef(name, src=UG):
    v = re.search(r"#define\s+%s\s+0x([0-9A-Fa-f]{6})" % name,
                  open(os.path.join(ROOT, src)).read())
    c = int(v.group(1), 16)
    return ((c >> 16) & 255, (c >> 8) & 255, c & 255)


def catalogue():
    """gswatch.c's entries: (name, first line of code)"""
    text = open(os.path.join(ROOT, SRC)).read()
    body = text[text.index("static const struct entry cat[]"):]
    body = body[:body.index("\n};")]
    out = []
    for m in re.finditer(r'\{ "(pu_\w+)",\s*\{ "((?:[^"\\]|\\.)*)"', body):
        out.append((m.group(1), m.group(2).replace('\\"', '"')))
    return out


def mix(over, under, a):
    return tuple((o * a + u * (255 - a) + 127) // 255
                 for o, u in zip(over, under))


def near(a, b, tol=6):
    return all(abs(x - y) <= tol for x, y in zip(a, b))


def main():
    print("--- Swatch ---")
    reason = no64()
    if reason:
        print("SKIPPED: " + reason)
        return summary()
    disk = tempfile.mktemp(suffix=".img")
    with open(disk, "wb") as fh:
        fh.truncate(16 * 1024 * 1024)
    slog = tempfile.mktemp(suffix=".log")
    try:
        q = Qemu(KERNEL, INITRD, disk, serial=slog)
        try:
            run(q)
        finally:
            q.close()
    finally:
        for p in (disk, slog):
            if os.path.exists(p):
                os.remove(p)
    return summary()


def run(q):
    check("the desktop came up", q.wait_desktop())
    W, H = q.size()
    away = (W - 4, H // 2)
    q.click_desktop()

    def drawn_after(seen, timeout=60):
        end = time.time() + timeout
        while time.time() < end:
            # To the line's end: the height could still be coming
            m = re.search(r"\[swatch\] drawn (\d+) (\d+)\r?\n",
                          q.serial()[seen:])
            if m:
                return int(m.group(1)), int(m.group(2))
            time.sleep(0.3)
        return 0, 0

    def find_bar(words, px, face, h, pad, side, timeout=10):
        """The theme bar wherever it is on the screen: a well h high whose
        line runs along its top and its foot, as wide as the words in
        that face make it. Its parts and the words read in them, or
        None."""
        font = UiFont.shared(px, face)
        parts = [((sum(font.glyph(c)[0] for c in t) + 63) >> 6) + 2 * side
                 for t in words]
        gw = sum(parts) + 2 * pad
        line = rgb(L["NIGHT_TSEG_LINE"])
        end = time.time() + timeout
        while True:
            q.mouse_goto(*away)
            scr = q.screen_raw()
            _, _, at = scr
            for y in range(0, H // 2):
                run, best = 0, None
                for x in range(W):
                    if near(at(x, y), line, 3) and \
                            near(at(x, y + h - 1), line, 3):
                        run += 1
                        if run >= gw - 2 * L["TSEG_R"] and \
                                (best is None or run > best[1] - best[0] + 1):
                            best = (x - run + 1, x)
                    else:
                        run = 0
                if best and best[1] - best[0] + 1 < gw:
                    gx = round((best[0] + best[1]) / 2 - (gw - 1) / 2)
                    xs = [gx + pad, gx + pad + parts[0], gx + gw - pad]
                    base = ui_font_baseline_in(px, y, h)
                    read = [q.find_ui(xs[k], xs[k + 1], base, px=px,
                                      face=face, screen=scr)
                            for k in range(2)]
                    fill = [at(xs[k] + 3, y + pad + 2) for k in range(2)]
                    return {"x": gx, "y": y, "w": gw, "xs": xs,
                            "parts": parts, "read": read, "fill": fill}
            if time.time() > end:
                return None
            time.sleep(0.5)

    def gone(look, timeout=15):
        end = time.time() + timeout
        while time.time() < end:
            if not look():
                return True
            time.sleep(0.5)
        return False

    # From the menu, as a person starts it: the desktop gives it
    # --theme-bar, and its window has the system's theme bar - in the
    # Mac style the themes are called Dark and Light
    seen = len(q.serial())
    q.launch_menu("gswatch")
    drawn_after(seen)
    small = dict(px=L["TSEG_PX_SMALL"], face="bold", h=L["TSEG_H_SMALL"],
                 pad=L["TSEG_PAD_SMALL"], side=L["TSEG_WORD_SMALL"])
    bar = find_bar(("Dark", "Light"), **small)
    check(f"started from the menu, its window has the theme bar: Dark | "
          f"Light, Dark chosen ({bar and bar['read']}, "
          f"{bar and bar['fill']})",
          bar and bar["read"] == ["Dark", "Light"] and
          near(bar["fill"][0], rgb(L["NIGHT_TSEG_ON"]), 4) and
          near(bar["fill"][1], rgb(L["NIGHT_TSEG_BG"]), 4))
    q.sendkey("alt-f4")
    check("and Alt+F4 closes it",
          gone(lambda: find_bar(("Dark", "Light"), timeout=0, **small)))

    check("'layout weave'", "saved" in q.sudo("set layout weave", "saved"))
    end = time.time() + 10
    while time.time() < end and "the Weave style" not in q.serial():
        time.sleep(0.3)
    acc = N["accent"]

    def selvedge(timeout=15):
        """Where the selvedge of the window in front begins, once it
        holds still (a window still opening is a picture growing)"""
        last = None
        end = time.time() + timeout
        while time.time() < end:
            q.mouse_goto(*away)
            _, _, at = q.screen_raw()
            got = None
            for y in range(0, 200):
                for x in range(0, W - 100, 2):
                    if at(x, y) == acc and at(x + 99, y) == acc and \
                            at(x, y + 2) == acc and at(x, y + 3) != acc:
                        got = (x, y)
                        break
                if got:
                    break
            if got and got == last:
                return got
            last = got
            time.sleep(0.5)
        return None

    # Started by name without the flag: no theme bar, and Night | Linen
    # stays on the preview, where it works as well
    seen = len(q.serial())
    q.type_line("runw gswatch")
    cw, ch = drawn_after(seen)
    sel = selvedge()
    check(f"without --theme-bar ({sel})", sel)
    if not sel:
        return
    ox = sel[0] - L["WEAVE_WIN_R"] + 1
    oy = sel[1] + L["WEAVE_TITLE_H"] + 1
    big = dict(px=L["TSEG_PX"], face="interb", h=L["TSEG_H"],
               pad=L["TSEG_PAD"], side=L["TSEG_WORD_PAD"])
    px0 = d("SIDE_X") + d("SIDE_W") + d("GAP")
    pw0 = cw - d("RIGHT_W") - d("GAP") - d("GAP") - px0
    tx0 = px0 + pw0 - d("THEME_W") - 8
    _, _, at = q.screen_raw()
    well = at(ox + tx0 + d("THEME_W") * 3 // 4, oy + 8 + 2)
    nobar = find_bar(("Night", "Linen"), timeout=0, **big)
    check(f"no theme bar in its title bar, Night | Linen on the preview "
          f"instead ({nobar and nobar['read']}, {well})",
          nobar is None and near(well, hexdef("PU_N_FIELD"), 4))
    seen = len(q.serial())
    q.click(ox + tx0 + d("THEME_W") * 3 // 4, oy + 8 + d("THEME_H") // 2)
    q.mouse_goto(*away)
    end = time.time() + 10
    while time.time() < end and \
            "[swatch] theme Linen" not in q.serial()[seen:]:
        time.sleep(0.3)
    check("and Linen clicked there is chosen",
          "[swatch] theme Linen" in q.serial()[seen:])
    q.sendkey("alt-f4")
    check("Alt+F4 closes it", gone(lambda: selvedge(2) is not None))

    # With --theme-bar, from the shell as from the desktop
    seen = len(q.serial())
    q.type_line("runw gswatch " + "--theme-bar")
    cw, ch = drawn_after(seen)
    check(f"Swatch opens at its smaller size on this screen ({cw}x{ch})",
          (cw, ch) == (d("W0"), d("H0")))
    sel = selvedge()
    check(f"its window, with the selvedge ({sel})", sel)
    if not sel:
        return
    _, _, at = q.screen_raw()
    ox = sel[0] - L["WEAVE_WIN_R"] + 1
    oy = sel[1] + L["WEAVE_TITLE_H"] + 1
    side_x, side_y, side_w = d("SIDE_X"), d("SIDE_Y"), d("SIDE_W")
    row = _kernel_define(UG, "PU_SIDE_ROW")
    px = d("SIDE_X") + d("SIDE_W") + d("GAP")
    rx = cw - d("RIGHT_W") - d("GAP")
    pw = rx - d("GAP") - px
    ph = ch - d("CODE_H")

    def side_name(i, scr=None):
        return q.read_ui(ox + side_x + 26,
                         ui_font_baseline_in(12, oy + side_y + i * row, row),
                         side_w - 30, px=12, face="jbmono", screen=scr)

    def choose(i, name):
        seen = len(q.serial())
        q.click(ox + side_x + 60, oy + side_y + i * row + row // 2)
        q.mouse_goto(*away)
        end = time.time() + 10
        while time.time() < end and \
                "[swatch] chose %s" % name not in q.serial()[seen:]:
            time.sleep(0.2)
        time.sleep(0.8)
        return "[swatch] chose %s" % name in q.serial()[seen:]

    cat = catalogue()
    scr = q.screen_raw()
    names = [side_name(i, scr) for i in range(len(cat))]
    check(f"down the left, the catalogue in the mono face ({names})",
          names == [n for n, _ in cat] and len(names) >= 12)
    _, _, at = scr
    marked = at(ox + side_x + 10 + 3, oy + side_y + 2 * row + row // 2)
    check(f"pu_switch chosen first, its knot in the accent ({marked})",
          near(marked, acc, 8))

    # pu_switch: the heading, the four states, the code
    head = q.find_ui(ox + px, ox + px + pw, oy + d("HEAD_Y"), px=12,
                     face="interb", screen=scr)
    check(f"the heading ({head!r})", head == "PU_SWITCH - STATES")
    slot_w, sy = d("SLOT_W"), d("STATE_Y")
    sw, sh = _kernel_define(UG, "PU_SWITCH_W"), _kernel_define(UG,
                                                                "PU_SWITCH_H")
    x0 = px + (pw - 4 * slot_w) // 2
    tracks, knobs = [], []
    for k in range(4):
        sx = x0 + k * slot_w + (slot_w - sw) // 2
        ty = sy + (sh + 4 - sh) // 2
        tracks.append(at(ox + sx + 20, oy + ty + 3))
        knobs.append(at(ox + sx + 4 + 7, oy + ty + 4 + 7))
    ground = at(ox + px + 5, oy + 30)
    ring = at(ox + x0 + 2 * slot_w + (slot_w - sw) // 2 - 4,
              oy + sy + 2 + sh // 2)
    seg_on, knob_off = hexdef("PU_N_SEG_ON"), hexdef("PU_N_KNOB_OFF")
    check(f"pu_switch's states: off ({tracks[0]}), on in the accent "
          f"({tracks[1]}), focused with the thread round it ({ring}), "
          f"unavailable at two fifths ({knobs[3]} = {knob_off} over "
          f"{ground} at 102)",
          near(tracks[0], seg_on, 8) and near(tracks[1], acc, 8) and
          near(ring, acc, 8) and
          near(knobs[3], mix(knob_off, ground, 102), 6) and
          near(knobs[0], knob_off, 6))
    code0 = q.read_ui(ox + px + 14, oy + ph + 24, pw - 20, px=12,
                      face="jbmono", screen=scr)
    check(f"its first line of C ({code0!r})",
          code0 == dict(cat)["pu_switch"])

    # the one to try
    lx, ly = px + 96, ph - d("TRY_DY") + 8
    lw = min(pw - 120, 220)
    seen = len(q.serial())
    q.click(ox + lx + lw - sw // 2, oy + ly + 2 + sh // 2)
    q.mouse_goto(*away)
    # To the end of the line: the value follows the words
    q.wait_after(seen, "[swatch] sent PU_CHANGED", 10, line=True)
    time.sleep(0.6)
    _, _, at = q.screen_raw()
    live = at(ox + lx + lw - sw + 20, oy + ly + 2 + 3)
    check(f"the one to try, clicked, sends PU_CHANGED 0 and is off "
          f"({live})", "[swatch] sent PU_CHANGED 0" in q.serial()[seen:] and
          not near(live, acc, 30))

    # pu_button: pressed
    check("pu_button chosen", choose(0, "pu_button"))
    _, _, at = q.screen_raw()
    x0 = px + (pw - 4 * slot_w) // 2
    rest = at(ox + x0 + 4 + 6, oy + sy + 16)
    pressed = at(ox + x0 + slot_w + 4 + 6, oy + sy + 16)
    check(f"its states: at rest the accent ({rest}), pressed ugui.h's "
          f"pressed indigo ({pressed})",
          near(rest, acc, 8) and near(pressed, hexdef("PU_N_PRESSED"), 8))

    # pu_field: wrong
    check("pu_field chosen", choose(1, "pu_field"))
    scr = q.screen_raw()
    _, _, at = scr
    fx, fy = px + 110, sy + 2 * d("ROW_STEP")
    fh = 24
    stitch = at(ox + fx + 30, oy + fy + fh - 1)
    why = q.read_ui(ox + fx, oy + fy + fh + 15, 220, px=12, face="inter",
                    fg=N["app_danger"], screen=scr)
    check(f"wrong: its stitch madder ({stitch}) and why under it "
          f"({why!r})", near(stitch, N["app_danger"], 10) and
          why == "A port is 1 to 65535")

    # pu_card, pu_avatar, pu_side: drawn
    names_ = [n for n, _ in cat]
    check("pu_card chosen", choose(names_.index("pu_card"), "pu_card"))
    scr = q.screen_raw()
    cx = px + (pw - slot_w) // 2 - 60
    head = q.read_ui(ox + cx + 24, oy + sy - 10 + 24 + 9, 120, px=12,
                     face="interb", screen=scr)
    _, _, at = scr
    card = at(ox + cx + 6, oy + sy + 70)
    check(f"pu_card: its ground ({card}) and its heading in capitals "
          f"({head!r})", near(card, hexdef("PU_N_CARD"), 4) and
          head == "WINDOW")
    check("pu_avatar chosen", choose(names_.index("pu_avatar"), "pu_avatar"))
    _, _, at = q.screen_raw()
    ax = px + (pw - 4 * slot_w) // 2 + slot_w + (slot_w - 48) // 2
    ring_, gap, mid = (at(ox + ax + 1, oy + sy + 24),
                       at(ox + ax + 4, oy + sy + 24),
                       at(ox + ax + 10, oy + sy + 24))
    check(f"pu_avatar: Cochineal, ringed with a gap ({ring_}, {gap}, "
          f"{mid})", near(ring_, (0xD1, 0x52, 0xA6), 30) and
          near(mid, (0xD1, 0x52, 0xA6), 6) and not near(gap, mid, 30))

    # Night | Linen in the theme bar (win_theme_bar), where
    # Swatch.dc.html has it: placed from look.h's numbers and Inter
    # Bold's advances, its words read off the bar
    bold = UiFont.shared(L["TSEG_PX"], "interb")

    def width(s):
        return (sum(bold.glyph(c)[0] for c in s) + 63) >> 6

    wx, wy, ww = ox - 1, oy - L["WEAVE_TITLE_H"] - 1, cw + 2
    caps = (wx + ww - L["WEAVE_CAP_RIGHT"] - L["WEAVE_CAP_PAD"] -
            3 * L["WEAVE_BTN"] - 2 * L["WEAVE_BTN_GAP"])
    words = ("Night", "Linen")
    parts = [width(t) + 2 * L["TSEG_WORD_PAD"] for t in words]
    gw = sum(parts) + 2 * L["TSEG_PAD"]
    gx = caps - L["WEAVE_CAP_PAD"] - L["TSEG_GAP"] - gw
    gy = wy + L["SELVEDGE_H"] + (L["WEAVE_BAR_H"] - L["TSEG_H"]) // 2
    xs = [gx + L["TSEG_PAD"], gx + L["TSEG_PAD"] + parts[0]]
    base = ui_font_baseline_in(L["TSEG_PX"], gy, L["TSEG_H"])
    piece_y = gy + L["TSEG_PAD"] + 2

    def bar_state(scr):
        _, _, at = scr
        read = [q.read_ui(xs[k] + (parts[k] - width(t)) // 2, base,
                          parts[k], px=L["TSEG_PX"], face="interb",
                          screen=scr) for k, t in enumerate(words)]
        return read, [at(xs[k] + 3, piece_y) for k in range(2)]

    scr = q.screen_raw()
    read, fills = bar_state(scr)
    _, _, at = scr
    edge = at(gx + gw // 2, gy)
    check(f"Night | Linen in the title bar ({read}), Night filled "
          f"({fills[0]}), Linen in the well ({fills[1]}), a line round it "
          f"({edge})", read == list(words) and
          near(fills[0], rgb(L["NIGHT_TSEG_ON"]), 4) and
          near(fills[1], rgb(L["NIGHT_TSEG_BG"]), 4) and
          near(edge, rgb(L["NIGHT_TSEG_LINE"]), 4))
    title_base = ui_font_baseline_in(L["WEAVE_TITLE_PX"],
                                     wy + L["SELVEDGE_H"], L["WEAVE_BAR_H"])
    name_x = wx + L["WEAVE_BAR_LEFT"] + L["WEAVE_TITLE_ICON"] + \
        L["WEAVE_TITLE_GAP"]
    name = q.read_ui(name_x, title_base, 80, px=L["WEAVE_TITLE_PX"],
                     face="interb", screen=scr)
    tb = UiFont.shared(L["WEAVE_TITLE_PX"], "interb")
    name_w = (sum(tb.glyph(c)[0] for c in "Swatch") + 63) >> 6
    rest = q.find_ui(name_x + name_w + 4, gx - L["TSEG_GAP"], title_base,
                     px=L["WEAVE_TITLE_PX"], face="inter", screen=scr,
                     charset=UiFont.CHARSET + "\u00b7")
    check(f"beside it the title, as the design's ({name!r}, {rest!r})",
          name == "Swatch" and rest == "ProtonUI v2 \u00b7 every control, live")
    corner = at(ox + px + pw - d("THEME_W") // 2 - 8, oy + 8 + 4)
    check(f"and not on the preview: its corner is the preview's ground "
          f"({corner})", near(corner, at(ox + px + 5, oy + 30), 4))

    # Linen, clicked in the bar: the preview's ground. Since this click:
    # the first Swatch said Linen already
    seen = len(q.serial())
    q.click(xs[1] + parts[1] // 2, gy + L["TSEG_H"] // 2)
    q.mouse_goto(*away)
    q.wait_after(seen, "[swatch] theme Linen", 10)
    time.sleep(0.8)
    scr = q.screen_raw()
    _, fills = bar_state(scr)
    _, _, at = scr
    g = at(ox + px + 5, oy + 30)
    win_g = at(ox + side_x + side_w // 2, oy + ch - 20)
    check(f"Linen clicked in the bar: filled there ({fills[1]}), Night in "
          f"the well ({fills[0]})",
          near(fills[1], rgb(L["NIGHT_TSEG_ON"]), 4) and
          near(fills[0], rgb(L["NIGHT_TSEG_BG"]), 4))
    check(f"Linen: the preview's ground is Linen's ({g}), the window's "
          f"still Night's ({win_g})",
          near(g, rgb(L["LINEN_WIN_BG"]), 6) and
          not near(win_g, rgb(L["LINEN_WIN_BG"]), 40))
    q.click(xs[0] + parts[0] // 2, gy + L["TSEG_H"] // 2)
    q.mouse_goto(*away)
    q.wait_serial("[swatch] theme Night", timeout=10)

    # pu_menu: a right click on the one to try
    check("pu_menu chosen", choose(names_.index("pu_menu"), "pu_menu"))
    seen = len(q.serial())
    q.mouse_goto(ox + lx + 100, oy + ly + 16)
    time.sleep(0.4)
    q.mouse_button(True, "right")
    q.mouse_button(False, "right")
    q.wait_after(seen, "[swatch] sent PU_MENU", 10)
    rh = max(_kernel_define(UG, "PU_TARGET_POINTER"), 28)
    q.click(ox + lx + 100 + 40, oy + ly + 16 + 5 + rh + rh // 2)
    q.mouse_goto(*away)
    # To the end of the line: the choice follows the words
    said = q.wait_after(seen, "[swatch] sent PU_CHOSEN", 10, line=True)
    check("a right click opens the toolkit's menu; its second line comes "
          "back as PU_CHOSEN 1", "[swatch] sent PU_CHOSEN 1" in said)

    # pu_sheet: the question over the window
    check("pu_sheet chosen", choose(names_.index("pu_sheet"), "pu_sheet"))
    q.click(ox + lx + 70, oy + ly + 16)
    q.mouse_goto(*away)
    time.sleep(1)
    scr = q.screen_raw()
    _, _, at = scr
    gw = min(cw - 40, _kernel_define(UG, "PU_SHEET_W"))
    gh = _kernel_define(UG, "PU_SHEET_H")
    gx, gy = (cw - gw) // 2, (ch - gh) // 2
    selv = at(ox + gx + gw // 2, oy + gy + 1)
    title = q.read_ui(ox + gx + 20, oy + gy + 36, gw - 40, px=15,
                      face="interb", screen=scr)
    check(f"the question over the window, a madder selvedge ({selv}), its "
          f"title ({title!r})", near(selv, N["app_danger"], 10) and
          title == "Shut down now?")
    bh = 32
    by = gy + gh - bh - 16
    bw = (gw - 40 - 10) // 2
    yes_x = gx + 20 + bw + 10
    yes = at(ox + yes_x + 6, oy + by + bh // 2)
    seen = len(q.serial())
    q.click(ox + yes_x + bw // 2, oy + by + bh // 2)
    q.mouse_goto(*away)
    said = q.wait_after(seen, "[swatch] sent PU_PRESSED", 10, line=True)
    check(f"its yes is madder ({yes}) and comes back as PU_PRESSED 1",
          near(yes, N["app_danger"], 10) and
          "[swatch] sent PU_PRESSED 1" in said)

    # The other styles' lower bar: the theme bar smaller, left of the
    # Windows style's three buttons, the themes by that style's names in
    # DejaVu Sans Bold - and a click there chooses as in Weave's. (The Mac style's bar along
    # the top would lie over this window's title bar, at the screen's
    # top.)
    q.click(12, H // 2)
    time.sleep(0.5)
    check("'layout windows'", "saved" in q.sudo("set layout windows", "saved"))
    small = UiFont.shared(L["TSEG_PX_SMALL"], "bold")

    def swidth(t):
        return (sum(small.glyph(c)[0] for c in t) + 63) >> 6
    wwords = ("Dark", "Light")       # the themes by the style's names
    sparts = [swidth(t) + 2 * L["TSEG_WORD_SMALL"] for t in wwords]
    sgw = sum(sparts) + 2 * L["TSEG_PAD_SMALL"]
    sgx = wx + ww - 3 * L["WB_W"] - L["TSEG_GAP"] - sgw
    sxs = [sgx + L["TSEG_PAD_SMALL"], sgx + L["TSEG_PAD_SMALL"] + sparts[0]]
    line = rgb(L["NIGHT_TSEG_LINE"])
    sgy = None
    end = time.time() + 10
    while time.time() < end and sgy is None:
        time.sleep(0.5)
        scr = q.screen_raw()
        _, _, at = scr
        sgy = next((y for y in range(0, H // 2)
                    if at(sgx + sgw // 2, y) == line and
                    at(sgx + sgw // 2, y + L["TSEG_H_SMALL"] - 1) == line),
                   None)
    sread, sfill = [], []
    if sgy is not None:
        sbase = ui_font_baseline_in(L["TSEG_PX_SMALL"], sgy, L["TSEG_H_SMALL"])
        sread = [q.read_ui(sxs[k] + (sparts[k] - swidth(t)) // 2, sbase,
                           sparts[k], px=L["TSEG_PX_SMALL"], face="bold",
                           screen=scr) for k, t in enumerate(wwords)]
        sfill = [at(sxs[k] + 3, sgy + L["TSEG_PAD_SMALL"] + 2)
                 for k in range(2)]
    check(f"in the Windows style's bar: the themes by its names, Dark | "
          f"Light, smaller, by its buttons ({sread}, {sfill})",
          sread == list(wwords) and
          near(sfill[0], rgb(L["NIGHT_TSEG_ON"]), 4) and
          near(sfill[1], rgb(L["NIGHT_TSEG_BG"]), 4))
    if sgy is not None:
        seen = len(q.serial())
        q.click(sxs[1] + sparts[1] // 2, sgy + L["TSEG_H_SMALL"] // 2)
        q.mouse_goto(*away)
        end = time.time() + 10
        while time.time() < end and \
                "[swatch] theme Linen" not in q.serial()[seen:]:
            time.sleep(0.3)
        check("and Linen clicked there is chosen",
              "[swatch] theme Linen" in q.serial()[seen:])
        # Since this click: Night was said in the Weave style's bar
        seen = len(q.serial())
        q.click(sxs[0] + sparts[0] // 2, sgy + L["TSEG_H_SMALL"] // 2)
        q.mouse_goto(*away)
        q.wait_after(seen, "[swatch] theme Night", 10)
    q.click(12, H // 2)
    time.sleep(0.5)
    q.sudo("set layout weave", "saved")
    end = time.time() + 10
    while time.time() < end and \
            q.serial().count("the Weave style") < 2:
        time.sleep(0.3)
    time.sleep(1)

    # Start a program
    seen = len(q.serial())
    q.click(ox + rx + 60, oy + d("TPL_Y") + d("TPL_STEP") + 20)
    q.wait_serial("[swatch] template Settings-like", timeout=10)
    q.click(ox + rx + d("RIGHT_W") // 2, oy + ch - 50 + 18)
    q.mouse_goto(*away)
    out = q.wait_after(seen, "[swatch] made", 15, line=True)
    m = re.search(r"\[swatch\] made (\S+) from Settings-like", out)
    path = m.group(1) if m else ""
    check(f"Make it: the project from Settings-like ({path})",
          path.endswith("/Projects/backup-check"))
    # the keys to the shell: a click on the desktop left of Swatch (the
    # usual place, top right, is under its window)
    q.click(12, H // 2)
    time.sleep(0.5)
    main_c = q.command("cat Projects/backup-check/src/main.c",
                       "page_of, 0, 3, 0);", timeout=20)
    check("its main.c is the template's, with its name",
          "/* backup-check: sections and rows" in main_c and
          "pu_side(&ui, 8, 10, 160, page_of, 0, 3, 0);" in main_c and
          'win_create(600, 380, "backup-check")' in main_c)
    meta = q.command("cat Projects/backup-check/.code/project",
                     "active=", timeout=20)
    run_line = re.search(r"run=([^\r\n]*)", meta)
    run_line = run_line.group(1) if run_line else ""
    check(f"Code's Run builds it with clang and starts it ({run_line!r})",
          run_line == "/usr/bin/clang -O2 src/main.c -o backup-check && "
          "./backup-check")
    first = q.command("cat .code-projects", "backup-check", timeout=20)
    check("first among Code's projects", path and path in first)
    end = time.time() + 20
    ps = ""
    while time.time() < end and "gcode" not in ps:
        ps = q.command("ps", "thread64", timeout=10)
        time.sleep(1)
    check("and Code is running", "gcode" in ps)


def rgb(v):
    return ((v >> 16) & 255, (v >> 8) & 255, v & 255)


if __name__ == "__main__":
    sys.exit(main())
