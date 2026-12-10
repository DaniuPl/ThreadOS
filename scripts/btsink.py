"""Headphones' side of A2DP, made up by a test: L2CAP, AVDTP and RTP

Written from the specifications - L2CAP in the Core specification (5.4,
volume 3, part A), AVDTP 1.3 and A2DP 1.3 - and not from the kernel's
kernel/a2dp.c. It is the acceptor of the host's channels and an audio
sink: it offers its stream end points, takes a configuration only when
every field of it is one it said it takes, and keeps the RTP packets of
SBC that arrive, each with the time it came, for the test to decode
(with the host's FFmpeg, an SBC decoder that is not ours) and to time.

What the host gets wrong is kept in 'errors' instead of being thrown:
a test then says what was wrong, rather than the fake falling over.
"""

import struct
import threading
import time

PSM_AVDTP = 0x0019

# L2CAP signalling (4.1 - 4.11)
REJECT, CONN_REQ, CONN_RSP, CONF_REQ, CONF_RSP = 0x01, 0x02, 0x03, 0x04, 0x05
DISC_REQ, DISC_RSP, ECHO_REQ, ECHO_RSP = 0x06, 0x07, 0x08, 0x09
INFO_REQ, INFO_RSP = 0x0A, 0x0B

# AVDTP signals (8.4 - 8.19)
DISCOVER, GET_CAPS, SET_CONFIG, GET_CONFIG = 0x01, 0x02, 0x03, 0x04
RECONFIG, OPEN, START, CLOSE, SUSPEND, ABORT = 0x05, 0x06, 0x07, 0x08, 0x09, 0x0A
SECURITY, GET_ALL_CAPS, DELAY_REPORT = 0x0B, 0x0C, 0x0D
COMMAND, GEN_REJECT, ACCEPT, REJECT_MSG = 0, 1, 2, 3

# Service categories (8.21)
TRANSPORT, CODEC, DELAY = 1, 7, 8


def sbc_caps(freqs=0x30, modes=0x0F, blocks=0xF0, subbands=0x0C,
             alloc=0x03, lo=2, hi=53):
    """A2DP 1.3, 4.3.2: one byte of rates and channel modes, one of
    block lengths, subbands and allocation, then the bitpool range"""
    return bytes([freqs | modes, blocks | subbands | alloc, lo, hi])


class Sep:
    """A stream end point: SEID, audio (0) or video (1), sink or source,
    the codec (0 SBC, 2 MPEG-2,4 AAC) and its four or more codec bytes"""
    def __init__(self, seid, media=0, sink=True, codec=0, info=None,
                 in_use=False, delay=False):
        self.seid, self.media, self.sink = seid, media, sink
        self.codec, self.info = codec, info or sbc_caps()
        self.in_use, self.delay = in_use, delay

    def descriptor(self):
        return bytes([self.seid << 2 | (2 if self.in_use else 0),
                      self.media << 4 | (8 if self.sink else 0)])

    def caps(self):
        out = bytes([TRANSPORT, 0, CODEC, 2 + len(self.info),
                     self.media << 4, self.codec]) + self.info
        if self.delay:
            out += bytes([DELAY, 0])
        return out


def default_seps():
    """What a pair of headphones tends to offer, and a little more: a
    source (for their microphone), a sink already in use, an AAC sink,
    a video sink, and the SBC sink a source should end up with"""
    return [Sep(1, sink=False),
            Sep(2, in_use=True),
            Sep(3, codec=2, info=bytes([0x80, 0x01, 0x8C, 0x84, 0xE2, 0x00])),
            Sep(5, media=1, codec=0, info=b"\x00\x00\x00\x00"),
            Sep(4, delay=True)]


def sbc_frame_length(h):
    """12.9: a frame's length from its header (the first three bytes)"""
    blocks = (4, 8, 12, 16)[(h[1] >> 4) & 3]
    mode = (h[1] >> 2) & 3
    subbands = 8 if h[1] & 1 else 4
    bitpool = h[2]
    ch = 1 if mode == 0 else 2
    n = 4 + (4 * subbands * ch) // 8
    if mode in (0, 1):
        return n + (blocks * ch * bitpool + 7) // 8
    join = subbands if mode == 3 else 0
    return n + (join + blocks * bitpool + 7) // 8


