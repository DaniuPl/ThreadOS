#!/usr/bin/env python3
"""ThreadOS smoke test: a router that answers DHCP to the address it offers.

On a laptop with its cable in, ThreadOS asked for an address again and
again and took the fallback one: the card sent and received frames,
the link was up at 1000 Mb/s, and no answer was ever taken. The system
asks for its answers by broadcast (the flag in the request), but RFC
2131 lets a server send them to the client's MAC and the address it is
offering, and routers do that whatever the client asks. The stack took
only IPv4 for its own address or for everybody's, and an address it
had not got yet was neither: every OFFER was thrown away. QEMU's own
network always answers by broadcast, so no test saw it.

Here the card's only cable leads to this test, which plays the router:
192.168.77.1, handing out 192.168.77.50, frame by frame over a socket.

  at first the router does not answer DHCP: for each request it sends
  an ARP question, a UDP datagram to the card's MAC for another
  address (192.168.77.99), and a broadcast of neither kind (0x8899, a
  switch's loop check). The system takes the fallback address and
  says what it received: the ARP, and IPv4 for other addresses, with
  the last one's addresses and ports - what tells, from a laptop's
  screen, answers that come and are not taken from none coming at all
  - and the last frame of another kind, by its type and addresses

  then it answers, to the card's MAC and 192.168.77.50, with the
  broadcast flag of the request set and ignored: the lease is taken,
  ifconfig shows it, and the router answers a ping

Run on its own or through scripts/run_tests.py.
"""

import os
import re
import socket
import struct
import sys
import tempfile
import threading
import time

sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
from ptest import *          # noqa: F401,F403
from ptest import check, summary

GUEST_MAC = bytes.fromhex("525400123456")      # QEMU's first card
ROUTER_MAC = bytes.fromhex("525400aabb01")
ROUTER = bytes([192, 168, 77, 1])
LEASE = bytes([192, 168, 77, 50])
ELSEWHERE = bytes([192, 168, 77, 99])
MASK = bytes([255, 255, 255, 0])
MAGIC = bytes([0x63, 0x82, 0x53, 0x63])


def dotted(b):
    return ".".join(str(x) for x in b)


