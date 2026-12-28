#!/usr/bin/env python3
"""ThreadOS smoke test: NTFS, the disks of Windows, which are only read.

kernel/rust/ntfs.rs reads it, and kernel/media.c makes such a volume a
folder under /media like one with FAT - on a stick, and on a disk inside
the machine too, the system's own among them: that is where Windows is,
of somebody who has both. The volumes are filled through the library of
ntfs-3g (scripts/ntfsimg.py), and what the system reads is compared with
what was put there. (scripts/fuzz_parsers.py does the same to the driver
alone, on volumes of every shape and on damaged ones.)

  In text mode, a laptop with Windows and ThreadOS on one disk, a second
  disk from an older computer, with the old kind of partition table, and
  a stick. Every file on them reads as what it is: compressed, full of
  holes, in hundreds of pieces, with two names, in a folder of hundreds.
  What starts Windows and what repairs it are not shown, and a volume
  BitLocker encrypted is named. mediatst then tries every way there is
  to change something and is refused with the error that says why, and
  afterwards not one byte of any of the three is another.

  In Files, in Weave: Windows is among the places, a photo from it is
  copied into Pictures, and everything that would change it is refused
  in words before it is begun.

Run on its own or through scripts/run_tests.py.
"""

import calendar
import hashlib
import os
import random
import re
import struct
import subprocess
import sys
import tempfile
import time
import zlib

sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from ptest import *          # noqa: F401,F403
from ptest import (check, summary, no64, boot_disc, make_gpt_disk, fat_format,
                   fat_put, TEXT_MODE)
import ntfsimg
import t_filesmedia as files_test
from t_exfat import listing
from t_media import tst, wait_new

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(
    os.path.abspath(__file__))))
OURS_TYPE = b"THREADOS-TFS4\x00\x00\x01"
ESP_AT, WINDOWS_AT = 2048, 2048 + 100 * 2048
WINDOWS_MIB = 200
OURS_AT = WINDOWS_AT + WINDOWS_MIB * 2048
WHEN = (2026, 7, 14, 12, 30, 44)
PHOTO = random.Random(1).randbytes(3_000_001)
# What libc/tests/mediatst asks of a volume that is only read
with open(os.path.join(ROOT, "libc", "tests", "mediatst.c")) as fh:
    part = fh.read().split("static void sealed(")[1].split("\nstatic ")[0]
    SEALED = len(re.findall(r"\b(?:CHECK|ROFS)\(", part))


def place(disk, at, volume):
    """A volume, where its partition begins"""
    with open(volume, "rb") as src, open(disk, "r+b") as dst:
        dst.seek(at * 512)
        while True:
            b = src.read(1 << 20)
            if not b:
                break
            if any(b):
                dst.write(b)
            else:
                dst.seek(len(b), 1)


def windows(work, mib, start, cluster=4096, label=None, extra=()):
    """The disk Windows is on, as far as this needs one: a volume with no
    name, and 'extra' in it. Its path, and what is on it"""
    path = os.path.join(work, "windows.vol")
    ntfsimg.make(path, mib, cluster, label, start=start)
    v = ntfsimg.Volume(path)
    want = ntfsimg.fill(v, random.Random(mib), cluster, 0.3)
    v.mkdir("/Windows")
    v.mkdir("/Users/daniu")
    want["/Windows"] = want["/Users/daniu"] = None
    for name, data in extra:
        v.add(name, data)
        want[name] = data
    v.close()
    return path, want


def small(work, start, files, label=None):
    path = os.path.join(work, "small.vol")
    ntfsimg.make(path, 16, 4096, label, start=start)
    v = ntfsimg.Volume(path)
    for name, data in files.items():
        v.add(name, data)
    v.close()
    return path


def laptop(work):
    """Windows and ThreadOS on one disk: the disk, and what is on
    Windows's part of it"""
    disk = os.path.join(work, "laptop.img")
    make_gpt_disk(disk, third_type=OURS_TYPE, third_name="ThreadOS")
    volume, want = windows(work, WINDOWS_MIB, WINDOWS_AT)
    place(disk, WINDOWS_AT, volume)
    fat_format(disk, ESP_AT, 100 * 2048, fat32=True, label="LAPTOPESP")
    fat_put(disk, ESP_AT, b"loader", "/hidden.txt")
    tree = os.path.join(work, "tree")
    os.makedirs(os.path.join(tree, "home", "admin"))
    os.chmod(os.path.join(tree, "home", "admin"), 0o777)
    subprocess.run(["mke2fs", "-q", "-F", "-t", "ext2", "-b", "4096", "-L",
                    "ThreadOS", "-E", "offset=%d" % (OURS_AT * 512), "-d",
                    tree, disk, "96M"], check=True)
    return disk, want


