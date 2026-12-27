#!/usr/bin/env python3
"""ThreadOS smoke test: a start from the installer's stick writes nothing.

The installer's first screen says it runs from the stick and that
nothing has been written to this computer. A start to install (the
word 'install' that the stick's loader and the disc's menu give the
kernel) used to mount the computer's disk all the same. It began or
picked up a move from TFS3, formatted an empty disk and made a swap
file there. A laptop switched off during such a move started the move
again at every start from the stick, where the installer should have
come up. Checked from outside, with QEMU's own count of the write
commands the disk is given (query-blockstats) and the image's bytes
before and after:

  a disk where a move from TFS3 was cut short (the copy of TFS3 and the
  note on the EFI partition, the partition's start overwritten): the
  installer comes up on the whole screen and the log says the disk was
  not mounted; 'Try' leaves the installer for the desktop. Through all
  of it the disk is given no write command, and the image is the same
  bytes. The next start that is not to install finishes the move from
  the copy, and the file is there
  an empty disk: no write command, still zeros. The next start that is
  not to install formats it, and a start to install after that leaves
  the TFS4 on it the same bytes

Run on its own or through scripts/run_tests.py.
"""

import hashlib
import os
import shutil
import sys
import tempfile
import time

sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
from ptest import *          # noqa: F401,F403
from ptest import (check, summary, no64, make_gpt_disk, mtools_ok,
                   fat_format, fat_put, fat_mkdirs, fat_dir, make_iso64,
                   Ext2Image, e2fsprogs_missing)
# A TFS3 written by the system, and where it lies
from t_tfs3big import make_tfs3, p3, NOTE_TEXT, ESP_MIB, ESP_START, \
    TFS3_TYPE
# The installer's first screen as t_ginstal reads it
from t_ginstal import (installer_up, read_start, choice_rect, click,
                       is_installer)

MIB = 400
PROMPT = "thread64"
LEFT = "FS: started to install - the disk is not mounted"
EMPTY_MIB = 128

# The kernel copies a TFS3 into memory, 32 MB in one piece, before it
# moves it to TFS4, and leaves the disk alone when it cannot. The initrd
# has grown to 87 MB, so QEMU's usual 128 MB no longer hold both.
RAM_MIB = 256


def digest(path):
    h = hashlib.sha256()
    with open(path, "rb") as fh:
        for chunk in iter(lambda: fh.read(1 << 20), b""):
            h.update(chunk)
    return h.hexdigest()


def wrote(q):
    """QEMU's count of the write commands the disk was given"""
    for dev in q.cmd({"execute": "query-blockstats"}).get("return", []):
        if dev.get("device") == "sata0":
            return dev["stats"]["wr_operations"]
    return None


def cut_short(work, copy):
    """The state a move from TFS3 cut short leaves: the copy and the
    note on the EFI partition, the partition's start overwritten by the
    format that was under way"""
    disk = os.path.join(work, "cut.img")
    base, sectors = p3(MIB)
    make_gpt_disk(disk, MIB, ESP_MIB, third_type=TFS3_TYPE)
    note = "%d %d %d %d\n" % (base, sectors, 3, len(copy))
    ok = fat_format(disk, ESP_START, ESP_MIB * 2048, fat32=True,
                    label="ESP") and \
        fat_mkdirs(disk, ESP_START, ["/EFI", "/EFI/ThreadOS"]) and \
        fat_put(disk, ESP_START, copy, "/EFI/ThreadOS/tfs3-backup.img") and \
        fat_put(disk, ESP_START, note.encode(), "/EFI/ThreadOS/tfs3-moving")
    with open(disk, "r+b") as fh:
        fh.seek(base * 512)
        fh.write(b"\xA5" * (4 << 20))
    check("a move cut short: the copy and the note on the EFI partition, "
          "the partition's first 4 MiB overwritten", ok)
    return disk


def tail(serial, n=12):
    print("      the serial port's last lines:\n" + "\n".join(
        "      | " + l for l in serial.splitlines()[-n:]))


