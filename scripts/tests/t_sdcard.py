#!/usr/bin/env python3
"""ThreadOS smoke test: SD cards, and the first driver written in Rust.

A laptop's card reader follows one standard (SD Host Controller, PCI
class 08/05), and kernel/rust/ has the driver for it. What is checked is
not that a card was seen but that it is a DISK like any other, whichever
way its data travels: what mtools put on it is read inside the system,
and what the system wrote is read by mtools - byte for byte, in the
image file QEMU keeps the card in.

Two machines:

  The first has a disk of its own and a reader with DMA. A 64 MB card is
  in from the start; it is taken out, a larger one is put in, that one
  is changed for the first one again. An 8 GB card is addressed by the
  sector and a 64 MB one by the byte, so a sector past 4 GB is read on
  the large one: a driver that mixed the two up reads something else
  there, or nothing. The card is pulled out once in the middle of a
  program's reading. And it refuses a write once: a card can protect a
  part of itself, and the test has it do that from outside, through the
  reader's registers, as a program that got at the card before would
  have. (The switch on a card's side is the one thing not checked: no
  QEMU this runs on can show it - "Cannot use read-only drive as SD
  card".)

  The second has NO disk of its own and two readers. The first cannot
  move data itself, has no high speed, and holds a card from before
  version 2.00, which stays silent when asked what it is. The other is
  of version 3.00, whose clock divider is laid out differently, and
  gives only 3.0 V. The machine must take neither card for its own disk
  - an empty disk of its own is one it formats.

The installer refuses a card, because the system would not find itself
on one after a restart.

Run on its own or through scripts/run_tests.py.
"""

import hashlib
import os
import random
import re
import socket
import sys
import tempfile
import time
import zlib

sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
from ptest import *          # noqa: F401,F403
from ptest import (check, summary, no64, boot_disc, make_mbr_fat_disk,
                   mtools_ok, fat_put, fat_get, TEXT_MODE)

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(
    os.path.abspath(__file__))))
# in the initrd as cacert.pem: a couple of hundred kilobytes, so its
# way to the card takes writes of many sectors
CERTS = os.path.join(ROOT, "third_party", "cacert", "cacert.pem")

CHUNK = 4096                 # user/fspar.c's
STICK_CHUNKS = 512           # /BIG.DAT: 2 MB, which it reads four times
OLD_CHUNKS = 64              # and on the old card
STICK_PASSES = 4

SMALL_MIB = 64
LARGE_MIB = 8192
# past the 4 GB a card addressed by the byte could reach
FAR = 12_000_000
RUN = 256                    # sectors: the most 'disks read' asks for

# QEMU's reader as it comes: 52 MHz, SDMA, high speed, 3.3 V and 1.8 V
CAPS = 0x057834B4
NO_DMA_NO_HS = CAPS & ~(1 << 22) & ~(1 << 21)
ONLY_3V0 = CAPS & ~(1 << 24) & ~(1 << 26) | 1 << 25


def pattern(chunk):
    """/BIG.DAT as user/fspar.c expects it"""
    base = chunk * 13 + ord("s")
    return bytes((i * 7 + base) & 0xFF for i in range(CHUNK))


def rot_sum(data):
    """What the kernel's 'fatsum' computes, written out a second time"""
    s = 0
    for b in data:
        s = ((((s << 1) & 0xFFFFFFFF) | (s >> 31)) + b) & 0xFFFFFFFF
    return s


def sha(path, first=None):
    """Of a whole image, or of its first bytes (a large one is sparse,
    and nothing here writes past its start)"""
    with open(path, "rb") as fh:
        return hashlib.sha256(fh.read(first) if first else fh.read()).digest()


def card_number(listing):
    """Which disk the card is, from 'disks'; 0 when it is not there"""
    m = re.search(r"disk (\d+): SD card, (\d+) sectors", listing)
    return int(m.group(1)) if m else 0


def noise_at(path, sector, seed):
    """Sectors nobody could have guessed, put straight into the image"""
    data = random.Random(seed).randbytes(RUN * 512)
    with open(path, "r+b") as fh:
        fh.seek(sector * 512)
        fh.write(data)
    return zlib.crc32(data)


def crc_inside(q, disk, sector):
    out = q.command("disks read %d %d %d" % (disk, sector, RUN), "crc32 ",
                    timeout=20, line=True)
    m = re.search(r"%d sectors from %d in one command, crc32 ([0-9a-f]{8})"
                  % (RUN, sector), out)
    return int(m.group(1), 16) if m else None


def wait_new(q, start, text, timeout=20):
    """What came on the port after 'start', up to the end of the line
    with 'text' in it"""
    end = time.time() + timeout
    while time.time() < end:
        fresh = q.serial()[start:]
        if q.line_end(fresh, text) >= 0:
            return fresh
        time.sleep(0.2)
    return q.serial()[start:]


