#!/usr/bin/env python3
"""ThreadOS smoke test: TCP with big windows, many segments in flight,
and data that comes after a hole kept.

YouTube in Weft sat on its spinner, and every page was slow. The TCP
under it kept one segment in flight and waited for its ACK, offered an
8 KiB window, and sent no options in its SYN, so servers sent it 536
bytes at a time; a segment that came after a lost one was thrown away
and the sender had to repeat everything from the hole on. From a
server 80 ms away that is at best 100 KB/s down and 17 KB/s up.

Here the card's cable leads to this test, which plays a router and a
server behind it: 192.168.77.1, handing out 192.168.77.50 by DHCP, with
40 ms of delay each way and a link of 8 MB/s - a server across a
country. Its TCP is its own, written from the RFCs in this file, so it
can count what the system's TCP does and does wrong: the system runs
tcpbench (libc/tests/tcpbench.c), which asks for a stream or sends one,
and both ends hash the bytes.

  the system's SYN offers an MSS of 1460, window scaling and SACK

  a download of 2 MiB: the window the system offers goes past 64 KiB,
  more than 64 KiB is in flight at once, the bytes arrive whole and in
  order (the hashes agree), and it takes a second or two, not the
  forty an 8 KiB window and 536-byte segments took

  a download where the server holds one segment back for 120 ms and
  loses another one: while the late one is missing the system's ACKs
  carry SACK blocks for what came after it; when it comes, the ACK
  jumps past everything that had come meanwhile; and the server sends
  again only the lost segment (and the late one, which three SACKed
  segments past it make a loss to any sender) - not everything after

  an upload of 1 MiB: many segments are in flight at once, where one
  at a time took a round trip each (seventy seconds), and the server's
  hash of what came is the system's

Run on its own or through scripts/run_tests.py.
"""

import heapq
import os
import random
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

PEER_MAC = bytes.fromhex("525400aabb01")
PEER = bytes([192, 168, 77, 1])
LEASE = bytes([192, 168, 77, 50])
MASK = bytes([255, 255, 255, 0])
MAGIC = bytes([0x63, 0x82, 0x53, 0x63])
PORT = 5001
DELAY = 0.040                  # each way: an 80 ms round trip
RATE = 8e6                     # bytes a second, server to system
OUR_MSS = 1460
OUR_WS = 7                     # 8192 << 7: a 1 MiB window for uploads
RTO = 0.6
M32 = 0xFFFFFFFF

FIN, SYN, RST, PSH, ACK = 0x01, 0x02, 0x04, 0x08, 0x10


def dotted(b):
    return ".".join(str(x) for x in b)


def pattern(n):
    """tcpbench's bytes: a function of the position alone"""
    out = bytearray(n)
    for i in range(n):
        x = (i * 2654435761) & M32
        out[i] = ((x >> 24) ^ (x >> 11)) & 0xFF
    return bytes(out)


def fnv(data):
    h = 1469598103934665603
    for b in data:
        h = ((h ^ b) * 1099511628211) & 0xFFFFFFFFFFFFFFFF
    return h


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
    return dst + PEER_MAC + struct.pack("!H", kind) + payload


def arp(op, sha, spa, tha, tpa):
    return struct.pack("!HHBBH6s4s6s4s", 1, 0x0800, 6, 4, op, sha, spa,
                       tha, tpa)


def tcp_options(raw):
    """{kind: bytes} of a TCP header's options"""
    out, i = {}, 0
    while i < len(raw):
        k = raw[i]
        if k == 0:
            break
        if k == 1:
            i += 1
            continue
        if i + 1 >= len(raw) or raw[i + 1] < 2:
            break
        out[k] = raw[i + 2:i + raw[i + 1]]
        i += raw[i + 1]
    return out


