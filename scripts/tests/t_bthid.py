#!/usr/bin/env python3
"""ThreadOS smoke test: a Bluetooth keyboard with a touchpad (HID over GATT).

A Bluetooth LE keyboard is paired once and then simply works: every
morning it is in reach again, and the machine connects to it without
anybody asking. What makes that so is HOGP - the HID service of the
device's GATT database - and a link the host keeps up:

  pairing it (LE legacy pairing, six digits typed on it) finds, on the
  same connection, a HID service: its Report Map read in pieces, the
  Report characteristics, their Report References and the CCCDs that
  switch the input reports on - and the connection is kept, not closed
  as a watch's is;
  what is typed on it reaches the shell, letters, digits and the
  characters typed with Shift alike;
  carried out of reach the link drops, and the host waits for it with
  its accept list; brought back, it connects and encrypts with the key
  kept - no pairing, nothing asked - and answers the keyboard's own
  question (an MTU exchange) on the way;
  after a restart it connects by itself, and its touchpad moves the
  pointer on the desktop and clicks;
  forgotten ('bt forget'), it is let go at once, and what is typed on
  it reaches nothing.

The keyboard is scripts/btadapter.py's: its GATT server and its report
bytes are written from the Core specification, HOGP and the HID Usage
Tables - not from the kernel - and the characters it types come from
the Usage Tables, so a wrong entry in the kernel's own table shows up
here as a wrong character on the screen.
"""

import os
import re
import sys
import tempfile
import time

sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
from ptest import *          # noqa: F401,F403
from ptest import check, summary, no64
from usbredir import Redir
from btadapter import (BtAdapter, LE_ACCEPT_ADD, LE_CREATE_CONN,
                       LE_START_ENC, kbd_map, report_handle)

KEYBOARD = "d0:0d:fe:ed:00:33"


def said(q, mark, text, timeout):
    """What the port said from 'mark' on, once 'text' is in it and the
    line it is on has ended (or the time is up): what the keyboard
    turned out to be follows the words waited for"""
    return q.wait_after(mark, text, timeout, line=True)


def lines(q, mark):
    return [l.rstrip("\r") for l in q.serial()[mark:].splitlines()]


def typed_reaches_shell(q, bt, text, timeout=30):
    """Types 'write bt.txt <text>' and 'cat bt.txt' on the Bluetooth
    keyboard; True when the shell printed <text> as a line of its own.
    The echo of what was typed has the command in front, so only the
    file read back is that line alone - and it is there only if both
    commands ran as typed."""
    mark = len(q.serial())
    if not bt.type_text("write bt.txt " + text + "\ncat bt.txt\n"):
        return False
    end = time.time() + timeout
    while time.time() < end:
        if text in lines(q, mark):
            return True
        time.sleep(0.3)
    return False


def menu_open(q, timeout=10):
    """Two entries of the menu read off the screen, as t_mouse reads
    them - well below the desktop icons, which show through its glass"""
    def entry(name):
        top = menu_y(name) - MENU_ROW // 2
        return q.read_ui(MENU_X0 + 10 + MENU_ICON + 10,
                         ui_font_baseline_in(MENU_PX, top, MENU_ROW),
                         width=100, px=MENU_PX)
    end = time.time() + timeout
    while True:
        if (entry("gmikser"), entry("gcalc")) == ("Mixer", "Calculator"):
            return True
        if time.time() >= end:
            return False
        time.sleep(0.5)


def blobs(d, handle):
    """The offsets of the Read Blob requests for one handle"""
    return [int.from_bytes(m[3:5], "little") for m in d.att_log
            if m[0] == 0x0C and int.from_bytes(m[1:3], "little") == handle]