class Sink:
    """One connection's worth of L2CAP and AVDTP, the headphones' side.
    'send(cid, payload)' puts an L2CAP frame on the link."""

    def __init__(self, send, seps=None, sig_mtu=672, media_mtu=895,
                 pending=True):
        self.send = send
        self.seps = seps if seps is not None else default_seps()
        self.sig_mtu, self.media_mtu = sig_mtu, media_mtu
        self.pending = pending          # answer the first channel "pending"
        self.lock = threading.Lock()
        self.channels = {}              # our CID -> dict
        self.sig_cid = self.media_cid = None
        self.ident = 0x40
        self.label = 0
        self.state = "idle"
        self.config = None              # (seid, codec bytes)
        self.host_seid = None
        self.commands = []              # (signal, params) from the host
        self.answers = {}               # our label -> (msg, signal, params)
        self.answered = threading.Condition(self.lock)
        self.host_options = []          # (kind, [(type, value)]) host asked
        self.info_answers = []
        self.errors = []
        self.closed = []
        self.packets = []               # (time, seq, timestamp, frames, size)
        self.sbc = bytearray()          # every SBC frame, in order
        self.late = 0                   # media while not streaming
        self.starts, self.suspends = [], []

    def err(self, text):
        self.errors.append(text)

    # --- L2CAP --------------------------------------------------------

    def signal(self, code, ident, data):
        self.send(1, struct.pack("<BBH", code, ident, len(data)) + data)

    def next_ident(self):
        self.ident = self.ident % 255 + 1
        return self.ident

    def our_config(self, cid):
        ch = self.channels[cid]
        mtu = self.sig_mtu if ch["kind"] == "sig" else self.media_mtu
        # our MTU, an infinite flush timeout, and an option the host
        # does not know but may skip - a hint (type with bit 7 set)
        opts = struct.pack("<BBH", 0x01, 2, mtu) + \
            struct.pack("<BBH", 0x02, 2, 0xFFFF) + \
            struct.pack("<BBH", 0x91, 2, 0x1234)
        self.signal(CONF_REQ, self.next_ident(),
                    struct.pack("<HH", ch["remote"], 0) + opts)

    def connected(self, cid, ident):
        ch = self.channels[cid]
        self.signal(CONN_RSP, ident, struct.pack("<HHHH", cid, ch["remote"],
                                                 0, 0))
        self.our_config(cid)

    def ask_info(self):
        """What real devices ask first: the host's extended features"""
        self.signal(INFO_REQ, self.next_ident(), struct.pack("<H", 2))

    def l2_signal(self, m):
        while len(m) >= 4:
            code, ident, n = struct.unpack("<BBH", m[:4])
            d, m = m[4:4 + n], m[4 + n:]
            if len(d) < n:
                self.err("a signalling command cut short")
                return
            self.l2_one(code, ident, d)

    def l2_one(self, code, ident, d):
        if code == CONN_REQ and len(d) >= 4:
            psm, scid = struct.unpack("<HH", d[:4])
            if psm != PSM_AVDTP:
                self.signal(CONN_RSP, ident,
                            struct.pack("<HHHH", 0, scid, 2, 0))
                return
            if self.sig_cid is None:
                kind, cid = "sig", 0x0050
            elif self.media_cid is None and self.state == "open":
                kind, cid = "media", 0x0051
            else:
                self.err("a channel asked for out of turn (state %s)"
                         % self.state)
                self.signal(CONN_RSP, ident,
                            struct.pack("<HHHH", 0, scid, 4, 0))
                return
            self.channels[cid] = {"kind": kind, "remote": scid, "mtu": 672,
                                  "ours_ok": False, "theirs_ok": False}
            if kind == "sig":
                self.sig_cid = cid
            else:
                self.media_cid = cid
            if kind == "sig" and self.pending:
                # authorisation pending: the host must wait for the rest
                self.signal(CONN_RSP, ident,
                            struct.pack("<HHHH", cid, scid, 1, 2))
                threading.Timer(0.1, self.connected, (cid, ident)).start()
            else:
                self.connected(cid, ident)
        elif code == CONF_REQ and len(d) >= 4:
            dcid, flags = struct.unpack("<HH", d[:4])
            ch = self.channels.get(dcid)
            if ch is None:
                self.err("configuration for a channel that is not there")
                self.signal(REJECT, ident, struct.pack("<HHH", 2, dcid, 0))
                return
            opts, o = [], d[4:]
            while len(o) >= 2:
                t, n = o[0], o[1]
                opts.append((t, bytes(o[2:2 + n])))
                if t == 0x01 and n == 2:
                    ch["mtu"] = struct.unpack("<H", o[2:4])[0]
                o = o[2 + n:]
            self.host_options.append((ch["kind"], opts))
            self.signal(CONF_RSP, ident,
                        struct.pack("<HHH", ch["remote"], 0, 0))
            ch["theirs_ok"] = True
        elif code == CONF_RSP and len(d) >= 6:
            scid, flags, result = struct.unpack("<HHH", d[:6])
            ch = self.channels.get(scid)
            if ch is None:
                self.err("a configuration answer for no channel")
            elif result != 0:
                self.err("our configuration refused: result %d, %s"
                         % (result, d[6:].hex()))
            else:
                ch["ours_ok"] = True
        elif code == DISC_REQ and len(d) >= 4:
            dcid, scid = struct.unpack("<HH", d[:4])
            self.signal(DISC_RSP, ident, d[:4])
            ch = self.channels.pop(dcid, None)
            if ch:
                self.closed.append(ch["kind"])
        elif code == INFO_RSP:
            self.info_answers.append(bytes(d))
        elif code == ECHO_REQ:
            self.signal(ECHO_RSP, ident, b"")
        elif code == INFO_REQ and len(d) >= 2:
            self.signal(INFO_RSP, ident, d[:2] + b"\x01\x00")
        elif code in (REJECT, DISC_RSP, ECHO_RSP):
            pass
        else:
            self.err("signalling code %#x" % code)

    def frame(self, cid, m):
        """An L2CAP frame from the host, put together from its packets"""
        if cid == 1:
            self.l2_signal(m)
        elif cid == self.sig_cid and cid is not None:
            self.avdtp(m)
        elif cid == self.media_cid and cid is not None:
            self.media(m)
        else:
            self.err("a frame on channel %#x" % cid)

    def ready(self, kind):
        cid = self.sig_cid if kind == "sig" else self.media_cid
        ch = self.channels.get(cid)
        return bool(ch and ch["ours_ok"] and ch["theirs_ok"])

    # --- AVDTP ----------------------------------------------------------

    def av_send(self, label, msg, sig, data=b""):
        ch = self.channels.get(self.sig_cid)
        if ch:
            self.send(ch["remote"], bytes([label << 4 | msg, sig]) + data)

    def sep(self, seid):
        return next((s for s in self.seps if s.seid == seid), None)

    def avdtp(self, m):
        if len(m) < 2:
            self.err("an AVDTP message of %d bytes" % len(m))
            return
        label, kind, msg = m[0] >> 4, (m[0] >> 2) & 3, m[0] & 3
        if kind != 0:
            self.err("an AVDTP message in pieces")
            return
        sig, d = m[1] & 0x3F, bytes(m[2:])
        if msg != COMMAND:
            with self.lock:
                # the stream's state changes here, as the answer is read:
                # the host may send sound right behind its accept of a
                # START, before the thread that asked has woken up
                if msg == ACCEPT and sig == SUSPEND:
                    self.state = "open"
                    self.suspends.append(time.monotonic())
                elif msg == ACCEPT and sig == START:
                    self.state = "streaming"
                    self.starts.append(time.monotonic())
                self.answers[label] = (msg, sig, d)
                self.answered.notify_all()
            return
        self.commands.append((sig, d))
        self.command(label, sig, d)

    def command(self, label, sig, d):
        ok = lambda data=b"": self.av_send(label, ACCEPT, sig, data)
        no = lambda data: self.av_send(label, REJECT_MSG, sig, data)
        if sig == DISCOVER:
            ok(b"".join(s.descriptor() for s in self.seps))
        elif sig in (GET_CAPS, GET_ALL_CAPS):
            s = self.sep(d[0] >> 2) if d else None
            if s is None:
                no(b"\x12")             # bad ACP SEID
            else:
                ok(s.caps())
        elif sig == SET_CONFIG:
            why = self.check_config(d)
            if why:
                self.err("configuration: " + why)
                no(b"\x07\xc1")
            else:
                ok()
        elif sig == OPEN:
            if self.state != "configured" or not d or \
                    d[0] >> 2 != self.config[0]:
                self.err("OPEN in state %s" % self.state)
                no(b"\x31")
            else:
                self.state = "open"
                ok()
        elif sig == START:
            if self.state != "open" or not self.ready("media"):
                self.err("START with the stream %s, transport %s"
                         % (self.state, self.ready("media")))
                no(d[:1] + b"\x31")
            else:
                self.state = "streaming"
                self.starts.append(time.monotonic())
                ok()
        elif sig == SUSPEND:
            if self.state != "streaming":
                self.err("SUSPEND in state %s" % self.state)
                no(d[:1] + b"\x31")
            else:
                self.state = "open"
                self.suspends.append(time.monotonic())
                ok()
        elif sig in (CLOSE, ABORT):
            self.state = "idle"
            ok()
        else:
            self.av_send(label, GEN_REJECT, sig)

    def check_config(self, d):
        """SET_CONFIGURATION: our SEP, a transport, and an SBC codec with
        exactly one of each choice, every one of them offered"""
        if len(d) < 2:
            return "too short"
        s = self.sep(d[0] >> 2)
        if s is None or not s.sink or s.in_use or s.media != 0:
            return "SEID %d is not a free audio sink" % (d[0] >> 2)
        cats, o = {}, d[2:]
        while len(o) >= 2:
            cats[o[0]] = bytes(o[2:2 + o[1]])
            o = o[2 + o[1]:]
        if TRANSPORT not in cats:
            return "no media transport"
        c = cats.get(CODEC)
        if not c or len(c) != 6 or c[0] != 0 or c[1] != s.codec or s.codec:
            return "not SBC on an SBC end point (%s)" % (c.hex() if c else c)
        cfg, cap = c[2:], s.info
        one = lambda v: v and not v & (v - 1)
        for name, mask in (("rate", 0xF0), ("mode", 0x0F)):
            if not one(cfg[0] & mask) or cfg[0] & mask & ~cap[0]:
                return "%s %#x of %#x" % (name, cfg[0] & mask, cap[0] & mask)
        for name, mask in (("blocks", 0xF0), ("subbands", 0x0C),
                           ("allocation", 0x03)):
            if not one(cfg[1] & mask) or cfg[1] & mask & ~cap[1]:
                return "%s %#x of %#x" % (name, cfg[1] & mask, cap[1] & mask)
        if not cap[2] <= cfg[2] <= cfg[3] <= cap[3] or cfg[2] < 2:
            return "bitpool %d-%d of %d-%d" % (cfg[2], cfg[3], cap[2], cap[3])
        unknown = set(cats) - {TRANSPORT, CODEC}
        if unknown:
            return "categories not asked for: %s" % sorted(unknown)
        self.config = (s.seid, cfg)
        # the host's own end point, which commands of ours must name:
        # to the host, SEID 4 would be one of its own that it never had
        self.host_seid = d[1] >> 2
        self.state = "configured"
        return None

    def ask(self, sig, data=b"", timeout=3.0):
        """A command of the headphones' own; its answer, or None"""
        with self.lock:
            self.label = (self.label + 1) & 15
            label = self.label
            self.answers.pop(label, None)
        self.av_send(label, COMMAND, sig, data)
        end = time.time() + timeout
        with self.lock:
            while label not in self.answers and time.time() < end:
                self.answered.wait(0.05)
            return self.answers.get(label)

    def pause(self):
        """The pause button: the headphones suspend the stream"""
        return self.ask(SUSPEND, bytes([self.host_seid << 2]))

    def play(self):
        """The play button: the headphones start it again"""
        return self.ask(START, bytes([self.host_seid << 2]))

    # --- the sound ------------------------------------------------------

    def media(self, m):
        t = time.monotonic()
        if self.state != "streaming":
            self.late += 1
        if len(m) > self.media_mtu:
            self.err("an RTP packet of %d bytes, MTU %d"
                     % (len(m), self.media_mtu))
        if len(m) < 13 or m[0] >> 6 != 2 or m[1] & 0x7F != 96:
            self.err("not RTP of payload type 96: %s" % bytes(m[:13]).hex())
            return
        seq, stamp = struct.unpack(">HI", m[2:8])
        count = m[12] & 0x0F
        frames, body = 0, bytes(m[13:])
        while body:
            if body[0] != 0x9C or len(body) < 4:
                self.err("not an SBC frame at byte %d of a packet"
                         % (len(m) - len(body)))
                return
            n = sbc_frame_length(body)
            if n > len(body):
                self.err("an SBC frame cut short")
                return
            self.check_frame(body[:3])
            self.sbc += body[:n]
            body = body[n:]
            frames += 1
        if frames != count:
            self.err("the payload header says %d frames, there are %d"
                     % (count, frames))
        self.packets.append((t, seq, stamp, frames, len(m)))

    def check_frame(self, h):
        """Every frame as configured: rate, blocks, mode, allocation,
        eight subbands, and a bitpool inside the range agreed"""
        if not self.config:
            self.err("sound before a configuration")
            return
        cfg = self.config[1]
        rate = {0x80: 0, 0x40: 1, 0x20: 2, 0x10: 3}[cfg[0] & 0xF0]
        mode = {0x08: 0, 0x04: 1, 0x02: 2, 0x01: 3}[cfg[0] & 0x0F]
        blocks = {0x80: 0, 0x40: 1, 0x20: 2, 0x10: 3}[cfg[1] & 0xF0]
        alloc = 0 if cfg[1] & 0x01 else 1
        sub = 1 if cfg[1] & 0x04 else 0
        want = rate << 6 | blocks << 4 | mode << 2 | alloc << 1 | sub
        if h[1] != want or not cfg[2] <= h[2] <= cfg[3]:
            if len(self.errors) < 20:
                self.err("a frame header %s, configured %s"
                         % (bytes(h).hex(), cfg.hex()))