def older(work):
    """A disk out of an older computer, with four partitions: what starts
    Windows, one that is encrypted, one with somebody's files, and what
    repairs Windows"""
    disk = os.path.join(work, "older.img")
    starts = [2048 + i * 20 * 2048 for i in range(4)]
    table = bytearray(512)
    for i, kind in enumerate((0x07, 0x07, 0x07, 0x27)):
        struct.pack_into("<B3xB3xII", table, 446 + 16 * i, 0x80 * (i == 0),
                         kind, starts[i], 16 * 2048)
    table[510:] = b"\x55\xAA"
    with open(disk, "wb") as f:
        f.truncate(84 << 20)
        f.write(table)
        f.seek(starts[1] * 512)
        f.write(b"\xEB\x58\x90-FVE-FS-" + bytes(499) + b"\x55\xAA")
    place(disk, starts[0], small(work, starts[0], {"/bootmgr": b"MZ"},
                                 "System Reserved"))
    mine = {"/praca magisterska.doc": random.Random(8).randbytes(70_000)}
    place(disk, starts[2], small(work, starts[2], mine, "Dane"))
    place(disk, starts[3], small(work, starts[3], {"/Winre.wim": b"MSWIM"},
                                 "WinRE"))
    return disk, mine


def stick_of(work):
    path = os.path.join(work, "stick.img")
    ntfsimg.make(path, 64, 512, "Kopia zapasowa \u0141")
    v = ntfsimg.Volume(path)
    want = ntfsimg.fill(v, random.Random(64), 512, 0.3)
    v.close()
    return path, want


def digest(path, at=0, sectors=None):
    h = hashlib.sha256()
    left = (sectors or 1 << 40) * 512
    with open(path, "rb") as f:
        f.seek(at * 512)
        while left:
            b = f.read(min(left, 1 << 20))
            if not b:
                break
            h.update(b)
            left -= len(b)
    return h.hexdigest()


def expected(top, want):
    """As t_exfat's listing has it. A name too long for a path is looked
    for by its end"""
    t = calendar.timegm(WHEN)
    out = {top: None}
    for name, b in want.items():
        out[top + name] = b if b is None else \
            (0, 0, t) if isinstance(b, int) else (len(b), zlib.crc32(b), t)
    return out


def differs(got, want):
    """The paths that are not on both sides alike"""
    cats = [p for p in want if "\u732b" in p]
    got = dict(got)
    for p in cats:
        for g in [g for g in got if "\u732b" in g and
                  g.startswith(p[:p.index("\u732b")]) and
                  re.search(r"~[0-9A-F]{4}\.jpeg$", g)]:
            got[p] = got.pop(g)
    return sorted(p for p in set(got) | set(want)
                  if got.get(p, 0) != want.get(p, 0))


