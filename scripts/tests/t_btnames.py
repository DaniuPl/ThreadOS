#!/usr/bin/env python3
"""ThreadOS smoke test: Bluetooth devices by name, not by address.

A laptop's list of Bluetooth devices was mostly addresses: most LE
devices about - other people's phones, earbuds, watches - advertise no
name, and a classic device out of reach of a page never says its own.
The made-up adapter of t_bt (scripts/btadapter.py) is given such
devices: earbuds whose name is only in GATT, longer than one answer
holds; Apple earbuds' case, which takes no connection and says only
Apple's bytes; a mouse that says its appearance and does not answer a
connection; and a car stereo whose name request is refused.

'bt scan' has to list the earbuds by the name they gave over GATT -
the connection made for it closed again, and the name asked for once -
and the others by what they are: "(Apple headphones)", "(Mouse)",
"(Car audio)", with no connection tried to the case and the mouse let
go after two searches. Settings' list, which has room for five rows
(the named devices first, then the loudest), says the same: the
earbuds' name and "Apple headphones", then "Słuchawki Apple" once the
system is in Polish.

Run on its own or through scripts/run_tests.py.
"""

import os
import re
import struct
import sys
import tempfile
import time

sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
from ptest import *          # noqa: F401,F403
from ptest import check, summary, no64
from usbredir import Redir
from btadapter import (BtAdapter, LE_CREATE_CONN, LE_CREATE_CANCEL,
                       REMOTE_NAME, addr_bytes)
from t_btui import open_bt_page, wait_for, BT_ROW_H, DARK, SEARCH_Y, LIST_Y

PL = "ąćęłńóśźżĄĆĘŁŃÓŚŹŻ"


def listing(out):
    """'bt scan's list: address -> what follows it"""
    return dict(re.findall(r"^\s+([0-9a-f:]{17})\s+(.*?)\s*$", out, re.M))


def creates_to(bt, addr):
    """Our LE Create Connections for one device (not the accept list's)"""
    return [p for op, p in bt.commands
            if op == LE_CREATE_CONN and p[4] == 0 and p[6:12] == addr_bytes(addr)]


def shell():
    print("--- 'bt scan': names over GATT, and what the rest are ---")
    bt = BtAdapter(eir=True, unnamed=True)
    eb = bt.earbuds
    r = Redir(bt)
    work = tempfile.mkdtemp()
    try:
        q = Qemu(KERNEL, INITRD, append=TEXT_MODE,
                 serial=os.path.join(work, "s.log"),
                 devices=["-device", "qemu-xhci,id=xhci", *r.qemu_args(0)])
        try:
            q.wait_serial("thread64>", timeout=90)
            q.wait_serial_line("[ OK ] Bluetooth:", timeout=60)
            outs = [q.command("bt scan 4", "bt: devices heard", timeout=120,
                              line=True) for _ in range(3)]
            first = listing(outs[0])

            # (the serial port is read as Latin-1: the name's UTF-8 bytes)
            name = eb.name.encode("utf-8").decode("latin1")
            check("the earbuds, which advertise no name, by the name they "
                  "give over GATT, whole (%s)" % first.get(eb.addr),
                  first.get(eb.addr) == name + "  -50 dBm")
            check("and the kernel says where it came from",
                  "[bt] %s says its name over GATT: %s" % (eb.addr, name)
                  in q.serial())
            handle = next(a.handle for a in eb.db if a.uuid == 0x2A00)
            asked = [m.hex() for m in eb.att_log]
            check("asked as GATT has it: Read By Type of Device Name over "
                  "every handle, then Read Blob from the 19th byte (%s)"
                  % asked,
                  asked == ["080100ffff002a",
                            "0c" + struct.pack("<HH", handle, 19).hex()])
            check("the connection made for it is closed again",
                  not eb.connected and bt.le_disconnects >= 1)

            check("Apple's earbuds case, by its maker's bytes (%s)"
                  % first.get(bt.case_addr),
                  first.get(bt.case_addr) == "(Apple headphones)  -58 dBm")
            check("and not connected to: it takes no connection",
                  not creates_to(bt, bt.case_addr))
            check("the mouse, by its appearance (%s)"
                  % first.get(bt.mouse_addr),
                  first.get(bt.mouse_addr) == "(Mouse)  -60 dBm")
            check("the car stereo, by its class, its name refused (%s)"
                  % first.get(bt.car.addr),
                  first.get(bt.car.addr) == "(Car audio)  -64 dBm" and
                  any(op == REMOTE_NAME and p[:6] == addr_bytes(bt.car.addr)
                      for op, p in bt.commands))
            check("the phone, the watch and the keyboard by their own names",
                  first.get(bt.phone.addr, "").startswith("Pixel 8  ") and
                  first.get(bt.watch.addr, "").startswith("ThreadOS Watch  ")
                  and first.get(bt.keyboard.addr, "").startswith(
                      "ThreadOS Keyboard  "))
            check("seven devices, and no address left without a word "
                  "after it", "devices heard: 7" in outs[0] and
                  len(first) == 7 and
                  all(not re.match(r"^-?\d+ dBm$", v) for v in first.values()))

            last = listing(outs[2])
            check("three searches on, the earbuds keep their name and were "
                  "connected to once (%d)" % len(creates_to(bt, eb.addr)),
                  last.get(eb.addr) == name + "  -50 dBm" and
                  len(creates_to(bt, eb.addr)) == 1)
            cancels = sum(1 for op, _ in bt.commands if op == LE_CREATE_CANCEL)
            check("the mouse, which never answers, was asked in two searches "
                  "and then let be, each time withdrawn (%d, %d)"
                  % (len(creates_to(bt, bt.mouse_addr)), cancels),
                  len(creates_to(bt, bt.mouse_addr)) == 2 and cancels == 2 and
                  last.get(bt.mouse_addr) == "(Mouse)  -60 dBm")
        finally:
            q.close()
    finally:
        r.close()
        for f in os.listdir(work):
            os.unlink(os.path.join(work, f))
        os.rmdir(work)


