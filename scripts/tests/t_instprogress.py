#!/usr/bin/env python3
"""ThreadOS smoke test: the installer says how far the format is.

Installing over the whole disk formats ThreadOS's partition (the
third step), and on a laptop's disk that one step is minutes: the
inode tables are a 64th of the partition, every block of them
written. The installer's screen said 'writing' beside the step and
held the big percentage where the step began, all that time - from
in front of it nobody could tell a long format from a hung one.

Here the installer, started at the shell from a GRUB disc as in
t_ginstal, takes the whole of an 8 GiB disk behind AHCI whose writes
QEMU holds to 3 MB/s until the format is done:

  while the format is the step under way, its row says how far it is,
  'writing N%' in the row's own letters, N going up - read off the
  screen several times over the one step
  and the big percentage over the loom moves within the step, from the
  step's start towards the next's, instead of standing still
  the installation then runs to the end, and the partition it made is
  a file system e2fsck -fn finds nothing wrong with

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
                   gpt_read, GUID_TFS4, Ext2Image, e2fsprogs_missing)
from t_ginstal import (installer_up, raw, lay, read_line, read_done,
                       choice_rect, mode_rect, click, poll, read_where,
                       read_check, buttons, press, shell_disc, gi,
                       SANS, MONO, BTN, DANGER, LOADER, OVMF_CODE,
                       OVMF_VARS)

DISK_MIB = 8192
HELD = 3000000                     # bytes a second written, until formatted
FORMAT_STEP = 2                    # the table, the EFI partition, then ours
STEP_RE = re.compile(r"writing\s*(\d+)\s*%")
PCT_RE = re.compile(r"(\d+)")


def read_progress(q):
    """The big percentage over the loom, and the words at the right end
    of the format step's row (draw_work: the step list on a thread)"""
    screen = raw(q)
    L = lay(screen)
    gw = L.b(560, 480)
    gx = (L.w - gw) // 2 + 28
    dot = L.b(14, 12)
    base = L.m("LOG_Y") + FORMAT_STEP * L.m("LOG_ROW") + dot - 2
    right = gx + gw - 28
    pct = read_line(q, L.m("PCT_BASE"), L.m("PCT_PX"), faces=SANS,
                    screen=screen)
    meta = read_line(q, base, L.m("SMALL_PX"), right - 160, right + 4,
                     faces=MONO, screen=screen)
    name = read_line(q, base, dot, gx - 4, right - 170, faces=SANS,
                     screen=screen)
    return pct, name, meta


