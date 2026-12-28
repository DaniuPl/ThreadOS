#!/usr/bin/env python3
"""ThreadOS smoke test: sticks and memory cards in the file tree.

A FAT volume on a stick or a card that is plugged in is a folder,
/media/NAME, for every program that opens files (kernel/media.c over
kernel/fat.c). Who says whether that works is never the system itself:
the volumes are made by mkfs.fat and mtools, what the system reads off
them is compared with what was put there, and what it wrote is read back
by mtools, on volumes fsck.fat has to find nothing to fix on.

  With a disk of its own, a card reader and a USB port. The card has a
  partition table and FAT32; the stick was formatted whole and has none,
  in FAT16, with mkfs.fat's boot code where a table would be - code that
  reads as a table of nonsense. libc/tests/mediatst does a day's work on
  the card with open, write, rename, unlink and the rest (what each has
  to answer is in it), copies a photo from one to the other, and makes
  more files than the kernel keeps in mind at once. The stick is pulled
  out while a file is being written to it: the program is told, the
  folder goes, the machine runs on, and the stick plugged in again is
  there again. A card that BitLocker encrypted, which is not read here,
  is said to be one (exFAT is t_exfat's, NTFS t_ntfs's). Two cards of
  one name do not become one folder.

  With no disk at all, as the system runs from its own stick: /media is
  there although nothing else in the root is.

Run on its own or through scripts/run_tests.py.
"""

import os
import random
import re
import shutil
import subprocess
import sys
import tempfile
import time
import zlib

sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
from ptest import *          # noqa: F401,F403
from ptest import (check, summary, no64, boot_disc, make_mbr_fat_disk,
                   mtools_ok, fat_put, fat_get, fat_mkdirs, TEXT_MODE)

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(
    os.path.abspath(__file__))))

CARD_MIB = 128                 # QEMU takes only powers of two for a card
STICK_MIB = 32
MTOOLS = {**os.environ, "MTOOLS_SKIP_CHECK": "1", "LC_ALL": "C.UTF-8"}

PHOTO = random.Random(1).randbytes(3_000_001)
ON_CARD = {
    "/DCIM/100CANON/IMG_0001.JPG": PHOTO,
    "/DCIM/100CANON/IMG_0002.JPG": random.Random(2).randbytes(512),
    "/Dokumenty/Zażółć gęślą jaźń.txt": "Zażółć\n".encode(),
    "/Dokumenty/A name that is longer than eight and three.markdown":
        b"# long\n",
    "/Dokumenty/empty.txt": b"",
    "/LOCKED.TXT": b"locked\n",
}
# What libc/tests/mediatst leaves behind on a volume it worked on
LEFT = {
    "/Zdjęcia z lata/Łódź – plan.txt": b"Piotrkowska\n",
    "/Two.TXT": b"one\n",
    "/moved here/c/deep.txt": b"deep\n",
    "/moved here/c/gone.txt": b"new\n",
}


def at(path, offset):
    return "%s@@%d" % (path, offset * 512)


def names(path, offset, where="/"):
    """Every file and folder below 'where', by mtools, folders with a
    slash behind"""
    r = subprocess.run(["mdir", "-/", "-b", "-i", at(path, offset),
                        "::" + where], env=MTOOLS, stdout=subprocess.PIPE,
                       stderr=subprocess.DEVNULL)
    return {l[2:] for l in r.stdout.decode(errors="replace").splitlines()
            if l.startswith("::")}


def whole(path, offset, work):
    """fsck.fat's word on a volume: '' when there is nothing to fix"""
    part = os.path.join(work, "volume")
    with open(path, "rb") as src, open(part, "wb") as dst:
        src.seek(offset * 512)
        shutil.copyfileobj(src, dst)
    r = subprocess.run(["fsck.fat", "-n", part], stdout=subprocess.PIPE,
                       stderr=subprocess.STDOUT)
    os.unlink(part)
    return "" if r.returncode == 0 else r.stdout.decode(errors="replace")


def listing(out):
    """What 'mediatst list' said: {path: (size, crc)}, folders as None"""
    found = {}
    out = out.encode("latin-1", "replace").decode(errors="replace")
    for line in out.replace("\r", "").splitlines():
        m = re.search(r"\[media\] file (\d+) ([0-9a-f]{8}) \d+ (/.*)$", line)
        if m:
            found[m.group(3)] = (int(m.group(1)), int(m.group(2), 16))
        m = re.search(r"\[media\] dir (/.*)$", line)
        if m:
            found[m.group(1)] = None
    return found


