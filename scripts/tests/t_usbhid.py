#!/usr/bin/env python3
"""ThreadOS smoke test: USB mice and keyboards that behave like real ones.

QEMU's usb-mouse and usb-kbd accept every request and never fail a
transfer, and the drivers passed every test on them while the first
laptop ThreadOS met had a mouse that never moved and a keyboard that,
plugged in after start-up, never lit. This group puts in front of the
kernel the devices that laptop had, made by scripts/usbredir.py:

  a mouse whose FIRST interface is a keyboard's (its programmable
  buttons) - it was listed as a keyboard and its pointer never read

  and which refuses SET_IDLE with a STALL, as the HID specification
  lets a mouse do - the halted endpoint zero then took every later
  request down with it, the boot protocol included

  an interrupt endpoint that stalls once, and one that babbles once -
  each halts the endpoint in the controller, and only a driver that
  starts it again hears the device after that

  the same device pulled out and pushed in again

and, in a second machine with no PS/2 at all and no keyboard at start,
QEMU's keyboard and mouse plugged in while the system runs: the only
keyboard there is has to be greeted after the fact, or nothing can be
typed.

Run on its own or through scripts/run_tests.py, which starts all the
groups in parallel.
"""

import os
import re
import shutil
import sys
import tempfile
import time

sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
from ptest import *          # noqa: F401,F403
from ptest import check, summary, no64
from usbredir import (Redir, HidDevice, HidInterface, BOOT_KEYBOARD,
                      BOOT_MOUSE, STALL, BABBLE)

WHITE = (255, 255, 255)


def mouse_with_keys():
    """Interface 0 a boot keyboard, interface 1 the boot mouse - with
    sixteen-byte packets on its endpoint, read every millisecond, and
    SET_IDLE refused"""
    return HidDevice([HidInterface(1, 1, BOOT_KEYBOARD, ep=1),
                      HidInterface(1, 2, BOOT_MOUSE, ep=2, maxpacket=16,
                                   interval=1)],
                     product=0x0001, name="mouse with keys",
                     refuse={(0x21, 0x0A, 1)})


def move(r, dx, dy):
    """The mouse moved: boot reports of at most 100 a step, a few
    milliseconds apart as a real mouse sends them"""
    while dx or dy:
        sx, sy = max(-100, min(100, dx)), max(-100, min(100, dy))
        r.report(2, [0, sx & 0xFF, sy & 0xFF, 0])
        dx -= sx
        dy -= sy
        time.sleep(0.03)
    time.sleep(0.2)


def home(r, w=1024, h=768):
    """Into the top left corner, which the desktop holds the pointer at"""
    move(r, -max(w, 800), -max(h, 600))


def key(r, mods, code=0):
    r.report(1, [mods, 0, code, 0, 0, 0, 0, 0])
    time.sleep(0.15)
    r.report(1, [0] * 8)
    time.sleep(0.15)


# The usage IDs of the keys the first start is typed with (HID usage
# tables, keyboard page): what a real keyboard sends for each
USAGE = {c: 0x04 + i for i, c in enumerate("abcdefghijklmnopqrstuvwxyz")}
USAGE.update({str((i + 1) % 10): 0x1E + i for i in range(10)})
USAGE.update({" ": 0x2C, "ret": 0x28, "tab": 0x2B, "right": 0x4F,
              "-": 0x2D, ".": 0x37})
SHIFT = 0x02


def typing_through(q, r):
    """The machine's keyboard is the device on the wire and nothing
    else: the keys the harness would send through QEMU - the first
    start's name, login and password - go as that device's reports
    instead. The first start is the test that the keyboard types."""
    def sendkey(name):
        key(r, 0, USAGE[name])

    def type_line(text, enter=True):
        for c in text:
            key(r, SHIFT if c.isupper() else 0, USAGE[c.lower()])
        if enter:
            key(r, 0, USAGE["ret"])

    q.sendkey = sendkey
    q.type_line = type_line


