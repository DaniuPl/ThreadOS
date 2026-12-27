#!/usr/bin/env python3
"""ThreadOS smoke test: exFAT, which cards of 64 GB and more come with.

kernel/rust/exfat.rs reads and writes it, and kernel/media.c makes such a
volume a folder under /media like one with FAT. The volumes here are made
by mkfs.exfat and filled by scripts/exfatimg.py, and what the system
wrote on them is judged by fsck.exfat, by The Sleuth Kit, and by the
volume's own books: every cluster with one owner, the bitmap agreeing.
(scripts/fuzz_parsers.py does the same to the driver alone, with
thousands of operations and with damaged volumes.)

  In text mode. The card has a partition table; its files lie as other
  systems leave them: in pieces, in one piece the table knows nothing of
  and in one it does, one whose end was never written and has to read as
  zeros. mediatst does its day's work on it, the same as on FAT. The stick was formatted whole: a
  folder of four hundred files grows past its first cluster there, a
  photo is copied to it, and once that is on the stick the stick says of
  itself that all is written. It is pulled out while a file is being
  written: nothing finished before is lost, no cluster has two owners,
  and plugged in again it is there again. A card of 64 GiB with a file
  of five on it is read and written where 32 bits do not reach. A card
  whose boot sector does not match its checksum is not touched.

  In Files, in Weave: the card is a place by its name in Polish, and a
  folder is copied onto it. A film of more than 4 GiB is refused by a
  FAT stick because of its length, and by the exFAT card only because
  that one is small.

Run on its own or through scripts/run_tests.py.
"""

import calendar
import os
import random
import re
import subprocess
import sys
import tempfile
import time
import zlib

sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from ptest import *          # noqa: F401,F403
from ptest import (check, summary, no64, boot_disc, TEXT_MODE)
import exfatimg
import t_filesmedia as files_test
from t_media import (WORK_CHECKS, LEFT, checks_in, folders_of, tst,
                     wait_new)

FAR_CHECKS = checks_in("far", "now_ms")
GIB = 1 << 30
CARD_MIB = 128                 # QEMU takes only powers of two for a card
STICK_MIB = 32
# A second that FAT could not write: exFAT keeps the hundredths apart
WHEN = (2026, 7, 14, 12, 30, 45)

PHOTO = random.Random(1).randbytes(3_000_001)
ON_CARD = {
    "/DCIM/100CANON/IMG_0001.JPG": PHOTO,
    "/DCIM/100CANON/IMG_0002.JPG": random.Random(2).randbytes(512),
    "/Dokumenty/Zażółć gęślą jaźń.txt": "Zażółć\n".encode(),
    "/Dokumenty/A name that is longer than one entry of fifteen.markdown":
        b"# long\n",
    "/Dokumenty/empty.txt": b"",
    "/Dokumenty/in the table.bin": random.Random(3).randbytes(200_000),
    "/Dokumenty/half.bin": random.Random(4).randbytes(40_000)
        + bytes(60_000),
    "/Dokumenty/📷.txt": b"two units\n",
    "/LOCKED.TXT": b"locked\n",
}


def fill_card(path, start):
    """ON_CARD, each file in a way of its own"""
    v = exfatimg.Volume(path, start * 512)
    for folder in sorted(folders_of(ON_CARD)):
        v.mkdir(folder, when=WHEN)
    for name, data in ON_CARD.items():
        kw = {"when": WHEN}
        if data is PHOTO:
            kw["apart"] = 1
        if "table" in name:
            kw["chained"] = True
        if "LOCKED" in name:
            kw["attributes"] = 0x21
        if "half" in name:
            # what lay in its clusters before is still there
            v.add(name, size=len(data), valid=40_000,
                  pieces={0: data[:40_000] + b"stale" * 12_000}, **kw)
        else:
            v.add(name, data, **kw)
    v.close()


def listing(out):
    """What 'mediatst list' said: {path: (size, crc, time)}, folders as
    None"""
    found = {}
    out = out.encode("latin-1", "replace").decode(errors="replace")
    for line in out.replace("\r", "").splitlines():
        m = re.search(r"\[media\] file (\d+) ([0-9a-f]{8}) (\d+) (/.*)$",
                      line)
        if m:
            found[m.group(4)] = (int(m.group(1)), int(m.group(2), 16),
                                 int(m.group(3)))
        m = re.search(r"\[media\] dir (/.*)$", line)
        if m:
            found[m.group(1)] = None
    return found