def folders_of(files):
    dirs = set()
    for f in files:
        while f.rfind("/") > 0:
            f = f[:f.rfind("/")]
            dirs.add(f)
    return dirs


def expected(top, files):
    want = {top + d: None for d in folders_of(files)}
    want.update({top + f: (len(b), zlib.crc32(b)) for f, b in files.items()})
    return want


def make_card(path, label="HOLIDAY", files=ON_CARD):
    made, start = make_mbr_fat_disk(path, mib=CARD_MIB, fat32=True,
                                    label=label)
    made = made and fat_mkdirs(path, start, sorted(folders_of(files)))
    for name, data in files.items():
        made = made and fat_put(path, start, data, name)
    if "/LOCKED.TXT" in files:
        made = made and subprocess.run(
            ["mattrib", "+r", "-i", at(path, start), "::/LOCKED.TXT"],
            env=MTOOLS).returncode == 0
    return made, start


def tst(q, args, timeout=120):
    what = args.split()[0]
    return q.command("run mediatst " + args, "[media] %s done" % what,
                     timeout=timeout, line=True)


def wait_new(q, start, text, timeout=30):
    end = time.time() + timeout
    while time.time() < end:
        if q.line_end(q.serial()[start:], text) >= 0:
            break
        time.sleep(0.2)
    return q.serial()[start:]


