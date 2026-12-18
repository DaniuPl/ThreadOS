#!/usr/bin/env python3
"""ThreadOS smoke test: the network goes over another card when the
cable has none to give.

A laptop has a cable card and a radio, and often a USB card in its
docking station. The first laptop this ran on had joined its Wi-Fi and
still had no network: everything was sent down the cable card, which
had no cable in it. Now the machine's own card is used while its cable
works; with the cable out for a few seconds, or a cable that gets no
answer from DHCP, the network goes over Wi-Fi once it has joined a
network, else over a USB card - and back to the own card when a cable
is plugged in (kernel/netdev.c, netdev_choose).

QEMU has no Wi-Fi card, so the other card here is a USB one (usb-net,
RNDIS), on a network of its own: the cable card's is 192.168.76.0/24,
the USB card's 192.168.77.0/24, so an address says which card got it.
Wi-Fi takes the same road; tests/hw/iwl_model.c checks that its frames
come up under its own card's number.

  the cable out at boot: the USB card takes over, and DHCP gives
  192.168.77.15 - 'ifconfig' names the card, and its gateway answers a
  ping; the cable in: back to the RTL8139 and 192.168.76.15; out again:
  the USB card again

  a cable to a switch with nothing on it: DHCP gets no answer through
  the RTL8139, and the USB card takes over; the cable pulled out and
  plugged in again (by then the switch has a DHCP server on it): the
  RTL8139 is tried again, and gets 192.168.76.15

  the bar's network card says which card is in use

  the first start's network step, with the USB card's lease: its
  cable row says no cable is in, not "connected"

Run on its own or through scripts/run_tests.py.
"""

import os
import re
import sys
import tempfile
import time

sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
from ptest import *          # noqa: F401,F403
from ptest import check, summary

WIRE_NET = ",net=192.168.76.0/24"
WIRE_LEASE, WIRE_GW = "192.168.76.15", "192.168.76.2"
USB_LEASE, USB_GW = "192.168.77.15", "192.168.77.2"
TO_USB = "[net] the cable is not connected: the network goes over USB (RNDIS)"
BACK = "[net] the network goes over RTL8139 again"
USB_CARD = ["-netdev", "user,id=n1,net=192.168.77.0/24",
            "-device", "qemu-xhci,id=xhci",
            "-device", "usb-net,bus=xhci.0,netdev=n1"]


def link(q, up, name="n0"):
    q.cmd({"execute": "set_link", "arguments": {"name": name, "up": up}})


def wait_count(q, text, n, timeout):
    """Until 'text' is on the serial port 'n' times; how many it was"""
    deadline = time.time() + timeout
    while q.serial().count(text) < n and time.time() < deadline:
        time.sleep(0.3)
    return q.serial().count(text)


def over(q, card, lease, gw):
    """'ifconfig' names the card and the lease; the gateway answers"""
    ifc = q.command("ifconfig", "RX ", timeout=25, line=True)
    named = ("eth0  %s, MAC" % card) in ifc
    leased = ("IP " + lease) in ifc and ("gateway " + gw) in ifc
    seen = len(q.serial())
    q.type_line("ping " + gw)
    # this ping's statistics: the last one's are on the port as well
    pong = q.wait_after(seen, "--- statistics", 40, True)
    m = re.search(r"--- statistics: sent (\d+), received (\d+)", pong)
    return named, leased, m is not None and int(m.group(2)) >= 1


def cable_out_at_boot(work):
    print("--- the cable out at boot, a USB card beside it ---")
    q = Qemu(KERNEL, INITRD, append=TEXT_MODE, nic="rtl8139",
             slirp=WIRE_NET, serial=os.path.join(work, "a.log"),
             qemu="qemu-system-x86_64", devices=["-S", *USB_CARD])
    try:
        link(q, False)
        q.cmd({"execute": "cont"})
        q.wait_serial("thread64>", timeout=90)
        q.wait_serial(TO_USB, timeout=40)
        got = wait_count(q, "[net] DHCP: granted " + USB_LEASE, 1, 40)
        check("with the cable out the USB card takes over, and DHCP "
              "answers through it: " + USB_LEASE, got == 1)
        named, leased, pong = over(q, "USB (RNDIS)", USB_LEASE, USB_GW)
        check("ifconfig names the USB card and its lease", named and leased)
        check("and its gateway answers a ping", pong)

        link(q, True)
        q.wait_serial(BACK, timeout=30)
        got = wait_count(q, "[net] DHCP: granted " + WIRE_LEASE, 1, 40)
        check("the cable plugged in: back to the RTL8139, and " + WIRE_LEASE,
              got == 1)
        named, leased, pong = over(q, "RTL8139", WIRE_LEASE, WIRE_GW)
        check("ifconfig names the RTL8139 and its lease", named and leased)
        check("and the cable's gateway answers a ping", pong)

        link(q, False)
        got = wait_count(q, "[net] DHCP: granted " + USB_LEASE, 2, 60)
        check("the cable out again: the USB card again (%d leases)" % got,
              got == 2 and q.serial().count(TO_USB) == 2)
        named, leased, pong = over(q, "USB (RNDIS)", USB_LEASE, USB_GW)
        check("and the network works through it", named and leased and pong)
    finally:
        q.close()