def inet_sum(data):
    if len(data) % 2:
        data += b"\0"
    s = sum(struct.unpack("!%dH" % (len(data) // 2), data))
    while s >> 16:
        s = (s & 0xFFFF) + (s >> 16)
    return ~s & 0xFFFF


def ip_packet(proto, src, dst, payload):
    hdr = struct.pack("!BBHHHBBH4s4s", 0x45, 0, 20 + len(payload), 0x4242,
                      0, 64, proto, 0, src, dst)
    return hdr[:10] + struct.pack("!H", inet_sum(hdr)) + hdr[12:] + payload


def udp_packet(src, sport, dst, dport, data):
    seg = struct.pack("!HHHH", sport, dport, 8 + len(data), 0) + data
    pseudo = src + dst + struct.pack("!BBH", 0, 17, len(seg))
    c = inet_sum(pseudo + seg) or 0xFFFF
    seg = seg[:6] + struct.pack("!H", c) + seg[8:]
    return ip_packet(17, src, dst, seg)


def ethernet(dst, payload, kind=0x0800):
    return dst + ROUTER_MAC + struct.pack("!H", kind) + payload


def arp(op, sha, spa, tha, tpa):
    return struct.pack("!HHBBH6s4s6s4s", 1, 0x0800, 6, 4, op, sha, spa,
                       tha, tpa)


def dhcp_options(pkt):
    """The options of a BOOTP packet, as {code: bytes}"""
    out = {}
    i = 240
    while i < len(pkt):
        code = pkt[i]
        if code == 255:
            break
        if code == 0:
            i += 1
            continue
        n = pkt[i + 1]
        out[code] = pkt[i + 2:i + 2 + n]
        i += 2 + n
    return out


class Router:
    """The test's end of the card's cable"""

    def __init__(self):
        self.sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        self.sock.bind(("127.0.0.1", 0))
        self.theirs = self.sock.getsockname()[1]
        probe = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        probe.bind(("127.0.0.1", 0))
        self.ours = probe.getsockname()[1]
        probe.close()                  # QEMU binds it
        self.answering = False
        self.discovers = 0
        self.flags = []                # each request's broadcast flag
        self.offers = self.acks = self.pongs = 0
        self.running = True
        threading.Thread(target=self._serve, daemon=True).start()

    def send(self, frame):
        self.sock.sendto(frame, ("127.0.0.1", self.ours))

    def _serve(self):
        self.sock.settimeout(0.5)
        while self.running:
            try:
                f, _ = self.sock.recvfrom(65536)
            except socket.timeout:
                continue
            except OSError:
                return
            try:
                self._frame(f)
            except (IndexError, struct.error):
                pass

    def _frame(self, f):
        kind = struct.unpack("!H", f[12:14])[0]
        if kind == 0x0806:
            op, sha, spa, tpa = (struct.unpack("!H", f[20:22])[0], f[22:28],
                                 f[28:32], f[38:42])
            if op == 1 and tpa == ROUTER:
                self.send(ethernet(sha, arp(2, ROUTER_MAC, ROUTER, sha, spa),
                                   0x0806))
            return
        if kind != 0x0800:
            return
        ip = f[14:]
        ihl = (ip[0] & 15) * 4
        proto, src, dst = ip[9], ip[12:16], ip[16:20]
        body = ip[ihl:]
        if proto == 1 and dst == ROUTER and body[0] == 8:
            reply = b"\0\0\0\0" + body[4:]
            reply = reply[:2] + struct.pack("!H", inet_sum(reply)) + reply[4:]
            self.send(ethernet(f[6:12], ip_packet(1, ROUTER, src, reply)))
            self.pongs += 1
        elif proto == 17 and struct.unpack("!HH", body[:4]) == (68, 67):
            self._dhcp(body[8:])

    def _dhcp(self, pkt):
        if pkt[0] != 1 or pkt[236:240] != MAGIC:
            return
        xid, flags, chaddr = pkt[4:8], struct.unpack("!H", pkt[10:12])[0], \
            pkt[28:34]
        kind = dhcp_options(pkt).get(53, b"\0")[0]
        self.flags.append(bool(flags & 0x8000))
        if kind == 1:
            self.discovers += 1
        if not self.answering:
            if kind == 1:
                # Traffic that is not an answer: a question and a
                # datagram for someone else, both to the card's MAC
                self.send(ethernet(b"\xff" * 6,
                                   arp(1, ROUTER_MAC, ROUTER, b"\0" * 6,
                                       LEASE), 0x0806))
                self.send(ethernet(chaddr, udp_packet(ROUTER, 5353,
                                                      ELSEWHERE, 9999,
                                                      b"not for you")))
                self.send(ethernet(b"\xff" * 6, b"\x23" + b"\0" * 45,
                                   0x8899))
            return
        if kind not in (1, 3):
            return
        reply_kind = 2 if kind == 1 else 5
        opts = (bytes([53, 1, reply_kind]) + bytes([54, 4]) + ROUTER
                + bytes([51, 4]) + struct.pack("!I", 3600)
                + bytes([1, 4]) + MASK + bytes([3, 4]) + ROUTER
                + bytes([6, 4]) + ROUTER + bytes([255]))
        bootp = (struct.pack("!BBBB", 2, 1, 6, 0) + xid
                 + struct.pack("!HH", 0, flags) + b"\0" * 4 + LEASE + ROUTER
                 + b"\0" * 4 + chaddr + b"\0" * 10 + b"\0" * 192 + MAGIC
                 + opts)
        # To the card's MAC and the address offered - not by broadcast,
        # whatever the flag says
        self.send(ethernet(chaddr, udp_packet(ROUTER, 67, LEASE, 68, bootp)))
        if reply_kind == 2:
            self.offers += 1
        else:
            self.acks += 1

    def close(self):
        self.running = False
        self.sock.close()


def main():
    work = tempfile.mkdtemp()
    router = Router()
    q = Qemu(KERNEL, INITRD, append=TEXT_MODE, nic=None,
             serial=os.path.join(work, "serial.log"),
             qemu="qemu-system-x86_64",
             devices=["-netdev", "dgram,id=wire,local.type=inet,"
                      "local.host=127.0.0.1,local.port=%d,remote.type=inet,"
                      "remote.host=127.0.0.1,remote.port=%d"
                      % (router.ours, router.theirs),
                      "-device", "rtl8139,netdev=wire"])
    try:
        print("--- the router does not answer DHCP yet ---")
        q.wait_serial("thread64>", timeout=90)
        out = q.wait_serial_line("DHCP: no answer, using the fallback",
                                 timeout=60)
        line = next(ln for ln in out.split("\n")
                    if "DHCP: no answer, using the fallback" in ln).strip()
        print("    " + line)
        check("the requests reached the router (%d)" % router.discovers,
              router.discovers >= 1)
        m = re.search(r"received (\d+): (\d+) ARP, (\d+) IPv4, (\d+) of "
                      r"other kinds; (\d+) IPv4 for other addresses", line)
        check("with no answer the log says what came in: ARP, and IPv4 "
              "for other addresses",
              m is not None and int(m.group(2)) >= 1
              and int(m.group(5)) >= 1 and int(m.group(3)) >= int(m.group(5)))
        check("and the last of those, by its addresses and ports",
              "the last from %s to %s, UDP 5353 to 9999"
              % (dotted(ROUTER), dotted(ELSEWHERE)) in line)
        check("and the last frame of another kind, by its type and "
              "addresses",
              m is not None and int(m.group(4)) >= 1 and
              "the last of another kind type 8899 from %s to everybody)"
              % ":".join("%02x" % b for b in ROUTER_MAC) in line)

        print("--- the router answers, to the address it offers ---")
        router.answering = True
        want = "[net] DHCP: granted %s, gateway %s, DNS %s" % (
            dotted(LEASE), dotted(ROUTER), dotted(ROUTER))
        deadline = time.time() + 90
        while want not in q.serial() and time.time() < deadline:
            time.sleep(0.3)
        check("the requests asked for a broadcast answer (%d of %d), and "
              "the router sent %d offers and %d acks to %s instead"
              % (sum(router.flags), len(router.flags), router.offers,
                 router.acks, dotted(LEASE)),
              router.flags and all(router.flags) and router.offers >= 1
              and router.acks >= 1)
        check("the lease is taken: " + dotted(LEASE), want in q.serial())

        ifc = q.command("ifconfig", "RX ", timeout=25, line=True)
        check("ifconfig shows it, not the fallback address",
              "IP " + dotted(LEASE) in ifc
              and "gateway " + dotted(ROUTER) in ifc)
        seen = len(q.serial())
        q.type_line("ping " + dotted(ROUTER))
        pong = q.wait_serial_line("--- statistics", timeout=40)[seen:]
        m = re.search(r"--- statistics: sent (\d+), received (\d+)", pong)
        check("and the router answers a ping" + (" (%s/%s)" % (m.group(2),
                                                               m.group(1))
                                                  if m else ""),
              m is not None and int(m.group(2)) >= 1 and router.pongs >= 1)
    finally:
        q.close()
        router.close()
    return summary()


if __name__ == "__main__":
    sys.exit(main())