def with_a_disk(work):
    own = os.path.join(work, "own.img")
    card = os.path.join(work, "card.img")
    twin = os.path.join(work, "twin.img")
    stick = os.path.join(work, "stick.img")
    foreign = os.path.join(work, "ntfs.img")
    for path, size in ((own, DISK_SIZE), (stick, STICK_MIB << 20),
                       (foreign, CARD_MIB << 20)):
        with open(path, "wb") as fh:
            fh.truncate(size)
    made, start = make_card(card)
    made2, start2 = make_card(twin, files={"/twin.txt": b"the other one\n"})
    r = subprocess.run(["mkfs.fat", "-F", "16", "-n", "KEYS", stick],
                       stdout=subprocess.DEVNULL)
    check("mkfs.fat and mtools make the volumes", made and made2
          and r.returncode == 0 and fat_put(stick, 0, b"hello\n", "/hi.txt"))
    # BitLocker's boot sector, as far as anybody looks who has no key
    with open(foreign, "r+b") as fh:
        fh.write(b"\xEB\x58\x90-FVE-FS-")
        fh.seek(510)
        fh.write(b"\x55\xAA")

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
        want = {"/media/HOLIDAY": None, "/media/KEYS": None}
        want.update(expected("/media/HOLIDAY", ON_CARD))
        want.update(expected("/media/KEYS", {"/hi.txt": b"hello\n"}))
        got = listing(out)
        check("every file on both is there with its name, size and contents "
              "(%d of %d)" % (sum(got.get(k, 0) == v for k, v in want.items()),
                              len(want)), got == want)
        check("the system says what it found: a card's FAT32 and a stick's "
              "FAT16", re.search(r"SD card: FAT32, 12\d MB, is "
                                  r"/media/HOLIDAY", q.serial())
              and re.search(r"FAT16, 31 MB, is /media/KEYS", q.serial())
              is not None)

        # --- a day's work --------------------------------------------
        out = tst(q, "work /media/HOLIDAY /.", timeout=240)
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
        out = tst(q, "copy /media/HOLIDAY/DCIM/100CANON/IMG_0001.JPG "
                  "/media/KEYS/photo.jpg")
        check("a photo from the card to the stick",
              "copied %d bytes, crc %08x, close 0"
              % (len(PHOTO), zlib.crc32(PHOTO)) in out)
        # closed is not yet flushed: the kernel does that within seconds
        end = time.time() + 15
        while time.time() < end and \
                fat_get(stick, 0, "/photo.jpg") != PHOTO:
            time.sleep(0.5)
        check("mtools reads the same photo off the stick",
              fat_get(stick, 0, "/photo.jpg") == PHOTO)

        # --- pulled out in the middle --------------------------------
        begun = len(q.serial())
        q.type_line("run mediatst hold /media/KEYS/half.bin")
        wait_new(q, begun, "holding, 257 written", timeout=60)
        q.cmd({"execute": "device_del", "arguments": {"id": "stick"}})
        out = wait_new(q, begun, "[media] hold done", timeout=60)
        m = re.search(r"held: after (\d+) writes errno (\d+), reading (\d+), "
                      r"by name (\d+)", out)
        check("the stick pulled out while a file is written to it: the "
              "program is told (%s)" % (m.group(0) if m else "it was not"),
              m is not None and int(m.group(1)) >= 256
              and m.group(2) == "5" and m.group(3) == "5"
              and m.group(4) == "2")
        m = re.search(r"longest write took (\d+) ms", out)
        check("at once, not when a transfer's five seconds are over (%s ms)"
              % (m.group(1) if m else "?"),
              m is not None and int(m.group(1)) < 4500)
        out = wait_new(q, begun, "/media/KEYS is gone")
        check("the system says it went before everything was written",
              "/media/KEYS is gone, before everything was written to it"
              in out)
        out = tst(q, "list /media")
        check("its folder is not there, the card's is",
              not any(k.startswith("/media/KEYS") for k in listing(out))
              and "/media/HOLIDAY/LOCKED.TXT" in listing(out))

        # QEMU keeps the drive of a device that is gone until it is told
        q.hmp("drive_del key")
        q.hmp("drive_add 0 if=none,id=key2,format=raw,file=" + stick)
        begun = len(q.serial())
        q.cmd({"execute": "device_add",
               "arguments": {"driver": "usb-storage", "bus": "usb.0",
                             "drive": "key2", "id": "stick2"}})
        wait_new(q, begun, "USB disk: ")
        out = tst(q, "list /media/KEYS")
        got = listing(out)
        check("plugged in again, it is there again with what was finished "
              "on it", got.get("/media/KEYS/photo.jpg")
              == (len(PHOTO), zlib.crc32(PHOTO))
              and got.get("/media/KEYS/hi.txt") == (6, zlib.crc32(b"hello\n"))
              and sum("/many/a longer name" in k for k in got) == 200)

        # --- another card --------------------------------------------
        def change(path):
            begun = len(q.serial())
            q.cmd({"execute": "blockdev-change-medium",
                   "arguments": {"device": "slot", "filename": path,
                                 "format": "raw"}})
            return begun
        begun = change(foreign)
        wait_new(q, begun, "The SD card is disk")
        out = tst(q, "list /media")
        check("a card with BitLocker: said, and no folder",
              "SD card: BitLocker, which cannot be read here"
              in q.serial()[begun:]
              and not any("SD" in k or "HOLIDAY" in k for k in listing(out)))
        begun = change(twin)
        wait_new(q, begun, "The SD card is disk")
        out = tst(q, "list /media/HOLIDAY")
        check("another card of the first one's name in its folder: its own "
              "files and none of the first's",
              listing(out) == {"/media/HOLIDAY/twin.txt":
                               (14, zlib.crc32(b"the other one\n"))})
        q.hmp("drive_add 0 if=none,id=key3,format=raw,file=" + card)
        begun = len(q.serial())
        q.cmd({"execute": "device_add",
               "arguments": {"driver": "usb-storage", "bus": "usb.0",
                             "drive": "key3", "id": "stick3"}})
        wait_new(q, begun, "USB disk: ")
        got = listing(tst(q, "list /media"))
        check("a third stick since the start is seen like the first (there "
              "was room for two)", "USB disk: " in q.serial()[begun:])
        check("two volumes of one name are two folders",
              "/media/HOLIDAY/twin.txt" in got
              and got.get("/media/HOLIDAY-2/moved here/c/gone.txt")
              == (4, zlib.crc32(b"new\n")))
        out = q.to_prompt("disks", "disk 1:")
        check("and the machine's disk is the one in use throughout",
              re.search(r"disk 1: AHCI[^\n]*<- in use", out) is not None)
        check("no lock was taken twice", "already holds" not in q.serial()
              and "PANIC" not in q.serial())
    finally:
        q.close()

    # --- what is on them now, by others ----------------------------------
    for what, path, offset in (("card", card, start), ("stick", stick, 0),
                               ("other card", twin, start2)):
        if what == "stick":
            continue             # it was pulled out: below
        wrong = whole(path, offset, work)
        check("fsck.fat finds nothing to fix on the %s%s"
              % (what, wrong and ":\n" + wrong), not wrong)
    want = {**ON_CARD, **LEFT}
    big = "/Zdjęcia z lata/big.bin"
    there = names(card, start)
    there ^= set(want) | {big} | {d + "/"
                                  for d in folders_of(list(want) + [big])}
    check("mtools finds the files the work left, and no others (%s)"
          % (sorted(there) or "none"), not there)
    check("each with what was written to it",
          all(fat_get(card, start, n) == b for n, b in want.items()))
    total = bytes((i * 7 + i // 4096 * 31) & 255 for i in range(200001))
    over = b"over the edge of a cluster and of sectors"
    total = total[:65516] + over + total[65516 + 41:]
    total += bytes(200000 - 1) + b"end"
    check("the large one too: written over, cut, grown and written past its "
          "end", fat_get(card, start, big) == total)
    r = subprocess.run(["mdir", "-i", at(card, start), "::/moved here/c/gone.txt"],
                       env=MTOOLS, stdout=subprocess.PIPE,
                       stderr=subprocess.DEVNULL)
    check("with the time it was given",
          re.search(rb"2001-02-03\s+4:05", r.stdout) is not None)
    # A stick pulled out in the middle may keep clusters that belong to
    # nothing, and a second table a step behind the first. A file that
    # shares another's clusters, or points nowhere, is damage.
    wrong = whole(stick, 0, work)
    check("nothing on the stick that was pulled out is damaged%s"
          % (wrong and ":\n" + wrong),
          not re.search("share clusters|Bad|beyond|starts with free|"
                        "contains a free|invalid", wrong))
    check("what was finished before is whole on it",
          fat_get(stick, 0, "/photo.jpg") == PHOTO
          and fat_get(stick, 0, "/many/a longer name, number 399.txt")
          == b"file 399\n")


def without_a_disk(work):
    card = os.path.join(work, "card.img")
    made, start = make_card(card, label="NO NAME")
    check("mtools makes a card that was given no name", made)
    q = Qemu(KERNEL, INITRD, cdrom=boot_disc(TEXT_MODE),
             serial=os.path.join(work, "two.log"),
             qemu="qemu-system-x86_64", ram_mib=512,
             devices=["-device", "sdhci-pci,id=reader",
                      "-drive", "if=none,id=slot,format=raw,file=" + card,
                      "-device", "sd-card,drive=slot"])
    try:
        q.wait_serial("thread64>", timeout=90)
        q.wait_serial_line("The SD card is disk", timeout=30)
        out = tst(q, "list /")
        check("on a machine with no disk the root holds the card, as "
              "/media/SD, and nothing else",
              {k.replace("//", "/", 1): v for k, v in listing(out).items()}
              == {"/media": None, "/media/SD": None,
                  **expected("/media/SD", ON_CARD)})
        out = tst(q, "work /media/SD", timeout=240)
        bad = [l.strip() for l in out.splitlines() if "[media] FAIL" in l]
        check("and it is worked on the same%s" % (bad or ""),
              "work done, 0 failed" in out)
    finally:
        q.close()
    wrong = whole(card, start, work)
    check("fsck.fat finds nothing to fix on it%s" % (wrong and ":\n" + wrong),
          not wrong)


def checks_in(what, after):
    """How many answers 'mediatst WHAT' has to give, out of its source"""
    with open(os.path.join(ROOT, "libc/tests/mediatst.c")) as fh:
        src = fh.read()
    begin = src.index("static void %s(" % what)
    return src[begin:src.index(" %s(" % after, begin)].count("\tCHECK(")


WORK_CHECKS = checks_in("work", "many")


def main():
    print("--- sticks and cards in the file tree ---")
    reason = no64()
    if reason:
        print("SKIPPED: " + reason)
        return summary()
    for tool in ("mkfs.fat", "fsck.fat"):
        if not shutil.which(tool):
            check("%s is here (dosfstools)" % tool, False)
            return summary()
    if not mtools_ok():
        check("mtools are here", False)
        return summary()
    for part in (with_a_disk, without_a_disk):
        if len(sys.argv) > 3 and part.__name__ != sys.argv[3]:
            continue
        with tempfile.TemporaryDirectory() as work:
            part(work)
    return summary()


if __name__ == "__main__":
    sys.exit(main())