def judged(what, path, at=0, pulled=False):
    """Everything outside programs have to say of a volume the system
    wrote on. The books' account of it."""
    said = exfatimg.check(path, at)
    wrong, sets, free = exfatimg.account(path, at)
    if pulled:
        # Clusters that belong to nothing are what a stick taken out in
        # the middle may keep, and what fsck gives back. (And fsck says
        # that it was being written to.)
        wrong = [w for w in wrong
                 if not w.endswith("marked used and belongs to nobody")]
    else:
        check("fsck.exfat finds nothing to fix on the %s%s"
              % (what, said and ":\n" + said), not said)
    check("every cluster of the %s belongs to one thing at most, and the "
          "bitmap says so%s" % (what, ":\n" + "\n".join(wrong) if wrong
                                else ""), not wrong)
    return sets, free


def in_text(work):
    own = os.path.join(work, "own.img")
    card = os.path.join(work, "card.img")
    stick = os.path.join(work, "stick.img")
    large = os.path.join(work, "large.img")
    broken = os.path.join(work, "broken.img")
    with open(own, "wb") as fh:
        fh.truncate(DISK_SIZE)
    start = exfatimg.make_card(card, CARD_MIB, label="CANON", cluster=32768)
    fill_card(card, start)
    exfatimg.make(stick, STICK_MIB, cluster=4096, label="KEYS")
    v = exfatimg.Volume(stick)
    v.add("/hi.txt", b"hello\n", when=WHEN)
    v.close()
    # As large as the first cards that came with it, and holding a film;
    # on this machine's disk it is a hole with a few sectors in it
    lstart = exfatimg.make_card(large, 65536, start=32768)
    v = exfatimg.Volume(large, lstart * 512)
    v.mkdir("/DCIM")
    film = v.add("/DCIM/film.mov", size=5 * GIB, when=WHEN, pieces={
        0: b"start", 4 * GIB - 6: b"ACROSS4GIB..", 5 * GIB - 3: b"end"})
    v.close()
    bstart = exfatimg.make_card(broken, 64, label="BROKEN")
    with open(broken, "r+b") as fh:
        fh.seek(bstart * 512 + 100)      # its serial number
        fh.write(b"\x99")
    check("fsck.exfat finds the volumes made here in order", not (
        exfatimg.check(card, start * 512) or exfatimg.check(stick)
        or exfatimg.check(large, lstart * 512)))

    q = Qemu(KERNEL, INITRD, cdrom=boot_disc(TEXT_MODE), disk=own, sata=True,
             serial=os.path.join(work, "one.log"),
             qemu="qemu-system-x86_64", ram_mib=512,
             devices=["-device", "sdhci-pci,id=reader",
                      "-drive", "if=none,id=slot,format=raw,file=" + card,
                      "-device", "sd-card,drive=slot",
                      "-device", "qemu-xhci,id=usb",
                      "-drive", "if=none,id=key,format=raw,file=" + stick,
                      "-device", "usb-storage,bus=usb.0,drive=key,id=stick"])
    try:
        q.wait_serial("thread64>", timeout=90)
        q.wait_serial_line("The SD card is disk", timeout=30)
        q.wait_serial_line("USB disk: ", timeout=30)

        # --- what the host put there ---------------------------------
        out = tst(q, "list /media")
        t = calendar.timegm(WHEN)
        want = {"/media/CANON": None, "/media/KEYS": None,
                "/media/KEYS/hi.txt": (6, zlib.crc32(b"hello\n"), t)}
        want.update({"/media/CANON" + d: None for d in folders_of(ON_CARD)})
        want.update({"/media/CANON" + n: (len(b), zlib.crc32(b), t)
                     for n, b in ON_CARD.items()})
        got = listing(out)
        check("every file on both is there with its name, size, contents "
              "and time to the second (%d of %d)" % (
                  sum(got.get(k, 0) == v for k, v in want.items()),
                  len(want)), got == want)
        check("the system says what it found",
              re.search(r"SD card: exFAT, 12\d MB, is /media/CANON",
                        q.serial()) is not None
              and re.search(r"exFAT, 3\d MB, is /media/KEYS",
                            q.serial()) is not None)

        # --- a day's work --------------------------------------------
        out = tst(q, "work /media/CANON /.", timeout=240)
        said = [l.strip() for l in out.splitlines() if "[media] " in l]
        bad = [l for l in said if "FAIL" in l]
        ok = [l for l in said if "[media] ok:" in l]
        for l in bad:
            check(l, False)
        check("a day's work on the card: %d answers, all as they should be"
              % len(ok), len(ok) == WORK_CHECKS and not bad
              and "work done, 0 failed" in out)
        out = tst(q, "many /media/KEYS", timeout=240)
        check("four hundred files made, listed, half of them removed",
              "400 made, 400 listed, 400 right, the longest name too" in out)
        out = tst(q, "copy /media/CANON/DCIM/100CANON/IMG_0001.JPG "
                  "/media/KEYS/photo.jpg")
        check("a photo from the card to the stick",
              "copied %d bytes, crc %08x, close 0"
              % (len(PHOTO), zlib.crc32(PHOTO)) in out)
        # closed is not yet flushed: the kernel does that within seconds,
        # and then the volume says so of itself
        end = time.time() + 20
        while time.time() < end and exfatimg.state(stick)[0]:
            time.sleep(0.5)
        on_stick = exfatimg.files(stick)
        dirty, percent = exfatimg.state(stick)
        check("The Sleuth Kit reads the same photo off the stick",
              on_stick.get("/photo.jpg") == PHOTO)
        sets, free = judged("stick, still plugged in", stick)
        vol = exfatimg.Volume(stick)
        used = vol.clusters - free // vol.cluster
        vol.f.close()
        check("which says that nothing waits to be written, and how full it "
              "is (%d%%)" % percent, not dirty
              and percent == used * 100 // vol.clusters)
        many = sets.get("/many", (0,))[0]
        check("the folder of four hundred outgrew its first cluster (%d "
              "bytes)" % many, many > 4 * 4096)

        # --- pulled out in the middle --------------------------------
        begun = len(q.serial())
        q.type_line("run mediatst hold /media/KEYS/half.bin")
        wait_new(q, begun, "holding, 257 written", timeout=60)
        check("while it is written to, it says that",
              exfatimg.state(stick)[0])
        q.cmd({"execute": "device_del", "arguments": {"id": "stick"}})
        out = wait_new(q, begun, "[media] hold done", timeout=60)
        m = re.search(r"held: after (\d+) writes errno (\d+), reading (\d+), "
                      r"by name (\d+)", out)
        check("the stick pulled out while a file is written to it: the "
              "program is told (%s)" % (m.group(0) if m else "it was not"),
              m is not None and int(m.group(1)) >= 256
              and m.group(2) == "5" and m.group(3) == "5"
              and m.group(4) == "2")
        out = wait_new(q, begun, "/media/KEYS is gone")
        check("the system says it went before everything was written",
              "/media/KEYS is gone, before everything was written to it"
              in out)
        got = exfatimg.files(stick)
        check("what was finished before is whole on it",
              got.get("/photo.jpg") == PHOTO
              and got.get("/many/a longer name, number 399.txt")
              == b"file 399\n"
              and sum("a longer name" in k for k in got) == 200)
        judged("stick that was pulled out", stick, pulled=True)

        # QEMU keeps the drive of a device that is gone until it is told
        q.hmp("drive_del key")
        q.hmp("drive_add 0 if=none,id=key2,format=raw,file=" + stick)
        begun = len(q.serial())
        q.cmd({"execute": "device_add",
               "arguments": {"driver": "usb-storage", "bus": "usb.0",
                             "drive": "key2", "id": "stick2"}})
        wait_new(q, begun, "USB disk: ")
        got = listing(tst(q, "list /media/KEYS"))
        check("plugged in again, it is there again with what was finished "
              "on it", (got.get("/media/KEYS/photo.jpg") or ())[:2]
              == (len(PHOTO), zlib.crc32(PHOTO))
              and sum("/many/a longer name" in k for k in got) == 200)

        # --- other cards ---------------------------------------------
        def change(path):
            begun = len(q.serial())
            q.cmd({"execute": "blockdev-change-medium",
                   "arguments": {"device": "slot", "filename": path,
                                 "format": "raw"}})
            wait_new(q, begun, "The SD card is disk")
            return begun
        begun = change(large)
        out = tst(q, "far /media/SD/DCIM/film.mov", timeout=240)
        bad = [l.strip() for l in out.splitlines() if "[media] FAIL" in l]
        for l in bad:
            check(l, False)
        check("a card of 64 GiB, and on it a file of five: read, written, "
              "made longer and cut beyond 4 GiB",
              out.count("[media] ok:") == FAR_CHECKS
              and "far done, 0 failed" in out
              and re.search(r"exFAT, 65\d\d\d MB, is /media/SD",
                            q.serial()[begun:]) is not None)
        begun = change(broken)
        got = listing(tst(q, "list /media"))
        check("a card whose boot sector was damaged: said, and no folder",
              "SD card: exFAT, which cannot be read here"
              in q.serial()[begun:]
              and not any(k.startswith(("/media/SD", "/media/BROKEN"))
                          for k in got) and "/media/KEYS" in got)
        check("no lock was taken twice, and nothing stopped",
              "already holds" not in q.serial() and "PANIC" not in q.serial()
              and "broke its own rules" not in q.serial())
    finally:
        q.close()

    # --- what is on them now, by others ----------------------------------
    at = start * 512
    sets, _ = judged("card", card, at)
    got = exfatimg.files(card, at)
    want = {**ON_CARD, **LEFT}
    total = bytes((i * 7 + i // 4096 * 31) & 255 for i in range(200001))
    over = b"over the edge of a cluster and of sectors"
    total = total[:65516] + over + total[65516 + 41:]
    total += bytes(200000 - 1) + b"end"
    want["/Zdjęcia z lata/big.bin"] = total
    names = set(want) | folders_of(want)
    check("The Sleuth Kit finds the files the work left on the card, and no "
          "others (%s)" % (sorted(set(got) ^ names) or "none"),
          set(got) == names)
    valid = {n: sets[n][1] for n in want if n in sets}
    check("each with what was written to it, the large one written over, "
          "cut, grown and written past its end", all(
              len(got.get(n) or b"") == len(b)
              and (got.get(n) or b"")[:valid[n]] == b[:valid[n]]
              for n, b in want.items() if n in valid) and len(valid) ==
          len(want))
    check("what nobody touched is as it was: a file in pieces, one in the "
          "table, one half written",
          sets["/DCIM/100CANON/IMG_0001.JPG"][2:] == (False, 92)
          and sets["/Dokumenty/in the table.bin"][2:] == (False, 1)
          and sets["/Dokumenty/half.bin"] == (100_000, 40_000, True, 1))
    at = lstart * 512
    judged("large card", large, at)
    v = exfatimg.Volume(large, at)
    sets = exfatimg.account(large, at)[1]
    film.append(film[-1] + 1)            # it grew by 100 bytes
    check("the film has every byte where it belongs",
          sets.get("/DCIM/film.mov") == (5 * GIB + 100, 5 * GIB + 100, True,
                                         1)
          and v.read(film, 0, 7) == b"start\0\0"
          and v.read(film, 4 * GIB - 6, 12) == b"ACRwritten.."
          and v.read(film, 5 * GIB - 3, 103) == b"end" + b"a" * 100)
    v.f.close()


# --- Files ---------------------------------------------------------------

LONG_FILM = "long film.mov"


def in_files(work):
    card = os.path.join(work, "card.img")
    stick = os.path.join(work, "stick.img")
    start = exfatimg.make_card(card, 64, label="Zdjęcia")
    v = exfatimg.Volume(card, start * 512)
    v.mkdir("/DCIM")
    v.add("/DCIM/note.txt", b"a note\n", when=WHEN)
    v.close()
    with open(stick, "wb") as fh:
        fh.truncate(STICK_MIB << 20)
    good = subprocess.run(["mkfs.fat", "-F", "16", "-n", "KEYS", stick],
                          stdout=subprocess.DEVNULL).returncode == 0
    # In the home a folder, and a film that is one byte too long for FAT
    # - all of it a hole
    tree = os.path.join(work, "tree")
    docs = tree + files_test.HOME + "/Documents"
    os.makedirs(docs + "/Trip/maps")
    os.makedirs(os.path.join(tree, "tmp"))
    for name, data in files_test.TRIP.items():
        with open(os.path.join(docs, name), "wb") as fh:
            fh.write(data)
        t = calendar.timegm(WHEN)
        os.utime(os.path.join(docs, name), (t, t))
    with open(os.path.join(docs, LONG_FILM), "wb") as fh:
        fh.truncate(1 << 32)
    own = os.path.join(work, "own.img")
    with open(own, "wb") as fh:
        fh.truncate(256 << 20)
    subprocess.run(["mke2fs", "-q", "-F", "-t", "ext2", "-b", "4096", "-L",
                    "ThreadOS", "-d", tree, own], check=True)
    check("the disks are made", good)

    q = Qemu(KERNEL, INITRD, own, sata=True, ram_mib=1024,
             edid=(files_test.SW, files_test.SH),
             serial=os.path.join(work, "files.log"),
             devices=files_test.devices(card, stick))
    try:
        files_day(q)
    finally:
        q.close()
    at = start * 512
    sets, _ = judged("card", card, at)
    got = exfatimg.files(card, at)
    want = {"/" + n: b for n, b in files_test.TRIP.items()}
    want["/DCIM/note.txt"] = b"a note\n"
    want.update({d: None for d in folders_of(want)})
    check("the folder is on the card with every byte of it, and nothing of "
          "the film (%s)" % (sorted(set(got) ^ set(want)) or "nothing else"),
          got == want)


def files_day(q):
    f = files_test
    check("the desktop came up", q.wait_desktop())
    q.click_desktop()
    check("'layout weave'", "saved" in q.sudo("set layout weave", "saved"))
    check("'theme light'", "saved" in q.sudo("set theme light", "saved"))
    f.until(q.serial, lambda s: "the Weave style" in s, 10)
    time.sleep(2)
    q.type_line("runw gfiles")
    out = q.wait_after(0, "[files] weave", 60, line=True)
    m = re.search(r"\[files\] weave (\d+) (\d+)", out)
    w = f.Window(q)
    corner = w.front()
    check("Files opens in Weave", m and corner)
    if not m or not corner:
        return
    w.ox, w.oy = corner
    w.cw, w.ch = int(m.group(1)), int(m.group(2))
    have = f.until(w.places, lambda p: {"Zdjęcia", "KEYS"} <= set(p))
    check("the card is a place by its own name, and one that can be opened "
          "(%s)" % have, have.get("Zdjęcia", (0, "?"))[1] == "")
    if "Zdjęcia" not in have:
        return
    # (the log is UTF-8, and read here a byte at a time)
    mount = "/media/Zdjęcia".encode().decode("latin-1")
    out = w.place("Zdjęcia", "[files] here " + mount)
    check("a click on it opens it", mount + ": 1 items" in out)
    home = f.HOME + "/Documents"
    w.place("Documents", "[files] here " + home)
    w.on(0, f.COPY, "[files] copied")
    w.place("Zdjęcia", "[files] here " + mount)
    out = w.paste("[files] copied here")
    check("a folder is copied onto it",
          "[files] copied here" in out and mount + ": 2 items" in out)

    w.place("Documents", "[files] here " + home)
    w.on(1, f.COPY, "[files] copied")
    w.place("KEYS", "[files] here /media/KEYS")
    out = w.paste("[files] a file of")
    check("a film of 4 GiB does not go onto a FAT stick, and why",
          "[files] a file of 4 GiB or more does not fit on a FAT disk" in out)
    w.place("Zdjęcia", "[files] here " + mount)
    out = w.paste("[files] there is not")
    check("onto this card only because it is a small one",
          "[files] there is not enough room for it" in out)
    q.sudo("sync", "")
    time.sleep(3)
    check("nothing went wrong under it", "PANIC" not in q.serial() and
          "already holds" not in q.serial())


def main():
    print("--- exFAT on sticks and cards ---")
    reason = no64()
    if reason:
        print("SKIPPED: " + reason)
        return summary()
    if not exfatimg.tools():
        check("%s are here (exfatprogs, sleuthkit)"
              % ", ".join(exfatimg.NEEDED), False)
        return summary()
    for part in (in_text, in_files):
        if len(sys.argv) > 3 and part.__name__ != sys.argv[3]:
            continue
        with tempfile.TemporaryDirectory() as work:
            part(work)
    return summary()


if __name__ == "__main__":
    sys.exit(main())
