#!/usr/bin/env python3
"""ThreadOS test: the Gallery, drawn in Weave.

user64/ggallery.c draws itself as docs/weave/canvas/Media.dc.html has
it when the style is Weave: a bar with Days, Months and Folders and
how many pictures there are, and under it the pictures in squares all
of one size, under the day (or month, or folder) they belong to. A
picture's day is the one in its Exif block (user/uexif.h) - the
camera's - or else its file's. The pictures here are made by Pillow,
and each one's date is put where a different program would put it:

  wide.jpg, three bands side by side, its date where cameras put it
  (Exif, Intel byte order); tall.png, three bands one over another,
  its date in a PNG's eXIf chunk in Motorola byte order; edited.jpg,
  its date only where an editor puts it (DateTime); late.webp, a big
  noisy WebP with its Exif at the end, past the part read for dates,
  and a file time a fortnight earlier; plain.png, no Exif, a file time
  of this morning; Trips/sea.jpg one folder down, from last year

  Gallery opens in Weave, finds 6 pictures in 2 folders, 4 of them
  dated by Exif from their first bytes; when every square is made the
  WebP is under its Exif day too: the days, newest first, are Thursday
  13 June, Wednesday 12 June, Tuesday 11 June, Monday 20 May and
  Friday 3 August 2029 (with the year: not this one), read off the
  screen where the layout puts them, and "6 pictures" in the bar

  every square fills its tile: the wide picture's middle band at the
  tile's left edge and the tall one's at its top - a picture shrunk to
  fit would show the other bands there; the corners are rounded onto
  the background; the knot is a white ring, dark inside

  the knot picks a picture: the knot fills with the thread, an outline
  goes round the square, "6 pictures · 1 selected" and Move to Trash
  in the bar; with one picked a click anywhere on a square picks it
  too; Esc puts them all down

  a click opens tall.png on its own, whole (its top and bottom bands
  showing), "4 / 6"; Right goes on to the next in the grid's order;
  Esc goes back

  Months: June 2030, May 2030, August 2029; Folders: Gallery, Trips

  edited.jpg and Trips/sea.jpg picked and moved to the Trash: 4 left;
  in Polish the days are Polish and the bar says "4 zdjęcia"

and the disk image read afterwards: both files in ~/.Trash with their
bytes, edited.jpg as edited-2.jpg (an edited.jpg was there already),
and ~/.Trash/.index the record Files keeps - the one that was there
first, then one for each, with the path each came from, in the layout
user/gfiles.c reads.

Run on its own or through scripts/run_tests.py.
"""

import calendar
import datetime
import io
import os
import random
import re
import subprocess
import sys
import tempfile
import time

sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
from ptest import *          # noqa: F401,F403
from ptest import (check, summary, LOOK, _kernel_define, UiFont, rgb,
                   Ext2Image, exif_tiff)

L = LOOK
SRC = "user64/ggallery.c"
SW, SH = 1440, 900
HOME = "/home/admin"

RED, GREEN, BLUE = (220, 40, 40), (40, 170, 60), (40, 60, 200)
YELLOW, PURPLE, CYAN = (230, 200, 40), (120, 50, 160), (40, 190, 200)
ORANGE, TEAL, NAVY = (240, 140, 30), (30, 150, 140), (30, 40, 110)


def d(name):
    return _kernel_define(SRC, name)


def width(s, face, px):
    f = UiFont.shared(px, face)
    return (sum(f.glyph(c)[0] for c in s) + 63) >> 6