class Conn:
    """The server's end of one connection"""

    def __init__(self, peer, mac, sport, isn, opts, scenario):
        self.peer, self.mac, self.sport = peer, mac, sport
        self.scenario = scenario
        self.t0 = time.monotonic()
        self.syn_opts = opts
        self.mss = struct.unpack("!H", opts[2])[0] if 2 in opts else 536
        self.mss = min(self.mss, OUR_MSS)
        self.ws_ok = 3 in opts
        self.their_ws = opts[3][0] if self.ws_ok else 0
        self.sack_ok = 4 in opts
        self.irs = isn
        self.iss = random.getrandbits(32)
        # receiving: offsets in the system's stream
        self.rcv = 0
        self.rx = bytearray()
        self.ooo = {}
        self.their_fin = False
        # sending: offsets in ours
        self.data = b""
        self.una = self.nxt = self.high = 0
        self.fin_queued = self.fin_sent = False
        self.rwnd = 0
        self.cwnd = 10 * self.mss
        self.cwnd_cap = scenario.get("cwnd_cap", 1 << 22)
        self.dupacks = 0
        self.sacked = []           # merged [start, end) blocks
        self.rexmit = set()        # offsets sent again since the last timeout
        self.recovery_until = -1
        self.last_progress = time.monotonic()
        self.firsts = []           # (offset, length) of each first sending
        self.mode = None
        self.total = 0
        # what is counted
        self.max_rwnd = 0
        self.max_inflight = 0
        self.resent = 0
        self.sack_acks = []        # (ack, blocks) of ACKs that carried SACK
        self.jumps = []            # how far ACKs moved from the held segment
        self.acked_out = 0         # the highest ACK released onto the wire
        self.max_rx_flight = 0     # the system's bytes in flight, as seen here
        self.done = False
        self.end = None
        self.hash = None
        self.segments_in = 0
        self.send(SYN | ACK, self.iss, b"", syn=True)

    # --- the wire -----------------------------------------------------

    def window_field(self):
        return (8192 if self.ws_ok else 65535)

    def send(self, flags, seq, payload, syn=False, extra=0.0, drop=False):
        opts = b""
        if syn:
            opts = b"\x02\x04" + struct.pack("!H", OUR_MSS)
            if self.sack_ok:
                opts += b"\x01\x01\x04\x02"
            if self.ws_ok:
                opts += b"\x01\x03\x03" + bytes([OUR_WS])
        ack = (self.irs + 1 + self.rcv + (1 if self.their_fin else 0)) & M32
        hl = 20 + len(opts)
        win = 65535 if syn else self.window_field()
        seg = struct.pack("!HHIIBBHHH", PORT, self.sport, seq & M32, ack,
                          (hl // 4) << 4, flags, win, 0, 0) + opts + payload
        pseudo = PEER + LEASE + struct.pack("!BBH", 0, 6, len(seg))
        seg = seg[:16] + struct.pack("!H", inet_sum(pseudo + seg)) + seg[18:]
        if drop:
            return
        rel = (ack - self.irs - 1) & M32

        def released():
            self.acked_out = max(self.acked_out, rel)
        self.peer.send_delayed(ethernet(self.mac, ip_packet(6, PEER, LEASE,
                                                            seg)),
                               extra, released)

    def send_ack(self):
        self.send(ACK, self.iss + 1 + self.nxt + (1 if self.fin_sent else 0),
                  b"")

    # --- sending ------------------------------------------------------

    def start_sending(self, data):
        self.data = data
        self.total = len(data)
        self.fin_queued = True
        self.pump()

    def send_seg(self, off, n):
        first = off >= self.high
        extra, drop = 0.0, False
        if first:
            k = len(self.firsts)
            self.firsts.append((off, n))
            if k in self.scenario.get("drop", ()):
                drop = True
            if k == self.scenario.get("hold"):
                extra = self.scenario.get("hold_for", 0.12)
        else:
            self.resent += min(n, self.high - off)
        self.high = max(self.high, off + n)
        flags = ACK | (PSH if off + n == self.total else 0)
        self.send(flags, self.iss + 1 + off, self.data[off:off + n],
                  extra=extra, drop=drop)

    def pump(self):
        wnd = min(self.rwnd, self.cwnd)
        while self.nxt < self.total:
            flight = self.nxt - self.una
            if flight >= wnd:
                break
            n = min(self.mss, self.total - self.nxt, wnd - flight)
            if n < self.mss and n < self.total - self.nxt and flight:
                break                  # no runts into a sliver of window
            self.send_seg(self.nxt, n)
            self.nxt += n
        self.max_inflight = max(self.max_inflight, self.nxt - self.una)
        if (self.fin_queued and self.nxt == self.total and
                not self.fin_sent):
            self.send(ACK | FIN, self.iss + 1 + self.total, b"")
            self.fin_sent = True

    def holes(self):
        """What lies between the ACK and the blocks the system SACKed,
        with three SACKed segments past it (RFC 6675's DupThresh)"""
        out, at = [], self.una
        for s, e in self.sacked:
            above = sum(min(e2, self.high) - max(s2, s)
                        for s2, e2 in self.sacked if e2 > s)
            if s > at and above >= 3 * self.mss:
                out.append((at, s))
            at = max(at, e)
        return out

    def ack_in(self, ack, win, blocks, pure):
        rel = (ack - self.iss - 1) & M32
        if rel > self.total + 1:
            return
        self.rwnd = win << (self.their_ws if self.ws_ok else 0)
        self.max_rwnd = max(self.max_rwnd, self.rwnd)
        if blocks:
            self.sack_acks.append((rel, blocks))
            for s, e in blocks:
                self.sacked.append((s, e))
            self.sacked.sort()
            merged = []
            for s, e in self.sacked:
                if merged and s <= merged[-1][1]:
                    merged[-1] = (merged[-1][0], max(merged[-1][1], e))
                else:
                    merged.append((s, e))
            self.sacked = merged
        data_rel = min(rel, self.total)
        if data_rel > self.una:
            hold = self.scenario.get("hold")
            if hold is not None and hold < len(self.firsts) and \
                    self.una == self.firsts[hold][0]:
                self.jumps.append(data_rel - self.una)
            acked = data_rel - self.una
            self.una = data_rel
            self.nxt = max(self.nxt, self.una)
            self.dupacks = 0
            self.last_progress = time.monotonic()
            self.sacked = [(max(s, self.una), e) for s, e in self.sacked
                           if e > self.una]
            if self.una < self.recovery_until:
                pass
            else:
                self.cwnd = min(self.cwnd + min(acked, 2 * self.mss),
                                self.cwnd_cap)
        elif pure and rel == self.una and self.nxt > self.una:
            self.dupacks += 1
        if rel == self.total + 1 and self.fin_sent:
            self.end = self.end or time.monotonic()
        # Loss recovery: SACKed holes, or three duplicates without SACK
        lost = self.holes() if self.sack_ok else (
            [(self.una, self.una + self.mss)] if self.dupacks >= 3 else [])
        for s, e in lost:
            off = s
            while off < e:
                n = min(self.mss, e - off, self.total - off)
                if n <= 0:
                    break
                if off not in self.rexmit:
                    if self.una >= self.recovery_until:
                        self.cwnd = max(self.cwnd // 2, 4 * self.mss)
                        self.recovery_until = self.high
                    self.rexmit.add(off)
                    self.send_seg(off, n)
                off += n
        self.pump()

    def tick(self, now):
        outstanding = self.nxt > self.una or (self.fin_sent and
                                              self.end is None)
        if outstanding and now - self.last_progress > RTO:
            # Everything from the ACK on is sent again: go back N
            self.nxt = self.una
            self.rexmit.clear()
            self.sacked = []
            self.cwnd = max(self.cwnd // 2, 2 * self.mss)
            self.recovery_until = self.high
            self.fin_sent = False
            self.last_progress = now
            self.pump()
        elif (self.nxt < self.total and self.rwnd < self.mss and
              self.nxt == self.una and now - self.last_progress > 0.3):
            # a shut window: ask whether it has opened
            self.send(ACK, self.iss + self.una, b"")
            self.last_progress = now

    # --- receiving ----------------------------------------------------

    def data_in(self, seq, payload, fin):
        rel = (seq - self.irs - 1) & M32
        if payload:
            self.segments_in += 1
            self.max_rx_flight = max(self.max_rx_flight,
                                     rel + len(payload) - self.acked_out)
            if rel <= self.rcv < rel + len(payload):
                self.rx += payload[self.rcv - rel:]
                self.rcv = rel + len(payload)
                while self.rcv in self.ooo:
                    p = self.ooo.pop(self.rcv)
                    self.rx += p
                    self.rcv += len(p)
            elif rel > self.rcv:
                self.ooo[rel] = payload
        if fin and rel + len(payload) == self.rcv and not self.their_fin:
            self.their_fin = True
            self.end = self.end or time.monotonic()
        self.send_ack()
        if self.mode is None and b"\n" in self.rx:
            line = bytes(self.rx[:self.rx.index(b"\n")]).decode()
            what, n = line.split()
            self.mode, self.total_req = what, int(n)
            self.req_len = len(line) + 1
            if what == "get":
                self.start_sending(self.peer.pattern(self.total_req))
        if (self.mode == "put" and self.hash is None and
                len(self.rx) >= self.req_len + self.total_req):
            body = bytes(self.rx[self.req_len:self.req_len + self.total_req])
            # (the hash of the expected bytes is worked out beforehand:
            # an FNV of a megabyte in Python would stall the link)
            self.hash = (self.peer.fnv(self.total_req)
                         if body == self.peer.pattern(self.total_req)
                         else fnv(body))
            self.start_sending(b"ok %016x\n" % self.hash)
        if self.their_fin:
            self.done = True


class Peer:
    """The test's end of the card's cable: router, DHCP server, and a
    TCP server on PEER:PORT"""

    def __init__(self):
        self.sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        self.sock.setsockopt(socket.SOL_SOCKET, socket.SO_RCVBUF, 1 << 22)
        self.sock.bind(("127.0.0.1", 0))
        self.theirs = self.sock.getsockname()[1]
        probe = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        probe.bind(("127.0.0.1", 0))
        self.ours = probe.getsockname()[1]
        probe.close()                  # QEMU binds it
        self.outq, self.inq, self.n = [], [], 0
        self.link_free = 0.0
        self.conn = None
        self.finished = []
        self.scenario = {}
        self.syns = []
        self.patterns = {}
        self.lock = threading.Lock()
        self.running = True
        threading.Thread(target=self._serve, daemon=True).start()

    def pattern(self, n):
        if n not in self.patterns:
            self.patterns[n] = pattern(n)
        return self.patterns[n]

    def fnv(self, n):
        if ("fnv", n) not in self.patterns:
            self.patterns[("fnv", n)] = fnv(self.pattern(n))
        return self.patterns[("fnv", n)]

    def send_now(self, frame):
        self.sock.sendto(frame, ("127.0.0.1", self.ours))

    def send_delayed(self, frame, extra=0.0, on_release=None):
        # The link: frames leave one after another at RATE, each DELAY
        # after it was sent
        now = time.monotonic()
        due = max(now + DELAY, self.link_free) + extra
        if not extra:
            self.link_free = due + len(frame) / RATE
        self.n += 1
        heapq.heappush(self.outq, (due, self.n, frame, on_release))

    def _serve(self):
        while self.running:
            now = time.monotonic()
            while self.outq and self.outq[0][0] <= now:
                _, _, frame, cb = heapq.heappop(self.outq)
                self.send_now(frame)
                if cb:
                    cb()
            while self.inq and self.inq[0][0] <= now:
                _, _, frame = heapq.heappop(self.inq)
                with self.lock:
                    try:
                        self._frame(frame)
                    except (IndexError, struct.error, ValueError):
                        pass
            with self.lock:
                if self.conn:
                    self.conn.tick(now)
            nxt = [q[0][0] for q in (self.outq, self.inq) if q]
            wait = min(nxt + [now + 0.01]) - time.monotonic()
            self.sock.settimeout(max(wait, 0.0002))
            try:
                f, _ = self.sock.recvfrom(65536)
            except socket.timeout:
                continue
            except OSError:
                return
            self.n += 1
            heapq.heappush(self.inq, (time.monotonic() + DELAY, self.n, f))

    def _frame(self, f):
        kind = struct.unpack("!H", f[12:14])[0]
        if kind == 0x0806:
            op, sha, spa, tpa = (struct.unpack("!H", f[20:22])[0], f[22:28],
                                 f[28:32], f[38:42])
            if op == 1 and tpa == PEER:
                self.send_now(ethernet(sha, arp(2, PEER_MAC, PEER, sha, spa),
                                       0x0806))
            return
        if kind != 0x0800:
            return
        ip = f[14:]
        ihl = (ip[0] & 15) * 4
        total = struct.unpack("!H", ip[2:4])[0]
        proto, src, dst = ip[9], ip[12:16], ip[16:20]
        body = ip[ihl:total]
        if proto == 17 and struct.unpack("!HH", body[:4]) == (68, 67):
            self._dhcp(body[8:])
        elif proto == 6 and dst == PEER:
            self._tcp(f[6:12], body)

    def _tcp(self, mac, seg):
        sport, dport, seq, ack, off, flags, win = struct.unpack(
            "!HHIIBBH", seg[:16])
        if dport != PORT:
            return
        hl = (off >> 4) * 4
        opts = tcp_options(seg[20:hl])
        payload = seg[hl:]
        if flags & SYN:
            if self.conn and not self.conn.done:
                self.finished.append(self.conn)
            self.syns.append(opts)
            self.conn = Conn(self, mac, sport, seq, opts, dict(self.scenario))
            return
        c = self.conn
        if not c or sport != c.sport:
            return
        if flags & RST:
            c.done = True
            return
        blocks = []
        if 5 in opts:
            raw = opts[5]
            for i in range(0, len(raw) - 7, 8):
                s, e = struct.unpack("!II", raw[i:i + 8])
                blocks.append(((s - c.iss - 1) & M32, (e - c.iss - 1) & M32))
        if flags & ACK:
            c.ack_in(ack, win, blocks, not payload and not (flags & FIN))
        if payload or (flags & FIN):
            c.data_in(seq, payload, flags & FIN)

    def _dhcp(self, pkt):
        if pkt[0] != 1 or pkt[236:240] != MAGIC:
            return
        xid, flags, chaddr = pkt[4:8], struct.unpack("!H", pkt[10:12])[0], \
            pkt[28:34]
        i, kind = 240, 0
        while i < len(pkt) and pkt[i] != 255:
            if pkt[i] == 0:
                i += 1
                continue
            if pkt[i] == 53:
                kind = pkt[i + 2]
            i += 2 + pkt[i + 1]
        if kind not in (1, 3):
            return
        opts = (bytes([53, 1, 2 if kind == 1 else 5]) + bytes([54, 4]) + PEER
                + bytes([51, 4]) + struct.pack("!I", 3600)
                + bytes([1, 4]) + MASK + bytes([3, 4]) + PEER
                + bytes([6, 4]) + PEER + bytes([255]))
        bootp = (struct.pack("!BBBB", 2, 1, 6, 0) + xid
                 + struct.pack("!HH", 0, flags) + b"\0" * 4 + LEASE + PEER
                 + b"\0" * 4 + chaddr + b"\0" * 10 + b"\0" * 192 + MAGIC
                 + opts)
        self.send_now(ethernet(b"\xff" * 6,
                               udp_packet(PEER, 67, b"\xff" * 4, 68, bootp)))

    def last(self, timeout=30):
        """The connection that ran last, once it has finished"""
        deadline = time.time() + timeout
        while time.time() < deadline:
            with self.lock:
                if self.conn and self.conn.done:
                    return self.conn
            time.sleep(0.05)
        return self.conn

    def close(self):
        self.running = False
        self.sock.close()


def bench(q, what, n, timeout):
    """tcpbench in the system: its line and exit code"""
    seen = len(q.serial())
    q.type_line("run tcpbench %s %s %d %d" % (what, dotted(PEER), PORT, n))
    out = q.wait_after(seen, "[tcpbench] done, exit code", timeout,
                       line=True)
    m = re.search(r"tcpbench: %s (\d+) bytes in (\d+) ms, fnv ([0-9a-f]+)"
                  r"(?:, server: (.*))?" % what, out)
    code = re.search(r"\[tcpbench\] done, exit code (-?\d+)", out)
    return m, int(code.group(1)) if code else None


def main():
    work = tempfile.mkdtemp()
    peer = Peer()
    q = Qemu(KERNEL, INITRD, append=TEXT_MODE, nic=None,
             serial=os.path.join(work, "serial.log"),
             qemu="qemu-system-x86_64",
             devices=["-netdev", "dgram,id=wire,local.type=inet,"
                      "local.host=127.0.0.1,local.port=%d,remote.type=inet,"
                      "remote.host=127.0.0.1,remote.port=%d"
                      % (peer.ours, peer.theirs),
                      "-device", "rtl8139,netdev=wire"])
    try:
        big, small, up = 2 << 20, 400 << 10, 1 << 20
        for n in (big, small, up):
            peer.fnv(n)
        q.wait_serial("thread64>", timeout=90)
        want = "[net] DHCP: granted %s" % dotted(LEASE)
        deadline = time.time() + 90
        while want not in q.serial() and time.time() < deadline:
            time.sleep(0.3)
        check("the system has its address from the test's router",
              want in q.serial())

        print("--- a download of 2 MiB from 80 ms away ---")
        m, code = bench(q, "get", big, 120)
        c = peer.last()
        opts = peer.syns[-1] if peer.syns else {}
        mss = struct.unpack("!H", opts[2])[0] if 2 in opts else None
        check("the SYN offers an MSS of 1460 (%s), window scaling (%s) and "
              "SACK (%s)" % (mss, 3 in opts, 4 in opts),
              mss == 1460 and 3 in opts and 4 in opts)
        ms = int(m.group(2)) if m else None
        print("    %s; window up to %d B, %d B in flight at most, %d B "
              "sent again" % (m.group(0) if m else "no line", c.max_rwnd,
                              c.max_inflight, c.resent))
        check("all of it came, and whole: tcpbench's hash is the server's",
              m is not None and code == 0 and int(m.group(1)) == big
              and int(m.group(3), 16) == peer.fnv(big))
        check("the window offered goes past 64 KiB (%d B)" % c.max_rwnd,
              c.max_rwnd > 65536)
        check("and more than 64 KiB is in flight at once (%d B)"
              % c.max_inflight, c.max_inflight > 65536)
        check("so it takes seconds (%s ms), where an 8 KiB window and "
              "536-byte segments took forty" % ms,
              ms is not None and ms < 8000)

        print("--- a segment late and one lost ---")
        peer.scenario = {"hold": 20, "hold_for": 0.12, "drop": {60},
                         "cwnd_cap": 48 * 1460}
        m, code = bench(q, "get", small, 120)
        c = peer.last()
        peer.scenario = {}
        late = c.firsts[20] if len(c.firsts) > 21 else (0, 0)
        after = c.firsts[21] if len(c.firsts) > 21 else (0, 0)
        print("    %s; %d ACKs with SACK, the late one's ACK moved %s B, "
              "%d B sent again" % (m.group(0) if m else "no line",
                                   len(c.sack_acks), c.jumps, c.resent))
        check("all of it came, and whole",
              m is not None and code == 0 and int(m.group(1)) == small
              and int(m.group(3), 16) == peer.fnv(small))
        check("while the late segment was missing, the ACKs said what came "
              "after it in SACK blocks",
              any(a == late[0] and any(s == after[0] for s, _ in b)
                  for a, b in c.sack_acks))
        check("and when it came, the ACK jumped past what had come "
              "meanwhile (%s B, past %d)" % (c.jumps, after[0] + after[1]
                                             - late[0]),
              any(j > (after[0] + after[1] - late[0]) + 2 * c.mss
                  for j in c.jumps))
        check("so only the lost segment and the late one were sent again "
              "(%d B)" % c.resent, 0 < c.resent <= 3 * c.mss)

        print("--- an upload of 1 MiB ---")
        m, code = bench(q, "put", up, 120)
        c = peer.last()
        ms = int(m.group(2)) if m else None
        print("    %s; %d segments, %d B in flight at most"
              % (m.group(0) if m else "no line", c.segments_in,
                 c.max_rx_flight))
        server = m.group(4) if m else ""
        check("all of it came, and whole: the server's hash is tcpbench's "
              "(%s)" % server,
              m is not None and code == 0 and int(m.group(1)) == up
              and server == "ok %s" % m.group(3)
              and int(m.group(3), 16) == peer.fnv(up))
        check("many segments are in flight at once (%d B), not one"
              % c.max_rx_flight, c.max_rx_flight > 32768)
        check("so it takes seconds, not a round trip a segment (%s ms)" % ms,
              ms is not None and ms < 10000)
    finally:
        q.close()
        peer.close()
    return summary()


if __name__ == "__main__":
    sys.exit(main())