def change(q, drive, path):
    q.cmd({"execute": "blockdev-change-medium",
           "arguments": {"device": drive, "filename": path,
                         "format": "raw"}})


def written_elsewhere(q, drive):
    """How many writes QEMU has done to the disks other than the card
    (whose own it does not count)"""
    return sum(s["stats"]["wr_operations"]
               for s in q.cmd({"execute": "query-blockstats"})["return"]
               if s.get("device") != drive)


def protect_start(q, reader, path):
    """Has the card protect its first 2 MB against writing: CMD28 put
    into the reader's registers by QEMU's test port, between two of the
    driver's own commands (it is idle: nothing is on the card's wires
    but what somebody asks for). True when the card took it."""
    bar = 0
    for bus in q.cmd({"execute": "query-pci"})["return"]:
        for dev in bus["devices"]:
            if dev["qdev_id"] == reader:
                bar = dev["regions"][0]["address"]
    with socket.socket(socket.AF_UNIX) as s:
        s.settimeout(10)
        s.connect(path)
        with s.makefile("rw") as f:
            def ask(line):
                f.write(line + "\n")
                f.flush()
                return f.readline().split()
            ask("writel 0x%x 0x0" % (bar + 0x08))           # the address
            ask("writew 0x%x 0x%x" % (bar + 0x0E, 28 << 8 | 0x1B))
            status = int(ask("readl 0x%x" % (bar + 0x10))[1], 16)
            done = int(ask("readl 0x%x" % (bar + 0x30))[1], 16)
            ask("writel 0x%x 0x%x" % (bar + 0x30, done))
    # answered, from the transfer state, with none of the error bits
    return done & 1 == 1 and status >> 9 & 15 == 4 and not status >> 19


