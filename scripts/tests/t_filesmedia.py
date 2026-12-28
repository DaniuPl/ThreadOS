#!/usr/bin/env python3
"""ThreadOS test: memory cards and USB sticks in Files.

What is plugged in is a place in Files (user/gfiles.c) like the folders
of the home, and what a person does with a card is done with the mouse:
photos copied off it, a folder put onto it, something removed from it.
The volumes are made by mkfs.fat and mtools and read back by them, the
system's own disk is read by debugfs, and fsck.fat has the last word on
what Files left behind.

  In Weave, with a card, a stick and a BitLocker stick in the machine:
  the three are among the places, the last one dim with "BitLocker" on it,
  and a click on it says why nothing opens
  a photo of twelve megapixels, progressive, lying on its side as a
  camera held upright writes it, is copied into Pictures byte for byte
  with the day it was taken as its day, and a double click on the card's
  own opens it in Gallery, standing up
  a folder with a folder in it goes to the stick, days and all; one with
  Polish names is cut from the card and pasted into the home, and is
  gone from the card
  a name a FAT disk cannot hold, and a file too large for the stick, are
  refused in words, and leave nothing behind
  a long copy says how far it is, and Esc stops it; what was copied by
  then is taken away again
  on the stick there is no Trash: the question says so, Keep keeps, and
  Remove removes a folder with files in it
  the stick is pulled out while it is shown: Files says so and goes
  home; plugged in again it is a place again; and the card pulled out
  in the middle of a copy off it is what Files says went wrong

  In the classic style: the card and the stick stand in the tree beside
  the disk; a file goes from one to the other with Copy and Paste, and
  is removed after the question; Up stops at the top of the stick; and
  the stick pulled out takes its line in the tree with it.

Run on its own or through scripts/run_tests.py.
"""

import datetime
import io
import os
import random
import re
import shutil
import subprocess
import sys
import tempfile
import time

sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
from ptest import *          # noqa: F401,F403
from ptest import (check, summary, LOOK, _kernel_define, Ext2Image, UiFont,
                   make_mbr_fat_disk, mtools_ok, fat_get, fat_mkdirs,
                   exif_tiff, POLISH)

L = LOOK
LIN = theme("linen")
SRC = "user/gfiles.c"
SW, SH = 1440, 900
CARD_MIB = 128                 # QEMU takes only powers of two for a card
STICK_MIB = 32
HOME = "/home/admin"
CHARS = UiFont.CHARSET + POLISH + "·×"
# FAT keeps the clock on the wall, which is UTC here, for mtools as well
MTOOLS = {**os.environ, "MTOOLS_SKIP_CHECK": "1", "LC_ALL": "C.UTF-8",
          "TZ": "UTC"}
TAKEN = datetime.datetime(2029, 7, 14, 18, 30, 20,
                          tzinfo=datetime.timezone.utc)
WROTE = datetime.datetime(2028, 3, 2, 9, 15, 44,
                          tzinfo=datetime.timezone.utc)
RED, BLUE = (200, 40, 40), (40, 60, 200)

# On the card. The film fills most of it, for a copy that lasts
FILM = "film.mp4"
FILM_MIB = 96
LODZ = {"Dokumenty/Zażółć gęślą jaźń.txt": "Zażółć\n".encode(),
        "Dokumenty/Łódź/plan.txt": b"Piotrkowska\n"}
# In the home, for the stick
TRIP = {"Trip/route.txt": b"over the hills\n",
        "Trip/maps/far.bin": random.Random(7).randbytes(300_001),
        "Trip/maps/empty.txt": b""}
BAD_NAME = "what now?.txt"
# On the stick
OLD = {"old/a.txt": b"a\n", "old/deeper/b.txt": b"b\n"}


def d(name):
    return _kernel_define(SRC, name)