def lines(log, pattern):
    return re.findall(pattern, log)


def main():
    print("--- USB mice and keyboards that behave like real ones ---")
    reason = no64()
    if reason:
        print("SKIPPED: " + reason)
        return summary()
    work = tempfile.mkdtemp()
    try:
        composite(work)
        plugged_later(work)
    finally:
        shutil.rmtree(work, ignore_errors=True)
    return summary()


def composite(work):
    dev = mouse_with_keys()
    r = Redir(dev)
    q = Qemu(KERNEL, INITRD, serial=os.path.join(work, "a.log"),
             no_i8042=True, qemu="qemu-system-x86_64",
             devices=["-device", "qemu-xhci,id=xhci", *r.qemu_args(0)])
    typing_through(q, r)
    try:
        check("a machine whose only mouse and keyboard is the one USB "
              "device comes up to the desktop - the first start typed "
              "on that keyboard", q.wait_desktop())
        log = q.serial()
        check("the kernel's log describes the device: its ids and both "
              "of its interfaces",
              "1209:0001" in log and
              "interface 0 (alternate 0): class 3/1/1" in log and
              "interface 1 (alternate 0): class 3/1/2" in log)
        check("and says the mouse refused SET_IDLE (request 21 a on "
              "interface 1)",
              re.search(r"request 21 a \(value 0, index 1\): STALL", log))
        # The firmware enumerates the device too, and first: what counts
        # is what the kernel asked after it reset it
        asked = dev.since_reset()
        idle = asked.index((0x21, 0x0A, 0, 1)) \
            if (0x21, 0x0A, 0, 1) in asked else -1
        check("after the refusal endpoint zero still works: the mouse "
              "interface was put in the boot protocol after it",
              idle >= 0 and (0x21, 0x0B, 0, 1) in asked[idle + 1:])
        check("the mouse interface of a device whose first interface is a "
              "keyboard's is driven as a mouse",
              re.search(r"A USB mouse \(HID, xHCI\) on port \d+, "
                        r"interface 1, endpoint 2", log))
        check("its keyboard interface as a keyboard",
              re.search(r"A USB keyboard \(HID, xHCI\) on port \d+, "
                        r"endpoint 1", log))
        check("the mouse endpoint is configured with its own 16-byte "
              "packets, not cut to 8",
              re.search(r"interrupt endpoint 2 IN, 16 bytes, interval 1 "
                        r"\(2\^3 x 125 us\): configured", log))

        deadline = time.time() + 20
        while not (r.reading(1) and r.reading(2)) and time.time() < deadline:
            time.sleep(0.3)
        check("both interrupt endpoints are being read",
              r.reading(1) and r.reading(2))

        w, h = q.size()
        home(r, w, h)
        move(r, 300, 200)
        check("the pointer is where the device's mouse took it (~300,201)",
              q.wait_pixel(300, 201, WHITE))

        key(r, 0x08)                             # the left Windows key
        time.sleep(1.0)
        _, _, at = q.screen_raw()
        check("the Windows key on the device's keyboard interface opens "
              "the menu",
              near(at(MENU_X0 + 8, menu_y(MENU_ITEMS[0])),
                   theme("dark")["accent"], 6))
        key(r, 0, 0x29)                          # Escape closes it

        # --- a transfer that fails, once ------------------------------
        r.fail(2, STALL)
        time.sleep(0.5)
        move(r, 150, 80)
        check("after a STALL on the mouse's endpoint the pointer still "
              "follows it (~450,281)", q.wait_pixel(450, 281, WHITE))
        check("the endpoint's halt was cleared in the device too "
              "(CLEAR_FEATURE ENDPOINT_HALT, 82)",
              (0x02, 0x01, 0, 0x82) in dev.since_reset())
        r.fail(2, BABBLE)
        time.sleep(0.5)
        move(r, -150, -80)
        check("and after a babble too (~300,201)",
              q.wait_pixel(300, 201, WHITE))
        log = q.serial()
        check("both failures are in the log, each with the endpoint "
              "started again",
              re.search(r"endpoint 2 IN: STALL[^\n]*starting it again", log)
              and re.search(r"endpoint 2 IN: babble[^\n]*starting it again",
                            log))

        # --- out, and in again ----------------------------------------
        before = len(lines(q.serial(), r"A USB mouse \(HID"))
        r.pull_out()
        q.wait_serial("the mouse in socket", timeout=20)
        log = q.serial()
        check("pulled out, the device's mouse and keyboard are both let go",
              "the mouse in socket" in log and "the keyboard in socket" in log)
        time.sleep(1.5)
        r.plug_in()
        deadline = time.time() + 30
        while len(lines(q.serial(), r"A USB mouse \(HID")) <= before and \
                time.time() < deadline:
            time.sleep(0.3)
        check("pushed in again, it is greeted again",
              len(lines(q.serial(), r"A USB mouse \(HID")) > before)
        deadline = time.time() + 20
        while not r.reading(2) and time.time() < deadline:
            time.sleep(0.3)
        move(r, 150, 80)
        check("and its pointer moves again (~450,281)",
              q.wait_pixel(450, 281, WHITE))
    finally:
        q.close()
        r.close()


