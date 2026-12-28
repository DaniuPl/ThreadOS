#!/usr/bin/env python3
"""ThreadOS test: Files, drawn in Weave.

user/gfiles.c draws itself as docs/weave/canvas/FilesW.dc.html has it
when the style is Weave: the way to here as crumbs, List | Icons |
Columns, New folder and Find here in the toolbar; the places down the
left; the files as tiles or rows; the chosen one described on the
right; how many, and how full the disk is, along the foot. The machine
boots from an ext2 disk whose home has four pictures (PNG and JPEG of
sizes this script picks, from a day this script picks), a note and a
WAV. Under Weave, in Linen, on a screen the size of the design's:

  Files opens on Pictures/November: the crumbs end in it, Pictures is
  the place lit down the left, the four pictures are tiles
  a picture chosen: its size in pixels, read from its own header, and
  in bytes; and the day it changed, as Python's calendar writes it
  List: every row's kind, size and day, as the disk image has them
  Find here: "lake" leaves one
  the menu under the right button copies a picture; Documents, chosen
  down the left, takes it with Paste - the bytes on the disk image are
  the picture's; New folder makes one the image has
  Columns: the folder tree beside the list
  the crumb Home goes home, and a double click opens a folder; a sound
  opens in Skein, which plays it
  along the foot: the number of pictures, and the disk's use as
  dumpe2fs reads the image when the machine has stopped

Run on its own or through scripts/run_tests.py.
"""

import datetime
import os
import re
import struct
import subprocess
import sys
import tempfile
import time
import wave
import zlib

sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
from ptest import *          # noqa: F401,F403
from ptest import (check, summary, LOOK, _kernel_define, Ext2Image, UiFont,
                   RTC_BASE)

L = LOOK
LIN = theme("linen")
SRC = "user/gfiles.c"
SW, SH = 1440, 900
CHANGED = int(datetime.datetime(2029, 11, 16, 7, 12,
                                tzinfo=datetime.timezone.utc).timestamp())
PICS = {"lake-morning.png": (120, 72), "dunes.png": (64, 48),
        "market-day.jpg": (160, 90), "fern.png": (33, 77)}
CHARS = UiFont.CHARSET + "·×"


def d(name):
    return _kernel_define(SRC, name)


def png(w, h, rgb):
    raw = (b"\x00" + bytes(rgb) * w) * h
    def chunk(t, data):
        return struct.pack(">I", len(data)) + t + data + \
            struct.pack(">I", zlib.crc32(t + data) & 0xFFFFFFFF)
    return (b"\x89PNG\r\n\x1a\n" +
            chunk(b"IHDR", struct.pack(">IIBBBBB", w, h, 8, 2, 0, 0, 0)) +
            chunk(b"IDAT", zlib.compress(raw)) + chunk(b"IEND", b""))


def width(s, face, px):
    """ud_width(): the advances summed, rounded up"""
    f = UiFont.shared(px, face)
    return (sum(f.glyph(c)[0] for c in s) + 63) >> 6


