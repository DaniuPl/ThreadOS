#!/usr/bin/env python3
"""ThreadOS smoke test: a move from TFS3 on a laptop's large partition.

The move from TFS3 (kernel/tfs3to4.c) formats the partition TFS3 was
on. A laptop's partition is hundreds of gigabytes and its inode tables
a 64th of that; they were written one 4 KiB block a command, and a
laptop stood on the loading screen, its bar half full, for long enough
to be switched off - after which the next start found the move cut
short and began the format again. Here the partition is 12 GiB on an
AHCI disk QEMU holds to 3 MB/s until the format is done, in the state
a start cut short leaves (the copy of TFS3 and the note on the EFI
partition), with garbage where every group's inode table goes:

  the start finishes the move, and the file the copy holds is there,
  as debugfs reads it; e2fsck -fn finds nothing to fix - the inode
  tables were zeroed whole, over the garbage
  the disk was asked to write in few commands: QEMU's own count
  (query-blockstats) when the format is done is a small part of the
  inode tables' blocks, where one block a command is all of them; and
  the format's own commands, counted from its first line on the serial
  port to its last, are one a run for each group's bitmaps and inode
  table together, as the kernel's FORMAT_ZERO_RUN cuts them - the
  bitmaps written apart, two commands and a seek a group, held a
  laptop at 99% for minutes after the tables were done
  the format took longer than the stalled-start report waits
  (SPLASH_STALL_S), and no report came: the loading screen said what
  it was doing instead, 'Moving this disk to TFS4 - N%' under the bar,
  read off the screen with N going up

Run on its own or through scripts/run_tests.py.
"""

import os
import re
import shutil
import sys
import tempfile
import time

sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
from ptest import *          # noqa: F401,F403
from ptest import (check, summary, no64, make_gpt_disk, mtools_ok,
                   fat_format, fat_put, fat_mkdirs, TfsImage, Ext2Image,
                   e2fsprogs_missing, _kernel_define)

PROMPT = "thread64"
SPLASH = "kernel/bootsplash.c"
STALL_S = _kernel_define(SPLASH, "SPLASH_STALL_S")
BAR_W = _kernel_define(SPLASH, "SPLASH_BAR_W")
BAR_DY = _kernel_define(SPLASH, "SPLASH_BAR_DY")
TEXT_DY = _kernel_define(SPLASH, "SPLASH_TEXT_DY")
GREY = _kernel_define(SPLASH, "SPLASH_TEXT_GREY")
REPORT = "[boot] Nothing has moved"
SAYS = re.compile(r"Moving this disk to TFS4 - (\d+)%")
RUN = _kernel_define("kernel/tfs4.c", "FORMAT_ZERO_RUN")

ESP_MIB = 100
ESP_START = 2048
SMALL_MIB = 400
BIG_MIB = 12288
TFS3_TYPE = b"THREADOS-TFS3\0\0\x01"            # kernel/gpt.c before TFS4
NOTE_TEXT = "kept-on-the-big-partition"

# The kernel copies a TFS3 into memory, 32 MB in one piece, before it
# moves it to TFS4, and leaves the disk alone when it cannot. The initrd
# has grown to 87 MB, so QEMU's usual 128 MB no longer hold both.
RAM_MIB = 256


def p3(mib):
    """Where make_gpt_disk puts the third partition, and its length"""
    start = 2048 + ESP_MIB * 2048 + 409600
    return start, mib * 2048 - 34 - start + 1