def plugged_later(work):
    dev = mouse_with_keys()
    r = Redir(dev)
    q = Qemu(KERNEL, INITRD, append=TEXT_MODE,
             serial=os.path.join(work, "b.log"), no_i8042=True,
             qemu="qemu-system-x86_64",
             devices=["-device", "qemu-xhci,id=xhci", *r.qemu_args(0)])
    try:
        q.wait_serial("thread64>", timeout=90)
        q.wait_serial("A USB mouse", timeout=30)
        time.sleep(2)
        # No PS/2 and no keyboard: the only way to type is a keyboard
        # plugged in now, and greeted now
        q.cmd({"execute": "device_add",
               "arguments": {"driver": "usb-kbd", "id": "latekbd",
                             "bus": "xhci.0"}})
        deadline = time.time() + 30
        while q.serial().count("A USB keyboard (HID") < 2 and \
                time.time() < deadline:
            time.sleep(0.3)
        check("a keyboard plugged into the running machine is greeted",
              q.serial().count("A USB keyboard (HID") >= 2)
        said = q.command("devices", "thread64>", timeout=30)
        check("and typing on it works: 'devices' ran",
              "usb socket" in said)
        check("the device with both a keyboard and a mouse is listed as "
              "both ('%s')" % next((l.strip() for l in said.splitlines()
                                   if "1209:0001" in l), "not listed"),
              re.search(r"1209:0001\s+USB keyboard and mouse - working "
                        r"\(usbkbd\)", said))

        before = q.serial().count("A USB mouse (HID")
        q.cmd({"execute": "device_add",
               "arguments": {"driver": "usb-mouse", "id": "latemouse",
                             "bus": "xhci.0"}})
        deadline = time.time() + 30
        while q.serial().count("A USB mouse (HID") <= before and \
                time.time() < deadline:
            time.sleep(0.3)
        check("a mouse plugged into the running machine is greeted",
              q.serial().count("A USB mouse (HID") > before)

        q.cmd({"execute": "device_del", "arguments": {"id": "latekbd"}})
        q.wait_serial("the keyboard in socket", timeout=20)
        check("the keyboard pulled out is let go",
              "the keyboard in socket" in q.serial())
        time.sleep(1.5)
        q.cmd({"execute": "device_add",
               "arguments": {"driver": "usb-kbd", "id": "latekbd2",
                             "bus": "xhci.0"}})
        deadline = time.time() + 30
        while q.serial().count("A USB keyboard (HID") < 3 and \
                time.time() < deadline:
            time.sleep(0.3)
        said = q.command("devices", "thread64>", timeout=30)
        check("and one plugged in after it types again",
              "usb socket" in said)
    finally:
        q.close()
        r.close()


if __name__ == "__main__":
    sys.exit(main())