def rows(q, cx, cy, n=5, charset=None):
    """The names in Settings' device list, top to bottom"""
    out = []
    for i in range(n):
        top = cy + LIST_Y + i * BT_ROW_H
        base = ui_font_baseline_in(UD_PX, top, BT_ROW_H)
        out.append(q.read_ui(cx + GSET_PANE_X, base, 210, px=UD_PX,
                             fg=DARK["app_text"], charset=charset))
    return out


def settings():
    print("--- Settings: the same, in English and in Polish ---")
    bt = BtAdapter(eir=True, unnamed=True)
    r = Redir(bt)
    work = tempfile.mkdtemp()
    disk = os.path.join(work, "disk.img")
    with open(disk, "wb") as fh:
        fh.truncate(DISK_SIZE)
    try:
        q = Qemu(KERNEL, INITRD, disk=disk, sata=True,
                 serial=os.path.join(work, "s.log"),
                 devices=["-device", "qemu-xhci,id=xhci", *r.qemu_args(0)])
        try:
            check("the desktop came up", q.wait_desktop())
            q.wait_serial("[ OK ] Bluetooth:", timeout=60)
            q.mouse_home()
            at = open_bt_page(q)
            check("Settings opens on Bluetooth", at is not None)
            if at is None:
                return
            cx, cy = at
            W, H = q.size()
            q.click(cx + GSET_PANE_X + 75, cy + SEARCH_Y + GSET_CHIP_H // 2)
            q.mouse_goto(W - 20, H // 2)
            # (the four named ones, then the loudest of the rest: the case)
            got = wait_for(lambda: rows(q, cx, cy),
                           lambda rs: "Apple headphones" in rs and
                           any(x.startswith("Kitchen earbuds Zo") for x in rs),
                           60)
            check("the rows name the earbuds and say what the case is (%s)"
                  % got,
                  "Apple headphones" in got and
                  any(x.startswith("Kitchen earbuds Zo") for x in got))
            check("and every row says something, none of them an address",
                  all(got) and
                  not any(re.match(r"^[0-9a-f]{2}:", x) for x in got))

            # (with nobody focused, so that the keys go to the shell)
            q.click_desktop()
            check("'set language pl'",
                  "saved" in q.sudo("set language pl", "saved"))
            got = wait_for(lambda: rows(q, cx, cy,
                                        charset=UiFont.CHARSET + PL),
                           lambda rs: "Słuchawki Apple" in rs, 30)
            check("in Polish, in Polish words and order (%s)" % got,
                  "Słuchawki Apple" in got and "Apple headphones" not in got)
        finally:
            q.close()
    finally:
        r.close()
        for f in os.listdir(work):
            os.unlink(os.path.join(work, f))
        os.rmdir(work)


def main():
    print()
    reason = no64()
    if reason:
        print("SKIPPED: " + reason)
        return summary()
    shell()
    settings()
    return summary()


if __name__ == "__main__":
    sys.exit(main())