def main_reader(d):
    own = os.path.join(d, "own.img")
    small = os.path.join(d, "small.img")
    large = os.path.join(d, "large.img")
    with open(own, "wb") as fh:
        fh.truncate(DISK_SIZE)
    big = b"".join(pattern(c) for c in range(STICK_CHUNKS))
    made, at = make_mbr_fat_disk(small, mib=SMALL_MIB, fat32=True,
                                 label="HOLIDAY")
    made2, at2 = make_mbr_fat_disk(large, mib=LARGE_MIB, fat32=True,
                                   label="BIGCARD")
    check("mtools makes the cards, with files on them",
          made and made2 and fat_put(small, at, big, "/BIG.DAT")
          and fat_put(large, at2, b"on the large card\n", "/large.txt"))
    near = noise_at(small, SMALL_MIB * 2048 - RUN, 1)
    far = noise_at(large, FAR, 2)

    q = Qemu(KERNEL, INITRD, cdrom=boot_disc(TEXT_MODE), disk=own, sata=True,
             serial=os.path.join(d, "one.log"), qemu="qemu-system-x86_64",
             devices=["-device", "sdhci-pci,id=reader",
                      "-qtest", "unix:%s,server=on,wait=off"
                      % os.path.join(d, "qtest"),
                      "-drive", "if=none,id=slot,format=raw,file=" + small,
                      "-device", "sd-card,drive=slot"])
    try:
        q.wait_serial("thread64>", timeout=90)
        out = q.wait_serial_line("The SD card is disk", timeout=30)
        check("a card in the reader from the start is found: 64 MB, on "
              "four wires at 50 MHz, by DMA",
              "SD card: QEMU!, SD, %d sectors, 4 wires at 50 MHz, DMA\n"
              % (SMALL_MIB * 2048) in out.replace("\r", ""))
        out = q.to_prompt("disks", "disk 1:")
        n = card_number(out)
        check("it is a disk on the list (disk %d), after the machine's own, "
              "which stays the one in use" % n,
              n == 2 and re.search(r"disk 1: AHCI[^\n]*<- in use", out)
              is not None)
        out = q.to_prompt("devices", "pci ")
        check("the Device Manager has the reader as working, under its "
              "driver", re.search(r"SD card reader - working \(sdhci\)", out)
              is not None)

        out = q.command("fat 1 %d" % n, "cluster", timeout=30, line=True)
        check("the card's FAT32 is mounted", "FAT32" in out
              and "HOLIDAY" in out)
        out = q.command("fatsum /BIG.DAT", ", sum ", timeout=60, line=True)
        check("a file of 2 MB on it reads as the host wrote it",
              "%d B, sum %x" % (len(big), rot_sum(big)) in out)
        got = crc_inside(q, n, SMALL_MIB * 2048 - RUN)
        check("its last %d sectors, asked for at once, are the right ones "
              "(%s)" % (RUN, got), got == near)

        out = q.sudo("fatcopy cacert.pem /certs.pem", "fatcopy:", timeout=60,
                     line=True)
        check("a file goes onto the card", "-> /certs.pem" in out)
        with open(CERTS, "rb") as fh:
            certs = fh.read()
        out = q.to_prompt("disks", "disk 1:")
        m = re.search(r"disk %d: SD card[^\n]*\n\s*written since start: "
                      r"(\d+) sectors in (\d+) writes" % n, out)
        per = int(m.group(1)) / max(int(m.group(2)), 1) if m else 0
        check("in writes of many sectors (%.0f a write)" % per, per >= 8)
        check("and mtools reads it back byte for byte (%d B)" % len(certs),
              fat_get(small, at, "/certs.pem") == certs)

        # --- pulled out while a program reads it ---------------------
        start = len(q.serial())
        before = written_elsewhere(q, "slot")
        # one process reads the card's file, its parent writes the
        # machine's own disk for as long as that lasts: once those
        # writes flow, the reading is under way
        q.type_line("run fspar stick")
        end = time.time() + 60
        busy = 0
        while busy < 100 and time.time() < end:
            time.sleep(0.05)
            busy = written_elsewhere(q, "slot") - before
        q.cmd({"execute": "eject", "arguments": {"device": "slot",
                                                 "force": True}})
        out = wait_new(q, start, "[fspar] stick done", timeout=90)
        m = re.search(r"stick: (\d+) chunks read, (\d+) wrong", out)
        check("pulled out while a program reads it, the program's reads "
              "fail and it ends (%s)" % (m.group(0) if m else "it did not"),
              busy >= 100 and m is not None and int(m.group(2)) > 0
              and 0 < int(m.group(1)) < STICK_PASSES * STICK_CHUNKS)
        out = wait_new(q, start, "SD card was taken out")
        check("the system says the card is out",
              "The SD card was taken out of the reader" in out)
        out = q.to_prompt("disks", "disk 1:")
        check("and the list has it as gone, the numbers unmoved",
              "disk %d: SD card (taken out)" % n in out
              and "disk 1: AHCI" in out)
        out = q.to_prompt("fatls /", "mounted")
        check("nothing of it stays mounted", "nothing is mounted" in out)

        # --- another card, a large one -------------------------------
        start = len(q.serial())
        change(q, "slot", large)
        out = wait_new(q, start, "The SD card is disk")
        check("a card put in while the system runs is found, and is the "
              "same disk %d: 8 GB, SDHC" % n,
              "SD card: QEMU!, SDHC, %d sectors, 4 wires at 50 MHz, DMA"
              % (LARGE_MIB * 2048) in out
              and "The SD card is disk %d" % n in out)
        got = crc_inside(q, n, FAR)
        check("a sector past 4 GB is the right one (%s)" % got, got == far)
        q.command("fat 1 %d" % n, "cluster", timeout=30, line=True)
        out = q.command("fatcat /large.txt", "on the large", line=True)
        check("its file is read", "on the large card" in out)
        q.sudo("fatput /fromus.txt written-by-threados", "fatput:",
               line=True)
        check("and one the system wrote is read by mtools",
              fat_get(large, at2, "/fromus.txt") == b"written-by-threados")

        # --- not a disk to install onto ------------------------------
        first = 64 << 20
        was = sha(large, first)
        out = q.sudo("install text whole %d" % n, "install:", line=True)
        check("the installer does not take a card for a disk",
              "ThreadOS does not start from one" in out
              and "Type ERASE" not in out)
        check("and has written nothing to it", sha(large, first) == was)

        # --- one for another at once, and a write refused ------------
        start = len(q.serial())
        change(q, "slot", small)
        out = wait_new(q, start, "The SD card is disk")
        check("one card changed for another at once is a card taken out and "
              "a card put in", "taken out of the reader" in out
              and "SD, %d sectors" % (SMALL_MIB * 2048) in out)
        q.command("fat 1 %d" % n, "cluster", timeout=30, line=True)
        out = q.command("fatsum /certs.pem", ", sum ", timeout=30, line=True)
        check("what the system wrote to it before is on it",
              "sum %x" % rot_sum(certs) in out)
        check("the card protects its first 2 MB",
              protect_start(q, "reader", os.path.join(d, "qtest")))
        out = q.sudo("fatput /no.txt nothing", "fatput:", line=True)
        check("a write there is refused, the log says why and the caller is "
              "told", "protected against writing there" in out
              and "could not write /no.txt" in out)
        got = crc_inside(q, n, SMALL_MIB * 2048 - RUN)
        check("and the card is read as before (%s)" % got, got == near)
    finally:
        q.close()


