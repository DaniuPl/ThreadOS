#!/usr/bin/env python3
"""ThreadOS smoke test: the installer on a screen of its own (ginstal).

Installing is not one task among others. While a disk is being written
to, a dock and somebody's other windows within reach are not a
convenience - they are a way to click something else by mistake. So
'install' takes the WHOLE screen: the compositor runs with no bar, no
dock, no menu and no other window, and the installer draws every pixel
of it (win_full) - the night's ground of docs/weave/canvas/Install1-5:
try it or install it; where; what will change; writing; done.

This group checks both halves of that: that nothing of the desktop is
there, and that everything the program says can be read off the screen,
in the font the kernel drew it with - Inter, since the installer is in
Weave whatever the settings say.

The machine is started from a disc under UEFI at a shell - the
shipped disc and stick start the installer by themselves (t_isoinstall,
t_stick), and this group starts it from the shell to watch it from the
first frame. The disc hands the installer the
kernel's file and threadboot, as the real one does. The disk of the
'other machine' hangs behind an AHCI controller with somebody else's
boot loader on it. What lands there is read back by mtools byte for
byte; and at the end that disk is booted on its own, which is the only
proof that installing installed anything.

Run on its own or through scripts/run_tests.py.
"""

import os
import re
import shutil
import struct
import subprocess
import sys
import tempfile
import time

sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
from ptest import *          # noqa: F401,F403
from ptest import (check, summary, no64, make_gpt_disk, gpt_intact,
                   neighbours_intact, mtools_ok, fat_format, fat_mkdirs,
                   fat_put, fat_get, _kernel_define)

ESP_START = 2048
ESP_SECTORS = 204800

OVMF_CODE = "/usr/share/OVMF/OVMF_CODE_4M.fd"
OVMF_VARS = "/usr/share/OVMF/OVMF_VARS_4M.fd"
ROOT = os.path.dirname(os.path.dirname(os.path.dirname(
    os.path.abspath(__file__))))
# The loader of the same build as the kernel under test - which is not
# always build/ (make BUILD=...)
BUILD = os.path.dirname(os.path.abspath(KERNEL64))
LOADER = os.path.join(BUILD, "BOOTX64.EFI")

FOREIGN = b"MZ-this-is-somebody-elses-bootmgfw-" * 300

# --- the installer's own measures and colours, out of user/ginstal.c ----
GI = "user/ginstal.c"


def gi(name):
    return _kernel_define(GI, name)


def gi_rgb(name):
    with open(os.path.join(ROOT, GI)) as fh:
        m = re.search(r"#define\s+%s\s+0x([0-9A-Fa-f]{6})" % name, fh.read())
    v = int(m.group(1), 16)
    return (v >> 16, (v >> 8) & 255, v & 255)


BG = gi_rgb("C_BG")
ACCENT = gi_rgb("C_ACCENT")
DANGER = gi_rgb("C_DANGER")
BTN = gi_rgb("C_BTN")
# The colours text is in, from the brightest to the faintest
INKS = [gi_rgb(n) for n in ("C_TEXT", "C_SUB", "C_QUIET", "C_DIM", "C_FAINT",
                            "C_ACCENT_TEXT", "C_DANGER_TEXT", "C_GOOD_TEXT",
                            "C_PART_TEXT")] + [(255, 255, 255)]
# Weave's lettering: Inter, its bold, and JetBrains Mono for paths
SANS = ("inter", "interb")
MONO = ("jbmono",)
# The installer runs in Polish here, so its letters, the dash and the
# middle dot have to be among the ones the screen is read with
POLISH = UiFont.CHARSET + "ąćęłńóśźż" \
    "ĄĆĘŁŃÓŚŹŻ—·"


def mid(top, h, px):
    """ud_baseline: where text of size px centred in a band goes"""
    return ui_font_baseline_in(px, top, h)


def blob(path):
    with open(path, "rb") as fh:
        return fh.read()


def initrd_file(path, name):
    """One file out of a TIRD initrd (scripts/mkinitrd.py)"""
    data = blob(path)
    if data[:4] != b"TIRD":
        return None
    count = struct.unpack_from("<I", data, 4)[0]
    for i in range(count):
        at = 8 + i * 24
        nm = data[at:at + 16].split(b"\0")[0].decode()
        off, size = struct.unpack_from("<II", data, at + 16)
        if nm == name:
            return data[off:off + size]
    return None


def version_of(initrd):
    v = initrd_file(initrd, "version")
    return v.decode().strip() if v else None


