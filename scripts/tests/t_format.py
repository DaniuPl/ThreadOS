#!/usr/bin/env python3
"""ThreadOS test: sticks and memory cards made empty (kernel/format.c,
kernel/rust/mkexfat.rs, user/gformat.c).

What the system makes of a medium is read by programs that never heard
of it: The Sleuth Kit finds the partition and the file system in it,
fsck.exfat and fsck.fat find nothing to fix, mtools reads the FAT ones.
(scripts/fuzz_parsers.py does the same on the host, for media of every
size and cut off at every write; here it is the whole way, from the
window to the wire.)

  Without a desktop, by the system call: a card with two partitions and
  a stick with nothing on it are both listed, the stick without a
  format; every number that belongs to neither, the system's own disk's
  among them, is refused, and so are a name FAT cannot hold and a
  medium too small. The stick becomes FAT32 and the card exFAT, a day's
  work is done on each (libc/tests/mediatst), and the number each had
  before is nobody's afterwards. A stick that cannot be written says so
  and keeps what it has. One pulled out in the middle ends the call
  with an error, at once, and has no format when it comes back.

  In Files, in Weave: the empty stick is a place that says "unknown",
  and a click on it opens the window that formats; the right button on
  the card opens it about the card. The question can be answered with
  Keep, and goes away by itself with the card it is about. Then the
  stick gets a name in Polish and exFAT, and is a place by that name.

  In the classic style the right button on a stick's line in the tree
  opens the same window about it.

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
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from ptest import *          # noqa: F401,F403
from ptest import (check, summary, no64, boot_disc, TEXT_MODE, Ext2Image,
                   _kernel_define, fat_put)
import exfatimg
import t_filesmedia as files_test
from t_media import WORK_CHECKS, LEFT, folders_of, tst, wait_new

CARD_MIB = 128                 # QEMU takes only powers of two for a card
STICK_MIB = 300
GIB = 1 << 30
CARD_AT, STICK_AT = 8192, 2048   # where the volume begins, in sectors


def d(name):
    return _kernel_define("user/gformat.c", name)


def hole(path, size):
    with open(path, "wb") as fh:
        fh.truncate(size)


def two_volumes(path, mib):
    """A card a system's installer was on: a table with two partitions,
    ONE and TWO, each with a file"""
    hole(path, mib << 20)
    half = (mib << 11) // 2
    with open(path, "r+b") as fh:
        fh.seek(446)
        for at, sectors in ((2048, half - 2048), (half, half)):
            fh.write(struct.pack("<B3sB3sII", 0, b"\xfe\xff\xff", 0x0E,
                                 b"\xfe\xff\xff", at, sectors))
        fh.seek(510)
        fh.write(b"\x55\xaa")
    good = True
    for name, at in (("ONE", 2048), ("TWO", half)):
        sectors = (half if at == 2048 else (mib << 11)) - at
        good = good and subprocess.run(
            ["mkfs.fat", "-F", "16", "-n", name, "--offset", str(at), path,
             str(sectors // 2)], stdout=subprocess.DEVNULL,
            stderr=subprocess.DEVNULL).returncode == 0 and \
            fat_put(path, at, b"it was here\n", "/%s.txt" % name.lower())
    return good


def partitions(path):
    """What The Sleuth Kit finds in the table: [(start, end, type)]"""
    out = subprocess.run(["mmls", "-t", "dos", path], capture_output=True,
                         text=True).stdout
    return [(int(a), int(b), t.lower()) for a, b, t in
            re.findall(r"^\d+:\s+\d+:\d+\s+(\d+)\s+(\d+)\s+\d+\s+"
                       r".*\(0x(\w+)\)", out, re.M)]


def fsstat(path, at):
    return subprocess.run(["fsstat", "-o", str(at), path],
                          capture_output=True, text=True, errors="replace",
                          env=exfatimg.ENV).stdout


def judge_exfat(what, path, at, label):
    said = exfatimg.check(path, at * 512)
    check("fsck.exfat finds nothing to fix on the %s%s"
          % (what, said and ":\n" + said), not said)
    wrong, sets, _ = exfatimg.account(path, at * 512)
    check("each of its clusters belongs to one thing at most%s"
          % (":\n" + "\n".join(wrong) if wrong else ""), not wrong)
    got = exfatimg.label(path, at * 512)
    check("The Sleuth Kit calls it exFAT, and it is named %r (%r)"
          % (label, got), got == label and
          "File System Type: exFAT" in fsstat(path, at))
    return sets


def judge_fat(what, path, at, label, work):
    said = files_test.fsck(path, at, work)
    check("fsck.fat finds nothing to fix on the %s%s" % (what, said),
          not said)
    stat = fsstat(path, at)
    check("The Sleuth Kit calls it FAT32, and it is named %r, in both "
          "places that hold a name" % label,
          "File System Type: FAT32" in stat and
          re.search(r"Volume Label \(Boot Sector\): %s\s*$" % label, stat,
                    re.M) is not None and
          re.search(r"Volume Label \(Root Directory\): %s\s*$" % label, stat,
                    re.M) is not None)


# --- by the system call --------------------------------------------------

def usb(name, path, more=""):
    return ["-drive", "if=none,id=%s,format=raw,file=%s%s"
            % (name, path, more),
            "-device", "usb-storage,bus=usb.0,drive=%s,id=dev-%s"
            % (name, name)]


def ask(q, args="", timeout=120):
    """fmttest's answer, a number (None when there was none), and all it
    said"""
    word = "listed" if not args else \
        "not refused" if args == "others" else "said"
    out = q.command(("run fmttest " + args).strip(), "fmttest: " + word,
                    timeout=timeout, line=True)
    m = re.search(r"fmttest: %s (-?\d+)" % word, out)
    return (int(m.group(1)) if m else None), out


def media(q):
    """{name: (medium's number, card or stick, MB, format, path)}"""
    _, out = ask(q)
    return {m.group(4): (int(m.group(1)), m.group(2), int(m.group(3)),
                         m.group(5), m.group(6) or "")
            for m in re.finditer(r"medium (\d+) (card|stick) (\d+) MB: "
                                 r"([^,\r\n]*), (\w+)(?:, is (\S+))?", out)}


def in_text(work):
    p = {n: os.path.join(work, n + ".img")
         for n in ("own", "card", "stick", "small", "locked", "large")}
    good = two_volumes(p["card"], CARD_MIB)
    hole(p["stick"], STICK_MIB << 20)
    hole(p["small"], 20 << 20)
    hole(p["large"], 64 * GIB)
    with open(p["large"], "r+b") as fh:
        # BitLocker's boot sector, as far as anybody looks who has no key
        fh.write(b"\xEB\x58\x90-FVE-FS-" + bytes(499) + b"\x55\xAA")
    hole(p["locked"], 64 << 20)
    good = good and subprocess.run(
        ["mkfs.fat", "-F", "16", "-n", "LOCKED", p["locked"]],
        stdout=subprocess.DEVNULL).returncode == 0
    tree = os.path.join(work, "tree")
    os.makedirs(tree + "/home")
    os.makedirs(tree + "/tmp")
    os.chmod(tree + "/tmp", 0o777)
    with open(tree + "/home/mine.txt", "wb") as fh:
        fh.write(b"mine\n" * 5000)
    hole(p["own"], 64 << 20)
    good = good and subprocess.run(
        ["mke2fs", "-q", "-F", "-t", "ext2", "-b", "4096", "-L", "ThreadOS",
         "-d", tree, p["own"]]).returncode == 0
    check("mkfs.fat, mtools and mke2fs make the media", good)
    with open(p["locked"], "rb") as fh:
        locked = fh.read()

    q = Qemu(KERNEL, INITRD, cdrom=boot_disc(TEXT_MODE), disk=p["own"],
             sata=True, serial=os.path.join(work, "text.log"),
             qemu="qemu-system-x86_64", ram_mib=512,
             devices=["-device", "sdhci-pci,id=reader",
                      "-drive", "if=none,id=slot,format=raw,file="
                      + p["card"], "-device", "sd-card,drive=slot",
                      "-device", "qemu-xhci,id=usb"] +
             usb("stick", p["stick"]) + usb("small", p["small"]) +
             usb("locked", p["locked"], ",readonly=on"))
    try:
        text_day(q, p)
    finally:
        q.close()

    # --- what is on them now, by others ----------------------------------
    got = partitions(p["stick"])
    check("the stick has one partition, to its end, of the kind FAT32 has "
          "(%s)" % got, got == [(STICK_AT, (STICK_MIB << 11) - 1, "0c")])
    judge_fat("stick", p["stick"], STICK_AT, "KEYS", work)
    names = files_test.fat_names(p["stick"], STICK_AT)
    left = set(LEFT) | {"/Zdjęcia z lata/big.bin"}
    want = {n[1:] for n in left} | {f[1:] + "/" for f in folders_of(left)}
    check("mtools finds on it what the work left, and nothing else (%s)"
          % (sorted(names ^ want) or "as it should be"), names == want)

    got = partitions(p["card"])
    check("the card's two partitions are one, of the kind exFAT has (%s)"
          % got, got == [(CARD_AT, (CARD_MIB << 11) - 1, "07")])
    sets = judge_exfat("card", p["card"], CARD_AT, "CARD-2026")
    want = left | folders_of(left)
    check("it has what the work left, and nothing else (%s)"
          % (sorted(set(sets) ^ want) or "as it should be"),
          set(sets) == want)
    with open(p["locked"], "rb") as fh:
        check("the one that cannot be written is as it was",
              fh.read() == locked)
    e = Ext2Image(p["own"])
    check("the system's own disk has its file",
          e.read("/home/mine.txt") == b"mine\n" * 5000)
    e.close()
    with open(p["large"], "rb") as fh:
        start = fh.read(1 << 20)
    check("the one pulled out in the middle claims to be nothing: its first "
          "sector is empty", not start[:512].strip(b"\0"))


def text_day(q, p):
    q.wait_serial("thread64>", timeout=90)
    q.wait_serial_line("The SD card is disk", timeout=30)
    end = time.time() + 40
    have = {}
    while time.time() < end and len(have) < 5:
        time.sleep(1)
        have = media(q)
    # (the empty ones are both called USB, the second with a number)
    empty = {v[2]: v for v in have.values() if v[3] == "unknown"}
    check("what is plugged in: %s" % ", ".join(
        "%s (%s, %d MB, %s)" % (n, v[1], v[2], v[3])
        for n, v in have.items()),
          set(empty) == {STICK_MIB, 20} and
          {"ONE", "TWO", "LOCKED"} <= set(have))
    if set(empty) != {STICK_MIB, 20} or "ONE" not in have:
        return
    stick, small = empty[STICK_MIB][0], empty[20][0]
    card = have["ONE"][0]
    check("the card's two volumes are on one medium, and the others are "
          "others", have["TWO"][0] == card and
          len({stick, small, card, have["LOCKED"][0]}) == 4 and
          have["ONE"][1] == "card" and empty[STICK_MIB][1] == "stick")
    check("a stick without a format has no folder",
          not empty[STICK_MIB][4] and have["ONE"][4] == "/media/ONE")

    # --- no ---------------------------------------------------------------
    taken, out = ask(q, "others")
    m = re.search(r"fmttest: refused (\d+)", out)
    check("of 200 numbers those of the four are not asked about, and each "
          "of the others is refused (%s, %s taken)"
          % (m and m.group(1), taken),
          taken == 0 and m is not None and int(m.group(1)) == 196)
    for args, code, why in (
            ("%d fat32 a.b" % stick, -22, "a point in the name"),
            ("%d fat32 TWELVELETTER" % stick, -22, "twelve letters"),
            ("%d fat32 SMALL" % small, -28, "FAT32 on 20 MB"),
            ("%d fat32 X" % have["LOCKED"][0], -30, "a stick that cannot be "
                                                    "written")):
        got, _ = ask(q, args)
        check("refused: %s (%s)" % (why, got), got == code)
    now = media(q)
    check("and after that everything is as it was", now == have)

    # --- yes --------------------------------------------------------------
    begun = len(q.serial())
    got, _ = ask(q, "%d fat32 KEYS" % stick)
    check("the stick is made FAT32 (%s)" % got, got == 0)
    got, _ = ask(q, "%d exfat Holiday" % card)
    check("the card is made exFAT (%s)" % got, got == 0)
    now = media(q)
    check("both are there by their new names (%s)" % ", ".join(sorted(now)),
          now.get("KEYS", ())[1:4] == ("stick", STICK_MIB, "FAT32") and
          now.get("Holiday", ())[1:4] == ("card", CARD_MIB, "exFAT") and
          "ONE" not in now and "TWO" not in now)
    log = q.serial()[begun:]
    check("the system says what it does", "erased, to be FAT32" in log and
          "erased, to be exFAT" in log and
          re.search(r"FAT32, 29\d MB, is /media/KEYS", log) is not None)
    got, _ = ask(q, "%d fat32 AGAIN" % stick)
    check("the number the stick had is nobody's now (%s)" % got, got == -2)
    if "KEYS" not in now or "Holiday" not in now:
        return
    got, _ = ask(q, '%d exfat CARD-2026' % now["Holiday"][0])
    again = media(q)
    check("formatted once more, the card has the new name only (%s, %s)"
          % (got, ", ".join(sorted(again))), got == 0 and
          "CARD-2026" in again and "Holiday" not in again)
    for name, path in (("stick", "/media/KEYS"),
                       ("card", '/media/CARD-2026')):
        out = tst(q, "work %s /tmp" % path, timeout=240)
        bad = [l.strip() for l in out.splitlines() if "[media] FAIL" in l]
        # The work opens a file that t_media's card has, marked read-only
        # by mtools; on a volume that was empty there is none
        bad = [l for l in bad if "marked read-only is not written" not in l]
        for line in bad:
            check(line, False)
        check("a day's work on the fresh %s" % name, not bad and
              out.count("[media] ok:") == WORK_CHECKS - 1 and
              "work done, 1 failed" in out)

    # --- pulled out in the middle -----------------------------------------
    # So slow that there is a middle: 64 GiB of exFAT is some 2.5 MB of
    # tables
    q.hmp("drive_add 0 if=none,id=large,format=raw,file=%s,"
          "throttling.bps-write=400000" % p["large"])
    q.cmd({"execute": "device_add", "arguments": {
        "driver": "usb-storage", "bus": "usb.0", "drive": "large",
        "id": "dev-large"}})
    end, large = time.time() + 30, None
    while time.time() < end and not large:
        time.sleep(1)
        large = next((v[0] for v in media(q).values() if v[2] == 65536),
                     None)
    check("a stick of 64 GiB is plugged in, with BitLocker on it",
          large is not None and "BitLocker" in q.serial())
    begun = len(q.serial())
    q.type_line("run fmttest %s exfat LARGE" % large)
    out = wait_new(q, begun, "erased, to be exFAT")
    time.sleep(1.5)
    early = "fmttest: said" in q.serial()[begun:]
    q.cmd({"execute": "device_del", "arguments": {"id": "dev-large"}})
    pulled = time.time()
    out = wait_new(q, begun, "fmttest: said", 40)
    took = time.time() - pulled
    check("pulled out while it is formatted, the call says it could not be "
          "written, and does not take long about it (%.1f s)" % took,
          not early and "erased, to be exFAT" in out and
          "fmttest: said -5" in out and took < 15)
    now = media(q)
    check("it is not listed, the others are (%s)" % ", ".join(sorted(now)),
          {"KEYS", "CARD-2026", "LOCKED"} <= set(now) and
          65536 not in {v[2] for v in now.values()})
    check("no lock was taken twice, and nothing stopped",
          "already holds" not in q.serial() and "PANIC" not in q.serial() and
          "broke its own rules" not in q.serial())


# --- in Files --------------------------------------------------------------

class Format:
    """The window that formats, by its own numbers"""

    def __init__(self, q, w):
        self.q, self.w = q, w      # w: Files' window, for front()
        self.at = None

    def find(self):
        self.at = files_test.until(
            lambda: self.w.front(4),
            lambda c: c and c != (self.w.ox, self.w.oy), 20)
        return self.at and self.at != (self.w.ox, self.w.oy)

    def click(self, x, y):
        self.q.click(self.at[0] + x, self.at[1] + y)
        self.q.mouse_goto(*self.w.away)

    def go(self):
        self.click(d("W0") - d("PAD") - d("BTN_W") // 2,
                   d("H0") - d("FOOT_H") + d("BTN_H") // 2)

    def sheet(self):
        """The question, by the place Files' own has"""
        w = files_test.Window(self.q)
        w.ox, w.oy = self.at
        w.cw, w.ch = d("W0"), d("H0")
        return w.sheet()

    def do(self, act, said, timeout=30):
        return self.w.do(act, said, timeout)


# the right button's menu over a stick or a card: Open, Format...
OPEN, FORMAT = 0, 1


def in_weave(work):
    card = os.path.join(work, "card.img")
    stick = os.path.join(work, "stick.img")
    good = two_volumes(card, CARD_MIB)
    check("mkfs.fat and mtools make a card with two partitions", good)
    hole(stick, STICK_MIB << 20)
    own = files_test.make_home(work, 64)
    q = Qemu(KERNEL, INITRD, own, sata=True, ram_mib=1024,
             edid=(files_test.SW, files_test.SH),
             serial=os.path.join(work, "weave.log"),
             devices=files_test.devices(card, stick))
    try:
        weave_day(q, stick)
    finally:
        q.close()
    got = partitions(stick)
    check("the stick has the one partition, of the kind exFAT has (%s)"
          % got, got == [(STICK_AT, (STICK_MIB << 11) - 1, "07")])
    judge_exfat("stick", stick, STICK_AT, "Zdjęcia")
    check("the card nobody said yes about has both its volumes",
          files_test.fat_names(card, 2048) == {"one.txt"} and
          files_test.fat_names(card, (CARD_MIB << 11) // 2) == {"two.txt"})


def weave_day(q, stick):
    check("the desktop came up", q.wait_desktop())
    q.click_desktop()
    check("'layout weave'", "saved" in q.sudo("set layout weave", "saved"))
    check("'theme light'", "saved" in q.sudo("set theme light", "saved"))
    files_test.until(q.serial, lambda s: "the Weave style" in s, 10)
    time.sleep(2)
    q.type_line("runw gfiles")
    out = q.wait_after(0, "[files] weave", 60, line=True)
    m = re.search(r"\[files\] weave (\d+) (\d+)", out)
    w = files_test.Window(q)
    corner = w.front()
    check("Files opens in Weave", m and corner)
    if not m or not corner:
        return
    w.ox, w.oy = corner
    w.cw, w.ch = int(m.group(1)), int(m.group(2))
    f = Format(q, w)

    have = files_test.until(w.places, lambda p: {"ONE", "TWO", "USB"} <=
                            set(p))
    check("the empty stick is a place, and says that what is on it is "
          "unknown (%s)" % have, have.get("USB", (0, ""))[1] == "unknown" and
          have.get("ONE", (0, "?"))[1] == "" and "TWO" in have)
    if not {"ONE", "TWO", "USB"} <= set(have):
        return

    # --- about the card, and no -------------------------------------------
    out = w.menu(60, have["ONE"][0], FORMAT, "[format] about")
    check("the right button on the card, and Format: a window about it",
          "[format] about ONE" in out and f.find())
    if not f.at:
        return
    line = q.read_ui(f.at[0] + d("PAD"), f.at[1] + d("WARN_Y") + 12, 380,
                     px=12, face="inter", charset=files_test.CHARS)
    check("it says that both volumes will be gone (%r)" % line,
          line == "Everything on it will be gone: ONE, TWO")
    f.go()
    asked = files_test.until(f.sheet, lambda s: "ONE" in s["asks"], 10)
    check("the button asks first (%r)" % asked["asks"],
          asked["asks"] == "Format ONE?")
    f.click(*asked["no"])
    gone = files_test.until(f.sheet, lambda s: "ONE" not in s["asks"], 10)
    check("Keep takes the question away, and nothing is formatted",
          "ONE" not in gone["asks"] and "[format] begun" not in q.serial())
    f.go()
    files_test.until(f.sheet, lambda s: "ONE" in s["asks"], 10)
    out = f.do(lambda: q.cmd({"execute": "eject", "arguments": {
        "device": "slot", "force": True}}), "[format] it was taken out")
    gone = files_test.until(f.sheet, lambda s: "ONE" not in s["asks"], 10)
    check("the card taken out while the question is up takes the question "
          "with it", "[format] it was taken out" in out and
          "ONE" not in gone["asks"])
    f.click(*asked["yes"])
    time.sleep(2)
    check("and a click where Format was is about nothing",
          "[format] begun" not in q.serial())
    q.sendkey("alt-f4")
    files_test.until(lambda: w.front(6), lambda c: c == (w.ox, w.oy), 20)

    # --- the stick, and yes -----------------------------------------------
    have = files_test.until(w.places, lambda p: "ONE" not in p)
    out = w.do(lambda: w.click(60, have["USB"][0]), "[format] about")
    check("a click on the stick with no format opens the window about it",
          "[format] about USB" in out and f.find())
    foot = files_test.until(lambda: w.foot(right=True),
                            lambda s: "USB" in s, 6)
    check("and Files says why it does not open the stick (%r)" % foot,
          foot == "USB has no format known here")
    f.click(d("PAD") + 3 * d("KIND_W") // 4,
            d("KIND_Y") + 18 + d("KIND_H") // 2)
    f.click(d("PAD") + 60, d("NAME_Y") + 12)
    q.type_line("Zdj", enter=False)
    q.sendkey("alt_r-e")
    q.type_line("cia", enter=False)
    f.go()
    asked = files_test.until(f.sheet, lambda s: "USB" in s["asks"], 10)
    check("it asks about the stick (%r)" % asked["asks"],
          asked["asks"] == "Format USB?")
    out = f.do(lambda: f.click(*asked["yes"]), "[format] done", 60)
    check("Format formats it", "[format] begun" in out and
          "[format] done" in out)
    line = files_test.until(lambda: q.read_ui(
        f.at[0] + d("PAD"), f.at[1] + d("H0") - d("FOOT_H") + 20, 230, px=12,
        face="inter", charset=files_test.CHARS), lambda s: "Done" in s, 10)
    check("and says so (%r)" % line, line.startswith("Done."))
    q.sendkey("alt-f4")
    files_test.until(lambda: w.front(6), lambda c: c == (w.ox, w.oy), 20)
    have = files_test.until(w.places, lambda p: "Zdjęcia" in p)
    check("in Files the stick is a place by its new name (%s)"
          % ", ".join(have), "Zdjęcia" in have and "USB" not in have and
          have["Zdjęcia"][1] == "")
    out = w.place("Zdjęcia", "[files] here /media/")
    check("that opens, and is empty", ": 0 items" in out)
    q.sudo("sync", "")
    time.sleep(2)
    check("nothing went wrong under it", "PANIC" not in q.serial() and
          "already holds" not in q.serial())


def in_classic(work):
    card = os.path.join(work, "card.img")
    stick = os.path.join(work, "stick.img")
    good = two_volumes(card, CARD_MIB)
    hole(stick, 64 << 20)
    good = good and subprocess.run(
        ["mkfs.fat", "-F", "16", "-n", "KEYS", stick],
        stdout=subprocess.DEVNULL).returncode == 0
    check("mkfs.fat makes the media", good)
    own = files_test.make_home(work, 64)
    q = Qemu(KERNEL, INITRD, own, sata=True, ram_mib=512,
             serial=os.path.join(work, "classic.log"),
             devices=files_test.devices(card, stick))
    CX, CY = files_test.CX, files_test.CY
    try:
        check("the desktop came up", q.wait_desktop())
        q.mouse_home()
        q.type_line("cd /")
        q.launch_dock("gfiles")

        def tree():
            q.mouse_goto(*files_test.AWAY)
            return [n for _, n, _ in q.gfiles_tree(CX, CY)]
        lines = files_test.until(tree, lambda t: "KEYS" in t, 40)
        check("the stick stands in the tree (%s)" % ", ".join(lines),
              "KEYS" in lines)
        if "KEYS" not in lines:
            return
        for name in ("Disk", "KEYS"):
            seen = len(q.serial())
            q.mouse_goto(CX + 60, CY + gfiles_tree_y(lines.index(name)))
            q.mouse_right_click()
            out = q.wait_after(seen, "[format] about",
                               20 if name == "KEYS" else 4, line=True)
            if name == "Disk":
                check("the right button on the system's own disk offers no "
                      "such thing", "[format]" not in out)
            else:
                check("on the stick it opens the window about it",
                      "[format] about KEYS" in out)
    finally:
        q.close()


def main():
    print("--- Formatting sticks and cards ---")
    reason = no64()
    if reason:
        print("SKIPPED: " + reason)
        return summary()
    missing = [t for t in ("mkfs.fat", "fsck.fat", "mcopy")
               if not shutil.which(t)]
    if missing or not exfatimg.tools():
        check("%s are here (dosfstools, mtools, exfatprogs, "
              "sleuthkit)" % ", ".join(missing or exfatimg.NEEDED), False)
        return summary()
    for part in (in_text, in_weave, in_classic):
        if len(sys.argv) > 3 and part.__name__ != sys.argv[3]:
            continue
        with tempfile.TemporaryDirectory() as work:
            part(work)
    return summary()


if __name__ == "__main__":
    sys.exit(main())
