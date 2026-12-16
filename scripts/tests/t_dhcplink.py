#!/usr/bin/env python3
"""ThreadOS smoke test: DHCP that does not give up.

The first laptop this ran on was switched on with its cable in, asked
for an address once, got no answer in time and settled for the
fallback address 10.0.2.15 - and then never asked again: the network
was dead until a restart, and the bar said "Address: 10.0.2.15" as if
all were well. A real network answers later than QEMU's does - the
card's PHY agrees a speed for seconds, a switch port waits before it
forwards - so asking once at boot is not enough.

Here the system keeps asking. Each machine is on a slirp network of
its own, 192.168.76.0/24, so that an address it was given (.15 there)
cannot be mistaken for the fallback one:

  the cable out at boot (QEMU's link down before the first instruction):
  the fallback address after a while, and no lease; the cable in: the
  system sees it, asks, and gets 192.168.76.15 - 'ifconfig' says so,
  and the gateway answers a ping. Out and in again: asked again.

  the same on an e1000 card, whose link is read from another register

  a cable in, and nothing on the other end answering: the fallback
  address, and the system asking again (it says how many frames the
  card sent and received, which is how a card that cannot receive is
  told from a network that does not answer). A DHCP server put on the
  wire later - a router switched on after the laptop - is found.

  'dmesg cable' in the shell prints the kernel's lines about the cable
  and nothing else - a laptop has no serial port to read them on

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

NET = ",net=192.168.76.0/24"
LEASE = "192.168.76.15"
GATEWAY = "192.168.76.2"
FALLBACK = "10.0.2.15"


def link(q, up, name="n0"):
    q.cmd({"execute": "set_link", "arguments": {"name": name, "up": up}})


def wait_count(q, text, n, timeout):
    """Until 'text' is on the serial port 'n' times; how many it was"""
    deadline = time.time() + timeout
    while q.serial().count(text) < n and time.time() < deadline:
        time.sleep(0.3)
    return q.serial().count(text)


def unplugged_at_boot(work, nic, also_dmesg):
    print("--- the cable out at boot, then in (%s) ---" % nic)
    # -S: stopped before the first instruction, so that the cable is out
    # before the system ever looks at it
    q = Qemu(KERNEL, INITRD, append=TEXT_MODE, nic=nic, slirp=NET,
             serial=os.path.join(work, nic + ".log"),
             qemu="qemu-system-x86_64", devices=["-S"])
    try:
        link(q, False)
        q.cmd({"execute": "cont"})
        q.wait_serial("thread64>", timeout=90)
        q.wait_serial_line("DHCP: no cable, using the fallback address",
                           timeout=40)
        said = q.serial()
        check("with no cable the fallback address is taken, and the log "
              "says why", "[net] DHCP: no cable, using the fallback address "
              + FALLBACK + " until one is connected" in said)
        check("and no lease is claimed", "DHCP: granted" not in said)

        link(q, True)
        got = wait_count(q, "[net] DHCP: granted " + LEASE, 1, 40)
        said = q.serial()
        check("the cable plugged in is seen", "[net] the cable is connected"
              in said)
        check("and DHCP asked again: %s is the address now" % LEASE, got == 1)

        ifc = q.command("ifconfig", "RX ", timeout=25, line=True)
        check("ifconfig shows the lease, not the fallback",
              "IP " + LEASE in ifc and "gateway " + GATEWAY in ifc)
        seen = len(q.serial())
        q.type_line("ping " + GATEWAY)
        pong = q.wait_serial_line("--- statistics", timeout=40)[seen:]
        m = re.search(r"--- statistics: sent (\d+), received (\d+)", pong)
        check("the gateway answers a ping" + (" (%s/%s)" % (m.group(2),
                                                            m.group(1))
                                               if m else ""),
              m is not None and int(m.group(2)) >= 1)

        link(q, False)
        q.wait_serial("[net] the cable was pulled out", timeout=20)
        check("a cable pulled out is seen",
              "[net] the cable was pulled out" in q.serial())
        link(q, True)
        got = wait_count(q, "[net] DHCP: granted " + LEASE, 2, 40)
        check("and one plugged in again is asked on again (%d leases)" % got,
              got == 2
              and q.serial().count("[net] the cable is connected") == 2)

        if also_dmesg:
            out = q.command("run dmesg CABLE", "[dmesg] done, exit code",
                            timeout=30)
            lines = [ln.strip() for ln in out.replace("\r", "").split("\n")]
            # A message can land on the line after the shell's prompt
            # ("thread64> [net] ..."), and the log keeps it there
            net = [ln[ln.index("[net]"):] for ln in lines if "[net]" in ln]
            check("dmesg prints the kernel's lines that name the cable, "
                  "in any case (%d)" % len(net),
                  net.count("[net] the cable is connected") == 2
                  and net.count("[net] the cable was pulled out") == 1
                  and any(ln.startswith("[net] DHCP: no cable") for ln in net))
            check("and none that do not",
                  not any("granted" in ln for ln in lines))
            out = q.command("run dmesg", "[dmesg] done, exit code",
                            timeout=30)
            check("without a word it prints the whole log, from the start "
                  "of the boot",
                  "[net] DHCP: granted " + LEASE in out
                  and "thread64" in out.split("[dmesg]")[0])
    finally:
        q.close()


def nobody_answers(work):
    print("--- a cable in, nobody answering, a server later ---")
    # The card on a hub of its own: a cable to a switch with nothing on
    # it. Slirp (n0, made by Qemu) stands apart, until it is joined to
    # the hub - the router switched on
    q = Qemu(KERNEL, INITRD, append=TEXT_MODE, nic=None, slirp=NET,
             serial=os.path.join(work, "lonely.log"),
             qemu="qemu-system-x86_64",
             devices=["-netdev", "hubport,id=wire,hubid=7",
                      "-device", "rtl8139,netdev=wire"])
    try:
        q.wait_serial("thread64>", timeout=90)
        first = q.wait_serial_line("DHCP: no answer, using the fallback",
                                   timeout=60)
        line = next(ln for ln in first.split("\n")
                    if "DHCP: no answer, using the fallback" in ln)
        m = re.search(r"the card has sent (\d+) frames and received (\d+)",
                      line)
        check("no answer: the fallback address, and the frames counted "
              "('%s')" % line.strip(),
              ("using the fallback address " + FALLBACK) in line
              and m is not None and int(m.group(1)) >= 1
              and "asking again in 5 s" in line)
        got = wait_count(q, "[net] DHCP: no answer (", 1, 40)
        check("and it asks again, and again (%d)" % (got + 1), got >= 1)
        check("waiting longer between tries",
              "asking again in 10 s" in q.serial())

        # The router comes up: slirp joined to the wire
        q.cmd({"execute": "netdev_add",
               "arguments": {"type": "hubport", "id": "router",
                             "hubid": 7, "netdev": "n0"}})
        got = wait_count(q, "[net] DHCP: granted " + LEASE, 1, 60)
        check("a server that answers later is found: " + LEASE, got == 1)
        ifc = q.command("ifconfig", "RX ", timeout=25, line=True)
        check("and the fallback address is gone", "IP " + LEASE in ifc)
    finally:
        q.close()


def main():
    work = tempfile.mkdtemp()
    unplugged_at_boot(work, "rtl8139", True)
    unplugged_at_boot(work, "e1000", False)
    nobody_answers(work)
    return summary()


if __name__ == "__main__":
    sys.exit(main())