def size_mib(mib):
    """A size the way the installer writes one (add_size_mib)"""
    if mib < 1000:
        return "%d MB" % mib
    tenths = mib * 10 // 1024
    if tenths >= 1000:
        return "%d GB" % (tenths // 10)
    return "%d.%d GB" % (tenths // 10, tenths % 10)


def size_bytes(n):
    """... and a file's (add_size_bytes)"""
    kib = n // 1024
    if kib < 1000:
        return "%d KB" % max(kib, 1)
    tenths = kib * 10 // 1024
    if tenths < 1000:
        return "%d.%d MB" % (tenths // 10, tenths % 10)
    return "%d MB" % (tenths // 10)


# --- where things are ------------------------------------------------------
# The installer has two sets of measures (ginstal.c): the design's from
# BIG_MIN_W x BIG_MIN_H up - a laptop's panel, and the screen a stick's
# own loader leaves (1280 x 800 under OVMF) - and the _S ones below, as
# on the 800 x 600 GRUB gives this test. Every reader takes the set from
# the size of the picture it reads.
SW, SH = 800, 600
SMALL = gi("SMALL_PX_S")
BODY = gi("BODY_PX_S")


class Lay:
    """The measures of one screen: m("EDGE") is EDGE or EDGE_S, b(big,
    small) one of the literals ginstal.c writes as big ? x : y"""
    def __init__(self, w, h):
        self.w, self.h = w, h
        self.big = w >= gi("BIG_MIN_W") and h >= gi("BIG_MIN_H")

    def m(self, name):
        return gi(name if self.big else name + "_S")

    def b(self, big, small):
        return big if self.big else small

    def btn_top(self):
        return self.h - self.m("BTN_BOTTOM") - self.m("BTN_H")

    def h1(self):
        return (self.m("H1_BASE"), self.m("H1_PX"))

    def sub(self):
        return (self.m("SUB_BASE"), self.m("SUB_PX"))


def lay(screen):
    return Lay(screen[0], screen[1])


H1 = Lay(SW, SH).h1()
SUB = Lay(SW, SH).sub()
EDGE = gi("EDGE_S")
BTN_H = gi("BTN_H_S")
BTN_TOP = Lay(SW, SH).btn_top()

# The screen's size as home() last found it: where the pointer goes to
# keep out of the way
_SIZE = [SW, SH]

# Where the installer's pixels are, as installer_up found them: x, y, w
# and h, or w None for the whole screen. With no run of frames that
# large for its buffer (memory full, t_swapinstall) it stays a window in
# the middle of the kiosk, and every reader reads, and every click lands,
# in that window's own coordinates.
_VIEW = [0, 0, None, None]


def raw(q):
    """The installer's picture as (w, h, pixel), in its own coordinates"""
    w, h, at = q.screen_raw()
    ox, oy, vw, vh = _VIEW
    if vw is None:
        return w, h, at
    return vw, vh, (lambda x, y: at(x + ox, y + oy))


def view():
    """What installer_up found: (x, y, w, h), w None for the screen"""
    return tuple(_VIEW)


def read_line(q, base, px, x0=0, x1=None, faces=SANS, screen=None,
              colours=INKS):
    """One line of the installer's text, every piece of it. A space
    between two words grows with the letters: at the design's 40 px it
    is wider than the gap that parts two pieces of a line at 13, and a
    word read on its own, from where its ink starts, can end early"""
    screen = screen or raw(q)
    return q.read_ui_lines(x0, screen[0] if x1 is None else x1, [base],
                           px=px, faces=faces, screen=screen,
                           colours=colours, charset=POLISH,
                           gap=max(14, px * 5 // 8))


def read_lines(q, items, screen=None):
    """Several lines off one picture: (base, px[, x0, x1, faces,
    colours]) each - the colours when the line's own grey is known, as
    the installer's greys lie close together"""
    screen = screen or raw(q)
    out = []
    for it in items:
        base, px = it[0], it[1]
        x0 = it[2] if len(it) > 2 else 0
        x1 = it[3] if len(it) > 3 else None
        faces = it[4] if len(it) > 4 else SANS
        colours = it[5] if len(it) > 5 else INKS
        out.append(read_line(q, base, px, x0, x1, faces, screen, colours))
    return "\n".join(out)


def home(q):
    """Learns the screen's size and pushes the pointer into its top left
    corner, from where every later move is counted"""
    w, h, _ = q.screen_raw()
    _SIZE[:] = [w, h]
    q.mouse_move(-(w + 100), -(h + 100))
    q.mx = q.my = 0


def pointer_away(q):
    """The pointer is drawn over the screen, and a glyph with half a
    cursor on it is a glyph nothing can read: into the corner, where
    the installer draws nothing"""
    q.mouse_goto(_SIZE[0] - 4, _SIZE[1] - 4)
    time.sleep(0.4)


def click(q, x, y):
    q.mouse_goto(_VIEW[0] + x, _VIEW[1] + y)
    q.mouse_click()
    pointer_away(q)


def poll(q, read, want, timeout=30):
    """Reads until the words appear (the screen is redrawn when the
    program gets round to it), and returns the last reading"""
    text = ""
    deadline = time.time() + timeout
    while time.time() < deadline:
        text = read(q)
        if all(w in text for w in ([want] if isinstance(want, str)
                                   else want)):
            return text
        time.sleep(0.6)
    return text


def buttons(q, screen=None):
    """The buttons along the bottom, left to right: (x0, x1, colour)
    from a row through them above their words - accent, madder or the
    quiet one; one that cannot be pressed yet is only a dashed outline
    on the ground and is not among them"""
    screen = screen or raw(q)
    w, h, at = screen
    y = lay(screen).btn_top() + 4
    runs, x = [], 0
    while x < w:
        c = at(x, y)
        if c in (ACCENT, DANGER, BTN):
            x0 = x
            while x < w and at(x, y) == c:
                x += 1
            if x - x0 > 20:
                runs.append((x0, x - 1, c))
        x += 1
    return runs


def button_words(q, screen=None):
    """The words of the buttons along the bottom: each read on its own
    button, and those of a button that cannot be pressed yet on the
    ground between them"""
    screen = screen or raw(q)
    L = lay(screen)
    px = L.m("BTN_PX")
    base = mid(L.btn_top(), L.m("BTN_H"), px)
    words, x = [], 0
    for x0, x1, c in buttons(q, screen) + [(L.w, L.w, None)]:
        if x0 - x > 24:
            words.append(read_line(q, base, px, x, x0 - 4, screen=screen))
        if c is not None:
            words.append(read_line(q, base, px, x0 + 4, x1 - 4,
                                   screen=screen))
        x = x1 + 4
    return " | ".join(w for w in words if w)


def press(q, colour):
    """Clicks the button of that colour; False when there is none"""
    screen = raw(q)
    L = lay(screen)
    for x0, x1, c in buttons(q, screen):
        if c == colour:
            click(q, (x0 + x1) // 2, L.btn_top() + L.m("BTN_H") // 2)
            return True
    return False


# The first screen
def start_name(q, screen=None):
    """The name under the mark and the version under the name
    (draw_start)"""
    screen = screen or raw(q)
    L = lay(screen)
    lg, ly, npx = L.m("LOGO"), L.m("LOGO_Y"), L.m("NAME_PX")
    base = ly + lg + L.b(34, 28) + npx * 3 // 4
    return (read_line(q, base, npx, screen=screen),
            read_line(q, base + L.b(34, 26), L.b(13, 12), faces=MONO,
                      screen=screen))


def choice_rect(which, screen=(SW, SH)):
    """'try' or 'install': the card's x, y, w, h (draw_start)"""
    L = lay(screen)
    cw, gap, cy = L.m("CHOICE_W"), L.m("CHOICE_GAP"), L.m("CHOICE_Y")
    x = (L.w - 2 * cw - gap) // 2 + (cw + gap if which == "install" else 0)
    return x, cy, cw, L.b(212, 166)


CARD = gi_rgb("C_CARD")


def chips(q, screen):
    """The chips at the top right - the keyboard, the language - each
    found by its fill along a row above its words and read inside it
    (chip)"""
    w, h, at = screen
    L = lay(screen)
    px, top = L.m("SMALL_PX"), L.b(20, 12)
    base, y, x, out = mid(top, L.b(32, 28), px), top + 3, w // 2, []
    while x < w:
        if at(x, y) == CARD:
            x0 = x
            while x < w and at(x, y) == CARD:
                x += 1
            if x - x0 >= 20:
                out.append(q.find_ui(x0 + 2, x - 2, base, px=px,
                                     face="inter", colours=INKS,
                                     charset=POLISH, screen=screen))
        x += 1
    return " | ".join(out)


def read_start(q):
    screen = raw(q)
    L = lay(screen)
    x, y, w, h = choice_rect("try", screen)
    pad, ic, tpx = L.b(26, 18), L.b(44, 36), L.b(22, 17)
    bpx, line = L.b(14, 12), L.b(21, 17)
    ty = y + pad + ic + L.b(12, 10)
    body = ty + tpx + 4 + L.b(12, 8)
    px = L.m("SMALL_PX") + 1
    # (the top line from past the saffron dot before it)
    lines = [(mid(L.b(26, 14), 20, px), px, L.m("EDGE") + 14, L.w // 2 + 60,
              SANS, [gi_rgb("C_QUIET")]),
             (mid(ty, tpx + 4, tpx), tpx)]
    lines += [(mid(body + line * i, line, bpx), bpx) for i in range(3)]
    lines.append((L.h - L.b(36, 18) - 4, px))
    return read_lines(q, lines, screen) + "\nchips: " + chips(q, screen)


# Where
PART = gi_rgb("C_PART")
PART_ESP = gi_rgb("C_PART_ESP")


def bar_words(q, top, screen):
    """What each segment of a bar of the disk says: the segments are
    found by their colours along a row above their words - somebody's
    partitions grey, the EFI partition lighter, ThreadOS's words on a
    plate of the thread's colour - and each is read inside itself"""
    w, h, at = screen
    L = lay(screen)
    px = L.m("SMALL_PX")
    base = mid(top, L.m("BAR_H"), px)
    y, x, out = top + 6, 0, []
    while x < w:
        c = at(x, y)
        if c in (PART, PART_ESP, ACCENT):
            x0 = x
            while x < w and at(x, y) == c:
                x += 1
            if x - x0 >= 16:
                best = ""
                for face in SANS:
                    got = q.find_ui(x0 + 3, x - 3, base, px=px, face=face,
                                    colours=INKS, charset=POLISH,
                                    screen=screen)
                    if len(got) > len(best):
                        best = got
                out.append(best)
        x += 1
    return " | ".join(out)


def mode_rect(which, screen=(SW, SH)):
    """'beside' or 'whole': the card (draw_where)"""
    L = lay(screen)
    mw, gap, my = L.m("MODE_W"), L.b(24, 16), L.m("MODE_Y")
    mw = min(mw, (L.w - 2 * L.m("EDGE") - gap) // 2)
    x = (L.w - 2 * mw - gap) // 2 + (mw + gap if which == "whole" else 0)
    return x, my, mw, L.b(128, 100)


def fresh_rect(screen=(SW, SH)):
    """The row under the cards that starts ThreadOS afresh, there when
    the disk has a partition of ours (fresh_row): x, y, w, h"""
    L = lay(screen)
    x, y, w, h = mode_rect("beside", screen)
    pw = min(gi("WIDE"), L.w - 2 * L.m("EDGE"))
    return (L.w - pw) // 2, y + h + L.b(12, 10), pw, L.b(60, 46)


def read_fresh(q, screen=None):
    """That row: its name, the partition at the right (smaller, in the
    mono face, on the name's baseline), and the line under them"""
    screen = screen or raw(q)
    L = lay(screen)
    x, y, w, h = fresh_rect(screen)
    tpx, bpx = L.b(15, 13), L.m("SMALL_PX")
    pad, box = L.b(18, 12), L.b(20, 16)
    top = y + (h - (tpx + 6 + bpx)) // 2
    tx = x + pad + box + 14
    return read_lines(q, [(top + tpx, tpx, tx, x + w // 2),
                          (top + tpx, bpx, x + w // 2, x + w - pad, MONO),
                          (top + tpx + 6 + bpx, bpx, tx, x + w - pad)],
                      screen)


def read_where(q, fresh=False):
    """The Where screen; 'fresh' when the row that starts ThreadOS
    afresh stands between the cards and the panel of the disk"""
    screen = raw(q)
    L = lay(screen)
    x, y, w, h = mode_rect("beside", screen)
    tpx, bpx, line = L.b(18, 15), L.m("BODY_PX"), L.m("BODY_LINE")
    spx, lpx, bar = L.m("STEP_PX"), L.m("SMALL_PX"), L.m("BAR_H")
    ty = y + L.b(20, 14)
    lines = [(mid(L.m("STEP_Y") + L.m("STEP_DOT") + 6, spx + 4, spx), spx),
             L.h1(), L.sub(), (mid(ty, tpx + 4, tpx), tpx)]
    lines += [(mid(ty + tpx + 10 + line * i, line, bpx), bpx)
              for i in range(3)]
    # the panel of the disk: NOW, its bar, AFTER, its bar, the line under
    py = y + h + L.b(30, 14) + L.b(22, 14)
    if fresh:
        py = fresh_rect(screen)[1] + L.b(60, 46) + L.b(16, 12) + L.b(22, 14)
    now = py + lpx + 6
    after = now + bar + L.b(18, 10) + lpx + 6
    x = (L.w - min(gi("WIDE"), L.w - 2 * L.m("EDGE"))) // 2 + L.b(22, 14) + 2
    note = after + bar + bpx + L.b(14, 10)
    lines += [(py + lpx, lpx), (after - 6, lpx),
              (note, bpx, x), (note, bpx, x + 12)]
    return "\n".join([read_lines(q, lines, screen),
                      "now: " + bar_words(q, now, screen),
                      "after: " + bar_words(q, after, screen)])


# What will change
def check_box(L, rows):
    """Where draw_check puts things for a list 'rows' long: the left,
    the width, the lists' top, an item's height, the head of a list,
    the panel of the word's top and its height"""
    full = min(924, L.w - 2 * L.m("EDGE"))
    y, ih = L.m("LIST_Y"), L.m("ITEM_H")
    fh = L.m("FIELD_H")
    ph = fh + 2 * L.b(18, 12)
    head = L.b(22, 14) * 2 + L.m("SMALL_PX") + L.b(14, 10) - L.b(10, 8)
    # a screen too short for the design's spacing: the items close up
    room = (L.h - L.m("BTN_BOTTOM") - L.m("BTN_H") - L.b(26, 18) - y - ph -
            L.b(26, 12) - head - L.b(26, 18))
    if rows and rows * ih > room:
        ih = max(int(room / rows), gi("ITEM_H_S"))
    py = y + head + rows * ih + L.b(26, 12)
    return (L.w - full) // 2, full, y, ih, py, ph


def read_check(q, rows):
    """The two lists, the word's panel and the note under it
    (draw_check, list_card): 'rows' is the longer list's length"""
    screen = raw(q)
    L = lay(screen)
    x, full, y, ih, py, ph = check_box(L, rows)
    gap = L.b(24, 12)
    lw = (full - gap) * 5 // 9
    pad, left = L.b(22, 14), L.b(46, 34)
    spx, wpx = L.m("SMALL_PX"), L.b(14, 12)
    top = y + pad + spx + L.b(14, 10)
    lines = [L.h1(), L.sub(), (y + pad + spx - 2, spx)]
    for i in range(rows):
        iy = top + i * ih
        for base, px in ((iy + wpx - 2, wpx),
                         (iy + wpx - 2 + spx + L.b(7, 5), spx)):
            lines.append((base, px, x + left, x + lw, SANS + MONO))
            lines.append((base, px, x + lw + gap + left, x + full,
                          SANS + MONO))
    lpx, fw, fh = L.b(14, 12), L.m("FIELD_W"), L.m("FIELD_H")
    ttop = py + (ph - (lpx + 8 + spx)) // 2
    fx = x + full - pad - fw
    lines += [(ttop + lpx, lpx, x + pad, fx - 20),
              (ttop + lpx + 8 + spx, spx, x + pad, fx - 20),
              (mid(py + (ph - fh) // 2, fh, L.b(18, 15)), L.b(18, 15), fx,
               fx + fw, MONO),
              (py + ph + L.b(26, 18), L.m("BODY_PX"))]
    return read_lines(q, lines, screen)


def field_line(q, rows):
    """The colour of the line under the word's field: the thread's
    while it is empty, saffron for a wrong word, weld for the right one"""
    screen = raw(q)
    L = lay(screen)
    x, full, y, ih, py, ph = check_box(L, rows)
    fw, fh = L.m("FIELD_W"), L.m("FIELD_H")
    fx = x + full - L.b(22, 14) - fw
    return screen[2](fx + fw // 2, py + (ph - fh) // 2 + fh - 1)


# Writing, and where it stopped
def read_work(q):
    """The writing screen: the percentage, or the heading of a failure;
    the line under it; and the first lines under the cloth, where the
    reason for a failure that has one is said (draw_work)"""
    screen = raw(q)
    L = lay(screen)
    gy, row, wpx = L.m("LOG_Y"), L.m("LOG_ROW"), L.b(14, 12)
    base, sub = L.sub()
    lines = [L.h1(), (L.m("PCT_BASE"), L.m("PCT_PX")), (base, sub),
             (base + 6, sub)]
    lines += [(gy + i * row + wpx, wpx) for i in range(4)]
    return read_lines(q, lines, screen)


# Done
def read_done(q, rows=2):
    screen = raw(q)
    L = lay(screen)
    d, top, hpx = L.b(80, 56), L.b(118, 74), L.b(40, 26)
    hb = top + d + L.b(18, 12) + hpx * 3 // 4
    spx = L.m("SUB_PX")
    sb = hb + L.b(36, 26)
    my = sb + spx + 8 + L.b(30, 18)
    mw, rh = L.b(520, 440), L.b(48, 38)
    mx = (L.w - mw) // 2
    rpx, tpx = L.b(15, 13), L.m("SMALL_PX")
    lines = [(hb, hpx), (sb, spx), (sb + spx + 8, spx)]
    for r in range(rows):
        ry = my + 8 + r * rh
        lines.append((mid(ry, rh, rpx), rpx, mx + 60, mx + mw * 300 // 440))
        lines.append((mid(ry, rh, tpx), tpx, mx + mw * 300 // 440, mx + mw))
    lines.append((my + 16 + rows * rh + L.b(28, 20), L.m("BODY_PX")))
    return read_lines(q, lines, screen)


def is_installer(q):
    """The installer's ground in the corners, and its name on it"""
    w, h, at = q.screen_raw()
    return at(2, 2) == BG and at(w - 3, 2) == BG


def bare(q):
    """Samples along the top and the bottom edge: how many are the
    installer's ground, and how many the desktop's aurora"""
    w, h, at = raw(q)
    ground = aurora = 0
    # (a window's bottom corners are rounded by the compositor, over the
    # program's pixels; the screen's are not)
    r = 0 if _VIEW[2] is None else 16
    for y in (3, h - 6):
        for x in range(r, w - r, 8):
            if at(x, y) == BG:
                ground += 1
            if at(x, y) == aurora_px(x, y, w, h):
                aurora += 1
    return ground, aurora, 2 * len(range(r, w - r, 8))


def window_of(q):
    """The installer as a window in the middle of the kiosk: the box its
    ground fills across the middle of the screen, either way - or None"""
    w, h, at = q.screen_raw()
    xs = [x for x in range(w) if at(x, h // 2) == BG]
    ys = [y for y in range(h) if at(w // 2, y) == BG]
    if not xs or not ys:
        return None
    x0, x1, y0, y1 = xs[0], xs[-1], ys[0], ys[-1]
    # (inside the window's rounded corners, the ground)
    if x1 - x0 < 400 or y1 - y0 < 300 or not all(
            at(x, y) == BG for x in (x0 + 8, x1 - 8) for y in (y0 + 8, y1 - 8)):
        return None
    return [x0, y0, x1 - x0 + 1, y1 - y0 + 1]


def installer_up(q, timeout=60, window=False):
    """Waits for the installer on the whole screen (t_isoinstall,
    t_stick) - or, given window, as a window in the kiosk's frame too
    (t_swapinstall, see view()): its name under the logo and the version
    under the name, its ground along the top and the bottom edge and no
    aurora there. Returns (name, version, ground samples, aurora
    samples, samples)"""
    name = version = ""
    ground = aurora = n = 0
    deadline = time.time() + timeout
    while time.time() < deadline:
        # into the corner of this screen, whatever its size
        home(q)
        pointer_away(q)
        _VIEW[:] = [0, 0, None, None]
        box = None if is_installer(q) or not window else window_of(q)
        if box:
            _VIEW[:] = box
        if is_installer(q) or box:
            name, version = start_name(q)
            ground, aurora, n = bare(q)
            if name == "ThreadOS" and ground == n:
                break
        time.sleep(0.6)
    return name, version, ground, aurora, n


def shell_disc(work):
    """A GRUB disc that starts the kernel at its shell, handing over the
    two files the installer writes as modules, by the names threadboot
    gives them - boot/grub64.cfg's entry without the word 'install',
    made from the build under test"""
    root = os.path.join(work, "disc")
    os.makedirs(os.path.join(root, "boot", "grub"))
    shutil.copy(KERNEL64, os.path.join(root, "boot", "threados64.bin"))
    shutil.copy(INITRD64, os.path.join(root, "boot", "initrd64.img"))
    shutil.copy(LOADER, os.path.join(root, "boot", "threadboot.efi"))
    # And an application package, as a disc made after `make webkit`
    # brings one: the screen has to say what becomes of it
    os.makedirs(os.path.join(root, "boot", "apps"))
    apps = os.path.join(root, "boot", "apps", "probe.tapp")
    data = os.path.join(work, "pattern.bin")
    with open(data, "wb") as fh:
        fh.write(b"apps" * 65536)
    if subprocess.run([sys.executable,
                       os.path.join(ROOT, "scripts", "mktapp.py"), apps,
                       "--id", "probe", "--name", "Probe", "--version", "1",
                       "--arch", "x86_64", "--exec", "pattern.bin",
                       "pattern.bin=" + data],
                      capture_output=True).returncode:
        return None
    with open(os.path.join(root, "boot", "grub", "grub.cfg"), "w") as fh:
        fh.write("insmod all_video\nset gfxpayload=keep\n"
                 "set timeout=0\nset default=0\n"
                 'menuentry "ThreadOS 64 (shell)" {\n'
                 "    multiboot2 /boot/threados64.bin\n"
                 "    module2 /boot/initrd64.img initrd64\n"
                 "    module2 /boot/threados64.bin the kernel\n"
                 "    module2 /boot/threadboot.efi loader\n"
                 "    module2 /boot/apps/probe.tapp tapp\n}\n")
    iso = os.path.join(work, "shell.iso")
    made = subprocess.run(["grub-mkrescue", "-o", iso, root],
                          stdout=subprocess.DEVNULL,
                          stderr=subprocess.DEVNULL).returncode == 0
    return iso if made else None


def gpt_sizes(path):
    """{GPT name: size in MiB} of a disk image, read from its table"""
    out = {}
    with open(path, "rb") as fh:
        fh.seek(512)
        hdr = fh.read(92)
        lba, count, size = struct.unpack_from("<QII", hdr, 72)
        fh.seek(lba * 512)
        table = fh.read(count * size)
    for i in range(count):
        e = table[i * size:(i + 1) * size]
        if e[:16] == b"\0" * 16:
            continue
        first, last = struct.unpack_from("<QQ", e, 32)
        name = e[56:128].decode("utf-16-le").split("\0")[0]
        out[name] = (last - first + 1) // 2048
    return out


def main():
    print()
    print("--- the installer on the whole screen (ginstal) ---")

    reason = no64()
    if reason:
        print("SKIPPED: " + reason)
        return summary()
    if not mtools_ok():
        print("SKIPPED: no mtools")
        return summary()
    if not os.path.exists(LOADER):
        subprocess.run(["make", "BUILD=" + BUILD, "efi"], cwd=ROOT,
                       stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    if not os.path.exists(LOADER):
        print("SKIPPED: no build/BOOTX64.EFI (apt install clang lld)")
        return summary()
    if not os.path.exists(OVMF_CODE) or not os.path.exists(OVMF_VARS):
        print("SKIPPED: no OVMF firmware")
        return summary()
    if shutil.which("qemu-system-x86_64") is None:
        print("SKIPPED: no qemu-system-x86_64")
        return summary()

    work = tempfile.mkdtemp()
    target = tempfile.mktemp(suffix=".img")
    slog = tempfile.mktemp(suffix=".log")
    slog2 = tempfile.mktemp(suffix=".log")
    nvram = tempfile.mktemp(suffix=".fd")

    want_loader = blob(LOADER)
    want_kernel = blob(KERNEL64)
    want_initrd = blob(INITRD64)
    apps_said = None              # what the screen said of the package

    try:
        disc = shell_disc(work)
        check("the disc with the shell entry builds", disc is not None)
        if disc is None:
            return summary()
        want_apps = blob(os.path.join(work, "disc", "boot", "apps",
                                      "probe.tapp"))

        make_gpt_disk(target)
        made = fat_format(target, ESP_START, ESP_SECTORS, fat32=True,
                          label="LAPTOPESP")
        fat_mkdirs(target, ESP_START, ["/EFI", "/EFI/Microsoft",
                                       "/EFI/Microsoft/Boot"])
        fat_put(target, ESP_START, FOREIGN,
                "/EFI/Microsoft/Boot/bootmgfw.efi")
        check("the foreign machine's disk is ready (GPT + FAT32 from mtools)", made)
        parts = gpt_sizes(target)
        disk_mib = os.path.getsize(target) // (1024 * 1024)

        shutil.copy(OVMF_VARS, nvram)
        q = Qemu(KERNEL, INITRD, cdrom=disc, disk=target, sata=True,
                 serial=slog, qemu="qemu-system-x86_64",
                 uefi=(OVMF_CODE, nvram))
        try:
            q.wait_serial("thread64>", timeout=120)
            # Polish for the installer. The disk is somebody else's, so
            # there is nowhere to save the setting - it holds for this
            # boot, which is all the installer needs.
            q.command("sudo set language pl", "password:", timeout=30)
            said = q.command("thread", "set:", timeout=30, line=True)
            check("the language is set for this boot, with no disk to "
                  "keep it on", "could not write 'language'" in said)
            seen = len(q.serial())
            q.type_line("install")
            # A screen of a place to point from: the pointer goes into
            # the corner first and from there to a place on the screen,
            # since a place past its edge is not where it stops
            home(q)
            pointer_away(q)
            check("'install' takes the screen instead of refusing",
                  "the desktop is running" not in q.serial()[seen:])
            w, h, _ = q.screen_raw()
            check(f"the screen ({w} x {h}) is too small for the design's "
                  f"measures, so the installer's smaller ones are read",
                  (w, h) == (SW, SH) and SW < gi("BIG_MIN_W"))

            # --- the first screen: the name and the version, under the
            # mark - the version the initrd carries, read off the screen
            version = version_of(INITRD64)
            name, ver = "", ""
            deadline = time.time() + 60
            while time.time() < deadline:
                if is_installer(q):
                    name, ver = start_name(q)
                    if name == "ThreadOS" and ver:
                        break
                time.sleep(0.6)
            check(f"the installer's first screen says what this is "
                  f"('{name}')", name == "ThreadOS")
            check(f"and which version of it ('{ver}', the initrd says "
                  f"'{version}')", version and ver == version)

            # --- what is NOT on this screen. The menu bar and the dock
            # are the desktop, and the whole point of this mode is that
            # neither of them is within reach: along the top and the
            # bottom there is nothing but the installer's own ground
            ground, aurora, n = bare(q)
            check(f"no menu bar and no dock: the top and bottom edges are "
                  f"the installer's ground ({ground} of {n} samples, "
                  f"{aurora} of the aurora; the rest its warp threads)",
                  aurora == 0 and ground >= n - 8)

            # --- and what IS: the two ways, and the way out
            text = read_start(q)
            # (the reader takes this grey 'k' for an 'l' and stops there;
            # the words up to it say the thing)
            check("it says it runs from the stick", "Działa z nośni" in text)
            check("it says which keyboard is in use, and the language",
                  "Klawiatura: polska (programisty)" in text
                  and "Polski" in text)
            check("it offers two ways: trying it, and installing it",
                  "Wypróbuj" in text
                  and "Zainstaluj na tym komputerze" in text)
            check("and says what each means",
                  "Na tym komputerze" in text and "po wyłączeniu" in text
                  and "zanim cokolwiek trafi na dysk" in text)
            check("the machine it found: the disk behind an AHCI "
                  "controller, and its size",
                  "Dysk AHCI" in text and size_mib(disk_mib) in text)
            check("and the ways out that are not ways in: restarting and "
                  "switching off", "Uruchom ponownie" in text
                  and "Wyłącz" in text)

            # The language, for this boot: the chip at the top right
            # turns it to English and back
            click(q, SW - EDGE - 20, 26)
            text = poll(q, read_start, "Install on this computer")
            check("the language chip turns the installer to English",
                  "Install on this computer" in text and "English" in text)
            click(q, SW - EDGE - 20, 26)
            text = poll(q, read_start, "Zainstaluj na tym komputerze")
            check("and back to Polish",
                  "Zainstaluj na tym komputerze" in text)

            check("nothing on the disk has changed",
                  fat_get(target, ESP_START,
                          "/EFI/ThreadOS/threados64.bin") is None)

            # --- Where. The card that installs.
            x, y, w, h = choice_rect("install")
            click(q, x + w // 2, y + h // 2)
            text = poll(q, read_where, "Gdzie zainstalować ThreadOS?")
            check("installing asks where first",
                  "Gdzie zainstalować ThreadOS?" in text)
            check("on a thread of four steps",
                  all(s in text for s in ("Gdzie", "Sprawdź", "Zapis",
                                          "Gotowe")))
            check("about the disk it found",
                  "Dysk AHCI" in text and size_mib(disk_mib) in text)
            check("beside the other system is the way already chosen, and "
                  "it says what that means",
                  "Obok innego systemu" in text
                  and "Na partycję EFI, która już tu jest." in text)
            win, lin = parts.get("Windows"), parts.get("linux-root")
            check(f"the disk as its table says, partition by partition, "
                  f"with the table's own sizes ({win} and {lin} MB)",
                  win is not None and lin is not None
                  and "Windows · " + size_mib(win) in text
                  and "linux-root · " + size_mib(lin) in text)
            check("and after: those partitions untouched, ThreadOS only on "
                  "the EFI partition",
                  "Windows · bez zmian" in text
                  and "linux-root · bez zmian" in text
                  and "EFI + Thread" in text
                  and "inny system nadal się uruchomi" in text)
            b = buttons(q)
            check("the way on is the thread's colour",
                  [c for _, _, c in b] == [BTN, ACCENT])

            # The whole disk, picked: the bar after is ThreadOS's, and
            # the screen says in red what goes
            x, y, w, h = mode_rect("whole")
            click(q, x + w // 2, y + h // 2)
            text = poll(q, read_where, "partycje: 3")
            check("picking the whole disk says plainly what that erases",
                  "Wszystko na tym dysku zostanie usunięte — partycje: 3"
                  in text)
            check("and the disk after it is all ThreadOS's",
                  "ThreadOS · TFS4 · " in text and "EFI · " in text
                  and "bez zmian" not in text)
            b = buttons(q)
            check("and the way on turns madder",
                  [c for _, _, c in b] == [BTN, DANGER])
            check("still nothing on the disk has changed",
                  fat_get(target, ESP_START,
                          "/EFI/ThreadOS/threados64.bin") is None)

            x, y, w, h = mode_rect("beside")
            click(q, x + w // 2, y + h // 2)
            text = poll(q, read_where, "Windows · bez zmian")
            check("beside again", "Windows · bez zmian" in text)
            press(q, ACCENT)

            # --- What will change: five things written, four kept
            text = poll(q, lambda q: read_check(q, 5),
                        "To wszystko, co się zmieni")
            check("before writing, the screen lists everything that will "
                  "change", "To wszystko, co się zmieni" in text
                  and "ZOSTANIE ZAPISANE" in text
                  and "POZOSTANIE NIETKNIĘTE" in text)
            check("the loader, where it goes, and its size",
                  "threadboot, program rozruchowy" in text
                  and "/EFI/ThreadOS/BOOTX64.EFI · "
                  + size_bytes(len(want_loader)) in text)
            check("the system, with the size of the kernel and initrd "
                  "together (%s)" % size_bytes(len(want_kernel)
                                               + len(want_initrd)),
                  "System: jądro i initrd" in text
                  and "/EFI/ThreadOS · " + size_bytes(len(want_kernel)
                                                      + len(want_initrd))
                  in text)
            # Whether the package fits depends on how big the system
            # under test is; what the screen says has to be what happens
            if "Pakiety aplikacji" in text:
                apps_said = ("written" if "/EFI/ThreadOS/apps · "
                             + size_bytes(len(want_apps)) in text
                             else "left out" if "brak miejsca" in text
                             else None)
            check(f"the package the disc brought has a row of its own: "
                  f"its size, or no room ({apps_said})",
                  apps_said is not None)
            check("the fallback loader, since the name is free, and the "
                  "boot entry",
                  "/EFI/BOOT/BOOTX64.EFI" in text
                  and "Wpis rozruchowy ThreadOS" in text)
            check("and what it will not touch: both partitions, the files "
                  "on the EFI partition, the stick",
                  "Windows, " + size_mib(win) in text
                  and "linux-root, " + size_mib(lin) in text
                  and "Pliki na partycji EFI" in text
                  and "Nośnik" in text)
            check("it asks for a word, YES", "Wpisz YES" in text)
            check("and the button cannot be pressed before it",
                  [c for _, _, c in buttons(q)] == [BTN]
                  and "Zainstaluj" in button_words(q)
                  and field_line(q, 5) == ACCENT)

            # A word that is not the word
            q.type_line("NO")
            text = poll(q, lambda q: read_check(q, 5),
                        "to nie jest wymagane słowo YES")
            check("another word does not start the writing",
                  "to nie jest wymagane słowo YES" in text)
            check("and still nothing has been written",
                  fat_get(target, ESP_START,
                          "/EFI/ThreadOS/threados64.bin") is None)

            # The word, typed: in the field, and the button wakes
            q.type_line("YES", enter=False)
            deadline = time.time() + 10
            while time.time() < deadline and \
                    [c for _, _, c in buttons(q)] != [BTN, ACCENT]:
                time.sleep(0.5)
            check("the word turns the line under the field weld, and the "
                  "button can be pressed",
                  field_line(q, 5) == gi_rgb("C_GOOD")
                  and [c for _, _, c in buttons(q)] == [BTN, ACCENT])

            # The confirmation word authorizes this live-media install;
            # it must not ask for an unrelated kernel account password.
            q.type_line("")
            done = poll(q, read_done, ["ThreadOS jest na tym komputerze"],
                        timeout=90)
            check("after YES the installation runs to the end without a "
                  "kernel password",
                  "ThreadOS jest na tym komputerze" in done
                  and "Wymagane są uprawnienia" not in done)
            check("and it says what follows from that: ThreadOS is in the "
                  "firmware's boot menu, beside the other system",
                  "Jest w menu startowym tego komputera, obok innego "
                  "systemu." in done
                  and "ThreadOS" in done and "w menu startowym" in done
                  and "Inny system" in done and "bez zmian" in done)
            check("and that nothing of anybody else's was touched",
                  "Nie zmieniono cudzych danych." in done)
            check("offering to keep trying it, or to restart",
                  "Wypróbuj dalej" in button_words(q)
                  and "Uruchom ponownie teraz" in button_words(q))

            # A click where the desktop's menu button would be does
            # nothing - there is no menu to open, and that is the
            # difference between a kiosk and a desktop with one window
            w0, h0, at0 = q.screen_raw()
            before = [at0(x, y) for x in range(0, 160, 2)
                      for y in range(h0 - 160, h0, 2)]
            q.mouse_goto(10, SH - 10)
            q.mouse_click()
            pointer_away(q)
            time.sleep(1.0)
            w1, h1, at1 = q.screen_raw()
            after = [at1(x, y) for x in range(0, 160, 2)
                     for y in range(h1 - 160, h1, 2)]
            changed = sum(1 for a, b in zip(before, after) if a != b)
            check(f"a click in the corner where the desktop has 'Menu' "
                  f"opens nothing ({changed} pixels changed)", changed == 0)

            # And trying it from here: out of the installer into the
            # desktop - a guest's, as there is no system disk to log
            # into - in Weave, as the installer was
            seen = len(q.serial())
            press(q, BTN)
            out = q.wait_serial("out of the kiosk", timeout=30)
            check("'Keep trying it' leaves the installer for the desktop",
                  "[desktop] out of the kiosk: a guest's session" in
                  q.serial()[seen:])
            deadline = time.time() + 30
            while time.time() < deadline and is_installer(q):
                time.sleep(0.5)
            ground, aurora, n = bare(q)
            check(f"and the installer's ground is gone from the edges "
                  f"({ground} of {n} samples left)", ground < n // 2)
        finally:
            q.close()

        # --- What is really on that disk, according to somebody else
        for path, want in (("/EFI/ThreadOS/BOOTX64.EFI", want_loader),
                           ("/EFI/ThreadOS/threados64.bin", want_kernel),
                           ("/EFI/ThreadOS/initrd64.img", want_initrd),
                           ("/EFI/BOOT/BOOTX64.EFI", want_loader)):
            got = fat_get(target, ESP_START, path)
            check(f"{path} byte for byte ({len(want)} B)",
                  got is not None and got == want)
        got = fat_get(target, ESP_START, "/EFI/ThreadOS/apps/probe.tapp")
        check(f"the package is {apps_said} on the disk, as the screen said",
              (apps_said == "written" and got == want_apps)
              or (apps_said == "left out" and got is None))
        check("somebody elses bootmgfw.efi is untouched",
              fat_get(target, ESP_START,
                      "/EFI/Microsoft/Boot/bootmgfw.efi") == FOREIGN)
        check("the GPT is untouched", gpt_intact(target))
        check("the neighbouring Windows partition is untouched",
              neighbours_intact(target, which=(1,)))

        # --- The proof: the disk boots on its own
        shutil.copy(OVMF_VARS, nvram)
        q2 = Qemu(KERNEL, INITRD, disk=target, sata=True, serial=slog2,
                  qemu="qemu-system-x86_64", uefi=(OVMF_CODE, nvram))
        try:
            out = q2.wait_serial("threadboot: ThreadOS", timeout=60)
            check("a disk installed from the screen boots on its own",
                  "threadboot" in out)
            out = q2.wait_serial("The 64-bit system is ready", timeout=120)
            check("and the system on it comes up",
                  "Multiboot OK (Multiboot 2)" in out)
        finally:
            q2.close()
    finally:
        shutil.rmtree(work, ignore_errors=True)
        for f in (target, slog, slog2, nvram):
            if os.path.exists(f):
                os.unlink(f)

    return summary()


if __name__ == "__main__":
    sys.exit(main())