def first_boot(work, disk, bt):
    r = Redir(bt)
    q = Qemu(KERNEL, INITRD, append=TEXT_MODE, disk=disk, sata=True,
             serial=os.path.join(work, "a.log"),
             devices=["-device", "qemu-xhci,id=xhci", *r.qemu_args(0)])
    try:
        q.wait_serial("thread64>", timeout=90)
        q.wait_serial("[ OK ] Bluetooth:", timeout=60)
        q.command("bt scan 4", "bt: devices heard", timeout=90)

        # --- paired, and found to be a keyboard ---------------------------
        mark = len(q.serial())
        q.type_line("bt pair " + KEYBOARD)
        out = said(q, mark, "on it, then Enter", 60)
        m = re.search(r"type (\d{6}) on it", out)
        if m:
            bt.typed = int(m.group(1))
        out = said(q, mark, "ThreadOS Keyboard connected", 60)
        line = next((l.strip() for l in out.splitlines()
                     if "Keyboard connected" in l), "")
        check("paired, the keyboard is found to have keys and a pointer, "
              "and its three input reports switched on ('%s')" % line,
              "[bt] paired with ThreadOS Keyboard, encrypted" in out and
              line == "[bt] ThreadOS Keyboard connected: keys and a pointer "
                      "(3 reports)")
        d = bt.keyboard
        want = {report_handle(d, i)[1]: 1 for i in (1, 2, 3)}
        check("notifications on for the three input reports and nothing "
              "else - not the lights' output report, not the battery (%s)"
              % d.cccd, d.cccd == want)
        mh = next(a.handle for a in d.db if a.uuid == 0x2A4B)
        size = len(kbd_map())
        check("the Report Map read whole: a Read, then Read Blobs from "
              "where it stopped, to its last %d bytes (%s)"
              % (size % 22, blobs(d, mh)),
              blobs(d, mh) == list(range(22, size, 22)))
        check("the connection kept, not closed after the pairing",
              d.connected and d.encrypted and bt.le_disconnects == 0)
        out = q.command("bt", "( 'bt scan'", timeout=20)
        check("'bt' says it is connected, and as what",
              "paired:  %s  ThreadOS Keyboard  - connected: keys and a "
              "pointer" % KEYBOARD in out)

        # --- typed on ---------------------------------------------------
        check("typed on it, a command reaches the shell and runs "
              "('hello' written and read back)",
              typed_reaches_shell(q, bt, "hello"))
        check("letters typed with Shift, digits and punctuation come out "
              "as the Usage Tables say ('Hi, ThreadOS: 2+2=4!')",
              typed_reaches_shell(q, bt, "Hi, ThreadOS: 2+2=4!"))

        # --- out of reach and back ----------------------------------------
        smp = len(bt.smp_log)
        enc = len(bt.sent(LE_START_ENC))
        mark = len(q.serial())
        bt.carry_away()
        out = said(q, mark, "ThreadOS Keyboard disconnected", 20)
        check("carried out of reach, the link is seen to drop",
              "[bt] ThreadOS Keyboard disconnected" in out)
        time.sleep(1.5)
        adds = bt.sent(LE_ACCEPT_ADD)
        creates = bt.sent(LE_CREATE_CONN)
        check("and the host waits for it: the keyboard in the accept list, "
              "a connection asked of anyone in it",
              adds and adds[-1][1:] == bytes.fromhex(KEYBOARD.replace(":", ""))
              [::-1] and creates and creates[-1][4] == 1 and
              bt.initiating is not None)
        check("while it is away, nothing it types gets through",
              not bt.type_text("x"))
        mark = len(q.serial())
        bt.bring_back()
        out = said(q, mark, "ThreadOS Keyboard connected", 30)
        check("brought back, it is connected again by itself",
              "[bt] ThreadOS Keyboard connected: keys and a pointer" in out)
        check("encrypted with the key kept - no pairing, nothing asked",
              len(bt.smp_log) == smp and len(bt.sent(LE_START_ENC)) == enc + 1
              and "type " not in out)
        check("its own question answered on the way: the MTU, ATT's "
              "default 23 (%s)" % [x.hex() for x in d.host_said],
              d.host_said == [b"\x03\x17\x00"])
        check("and typing on it works again",
              typed_reaches_shell(q, bt, "back-again"))
    finally:
        q.close()
        r.close()