def inode_table_blocks(sectors):
    """The blocks tfs4_format gives inode tables, worked out as it does
    (4 KiB blocks, 32768 to a group, an inode of 256 B per 16 KiB)"""
    blocks = sectors // 8
    groups = (blocks + 32767) // 32768
    ipg = (blocks * 4096 // 16384 + groups - 1) // groups
    ipg = max(32, (ipg + 15) & ~15)
    return groups, groups * ipg * 256 // 4096


def has_backup(g):
    """The groups that keep a copy of the superblock (sparse_super)"""
    if g <= 1:
        return True
    for p in (3, 5, 7):
        x = g
        while x % p == 0:
            x //= p
        if x == 1:
            return True
    return False


def format_commands(sectors, apart):
    """The write commands tfs4_format gives the disk: a run of up to
    FORMAT_ZERO_RUN blocks at a time over each group's bitmaps and
    inode table, which lie one after another (or, apart, the tables in
    runs and the two bitmaps a command each, as before), then the root
    and lost+found, their inodes, and the superblock with the group
    descriptors in each group that keeps a copy"""
    groups, tables = inode_table_blocks(sectors)
    itb = tables // groups
    gdtb = (groups * 32 + 4095) // 4096
    run = RUN
    if apart:
        per = (itb + run - 1) // run + 2
    else:
        per = (itb + 2 + run - 1) // run
    copies = sum(1 for i in range(groups) if has_backup(i))
    return groups * per + 3 + copies * (1 + gdtb)


def make_tfs3(work):
    """TFS3, written by the system itself on a small disk, with a file;
    its bytes are what a move keeps on the EFI partition"""
    disk = os.path.join(work, "small.img")
    log = os.path.join(work, "small.log")
    make_gpt_disk(disk, SMALL_MIB, ESP_MIB, third_type=TFS3_TYPE)
    q = Qemu(KERNEL, INITRD, disk, append=TEXT_MODE, serial=log,
             ram_mib=RAM_MIB)
    try:
        q.wait_serial(PROMPT, timeout=120)
        q.command("sudo format3 3", "password:", timeout=20)
        q.command("thread", "Type YES", timeout=20)
        out = q.command("YES", PROMPT, timeout=120)
        q.command("write note.txt " + NOTE_TEXT, PROMPT)
    finally:
        q.close()
    check("the system writes TFS3 and a file into it",
          "this partition is a ThreadOS TFS3 now" in out)
    img = TfsImage(disk, p3(SMALL_MIB)[0])
    got = img.read("/note.txt")
    check("TfsImage reads the file back (%r)" % got,
          got is not None and NOTE_TEXT.encode() in got)
    return img.data[:img.nblocks * 1024]


def cut_short_big(work, copy):
    """An 8 GiB partition in the state a move cut short leaves it, with
    garbage over every group's bitmaps and inode table"""
    disk = os.path.join(work, "big.img")
    base, sectors = p3(BIG_MIB)
    make_gpt_disk(disk, BIG_MIB, ESP_MIB, third_type=TFS3_TYPE)
    note = "%d %d %d %d\n" % (base, sectors, 3, len(copy))
    ok = fat_format(disk, ESP_START, ESP_MIB * 2048, fat32=True,
                    label="ESP") and \
        fat_mkdirs(disk, ESP_START, ["/EFI", "/EFI/ThreadOS"]) and \
        fat_put(disk, ESP_START, copy, "/EFI/ThreadOS/tfs3-backup.img") and \
        fat_put(disk, ESP_START, note.encode(), "/EFI/ThreadOS/tfs3-moving")
    groups, _ = inode_table_blocks(sectors)
    junk = b"\xA5" * (3 << 20)
    with open(disk, "r+b") as fh:
        for g in range(groups):
            at = base * 512 + g * (128 << 20)
            if at + len(junk) <= (base + sectors) * 512:
                fh.seek(at)
                fh.write(junk)
    check("a move cut short on a 12 GiB partition: the copy and the note "
          "on the EFI partition, garbage where the %d groups' inode tables "
          "go" % groups, ok)
    return disk


def wrote(q):
    """QEMU's count of the write commands the disk was given"""
    for dev in q.cmd({"execute": "query-blockstats"}).get("return", []):
        if dev.get("device") == "big":
            return dev["stats"]["wr_operations"]
    return None


def main():
    print("--- a move from TFS3 on a laptop-sized partition ---")
    reason = no64()
    if reason:
        print("SKIPPED: " + reason)
        return summary()
    missing = e2fsprogs_missing()
    if missing or not mtools_ok():
        check("%s is installed - the test needs it"
              % (missing or "mtools"), False)
        return summary()
    work = tempfile.mkdtemp(prefix="tfs3big-")
    try:
        copy = make_tfs3(work)
        disk = cut_short_big(work, copy)
        base, sectors = p3(BIG_MIB)
        groups, tables = inode_table_blocks(sectors)
        log = os.path.join(work, "big.log")
        # Bytes held back, and writes to ten a second: the copy is read
        # from the EFI partition first, a cluster of its FAT a command,
        # and the count of the format's commands is read at its last
        # line on the serial port, before the move's own writes are many
        held = "throttling.bps-total=3000000,throttling.iops-write=10"
        q = Qemu(KERNEL, INITRD, serial=log, ram_mib=RAM_MIB, devices=[
            "-device", "ich9-ahci,id=ahci",
            "-drive", "id=big,file=%s,if=none,format=raw,%s" % (disk, held),
            "-device", "ide-hd,drive=big,bus=ahci.0,id=bigdisk"])
        try:
            said, ops, ops_before = [], None, None
            t_format = t_formatted = None
            end = time.time() + 900
            look = 0
            serial = ""
            while time.time() < end:
                serial = q.serial()
                now = time.time()
                if t_format is None and "formatting where TFS3 was" in serial:
                    t_format = now
                    ops_before = wrote(q)
                if t_formatted is None and "TFS4: formatted" in serial:
                    t_formatted = now
                    ops = wrote(q)
                    # what comes after the format is not under test
                    q.cmd({"execute": "block_set_io_throttle", "arguments": {
                        "id": "bigdisk", "bps": 0, "bps_rd": 0, "bps_wr": 0,
                        "iops": 0, "iops_rd": 0, "iops_wr": 0}})
                if "moved over from TFS3" in serial or \
                        "could not be formatted" in serial or \
                        REPORT in serial:
                    break
                if t_format is not None and t_formatted is None and \
                        now >= look:
                    look = now + 2
                    w, h, at = q.screen_raw()
                    bar_w = min(w - 64, BAR_W)
                    text = q.read_ui((w - bar_w) // 2,
                                     h // 2 + BAR_DY + TEXT_DY, width=320,
                                     fg=(GREY, GREY, GREY),
                                     screen=(w, h, at))
                    m = SAYS.search(text)
                    if m and (not said or said[-1][1] != text):
                        said.append((int(m.group(1)), text))
                time.sleep(0.2)
            moved = "a move from TFS3 was cut short - finishing it from " \
                "the copy" in serial and "moved over from TFS3" in serial \
                and "could not" not in serial
            check("the start finishes the move from the copy", moved)
            if not moved or REPORT in serial:
                print("      the serial port's last lines:\n" + "\n".join(
                    "      | " + l for l in serial.splitlines()[-14:]))
            took = (t_formatted or time.time()) - (t_format or time.time())
            check("the format took longer than the stalled-start report "
                  "waits (%.0f s, the report after %d s)" % (took, STALL_S),
                  t_formatted is not None and took > STALL_S + 5)
            check("and no report came: the start was moving all along",
                  REPORT not in serial)
            pcts = [p for p, _ in said]
            check("the loading screen said so under the bar: %s"
                  % ([t for _, t in said][:3] or "nothing read"),
                  len(said) >= 2)
            check("its percentage going up (%s)" % pcts,
                  len(pcts) >= 2 and pcts == sorted(pcts) and
                  pcts[-1] > pcts[0])
            check("the disk was given %s write commands for %d groups' %d "
                  "inode table blocks - a run of blocks to a command"
                  % (ops, groups, tables),
                  ops is not None and ops < tables // 8)
            # The first run may be done before its line is read, and the
            # move's first writes after the last line, ten a second
            want = format_commands(sectors, False)
            before = format_commands(sectors, True)
            own = ops - ops_before if None not in (ops, ops_before) else None
            check("the format's own write commands: %s, as the bitmaps "
                  "and inode table of a group go together in runs (%d; "
                  "%d with the bitmaps written apart)" % (own, want, before),
                  own is not None and want - 2 <= own <= want + 8)
            # The start goes on to make the swap file: switched off in the
            # middle of that, the disk would hold a file with its blocks
            # and not yet its length - not what this test is about
            until = time.time() + 180
            while moved and time.time() < until and not any(
                    w in q.serial() for w in ("Page swapping:", "] Swap: ")):
                time.sleep(1)
        finally:
            q.close()

        img = Ext2Image(disk, base, sectors)
        got = img.read("/note.txt")
        check("the file the copy held is on the new TFS4 (%r)" % got,
              got is not None and NOTE_TEXT.encode() in got)
        clean, problems = img.fsck()
        check("e2fsck -fn finds nothing to fix: the inode tables are zeros "
              "over the garbage (%s)" % problems[:3], clean)
        img.close()
    finally:
        shutil.rmtree(work, ignore_errors=True)
    return summary()


if __name__ == "__main__":
    sys.exit(main())