def baseline(top, h, px):
    return top + (h + (px * 73 + 50) // 100) // 2


def fmt_bytes(b):
    """user/ubytes.h's format_bytes"""
    units = ["B", "KiB", "MiB", "GiB", "TiB"]
    shift = unit = 0
    while unit < 4 and (b >> shift) >= 1024:
        shift += 10
        unit += 1
    tenths = (b * 10) >> shift
    if shift and ((b * 10) & ((1 << shift) - 1)) >= (1 << (shift - 1)):
        tenths += 1
    if unit < 4 and tenths >= 10240:
        shift += 10
        unit += 1
        tenths = (b * 10) >> shift
        if ((b * 10) & ((1 << shift) - 1)) >= (1 << (shift - 1)):
            tenths += 1
    s = str(tenths // 10)
    if unit and tenths % 10:
        s += "." + str(tenths % 10)
    return s + " " + units[unit]


def day_words(t, with_time):
    """The day as the design writes it, by Python's own calendar: the
    year only when it is not the machine's (RTC_BASE)"""
    dt = datetime.datetime.fromtimestamp(t, datetime.timezone.utc)
    s = "%s %d %s" % (dt.strftime("%a"), dt.day, dt.strftime("%b"))
    if dt.year != int(RTC_BASE[:4]):
        s += " %d" % dt.year
    if with_time:
        s += ", %d:%02d" % (dt.hour, dt.minute)
    return s


def make_tree(tree, work):
    home = os.path.join(tree, "home/admin")
    nov = os.path.join(home, "Pictures/November")
    for sub in ("Documents", "Music", "Pictures/November"):
        os.makedirs(os.path.join(home, sub))
    os.makedirs(os.path.join(tree, "tmp"))
    for name, (w, h) in PICS.items():
        p = os.path.join(nov, name)
        if name.endswith(".jpg"):
            subprocess.run(["ffmpeg", "-loglevel", "error", "-y", "-f",
                            "lavfi", "-i", "color=c=0x3F5EE8:s=%dx%d" % (w, h),
                            "-frames:v", "1", p], check=True)
        else:
            open(p, "wb").write(png(w, h, (w % 256, 120, h % 256)))
    open(os.path.join(home, "Documents/notes.txt"), "w").write("linen\n")
    with wave.open(os.path.join(home, "Music/chime.wav"), "wb") as w:
        w.setnchannels(2)
        w.setsampwidth(2)
        w.setframerate(48000)
        w.writeframes(b"\x00\x10\x00\x10" * 48000)
    for root, _, files in os.walk(home):
        for f in files:
            os.utime(os.path.join(root, f), (CHANGED, CHANGED))
    sizes = {n: os.path.getsize(os.path.join(nov, n)) for n in PICS}
    data = open(os.path.join(nov, "lake-morning.png"), "rb").read()
    return sizes, data


def main():
    print("--- Files in Weave ---")
    work = tempfile.mkdtemp()
    try:
        tree = os.path.join(work, "tree")
        sizes, lake = make_tree(tree, work)
        img = os.path.join(work, "disk.img")
        subprocess.run(["truncate", "-s", "64M", img], check=True)
        subprocess.run(["mke2fs", "-q", "-F", "-t", "ext2", "-b", "4096",
                        "-L", "ThreadOS", "-d", tree, img], check=True)
        q = Qemu(KERNEL, INITRD, img, sata=True, ram_mib=1024, edid=(SW, SH),
                 serial=os.path.join(work, "s.log"))
        try:
            foot = run(q, sizes)
        finally:
            q.close()
        after(img, lake, foot)
    finally:
        subprocess.run(["rm", "-rf", work])
    return summary()


def after(img, lake, foot):
    e = Ext2Image(img)
    got = e.read("/home/admin/Documents/lake-morning.png")
    check(f"on the disk image: the picture pasted into Documents is the "
          f"picture ({len(got or b'')} bytes)", got == lake)
    st = e.stat("/home/admin/Documents/Trips")
    check("and the folder made there", st is not None and
          st["type"] == "directory")
    out = subprocess.run(["dumpe2fs", "-h", img], capture_output=True,
                         text=True).stdout
    g = lambda k: int(re.search(k + r":\s+(\d+)", out).group(1))
    bs, total, free = g("Block size"), g("Block count"), g("Free blocks")
    want = "4 pictures · %s used of %s" % (fmt_bytes((total - free) * bs),
                                              fmt_bytes(total * bs))
    check(f"along the foot: how many, and the disk's use as dumpe2fs reads "
          f"it ({foot!r}; {want!r})", foot == want)


def run(q, sizes):
    check("the desktop came up", q.wait_desktop())
    W, H = q.size()
    away = (W - 4, H // 2)
    q.click_desktop()
    check("'layout weave'", "saved" in q.sudo("set layout weave", "saved"))
    check("'theme light'", "saved" in q.sudo("set theme light", "saved"))
    q.wait_style("Weave")
    time.sleep(2)
    acc = LIN["accent"]
    R = L["WEAVE_WIN_R"]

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

    q.type_line("runw gfiles /home/admin/Pictures/November")
    out = wait_after(0, "[files] weave", 60)
    m = re.search(r"\[files\] weave (\d+) (\d+)", out)
    cw, ch = (int(m.group(1)), int(m.group(2))) if m else (0, 0)
    fw = front()
    check(f"Files opens in Weave, the design's window ({cw}x{ch} at {fw})",
          fw and (cw, ch) == (d("WV_W"), d("WV_H")))
    if not fw:
        return None
    check("on Pictures/November, four of them",
          "[files] here /home/admin/Pictures/November: 4 items" in out)
    ox, oy = fw[0] + 1, fw[1] + L["WEAVE_TITLE_H"] + 1
    time.sleep(1)

    def at(x, y):
        return (ox + x, oy + y)

    def read(x, y, w, px, face="inter", scr=None):
        return q.read_ui(ox + x, oy + y, w, px=px, face=face, charset=CHARS,
                         screen=scr)

    # --- the crumbs and the places ---------------------------------------
    scr = q.screen_raw()
    cp = d("WV_CRUMB_PX")
    tb = baseline(0, d("WV_TB_H"), cp)
    # each crumb where the one before it, a slash and the gaps put it
    x = 14
    crumbs = [read(x, tb, 80, cp, scr=scr)]
    prev = "Home"
    for part in ("Pictures", "November"):
        x += width(prev, "inter", cp) + 6 + width("/", "inter", cp) + 6
        face = "interb" if part == "November" else "inter"
        crumbs.append(q.find_ui(ox + x - 3, ox + x + width(part, face, cp) + 3,
                                oy + tb, px=cp, face=face, charset=CHARS,
                                screen=scr))
        prev = part
    check(f"the crumbs end in November, in bold ({crumbs})",
          crumbs == ["Home", "Pictures", "November"])
    places, lit = [], None
    y = d("WV_TB_H") + 1 + d("WV_PLACE_TOP") + d("WV_PLACE_H") + d("WV_PLACE_GAP")
    for k in range(6):
        b = baseline(y, d("WV_PLACE_H"), d("WV_PLACE_PX"))
        name = read(33, b, 150, d("WV_PLACE_PX"), scr=scr)
        bold = read(33, b, 150, d("WV_PLACE_PX"), "interb", scr)
        if bold == "Pictures":
            lit = bold
            name = bold
        places.append(name)
        y += d("WV_PLACE_H") + d("WV_PLACE_GAP")
    check(f"down the left the places, Pictures lit ({places})",
          lit == "Pictures" and "Documents" in places and "Music" in places
          and places[0] == "Home")

    # --- the tiles ---------------------------------------------------------
    main_x = d("WV_SIDE_W") + 1
    main_w = cw - d("WV_SIDE_W") - 1 - d("WV_ASIDE_W") - 1
    inner = main_w - 2 * d("WV_PAD")
    cols = (inner + d("WV_CELL_GAP")) // (d("WV_CELL_MIN") + d("WV_CELL_GAP"))
    cell_w = (inner - (cols - 1) * d("WV_CELL_GAP")) // cols
    top0 = d("WV_TB_H") + 1 + d("WV_PAD")

    def cell(k):
        cx = main_x + d("WV_PAD") + (k % cols) * (cell_w + d("WV_CELL_GAP"))
        cy = top0 + (k // cols) * (d("WV_CELL_H") + d("WV_CELL_GAP"))
        return cx, cy

    names = []
    for k in range(4):
        cx, cy = cell(k)
        y = cy + 10 + d("WV_TILE_H") + 8 + 12
        for face in ("inter", "interb"):
            n = q.find_ui(ox + cx, ox + cx + cell_w, oy + y,
                          px=d("WV_NAME_PX"), face=face, screen=scr)
            if n:
                break
        names.append(n)
    check(f"the pictures as tiles ({names})", sorted(names) == sorted(PICS))

    # --- one chosen ------------------------------------------------------
    k = names.index("lake-morning.png") if "lake-morning.png" in names else 0
    cx, cy = cell(k)
    seen = len(q.serial())
    q.click(*at(cx + cell_w // 2, cy + 40))
    q.mouse_goto(*away)
    out = wait_after(seen, "[files] chose")
    check("a click chooses it, and its size is read from its own header",
          "[files] chose lake-morning.png: Picture 120x72" in out)
    time.sleep(1)
    scr = q.screen_raw()
    ax = cw - d("WV_ASIDE_W") + d("WV_PAD")
    ay = d("WV_TB_H") + 1 + d("WV_PAD") + d("WV_PREV_H") + 12
    line = read(ax, ay + 15 + 19, 260, d("WV_NAME_PX"), scr=scr)
    want = "Picture · 120 × 72 · " + fmt_bytes(sizes["lake-morning.png"])
    check(f"on the right: what it is, how large ({line!r})", line == want)
    when = q.find_ui(ox + ax + 70, ox + ax + d("WV_ASIDE_W") - 2 * d("WV_PAD")
                     + 2, oy + ay + 50 + 12, px=d("WV_NAME_PX"), face="inter",
                     charset=CHARS, screen=scr)
    check(f"and when it changed, as Python's calendar has the day "
          f"({when!r})", when == day_words(CHANGED, True))

    # --- List ---------------------------------------------------------------
    sw = [width(v, "interb", d("WV_SEG_PX")) + 24 for v in
          ("List", "Icons", "Columns")]
    fx = cw - 14 - d("WV_FIND_W")
    nx = fx - 8 - (width("New folder", "inter", d("WV_BTN_PX")) + 24)
    sx = nx - 8 - (6 + sum(sw)) + 3
    seg_y = (d("WV_TB_H") - d("WV_SEG_H") - 6) // 2 + 3 + d("WV_SEG_H") // 2

    def view(v):
        s0 = len(q.serial())
        q.click(*at(sx + sum(sw[:v]) + sw[v] // 2, seg_y))
        q.mouse_goto(*away)
        return wait_after(s0, "[files] view")

    out = view(0)
    check("List", "[files] view list" in out)
    time.sleep(1)
    scr = q.screen_raw()
    lx = main_x + d("WV_PAD")
    lw = main_w - 2 * d("WV_PAD")
    when_x = lx + lw - 12 - d("WV_WHEN_W")
    size_x = when_x - 12 - d("WV_SIZE_W")
    kind_x = size_x - 12 - d("WV_KIND_W")
    rows = {}
    for r in range(4):
        y = top0 + d("WV_HEAD_H") + r * d("WV_ROW_H")
        n = read(lx + 40, baseline(y, d("WV_ROW_H"), d("WV_ROW_PX")), 200,
                 d("WV_ROW_PX"), scr=scr) or \
            read(lx + 40, baseline(y, d("WV_ROW_H"), d("WV_ROW_PX")), 200,
                 d("WV_ROW_PX"), "interb", scr)
        sb = baseline(y, d("WV_ROW_H"), d("WV_NAME_PX"))
        rows[n] = (read(kind_x, sb, 100, d("WV_NAME_PX"), scr=scr),
                   read(size_x, sb, 90, d("WV_NAME_PX"), scr=scr),
                   read(when_x, sb, 120, d("WV_NAME_PX"), scr=scr))
    want = {n: ("Picture", fmt_bytes(sizes[n]), day_words(CHANGED, False))
            for n in PICS}
    check(f"each row's kind, size and day as the disk has them ({rows})",
          rows == want)

    # --- Find here --------------------------------------------------------
    seen = len(q.serial())
    q.click(*at(fx + 60, d("WV_TB_H") // 2))
    q.type_line("lake", enter=False)
    out = wait_after(seen, "[files] find lake:")
    q.sendkey("ret")
    time.sleep(1)
    scr = q.screen_raw()
    first = read(lx + 40, baseline(top0 + d("WV_HEAD_H"), d("WV_ROW_H"),
                                   d("WV_ROW_PX")), 200, d("WV_ROW_PX"),
                 "interb", scr) or \
        read(lx + 40, baseline(top0 + d("WV_HEAD_H"), d("WV_ROW_H"),
                               d("WV_ROW_PX")), 200, d("WV_ROW_PX"), scr=scr)
    second = read(lx + 40, baseline(top0 + d("WV_HEAD_H") + d("WV_ROW_H"),
                                    d("WV_ROW_H"), d("WV_ROW_PX")), 200,
                  d("WV_ROW_PX"), scr=scr)
    check(f"Find here: 'lake' leaves one ({first!r}, then {second!r})",
          "[files] find lake: 1 shown" in out and
          first == "lake-morning.png" and second == "")

    # --- the Delete key ----------------------------------------------------
    # The sheet it brings up is the one the menu's Delete does; Esc keeps
    # the picture, which the rest of this goes on with
    uk = "user/ugui.h"
    gw = min(cw - 40, _kernel_define(uk, "PU_SHEET_W"))
    gh = _kernel_define(uk, "PU_SHEET_H")

    def sheet():
        return read((cw - gw) // 2 + 20, (ch - gh) // 2 + 36, gw - 40, 15,
                    "interb")

    def until(good):
        end = time.time() + 10
        got = sheet()
        while not good(got) and time.time() < end:
            time.sleep(0.5)
            got = sheet()
        return got

    q.click(*at(lx + 100, top0 + d("WV_HEAD_H") + d("WV_ROW_H") // 2))
    q.mouse_goto(*away)
    before = sheet()
    q.sendkey("delete")
    asked = until(lambda s: "lake" in s)
    q.sendkey("esc")
    kept = until(lambda s: "lake" not in s)
    check(f"Delete asks about the picture that is chosen ({asked!r}), and Esc "
          f"takes the question away ({kept!r})",
          "Move" in asked and "lake-morning.png" in asked and
          "Move" not in before + kept)

    # --- Copy from the menu, Paste in Documents ----------------------------
    ry = top0 + d("WV_HEAD_H") + d("WV_ROW_H") // 2
    q.mouse_goto(*at(lx + 100, ry))
    q.mouse_right_click()
    time.sleep(0.8)
    seen = len(q.serial())
    # the menu stands where the pointer was: Open, Rename, Cut, Copy...
    q.click(*at(lx + 100 + 40, ry + 6 + 3 * d("WV_MENU_ROW") +
                d("WV_MENU_ROW") // 2))
    q.mouse_goto(*away)
    out = wait_after(seen, "[files] copied")
    check("the menu under the right button copies it",
          "copied - now Paste where it goes" in out)
    y = d("WV_TB_H") + 1 + d("WV_PLACE_TOP") + d("WV_PLACE_H") + d("WV_PLACE_GAP")
    doc = places.index("Documents") if "Documents" in places else 2
    seen = len(q.serial())
    q.click(*at(60, y + doc * (d("WV_PLACE_H") + d("WV_PLACE_GAP")) +
                d("WV_PLACE_H") // 2))
    q.mouse_goto(*away)
    out = wait_after(seen, "[files] here /home/admin/Documents")
    check("Documents, chosen down the left",
          "[files] here /home/admin/Documents: 1 items" in out)
    time.sleep(0.5)
    q.mouse_goto(*at(lx + 200, top0 + 200))
    q.mouse_right_click()
    time.sleep(0.8)
    seen = len(q.serial())
    # on nothing: New folder, Paste
    q.click(*at(lx + 240, top0 + 200 + 6 + d("WV_MENU_ROW") +
                d("WV_MENU_ROW") // 2))
    q.mouse_goto(*away)
    out = wait_after(seen, "[files] copied here")
    check("and Paste puts it there", "[files] copied here" in out)

    seen = len(q.serial())
    q.click(*at(nx + 30, d("WV_TB_H") // 2))
    q.type_line("Trips")
    out = wait_after(seen, "[files] folder made")
    check("New folder, named as typed", "[files] folder made" in out)

    # --- Columns -----------------------------------------------------------
    out = view(2)
    time.sleep(1)
    tree0 = read(main_x + 10 + 14, baseline(d("WV_TB_H") + 1 + 10, 26,
                                             d("WV_PLACE_PX")), 180,
                 d("WV_PLACE_PX"))
    check(f"Columns: the tree of folders beside the list ({tree0!r})",
          "[files] view columns" in out and tree0 == "This computer")
    view(1)

    # --- the crumb Home, a double click, a sound ---------------------------
    seen = len(q.serial())
    q.click(*at(14 + 10, d("WV_TB_H") // 2))
    q.mouse_goto(*away)
    out = wait_after(seen, "[files] here /home/admin:")
    check("the crumb Home goes home", "[files] here /home/admin:" in out)
    seen = len(q.serial())
    music = places.index("Music") if "Music" in places else 4
    q.click(*at(60, y + music * (d("WV_PLACE_H") + d("WV_PLACE_GAP")) +
                d("WV_PLACE_H") // 2))
    out = wait_after(seen, "[files] here /home/admin/Music")
    cx, cy = cell(0)
    q.mouse_goto(*at(cx + cell_w // 2, cy + 40))
    seen = len(q.serial())
    q.double_click()
    q.mouse_goto(*away)
    out = wait_after(seen, "[skein] playing", 60)
    check("a double click on a sound plays it in Skein",
          "[files] playing in Skein" in out and
          "[skein] playing 1/1 chime" in out)
    time.sleep(2)
    q.sendkey("alt-f4")                 # Skein's window, in front
    time.sleep(2)

    seen = len(q.serial())
    pics = places.index("Pictures") if "Pictures" in places else 3
    fw = front()
    if fw:
        ox, oy = fw[0] + 1, fw[1] + L["WEAVE_TITLE_H"] + 1
    q.click(*at(60, y + pics * (d("WV_PLACE_H") + d("WV_PLACE_GAP")) +
                d("WV_PLACE_H") // 2))
    out = wait_after(seen, "[files] here /home/admin/Pictures:")
    cx, cy = cell(0)
    q.mouse_goto(*at(cx + cell_w // 2, cy + 40))
    seen = len(q.serial())
    q.double_click()
    q.mouse_goto(*away)
    out = wait_after(seen, "[files] here /home/admin/Pictures/November")
    check("a double click opens a folder",
          "[files] here /home/admin/Pictures/November: 4 items" in out)
    time.sleep(1.5)
    foot = read(14, baseline(ch - d("WV_FOOT_H"), d("WV_FOOT_H"),
                             d("WV_FOOT_PX")), 600, d("WV_FOOT_PX"))
    return foot


if __name__ == "__main__":
    sys.exit(main())
