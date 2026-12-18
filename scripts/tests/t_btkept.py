#!/usr/bin/env python3
"""ThreadOS smoke test: the Bluetooth devices paired, after a restart.

Paired devices are kept on the disk (.btkeys, kernel/bt.c) and the
headphones and keyboards among them are connected again by the system
itself after a restart (t_bta2dp, t_bthid). What Settings showed was
only what a search had heard: after a restart, before any search, its
Bluetooth page said "No devices found yet." - the headphones playing
and the phone paired were nowhere to be seen, nor to be forgotten.

  first boot: the headphones paired (nothing asked) and the phone
  (its six digits confirmed), in the shell

  second boot, the desktop: the headphones connected by the system;
  Settings' Bluetooth page, with no search, lists both from what is
  kept - the headphones "Connected", the phone "Paired", neither with a
  signal (none was heard); the phone picked and forgotten there is gone
  from the list, the headphones stay

  the disk afterwards (read with debugfs): .btkeys keeps the
  headphones' key and not the phone's

The adapter and both devices are scripts/btadapter.py's, in the xHCI
socket through scripts/usbredir.py.

Run on its own or through scripts/run_tests.py.
"""

import os
import subprocess
import sys
import tempfile
import time

sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
from ptest import *          # noqa: F401,F403
from ptest import check, summary, no64, _kernel_define
from usbredir import Redir
from btadapter import BtAdapter, Headphones

_GS = "user/gsettings.c"
BT_ROW_H = _kernel_define(_GS, "BT_ROW_H")
BT_PAIRED_X = _kernel_define(_GS, "BT_PAIRED_X")
BT_RSSI_X = _kernel_define(_GS, "BT_RSSI_X")
BT_ASK_H = _kernel_define(_GS, "BT_ASK_H")
SEC_BT = GSET_SECTIONS.index("Bluetooth")
DARK = theme("dark")
SEARCH_Y = GSET_PANE_Y0 + 4 * GSET_INFO_H + 8
LIST_Y = SEARCH_Y + GSET_CHIP_H + 10
ASK_Y = GSET_H - GSET_NOTE_DY - 14 - BT_ASK_H + 6

PHONE = "58:24:29:a1:b2:c3"
HEADPHONES = "4c:87:5d:0a:b0:01"
HP_NAME = "ThreadOS Headphones"


def boot(work, log, disk, bt, desktop):
    r = Redir(bt)
    kw = {} if desktop else {"append": TEXT_MODE}
    q = Qemu(KERNEL, INITRD, disk=disk, sata=True,
             serial=os.path.join(work, log),
             devices=["-device", "qemu-xhci,id=xhci", *r.qemu_args(0)], **kw)
    return q, r