def main():
    print()
    print("--- the installer says how far the format is ---")
    reason = no64()
    if reason:
        print("SKIPPED: " + reason)
        return summary()
    if not mtools_ok():
        print("SKIPPED: no mtools")
        return summary()
    missing = e2fsprogs_missing()
    if missing:
        check("%s is installed - the test needs it" % missing, False)
        return summary()
    if not os.path.exists(LOADER):
        print("SKIPPED: no BOOTX64.EFI next to the kernel (make efi)")
        return summary()
    if not os.path.exists(OVMF_CODE) or not os.path.exists(OVMF_VARS):
        print("SKIPPED: no OVMF firmware")
        return summary()

    work = tempfile.mkdtemp(prefix="instprogress-")
    try:
        disc = shell_disc(work)
        check("the disc with the shell entry builds", disc is not None)
        if disc is None:
            return summary()
        target = os.path.join(work, "laptop.img")
        make_gpt_disk(target, DISK_MIB)
        nvram = os.path.join(work, "vars.fd")
        shutil.copy(OVMF_VARS, nvram)
        log = os.path.join(work, "serial.log")
        q = Qemu(KERNEL, INITRD, cdrom=disc, serial=log,
                 qemu="qemu-system-x86_64", uefi=(OVMF_CODE, nvram),
                 devices=[
                     "-device", "ich9-ahci,id=ahci",
                     "-drive", "id=laptop,file=%s,if=none,format=raw,"
                     "throttling.bps-write=%d" % (target, HELD),
                     "-device", "ide-hd,drive=laptop,bus=ahci.0,"
                     "id=laptopdisk"])
        try:
            q.wait_serial("thread64>", timeout=120)
            q.type_line("install")
            name, _, ground, _, n = installer_up(q, 90)
            check("'install' puts the installer on the screen ('%s')"
                  % name, name == "ThreadOS" and ground == n)
            if name != "ThreadOS":
                return summary()
            screen = raw(q)
            x, y, w, h = choice_rect("install", screen)
            click(q, x + w // 2, y + h // 2)
            poll(q, read_where, "Where should ThreadOS go?")
            x, y, w, h = mode_rect("whole", screen)
            click(q, x + w // 2, y + h // 2)
            text = poll(q, read_where, "Everything on this disk")
            check("the whole disk, which it says will be erased",
                  "Everything on this disk" in text and
                  [c for _, _, c in buttons(q)] == [BTN, DANGER])
            press(q, DANGER)
            text = poll(q, lambda q: read_check(q, 6) + read_check(q, 7),
                        "Type ERASE")
            check("and asks for the word", "Type ERASE" in text)
            q.type_line("ERASE")

            # The format is the step under way while its row says
            # 'writing'; read the screen all along until its last line on
            # the serial port
            rows, pcts, names = [], [], set()
            t_format, t_done = time.time(), None
            end = time.time() + 600
            while time.time() < end:
                serial = q.serial()
                if "TFS4: formatted" in serial or \
                        "I cannot write" in serial:
                    t_done = time.time()
                    # what comes after the format is not under test
                    q.cmd({"execute": "block_set_io_throttle",
                           "arguments": {
                               "id": "laptopdisk", "bps": 0, "bps_rd": 0,
                               "bps_wr": 0, "iops": 0, "iops_rd": 0,
                               "iops_wr": 0}})
                    break
                pct, step, meta = read_progress(q)
                if "writing" in meta:
                    names.add(step)
                    m = STEP_RE.search(meta)
                    if m and (not rows or rows[-1] != int(m.group(1))):
                        rows.append(int(m.group(1)))
                    m = PCT_RE.search(pct)
                    if m and (not pcts or pcts[-1] != int(m.group(1))):
                        pcts.append(int(m.group(1)))
                time.sleep(0.3)
            took = (t_done or time.time()) - t_format
            check("the format took a while (%.0f s on a disk held to %d "
                  "MB/s)" % (took, HELD // 1000000),
                  t_done is not None and took > 15)
            check("the row that says 'writing' meanwhile is the format's: "
                  "%s" % sorted(n for n in names if n)[:2],
                  len(names) >= 1 and
                  all("ThreadOS partition" in n for n in names))
            check("its row says how far it is, N going up: %s" % rows,
                  len(rows) >= 3 and rows == sorted(rows) and
                  rows[-1] > rows[0])
            # Ten steps: the big number goes from the third's start (20)
            # towards the fourth's (30) while the format runs
            check("and the big percentage moves within the step: %s"
                  % pcts,
                  len(pcts) >= 3 and pcts == sorted(pcts) and
                  pcts[0] >= 20 and pcts[-1] <= 30 and
                  pcts[-1] > pcts[0])

            done = poll(q, read_done, ["ThreadOS is on this computer"],
                        timeout=240)
            check("the installation runs to the end",
                  "ThreadOS is on this computer" in done)
        finally:
            q.close()

        ok, parts, why = gpt_read(target)
        ours = [p for p in parts if p[0] == GUID_TFS4]
        check("the disk has ThreadOS's partition (%s)" % (why or "GPT ok"),
              ok and len(ours) == 1)
        if ours:
            first, last = ours[0][1], ours[0][2]
            img = Ext2Image(target, first, last - first + 1)
            clean, problems = img.fsck()
            check("and e2fsck -fn finds nothing to fix in it (%s)"
                  % problems[:3], clean)
            img.close()
    finally:
        shutil.rmtree(work, ignore_errors=True)
    return summary()


if __name__ == "__main__":
    sys.exit(main())