def in_text(work):
    disk, on_windows = laptop(work)
    old, mine = older(work)
    stick, on_stick = stick_of(work)
    before = (digest(disk, WINDOWS_AT, WINDOWS_MIB * 2048), digest(old),
              digest(stick))
    q = Qemu(KERNEL, INITRD, cdrom=boot_disc(TEXT_MODE), disk=disk, sata=True,
             disk2=old, serial=os.path.join(work, "one.log"),
             qemu="qemu-system-x86_64", ram_mib=512,
             devices=["-device", "qemu-xhci,id=usb",
                      "-drive", "if=none,id=key,format=raw,file=" + stick,
                      "-device", "usb-storage,bus=usb.0,drive=key,id=stick"])
    try:
        q.wait_serial("thread64>", timeout=90)
        q.wait_serial_line("USB disk: ", timeout=30)
        out = tst(q, "list /media", timeout=300)
        got = listing(out)
        tops = sorted(p for p in got if p.count("/") == 2)
        named = ["/media/Dane", "/media/Kopia zapasowa \u0141",
                 "/media/Windows"]
        check("Windows, the older disk's files and the stick are under "
              "/media, and nothing of what starts or repairs Windows (%s)"
              % ", ".join(tops), tops == named)
        for top, want, what in (
                (named[2], on_windows, "Windows, on the system's own disk"),
                (named[0], mine, "the older disk"),
                (named[1], on_stick, "the stick")):
            want = expected(top, want)
            here = {p: v for p, v in got.items()
                    if p == top or p.startswith(top + "/")}
            bad = differs(here, want)
            check("%s: every name, size, time and byte of %d files and "
                  "folders (%s)" % (what, len(want), [
                      (p, here.get(p), want.get(p)) for p in bad[:3]]
                      or "all alike"), not bad and len(here) == len(want))
        # (the two on each volume whose contents are not in them)
        short = re.findall(r"\[media\] FAIL: (\d+) bytes read of (\d+)", out)
        check("the files Windows compacted, or left in a cloud, have their "
              "length and give no wrong bytes for it (%s)" % short,
              short == [("0", "70000")] * 4)
        said = q.serial()
        check("the system says what it found, and that it only reads it",
              re.search(r"NTFS, 199 MB, is /media/Windows, to be read only",
                        said) is not None and
              re.search(r"NTFS, 6\d MB, is /media/Kopia zapasowa",
                        said.encode("latin-1", "replace").decode(
                            errors="replace")) is not None)
        check("and names the one that is encrypted",
              "BitLocker, which cannot be read here" in said)

        out = tst(q, "sealed /media/Windows /home/admin")
        bad = [l.strip() for l in out.splitlines() if "[media] FAIL" in l]
        for l in bad:
            check(l, False)
        check("every way to change something is refused, and the answer says "
              "why (%d of %d)" % (out.count("[media] ok:"), SEALED),
              out.count("[media] ok:") == SEALED and
              "sealed done, 0 failed" in out)

        begun = len(q.serial())
        q.cmd({"execute": "device_del", "arguments": {"id": "stick"}})
        # (said by whoever looks for it next: nobody does, in text mode)
        wait_new(q, begun, "was pulled out")
        tst(q, "list /media/Dane")
        out = q.serial()[begun:]
        check("the stick pulled out: its folder goes, and nothing waited to "
              "be written", "is gone" in out and
              "before everything was written" not in out)
        got = listing(tst(q, "list /media/Dane"))
        check("the others are still there", not differs(
            got, {p: v for p, v in expected(named[0], mine).items()
                  if p != named[0]}))
        check("no lock was taken twice, and nothing stopped",
              "already holds" not in q.serial() and "PANIC" not in q.serial()
              and "broke its own rules" not in q.serial())
    finally:
        q.close()
    after = (digest(disk, WINDOWS_AT, WINDOWS_MIB * 2048), digest(old),
             digest(stick))
    check("not one byte of the three is another (%s)" % [
        a == b for a, b in zip(before, after)], before == after)


# --- in Files -------------------------------------------------------------

def in_weave(work):
    old = os.path.join(work, "disk.img")
    with open(old, "wb") as f:
        f.truncate(202 << 20)
        table = bytearray(512)
        struct.pack_into("<B3xB3xII", table, 446, 0, 7, 2048, 200 * 2048)
        table[510:] = b"\x55\xAA"
        f.write(table)
    path = os.path.join(work, "windows.vol")
    ntfsimg.make(path, 200, 4096, start=2048)
    v = ntfsimg.Volume(path)
    for name in ("/Windows", "/Photos"):
        v.mkdir(name)
    v.add("/Photos/lake.jpg", PHOTO, when=WHEN)
    v.close()
    place(old, 2048, path)
    r = subprocess.run(["ntfsinfo", "-m", "-f", path], capture_output=True,
                       text=True, env=ntfsimg.ENV).stdout
    free = int(re.search(r"Free Clusters: (\d+)", r).group(1)) * 4096
    whole = int(re.search(r"Volume Size in Clusters: (\d+)", r).group(1)) \
        * 4096
    before = digest(old)
    own = files_test.make_home(work, 128)
    q = Qemu(KERNEL, INITRD, own, sata=True, ram_mib=1024, disk2=old,
             edid=(files_test.SW, files_test.SH),
             serial=os.path.join(work, "weave.log"))
    try:
        weave_day(q, whole - free, whole)
    finally:
        q.close()
    e = files_test.Ext2Image(own)
    got = e.read(files_test.HOME + "/Pictures/lake.jpg")
    st = e.stat(files_test.HOME + "/Pictures/lake.jpg") or {}
    e.close()
    check("the photo in Pictures is Windows's, byte for byte and with its "
          "day (%d of %d)" % (len(got or b""), len(PHOTO)),
          got == PHOTO and st.get("mtime") == calendar.timegm(WHEN))
    check("and nothing on Windows's disk is another", digest(old) == before)