def open_bt_page(q):
    W, H = q.size()
    q.launch_dock("gsettings")
    end = time.time() + 15
    while time.time() < end:
        for slot in range(8):
            x, y = cascade(slot, GSET_W + 2, GSET_H + TITLE_H + 2, w=W, h=H)
            if q.window_title(x, y, GSET_W + 2) == "Settings":
                cx, cy = x + 1, y + CONTENT_DY
                q.click(cx + GSET_SIDE_W // 2,
                        cy + GSET_SIDE_Y0 + SEC_BT * GSET_SIDE_H +
                        GSET_SIDE_H // 2)
                q.mouse_goto(W - 20, H // 2)
                time.sleep(1.5)
                return cx, cy
        time.sleep(0.3)
    return None


def row(q, o, i, shot):
    """Row i: its name, its signal, and what it says of its pairing -
    Paired dimmed, Connected in the colour of things that work"""
    cx, cy = o
    base = ui_font_baseline_in(UD_PX, cy + LIST_Y + i * BT_ROW_H, BT_ROW_H)
    name = q.read_ui(cx + GSET_PANE_X, base, BT_RSSI_X - 6, px=UD_PX,
                     fg=DARK["app_text"], screen=shot)
    rssi = q.read_ui(cx + GSET_PANE_X + BT_RSSI_X, base, 60, px=UD_PX,
                     fg=DARK["app_dim"], screen=shot)
    state = q.read_ui(cx + GSET_PANE_X + BT_PAIRED_X, base, 70, px=UD_PX,
                      fg=DARK["app_dim"], screen=shot) or \
        ("(good) " + q.read_ui(cx + GSET_PANE_X + BT_PAIRED_X, base, 70,
                               px=UD_PX, fg=DARK["app_good"], screen=shot))
    return name, rssi, state


def rows(q, o):
    shot = q.screen_raw()
    return [row(q, o, i, shot) for i in range(3)]


def wait_rows(q, o, want, timeout=20):
    end = time.time() + timeout
    got = rows(q, o)
    while not want(got) and time.time() < end:
        time.sleep(0.5)
        got = rows(q, o)
    return got


def first_boot(work, disk, bt):
    q, r = boot(work, "a.log", disk, bt, False)
    try:
        q.wait_serial("thread64>", timeout=90)
        q.wait_serial("[ OK ] Bluetooth:", timeout=60)
        q.command("bt scan 4", "bt: devices heard", timeout=90)
        mark = len(q.serial())
        q.type_line("bt pair " + HEADPHONES)
        out = q.wait_after(mark, (HP_NAME + " connected: sound", "no sound",
                                  "not paired"), 60, line=True)
        check("first boot: the headphones paired, nothing asked",
              "[bt] paired with %s, encrypted" % HP_NAME in out)
        mark = len(q.serial())
        q.type_line("bt pair " + PHONE)
        q.wait_after(mark, "does it show", 60, line=True)
        out = q.command("bt yes", "[bt] paired with", timeout=30, line=True)
        check("first boot: the phone paired, its number confirmed",
              "[bt] paired with Pixel 8, encrypted" in out)
        out = q.command("bt", "( 'bt scan'", timeout=20)
        check("first boot: 'bt' lists both as paired",
              PHONE in out and HEADPHONES in out)
    finally:
        q.close()
        r.close()


def second_boot(work, disk, phone_key, hp_key):
    hp = Headphones()
    hp.link_key = hp_key
    bt = BtAdapter(eir=True, headphones=hp)
    bt.link_key = phone_key
    q, r = boot(work, "b.log", disk, bt, True)
    try:
        check("second boot: the desktop came up", q.wait_desktop())
        q.wait_serial(HP_NAME + " connected: sound", timeout=60)
        q.mouse_home()
        o = open_bt_page(q)
        check("Settings opens on Bluetooth", o is not None)
        if o is None:
            return
        got = wait_rows(q, o, lambda rs: sum(1 for x in rs if x[0]) >= 2)
        named = {x[0]: x for x in got if x[0]}
        print("  the list, with no search: %s" % got)
        check("with no search, both devices kept are listed (%s)"
              % sorted(named), "Pixel 8" in named and HP_NAME in named)
        check("the headphones, connected by the system, say Connected "
              "(%r)" % (named.get(HP_NAME, ("", "", ""))[2],),
              named.get(HP_NAME, ("", "", ""))[2] == "(good) Connected")
        check("the phone says Paired (%r)"
              % (named.get("Pixel 8", ("", "", ""))[2],),
              named.get("Pixel 8", ("", "", ""))[2] == "Paired")
        check("neither has a signal to show: none was heard (%s)"
              % [x[1] for x in named.values()],
              all(x[1] == "" for x in named.values()))

        i = next((k for k, x in enumerate(got) if x[0] == "Pixel 8"), 0)
        W, H = q.size()
        q.click(o[0] + GSET_PANE_X + 40,
                o[1] + LIST_Y + i * BT_ROW_H + BT_ROW_H // 2)
        time.sleep(1.2)
        q.click(o[0] + GSET_PANE_X + 40, o[1] + ASK_Y + GSET_CHIP_H // 2)
        q.mouse_goto(W - 20, H // 2)
        got = wait_rows(q, o, lambda rs: all(x[0] != "Pixel 8" for x in rs))
        names = [x[0] for x in got if x[0]]
        check("the phone picked and forgotten there is gone from the list; "
              "the headphones stay (%s)" % names,
              "Pixel 8" not in names and HP_NAME in names)
    finally:
        q.close()
        r.close()


def kept_on_disk(disk):
    """.btkeys: "BTKEYS3", then 8 keys of 80 bytes - the address (in the
    order HCI sends it, backwards), the type, 'used'"""
    got = subprocess.run(["debugfs", "-R", "cat /.btkeys", disk],
                         capture_output=True).stdout
    if len(got) != 8 + 8 * 80 or got[:8] != b"BTKEYS3\0":
        return None
    out = []
    for i in range(8):
        k = got[8 + 80 * i:8 + 80 * (i + 1)]
        if k[7]:
            out.append(":".join("%02x" % b for b in k[5::-1]))
    return out


def main():
    print()
    print("--- Bluetooth: the devices paired, after a restart ---")
    reason = no64()
    if reason:
        print("SKIPPED: " + reason)
        return summary()
    work = tempfile.mkdtemp()
    disk = os.path.join(work, "disk.img")
    with open(disk, "wb") as fh:
        fh.truncate(DISK_SIZE)
    try:
        hp = Headphones()
        bt = BtAdapter(eir=True, headphones=hp)
        first_boot(work, disk, bt)
        check("the phone and the headphones handed over their link keys",
              bt.link_key is not None and hp.link_key is not None)
        second_boot(work, disk, bt.link_key, hp.link_key)
        kept = kept_on_disk(disk)
        check("on the disk, .btkeys keeps the headphones' key and not the "
              "phone's (%s)" % kept, kept == [HEADPHONES])
    finally:
        for f in os.listdir(work):
            os.unlink(os.path.join(work, f))
        os.rmdir(work)
    return summary()


if __name__ == "__main__":
    sys.exit(main())
