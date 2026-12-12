#!/usr/bin/env python3
"""ThreadOS smoke test: the e1000 network card (Intel 82540EM).

Until now the system had one card and that could be seen in every line
that needed a MAC address. Now above the drivers stands the netdev layer
- the same thing blk.c does for disks - and which driver answered is a
matter of the boot.

The e1000 is built completely differently from the RTL8139: its
registers are in memory instead of in I/O ports, and the traffic goes
through two descriptor rings instead of one ring of bytes. For ARP and
IP that means nothing at all, and that is exactly what we check: the
same network code, the same path for a packet, a different card
underneath.

We check both directions of traffic - receiving with no reception
means nothing, and sending with no answer proves nothing beyond that
something went out on the wire. The card's registers lie high up and
have to be added to the kernel's mapping, which is the only thing in
this driver that depends on the processor mode.
"""

import os
import re
import shutil
import subprocess
import sys
import tempfile
import time

sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
from ptest import *          # noqa: F401,F403
from ptest import check, summary, make_iso64, no64


def wait_shell(q, timeout=90):
    """The first console's prompt. The other three consoles print theirs
    earlier, so the first 'thread64>' on the port does not mean the
    shell the keyboard talks to is there - and a command waiting for the
    prompt after it would take the first console's for its own."""
    deadline = time.time() + timeout
    while time.time() < deadline:
        out = q.serial()
        at = out.find("Commands:")
        if at >= 0 and "thread64>" in out[at:]:
            return out
        time.sleep(0.3)
    raise RuntimeError("timeout: the first console's shell never came up")


def main():
    print("--- the e1000 card ---")
    reason = no64()
    if reason:
        print("SKIPPED: " + reason)
        return summary()

    d = tempfile.mkdtemp()
    iso = tempfile.mktemp(suffix=".iso")
    slog64 = tempfile.mktemp(suffix=".log")
    try:
        check("the disc with the 64-bit kernel builds", make_iso64(d, iso))
        if not os.path.exists(iso):
            return summary()

        http_port, http_stop = start_http_server()
        q64 = Qemu(KERNEL, INITRD, cdrom=iso, serial=slog64, nic="e1000",
                   qemu="qemu-system-x86_64")
        try:
            start = q64.wait_serial_line("Network:", timeout=90)
            check("the kernel finds the e1000 card and says which it is",
                  re.search(r"Network: e1000 ([0-9a-f]+:){5}", start) is not None)

            lease = q64.wait_serial_line("DHCP: granted", timeout=40)
            check("DHCP over the e1000 granted an address",
                  "granted 10.0.2.15" in lease)

            wait_shell(q64)
            # The prompt comes after the whole answer, so waiting for it
            # never reads half a line
            ifc = q64.command("ifconfig", "thread64>", timeout=20)
            check("ifconfig names the card", "eth0  e1000, MAC" in ifc)

            # ICMP: slirp's gateway answers, so the frame really went
            # out and really came back
            pong = q64.command("ping 10.0.2.2", "--- statistics:",
                                 timeout=40, line=True)
            check("ping over the e1000: every packet came back",
                  "sent 3, received 3" in pong)

            # From the gateway's entry to the prompt after it: the
            # prompt after ping's last line may still be on its way
            arp = q64.to_prompt("arp", "10.0.2.2", timeout=20)
            check("the ARP table knows the gateway's hardware address",
                  re.search(r"10\.0\.2\.2\s+([0-9a-f]+:){5}", arp)
                  is not None)

            page = q64.command("run httpget 10.0.2.2 %d /" % http_port,
                                 "exit code", timeout=60)
            check("TCP from ring 3 over the e1000: an HTTP 200 answer "
                  "with the whole content",
                  "[httpget] HTTP 200" in page and
                  "ThreadOS TCP works" in page)

            # From its first line to the prompt after it: the end of
            # httpget's last line, and its prompt, may still be coming
            count = q64.to_prompt("ifconfig", "eth0  ", timeout=20)
            m = re.search(r"RX (\d+) packets, TX (\d+) packets", count)
            check("the counters show traffic both ways",
                  m is not None and int(m.group(1)) > 10
                  and int(m.group(2)) > 10)
        finally:
            q64.close()
            http_stop()
    finally:
        shutil.rmtree(d, ignore_errors=True)
        for f in (iso, slog64):
            if os.path.exists(f):
                os.unlink(f)

    return summary()


if __name__ == "__main__":
    sys.exit(main())