def nobody_answers(work):
    print("--- a cable to a switch with nothing on it ---")
    # The RTL8139 on a hub of its own: a cable to a switch with no
    # router. Slirp (n0) stands apart until it is joined to the hub.
    q = Qemu(KERNEL, INITRD, append=TEXT_MODE, nic=None, slirp=WIRE_NET,
             serial=os.path.join(work, "b.log"),
             qemu="qemu-system-x86_64",
             devices=["-netdev", "hubport,id=wire,hubid=7",
                      "-device", "rtl8139,netdev=wire", *USB_CARD])
    try:
        q.wait_serial("thread64>", timeout=90)
        q.wait_serial("[net] RTL8139 got no answer from DHCP: the network "
                      "goes over USB (RNDIS)", timeout=60)
        got = wait_count(q, "[net] DHCP: granted " + USB_LEASE, 1, 40)
        check("no answer through the cable: the USB card takes over, and "
              "gets " + USB_LEASE, got == 1)
        named, leased, pong = over(q, "USB (RNDIS)", USB_LEASE, USB_GW)
        check("and the network works through it", named and leased and pong)

        # A router on the switch now; nothing tries the cable again
        # until it is plugged in again
        q.cmd({"execute": "netdev_add",
               "arguments": {"type": "hubport", "id": "router",
                             "hubid": 7, "netdev": "n0"}})
        link(q, False, "wire")
        time.sleep(3)
        link(q, True, "wire")
        q.wait_serial(BACK, timeout=30)
        got = wait_count(q, "[net] DHCP: granted " + WIRE_LEASE, 1, 40)
        check("the cable plugged in again: the RTL8139 is tried again, and "
              "gets " + WIRE_LEASE, got == 1)
    finally:
        q.close()


def on_the_bar(work):
    print("--- the bar says which card is in use ---")
    disk = os.path.join(work, "disk.img")
    with open(disk, "wb") as f:
        f.truncate(16 * 1024 * 1024)
    q = Qemu(KERNEL, INITRD, disk, nic="rtl8139", slirp=WIRE_NET,
             serial=os.path.join(work, "c.log"), devices=["-S", *USB_CARD])
    try:
        link(q, False)
        q.cmd({"execute": "cont"})
        check("the desktop came up", q.wait_desktop())
        q.mouse_home()
        wait_count(q, "[net] DHCP: granted " + USB_LEASE, 1, 60)
        net_x = bar_show_x() - BAR_ITEM_GAP - STAT_W
        dark = theme("dark")
        x = net_x + STAT_W // 2 - STAT_CARD_W // 2
        x = max(6, min(x, SCREEN_W - 6 - STAT_CARD_W))
        top = BAR_H + 6 + STAT_PAD
        got = []
        for _ in range(20):
            q.mouse_goto(220, BAR_H // 2)
            time.sleep(0.5)
            q.click(net_x + STAT_W // 2, BAR_H // 2)
            q.mouse_goto(220, BAR_H // 2)
            time.sleep(1)
            shot = q.screen_raw()
            at = shot[2]
            got = [q.read_ui(x + STAT_PAD,
                             ui_font_baseline_in(UI_PX, top + i * STAT_ROW,
                                                 STAT_ROW),
                             STAT_CARD_W - 2 * STAT_PAD, px=UI_PX,
                             face="bold" if i == 0 else "sans",
                             fg=dark["menu_text"], screen=shot,
                             under=lambda xx, yy, r=top + i * STAT_ROW:
                             at(xx, r + 1))
                   for i in range(5)]
            if got[4] == "Address: " + USB_LEASE:
                break
            q.click(300, 300)              # put away, to open again
        check("the card names the own card, its cable, and the card in "
              "use (%s)" % got,
              got[1:4] == ["Wired: RTL8139", "Cable: not connected",
                           "In use: USB (RNDIS)"])
        check("with the USB card's lease", got[4] == "Address: " + USB_LEASE)
    finally:
        q.close()


def at_first_start(work):
    print("--- the first start's network step ---")
    disk = os.path.join(work, "fresh.img")
    with open(disk, "wb") as f:
        f.truncate(16 * 1024 * 1024)
    sw, sh = 1440, 900
    q = Qemu(KERNEL, INITRD, disk, nic="rtl8139", slirp=WIRE_NET,
             serial=os.path.join(work, "d.log"), edid=(sw, sh),
             devices=["-S", *USB_CARD])
    try:
        link(q, False)
        q.cmd({"execute": "cont"})
        q.wait_serial("The desktop is starting", timeout=90)
        check("a fresh disk starts in the first start",
              q.wait_welcome_heading("Welcome to ThreadOS", "hero",
                                     timeout=60))
        got = wait_count(q, "[net] DHCP: granted " + USB_LEASE, 1, 60)
        check("the USB card has the network meanwhile", got == 1)
        q.sendkey("ret")
        check("the second step: a network",
              q.wait_welcome_heading("Connect to a network", timeout=15))

        # The cable's row, where t_welcome reads it: the USB card's
        # link and lease are not a cable's
        def M(name):
            return welcome_measure(name, sw, sh)
        x, y = (sw - M("WZ_NET_W")) // 2, M("WZ_TOP")
        px = M("WZ_ROW_PX")
        base = ui_font_baseline_in(px, y, M("WZ_NET_CABLE"))
        want = "Cable: nothing plugged in"
        wd = ui_text_width(want, px, "inter")
        got = ""
        deadline = time.time() + 20
        while want not in got and time.time() < deadline:
            got = q.find_ui(x + 50 - 4, x + 50 + wd + 12, base, px=px,
                            face="inter", fg=welcome_rgb("C_QUIET"))
            time.sleep(0.5)
        check("the cable's row says no cable is in (%r)" % got, want in got)
    finally:
        q.close()


def main():
    work = tempfile.mkdtemp()
    cable_out_at_boot(work)
    nobody_answers(work)
    on_the_bar(work)
    at_first_start(work)
    return summary()


if __name__ == "__main__":
    sys.exit(main())