def second_boot(work, disk, keys):
    """A restart, with the desktop: it connects by itself, and its
    touchpad moves the pointer and clicks"""
    bt = BtAdapter(eir=True)
    bt.le_keys = keys               # the keyboard remembers its key
    r = Redir(bt)
    q = Qemu(KERNEL, INITRD, disk=disk, sata=True,
             serial=os.path.join(work, "b.log"),
             devices=["-device", "qemu-xhci,id=xhci", *r.qemu_args(0)])
    try:
        check("after a restart the desktop comes up", q.wait_desktop())
        out = said(q, 0, "ThreadOS Keyboard connected", 60)
        check("and the keyboard is connected without a word typed",
              "[bt] ThreadOS Keyboard connected: keys and a pointer" in out
              and "bt pair" not in out)
        check("with the key kept (no pairing)", not bt.smp_log)

        # The pointer pushed into the corner, then to a place nothing is
        # drawn on, and the white cursor has to be there - moved by
        # nothing but the touchpad's reports
        w, h = q.size()
        for _ in range((max(w, h) + 126) // 127 + 1):
            bt.move(-127, -127)
            time.sleep(0.02)
        time.sleep(0.3)
        for dx, dy in ((100, 100), (100, 100), (100, 0)):
            bt.move(dx, dy)
            time.sleep(0.05)
        check("the touchpad moves the pointer (~300,201)",
              q.wait_pixel(300, 201, (255, 255, 255)))
        bt.move(127, 80)
        bt.move(23, 0)
        check("and it keeps following it (~450,281)",
              q.wait_pixel(450, 281, (255, 255, 255)))

        # A click on the mark at the bar's left end opens the menu
        for _ in range((max(w, h) + 126) // 127 + 1):
            bt.move(-127, -127)
            time.sleep(0.02)
        bt.move(LOGO_XY[0], 1)
        time.sleep(0.4)
        bt.move(0, LOGO_XY[1] - 1)
        time.sleep(0.5)
        check("the menu is closed before the click",
              not menu_open(q, timeout=0))
        bt.move(0, 0, buttons=1)
        time.sleep(0.15)
        bt.move(0, 0, buttons=0)
        time.sleep(1.0)
        check("its button clicks: the mark on the bar opens the menu",
              menu_open(q))
    finally:
        q.close()
        r.close()
    return bt


def forgotten(work, disk, keys):
    """'bt forget': let go at once, typing reaches nothing"""
    bt = BtAdapter(eir=True)
    bt.le_keys = keys
    r = Redir(bt)
    q = Qemu(KERNEL, INITRD, append=TEXT_MODE, disk=disk, sata=True,
             serial=os.path.join(work, "c.log"),
             devices=["-device", "qemu-xhci,id=xhci", *r.qemu_args(0)])
    try:
        q.wait_serial("thread64>", timeout=90)
        said(q, 0, "ThreadOS Keyboard connected", 60)
        check("connected at start-up once more, and typing works",
              typed_reaches_shell(q, bt, "still-here"))
        out = q.command("bt forget " + KEYBOARD, "bt:", timeout=20,
                        line=True)
        check("'bt forget' forgets it", "bt: forgotten" in out)
        check("and closes its link at once",
              not bt.keyboard.connected and bt.le_disconnects >= 1)
        time.sleep(2)
        check("nothing it types reaches the machine any more, and the host "
              "does not ask for it again",
              not bt.type_text("echo gone\n") and bt.initiating is None)
    finally:
        q.close()
        r.close()


def main():
    print()
    print("--- Bluetooth: a keyboard with a touchpad (HID over GATT) ---")
    reason = no64()
    if reason:
        print("SKIPPED: " + reason)
        return summary()
    work = tempfile.mkdtemp()
    disk = os.path.join(work, "disk.img")
    with open(disk, "wb") as fh:
        fh.truncate(DISK_SIZE)
    try:
        bt = BtAdapter(eir=True)
        first_boot(work, disk, bt)
        keys = dict(bt.le_keys)
        time.sleep(1)
        second_boot(work, disk, keys)
        time.sleep(1)
        forgotten(work, disk, keys)
    finally:
        if os.environ.get("BT_KEEP"):
            print("kept:", work)
        else:
            for f in os.listdir(work):
                os.unlink(os.path.join(work, f))
            os.rmdir(work)
    return summary()


if __name__ == "__main__":
    sys.exit(main())