def odd_readers(d):
    old = os.path.join(d, "old.img")
    new = os.path.join(d, "new.img")
    made, at = make_mbr_fat_disk(old, mib=SMALL_MIB, fat32=False,
                                 label="OLDCARD")
    data = random.Random(3).randbytes(700_001)
    check("mtools makes the old card",
          made and fat_put(old, at, data, "/data.bin")
          and fat_put(old, at, b"".join(pattern(c) for c in
                                        range(OLD_CHUNKS)), "/BIG.DAT"))
    # A card with nothing on it at all, not even a table: on a disk of
    # the machine's own that is the sign to format it
    with open(new, "wb") as fh:
        fh.truncate(4096 << 20)
    blank = sha(new, 64 << 20)
    was = sha(old)

    q = Qemu(KERNEL, INITRD, cdrom=boot_disc(TEXT_MODE),
             serial=os.path.join(d, "two.log"), qemu="qemu-system-x86_64",
             devices=["-device", "sdhci-pci,id=first,addr=0x10,capareg=%d"
                      % NO_DMA_NO_HS,
                      "-device", "sdhci-pci,id=second,addr=0x11,"
                      "sd-spec-version=3,capareg=%d" % ONLY_3V0,
                      "-drive", "if=none,id=a,format=raw,file=" + old,
                      "-drive", "if=none,id=b,format=raw,file=" + new,
                      "-device", "sd-card,drive=a,spec_version=1,"
                      "bus=pci.0/first/sd-bus",
                      "-device", "sd-card,drive=b,bus=pci.0/second/sd-bus"])
    try:
        q.wait_serial("thread64>", timeout=90)
        out = q.wait_serial_line("The SD card is disk 2", timeout=30)
        check("two readers are two sockets", "SD card reader: 2 sockets"
              in out)
        check("a card older than version 2.00, in a reader without DMA and "
              "high speed: four wires at 25 MHz",
              "SD card: QEMU!, SD, %d sectors, 4 wires at 25 MHz\n"
              % (SMALL_MIB * 2048) in out.replace("\r", ""))
        check("a card in a reader of version 3.00 with 3.0 V only",
              "SD card: QEMU!, SDHC, %d sectors, 4 wires at 50 MHz, DMA\n"
              % (4096 * 2048) in out.replace("\r", ""))
        check("a machine with no disk of its own takes neither for one: "
              "nothing was written to them",
              "Disk: no controller answered" in out
              and sha(new, 64 << 20) == blank and sha(old) == was)

        q.command("fat 1 1", "cluster", timeout=30, line=True)
        out = q.command("fatsum /data.bin", ", sum ", timeout=60, line=True)
        check("a file comes through the reader's window as the host wrote "
              "it", "%d B, sum %x" % (len(data), rot_sum(data)) in out)
        near = noise_at(old, SMALL_MIB * 2048 - RUN, 4)
        got = crc_inside(q, 1, SMALL_MIB * 2048 - RUN)
        check("and %d sectors asked for at once (%s)" % (RUN, got),
              got == near)
        out = q.sudo("fatcopy cacert.pem /certs.pem", "fatcopy:", timeout=60,
                     line=True)
        with open(CERTS, "rb") as fh:
            certs = fh.read()
        check("a file written through it is read by mtools byte for byte",
              "-> /certs.pem" in out
              and fat_get(old, at, "/certs.pem") == certs)

        out = q.command("runw fspar stick", "stick done", timeout=60)
        m = re.search(r"stick: (\d+) chunks read, (\d+) wrong", out)
        check("a program finds the card's volume on a machine without a "
              "disk, and reads it right (%s)"
              % (m.group(0) if m else out[-200:]),
              m is not None and m.group(2) == "0"
              and int(m.group(1)) == STICK_PASSES * OLD_CHUNKS)

        # Looking at a disk points the machine at it and back - to none
        # at all here, which used to leave the last one looked at in use
        out = q.to_prompt("disks", "disk 1:")
        check("both are on the list, and neither is in use after somebody "
              "looked at them",
              len(re.findall(r"disk \d: SD card, ", out)) == 2
              and "<- in use" not in q.to_prompt("disks", "disk 1:"))
    finally:
        q.close()


def main():
    print("--- SD cards ---")
    reason = no64()
    if reason:
        print("SKIPPED: " + reason)
        return summary()
    if not mtools_ok():
        print("SKIPPED: no mtools - nobody to make the cards")
        return summary()
    with tempfile.TemporaryDirectory() as d:
        main_reader(d)
    with tempfile.TemporaryDirectory() as d:
        odd_readers(d)
    return summary()


if __name__ == "__main__":
    sys.exit(main())