def to_install(iso, disk, log, what, try_it=False):
    """A start from the installer's disc with 'disk' as the computer's:
    the installer on the screen, then - with try_it - the desktop it
    offers instead. Returns QEMU's count of write commands to the disk
    when it is over, and whether the log said the disk was left alone."""
    q = Qemu(KERNEL, INITRD, cdrom=iso, disk=disk, sata=True, serial=log)
    ops = None
    try:
        serial = q.wait_serial("The installer is starting", timeout=180)
        left = LEFT in serial
        check("%s: the installer starts, and the log says the disk is not "
              "mounted" % what, left)
        if not left:
            tail(serial)
        name, ver, ground, aurora, n = installer_up(q, 90)
        check("%s: the installer is on the whole screen ('%s', its ground "
              "%d/%d along the edges)" % (what, name, ground, n),
              name == "ThreadOS" and ground == n)
        if try_it:
            text = read_start(q)
            check("it says so: %r" % text.splitlines()[:1],
                  "nothing has been written to this computer" in text)
            check("and offers to try it", "Try it" in text)
            seen = len(q.serial())
            w, h, _ = q.screen_raw()
            x, y, cw, ch = choice_rect("try", (w, h))
            click(q, x + cw // 2, y + ch // 2)
            q.wait_after(seen, "out of the kiosk", 30, True)
            check("'Try' leaves the installer for the desktop: a guest's, "
                  "with no system disk to sign in to",
                  "out of the kiosk: a guest's session" in q.serial()[seen:])
            deadline = time.time() + 30
            while time.time() < deadline and is_installer(q):
                time.sleep(0.5)
            check("and the installer is gone from the screen",
                  not is_installer(q))
        # Whatever the start would still do of its own accord - the
        # file system's flusher writes back within seconds - is given
        # the time to show: the count is read until a write turns up
        q.wait_serial("The 64-bit system is ready", timeout=60)
        deadline = time.time() + 10
        ops = wrote(q)
        while ops == 0 and time.time() < deadline:
            time.sleep(1)
            ops = wrote(q)
    finally:
        q.close()
    return ops


def normal_start(disk, log, until):
    """A start that is not to install: its shell, once 'until' has been
    said or the shell's prompt is up"""
    q = Qemu(KERNEL, INITRD, disk, append=TEXT_MODE, serial=log, sata=True,
             ram_mib=RAM_MIB)
    try:
        said = q.wait_serial(PROMPT, timeout=180)
        deadline = time.time() + 120
        while until not in said and time.time() < deadline:
            time.sleep(1)
            said = q.serial()
    finally:
        q.close()
    return said


def main():
    print("--- a start from the installer's stick writes nothing ---")
    reason = no64()
    if reason:
        print("SKIPPED: " + reason)
        return summary()
    missing = e2fsprogs_missing()
    if missing or not mtools_ok():
        check("%s is installed - the test needs it"
              % (missing or "mtools"), False)
        return summary()
    work = tempfile.mkdtemp(prefix="handsoff-")
    try:
        iso = os.path.join(work, "install.iso")
        check("a disc that starts the installer ('install' on the kernel's "
              "line, as the stick's loader and the disc's menu give it)",
              make_iso64(os.path.join(work, "iso"), iso, graphics=True,
                         cmdline="install"))

        # --- a move from TFS3 cut short
        copy = make_tfs3(work)
        disk = cut_short(work, copy)
        before = digest(disk)
        ops = to_install(iso, disk, os.path.join(work, "a.log"),
                         "a move cut short", try_it=True)
        check("the disk was given no write command (%s)" % ops, ops == 0)
        check("and it is the same bytes: the note and the copy are where "
              "they were", digest(disk) == before)

        said = normal_start(disk, os.path.join(work, "b.log"),
                            "moved over from TFS3")
        check("the next start that is not to install finishes the move "
              "from the copy",
              "a move from TFS3 was cut short - finishing it from the copy"
              in said and "moved over from TFS3" in said)
        base, sectors = p3(MIB)
        img = Ext2Image(disk, base, sectors)
        got = img.read("/note.txt")
        img.close()
        check("and the file the copy held is on the new TFS4 (%r)" % got,
              got is not None and NOTE_TEXT.encode() in got)
        check("the note is gone", "tfs3-moving" not in fat_dir(disk,
                                                               ESP_START))

        # --- an empty disk, then the TFS4 a start not to install makes
        empty = os.path.join(work, "empty.img")
        with open(empty, "wb") as fh:
            fh.truncate(EMPTY_MIB << 20)
        ops = to_install(iso, empty, os.path.join(work, "c.log"),
                         "an empty disk")
        zeros = True
        with open(empty, "rb") as fh:
            for chunk in iter(lambda: fh.read(1 << 20), b""):
                if chunk.count(0) != len(chunk):
                    zeros = False
                    break
        check("the empty disk was given no write command (%s) and is "
              "still zeros" % ops, ops == 0 and zeros)

        said = normal_start(empty, os.path.join(work, "d.log"),
                            "Page swapping:")
        check("a start that is not to install formats it",
              "an empty disk formatted" in said)
        before = digest(empty)
        ops = to_install(iso, empty, os.path.join(work, "e.log"),
                         "a disk with TFS4")
        check("the TFS4 disk was given no write command (%s)" % ops,
              ops == 0)
        check("and it is the same bytes", digest(empty) == before)
    finally:
        shutil.rmtree(work, ignore_errors=True)
    return summary()


if __name__ == "__main__":
    sys.exit(main())