def baseline(top, h, px):
    return top + (h + (px * 73 + 50) // 100) // 2


CHARS = UiFont.CHARSET + "·ąćęłńóśźżĄĆĘŁŃÓŚŹŻ"


def stamp(y, mo, dd, h, mi):
    """A file time on the guest's wall clock: the kernel shows file
    times as it shows its clock, with no zone between"""
    return calendar.timegm((y, mo, dd, h, mi, 0, 0, 0, 0))


def pictures():
    """name -> (bytes, file time or None)"""
    from PIL import Image

    def save(im, fmt, exif=None):
        b = io.BytesIO()
        if exif is not None:
            im.save(b, fmt, exif=exif, quality=95)
        else:
            im.save(b, fmt, quality=95)
        return b.getvalue()

    wide = Image.new("RGB", (600, 100), RED)
    wide.paste(GREEN, (200, 0, 400, 100))
    wide.paste(BLUE, (400, 0, 600, 100))
    tall = Image.new("RGB", (100, 400), YELLOW)
    tall.paste(PURPLE, (0, 133, 100, 267))
    tall.paste(CYAN, (0, 267, 100, 400))
    rng = random.Random(7)
    noise = Image.frombytes("RGB", (512, 384),
                            bytes(rng.randrange(256) for _ in range(512 * 384 * 3)))
    out = {
        "wide.jpg": (save(wide, "JPEG", b"Exif\0\0" + exif_tiff(
            False, {}, {0x9003: "2030:06:11 15:00:00"})), None),
        "tall.png": (save(tall, "PNG", exif_tiff(
            True, {}, {0x9003: "2030:06:11 09:30:00"})), None),
        "edited.jpg": (save(Image.new("RGB", (200, 150), TEAL), "JPEG",
                            b"Exif\0\0" + exif_tiff(
                                False, {0x0132: "2030:05:20 10:00:00"})), None),
        "late.webp": (save(noise, "WEBP", b"Exif\0\0" + exif_tiff(
            False, {}, {0x9003: "2030:06:12 18:00:00"})),
            stamp(2030, 6, 1, 10, 0)),
        "plain.png": (save(Image.new("RGB", (120, 90), ORANGE), "PNG"),
                      stamp(2030, 6, 13, 8, 0)),
        "Trips/sea.jpg": (save(Image.new("RGB", (300, 200), NAVY), "JPEG",
                               b"Exif\0\0" + exif_tiff(
                                   True, {}, {0x9003: "2029:08:03 12:00:00"})),
                          None),
    }
    return out


def pillow_rgb(data, x, y):
    from PIL import Image
    return Image.open(io.BytesIO(data)).convert("RGB").getpixel((x, y))


def near(a, b, tol):
    return all(abs(int(p) - int(q)) <= tol for p, q in zip(a, b))


def main():
    print("--- Gallery in Weave ---")
    try:
        import PIL  # noqa: F401
    except ImportError:
        check("Pillow is there to make the pictures with "
              "(pip install pillow)", False)
        return summary()
    pics = pictures()
    # (the WebP's Exif is at its end, past what the Gallery reads for
    # a date while it lists the folder - or this would test nothing)
    late = pics["late.webp"][0]
    check(f"the WebP keeps its Exif past the first {d('DATE_HEAD')} bytes "
          f"({len(late)} bytes, EXIF at {late.find(b'EXIF')})",
          late.find(b"EXIF") > d("DATE_HEAD"))
    work = tempfile.mkdtemp()
    try:
        tree = os.path.join(work, "tree")
        gal = os.path.join(tree, HOME[1:], "Gallery")
        os.makedirs(os.path.join(gal, "Trips"))
        for name, (data, t) in pics.items():
            path = os.path.join(gal, name)
            with open(path, "wb") as fh:
                fh.write(data)
            if t:
                os.utime(path, (t, t))
        # something in the Trash already, under the name one of the
        # pictures will want there
        trash = os.path.join(tree, HOME[1:], ".Trash")
        os.makedirs(trash)
        with open(os.path.join(trash, "edited.jpg"), "wb") as fh:
            fh.write(b"an older edited.jpg")
        with open(os.path.join(trash, ".index"), "wb") as fh:
            fh.write(record("edited.jpg", HOME + "/Documents/edited.jpg"))
        img = os.path.join(work, "disk.img")
        subprocess.run(["truncate", "-s", "64M", img], check=True)
        subprocess.run(["mke2fs", "-q", "-F", "-t", "ext2", "-b", "4096",
                        "-L", "ThreadOS", "-d", tree, img], check=True)
        q = Qemu(KERNEL, INITRD, img, sata=True, ram_mib=1024, edid=(SW, SH),
                 serial=os.path.join(work, "s.log"))
        try:
            run(q, pics)
        finally:
            q.close()
        the_disk(Ext2Image(img), pics)
    finally:
        subprocess.run(["rm", "-rf", work])
    return summary()


def record(name, path):
    """One record of ~/.Trash/.index: user/gfiles.c's struct
    trash_record, a name of NAME_LEN and a path of PATH_LEN bytes"""
    n, p = _kernel_define("user/gfiles.c", "NAME_LEN"), \
        _kernel_define("user/gfiles.c", "PATH_LEN")
    return name.encode().ljust(n, b"\0") + path.encode().ljust(p, b"\0")


def run(q, pics):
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
        end = time.time() + timeout
        while time.time() < end:
            out = q.serial()[seen:]
            if text in out:
                return out
            time.sleep(0.2)
        return q.serial()[seen:]

    q.type_line("cd " + HOME)
    time.sleep(0.5)
    seen = len(q.serial())
    q.type_line("runw ggallery")
    out = wait_after(seen, "[gallery] all 6 shown", 90)
    fw = front()
    m = re.search(r"\[gallery\] weave (\d+) (\d+)", out)
    check(f"Gallery opens in Weave ({fw}, {m.group(0) if m else None})",
          fw is not None and m is not None and
          (int(m.group(1)), int(m.group(2))) == (d("WV_W"), d("WV_H")))
    check("it finds 6 pictures in 2 folders, 4 dated by Exif from their "
          "first bytes",
          "[gallery] 6 pictures in 2 folders, 4 dated by Exif" in out)
    check("and makes every square", "[gallery] all 6 shown" in out)
    if not fw or not m:
        return
    ox, oy = fw[0] + 1, fw[1] + L["WEAVE_TITLE_H"] + 1
    cw = d("WV_W")
    pad, gap, th = d("WV_PAD"), d("WV_GAP"), d("WV_TILE_H")
    bar = d("WV_BAR_H")
    cols = max(1, (cw - 2 * pad + gap) // (d("WV_TILE_MIN") + gap))
    tw = (cw - 2 * pad - (cols - 1) * gap) // cols

    def group_y(counts, g):
        y = pad
        for k in range(g):
            rows = (counts[k] + cols - 1) // cols
            y += d("WV_HEAD_H") + d("WV_HEAD_GAP") + rows * (th + gap) - gap \
                + d("WV_GROUP_GAP")
        return y

    def heading(counts, g, scr=None, scroll=0):
        return q.read_ui(ox + pad, oy + bar + baseline(group_y(counts, g) -
                                                       scroll,
                                                       d("WV_HEAD_H"),
                                                       d("WV_HEAD_PX")),
                         500, px=d("WV_HEAD_PX"), face="interb", screen=scr,
                         charset=CHARS)

    def tile(counts, g, j, scroll=0):
        return (ox + pad + (j % cols) * (tw + gap),
                oy + bar + group_y(counts, g) - scroll + d("WV_HEAD_H") +
                d("WV_HEAD_GAP") + (j // cols) * (th + gap))

    def bottom(counts):
        """how far End scrolls: all of it, less what the window shows"""
        total = group_y(counts, len(counts)) - d("WV_GROUP_GAP") + pad
        return total - (d("WV_H") - bar)

    def knot(x, y):
        """the knot's middle, from a square's top left"""
        return (x + tw - d("WV_KNOT_IN") - d("WV_KNOT") // 2,
                y + d("WV_KNOT_IN") + d("WV_KNOT") // 2)

    def count_text(scr=None, button=False):
        right = ox + cw - d("WV_BAR_PAD")
        if button:
            bw = width("Move to Trash", "inter", d("WV_COUNT_PX")) + 24
            right -= bw + 12
        return q.find_ui(ox + cw // 2, right, oy + baseline(0, bar,
                                                            d("WV_COUNT_PX")),
                         px=d("WV_COUNT_PX"), face="inter", screen=scr,
                         charset=CHARS)

    def poll(fn, want, timeout=10):
        got = None
        end = time.time() + timeout
        while time.time() < end:
            q.mouse_goto(*away)
            got = fn()
            if want(got):
                return got
            time.sleep(0.3)
        return got

    def click(x, y):
        q.mouse_goto(x, y)
        time.sleep(0.2)
        q.mouse_click()
        time.sleep(0.3)

    # --- by day ----------------------------------------------------------
    days = [1, 1, 2, 1, 1]
    want = ["Thursday, 13 June", "Wednesday, 12 June", "Tuesday, 11 June",
            "Monday, 20 May", "Friday, 3 August 2029"]
    # (the weekdays as Python's calendar has them)
    for w, (yy, mo, dd) in zip(want, [(2030, 6, 13), (2030, 6, 12),
                                      (2030, 6, 11), (2030, 5, 20),
                                      (2029, 8, 3)]):
        assert w.startswith(datetime.date(yy, mo, dd).strftime("%A")), w
    got = poll(lambda: [heading(days, g) for g in range(4)],
               lambda g: g == want[:4])
    # (the last is past the bottom of the window: End scrolls to it)
    q.sendkey("end")
    end_at = bottom(days)
    last = poll(lambda: heading(days, 4, scroll=end_at),
                lambda g: g == want[4])
    got = got + [last]
    print(f"      the days: {got}")
    check("the days the pictures were taken, newest first - the WebP's "
          "from its Exif, plain.png's from its file - with the year only "
          "for last year's (End scrolls to the last)", got == want)
    _, _, at = q.screen_raw()
    x, y = tile(days, 4, 0, scroll=end_at)
    c = at(x + tw // 2, y + th // 2)
    want_c = pillow_rgb(pics["Trips/sea.jpg"][0], 50, 50)
    check(f"Trips/sea.jpg in its square ({c}, Pillow's {want_c})",
          near(c, want_c, 8))
    q.sendkey("home")
    top = poll(lambda: heading(days, 0), lambda g: g == want[0])
    check(f"Home goes back to the top ({top!r})", top == want[0])
    t = poll(count_text, lambda s: s == "6 pictures")
    check(f"the bar says how many ({t!r})", t == "6 pictures")

    scr = q.screen_raw()
    _, _, at = scr
    bg = at(ox + cw - 6, oy + bar + 4)
    order = ["plain.png", "late.webp", "wide.jpg", "tall.png", "edited.jpg",
             "Trips/sea.jpg"]
    place = {}
    k = 0
    for g, n in enumerate(days):
        for j in range(n):
            place[order[k]] = tile(days, g, j)
            k += 1
    x, y = place["wide.jpg"]
    left = at(x + 2, y + th // 2)
    mid = pillow_rgb(pics["wide.jpg"][0], 300, 50)
    check(f"the wide picture fills its square: its middle band at the "
          f"square's left edge ({left}, Pillow's {mid})",
          near(left, mid, 24) and not near(left, RED, 60))
    x, y = place["tall.png"]
    top = at(x + 20, y + 1)
    check(f"the tall one fills its square: its middle band at the top "
          f"({top})", top == PURPLE)
    x, y = place["plain.png"]
    inside = at(x + tw // 2, y + th // 2)
    check(f"a small picture is made as large as the square ({inside})",
          inside == ORANGE and at(x + tw - 3, y + th - 10) == ORANGE)
    check(f"its corners are rounded onto the background "
          f"({at(x, y)} {at(x + tw - 1, y + th - 1)}, {bg})",
          at(x, y) == bg and at(x + tw - 1, y + th - 1) == bg and
          at(x + d("WV_TILE_R"), y) == ORANGE)
    kx, ky = knot(x, y)
    dark = tuple(c - (c * 38) // 256 for c in ORANGE)
    ring = at(kx - d("WV_KNOT") // 2 + 1, ky)
    check(f"the knot is a white ring ({ring}), darker inside "
          f"({at(kx, ky)}, want {dark})",
          min(ring) >= 235 and at(kx, ky) == dark)
    for name in ("edited.jpg",):
        x, y = place[name]
        c = at(x + tw // 2, y + th // 2)
        want_c = pillow_rgb(pics[name][0], 50, 50)
        check(f"{name} in its square ({c}, Pillow's {want_c})",
              near(c, want_c, 8))

    # --- picking ---------------------------------------------------------
    x, y = place["wide.jpg"]
    seen = len(q.serial())
    click(*knot(x, y))
    out = wait_after(seen, "[gallery] picked 1")
    check("the knot picks the picture", "[gallery] picked 1" in out)
    t = poll(lambda: count_text(button=True),
             lambda s: s == "6 pictures · 1 selected")
    check(f"the bar: {t!r}", t == "6 pictures · 1 selected")
    scr = q.screen_raw()
    _, _, at = scr
    bw = width("Move to Trash", "inter", d("WV_COUNT_PX")) + 24
    bx = ox + cw - d("WV_BAR_PAD") - bw
    label = q.read_ui(bx + 12, oy + baseline(0, bar, d("WV_COUNT_PX")), bw,
                      px=d("WV_COUNT_PX"), face="inter", screen=scr)
    check(f"and Move to Trash ({label!r})", label == "Move to Trash")
    o = d("WV_RING_OFF")
    check(f"the knot fills with the thread ({at(*knot(x, y))}) and an "
          f"outline goes round ({at(x - o - 2, y + th // 2)}, inside "
          f"{at(x - 1, y + th // 2)})",
          at(*knot(x, y)) == acc and at(x - o - 2, y + th // 2) == acc and
          at(x - 1, y + th // 2) == bg)
    px, py = place["plain.png"]
    check("an unpicked square has none", at(px - o - 2, py + th // 2) == bg)
    seen = len(q.serial())
    click(px + 30, py + th - 30)
    out = wait_after(seen, "[gallery] picked")
    check("with one picked, a click on another square picks it too",
          "[gallery] picked 2" in out and "open" not in out)
    seen = len(q.serial())
    q.sendkey("esc")
    out = wait_after(seen, "[gallery] picked")
    check("Esc puts them down", "[gallery] picked 0" in out)
    t = poll(count_text, lambda s: s == "6 pictures")
    check(f"the bar says so ({t!r})", t == "6 pictures")

    # --- one picture -----------------------------------------------------
    x, y = place["tall.png"]
    seen = len(q.serial())
    click(x + 30, y + th - 30)
    out = wait_after(seen, "[gallery] open")
    check("a click opens it", "[gallery] open tall.png" in out)

    def which(scr=None):
        return q.find_ui(ox + cw - 120, ox + cw - d("WV_BAR_PAD"),
                         oy + baseline(0, bar, d("WV_COUNT_PX")),
                         px=d("WV_COUNT_PX"), face="inter", screen=scr)

    t = poll(which, lambda s: s == "4 / 6")
    check(f"fourth of six in the grid's order ({t!r})", t == "4 / 6")
    nw = width("tall.png", "interb", d("WV_NAME_PX"))
    back_w = width("Back", "inter", d("WV_COUNT_PX")) + 28
    room = cw - 2 * (d("WV_BAR_PAD") + back_w + 16)
    name = q.read_ui(ox + d("WV_BAR_PAD") + back_w + 16 + (room - nw) // 2,
                     oy + baseline(0, bar, d("WV_NAME_PX")), nw + 20,
                     px=d("WV_NAME_PX"), face="interb")
    check(f"named over it ({name!r})", name == "tall.png")
    _, _, at = q.screen_raw()
    vh = d("WV_H") - bar - 2 * pad
    vx, vy = ox + (cw - 100) // 2, oy + bar + pad + (vh - 400) // 2
    check(f"whole: its top band and its bottom band show "
          f"({at(vx + 50, vy + 10)}, {at(vx + 50, vy + 390)})",
          at(vx + 50, vy + 10) == YELLOW and at(vx + 50, vy + 390) == CYAN)
    seen = len(q.serial())
    q.sendkey("right")
    out = wait_after(seen, "[gallery] open")
    check("Right goes on to the next square", "[gallery] open edited.jpg"
          in out)
    t = poll(which, lambda s: s == "5 / 6")
    check(f"({t!r})", t == "5 / 6")
    seen = len(q.serial())
    q.sendkey("esc")
    out = wait_after(seen, "[gallery] back")
    check("Esc goes back to them all", "[gallery] back" in out)

    # --- by month, by folder -----------------------------------------------
    def seg(i):
        names = ["Days", "Months", "Folders"]
        x = ox + d("WV_BAR_PAD") + 4
        for k in range(i):
            x += width(names[k], "interb", d("WV_SEG_PX")) + 24
        return x + (width(names[i], "interb", d("WV_SEG_PX")) + 24) // 2, \
            oy + bar // 2

    seen = len(q.serial())
    click(*seg(1))
    out = wait_after(seen, "[gallery] by")
    check("Months", "[gallery] by Months: 3 groups" in out)
    months = [4, 1, 1]
    got = poll(lambda: [heading(months, g) for g in range(3)],
               lambda g: g == ["June 2030", "May 2030", "August 2029"])
    check(f"the months ({got})", got == ["June 2030", "May 2030",
                                          "August 2029"])
    seen = len(q.serial())
    click(*seg(2))
    out = wait_after(seen, "[gallery] by")
    check("Folders", "[gallery] by Folders: 2 groups" in out)
    folders = [5, 1]
    got = poll(lambda: [heading(folders, g) for g in range(2)],
               lambda g: g == ["Gallery", "Trips"])
    check(f"the folders ({got})", got == ["Gallery", "Trips"])

    # --- to the Trash ------------------------------------------------------
    # (in a folder by name: edited.jpg first, sea.jpg alone in Trips)
    seen = len(q.serial())
    click(*knot(*tile(folders, 0, 0)))
    click(*knot(*tile(folders, 1, 0)))
    out = wait_after(seen, "[gallery] picked 2")
    check("edited.jpg and sea.jpg picked", "[gallery] picked 2" in out)
    seen = len(q.serial())
    click(bx + bw // 2, oy + bar // 2)
    out = wait_after(seen, "[gallery] 4 pictures", 20)
    check("Move to Trash moves both", "[gallery] moved 2 to Trash, kept 0"
          in out and "[gallery] 4 pictures in 2 folders" in out)
    t = poll(count_text, lambda s: s == "4 pictures")
    check(f"4 are left ({t!r})", t == "4 pictures")

    # --- in Polish -----------------------------------------------------------
    click(*seg(0))
    q.click_desktop()
    check("'set language pl'", "saved" in q.sudo("set language pl", "saved"))
    days = [1, 1, 2]

    def polish():
        click(ox + cw // 2, oy + bar // 2)     # (a redraw)
        q.mouse_goto(*away)                    # (and out of the bar)
        time.sleep(0.2)
        return [heading(days, g) for g in range(3)], count_text()

    pl = ["Czwartek, 13 czerwca", "Środa, 12 czerwca", "Wtorek, 11 czerwca"]
    got = poll(polish, lambda g: g == (pl, "4 zdjęcia"), 20)
    check(f"in Polish ({got})", got == (pl, "4 zdjęcia"))


def the_disk(disk, pics):
    """the Trash, read off the disk image"""
    n = _kernel_define("user/gfiles.c", "NAME_LEN")
    p = _kernel_define("user/gfiles.c", "PATH_LEN")
    raw = disk.read(HOME + "/.Trash/.index")
    recs = []
    for k in range(0, len(raw) - len(raw) % (n + p), n + p):
        r = raw[k:k + n + p]
        recs.append((r[:n].split(b"\0")[0].decode(),
                     r[n:].split(b"\0")[0].decode(),
                     r[n - 1] == 0 and r[n + p - 1] == 0))
    print(f"      the Trash's records: {recs}")
    check("~/.Trash/.index: the record there first, then one for each "
          "with the path it came from, as Files reads them",
          len(raw) == 3 * (n + p) and recs == [
              ("edited.jpg", HOME + "/Documents/edited.jpg", True),
              ("sea.jpg", HOME + "/Gallery/Trips/sea.jpg", True),
              ("edited-2.jpg", HOME + "/Gallery/edited.jpg", True)])
    check("the pictures are in the Trash, byte for byte",
          disk.read(HOME + "/.Trash/edited-2.jpg") == pics["edited.jpg"][0] and
          disk.read(HOME + "/.Trash/sea.jpg") == pics["Trips/sea.jpg"][0])
    check("the one there first is untouched",
          disk.read(HOME + "/.Trash/edited.jpg") == b"an older edited.jpg")
    check("and not in the Gallery any more",
          not disk.exists(HOME + "/Gallery/edited.jpg") and
          not disk.exists(HOME + "/Gallery/Trips/sea.jpg") and
          disk.exists(HOME + "/Gallery/wide.jpg"))


if __name__ == "__main__":
    sys.exit(main())