def baseline(top, h, px):
    return top + (h + (px * 73 + 50) // 100) // 2


def at_sector(path, offset):
    return "%s@@%d" % (path, offset * 512)


def put(path, offset, data, dest, when=TAKEN):
    """A file onto a FAT volume by mtools, with a time of its own"""
    with tempfile.NamedTemporaryFile() as tmp:
        tmp.write(data)
        tmp.flush()
        os.utime(tmp.name, (when.timestamp(), when.timestamp()))
        return subprocess.run(
            ["mcopy", "-m", "-i", at_sector(path, offset), tmp.name,
             "::" + dest], env=MTOOLS).returncode == 0


def fat_names(path, offset):
    """Every file and folder of a volume, by mtools, folders with a
    slash behind"""
    r = subprocess.run(["mdir", "-/", "-b", "-i", at_sector(path, offset),
                        "::"], env=MTOOLS, stdout=subprocess.PIPE,
                       stderr=subprocess.DEVNULL)
    return {l[3:] for l in r.stdout.decode(errors="replace").splitlines()
            if l.startswith("::/")}


def fat_when(path, offset, name):
    """A file's day and minute as mdir writes them"""
    r = subprocess.run(["mdir", "-i", at_sector(path, offset), "::/" + name],
                       env=MTOOLS, stdout=subprocess.PIPE,
                       stderr=subprocess.DEVNULL)
    m = re.search(rb"(\d{4})-(\d\d)-(\d\d)\s+(\d+):(\d\d)", r.stdout)
    return tuple(int(x) for x in m.groups()) if m else None


def fsck(path, offset, work):
    """fsck.fat's word on a volume: '' when there is nothing to fix"""
    part = os.path.join(work, "volume")
    with open(path, "rb") as src, open(part, "wb") as dst:
        src.seek(offset * 512)
        shutil.copyfileobj(src, dst)
    r = subprocess.run(["fsck.fat", "-n", part], stdout=subprocess.PIPE,
                       stderr=subprocess.STDOUT)
    os.unlink(part)
    return "" if r.returncode == 0 else ":\n" + \
        r.stdout.decode(errors="replace")


def photo():
    """Red over blue, four megapixels wide by three - the picture as its
    camera was held, written as the sensor saw it: on its side, with
    Exif to say so, in the progressive kind of JPEG"""
    from PIL import Image, ImageOps
    up = Image.new("RGB", (3000, 4000), RED)
    up.paste(BLUE, (0, 2000, 3000, 4000))
    side = up.transpose(Image.Transpose.ROTATE_90)
    out = io.BytesIO()
    side.save(out, "JPEG", quality=90, progressive=True, exif=b"Exif\0\0" +
              exif_tiff(False, {0x010F: "Maker", 0x0112: 6},
                        {0x9003: "2029:07:14 18:30:20"}))
    data = out.getvalue()
    seen = ImageOps.exif_transpose(Image.open(io.BytesIO(data)))
    good = side.size == (4000, 3000) and seen.size == (3000, 4000) and \
        seen.getpixel((1500, 500))[0] > 150 and \
        seen.getpixel((1500, 3500))[2] > 150
    return data, good


def make_media(work, pic, film):
    """The card, the stick, and one with BitLocker: their paths, and where
    the card's volume begins"""
    card = os.path.join(work, "card.img")
    stick = os.path.join(work, "stick.img")
    foreign = os.path.join(work, "locked.img")
    good, start = make_mbr_fat_disk(card, mib=CARD_MIB, fat32=True,
                                    label="HOLIDAY")
    good = good and fat_mkdirs(card, start, [
        "/DCIM", "/DCIM/100CANON", "/Dokumenty", "/Dokumenty/Łódź"])
    good = good and put(card, start, pic, "/DCIM/100CANON/IMG_0001.JPG")
    for name, data in LODZ.items():
        good = good and put(card, start, data, "/" + name)
    if film:
        good = good and put(card, start,
                            random.Random(3).randbytes(1 << 20) * FILM_MIB,
                            "/" + FILM)
    for path, mib in ((stick, STICK_MIB), (foreign, 16)):
        with open(path, "wb") as fh:
            fh.truncate(mib << 20)
    good = good and subprocess.run(
        ["mkfs.fat", "-F", "16", "-n", "KEYS", stick],
        stdout=subprocess.DEVNULL).returncode == 0
    good = good and fat_mkdirs(stick, 0, ["/old", "/old/deeper"])
    for name, data in OLD.items():
        good = good and put(stick, 0, data, "/" + name)
    good = good and put(stick, 0, b"kept\n", "/keep.txt")
    # BitLocker's boot sector, as far as anybody looks who has no key
    with open(foreign, "r+b") as fh:
        fh.write(b"\xEB\x58\x90-FVE-FS-")
        fh.seek(510)
        fh.write(b"\x55\xAA")
    return good, card, start, stick, foreign


def make_home(work, mib):
    """The system's own disk, with a home to copy from and into"""
    tree = os.path.join(work, "tree")
    home = tree + HOME
    for sub in ("Documents/Trip/maps", "Pictures"):
        os.makedirs(os.path.join(home, sub))
    os.makedirs(os.path.join(tree, "tmp"))
    for name, data in {**TRIP, BAD_NAME: b"?\n"}.items():
        p = os.path.join(home, "Documents", name)
        with open(p, "wb") as fh:
            fh.write(data)
        os.utime(p, (WROTE.timestamp(), WROTE.timestamp()))
    img = os.path.join(work, "own.img")
    with open(img, "wb") as fh:
        fh.truncate(mib << 20)
    subprocess.run(["mke2fs", "-q", "-F", "-t", "ext2", "-b", "4096", "-L",
                    "ThreadOS", "-d", tree, img], check=True)
    return img


def devices(card, stick, foreign=None):
    out = ["-device", "sdhci-pci,id=reader",
           "-drive", "if=none,id=slot,format=raw,file=" + card,
           "-device", "sd-card,drive=slot",
           "-device", "qemu-xhci,id=usb",
           "-drive", "if=none,id=key,format=raw,file=" + stick,
           "-device", "usb-storage,bus=usb.0,drive=key,id=stick"]
    if foreign:
        out += ["-drive", "if=none,id=foreign,format=raw,file=" + foreign,
                "-device", "usb-storage,bus=usb.0,drive=foreign,id=other"]
    return out


def pull_out(q):
    q.cmd({"execute": "device_del", "arguments": {"id": "stick"}})


def plug_in(q, stick):
    # QEMU keeps the drive of a device that is gone until it is told
    q.hmp("drive_del key")
    q.hmp("drive_add 0 if=none,id=key2,format=raw,file=" + stick)
    q.cmd({"execute": "device_add",
           "arguments": {"driver": "usb-storage", "bus": "usb.0",
                         "drive": "key2", "id": "stick2"}})


def until(read, good, timeout=20):
    """Reads until it is what is waited for; the last reading"""
    end = time.time() + timeout
    got = read()
    while not good(got) and time.time() < end:
        time.sleep(0.4)
        got = read()
    return got


# --- in Weave ------------------------------------------------------------

class Window:
    """Files in Weave, by its own numbers: where its places, its tiles
    and its menu are"""

    def __init__(self, q):
        self.q = q
        self.W, self.H = q.size()
        self.away = (self.W - 4, self.H // 2)
        self.ox = self.oy = self.cw = self.ch = 0

    def front(self, timeout=30):
        """The corner of the window in front: its thread along the top"""
        q, last = self.q, None
        end = time.time() + timeout
        while time.time() < end:
            q.mouse_goto(*self.away)
            _, _, at = q.screen_raw()
            got = None
            for y in range(0, self.H - 200):
                for x in range(0, self.W - 100, 2):
                    if at(x, y) == LIN["accent"] and \
                            at(x + 99, y) == LIN["accent"] and \
                            at(x, y + 2) == LIN["accent"] and \
                            at(x, y + 3) != LIN["accent"]:
                        got = (x - L["WEAVE_WIN_R"], y)
                        break
                if got:
                    break
            if got and got == last:
                return got[0] + 1, got[1] + L["WEAVE_TITLE_H"] + 1
            last = got
            time.sleep(0.4)
        return None

    def do(self, act, said, timeout=30):
        """Does something, and waits for Files to say what came of it"""
        seen = len(self.q.serial())
        act()
        return self.q.wait_after(seen, said, timeout, line=True)

    def click(self, x, y):
        self.q.click(self.ox + x, self.oy + y)
        self.q.mouse_goto(*self.away)

    def places(self):
        """Down the left: {name: (y of its middle, what its right edge
        says)}, in order"""
        scr = self.q.screen_raw()
        out, y, gap = {}, d("WV_TB_H") + 1 + d("WV_PLACE_TOP"), 0
        step = d("WV_PLACE_H") + d("WV_PLACE_GAP")
        y += step                        # past the word PLACES
        while y + step < self.ch - d("WV_FOOT_H"):
            name = ""
            for face, ink in (("inter", None), ("interb", None),
                              ("inter", LIN["app_dim"])):
                kw = {"fg": ink} if ink else {}
                got = self.q.read_ui(
                    self.ox + 33, self.oy + baseline(
                        y, d("WV_PLACE_H"), d("WV_PLACE_PX")), 130,
                    px=d("WV_PLACE_PX"), face=face, charset=CHARS,
                    screen=scr, **kw)
                if len(got) > len(name):
                    name = got
            if not name:
                if gap:
                    break
                gap = 1                  # ... and past DISKS
                y += 10 + step
                continue
            kind = self.q.find_ui(
                self.ox + 120, self.ox + d("WV_SIDE_W") - 14,
                self.oy + baseline(y, d("WV_PLACE_H"), d("WV_SECT_PX")),
                px=d("WV_SECT_PX"), face="inter", screen=scr)
            out[name] = (y + d("WV_PLACE_H") // 2, kind)
            y += step
        return out

    def place(self, name, said):
        y = self.places().get(name, (0, ""))[0]
        if not y:
            return ""
        return self.do(lambda: self.click(60, y), said)

    def cell(self, k):
        """The tile of the k-th thing shown"""
        main_w = self.cw - d("WV_SIDE_W") - 1 - d("WV_ASIDE_W") - 1
        inner = main_w - 2 * d("WV_PAD")
        cols = (inner + d("WV_CELL_GAP")) // (d("WV_CELL_MIN") +
                                              d("WV_CELL_GAP"))
        w = (inner - (cols - 1) * d("WV_CELL_GAP")) // cols
        return (d("WV_SIDE_W") + 1 + d("WV_PAD") +
                (k % cols) * (w + d("WV_CELL_GAP")) + w // 2,
                d("WV_TB_H") + 1 + d("WV_PAD") +
                (k // cols) * (d("WV_CELL_H") + d("WV_CELL_GAP")) + 40)

    def open(self, k, said, timeout=30):
        x, y = self.cell(k)
        self.q.mouse_goto(self.ox + x, self.oy + y)
        seen = len(self.q.serial())
        self.q.double_click()
        self.q.mouse_goto(*self.away)
        return self.q.wait_after(seen, said, timeout, line=True)

    def menu(self, x, y, row, said, timeout=30):
        """The right button at x, y and then the row-th line of what
        came up under it"""
        self.q.mouse_goto(self.ox + x, self.oy + y)
        self.q.mouse_right_click()
        time.sleep(0.8)
        return self.do(lambda: self.click(
            x + 40, y + 6 + row * d("WV_MENU_ROW") + d("WV_MENU_ROW") // 2),
            said, timeout)

    def on(self, k, row, said, timeout=30):
        return self.menu(*self.cell(k), row, said, timeout)

    def paste(self, said, timeout=60):
        """Paste, from the menu over nothing: the second line of two"""
        return self.menu(d("WV_SIDE_W") + 200, d("WV_TB_H") + 330, 1, said,
                         timeout)

    def sheet(self):
        """Weave's card with a question, in the middle of the window:
        what it asks, and the middles of its yes and its no"""
        pad, cw_, ch_ = 20, _kernel_define("user/ugui.h", "PU_SHEET_W"), \
            _kernel_define("user/ugui.h", "PU_SHEET_H")
        x, y = (self.cw - cw_) // 2, (self.ch - ch_) // 2
        bw = (cw_ - 2 * pad - 10) // 2
        by = y + ch_ - 32 - 16 + 16
        asks = self.q.read_ui(self.ox + x + pad, self.oy + y + 36,
                              cw_ - pad, px=15, face="interb",
                              charset=CHARS)
        return {"asks": asks, "no": (x + pad + bw // 2, by),
                "yes": (x + pad + bw + 10 + bw // 2, by)}

    def foot(self, right=False, busy=False):
        b = self.oy + baseline(self.ch - d("WV_FOOT_H"), d("WV_FOOT_H"),
                               d("WV_FOOT_PX"))
        if right:
            return self.q.find_ui(self.ox + self.cw // 3,
                                  self.ox + self.cw - 12, b,
                                  px=d("WV_FOOT_PX"), face="inter",
                                  charset=CHARS)
        kw = {"face": "interb", "fg": LIN["accent"]} if busy else \
            {"face": "inter", "fg": LIN["app_dim"]}
        return self.q.read_ui(self.ox + 14, b, self.cw // 2,
                              px=d("WV_FOOT_PX"), charset=CHARS + "%()", **kw)


RENAME, CUT, COPY = 1, 2, 3        # the menu over a file: Open is 0
REMOVE, REMOVE_AFTER_PASTE = 4, 5


def in_weave(work):
    pic, good = photo()
    check("Pillow makes a photo on its side and stands it up again", good)
    good, card, start, stick, foreign = make_media(work, pic, True)
    check("mkfs.fat and mtools make the volumes", good)
    own = make_home(work, 256)
    q = Qemu(KERNEL, INITRD, own, sata=True, ram_mib=1024, edid=(SW, SH),
             serial=os.path.join(work, "weave.log"),
             devices=devices(card, stick, foreign))
    try:
        weave_day(q, stick, pic)
    finally:
        q.close()
    weave_after(work, own, card, start, stick, pic)


def weave_day(q, stick, pic):
    check("the desktop came up", q.wait_desktop())
    q.click_desktop()
    check("'layout weave'", "saved" in q.sudo("set layout weave", "saved"))
    check("'theme light'", "saved" in q.sudo("set theme light", "saved"))
    until(q.serial, lambda s: "the Weave style" in s, 10)
    time.sleep(2)
    q.type_line("runw gfiles")
    out = q.wait_after(0, "[files] weave", 60, line=True)
    m = re.search(r"\[files\] weave (\d+) (\d+)", out)
    w = Window(q)
    corner = w.front()
    check("Files opens in Weave", m and corner)
    if not m or not corner:
        return
    w.ox, w.oy = corner
    w.cw, w.ch = int(m.group(1)), int(m.group(2))

    # --- the places --------------------------------------------------------
    have = until(w.places, lambda p: {"HOLIDAY", "KEYS", "USB"} <= set(p))
    check("the card and both sticks are among the places (%s)"
          % ", ".join(have), {"HOLIDAY", "KEYS", "USB"} <= set(have) and
          "Pictures" in have)
    if not {"HOLIDAY", "KEYS", "USB"} <= set(have):
        return
    check("the one that cannot be read says what is on it (%r), the others "
          "nothing (%r, %r)" % (have["USB"][1], have["HOLIDAY"][1],
                                have["KEYS"][1]),
          have["USB"][1] == "BitLocker" and not have["HOLIDAY"][1] and
          not have["KEYS"][1])
    why = "USB is BitLocker, which cannot be read yet"
    foot = until(lambda: w.foot(right=True), lambda s: "BitLocker" in s, 6)
    check("and Files says it in words when it opens (%r)" % foot, foot == why)

    # --- a photo off the card ----------------------------------------------
    out = w.place("HOLIDAY", "[files] here /media/HOLIDAY")
    check("a click on the card opens it", "[files] here /media/HOLIDAY: "
          "3 items" in out)
    foot = w.foot(right=True)
    out = w.place("USB", "[files] USB is BitLocker")
    now = until(lambda: w.foot(right=True), lambda s: "BitLocker" in s, 6)
    check("a click on the one that cannot be read says why (%r, %r before), "
          "and stays" % (now, foot), "[files] " + why in out and
          "[files] here" not in out and now == why and not foot)
    foot = until(w.foot, lambda s: "used of" in s)
    m = re.search(r"([\d.]+) MiB used of ([\d.]+) MiB", foot)
    check("along the foot: the card's use, not the disk's (%r)" % foot,
          m is not None and FILM_MIB <= float(m.group(1)) <= FILM_MIB + 4 and
          CARD_MIB - 6 < float(m.group(2)) < CARD_MIB)
    out = w.open(0, "[files] here /media/HOLIDAY/DCIM:")
    out = w.open(0, "[files] here /media/HOLIDAY/DCIM/100CANON")
    check("DCIM, and the camera's folder in it",
          "[files] here /media/HOLIDAY/DCIM/100CANON: 1 items" in out)
    out = w.on(0, COPY, "[files] copied")
    check("the photo is chosen, its size read from its own header, and "
          "copied", "[files] copied - now Paste" in out)
    out = w.place("Pictures", "[files] here " + HOME + "/Pictures")
    out = w.paste("[files] copied here")
    check("and pasted into Pictures", "[files] copied here" in out)

    out = w.place("HOLIDAY", "[files] here /media/HOLIDAY")
    w.open(0, "[files] here /media/HOLIDAY/DCIM:")
    w.open(0, "[files] here /media/HOLIDAY/DCIM/100CANON")
    seen = len(q.serial())
    w.open(0, "[files] opened in Gallery")
    out = q.wait_after(seen, "[gallery] open", 60, line=True)
    m = re.search(r"\[gallery\] weave (\d+) (\d+)", q.serial()[seen:])
    check("a double click on the card's own opens it in Gallery",
          "[gallery] open IMG_0001.JPG" in out and m is not None)
    if m:
        gw, gh = int(m.group(1)), int(m.group(2))

        def shown():
            at_ = w.front(6)
            if not at_:
                return None
            at = q.screen_raw()[2]
            x = at_[0] + gw // 2
            # a picture three wide and four high, as tall as the room:
            # its middle is the window's, a quarter of it above and below
            return [at(x + dx, at_[1] + gh // 2 + dy)
                    for dy in (-gh // 5, gh // 5) for dx in (-60, 60)]

        def right(c):
            return c is not None and all(near(p, RED, 12) for p in c[:2]) \
                and all(near(p, BLUE, 12) for p in c[2:])
        got = until(shown, right, 60)
        check("all twelve megapixels of it, standing up: red over blue "
              "(%s)" % (got,), right(got))
    q.sendkey("alt-f4")
    until(lambda: w.front(6), lambda c: c == (w.ox, w.oy), 20)

    # --- folders -----------------------------------------------------------
    # Documents holds Trip and then the file with the name
    out = w.place("Documents", "[files] here " + HOME + "/Documents")
    w.on(0, COPY, "[files] copied")
    w.place("KEYS", "[files] here /media/KEYS")
    out = w.paste("[files] copied here")
    check("a folder with a folder in it goes to the stick",
          "[files] copied here" in out and "/media/KEYS: 3 items" in out)
    w.place("Documents", "[files] here " + HOME + "/Documents")
    w.on(1, COPY, "[files] copied")
    w.place("KEYS", "[files] here /media/KEYS")
    out = w.paste("[files] a stick cannot")
    check("a name a FAT disk cannot hold is refused in words",
          "[files] a stick cannot hold that name: \\ : * ? \" < > |" in out)
    w.place("HOLIDAY", "[files] here /media/HOLIDAY")
    w.on(1, CUT, "[files] cut")
    w.place("Documents", "[files] here " + HOME + "/Documents")
    out = w.paste("[files] folder moved here")
    check("a folder cut from the card and pasted into the home",
          "[files] folder moved here" in out)

    # --- too large, and stopped --------------------------------------------
    out = w.place("HOLIDAY", "[files] here /media/HOLIDAY")
    check("is not on the card any more", "/media/HOLIDAY: 2 items" in out)
    w.on(1, COPY, "[files] copied")
    w.place("KEYS", "[files] here /media/KEYS")
    out = w.paste("[files] there is not")
    check("a film larger than the stick is not begun",
          "[files] there is not enough room for it" in out)
    w.place("Pictures", "[files] here " + HOME + "/Pictures")

    def under_way():
        """Pastes the film: what the foot says when some of it is there"""
        w.paste("no such words", timeout=1)
        return until(lambda: w.foot(busy=True),
                     lambda s: re.search(r"[1-9]\d?%", s), 60)
    seen = len(q.serial())
    foot = under_way()
    q.sendkey("esc")
    out = q.wait_after(seen, "[files] stopped", 30, line=True)
    m = re.match(r"Copying " + re.escape(FILM) + r" \(1 of 1, (\d+)%\) - "
                 r"Esc stops$", foot)
    check("a long copy says how far it is (%r)" % foot,
          m is not None and 0 < int(m.group(1)) < 100)
    check("and Esc stops it", "[files] stopped - nothing was copied" in out)

    # --- no Trash on a stick -----------------------------------------------
    w.place("KEYS", "[files] here /media/KEYS")
    # old, Trip, keep.txt - and Paste stands in the menu before the last
    w.on(0, REMOVE_AFTER_PASTE, "no such words", timeout=1)
    asked = until(w.sheet, lambda s: "old" in s["asks"], 10)
    check("removing on the stick asks about the folder (%r)" % asked["asks"],
          asked["asks"] == "Remove the folder 'old'?")
    out = w.do(lambda: w.click(*asked["no"]), "[files] kept")
    check("Keep keeps it", "[files] kept" in out)
    w.on(0, REMOVE_AFTER_PASTE, "no such words", timeout=1)
    until(w.sheet, lambda s: "old" in s["asks"], 10)
    out = w.do(lambda: w.click(*asked["yes"]), "[files] removed")
    check("Remove removes it, with what is in it",
          "[files] removed" in out and "/media/KEYS: 2 items" in out)
    check("and it is off the stick itself by the time Files says so",
          fat_names(stick, 0) & {"old/", "old/a.txt", "keep.txt"} ==
          {"keep.txt"})

    # --- pulled out --------------------------------------------------------
    out = w.do(lambda: pull_out(q), "[files] that disk was taken out")
    check("the stick pulled out while it is shown: Files says so and goes "
          "home", "[files] that disk was taken out" in out and
          "[files] here " + HOME + ":" in out)
    have = until(w.places, lambda p: "KEYS" not in p and "HOLIDAY" in p)
    check("it is not among the places any more, the card is (%s)"
          % ", ".join(have), "KEYS" not in have and "HOLIDAY" in have)
    out = w.do(lambda: plug_in(q, stick), "[files] disks:")
    have = until(w.places, lambda p: "KEYS" in p)
    out = w.place("KEYS", "[files] here /media/KEYS")
    check("plugged in again it is a place again, with what is on it",
          "KEYS" in have and "/media/KEYS: 2 items" in out)

    # the film is still what Paste would paste
    w.place("Pictures", "[files] here " + HOME + "/Pictures")
    seen = len(q.serial())
    foot = under_way()
    q.cmd({"execute": "eject", "arguments": {"device": "slot",
                                             "force": True}})
    out = q.wait_after(seen, "[files] that disk", 60, line=True)
    check("the card pulled out in the middle of a copy off it (%r) is what "
          "Files says went wrong" % foot, "%" in foot and
          "[files] that disk was taken out" in out)
    q.sudo("sync", "")
    time.sleep(3)
    check("nothing went wrong under it", "PANIC" not in q.serial() and
          "already holds" not in q.serial())


def weave_after(work, own, card, start, stick, pic):
    """What is on the three disks, by others"""
    e = Ext2Image(own)
    got = e.read(HOME + "/Pictures/IMG_0001.JPG")
    check("the photo in Pictures is the card's, byte for byte (%d of %d)"
          % (len(got or b""), len(pic)), got == pic)
    st = e.stat(HOME + "/Pictures/IMG_0001.JPG") or {}
    check("with the day the camera gave it",
          st.get("mtime") == int(TAKEN.timestamp()))
    check("of the copies that were not finished nothing is left",
          e.stat(HOME + "/Pictures/" + FILM) is None)
    check("what was cut from the card is in the home, names and all",
          all(e.read(HOME + "/Documents/" + n) == b
              for n, b in LODZ.items()))
    st = e.stat(HOME + "/Documents/Dokumenty/Łódź/plan.txt") or {}
    check("with its own days", st.get("mtime") == int(TAKEN.timestamp()))
    e.close()

    want = {"DCIM/", "DCIM/100CANON/", "DCIM/100CANON/IMG_0001.JPG", FILM}
    got = fat_names(card, start)
    check("mtools: the card has the rest, and only it (%s)"
          % (sorted(got ^ want) or "as it should be"), got == want)
    want = {"keep.txt", "Trip/", "Trip/maps/"} | set(TRIP)
    got = fat_names(stick, 0)
    check("the stick has its file and the folder that was copied (%s)"
          % (sorted(got ^ want) or "as it should be"), got == want)
    check("each byte of it", all(fat_get(stick, 0, "/" + n) == b
                                 for n, b in TRIP.items()))
    t = fat_when(stick, 0, "Trip/route.txt")
    check("with its day (%s)" % (t,), t == WROTE.timetuple()[:5])
    for what, path, offset in (("card", card, start), ("stick", stick, 0)):
        wrong = fsck(path, offset, work)
        check("fsck.fat finds nothing to fix on the %s%s" % (what, wrong),
              not wrong)


# --- in the classic style --------------------------------------------------

# The window: slot 2 of the cascade, content a pixel right and a title
# bar down (as in t_filetree)
CX, CY = 94 + 1, 54 + CONTENT_DY
AWAY = (640, 400)
LETTERS = UiFont.CHARSET + POLISH


def in_classic(work):
    pic = random.Random(5).randbytes(70_001)
    good, card, start, stick, _ = make_media(work, pic, False)
    check("mkfs.fat and mtools make the volumes", good)
    own = make_home(work, 64)
    q = Qemu(KERNEL, INITRD, own, sata=True, ram_mib=512,
             serial=os.path.join(work, "classic.log"),
             devices=devices(card, stick))
    try:
        classic_day(q, stick)
    finally:
        q.close()
    check("mtools reads the copy off the stick",
          fat_get(stick, 0, "/plan.txt") == LODZ["Dokumenty/Łódź/plan.txt"])
    check("and not the file that was removed",
          "keep.txt" not in fat_names(stick, 0))
    check("the original is still on the card", fat_get(
        card, start, "/Dokumenty/Łódź/plan.txt") is not None)
    for what, path, offset in (("card", card, start), ("stick", stick, 0)):
        wrong = fsck(path, offset, work)
        check("fsck.fat finds nothing to fix on the %s%s" % (what, wrong),
              not wrong)


def classic_day(q, stick):
    check("the desktop came up", q.wait_desktop())
    q.mouse_home()
    q.type_line("cd /")
    q.launch_dock("gfiles")

    def away():
        q.mouse_goto(*AWAY)

    def tree():
        away()
        return q.gfiles_tree(CX, CY)

    def rows():
        away()
        return [(n, s) for n, s, _ in q.gfiles_rows(CX, CY, charset=LETTERS)]

    def tree_click(name):
        for i, (depth, n, _) in enumerate(tree()):
            if n == name:
                q.click(CX + 8 + depth * GFILES_TREE_STEP + 34,
                        CY + gfiles_tree_y(i))
                return True
        return False

    def go(name, want):
        tree_click(name)
        return until(rows, lambda r: [n for n, _ in r] == want)

    def pick(name):
        listed = [n for n, _ in rows()]
        if name in listed:
            q.click(CX + GFILES_ROW_X, CY + gfiles_row_y(listed.index(name)))

    def tool(which):
        x, y = gfiles_tool(which)
        q.click(CX + x, CY + y)

    def status(want):
        def read():
            away()
            return q.gfiles_status(CX, CY)
        return until(read, lambda s: want in s)

    lines = until(tree, lambda t: {"HOLIDAY", "KEYS"} <= {n for _, n, _ in t},
                  40)
    tops = [n for depth, n, _ in lines if depth == 0]
    check("in the tree the card and the stick stand beside the disk (%s)"
          % ", ".join(tops), tops[:1] == ["Disk"] and
          sorted(tops[1:]) == ["HOLIDAY", "KEYS"])
    check("and 'media' is not a folder of the disk as well",
          "media" not in [n for _, n, _ in lines] + [n for n, _ in rows()])

    got = go("KEYS", ["old", "keep.txt"])
    check("a click on the stick lists it (%s)" % (got,),
          got == [("old", "folder"), ("keep.txt", "5 B")])
    tool("up")
    said = status("root")
    check("Up stops at the top of it (%r)" % said,
          "this is the root already" in said)

    got = go("HOLIDAY", ["DCIM", "Dokumenty"])
    check("a click on the card lists that (%s)" % (got,),
          got == [("DCIM", "folder"), ("Dokumenty", "folder")])

    def into(name, want):
        listed = [n for n, _ in rows()]
        if name not in listed:
            return []
        q.mouse_goto(CX + GFILES_ROW_X, CY + gfiles_row_y(listed.index(name)))
        q.double_click()
        return until(rows, lambda r: [n for n, _ in r] == want)
    into("Dokumenty", ["Łódź", "Zażółć gęślą jaźń.txt"])
    got = into("Łódź", ["plan.txt"])
    check("into its folders, Polish names as they are (%s)" % (got,),
          got == [("plan.txt", "12 B")])
    pick("plan.txt")
    tool("copy")
    status("copied - now Paste")
    go("KEYS", ["old", "keep.txt"])
    tool("paste")
    said = status("copied here")
    check("Copy on the card, Paste on the stick (%r)" % said,
          "copied here" in said)

    pick("keep.txt")
    x, y = gfiles_button("remove")
    q.click(CX + x, CY + y)
    away()
    said = until(lambda: q.ug_question(CX, CY, GFILES_H),
                 lambda s: "keep" in s, 15)
    check("removing asks first (%r)" % said, said == "Remove 'keep.txt'?")
    x, y = ug_modal(GFILES_H)["yes"]
    q.click(CX + x, CY + y)
    said = status("removed")
    got = [n for n, _ in rows()]
    check("and removes it (%r, %s)" % (said, got), "removed" in said and
          got == ["old", "plan.txt"])

    pull_out(q)
    said = status("taken out")
    tops = [n for depth, n, _ in tree() if depth == 0]
    check("the stick pulled out: said (%r), and gone from the tree (%s)"
          % (said, ", ".join(tops)), "that disk was taken out" in said and
          tops == ["Disk", "HOLIDAY"])
    check("nothing went wrong under it", "PANIC" not in q.serial() and
          "already holds" not in q.serial())


def main():
    print("--- cards and sticks in Files ---")
    for tool in ("mkfs.fat", "fsck.fat"):
        if not shutil.which(tool):
            check("%s is here (dosfstools)" % tool, False)
            return summary()
    if not mtools_ok():
        check("mtools are here", False)
        return summary()
    for part in (in_weave, in_classic):
        if len(sys.argv) > 3 and part.__name__ != sys.argv[3]:
            continue
        with tempfile.TemporaryDirectory() as work:
            part(work)
    return summary()


if __name__ == "__main__":
    sys.exit(main())