def weave_day(q, used, whole):
    until, HOME = files_test.until, files_test.HOME
    check("the desktop came up", q.wait_desktop())
    q.click_desktop()
    check("'layout weave'", "saved" in q.sudo("set layout weave", "saved"))
    check("'theme light'", "saved" in q.sudo("set theme light", "saved"))
    until(q.serial, lambda s: "the Weave style" in s, 10)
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

    have = until(w.places, lambda p: "Windows" in p)
    check("the disk of Windows is among the places (%s)" % ", ".join(have),
          "Windows" in have and not have["Windows"][1])
    out = w.place("Windows", "[files] here /media/Windows")
    check("a click on it opens it",
          "[files] here /media/Windows: 2 items" in out)

    def mib(foot):
        m = re.search(r"([\d.]+) MiB used of ([\d.]+) MiB", foot)
        return m and (float(m.group(1)), float(m.group(2)))
    foot = until(w.foot, mib)
    got = mib(foot) or (0, 0)
    check("along the foot, how full it is as ntfsinfo counts it (%r, "
          "%.1f of %.1f)" % (foot, used / 2**20, whole / 2**20),
          abs(got[0] - used / 2**20) < 0.11 and
          abs(got[1] - whole / 2**20) < 0.11)

    why = "this disk can only be read"

    def refused(what, act):
        begun = len(q.serial())
        act()
        foot = until(lambda: w.foot(right=True), lambda s: why in s, 8)
        check("%s: refused in words, nothing asked (%r)" % (what, foot),
              foot == why and "[files] here" not in q.serial()[begun:])
        # (what was said goes with the next folder that is shown)
        w.place("Pictures", "[files] here " + HOME + "/Pictures")
        w.place("Windows", "[files] here /media/Windows")
        foot = until(lambda: w.foot(right=True), lambda s: not s, 8)
        check("  and that line goes away", not foot)

    def right_button():
        q.mouse_goto(w.ox + files_test.d("WV_SIDE_W") + 200,
                     w.oy + files_test.d("WV_TB_H") + 330)
        q.mouse_right_click()
    refused("the right button, over no file", right_button)

    out = w.open(0, "[files] here /media/Windows/Photos:")
    check("the folder with a photo in it", "Photos: 1 items" in out)

    def keys(what, combination):
        """A shortcut refused: said along the foot, and nothing done"""
        begun = len(q.serial())
        w.click(*w.cell(0))
        until(lambda: w.foot(right=True), lambda s: not s, 8)
        q.sendkey(combination)
        foot = until(lambda: w.foot(right=True), lambda s: why in s, 8)
        said = [l for l in re.findall(r"\[files\] (.*?)\s*$",
                                      q.serial()[begun:], re.M)
                if not l.startswith("chose ")]      # (the click itself)
        check("%s: refused in words, nothing done (%r, %s)"
              % (what, foot, said), foot == why and said == [why])
    seen = len(q.serial())
    keys("Ctrl+X on the photo", "ctrl-x")
    # The menu over it: Open and Copy, the second of two
    out = w.on(0, 1, "[files] copied")
    check("the menu over it has Open and Copy, and nothing that would "
          "change it", "[files] copied - now Paste" in out)
    keys("Ctrl+V beside it, with the photo picked up", "ctrl-v")
    out = w.place("Pictures", "[files] here " + HOME + "/Pictures")
    out = w.paste("[files] copied here")
    check("pasted into Pictures", "[files] copied here" in out)
    check("no lock was taken twice, and nothing stopped",
          "already holds" not in q.serial() and "PANIC" not in q.serial() and
          len(q.serial()) > seen)


def main():
    print("--- NTFS, the disks of Windows ---")
    reason = no64()
    if reason:
        print("SKIPPED: " + reason)
        return summary()
    if not ntfsimg.tools():
        check("ntfs-3g and sleuthkit are here", False)
        return summary()
    for part in (in_text, in_weave):
        if len(sys.argv) > 3 and part.__name__ != sys.argv[3]:
            continue
        with tempfile.TemporaryDirectory() as work:
            part(work)
    return summary()


if __name__ == "__main__":
    sys.exit(main())
