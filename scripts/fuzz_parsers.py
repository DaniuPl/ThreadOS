#!/usr/bin/env python3
"""Checks the ThreadOS parsers against corrupted data.

Six fronts: the ring 3 programs (certificates, HTML, HTTP, cookies), the
packet path in the kernel (net.c + tcp.c), the kernel's TrueType
reader (ttf.c), because a font is a file and files come from anywhere,
the kernel's HID report descriptor reader (hid.c), because a descriptor
comes from whatever is plugged in, the touchpad's (rust/touchpad.rs), with
its reports and what is made of them, and its GATT client (gatt.c), which
asks a Bluetooth keyboard where its reports are, the kernel's WPA2 handshake (wpa.c)
and 802.11 frame reader (wlan.c), because their frames come from the air,
TFS4 (tfs4.c, the ext2 format), because a disk is somebody else's too,
FAT, exFAT and NTFS (fat.c, rust/exfat.rs, rust/ntfs.rs), because a stick
is opened by being plugged in,
Mbed TLS's certificate and key parsers, which curl hands whatever a
server sends, and the ARM64 kernel's device tree reader (kernelarm64/fdt.c), because the tree is
the firmware's and the firmware is somebody else's - and GLib, under
WebKit's processes, with its own fuzzers: key files, GVariant in text
and binary, URIs, dates, bookmark files (its XML), UTF-8, D-Bus
messages, DNS replies and network addresses; and what a web page's
pictures, documents and fonts go through: libpng, libjpeg-turbo and
libxml2 with their own fuzzers, FreeType with ours, and what WPE's
WebKit adds - libwebp and HarfBuzz with ours, libtasn1's DER with its
own; and what the web engine's network process reads from servers:
OpenSSL's certificates, ASN.1, PEM and both ends of a TLS handshake
with its own fuzzers,
HTTP/2 frames through nghttp2 with ours, the public suffix list
(libpsl) and libsoup's HTTP headers, cookies, dates, data: URIs and
content sniffing with theirs. In the kernel an error does
not end in the death of a process but in the system going down, so it
is all the more worth looking for.

Certificates, HTML and HTTP responses come straight from the network -
anybody can supply them. This script compiles the parsers on the host
with the address and undefined-behaviour sanitizers, and then feeds them
thousands of inputs made by corrupting valid data: truncating, moving
bytes around, writing extreme lengths, cutting fragments out.

Every crash of a program (or a sanitizer report) is a bug to be fixed -
we then save the input to a file, so that it can be repeated.

Usage: python3 scripts/fuzz_parsers.py [number_of_cases]
"""

import hashlib
import math
import os
import random
import re
import shutil
import struct
import subprocess
import sys
import tempfile
import time
import zlib

import exfatimg
import ntfsimg

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
FUZZ = os.path.join(ROOT, "tests", "fuzz")
CASES = int(sys.argv[1]) if len(sys.argv) > 1 else 400


def build(workdir):
    """Compiles the harness. The userspace headers pull in 'uapi.h', the
    entry into the kernel, which makes no sense on the host. So we
    substitute a stub: a directory of symlinks to the real headers, and
    instead of the entry into the kernel a file with types and small
    details only."""
    inc = os.path.join(workdir, "include")
    os.makedirs(inc, exist_ok=True)

    stubbed = ("uapi.h",)
    for name in os.listdir(os.path.join(ROOT, "user")):
        if name.endswith(".h") and name not in stubbed:
            os.symlink(os.path.join(ROOT, "user", name),
                       os.path.join(inc, name))
    for name in stubbed:
        shutil.copy(os.path.join(FUZZ, "stub_usys.h"),
                    os.path.join(inc, name))
    # Brotli's fixed data, as the build makes it
    subprocess.run([sys.executable, os.path.join(ROOT, "scripts", "mkbrotlidata.py"),
                    os.path.join(ROOT, "third_party", "brotli-rfc7932"),
                    os.path.join(inc, "ubrotlidata.h")], check=True)

    binary = os.path.join(workdir, "harness")
    cmd = ["gcc", "-I", inc, "-fsanitize=address,undefined",
           "-fno-omit-frame-pointer", "-g", "-O1", "-Wall",
           "-o", binary, os.path.join(FUZZ, "harness.c"), "-lm"]
    out = subprocess.run(cmd, capture_output=True, text=True)
    if out.returncode != 0:
        print(out.stderr[:4000])
        raise SystemExit("the harness could not be built")
    return binary


def build_kernel(workdir):
    """Compiles net.c and tcp.c with hardware stubs - the kernel's sources
    are symlinked in kstub/, next to the directory of substituted
    headers."""
    kstub = os.path.join(FUZZ, "kstub")
    inc = os.path.join(kstub, "include")
    objs = []

    for src in ("net.c", "tcp.c"):
        obj = os.path.join(workdir, src.replace(".c", ".o"))
        cmd = ["gcc", "-I", inc, "-fsanitize=address,undefined",
               "-fno-omit-frame-pointer", "-g", "-O1", "-Wall",
               "-c", os.path.join(kstub, src), "-o", obj]
        out = subprocess.run(cmd, capture_output=True, text=True)
        if out.returncode != 0:
            print(out.stderr[:3000])
            raise SystemExit("%s could not be built" % src)
        objs.append(obj)

    binary = os.path.join(workdir, "kharness")
    cmd = ["gcc", "-I", inc, "-fsanitize=address,undefined", "-g", "-O1",
           "-Wall", "-o", binary,
           os.path.join(FUZZ, "kernel_harness.c")] + objs
    out = subprocess.run(cmd, capture_output=True, text=True)
    if out.returncode != 0:
        print(out.stderr[:3000])
        raise SystemExit("the kernel harness could not be built")
    return binary


def build_ttf(workdir):
    """The kernel's ttf.c, linked in kstub/ like net.c, with the same
    substituted headers."""
    kstub = os.path.join(FUZZ, "kstub")
    inc = os.path.join(kstub, "include")
    binary = os.path.join(workdir, "tharness")
    cmd = ["gcc", "-I", inc, "-fsanitize=address,undefined",
           "-fno-omit-frame-pointer", "-g", "-O1", "-Wall",
           "-o", binary, os.path.join(FUZZ, "ttf_harness.c"),
           os.path.join(kstub, "ttf.c")]
    out = subprocess.run(cmd, capture_output=True, text=True)
    if out.returncode != 0:
        print(out.stderr[:3000])
        raise SystemExit("the TrueType harness could not be built")
    return binary


def build_hid(workdir):
    """The kernel's hid.c, linked in kstub/ like ttf.c"""
    kstub = os.path.join(FUZZ, "kstub")
    binary = os.path.join(workdir, "hharness")
    cmd = ["gcc", "-I", os.path.join(kstub, "include"),
           "-fsanitize=address,undefined", "-fno-sanitize-recover=undefined",
           "-fno-omit-frame-pointer", "-g", "-O1", "-Wall",
           "-o", binary, os.path.join(FUZZ, "hid_harness.c"),
           os.path.join(kstub, "hid.c")]
    out = subprocess.run(cmd, capture_output=True, text=True)
    if out.returncode != 0:
        print(out.stderr[:3000])
        raise SystemExit("the HID harness could not be built")
    return binary


def build_gatt(workdir):
    """The kernel's gatt.c (and hid.c, which takes the maps it finds),
    linked in kstub/ like hid.c"""
    kstub = os.path.join(FUZZ, "kstub")
    binary = os.path.join(workdir, "gharness")
    cmd = ["gcc", "-I", os.path.join(kstub, "include"),
           "-fsanitize=address,undefined", "-fno-sanitize-recover=undefined",
           "-fno-omit-frame-pointer", "-g", "-O1", "-Wall",
           "-o", binary, os.path.join(FUZZ, "gatt_harness.c"),
           os.path.join(kstub, "gatt.c"), os.path.join(kstub, "hid.c")]
    out = subprocess.run(cmd, capture_output=True, text=True)
    if out.returncode != 0:
        print(out.stderr[:3000])
        raise SystemExit("the GATT harness could not be built")
    return binary


class GattDevice:
    """A device for scripts/btadapter.py's GATT server to answer for"""
    def __init__(self, db, encrypted=True):
        self.db, self.encrypted = db, encrypted
        self.att_log, self.cccd = [], {}


def gatt_random_db(rng):
    """A database of the shapes devices have: GAP first, then HID
    services among others (16- and 128-bit), each Report with its
    reference and configuration in either order, or one of them
    missing; Report Maps from nothing to past HOGP's 512 bytes"""
    sys.path.insert(0, os.path.join(ROOT, "scripts"))
    import btadapter as b
    services = [b.gap("dev", rng.randrange(0x10000))]
    for _ in range(rng.randrange(1, 3)):
        chars = [b.char(0x2A4A, b.READ, b"\x11\x01\x00\x02")]
        if rng.random() < 0.9:
            chars.append(b.char(0x2A4B, b.READ, bytes(
                rng.randrange(256) for _ in range(rng.choice(
                    (0, 5, 21, 22, 23, 44, 100, 300, 511, 512, 513, 700))))))
        for _ in range(rng.randrange(0, 4)):
            descs = []
            if rng.random() < 0.9:
                descs.append((b.REPORT_REF, bytes([rng.randrange(256),
                                                   rng.choice((1, 1, 2, 3, 0,
                                                               9))])))
            if rng.random() < 0.85:
                descs.append((b.CCCD, b"\0\0"))
            rng.shuffle(descs)
            props = rng.choice((b.READ | b.NOTIFY, b.READ | b.NOTIFY,
                                b.READ | b.WRITE, b.READ))
            chars.append(b.char(0x2A4D, props, bytes(8), descs))
        if rng.random() < 0.5:
            chars.append(b.char(0x2A4C, b.WRITE_NR, b"\0"))
        rng.shuffle(chars)
        services.append((0x1812, chars))
        if rng.random() < 0.5:
            services.append(rng.choice((b.battery(), (b.VENDOR_UUID, []),
                                        (0x180A, [b.char(0x2A29, b.READ,
                                                         b"maker")]))))
    return b.gatt_db(services)


def gatt_expected(db):
    """What a HID host should find in a database: from its attributes,
    by the specification's layout - not by asking it"""
    svcs, reps = [], []
    i = 0
    while i < len(db):
        a = db[i]
        if a.uuid == 0x2800 and a.value == b"\x12\x18":
            members = [x for x in db if a.handle < x.handle <= a.end]
            decls = [x for x in members if x.uuid == 0x2803]
            maps = [x for x in members if x.uuid == 0x2A4B and
                    any(d.value[1:3] == x.handle.to_bytes(2, "little")
                        for d in decls)]
            svcs.append((a.handle, a.end,
                         maps[0].value[:512] if maps else b""))
            for k, d in enumerate(decls):
                props = d.value[0]
                vh = int.from_bytes(d.value[1:3], "little")
                uuid = int.from_bytes(d.value[3:5], "little")
                if uuid != 0x2A4D:
                    continue
                end = decls[k + 1].handle - 1 if k + 1 < len(decls) else a.end
                descs = [x for x in members if vh < x.handle <= end]
                cccd = next((x.handle for x in descs if x.uuid == 0x2902), 0)
                ref = next((x for x in descs if x.uuid == 0x2908), None)
                if ref is not None:
                    rid, t = ref.value[0], ref.value[1]
                    t = t if 1 <= t <= 3 else 0xFF
                else:
                    rid, t = 0, 1 if props & 0x10 else 0
                on = int(t == 1 and cccd != 0 and props & 0x10 != 0)
                reps.append("report %d cccd %d ref %d id %d type %d on %d "
                            "service %d" % (vh, cccd, ref.handle if ref else 0,
                                            rid, t, on, len(svcs) - 1))
        i += 1
    return svcs, reps


def gatt_dialog(binary, dev):
    """The kernel's client asking, the server answering: what the
    client found, and the answers it was given"""
    sys.path.insert(0, os.path.join(ROOT, "scripts"))
    import btadapter as b
    p = subprocess.Popen([binary, "--dialog"], stdin=subprocess.PIPE,
                         stdout=subprocess.PIPE, text=True)
    answers, line = [], ""
    while True:
        line = p.stdout.readline().strip()
        if not line or line.startswith("done"):
            break
        rsp = b.att_serve(dev, bytes.fromhex(line))
        answers.append(rsp)
        p.stdin.write(rsp.hex() + "\n")
        p.stdin.flush()
    rest = p.stdout.read()
    p.wait(timeout=30)
    return line + "\n" + rest, answers, p.returncode


def gatt_finds(binary, rng):
    """The kernel's GATT client against scripts/btadapter.py's server:
    the keyboard of t_bthid, a watch with no HID service, the keyboard
    over a link that is not encrypted, and databases made at random -
    each time the services, Report Maps and reports the client found
    must be what the database holds. Returns (what went wrong, the
    answers given, as seeds)"""
    sys.path.insert(0, os.path.join(ROOT, "scripts"))
    import btadapter as b
    wrong, seeds = [], []

    def transcript(answers):
        return b"".join(len(a).to_bytes(2, "little") + a for a in answers)

    kb = b.Keyboard()
    out, answers, rc = gatt_dialog(binary, GattDevice(kb.db))
    svcs, reps = gatt_expected(kb.db)
    want = "done 0 0\n" + "".join("service %d %d map %s\n" % (s, e, m.hex())
                                  for s, e, m in svcs) + \
        "".join(r + "\n" for r in reps)
    if out != want or rc != 0:
        wrong.append("the keyboard: got %r, want %r" % (out, want))
    seeds.append(transcript(answers))
    out, answers, rc = gatt_dialog(binary, GattDevice(b.Watch().db))
    if not out.startswith("done -1 256\n") or "service" in out:
        wrong.append("the watch (no HID service): %r" % out)
    seeds.append(transcript(answers))
    out, answers, rc = gatt_dialog(binary, GattDevice(kb.db, False))
    if not out.startswith("done -1 5\n"):
        wrong.append("the keyboard, not encrypted: %r" % out)
    seeds.append(transcript(answers))

    for round_ in range(GATT_ROUNDS):
        db = gatt_random_db(rng)
        out, answers, rc = gatt_dialog(binary, GattDevice(db))
        svcs, reps = gatt_expected(db)
        head = "done 0 0\n"        # found; switching nothing on is no error
        want = "".join("service %d %d map %s\n" % (s, e, m.hex())
                       for s, e, m in svcs) + "".join(r + "\n" for r in reps)
        if rc != 0 or out != head + want:
            wrong.append("random database %d: got %r, want %r"
                         % (round_, out, head + want))
        if round_ < 20:
            seeds.append(transcript(answers))
    return wrong, seeds


GATT_ROUNDS = 200


def gatt_names(binary, rng):
    """The kernel's client for a device's name (GAP's Device Name)
    against scripts/btadapter.py's server: names of every length up to
    and past what one answer holds - the client takes the rest with
    Read Blob, up to the first answer past GATT_NAME_KEEP (32) bytes,
    so 41 at the smallest MTU - and a device without one. Returns (what
    went wrong, the answers given, as seeds)"""
    sys.path.insert(0, os.path.join(ROOT, "scripts"))
    import btadapter as b
    wrong, seeds = [], []

    def dialog(db):
        p = subprocess.Popen([binary, "--name"], stdin=subprocess.PIPE,
                             stdout=subprocess.PIPE, text=True)
        dev, answers, line = GattDevice(db), [], ""
        while True:
            line = p.stdout.readline().strip()
            if not line or line.startswith("done"):
                break
            rsp = b.att_serve(dev, bytes.fromhex(line))
            answers.append(rsp)
            p.stdin.write(rsp.hex() + "\n")
            p.stdin.flush()
        p.stdin.close()
        p.wait(timeout=30)
        return line, answers, p.returncode

    def transcript(answers):
        return b"".join(len(a).to_bytes(2, "little") + a for a in answers)

    names = [b"", b"x" * 18, b"x" * 19, b"x" * 20, b"y" * 41, b"z" * 42,
             b"q" * 248, "Kitchen earbuds Zo\u00eb's pair".encode()]
    names += [bytes(rng.randrange(256) for _ in range(rng.randrange(60)))
              for _ in range(GATT_ROUNDS)]
    for k, name in enumerate(names):
        db = b.gatt_db([b.gap("", 0x0941), b.battery()])
        next(a for a in db if a.uuid == 0x2A00).value = name
        got, answers, rc = dialog(db)
        want = ("done 0 0 name " + name[:41].hex()).strip()
        if rc != 0 or got != want:
            wrong.append("a name of %d bytes: got %r, want %r"
                         % (len(name), got, want))
        if k < 20:
            seeds.append(transcript(answers))
    got, answers, rc = dialog(b.gatt_db([b.battery()]))
    if rc != 0 or got != "done -1 10 name":
        wrong.append("no name: got %r" % got)
    seeds.append(transcript(answers))
    return wrong, seeds


def build_btkind(workdir):
    """kernel/btkind.c, linked in kstub/ like gatt.c"""
    kstub = os.path.join(FUZZ, "kstub")
    binary = os.path.join(workdir, "bkharness")
    cmd = ["gcc", "-I", os.path.join(kstub, "include"),
           "-fsanitize=address,undefined", "-fno-sanitize-recover=undefined",
           "-fno-omit-frame-pointer", "-g", "-O1", "-Wall",
           "-o", binary, os.path.join(FUZZ, "btkind_harness.c"),
           os.path.join(kstub, "btkind.c")]
    out = subprocess.run(cmd, capture_output=True, text=True)
    if out.returncode != 0:
        print(out.stderr[:3000])
        raise SystemExit("the btkind harness could not be built")
    return binary


def btkind_names(binary, rng):
    """A Bluetooth device's name made fit to show (btkind_name) against
    Python's own UTF-8 decoder: each character Python reads whole is
    kept as it is, every byte of what it will not read and every
    control character becomes '?', a zero ends it, and nothing is cut
    in two to fit. Returns what went wrong."""
    def whole(chunk):
        try:
            return len(chunk.decode("utf-8")) == 1
        except UnicodeDecodeError:
            return False

    def want(src, room):
        out, i = b"", 0
        while i < len(src) and src[i]:
            k = next((k for k in range(1, 5)
                      if i + k <= len(src) and whole(src[i:i + k])), 0)
            if k == 0 or (k == 1 and (src[i] < 0x20 or src[i] == 0x7F)):
                if len(out) + 1 > room - 1:
                    break
                out, i = out + b"?", i + 1
                continue
            if len(out) + k > room - 1:
                break
            out, i = out + src[i:i + k], i + k
        return out

    pieces = ["Pixel 8", "Zo\u00eb", "\u0141\u00f3d\u017a", "\u65e5\u672c",
              "\U0001f3a7", "\u00a0"]
    names = []
    for _ in range(400):
        kind = rng.randrange(3)
        if kind == 0:             # bytes of any kind
            names.append(bytes(rng.randrange(256)
                               for _ in range(rng.randrange(48))))
        elif kind == 1:           # good UTF-8, cut anywhere
            text = "".join(rng.choice(pieces) for _ in range(rng.randrange(8)))
            raw = text.encode()
            names.append(raw[:rng.randrange(len(raw) + 1)])
        else:                     # the edges: overlong, surrogates, past U+10FFFF
            names.append(bytes(rng.choice([0xC0, 0xC1, 0xE0, 0xED, 0xF0,
                                           0xF4, 0xF5, 0x80, 0xBF, 0x9F,
                                           0x8F, 0x90, 0xA0, 0x41, 0x7F,
                                           0x1B, 0x00])
                               for _ in range(rng.randrange(12))))
    wrong = []
    for room in (1, 2, 5, 32):
        p = subprocess.run([binary, "--name", str(room)], capture_output=True,
                           text=True, input="".join(n.hex() + "\n"
                                                    for n in names))
        got = p.stdout.splitlines()
        if p.returncode != 0 or len(got) != len(names):
            wrong.append("room %d: the harness failed (%d)" % (room,
                                                               p.returncode))
            continue
        for n, g in zip(names, got):
            if g != want(n, room).hex():
                wrong.append("room %d, %s: got %s, want %s"
                             % (room, n.hex(), g, want(n, room).hex()))
    return wrong


def btkind_seeds():
    """Advertising data of the kinds about: flags, a maker's bytes
    (Apple's earbuds, Microsoft's Swift Pair, Samsung), an appearance,
    lists of services, service data, names"""
    def ad(kind, data):
        return bytes([len(data) + 1, kind]) + data
    return [
        ad(0x01, b"\x06") + ad(0xFF, bytes.fromhex("4c0007190220")),
        ad(0xFF, bytes.fromhex("0600030080")) + ad(0x09, b"Desk"),
        ad(0xFF, bytes.fromhex("75000102")) + ad(0x19, b"\x41\x09"),
        ad(0x19, b"\xc2\x03") + ad(0x03, b"\x12\x18\x0f\x18"),
        ad(0x02, b"\x0d\x18") + ad(0x16, b"\xaa\xfe\x10\x00"),
        ad(0x09, "Zo\u00eb's \U0001f3a7".encode()),
        ad(0x08, b"\xc3"),
        bytes.fromhex("0c0420"),            # a class of device first
        b""]


def build_a2dp(workdir):
    """The kernel's a2dp.c and sbc.c, linked in kstub/ like gatt.c"""
    kstub = os.path.join(FUZZ, "kstub")
    binary = os.path.join(workdir, "aharness")
    cmd = ["gcc", "-I", os.path.join(kstub, "include"),
           "-fsanitize=address,undefined", "-fno-sanitize-recover=undefined",
           "-fno-omit-frame-pointer", "-g", "-O1", "-Wall",
           "-o", binary, os.path.join(FUZZ, "a2dp_harness.c"),
           os.path.join(kstub, "a2dp.c"), os.path.join(kstub, "sbc.c")]
    out = subprocess.run(cmd, capture_output=True, text=True)
    if out.returncode != 0:
        print(out.stderr[:3000])
        raise SystemExit("the A2DP harness could not be built")
    return binary


class A2dpDialog:
    """The kernel's A2DP source (the harness, --dialog) and the
    headphones of scripts/btsink.py talking: what either says is handed
    to the other, and the clock moves in the links thread's steps"""
    def __init__(self, binary, seps, media_mtu=895):
        sys.path.insert(0, os.path.join(ROOT, "scripts"))
        import btsink
        self.p = subprocess.Popen([binary, "--dialog"], stdin=subprocess.PIPE,
                                  stdout=subprocess.PIPE, text=True)
        self.out = []               # the headphones' frames, not yet heard
        self.said = []              # all of them: the seed
        self.state = ""
        self.sink = btsink.Sink(self.heard, seps=seps, media_mtu=media_mtu,
                                pending=False)
        self.wait_ok()

    def heard(self, cid, data):
        self.out.append((cid, bytes(data)))
        self.said.append((cid, bytes(data)))

    def wait_ok(self):
        while True:
            line = self.p.stdout.readline()
            if not line:
                raise EOFError("the harness ended (%s)" % self.p.wait())
            line = line.strip()
            if line == "ok":
                return
            if line.startswith("send "):
                parts = line.split(" ")
                self.sink.frame(int(parts[1], 16), bytes.fromhex(
                    parts[2] if len(parts) > 2 else ""))
            elif line.startswith("state "):
                self.state = line[6:]

    def cmd(self, text):
        self.p.stdin.write(text + "\n")
        self.p.stdin.flush()
        self.wait_ok()

    def step(self, ms=10):
        while self.out:
            cid, data = self.out.pop(0)
            self.cmd("rx %04x %s" % (cid, data.hex()))
        self.cmd("tick %d" % ms)

    def settle(self, steps=100):
        """Until the stream is open or has failed: (state number, text)"""
        for _ in range(steps):
            self.step()
            self.cmd("state")
            n = int(self.state.split(" ", 1)[0])
            if n in (9, 13):
                break
        n, text = self.state.split(" ", 1)
        return int(n), text

    def seed(self):
        return b"".join(struct.pack("<HH", c, len(d)) + d
                        for c, d in self.said)

    def close(self):
        self.p.stdin.close()
        self.p.stdout.read()
        return self.p.wait(timeout=30)


def a2dp_choice(seps, mtu):
    """What a source should configure, from A2DP 1.3 (4.3.2) and the
    kernel's stated preferences - worked out here from the end points,
    not by asking it: (configuration bytes or None, the text or why,
    whether the stream opens). It does not when a frame and the RTP
    header do not fit in the transport channel's MTU, which is learnt
    only after the configuration."""
    sys.path.insert(0, os.path.join(ROOT, "scripts"))
    import btsink
    free = [s for s in seps if not s.in_use and s.media == 0 and s.sink][:8]
    if not free:
        return None, "it has no sound sink free", False
    why = None
    for s in free:
        c = s.info
        if s.codec != 0 or len(c) < 4:
            continue
        if not c[0] & 0x10:
            why = "it does not take 48 kHz sound"
            continue
        if not c[1] & 0x04:
            why = "it takes only four subbands"
            continue
        modes = [(0x02, "stereo", 51), (0x01, "joint stereo", 51),
                 (0x04, "dual channel", 29), (0x08, "mono", 29)]
        mode = next((m for m in modes if c[0] & m[0]), None)
        block = next((b for b in (0x10, 0x20, 0x40, 0x80) if c[1] & b), None)
        if mode is None or block is None or not c[1] & 0x03:
            why = "its SBC capabilities are empty"
            continue
        lo = max(c[2], 2)
        pool = min(mode[2], c[3])
        if pool < lo:
            why = "its bitpool range is one SBC cannot use"
            continue
        alloc = 0x01 if c[1] & 0x01 else 0x02
        cfg = bytes([0x10 | mode[0], block | 0x04 | alloc, lo, pool])
        # the frame's length from its header (A2DP 1.3, 12.9)
        head = bytes([0x9C, 3 << 6 | {0x80: 0, 0x40: 1, 0x20: 2,
                                      0x10: 3}[block] << 4 |
                      {0x08: 0, 0x04: 1, 0x02: 2, 0x01: 3}[mode[0]] << 2 |
                      (0 if alloc == 0x01 else 1) << 1 | 1, pool, 0])
        if 13 + btsink.sbc_frame_length(head) > min(mtu, 1000):
            return cfg, "its transport channel is too small for a frame", \
                False
        return cfg, "SBC, 48 kHz, %s, bitpool %d" % (mode[1], pool), True
    return None, why or "it takes no SBC sound", False


def a2dp_random_seps(rng):
    """End points as devices might offer them: sources, sinks in use,
    video, AAC, and SBC sinks with any capabilities at all"""
    sys.path.insert(0, os.path.join(ROOT, "scripts"))
    import btsink as s
    seps, seids = [], rng.sample(range(1, 63), 6)
    for k in range(rng.randrange(0, 7)):
        codec = rng.choice((0, 0, 0, 2))
        if codec == 0:
            def bits(mask):
                return sum(b for b in (1, 2, 4, 8, 16, 32, 64, 128)
                           if b & mask and rng.random() < 0.6)
            info = bytes([bits(0xF0) | bits(0x0F),
                          bits(0xF0) | bits(0x0C) | bits(0x03),
                          rng.choice((0, 1, 2, 2, 10, 30, 40, 60)),
                          rng.choice((0, 1, 2, 20, 29, 35, 51, 53, 64, 250))])
            if rng.random() < 0.5:      # what most do take
                info = bytes([info[0] | 0x10, info[1] | 0x04]) + info[2:]
        else:
            info = bytes([0x80, 0x01, 0x8C, 0x84, 0xE2, 0x00])
        seps.append(s.Sep(seids[k], media=int(rng.random() < 0.15),
                          sink=rng.random() < 0.85, codec=codec, info=info,
                          in_use=rng.random() < 0.2,
                          delay=rng.random() < 0.3))
    return seps


def a2dp_heard(sbc, channels):
    """FFmpeg's decoding of what the headphones were sent, a tenth of a
    second from half a second in: each channel's amplitude at 440 and
    1000 Hz. (In as many channels as were sent: FFmpeg would spread one
    over two at 3 dB down each.)"""
    out = subprocess.run(["ffmpeg", "-hide_banner", "-loglevel", "error",
                          "-f", "sbc", "-i", "-", "-f", "s16le", "-ac",
                          str(channels), "-"], input=bytes(sbc),
                         capture_output=True, timeout=60).stdout
    pcm = struct.unpack("<%dh" % (len(out) // 2), out[:len(out) // 2 * 2])
    seg = slice(24000, 28800)

    def amp(x, f):
        w = 2 * math.pi * f / 48000
        c, s1, s2 = 2 * math.cos(w), 0.0, 0.0
        for v in x:
            s1, s2 = v + c * s1 - s2, s1
        return math.sqrt(max(s1 * s1 + s2 * s2 - c * s1 * s2, 0)) / len(x) * 2
    chans = [pcm[k::channels][seg] for k in range(channels)]
    if len(chans[0]) < 4800:
        return None
    return [[amp(ch, f) for f in (440, 1000)] for ch in chans]


def a2dp_finds(binary, rng):
    """The kernel's A2DP source against scripts/btsink.py's headphones:
    the end points of t_bta2dp's pair, sinks that take only joint
    stereo, two channels or one, and end points made at random - each
    time the configuration has to be what the specification and the
    kernel's preferences give for them (or the stream has to fail, and
    say why), the headphones must find nothing wrong, and a tone played
    into the four fixed ones, decoded by FFmpeg, has the left note on
    the left and the right one on the right (both on both, mixed, in
    one channel). Returns (what went wrong, the conversations, as
    seeds)"""
    sys.path.insert(0, os.path.join(ROOT, "scripts"))
    import btsink as s
    wrong, seeds = [], []
    # a triangle wave's fundamental is 8/pi^2 of its peak, 16000
    full = 8 / math.pi ** 2 * 16000
    fixed = [
        ("t_bta2dp's headphones", s.default_seps(), 895,
         [[full, 0], [0, full]]),
        ("joint stereo only", [s.Sep(2, info=s.sbc_caps(modes=0x01, hi=35))],
         672, [[full, 0], [0, full]]),
        ("two channels only", [s.Sep(1, info=s.sbc_caps(modes=0x04))], 895,
         [[full, 0], [0, full]]),
        ("one channel only", [s.Sep(7, info=s.sbc_caps(modes=0x08,
                                                         blocks=0x40))],
         300, [[full / 2, full / 2]]),
    ]
    for name, seps, mtu, want in fixed:
        d = A2dpDialog(binary, seps, mtu)
        n, text = d.settle()
        cfg, expect, _ = a2dp_choice(seps, mtu)
        if n != 9 or text != expect or d.sink.config[1] != cfg:
            wrong.append("%s: %d %r, want %r %s" % (name, n, text, expect,
                                                    cfg.hex()))
        else:
            for _ in range(100):        # a second of the tone
                d.cmd("tone 480 440 1000")
                d.step()
            for _ in range(300):        # and the quiet, until it suspends
                d.step()
                if d.sink.state == "open":
                    break
            got = a2dp_heard(d.sink.sbc, len(want)) \
                if shutil.which("ffmpeg") else want
            if got is None or any(
                    abs(g - w) > (0.12 * w if w else 0.01 * full)
                    for gc, wc in zip(got, want) for g, w in zip(gc, wc)):
                wrong.append("%s: heard %s, want %s" % (name, got, want))
            frames = sorted(set(p[3] for p in d.sink.packets))
            size = s.sbc_frame_length(bytes(d.sink.sbc[:4]))
            if frames != [min(15, (min(mtu, 1000) - 13) // size)]:
                wrong.append("%s: %s frames to a packet of %d, MTU %d"
                             % (name, frames, size, mtu))
        if d.sink.errors or d.sink.late:
            wrong.append("%s: the headphones found %s (and %d late)"
                         % (name, d.sink.errors[:3], d.sink.late))
        seeds.append(d.seed())
        if d.close() != 0:
            wrong.append("%s: the harness failed" % name)

    for round_ in range(A2DP_ROUNDS):
        seps = a2dp_random_seps(rng)
        mtu = rng.choice((100, 300, 672, 895, 1021))
        d = A2dpDialog(binary, seps, mtu)
        n, text = d.settle()
        cfg, expect, opens = a2dp_choice(seps, mtu)
        got = d.sink.config[1] if d.sink.config else None
        if (n, text, got) != (9 if opens else 13, expect, cfg):
            wrong.append("random end points %d (%s): got %d %r %s, want %r %s"
                         % (round_, [(x.seid, x.media, x.sink, x.in_use,
                                      x.codec, x.info.hex()) for x in seps],
                            n, text, got and got.hex(), expect,
                            cfg and cfg.hex()))
        elif opens:
            for _ in range(20):
                d.cmd("tone 480 440 1000")
                d.step()
        if d.sink.errors or d.sink.late:
            wrong.append("random end points %d: the headphones found %s"
                         % (round_, d.sink.errors[:3]))
        if d.close() != 0:
            wrong.append("random end points %d: the harness failed" % round_)
        if round_ < 20:
            seeds.append(d.seed())
    return wrong, seeds


A2DP_ROUNDS = 150


def hid_seeds():
    """Report descriptors the way devices write them - a boot keyboard,
    media keys as an array under report ids, media keys as one bit
    each - with reports for them (scripts/usbredir.py builds the same
    ones for t_usbmedia)"""
    import struct
    sys.path.insert(0, os.path.join(ROOT, "scripts"))
    import usbredir as u
    media = (u.usage_page(0x0C) + u.usage(0x01) + u.collection(1) +
             u.report_id(2) + u.logical_min(0) + u.logical_max(0x23C) +
             u.usage_min(0) + u.usage_max(0x23C) + u.report_size(16) +
             u.report_count(1) + u.input_(0) + u.end_collection())
    bits = (u.usage_page(0x0C) + u.usage(0x01) + u.collection(1) +
            u.logical_min(0) + u.logical_max(1) + u.report_size(1) +
            u.report_count(8) + b"".join(u.usage(x) for x in
                                         (0xE9, 0xEA, 0xE2, 0xCD, 0xB5,
                                          0xB6, 0xB7, 0xB0)) +
            u.input_(2) + u.end_collection())

    def case(desc, *reports):
        return (struct.pack("<H", len(desc)) + desc +
                b"".join(bytes([len(r)]) + bytes(r) for r in reports))
    return [case(u.BOOT_KEYBOARD, [0, 0, 4, 5, 0, 0, 0, 0], [2] + [0] * 7),
            case(media, [2, 0xE9, 0], [2, 0, 0], [1, 1], [3, 1, 2]),
            case(bits, [1], [0xFF], [0]),
            case(u.BOOT_KEYBOARD + media, [2, 0xE2, 0], [0] * 8)]


def build_touchpad(workdir):
    """The kernel's touchpad.rs; an overflowing sum ends it, as it would the
    kernel"""
    binary = os.path.join(workdir, "touchpad")
    must(["rustc", "--edition", "2021", "-O", "-g",
          "-C", "overflow-checks=on", "-C", "debug-assertions=on",
          "-o", binary, os.path.join(ROOT, "tests", "hw",
                                     "touchpad_host.rs")], "the touchpad")
    return binary


def touchpad_seeds():
    """Pads as their makers describe them, and fingers on them: sliding,
    tapping, five at once, the pad pressed"""
    import hidpad
    seeds = []
    for pad in (hidpad.Pad(), hidpad.Pad(fingers=2, unit=hidpad.INCH),
                hidpad.Pad(ids=False, mouse=False, fingers=1, size=None),
                hidpad.Pad(confidence=False, points=(4095, 4095))):
        b = struct.pack("<H", len(pad.descriptor)) + pad.descriptor
        now = 4294967000                # (the clock wraps on the way)
        for k in range(30):
            fingers = [(i, 200 * i + 9 * k, 300 + 11 * k, 3 if i < 4 else 1)
                       for i in range((0, 1, 1, 2, 3, 5)[k // 5])]
            for r in pad.reports(fingers, buttons=int(k % 7 == 6), stamp=k):
                b += struct.pack("<IIH", now & 0xFFFFFFFF, 300 * k, len(r)) + r
            now += 10
            if k % 5 == 4:
                b += struct.pack("<IIH", now & 0xFFFFFFFF, 0, 0)
        seeds.append(b)
    return seeds


def build_wpa(workdir):
    """The kernel's wpa.c, with the programs' WPA and AES headers it
    builds on (user/uwpa.h, user/uaes.h)"""
    binary = os.path.join(workdir, "wharness")
    must(["gcc", *SAN, "-w", "-I", ROOT, "-o", binary,
          os.path.join(FUZZ, "wpa_harness.c"),
          os.path.join(ROOT, "kernel", "wpa.c")], "the WPA harness")
    return binary


def build_wlan(workdir):
    """The kernel's wlan.c: the 802.11 frames a station reads"""
    binary = os.path.join(workdir, "lharness")
    must(["gcc", *SAN, "-w", "-I", ROOT, "-o", binary,
          os.path.join(FUZZ, "wlan_harness.c"),
          os.path.join(ROOT, "kernel", "wlan.c")], "the 802.11 harness")
    return binary


def build_tfs4(workdir):
    """The kernel's tfs4.c and its block cache (bcache.c), with stand-ins
    for what they reach past the disk: interrupts, the heap (the
    host's), page frames, the clock, the partition table and the task's
    rights. The block layer is the harness's own."""
    tree = os.path.join(workdir, "tfs4")
    inc = os.path.join(tree, "kernel", "include")
    os.makedirs(inc)
    os.makedirs(os.path.join(tree, "kernel64"))
    for name in ("tfs4.h", "fsbackend.h", "fs.h", "part.h", "rtc.h",
                 "bcache.h", "journal.h"):
        shutil.copy(os.path.join(ROOT, "kernel", "include", name), inc)
    for name in ("tfs4.c", "bcache.c", "journal.c"):
        shutil.copy(os.path.join(ROOT, "kernel", name),
                    os.path.join(tree, "kernel"))
    stubs = {
        "blk.h": "#include <stdint.h>\nint blk_present(void);\n"
                 "uint32_t blk_sectors(void);\n"
                 "int blk_read(uint32_t lba, uint32_t n, void *buf);\n"
                 "int blk_write(uint32_t lba, uint32_t n, const void *buf);\n"
                 "int blk_current(void);\nint blk_use(int i);\n"
                 "int blk_flush(void);\n"
                 "int blk_read_on(int d, uint32_t lba, uint32_t n, void *buf);\n"
                 "int blk_write_on(int d, uint32_t lba, uint32_t n,"
                 " const void *buf);\n"
                 "int blk_flush_on(int d);\n",
        "pmm.h": "#include <stdint.h>\n#define PAGE_SIZE 4096u\n"
                 "uint32_t pmm_alloc_frame(void);\n"
                 "uint32_t pmm_ram_kib(void);\n",
        "pit.h": "#include <stdint.h>\nuint32_t pit_ticks(void);\n",
        "random.h": "#include <stdint.h>\n"
                    "void random_bytes(void *out, uint32_t n);\n",
        "heap.h": "#include <stdlib.h>\n#define kmalloc malloc\n"
                  "#define kfree free\n",
        "string.h": "#include <string.h>\n",
        "printk.h": "int printk(const char *fmt, ...);\n",
        "io.h": "typedef unsigned long irqflags_t;\n"
                "static inline irqflags_t irq_save(void) { return 0; }\n"
                "static inline void irq_restore(irqflags_t f) { (void)f; }\n",
        "user.h": "#define USER_ADMIN 2\n"
                  "int user_is_system_file(const char *name);\n",
    }
    for name, text in stubs.items():
        with open(os.path.join(inc, name), "w") as f:
            f.write(text)
    with open(os.path.join(tree, "kernel64", "task64.h"), "w") as f:
        f.write("int task64_level(void);\nint task64_uid(void);\n"
                "int task64_slot_open(int slot);\n"
                "int task64_umask(void);\n")
    binary = os.path.join(workdir, "t4harness")
    must(["gcc", *SAN, "-w", "-I", os.path.join(tree, "kernel"), "-o", binary,
          os.path.join(FUZZ, "tfs4_harness.c"),
          os.path.join(tree, "kernel", "tfs4.c"),
          os.path.join(tree, "kernel", "bcache.c"),
          os.path.join(tree, "kernel", "journal.c")], "the TFS4 harness")
    return binary


def build_medfs(workdir):
    """The file systems of sticks and cards, the kernel's fat.c,
    rust/exfat.rs and rust/ntfs.rs behind its medfs.c, with stand-ins for
    the block layer, the clock and the lock. The Rust part is the kernel's own source with
    its own kernel.rs under it, built for this machine; a sum that
    overflows or an index past an array ends it as it would the kernel."""
    tree = os.path.join(workdir, "medfs")
    inc = os.path.join(tree, "kernel", "include")
    rust = os.path.join(tree, "rust")
    os.makedirs(inc)
    os.makedirs(rust)
    for name in ("fat.h", "exfat.h", "ntfs.h", "medfs.h", "fs.h", "rtc.h",
                 "format.h", "random.h"):
        shutil.copy(os.path.join(ROOT, "kernel", "include", name), inc)
    for name in ("fat.c", "medfs.c", "format.c"):
        shutil.copy(os.path.join(ROOT, "kernel", name),
                    os.path.join(tree, "kernel"))
    for name in ("exfat.rs", "mkexfat.rs", "medfs.rs", "ntfs.rs",
                 "kernel.rs"):
        shutil.copy(os.path.join(ROOT, "kernel", "rust", name), rust)
    stubs = {
        "blk.h": "#include <stdint.h>\nint blk_present(void);\n"
                 "int blk_current(void);\nvoid blk_rewritten(int d);\n"
                 "int blk_count(void);\nint blk_is_card(int d);\n"
                 "uint32_t blk_sectors_of(int d);\nint blk_flush_on(int d);\n"
                 "int blk_read_on(int d, uint32_t lba, uint32_t n, void *buf);\n"
                 "int blk_write_on(int d, uint32_t lba, uint32_t n,"
                 " const void *buf);\n"
                 "void *blk_memory(uint32_t bytes);\n",
        "string.h": "#include <string.h>\n",
        # (as large as the kernel's, which is what Rust has it as)
        "kmutex.h": "#pragma once\nstruct kmutex { void *owner, *rest[7]; };\n"
                    "#define KMUTEX_INIT(n) { 0 }\n"
                    "void kmutex_lock(struct kmutex *m);\n"
                    "void kmutex_unlock(struct kmutex *m);\n"
                    "int kmutex_mine(struct kmutex *m);\n",
    }
    for name, text in stubs.items():
        with open(os.path.join(inc, name), "w") as f:
            f.write(text)
    with open(os.path.join(rust, "lib.rs"), "w") as f:
        f.write("#![no_std]\n#![allow(dead_code, unused_imports)]\n"
                "mod exfat;\nmod kernel;\nmod medfs;\nmod mkexfat;\n"
                "mod ntfs;\n")
    lib = os.path.join(rust, "libexfat.a")
    must(["rustc", "--edition", "2021", "--crate-type", "staticlib",
          "-C", "panic=abort", "-C", "opt-level=1", "-C", "lto=fat", "-g",
          "-C", "overflow-checks=on", "-C", "debug-assertions=on",
          os.path.join(rust, "lib.rs"), "-o", lib], "exFAT and NTFS in Rust")
    binary = os.path.join(workdir, "medfsharness")
    must(["gcc", *SAN, "-w", "-I", os.path.join(tree, "kernel"), "-o", binary,
          os.path.join(FUZZ, "medfs_harness.c"),
          os.path.join(tree, "kernel", "fat.c"),
          os.path.join(tree, "kernel", "medfs.c"),
          os.path.join(tree, "kernel", "format.c"), lib],
         "the harness of FAT, exFAT and NTFS")
    return binary


# (mtools believes the locale about the letters it is given)
MTOOLS = dict(os.environ, LC_ALL="C.UTF-8", MTOOLS_SKIP_CHECK="1")


def fat_image(path, bits, kib, spc, label="CARD"):
    with open(path, "wb") as f:
        f.truncate(kib * 1024)
    subprocess.run(["mkfs.fat", "-F", str(bits), "-s", str(spc), "-n", label,
                    path], check=True, capture_output=True)


def fat_seeds(workdir):
    """Small volumes of each kind made by mkfs.fat and filled by mtools:
    folders, long names in several alphabets, a file of many clusters"""
    if not shutil.which("mkfs.fat") or not shutil.which("mcopy"):
        return []
    tree = os.path.join(workdir, "fat-tree")
    os.makedirs(os.path.join(tree, "dir", "Zdj\u0119cia z wakacji", "deep"))
    for name, data in (
            ("README.TXT", b"short\n"),
            ("dir/a longer name.txt", b"a file with a long name\n" * 40),
            ("dir/Zdj\u0119cia z wakacji/\u0141\u00f3d\u017a 01.jpeg",
             bytes(range(256)) * 30),
            ("dir/Zdj\u0119cia z wakacji/deep/empty", b"")):
        with open(os.path.join(tree, name), "wb") as f:
            f.write(data)
    seeds = []
    for bits, kib, spc in ((12, 96, 1), (12, 160, 4), (16, 2200, 1),
                           (32, 128, 1)):
        img = os.path.join(workdir, "fat-seed.img")
        fat_image(img, bits, kib, spc)
        subprocess.run(["mcopy", "-s", "-i", img,
                        os.path.join(tree, "README.TXT"),
                        os.path.join(tree, "dir"), "::/"],
                       check=True, env=MTOOLS)
        with open(img, "rb") as f:
            seeds.append(f.read())
    return seeds


EXFAT_SEED = {
    "/README.TXT": b"short\n",
    "/dir/a longer name.txt": b"a file with a long name\n" * 40,
    "/dir/Zdj\u0119cia z wakacji/\u0141\u00f3d\u017a 01.jpeg":
        bytes(range(256)) * 30,
    "/dir/with an addition": b"x" * 700,
    "/part \U0001F4F7.bin": b"v" * 700 + bytes(4300),
}


def exfat_seeds(workdir):
    """Small volumes with folders, names in several alphabets, a file in
    pieces, one whose end was never written, and somebody's addition"""
    if not exfatimg.tools():
        return []
    seeds = []
    for kib, cluster in ((128, 512), (512, 4096), (1024, 16384)):
        img = os.path.join(workdir, "exfat-seed.img")
        exfatimg.make(img, 0, cluster, "Zdj\u0119cia", sectors=kib * 2)
        v = exfatimg.Volume(img)
        v.mkdir("/dir")
        v.mkdir("/dir/Zdj\u0119cia z wakacji")
        for name, data in EXFAT_SEED.items():
            if "part" in name:
                v.add(name, size=5000, valid=700, chained=True,
                      pieces={0: b"v" * 700 + b"stale" * 860})
            elif "addition" in name:
                v.add(name, data, extra=struct.pack(
                    "<BB18xIQ", 0xE1, 3, v.allocate(1)[0], 100))
            else:
                v.add(name, data, apart=1 if "jpeg" in name else None)
        v.close()
        with open(img, "rb") as f:
            seeds.append(f.read())
    return seeds


def exfat_cuts(binary, workdir):
    """A volume pulled out at any moment: what was finished is there, with
    its contents, and so is every other file and folder; no cluster has
    two owners, unless they are the two names of one file being renamed;
    and a volume that says nothing was being written is in order"""
    if not exfatimg.tools():
        return []
    rng, wrong, empty = random.Random(7), [], {}
    for size in ((2, 512), (3, 1024), (6, 4096)):
        empty[size] = os.path.join(workdir, "exfat-empty%d.img" % size[1])
        exfatimg.make(empty[size], *size)
    img = os.path.join(workdir, "exfat-cut.img")
    # What only costs space, or lies where nobody looks
    harmless = "belongs to nobody$|an entry behind the end$|" \
        "part of a set with no beginning$|the chain goes on behind it$"
    for _ in range(max(30, CASES)):
        size, seed = rng.choice(sorted(empty)), rng.randrange(1, 1000)
        at = int(2 ** rng.uniform(1, 12))
        shutil.copy(empty[size], img)
        run = subprocess.run([binary, "--cut", str(seed), str(at), img],
                             capture_output=True, timeout=20)
        said = run.stdout.decode("utf-8", errors="replace").splitlines()
        what = "seed %d on %s, out before write %d" % (seed, size, at)
        if run.returncode or not said or not said[-1].startswith("cut "):
            # (a volume that is full ends the model)
            if not re.search("0 bytes free|: -28$", said[-1] if said else ""):
                wrong.append((what, "\n".join(said[-3:]) + run.stderr.decode(
                    errors="replace")[-1500:]))
            continue
        have, fine = {}, harmless
        books, sets, _ = exfatimg.account(img, contents=have)
        if said[-1].endswith("moving"):
            fine += "|both have cluster"
        serious = [b for b in books if not re.search(fine, b)]
        if serious:
            wrong.append((what, "\n".join(serious)))
        if books and not exfatimg.state(img)[0]:
            wrong.append((what, "it says it is in order, and: "
                          + "\n".join(books)))
        for line in said[:-1]:
            how, _, _, crc, path = (line.split(" ", 4) + [""] * 5)[:5]
            if path not in sets:
                wrong.append((what, "%s is gone" % path))
            elif how == "file" and "%08x" % zlib.crc32(
                    have.get(path, b"")) != crc:
                wrong.append((what, "%s was finished, and is not what it "
                              "was" % path))
    return wrong


def exfat_others(binary, seeds, workdir):
    """What somebody else put on a volume: read as it was put there, still
    there with other names, its additions as well, and gone with every
    cluster given back when it is removed"""
    wrong = []
    for i, seed in enumerate(seeds):
        img = os.path.join(workdir, "exfat-other.img")
        with open(img, "wb") as f:
            f.write(seed)
        before = exfatimg.account(img)

        def run(how):
            r = subprocess.run([binary, "--" + how, img], capture_output=True,
                               timeout=60)
            books, sets, free = exfatimg.account(img)
            if r.returncode or books:
                wrong.append(("volume %d, %s" % (i, how), "\n".join(
                    books) + r.stderr.decode(errors="replace")[-1500:]))
            return r.stdout.decode(errors="replace"), sets, free
        said, _, _ = run("list")
        got = {l.split(" ", 4)[4]: tuple(l.split(" ")[2:4])
               for l in said.splitlines() if l.startswith("file ")}
        if got != {p: (str(len(b)), "%08x" % zlib.crc32(b))
                   for p, b in EXFAT_SEED.items()}:
            wrong.append(("volume %d" % i, "what is on it reads as " + said))
        _, sets, free = run("rename")
        old = {re.sub(r"/renamed as something quite long \d+ ", "/", p):
               v[:2] for p, v in sets.items()}
        if len(old) != len(before[1]) or free > before[2] or \
                not all(re.search("/renamed as[^/]*$", p) for p in sets) or \
                any(old.get(p) != before[1][p][:2] for p in EXFAT_SEED):
            wrong.append(("volume %d, renamed" % i, repr(sets)))
        _, sets, free = run("remove")
        v = exfatimg.Volume(img)
        own = 1 + -(-len(v.bits) // v.cluster) + -(-5836 // v.cluster)
        left = v.clusters - free // v.cluster - own
        v.f.close()
        # (the root may have grown for the longer names)
        if sets or not 0 <= left <= 2:
            wrong.append(("volume %d, removed" % i, "%s, %d clusters are "
                          "still taken" % (sets, left)))
    return wrong


def mutate_exfat(data, rng):
    """Damage as FAT's. Checksums go over everything exFAT says of itself
    and would keep nearly all of it from being read any further, so most
    of the time they are made right again: whoever means harm would."""
    b = bytearray(mutate_disk(data, rng))
    if len(b) != len(data) or not rng.randrange(8):
        return bytes(b)
    if 9 <= b[108] <= 12:
        n = 1 << b[108]
        s = exfatimg.rotated(b[:106] + b[108:112] + b[113:11 * n], 32)
        b[11 * n:12 * n] = struct.pack("<I", s) * (n // 4)
    for i in range(0, len(b) - 32, 32):
        n = 32 + 32 * b[i + 1]
        if b[i] == 0x85 and i + n <= len(b) and 2 <= b[i + 1] <= 18:
            struct.pack_into("<H", b, i + 2, exfatimg.rotated(
                b[i:i + 2] + b[i + 4:i + n], 16))
    return bytes(b)


def ntfs_others(binary, workdir):
    """What rust/ntfs.rs reads on volumes ntfs-3g made and filled, of
    every shape there is: byte for byte what was written, and nothing
    else; The Sleuth Kit, which has never met either, finds the same"""
    if not ntfsimg.tools():
        return [("ntfs", "ntfs-3g and sleuthkit are not installed")]
    wrong = []
    img = os.path.join(workdir, "ntfs-other.img")
    for seed, (mib, cluster, sector, scale) in enumerate((
            (48, 512, 512, 2), (24, 1024, 512, 0.5), (64, 4096, 512, 3),
            (64, 4096, 4096, 1), (90, 65536, 512, 0.5),
            (900, 2 << 20, 512, 0.2))):
        rng = random.Random(seed)
        what = "clusters of %d, sectors of %d" % (cluster, sector)
        label = "Dysk g\u0142\u00f3wny" if seed else None
        ntfsimg.make(img, mib, cluster, label, sector=sector)
        v = ntfsimg.Volume(img)
        want = ntfsimg.fill(v, rng, cluster, scale)
        v.close()
        run = subprocess.run([binary, "--list", img], capture_output=True,
                             timeout=300)
        if run.returncode:
            wrong.append((what, run.stdout.decode(errors="replace")[-300:] +
                          run.stderr.decode(errors="replace")[-1500:]))
            continue
        got = {}
        for line in run.stdout.decode(errors="replace").splitlines():
            kind, first, size, crc, path = line.split(" ", 4)
            got[path] = None if kind == "dir" else \
                int(first) if kind == "no" else (int(size), crc)
        shown = {}
        for path, b in want.items():
            if "\u732b" in path:              # (it does not fit whole)
                path = next((p for p in got if "\u732b" in p and
                             re.search("~[0-9A-F]{4}[.]jpeg$", p)), path)
            shown[path] = (len(b), "%08x" % zlib.crc32(b)) \
                if isinstance(b, bytes) else b
        bad = [p for p in sorted(set(got) | set(shown))
               if p not in got or p not in shown or got[p] != shown[p]]
        if bad:
            wrong.append((what, "%d of %d differ: %s" % (
                len(bad), len(shown), ["%s: %s, not %s" % (
                    p, got.get(p, "missing"), shown.get(p, "none"))
                    for p in bad[:4]])))
        # (The Sleuth Kit reads neither larger sectors nor larger clusters)
        if sector == 512 and cluster <= 65536:
            theirs = ntfsimg.files(img)
            bad = [p for p, b in want.items() if not isinstance(b, int) and
                   theirs.get(p[1:], 0) != b]
            if bad:
                wrong.append((what, "The Sleuth Kit differs: %s" % bad[:4]))
        os.remove(img)
    return wrong


def ntfs_seeds(workdir):
    if not ntfsimg.tools():
        return []
    seeds = []
    img = os.path.join(workdir, "ntfs-seed.img")
    for i, (kib, cluster) in enumerate(((3000, 512), (5000, 4096))):
        ntfsimg.make(img, 0, cluster, "Zdj\u0119cia", sectors=kib * 2)
        v = ntfsimg.Volume(img)
        v.mkdir("/dir")
        for k in range(60):
            v.add("/dir/a name of some length, %d" % k, b"%d" % k * 300)
        v.mkdir("/packed", attributes=ntfsimg.A_COMPRESSED)
        text = ntfsimg.text(random.Random(i), 150_000)
        v.scatter([("/packed/a", text), ("/packed/b", text[::-1]),
                   ("/plain", text[:90_000])], 3000)
        v.add("/hole", b"end", at=70_000)
        v.close()
        with open(img, "rb") as f:
            seeds.append(f.read())
    return seeds


def mutate_ntfs(data, rng):
    """Damage in the records of files and the blocks of folders, where
    every number is that everything else hangs from. (There are no sums
    to put right.)"""
    if not rng.randrange(6):
        return mutate_disk(data, rng)
    b = bytearray(data)
    places = []                               # (where, bytes of it in use)
    for m in re.finditer(b"FILE0|INDX", data):
        at = m.start()
        if at % 512 == 0 and data[at] == ord("I"):
            places.append(
                (at, 24 + struct.unpack_from("<I", data, at + 28)[0]))
        elif at % 512 == 0 and data[at + 22] & 1:
            places.append((at, struct.unpack_from("<I", data, at + 24)[0]))
    # the volume's own files first, as they are asked for the most
    for _ in range(rng.choice((1, 1, 2, 3, 8))):
        at, used = rng.choice(places[:12] if rng.randrange(3) == 0 else places)
        off = rng.randrange(4, min(used, 4088))
        if rng.randrange(2):                  # a number, whole
            off &= ~7
            width = rng.choice((2, 4, 8))
            old = int.from_bytes(b[at + off:at + off + width], "little")
            new = rng.choice((0, 1, old + 1, old - 1, old * 2, old ^ 8,
                              (1 << 8 * width) - 1, 1 << (8 * width - 1),
                              rng.randrange(70), rng.randrange(1 << 20)))
            b[at + off:at + off + width] = (new % (1 << 8 * width)).to_bytes(
                width, "little")
        else:
            b[at + off] = rng.choice((0, 1, 2, 0x11, 0x7F, 0x80, 0xFF,
                                      rng.randrange(256)))
    return bytes(b)


def exfat_model(binary, workdir):
    """What rust/exfat.rs writes, judged from outside: thousands of random
    operations on volumes of several shapes, up to three at a time and one
    of them FAT now and then, and some that fill up. fsck.exfat has to
    find nothing to fix, every cluster has to be accounted for, and The
    Sleuth Kit has to find exactly the files the harness's own model ends
    with."""
    if not exfatimg.tools():
        return [("exfat", "exfatprogs and sleuthkit are not installed")]
    kinds = [(40, 512), (64, 4096), (300, 32768), (600, 131072), (48, 1024)]
    wrong = []
    for seed in range(1, max(4, CASES // 8) + 1):
        full = seed % 4 == 0
        use = [((1, 512), (3, 4096))[seed // 4 % 2]] if full else \
            [kinds[(seed + i) % 5] for i in range(1 + seed % 3)]
        images = []
        for i, (mib, cluster) in enumerate(use):
            images.append(os.path.join(workdir, "exfat-model%d.img" % i))
            exfatimg.make(images[-1], mib, cluster, "CARD")
        if len(use) == 3:
            fat_image(images[1], 16, 65536, 4)
        what = "seed %d on %s" % (seed, use)
        run = subprocess.run([binary, "--model-full" if full else "--model",
                              str(seed), "5000"] + images,
                             capture_output=True, timeout=300)
        said = run.stdout.decode("utf-8", errors="replace")
        if run.returncode:
            wrong.append((what, said[-500:] + run.stderr.decode(
                errors="replace")[-2000:]))
            continue
        want, free = [{} for _ in use], {}
        for line in said.splitlines():
            how, vol, size, crc, path = (line.split(" ", 4) + [""] * 5)[:5]
            if how == "free":
                free[int(vol)] = int(size)
            elif how in ("dir", "file"):
                want[int(vol)][path] = \
                    "dir" if how == "dir" else (int(size), crc)
        for i, img in enumerate(images):
            if len(use) == 3 and i == 1:
                continue                 # (FAT: fat_model's to judge)
            bad = exfatimg.check(img)
            books, sets, left = exfatimg.account(img)
            if bad or books:
                wrong.append((what, bad[-800:] + "\n".join(books)))
            if left != free[i]:
                wrong.append((what, "%d bytes free, and %d by its own count"
                              % (left, free[i])))
            if exfatimg.state(img)[0]:
                wrong.append((what, "it says it is still being written to"))
            have = {}
            for path, data in exfatimg.files(img).items():
                if data is not None:
                    # (what was never written reads as zeros)
                    valid = sets[path][1] if path in sets else 0
                    data = data[:valid] + bytes(len(data) - valid)
                have[path] = "dir" if data is None else \
                    (len(data), "%08x" % zlib.crc32(data))
            if have != want[i]:
                differ = [p for p in set(have) | set(want[i])
                          if have.get(p) != want[i].get(p)]
                wrong.append((what, "%d of %d files differ from what The "
                              "Sleuth Kit finds: %s" % (
                                  len(differ), len(want[i]),
                                  sorted(differ)[:5])))
    return wrong


# A stick's name, its size in sectors, and what it is made to be. The sizes
# are where the choice of a cluster turns, and the ends: the smallest that
# is taken, and the largest a disk here can be.
FORMATS = [
    ("exfat", "", "stick", 10240), ("exfat", "TINY", "card", 16384),
    ("exfat", "Zdj\u0119cia \U0001F4F7", "stick", 0x8_0000 + 2048),
    ("exfat", "12345678901", "stick", 0x8_0001 + 2048),
    ("exfat", "KINGSTON", "card", 125_042_688),
    ("exfat", "just 32", "stick", 0x400_0000 + 2048),
    ("exfat", "LARGE", "stick", 0xFFFF_FFFF),
    ("fat32", "", "stick", 71680), ("fat32", "CARD", "card", 262144),
    ("fat32", "small 1-2_3", "stick", 1_000_003),
    ("fat32", "KINGSTON", "stick", 60_063_744),
    ("fat32", "SDHC", "card", 62_333_952),
    ("fat32", "LARGE", "stick", 0xFFFF_FFFF)]


def formats(binary, workdir):
    """What format.c makes of a medium, judged from outside: The Sleuth
    Kit has to find one partition and the file system in it, fsck.exfat
    or fsck.fat nothing to fix, and the capital letters are the ones
    mkfs.exfat writes; then the harness fills the volume as its own model
    does, and it has to be in order still. Cut off at any write, the
    medium has the whole volume or none."""
    if not exfatimg.tools() or not shutil.which("fsck.fat"):
        return [("format", "exfatprogs, dosfstools and sleuthkit are not "
                 "installed")]
    wrong, img = [], os.path.join(workdir, "format.img")
    ref = os.path.join(workdir, "format-ref.img")
    exfatimg.make(ref, 64, 4096)
    letters = exfatimg.capitals(ref)

    def run(kind, name, what, cut=0):
        r = subprocess.run([binary, "--format", kind, name, what, str(cut),
                            img], capture_output=True, text=True, timeout=120)
        if r.returncode:
            return None, r.stderr[-1500:]
        return re.match(r"(\d+) after (\d+)|$", r.stdout).groups(), ""

    def fresh(sectors):
        """A medium somebody used: a table of the newer kind, its copy at
        the end, and a volume where the new one's middle will be"""
        with open(img, "wb") as f:
            f.truncate(sectors * 512)
            f.write(b"\xEB\x58\x90-FVE-FS-" + bytes(499) + b"\x55\xAA"
                    + b"EFI PART" + b"\xA5" * 60000)
            f.seek((sectors - 33) * 512)
            f.write(b"\xA5" * 32 * 512 + b"EFI PART" + bytes(504))
            f.seek(4096 * 512)
            f.write(b"\xA5" * (6 << 20 if sectors > 20000 else 1 << 20))

    for kind, name, what, sectors in FORMATS:
        case = "%s %r on a %s of %d sectors" % (kind, name, what, sectors)
        fresh(sectors)
        said, why = run(kind, name, what)
        if not said or said[0] != "0":
            wrong.append((case, "%s %s" % (said, why)))
            continue
        start = 8192 if what == "card" else 2048
        table = subprocess.run(["mmls", "-t", "dos", img],
                               capture_output=True, text=True).stdout
        parts = re.findall(r"^\d+:\s+\d+:\d+\s+(\d+)\s+(\d+)\s+\d+\s+"
                           r".*\(0x(\w+)\)", table, re.M)
        if parts != [("%010d" % start, "%010d" % (sectors - 1),
                      "07" if kind == "exfat" else "0c")]:
            wrong.append((case, "the table: " + table))
        with open(img, "rb") as f:
            f.seek((sectors - 34) * 512)
            if f.read(34 * 512).strip(b"\0"):
                wrong.append((case, "the old table's copy is still there"))
        stat = subprocess.run(["fsstat", "-o", str(start), img],
                              capture_output=True, text=True,
                              errors="replace", env=exfatimg.ENV).stdout
        if kind == "exfat":
            at = start * 512
            found = exfatimg.label(img, at)
            bad = exfatimg.check(img, at)
            if sectors < 1 << 30:    # (a look at every cluster)
                books, sets, _ = exfatimg.account(img, at)
                bad += "\n".join(books)
                if sets:
                    bad += "it is not empty: %s" % sorted(sets)
            if exfatimg.capitals(img, at) != letters:
                bad += "the capital letters are not mkfs.exfat's"
            good = "File System Type: exFAT" in stat
        else:
            part = img + ".part"
            with open(img, "rb") as f, open(part, "wb") as p:
                p.truncate((sectors - start) * 512)
                exfatimg.copy_held(f, p, start * 512, 0,
                                   (sectors - start) * 512)
            r = subprocess.run(["fsck.fat", "-n", "-v", part],
                               capture_output=True, text=True)
            bad = r.stdout[-1500:] if r.returncode else ""
            size = int(re.search(r"(\d+) bytes per cluster",
                                 r.stdout).group(1))
            data = int(re.search(r"Data area starts at byte (\d+)",
                                 r.stdout).group(1))
            if (start * 512 + data) % size:
                bad += "the clusters start in the middle of one"
            os.unlink(part)
            names = [re.search(p, stat) for p in (
                r"Volume Label \(Boot Sector\): (.*)",
                r"Volume Label \(Root Directory\): (.*)")]
            found = names[1].group(1).strip() if names[1] else None
            if names[0] and names[0].group(1).strip() != (
                    found or "NO NAME"):
                bad += "two names: %r" % [n and n.group(1) for n in names]
            good = "File System Type: FAT32" in stat
        if bad or not good:
            wrong.append((case, bad or stat[:500]))
        if (found or "") != (name if kind == "exfat" else name.upper()):
            wrong.append((case, "it is called %r" % found))

    # Names no volume can have, and media too small, change nothing
    for kind, name, sectors in (
            ("fat32", "123456789012", 262144), ("fat32", "\u0141", 262144),
            ("fat32", "a/b", 262144), ("exfat", "a\\b", 262144),
            ("exfat", "123456789\u0141\u0141\u0141", 262144),
            ("exfat", "1234567890\U0001F4F7", 262144),
            ("exfat", "tab\t", 262144), ("exfat", " x", 262144),
            ("exfat", "", 10239), ("fat32", "", 71679)):
        fresh(sectors)
        with open(img, "rb") as f:
            before = f.read()
        said, why = run(kind, name, "stick")
        with open(img, "rb") as f:
            same = f.read() == before
        want = "28" if sectors < 262144 else "22"
        if not said or said[0] != want or not same:
            wrong.append(("%s %r on %d sectors" % (kind, name, sectors),
                          "%s, %s" % (said, "untouched" if same else
                                      "and it was written to")))

    # And pulled out
    for kind in ("exfat", "fat32"):
        fresh(262144)
        said, _ = run(kind, "WHOLE", "stick")
        writes = int(said[1])
        for cut in range(2, writes):
            fresh(262144)
            run(kind, "WHOLE", "stick", cut)
            with open(img, "rb") as f:
                head = f.read(4096)
            if head.strip(b"\0"):
                wrong.append(("%s out before write %d of %d" % (
                    kind, cut, writes), "there is a table already" if
                    head[510:512] == b"\x55\xAA" else "the old one shows"))
    return wrong


def fat_model(binary, workdir):
    """What fat.c writes, judged from outside: thousands of random
    operations on volumes of every kind, one or two at a time, and some
    that fill up. fsck.fat has to find nothing to fix, and mtools has to
    find exactly the files the harness's own model ends with."""
    if not shutil.which("mkfs.fat") or not shutil.which("mcopy"):
        return [("fat", "dosfstools and mtools are not installed")]
    kinds = [(12, 15000, 8), (12, 30000, 16), (16, 16384, 1),
             (16, 204800, 16), (32, 40960, 1), (32, 307200, 8)]
    wrong = []
    for seed in range(1, max(4, CASES // 8) + 1):
        full = seed % 4 == 0
        use = [(12, 1900, 1) if seed % 8 else (16, 16384, 4)] if full else \
            [kinds[seed % 6]] + ([kinds[(seed + 2) % 6]] if seed % 3 == 0
                                 else [])
        images = []
        for i, kind in enumerate(use):
            images.append(os.path.join(workdir, "fat-model%d.img" % i))
            fat_image(images[-1], *kind)
        what = "seed %d on %s" % (seed, use)
        run = subprocess.run([binary, "--model-full" if full else "--model",
                              str(seed), "5000"] + images,
                             capture_output=True, timeout=300)
        said = run.stdout.decode("utf-8", errors="replace")
        if run.returncode:
            wrong.append((what, said[-500:] + run.stderr.decode(
                errors="replace")[-2000:]))
            continue
        want = [{} for _ in use]
        for line in said.splitlines():
            how, vol, size, crc, path = (line.split(" ", 4) + [""] * 5)[:5]
            if how in ("dir", "file"):
                # mtools shows a character of two UTF-16 units as "__"
                want[int(vol)][path.replace("\U0001F4F7", "__")] = \
                    "dir" if how == "dir" else (int(size), crc)
        for i, img in enumerate(images):
            fsck = subprocess.run(["fsck.fat", "-n", img],
                                  capture_output=True, text=True)
            if fsck.returncode:
                wrong.append((what, fsck.stdout[-800:]))
            out = os.path.join(workdir, "fat-out")
            shutil.rmtree(out, ignore_errors=True)
            os.mkdir(out)
            subprocess.run(["mcopy", "-s", "-n", "-i", img, "::/*", out],
                           capture_output=True, env=MTOOLS)
            have = {}
            for top, dirs, files in os.walk(out):
                for name in dirs:
                    have[os.path.join(top, name)[len(out):]] = "dir"
                for name in files:
                    with open(os.path.join(top, name), "rb") as f:
                        data = f.read()
                    have[os.path.join(top, name)[len(out):]] = \
                        (len(data), "%08x" % zlib.crc32(data))
            if have != want[i]:
                differ = [p for p in set(have) | set(want[i])
                          if have.get(p) != want[i].get(p)]
                wrong.append((what, "%d of %d files differ from what mtools "
                              "finds: %s" % (len(differ), len(want[i]),
                                             sorted(differ)[:5])))
        with open(images[0], "rb") as f:
            whole = f.read()
        if any("__" in p for p in want[0]) and \
                "\U0001F4F7".encode("utf-16-le") not in whole:
            wrong.append((what, "a camera is not written as its two units"))
    return wrong


def tfs4_seeds(workdir):
    """Small ext2 images made by Linux's mke2fs: 1 KiB and 4 KiB blocks,
    a file past the direct blocks, a directory, symbolic links short and
    long, a file with a hole"""
    if not shutil.which("mke2fs"):
        return []
    tree = os.path.join(workdir, "tfs4-tree")
    os.makedirs(os.path.join(tree, "dir", "sub"))
    with open(os.path.join(tree, "dir", "sub", "f.txt"), "wb") as f:
        f.write(b"a file two directories down\n")
    with open(os.path.join(tree, "big"), "wb") as f:
        f.write(bytes(range(256)) * 80)
    with open(os.path.join(tree, "holey"), "wb") as f:
        f.write(b"x")
        f.seek(40000)
        f.write(b"y")
    os.symlink("dir/sub/f.txt", os.path.join(tree, "link"))
    os.symlink("./dir/./sub/./f.txt/../../../dir/sub/f.txt" + "/." * 20,
               os.path.join(tree, "longlink"))
    seeds = []
    for bs, size in ((1024, "160K"), (4096, "512K")):
        img = os.path.join(workdir, "seed-%d.img" % bs)
        subprocess.run(["truncate", "-s", size, img], check=True)
        subprocess.run(["mke2fs", "-q", "-F", "-t", "ext2", "-b", str(bs),
                        "-N", "32", "-L", "ThreadOS", "-d", tree, img],
                       check=True)
        with open(img, "rb") as f:
            seeds.append(f.read())
    return seeds


def tfs4_e2fsck(binary, workdir, seeds):
    """What TFS4 writes, judged by Linux's e2fsck: the kernel's mkfs on
    disks of one to nine block groups, and mke2fs's own images after the
    harness's writing (a file made, filled past its direct blocks, cut,
    moved, removed; a file renamed and removed). A clean disk in has to
    come out clean - e2fsck -fn says nothing it would fix."""
    wrong = []
    if not shutil.which("e2fsck"):
        return [("e2fsck", "e2fsprogs is not installed")]
    out = os.path.join(workdir, "tfs4-out.img")
    cases = [(["--format", str(m)], "mkfs of %d MiB" % m)
             for m in (2, 64, 130, 300, 1100)]
    for i, seed in enumerate(seeds):
        p = os.path.join(workdir, "tfs4-seed%d.img" % i)
        with open(p, "wb") as f:
            f.write(seed)
        cases.append(([p], "writing on mke2fs's image %d" % i))
    for args, what in cases:
        run = subprocess.run([binary] + args, capture_output=True,
                             env={"TFS4_OUT": out}, timeout=120)
        fsck = subprocess.run(["e2fsck", "-fn", out], capture_output=True,
                              text=True)
        if run.returncode or fsck.returncode or "? no" in fsck.stdout:
            wrong.append((what, fsck.stdout[-800:] + run.stderr.decode(
                errors="replace")[-800:]))
        if os.path.exists(out):
            os.unlink(out)
    return wrong


# What e2fsck -fn may say about a disk a crash stopped: space and inodes
# not given back yet (a bitmap bit set that nothing uses, a count from
# before, an inode whose last name is gone, a link count above the
# names) - what a check sweeps up and the kernel's mount recounts. A
# bit clear under something in use, a name to a freed inode, a ".." to
# the wrong parent, a count below the names are not on the list.
TFS4_LEAKS = [re.compile(r) for r in (
    r"Pass \d",
    r"e2fsck \d",
    r"\S+: \d+/\d+ files \(",
    r"\S+: \*+ WARNING: Filesystem still has errors \*+$",
    r"(Fix|Clear|Connect to /lost\+found)\? no$",
    r"(Block|Inode) bitmap differences:( +-(\d+|\(\d+--\d+\)))+$",
    r"Free (blocks|inodes) count wrong( for group #\d+)? "
    r"\(\d+, counted=\d+\)\.$",
    r"Directories count wrong for group #\d+ \(\d+, counted=\d+\)\.$",
    r"Unattached (zero-length )?inode \d+(\.  Clear\? no)?$",
    r"Unconnected directory inode \d+ \(.*\)$",
    r"'\.\.' in .* should be <The NULL inode> \(0\)\.$",
    r"Deleted inode \d+ has zero dtime\.  Fix\? no$")]


def tfs4_harm(report):
    """The lines of an e2fsck -fn report that are not a leak"""
    bad = []
    for ln in report.splitlines():
        if not ln.strip() or any(r.match(ln) for r in TFS4_LEAKS):
            continue
        m = re.match(r"Inode \d+ ref count is (\d+), should be (\d+)\.  "
                     r"Fix\? no$", ln)
        if m and int(m.group(1)) > int(m.group(2)):
            continue
        bad.append(ln)
    return bad


def tfs4_files(image, workdir):
    """Every file and symbolic link on an ext2 image, by debugfs, which
    shares no code with the kernel: path -> contents or link target"""
    out = os.path.join(workdir, "tfs4-files")
    shutil.rmtree(out, ignore_errors=True)
    os.makedirs(out)
    subprocess.run(["debugfs", "-R", "rdump / " + out, image],
                   capture_output=True)
    got = {}
    for top, dirs, names in os.walk(out):
        for n in names + dirs:
            p = os.path.join(top, n)
            key = os.path.relpath(p, out)
            if os.path.islink(p):
                got[key] = "->" + os.readlink(p)
            elif os.path.isfile(p):
                with open(p, "rb") as f:
                    got[key] = f.read()
    shutil.rmtree(out, ignore_errors=True)
    return got


def tfs4_crash_points(binary, workdir, seeds):
    """The disk as a machine switched off mid-way would leave it. The
    harness logs every write and disk flush its writing does (kernel's
    block cache at eight blocks, so it writes back all the time); the
    disk is rebuilt after each write, and inside each stretch between
    two flushes - which a disk may put on the medium in any order - in
    the reverse order as well. e2fsck may find only leaks (TFS4_LEAKS);
    and every file the writing leaves as it was - there before and
    after - is there, the same, at every point."""
    wrong = []
    if not shutil.which("e2fsck") or not shutil.which("debugfs"):
        return [("e2fsck", "e2fsprogs is not installed")]
    pre = os.path.join(workdir, "tfs4-crash")
    state = os.path.join(workdir, "tfs4-state.img")
    cases = [(["--format", "2"], "mkfs of 2 MiB")]
    for i, seed in enumerate(seeds):
        p = os.path.join(workdir, "tfs4-crash%d.img" % i)
        with open(p, "wb") as f:
            f.write(seed)
        cases.append(([p], "mke2fs's image %d" % i))
    for args, what in cases:
        final = os.path.join(workdir, "tfs4-final.img")
        run = subprocess.run([binary] + args, capture_output=True,
                             env={"TFS4_CRASH": pre, "TFS4_OUT": final},
                             timeout=120)
        if run.returncode or not os.path.exists(pre + ".log"):
            wrong.append((what, "the harness: %d %s" % (
                run.returncode, run.stderr.decode(errors="replace")[-800:])))
            continue
        with open(pre + ".base", "rb") as f:
            base = f.read()
        with open(pre + ".log", "rb") as f:
            log = f.read()
        ops, i = [], 0
        while i < len(log):
            if log[i:i + 1] == b"F":
                ops.append(None)
                i += 1
                continue
            lba, n = struct.unpack("<II", log[i + 1:i + 9])
            ops.append((lba * 512, log[i + 9:i + 9 + 512 * n]))
            i += 9 + 512 * n
        with open(state, "wb") as f:
            f.write(base)
        before = tfs4_files(state, workdir)
        after = tfs4_files(final, workdir)
        kept = {k: v for k, v in before.items() if after.get(k) == v}
        writes = sum(1 for op in ops if op)
        # nothing to judge if the writing never reached the disk, or left
        # nothing of what was there (a disk made blank has nothing)
        if writes < 20 or (before and len(kept) < 3):
            wrong.append((what, "%d writes, %d files kept: the case does "
                          "not exercise the order" % (writes, len(kept))))
            continue
        points = []
        img = bytearray(base)
        for k, op in enumerate([op for op in ops if op]):
            img[op[0]:op[0] + len(op[1])] = op[1]
            points.append(("after write %d" % (k + 1), bytes(img)))
        img, stretch, flushes = bytearray(base), [], 0
        for op in ops + [None]:
            if op:
                stretch.append(op)
                continue
            flushes += 1
            mixed = bytearray(img)
            for j, w in enumerate(reversed(stretch[1:])):
                mixed[w[0]:w[0] + len(w[1])] = w[1]
                points.append(("the stretch before flush %d, its last %d "
                               "writes first" % (flushes, j + 1),
                               bytes(mixed)))
            for w in stretch:
                img[w[0]:w[0] + len(w[1])] = w[1]
            stretch = []
        for where, disk in points:
            with open(state, "wb") as f:
                f.write(disk)
            fsck = subprocess.run(["e2fsck", "-fn", state],
                                  capture_output=True, text=True)
            bad = tfs4_harm(fsck.stdout)
            if fsck.returncode >= 8:
                bad.append("e2fsck could not check it: " + fsck.stderr)
            have = tfs4_files(state, workdir)
            bad += ["%s is %s" % (k, "gone" if k not in have else "changed")
                    for k, v in kept.items() if have.get(k) != v]
            if bad:
                wrong.append(("%s, %s" % (what, where), "\n".join(bad)))
                break
        for name in (pre + ".base", pre + ".log", state, final):
            if os.path.exists(name):
                os.unlink(name)
    return wrong


# What the harness's writing puts into the files it makes, at the end of
# any one of its calls: whatever a crash leaves of them is one of these
def tfs4_versions():
    d = bytes((i * 7) & 0xFF for i in range(20000))
    grown = d + bytes((5 << 20) - 20000) + d[:4096]
    new = {b"", d, grown, d[:3000]}
    a = {b"", d[:5000]}
    return {"fuzz-new": new, "fuzz-second": new, "fuzz-dir/moved": new,
            "fuzz-c": {b"", d[11:]}, "fuzz-a": a, "fuzz-b": a | {d[7:3007]}, "fuzz-d2/b": a,
            "fuzz-short": {"->fuzz-new"}}


def tfs4_ext3(workdir):
    """An image with a journal, made by Linux: ext3 with 1 KiB blocks,
    and the least journal there is (1024 blocks), a tree of files in it"""
    tree = os.path.join(workdir, "tfs4-tree")
    img = os.path.join(workdir, "ext3-1024.img")
    subprocess.run(["truncate", "-s", "3M", img], check=True)
    subprocess.run(["mke2fs", "-q", "-F", "-t", "ext3", "-b", "1024", "-J",
                    "size=1", "-N", "64", "-O", "^resize_inode,^dir_index,"
                    "^ext_attr", "-L", "ThreadOS", "-d", tree, img],
                   check=True)
    with open(img, "rb") as f:
        return f.read()


def tfs4_log(pre):
    """The base image and the writes the harness logged, a block each
    (what a disk was given as one command it may do in any order, but for
    long runs of zeros, which are taken in eight pieces); None is a
    flush"""
    with open(pre + ".base", "rb") as f:
        base = f.read()
    with open(pre + ".log", "rb") as f:
        log = f.read()
    ops, i = [], 0
    while i < len(log):
        if log[i:i + 1] == b"F":
            ops.append(None)
            i += 1
            continue
        lba, n = struct.unpack("<II", log[i + 1:i + 9])
        data = log[i + 9:i + 9 + 512 * n]
        i += 9 + 512 * n
        step = 4096 if data.strip(b"\0") else max(4096, len(data) // 8)
        for o in range(0, len(data), step):
            ops.append((lba * 512 + o, data[o:o + step]))
    return base, ops


def tfs4_crash_images(ops, rng, few):
    """The writes on the disk at the moments a machine may go off: after
    each write; in each stretch between two flushes the last writes
    before the first; and some of a stretch's writes, picked at random.
    Yields (what, the writes there), 'few' of a stretch's at most."""
    done, stretch, k = [], [], 0
    for op in ops + [None]:
        if op:
            stretch.append(op)
            continue
        k += 1
        n = len(stretch)
        cases = [("the first %d" % (j + 1), stretch[:j + 1])
                 for j in range(n)]
        cases += [("the last %d first" % j, stretch[n - j:])
                  for j in range(1, n)]
        for _ in range(4 if n > 2 else 0):
            some = [w for w in stretch if rng.random() < 0.5]
            cases.append(("%d at random" % len(some), some))
        if len(cases) > few:
            cases = rng.sample(cases, few)
        for what, ws in cases:
            yield "%s of the %d writes before flush %d" % (what, n, k), \
                done + ws
        done += stretch
        stretch = []


def tfs4_judge(*args):
    """e2fsck's exit code and report. On a disk that is wrong enough it
    can go round and round: that is a disk to be fixed, too."""
    try:
        run = subprocess.run(["e2fsck"] + list(args), capture_output=True,
                             timeout=60)
    except subprocess.TimeoutExpired:
        return -1, "e2fsck does not come to an end with it\nFix? no\n"
    return run.returncode, run.stdout.decode(errors="replace")


def tfs4_journal_points(binary, workdir):
    """A file system with a journal, stopped at any write. Every crash
    image is brought back twice - by e2fsck, which replays the journal
    Linux's way, and by the kernel's own mount - and both must come to
    the same files, each as one of the harness's calls left it, on a disk
    e2fsck then finds nothing wrong with: not a block leaked. (With a
    cache of eight blocks a call is written in several transactions: there
    space may leak, as without a journal, and nothing else.)

    The same for the making of a journal, on a file system without one:
    stopped anywhere, what was on the disk is there after, and so is a
    journal once it is mounted again."""
    wrong = []
    if not shutil.which("e2fsck") or not shutil.which("debugfs"):
        return [("e2fsck", "e2fsprogs is not installed")]
    pre = os.path.join(workdir, "tfs4-crash")
    state = os.path.join(workdir, "tfs4-state.img")
    ours = os.path.join(workdir, "tfs4-ours.img")
    final = os.path.join(workdir, "tfs4-final.img")
    ext3 = os.path.join(workdir, "tfs4-ext3.img")
    with open(ext3, "wb") as f:
        f.write(tfs4_ext3(workdir))
    plain = os.path.join(workdir, "tfs4-plain.img")
    subprocess.run(["truncate", "-s", "64M", plain], check=True)
    subprocess.run(["mke2fs", "-q", "-F", "-t", "ext2", "-b", "4096", "-O",
                    "^resize_inode,^dir_index,^ext_attr", "-L", "ThreadOS",
                    "-d", os.path.join(workdir, "tfs4-tree"), plain],
                   check=True)
    rng = random.Random(7)
    versions = tfs4_versions()
    cases = [
        ("ext3, a cache of 256 blocks", [ext3], {"TFS4_CACHE": "256"}, 0, 400),
        ("ext3, a cache of 24 blocks", [ext3], {"TFS4_CACHE": "24"}, 1, 60),
        ("ext3, a cache of 8 blocks", [ext3], {}, 1, 8),
        ("mkfs of 64 MiB", ["--format", "64"], {"TFS4_CACHE": "256"}, 0, 24),
        ("a journal made", ["--mount", plain],
         {"TFS4_CACHE": "256", "TFS4_CRASH_MOUNT": "1"}, 1, 12)]
    for what, args, env, leaks, few in cases:
        run = subprocess.run([binary] + args, capture_output=True, timeout=300,
                             env=dict(env, TFS4_CRASH=pre, TFS4_OUT=final))
        if run.returncode or not os.path.exists(pre + ".log"):
            wrong.append((what, "the harness: %d %s" % (
                run.returncode, run.stderr.decode(errors="replace")[-800:])))
            continue
        base, ops = tfs4_log(pre)
        making = "TFS4_CRASH_MOUNT" in env
        before = tfs4_files(plain if making else pre + ".base", workdir)
        after = tfs4_files(final, workdir)
        kept = {k: v for k, v in before.items() if after.get(k) == v}
        if len([o for o in ops if o]) < 20 or (before and len(kept) < 3):
            wrong.append((what, "the case does not exercise the journal"))
            continue
        # nobody writes into a file that was there before: one that is
        # there, or there by its new name, is what it was
        was = dict({k: {v} for k, v in before.items()}, **versions)
        was["renamed-first"] = set(before.values())
        replayed = points = 0
        seen = set()
        for where, writes in tfs4_crash_images(ops, rng, few):
            img = bytearray(base)
            for at, data in writes:
                img[at:at + len(data)] = data
            for path in (state, ours):
                with open(path, "wb") as f:
                    f.write(img)
            points += 1
            _, said = tfs4_judge("-y", "-E", "journal_only", state)
            replayed += "recovering journal" in said
            run = subprocess.run([binary, "--mount", ours], timeout=120,
                                 capture_output=True,
                                 env={"TFS4_OUT": ours, "TFS4_CACHE": "64"})
            bad, have = [], {}
            if run.returncode:
                bad.append("the mount: " + run.stderr.decode(
                    errors="replace")[-600:])
            for who, path in (("e2fsck", state), ("the mount", ours)):
                code, said = tfs4_judge("-fn", path)
                if leaks:
                    # the journal's inode is there a moment before the
                    # word that there is a journal
                    bad += ["%s: %s" % (who, ln)
                            for ln in tfs4_harm(said)
                            if not (making and who == "e2fsck" and
                                    "Journal inode is not in use" in ln)]
                elif code or "? no" in said:
                    bad.append("%s left:\n%s" % (who, said[-600:]))
                have[who] = got = tfs4_files(path, workdir)
                bad += ["%s: %s is %s" % (who, k, "gone" if k not in got
                                          else "changed")
                        for k, v in kept.items() if got.get(k) != v]
                bad += ["%s: %s holds what no call left in it (%d bytes)"
                        % (who, k, len(got[k]))
                        for k, v in was.items()
                        if k in got and got[k] not in v]
            if have["e2fsck"] != have["the mount"]:
                bad.append("e2fsck and the mount come to different files")
            seen.add(tuple(sorted(have["e2fsck"])))
            if making and b"has_journal" not in subprocess.run(
                    ["dumpe2fs", "-h", ours], capture_output=True).stdout:
                bad.append("no journal after the mount")
            if bad:
                wrong.append(("%s: %s" % (what, where), "\n".join(bad)))
                break
        # nothing was judged if no point had a journal to replay, or if
        # all of them came to one state
        if not wrong and not making and (replayed < 10 or len(seen) < 3):
            wrong.append((what, "%d of %d points had a journal to replay, "
                          "%d different trees" % (replayed, points,
                                                  len(seen))))
        print("    %s: %d points, %d replayed, %d different trees"
              % (what, points, replayed, len(seen)))
    for name in (pre + ".base", pre + ".log", state, ours, final, plain):
        if os.path.exists(name):
            os.unlink(name)
    return wrong


def tfs4_dirty(workdir):
    """A journal Linux wrote and never got to replay: four transactions by
    debugfs, in blocks nobody uses. The first writes blocks A, B, C and D,
    the second A again, the third revokes B - it belongs to somebody else
    now, and is not to be written - and the last writes C with contents
    that begin as the journal's own blocks do, which a journal has to
    take out and put back. A fifth, of block E, is not whole. The image,
    the five blocks and what debugfs said."""
    img = os.path.join(workdir, "tfs4-linux.img")
    with open(img, "wb") as f:
        f.write(tfs4_ext3(workdir))

    def dbg(*cmds):
        script = os.path.join(workdir, "tfs4-cmds")
        with open(script, "w") as f:
            f.write("\n".join(cmds) + "\n")
        return subprocess.run(["debugfs", "-w", "-f", script, img],
                              capture_output=True, text=True).stdout
    free = [int(x) for x in re.findall(
        r"\d+", dbg("ffb 5 2000").split("ffb 5 2000")[1])][-5:]
    a, b, c, d, e = free

    def data(name, *blocks):
        path = os.path.join(workdir, "tfs4-" + name)
        with open(path, "wb") as f:
            f.write(b"".join(blocks))
        return path
    one = data("j1", *(bytes([k]) * 1024 for k in (1, 2, 3, 4)))
    two = data("j2", b"\x11" * 1024)
    last = data("j3", b"\xC0\x3B\x39\x98" + b"\x33" * 1020)
    half = data("j4", b"\x44" * 1024)
    said = dbg("jo", "jw -b %d,%d,%d,%d %s" % (a, b, c, d, one),
               "jw -b %d %s" % (a, two), "jw -r %d" % b,
               "jw -b %d %s" % (c, last), "jw -c -b %d %s" % (e, half), "jc")
    return img, free, said


def tfs4_linux_journal(binary, workdir):
    """Linux's journal (tfs4_dirty) replayed by the mount and by e2fsck:
    the same bytes everywhere but in the superblock and the journal
    itself"""
    wrong = []
    if not shutil.which("debugfs"):
        return [("debugfs", "e2fsprogs is not installed")]
    ours = os.path.join(workdir, "tfs4-ours.img")
    img, free, said = tfs4_dirty(workdir)
    a, b, c, d, e = free
    shutil.copy(img, ours)
    _, linux = tfs4_judge("-y", "-E", "journal_only", img)
    run = subprocess.run([binary, "--mount", ours], capture_output=True,
                         env={"TFS4_OUT": ours, "TFS4_CACHE": "64"})
    with open(img, "rb") as f:
        want = f.read()
    with open(ours, "rb") as f:
        got = f.read()
    journal = set(int(x) for x in re.findall(r"\d+", subprocess.run(
        ["debugfs", "-R", "blocks <8>", img], capture_output=True,
        text=True).stdout))
    at = {n: want[n * 1024:n * 1024 + 1024] for n in free}
    if "recovering journal" not in linux or \
            at[a] != b"\x11" * 1024 or at[b] == b"\x02" * 1024 or \
            at[c][:5] != b"\xC0\x3B\x39\x98\x33" or \
            at[d] != b"\x04" * 1024 or at[e] == b"\x44" * 1024:
        wrong.append(("a journal of Linux's", "e2fsck did not replay what "
                      "debugfs wrote: %s %s" % (said, linux)))
    differ = [n for n in range(len(want) // 1024)
              if n != 1 and n not in journal and
              want[n * 1024:n * 1024 + 1024] != got[n * 1024:n * 1024 + 1024]]
    if run.returncode or differ or len(journal) < 1024:
        wrong.append(("a journal of Linux's", "after the mount blocks %s "
                      "differ from e2fsck's %s" % (
                          differ[:8], run.stderr.decode(errors="replace"))))
    code, report = tfs4_judge("-fn", ours)
    if code or "? no" in report:
        wrong.append(("a journal of Linux's", report[-600:]))
    return wrong


def wlan_seeds():
    """A beacon with the elements a station reads, an authentication and
    an association response, a deauthentication, data frames from the DS
    plain, QoS and protected"""
    me = bytes([0x7C, 0x5C, 0xF8, 0x12, 0x34, 0x56])
    ap = bytes([0x02, 0x7A, 0, 0, 0, 1])

    def hdr(fc, fl, a1, a2, a3):
        return bytes([fc, fl, 0, 0]) + a1 + a2 + a3 + bytes(2)
    beacon = (hdr(0x80, 0, b"\xff" * 6, ap, ap) + bytes(8) +
              bytes([100, 0, 0x11, 0x04]) + bytes([0, 4]) + b"Home" +
              bytes([1, 8, 0x82, 0x84, 0x8B, 0x96, 0x0C, 0x12, 0x18, 0x24,
                     50, 4, 0x30, 0x48, 0x60, 0x6C, 3, 1, 6, 5, 4, 1, 2, 0, 0,
                     48, 20, 1, 0, 0, 0x0F, 0xAC, 4, 1, 0, 0, 0x0F, 0xAC, 4,
                     1, 0, 0, 0x0F, 0xAC, 2, 0x0C, 0, 221, 7, 0, 0x50, 0xF2,
                     2, 0, 1, 0]))
    auth = hdr(0xB0, 0, me, ap, ap) + bytes([0, 0, 2, 0, 0, 0])
    assoc = hdr(0x10, 0, me, ap, ap) + bytes([0x11, 4, 0, 0, 1, 0xC0,
                                               1, 4, 0x82, 0x84, 0x8B, 0x96])
    deauth = hdr(0xC0, 0, me, ap, ap) + bytes([3, 0])
    snap = bytes([0xAA, 0xAA, 3, 0, 0, 0, 0x08, 0]) + bytes(range(40))
    data = hdr(0x08, 0x02, me, ap, ap) + snap
    qos = hdr(0x88, 0x02, me, ap, ap) + bytes(2) + snap
    prot = (hdr(0x08, 0x42, me, ap, ap) + bytes([1, 0, 0, 0x20, 0, 0, 0, 0])
            + snap + bytes(8))
    return [beacon, auth, assoc, deauth, data, qos, prot]


def wpa_seeds():
    """What message 3 and the group handshake carry - the access point's
    RSN element and the group key in its KDE, padded - after the byte
    that picks the key information; and a message 1 and a message 3 as
    whole frames"""
    rsn = bytes([0x30, 20, 1, 0, 0, 0x0F, 0xAC, 4, 1, 0, 0, 0x0F, 0xAC, 4,
                 1, 0, 0, 0x0F, 0xAC, 2, 0x0C, 0])
    gtk = bytes([0xDD, 22, 0, 0x0F, 0xAC, 1, 1, 0]) + bytes(range(16))
    m1 = (bytes([2, 3, 0, 95, 2, 0, 0x8A, 0, 16]) + bytes(7) + b"\x01" +
          b"\x99" * 32 + bytes(16 + 8 + 8 + 16) + bytes(2))
    m3 = (bytes([2, 3, 0, 95 + 56, 2, 0x13, 0xCA, 0, 16]) + bytes(7) +
          b"\x02" + b"\x99" * 32 + bytes(48) + bytes([0, 56]) +
          bytes(range(56)))
    return [b"\x00" + rsn + gtk + b"\xdd\x00",
            b"\x01" + gtk + rsn,
            b"\x02" + rsn,
            b"\x00" + bytes([0xDD, 6, 0, 0x0F, 0xAC, 1, 3, 0]) + rsn,
            m1, m3]


MBED_FUZZERS = ("x509crt", "pubkey", "privkey")


def build_mbedtls(workdir):
    """Mbed TLS (third_party/, the archive the Makefile names) under the
    same sanitizers, with its own fuzz programs from programs/fuzz and
    the driver there that runs them on one file (onefile.c). Undefined
    behaviour ends the program here, so that it counts."""
    with open(os.path.join(ROOT, "Makefile")) as f:
        tar = next(l.split(":=")[1].strip() for l in f
                   if l.startswith("MBEDTLS_TAR"))
    src = os.path.join(workdir, "mbedtls")
    os.makedirs(src)
    subprocess.run(["tar", "-xf", os.path.join(ROOT, tar), "-C", src,
                    "--strip-components=1"], check=True)
    san = ["-fsanitize=address,undefined", "-fno-sanitize-recover=undefined",
           "-fno-omit-frame-pointer", "-g", "-O1"]
    out = subprocess.run(["make", "-s", "-j8", "-C",
                          os.path.join(src, "library"), "CC=gcc",
                          "CFLAGS=" + " ".join(san), "static"],
                         capture_output=True, text=True)
    if out.returncode != 0:
        print(out.stderr[-3000:])
        raise SystemExit("Mbed TLS could not be built for fuzzing")
    lib = os.path.join(src, "library")
    fz = os.path.join(src, "programs", "fuzz")
    binaries = {}
    for name in MBED_FUZZERS:
        binary = os.path.join(workdir, "mbed-" + name)
        out = subprocess.run(
            ["gcc", *san, "-w", "-I", os.path.join(src, "include"),
             "-I", fz, "-o", binary, os.path.join(fz, "fuzz_%s.c" % name),
             os.path.join(fz, "common.c"), os.path.join(fz, "onefile.c"),
             os.path.join(lib, "libmbedx509.a"),
             os.path.join(lib, "libmbedcrypto.a")],
            capture_output=True, text=True)
        if out.returncode != 0:
            print(out.stderr[:3000])
            raise SystemExit("Mbed TLS's fuzz_%s could not be built" % name)
        binaries["mbedtls-" + name] = binary
    return binaries


# GLib's own fuzzers (fuzzing/ in its archive) that read what can come
# from outside: files, URIs, messages, network replies
GLIB_FUZZERS = ("key", "variant_text", "variant_binary", "uri_parse",
                "uri_parse_params", "bookmark",
                "date_time_new_from_iso8601", "utf8_validate",
                "utf8_normalize", "data_input_stream_read_line",
                "dbus_message", "resolver", "inet_address_new_from_string",
                "network_address_parse_uri")


def build_glib(workdir):
    """GLib (third_party/, the archive the Makefile names) built for the
    host by its own meson under the sanitizers, with libffi, PCRE2 and
    zlib from the host, and its fuzzers linked against it with their
    driver for one file (driver.c)"""
    with open(os.path.join(ROOT, "Makefile")) as f:
        tar = next(l.split(":=")[1].strip() for l in f
                   if l.startswith("GLIB_TAR "))
    src = os.path.join(workdir, "glib")
    os.makedirs(src)
    subprocess.run(["tar", "-xf", os.path.join(ROOT, tar), "-C", src,
                    "--strip-components=1"], check=True)
    prefix = os.path.join(workdir, "glib-root")
    out = subprocess.run(
        ["meson", "setup", "build", "--wrap-mode=nodownload",
         "--prefix=" + prefix, "--libdir=lib", "--buildtype=debugoptimized",
         "-Ddefault_library=static", "-Db_sanitize=address,undefined",
         "-Dtests=false", "-Dintrospection=disabled", "-Dnls=disabled",
         "-Dlibmount=disabled", "-Dselinux=disabled", "-Dxattr=false",
         "-Dlibelf=disabled", "-Dsysprof=disabled", "-Ddocumentation=false",
         "-Dman-pages=disabled"], cwd=src, capture_output=True, text=True)
    if out.returncode == 0:
        out = subprocess.run(["ninja", "-C", "build", "install"], cwd=src,
                             capture_output=True, text=True)
    if out.returncode != 0:
        print(out.stdout[-3000:], out.stderr[-2000:])
        raise SystemExit("GLib could not be built for fuzzing")
    env = dict(os.environ,
               PKG_CONFIG_PATH=os.path.join(prefix, "lib", "pkgconfig"))
    flags = subprocess.run(["pkg-config", "--static", "--cflags", "--libs",
                            "gio-2.0"], env=env, capture_output=True,
                           text=True, check=True).stdout.split()
    san = ["-fsanitize=address,undefined", "-fno-sanitize-recover=undefined",
           "-fno-omit-frame-pointer", "-g", "-O1"]
    fz = os.path.join(src, "fuzzing")
    binaries = {}
    for name in GLIB_FUZZERS:
        binary = os.path.join(workdir, "glib-" + name)
        out = subprocess.run(
            # (the fuzzers name GLib's headers as its source tree has
            # them, "glib/glib.h")
            ["gcc", *san, "-w", "-I", fz, "-I", src, "-o", binary,
             os.path.join(fz, "driver.c"), os.path.join(fz, "fuzz_%s.c" % name),
             *flags], capture_output=True, text=True)
        if out.returncode != 0:
            print(out.stderr[:3000])
            raise SystemExit("GLib's fuzz_%s could not be built" % name)
        binaries["glib-" + name] = binary
    return binaries, fz


def glib_seeds(fz):
    """What each of GLib's fuzzers starts from: its own corpora where it
    has them, and a few well-formed inputs of each kind"""
    def corpus(name):
        d = os.path.join(fz, "fuzz_%s.corpus" % name)
        if not os.path.isdir(d):
            return []
        return [open(os.path.join(d, f), "rb").read()
                for f in sorted(os.listdir(d))]
    uris = [b"https://user:pw@example.org:8080/a/b%20c?x=1&y=%C5%BC#frag",
            b"file:///home/user/a%20file.txt", b"http://[::1]:80/",
            b"mailto:someone@example.org", b"data:text/plain;base64,QUJD"]
    variant = [b"{'name': <'ThreadOS'>, 'list': <[1, 2, 3]>}",
               b"(true, @y 7, [@u 1, 2], {'a': <@d 1.5>})",
               b"@a{sv} {'x': <'y'>}", b"[<(1, 'two')>, <@ay [0x01]>]"]
    return {
        "glib-key": corpus("key") or [
            b"[group]\nkey=value\nlist=a;b;c;\n[other]\nnum=12\n"],
        "glib-variant_text": variant,
        "glib-variant_binary": [b"\x00\x01\x02\x03ThreadOS\x00\x00s",
                                b"(\x00\x00\x00\x01\x02\x03\x04)",
                                b"\x01\x00\x00\x00\x02\x00\x00\x00au"],
        "glib-uri_parse": uris,
        "glib-uri_parse_params": [b"a=1&b=2;c=%C5%BC&d", b"x=&=y&&z=1"],
        "glib-bookmark": corpus("bookmark") or [
            b'<?xml version="1.0"?><xbel version="1.0"></xbel>'],
        "glib-date_time_new_from_iso8601": [
            b"2026-11-17T01:02:03Z", b"2026-W46-2T10:00:00+01:00",
            b"2026-321T23:59:60.123456-05:30"],
        "glib-utf8_validate": ["Zażółć gęślą jaźń".encode(),
                               b"\xf0\x9f\x98\x80 \xe2\x82\xac"],
        "glib-utf8_normalize": ["é Å ﬁ".encode(),
                                "Zażółć".encode()],
        "glib-data_input_stream_read_line": [b"one\ntwo\r\nthree\rfour"],
        "glib-dbus_message": [
            # a method call, little-endian, as GDBus writes one
            b"l\x01\x00\x01\x00\x00\x00\x00\x01\x00\x00\x00"
            b"m\x00\x00\x00\x01\x01o\x00\x15\x00\x00\x00"
            b"/org/freedesktop/DBus\x00\x00\x00\x02\x01s\x00"
            b"\x14\x00\x00\x00org.freedesktop.DBus\x00\x00\x00\x00"
            b"\x03\x01s\x00\x05\x00\x00\x00Hello\x00\x00\x00"
            b"\x06\x01s\x00\x14\x00\x00\x00org.freedesktop.DBus\x00"],
        "glib-resolver": [
            # a DNS reply: one question, one A record
            b"\x12\x34\x81\x80\x00\x01\x00\x01\x00\x00\x00\x00"
            b"\x07example\x03org\x00\x00\x01\x00\x01"
            b"\xc0\x0c\x00\x01\x00\x01\x00\x00\x0e\x10\x00\x04"
            b"\x5d\xb8\xd7\x0e"],
        "glib-inet_address_new_from_string": [b"192.168.1.20", b"fe80::1",
                                              b"::ffff:10.0.2.15"],
        "glib-network_address_parse_uri": uris,
    }


# The libraries a web page's pictures, documents and fonts go through
# (Makefile, 'Libraries for WebKit's processes'): libpng's and
# libjpeg-turbo's own fuzzers, libxml2's, and ours for FreeType, whose
# archive has none
MEDIA_FUZZERS = {
    "libpng": "libpng_read_fuzzer",
    "libjpeg": "decompress",
    "libjpeg-api": "decompress_libjpeg",
    "libxml2-xml": "xml",
    "libxml2-reader": "reader",
    "libxml2-valid": "valid",
    "libxml2-xpath": "xpath",
    "libxml2-uri": "uri",
    "freetype": "freetype",
}
SAN = ["-fsanitize=address,undefined", "-fno-sanitize-recover=undefined",
       "-fno-omit-frame-pointer", "-g", "-O1"]


def tarball(var):
    with open(os.path.join(ROOT, "Makefile")) as f:
        return os.path.join(ROOT, next(l.split(":=")[1].strip() for l in f
                                       if l.startswith(var + " ")))


def unpack(var, workdir, name):
    src = os.path.join(workdir, name)
    os.makedirs(src)
    subprocess.run(["tar", "-xf", tarball(var), "-C", src,
                    "--strip-components=1"], check=True)
    return src


def must(cmd, what, **kw):
    out = subprocess.run(cmd, capture_output=True, text=True, **kw)
    if out.returncode != 0:
        print(out.stdout[-2000:], out.stderr[-2000:])
        raise SystemExit(what + " could not be built for fuzzing")


def build_media(workdir):
    """libpng, libjpeg-turbo, libxml2 and FreeType built for the host
    under the sanitizers from the archives the Makefile names, each
    fuzzer linked with tests/fuzz/onefile.c"""
    cflags = "CFLAGS=" + " ".join(SAN)
    driver = os.path.join(ROOT, "tests", "fuzz", "onefile.c")
    binaries = {}

    png = unpack("LIBPNG_TAR", workdir, "libpng")
    must(["./configure", "--disable-shared", "--enable-static", cflags],
         "libpng", cwd=png)
    must(["make", "-j8", "libpng16.la"], "libpng", cwd=png)
    fz = os.path.join(png, "contrib", "oss-fuzz")
    b = os.path.join(workdir, "fz-libpng")
    # (nalloc.h, its allocation-failure wrapper, takes the sanitizer's
    # own allocator only when it sees clang; with gcc it is told)
    must(["g++", *SAN, "-DNALLOC_ASAN=1", "-w", "-I", png, "-I", fz, "-o", b,
          os.path.join(fz, "libpng_read_fuzzer.cc"), "-x", "c", driver,
          "-x", "none", os.path.join(png, ".libs", "libpng16.a"), "-lz"],
         "libpng's fuzzer")
    binaries["libpng"] = b

    jpeg = unpack("LIBJPEG_TAR", workdir, "libjpeg")
    must(["cmake", "-S", jpeg, "-B", os.path.join(jpeg, "b"), "-G", "Ninja",
          "-DENABLE_SHARED=OFF", "-DWITH_SIMD=OFF", "-DWITH_TOOLS=OFF",
          "-DWITH_TESTS=OFF", "-DCMAKE_C_FLAGS=" + " ".join(SAN)],
         "libjpeg-turbo")
    must(["ninja", "-C", os.path.join(jpeg, "b"), "turbojpeg-static",
          "jpeg-static"], "libjpeg-turbo")
    for name, src in (("libjpeg", "decompress"),
                      ("libjpeg-api", "decompress_libjpeg")):
        b = os.path.join(workdir, "fz-" + name)
        must(["g++", *SAN, "-w", "-I", jpeg, "-I", os.path.join(jpeg, "src"),
              "-I", os.path.join(jpeg, "b"), "-o", b,
              os.path.join(jpeg, "fuzz", src + ".cc"), "-x", "c", driver,
              "-x", "none", os.path.join(jpeg, "b", "libturbojpeg.a"),
              os.path.join(jpeg, "b", "libjpeg.a")], "libjpeg-turbo's " + src)
        binaries[name] = b

    xml = unpack("LIBXML2_TAR", workdir, "libxml2")
    must(["./configure", "--disable-shared", "--enable-static",
          "--without-python", "--without-readline", "--without-http",
          cflags], "libxml2", cwd=xml)
    must(["make", "-j8", "libxml2.la"], "libxml2", cwd=xml)
    for name in ("xml", "reader", "valid", "xpath", "uri"):
        b = os.path.join(workdir, "fz-libxml2-" + name)
        must(["gcc", *SAN, "-w", "-I", os.path.join(xml, "include"),
              "-I", xml, "-o", b, os.path.join(xml, "fuzz", name + ".c"),
              os.path.join(xml, "fuzz", "fuzz.c"), driver,
              os.path.join(xml, ".libs", "libxml2.a"), "-lz", "-lm"],
             "libxml2's fuzz " + name)
        binaries["libxml2-" + name] = b

    ft = unpack("FT_TAR", workdir, "freetype")
    must(["./configure", "--disable-shared", "--enable-static",
          "--with-zlib=yes", "--with-png=no", "--with-harfbuzz=no",
          "--with-brotli=no", "--with-bzip2=no", cflags], "FreeType", cwd=ft)
    must(["make", "-j8"], "FreeType", cwd=ft)
    b = os.path.join(workdir, "fz-freetype")
    must(["gcc", *SAN, "-w", "-I", os.path.join(ft, "include"), "-o", b,
          os.path.join(ROOT, "tests", "fuzz", "freetype_harness.c"), driver,
          os.path.join(ft, "objs", ".libs", "libfreetype.a"), "-lz"],
         "the FreeType harness")
    binaries["freetype"] = b
    return binaries


def build_opus(workdir):
    """libopus (third_party/opus) built for the host by meson under the
    sanitizers, and the harness (tests/fuzz/opus_harness.c) linked to
    it; and seeds made by that same libopus: a tone encoded, mono and
    stereo, at a few bit rates and frame lengths, as the harness reads
    them - packets after their lengths"""
    src = unpack("OPUS_TAR", workdir, "opus")
    prefix = os.path.join(workdir, "opus-root")
    must(["meson", "setup", "build", "--wrap-mode=nodownload",
          "--prefix=" + prefix, "--libdir=lib", "--buildtype=debugoptimized",
          "-Ddefault_library=static", "-Db_sanitize=address,undefined",
          "-Dextra-programs=disabled", "-Dtests=disabled", "-Ddocs=disabled"],
         "libopus", cwd=src)
    must(["ninja", "-C", "build", "install"], "libopus", cwd=src)
    inc = "-I" + os.path.join(prefix, "include", "opus")
    lib = os.path.join(prefix, "lib", "libopus.a")
    binary = os.path.join(workdir, "fz-opus")
    must(["gcc", *SAN, "-w", inc, "-o", binary,
          os.path.join(ROOT, "tests", "fuzz", "opus_harness.c"),
          os.path.join(ROOT, "tests", "fuzz", "onefile.c"), lib, "-lm"],
         "the Opus harness")
    maker = os.path.join(workdir, "opus-seeds.c")
    with open(maker, "w") as fh:
        fh.write(r"""
#include <math.h>
#include <stdio.h>
#include <opus.h>
int main(int argc, char **argv)
{
    int channels = argv[1][0] - '0', rate = atoi(argv[2]);
    int frame = atoi(argv[3]), err;
    OpusEncoder *e = opus_encoder_create(48000, channels,
                                         OPUS_APPLICATION_AUDIO, &err);
    opus_encoder_ctl(e, OPUS_SET_BITRATE(rate));
    static opus_int16 pcm[2880 * 2];
    unsigned char out[4000];
    putchar(channels - 1);
    for (int k = 0, t = 0; k < 6; k++) {
        for (int i = 0; i < frame; i++, t++)
            for (int c = 0; c < channels; c++)
                pcm[i * channels + c] =
                    (opus_int16)(8000 * sin(t * 2 * 3.14159265 * 1000 / 48000));
        int n = opus_encode(e, pcm, frame, out, sizeof out);
        putchar(n >> 8), putchar(n & 255);
        fwrite(out, 1, n, stdout);
    }
    opus_encoder_destroy(e);
    return 0;
}
""")
    must(["gcc", *SAN, "-include", "stdlib.h", inc, "-o", maker[:-2], maker,
          lib, "-lm"], "the Opus seed maker")
    seeds = []
    for args in (("1", "16000", "960"), ("2", "96000", "960"),
                 ("2", "32000", "480"), ("1", "64000", "2880")):
        out = subprocess.run([maker[:-2], *args], capture_output=True)
        if out.returncode == 0:
            seeds.append(out.stdout)
    return {"opus": binary}, {"opus": seeds}


def gst_tarball(module):
    """A GStreamer module's archive, as the Makefile names its version"""
    with open(os.path.join(ROOT, "Makefile")) as f:
        ver = next(l.split(":=")[1].strip() for l in f
                   if l.startswith("GST_VER "))
    return os.path.join(ROOT, "third_party", "gstreamer",
                        "%s-%s.tar.xz" % (module, ver))


def build_gst(workdir):
    """GStreamer's core, base and good (third_party/gstreamer) built for
    the host by meson under the sanitizers - static, with only the
    plugins a page's containers go through - and the harness
    (tests/fuzz/gst_demux_harness.c) linked once for each demuxer: MP4
    and WebM/Matroska"""
    prefix = os.path.join(workdir, "gst-root")
    env = dict(os.environ,
               PKG_CONFIG_PATH=os.path.join(prefix, "lib", "pkgconfig"))
    plain = ["-Dexamples=disabled", "-Dnls=disabled"]
    for module, opts in (
            ("gstreamer", plain + ["-Dintrospection=disabled",
                                   "-Dtools=disabled", "-Dbenchmarks=disabled",
                                   "-Dcheck=disabled",
                                   "-Dptp-helper=disabled"]),
            ("gst-plugins-base", plain + ["-Dintrospection=disabled",
                                          "-Dapp=enabled", "-Dgl=disabled",
                                          "-Dtools=disabled"]),
            ("gst-plugins-good", plain + ["-Disomp4=enabled",
                                          "-Dmatroska=enabled"])):
        src = os.path.join(workdir, module)
        os.makedirs(src)
        subprocess.run(["tar", "-xf", gst_tarball(module), "-C", src,
                        "--strip-components=1"], check=True)
        must(["meson", "setup", "build", "--wrap-mode=nodownload",
              "--prefix=" + prefix, "--libdir=lib",
              "--buildtype=debugoptimized", "-Ddefault_library=static",
              "-Db_sanitize=address,undefined", "-Dauto_features=disabled",
              "-Dtests=disabled", "-Ddoc=disabled", *opts],
             module, cwd=src, env=env)
        must(["ninja", "-C", "build", "install"], module, cwd=src, env=env)
    flags = subprocess.run(
        ["pkg-config", "--static", "--cflags", "--libs", "gstreamer-app-1.0",
         "gstreamer-riff-1.0", "gstreamer-tag-1.0", "gstreamer-audio-1.0",
         "gstreamer-video-1.0", "gstreamer-pbutils-1.0", "gstreamer-rtp-1.0",
         "zlib"], env=env, capture_output=True, text=True,
        check=True).stdout.split()
    plugins = os.path.join(prefix, "lib", "gstreamer-1.0")
    binaries = {}
    for name, demux, caps in (("gst-qtdemux", "qtdemux", "video/quicktime"),
                              ("gst-matroska", "matroskademux",
                               "video/x-matroska")):
        b = os.path.join(workdir, "fz-" + name)
        must(["gcc", *SAN, "-w", '-DDEMUX="%s"' % demux,
              '-DCAPS="%s"' % caps, "-o", b,
              os.path.join(ROOT, "tests", "fuzz", "gst_demux_harness.c"),
              os.path.join(ROOT, "tests", "fuzz", "onefile.c"),
              "-L" + plugins, "-lgstisomp4", "-lgstmatroska", "-lgstapp",
              "-lgstcoreelements", *flags], "the GStreamer harness")
        binaries[name] = b
    return binaries


def gst_seeds(workdir):
    """MP4 and WebM files to corrupt, made by the host's FFmpeg (none
    without one): H.264 and AAC in MP4, VP9 and Opus in WebM, short"""
    seeds = {"gst-qtdemux": [], "gst-matroska": []}
    if not shutil.which("ffmpeg"):
        return seeds
    for name, out, args in (
            ("gst-qtdemux", "seed.mp4", ["-c:v", "libx264", "-c:a", "aac"]),
            ("gst-matroska", "seed.webm", ["-c:v", "libvpx-vp9",
                                           "-c:a", "libopus"])):
        path = os.path.join(workdir, out)
        r = subprocess.run(
            ["ffmpeg", "-hide_banner", "-loglevel", "error", "-y", "-f",
             "lavfi", "-i", "testsrc2=size=64x48:rate=10:duration=0.5",
             "-f", "lavfi", "-i", "sine=duration=0.5", *args, path],
            capture_output=True)
        if r.returncode == 0:
            seeds[name].append(open(path, "rb").read())
    return seeds


def media_seeds(corpus):
    """Pictures from the decoders of our own above, the XML test's
    documents in the form libxml2's fuzzers read (options, then each
    entity's name and text ending in a backslash and a newline), and
    the system's fonts"""
    def entity(text):
        return text.replace(b"\\", b"\\\\") + b"\\\n"
    docs = []
    xdir = os.path.join(ROOT, "scripts", "tests", "xml")
    for name in sorted(os.listdir(xdir)):
        if name.endswith(".xml"):
            docs.append((name.encode(), open(os.path.join(xdir, name),
                                             "rb").read()))
    xml, reader, xpath, uri = [], [], [], []
    for name, text in docs:
        ents = entity(name) + entity(text)
        xml.append(struct.pack(">III", 0, 0, 0) + ents)
        reader.append(struct.pack(">II", 0, 0) + entity(b"") + ents)
        xpath.append(struct.pack(">I", 0) + entity(b"//*[@id] | count(//*)")
                     + entity(text))
    for u in (b"https://user@example.org:8080/a/b?c=d#e", b"../up/./x.svg",
              b"file:///home/a%20b.xml", b"urn:isbn:0451450523"):
        uri.append(struct.pack(">I", 0) + entity(u) +
                   entity(b"http://base.example/dir/page.html"))
    fonts = [open(os.path.join(ROOT, "fonts", f), "rb").read()
             for f in sorted(os.listdir(os.path.join(ROOT, "fonts")))
             if f.endswith(".ttf")]
    return {
        "libpng": list(corpus.get("png", [])),
        "libjpeg": list(corpus.get("jpeg", [])),
        "libjpeg-api": list(corpus.get("jpeg", [])),
        "libxml2-xml": xml, "libxml2-reader": reader,
        "libxml2-valid": [struct.pack(">II", 0, 0) + entity(n) + entity(t)
                          for n, t in docs],
        "libxml2-xpath": xpath, "libxml2-uri": uri,
        "freetype": fonts,
    }


# What WPE's port of WebKit adds that reads what a page sends (Makefile,
# 'What WPE's port of WebKit needs'): libwebp with ours - its own are
# written for FuzzTest - libtasn1's own two for DER, and ours for
# HarfBuzz, whose kept src/ has none

def build_wpe(workdir):
    """libwebp (its SIMD as ThreadOS has it: SSE2, no SSE4.1 or AVX2),
    libtasn1 and HarfBuzz built for the host under the sanitizers from
    the sources the Makefile names, each fuzzer linked with
    tests/fuzz/onefile.c"""
    cflags = "CFLAGS=" + " ".join(SAN)
    driver = os.path.join(FUZZ, "onefile.c")
    binaries = {}

    webp = unpack("WEBP_TAR", workdir, "libwebp")
    must(["./configure", "--disable-shared", "--enable-static",
          "--disable-sse4.1", "--disable-avx2", "--disable-gl", "--disable-sdl",
          "--disable-png", "--disable-jpeg", "--disable-tiff", "--disable-gif",
          "--disable-wic", "--enable-libwebpdemux", cflags], "libwebp", cwd=webp)
    must(["make", "-j8", "-C", "sharpyuv"], "libwebp", cwd=webp)
    must(["make", "-j8", "-C", "src"], "libwebp", cwd=webp)
    b = os.path.join(workdir, "fz-wpe-webp")
    must(["gcc", *SAN, "-w", "-I", os.path.join(webp, "src"), "-o", b,
          os.path.join(FUZZ, "webp_harness.c"), driver,
          os.path.join(webp, "src", "demux", ".libs", "libwebpdemux.a"),
          os.path.join(webp, "src", ".libs", "libwebp.a"),
          os.path.join(webp, "sharpyuv", ".libs", "libsharpyuv.a"),
          "-lm", "-lpthread"], "the libwebp harness")
    binaries["wpe-webp"] = b

    asn = unpack("TASN1_TAR", workdir, "libtasn1")
    must(["./configure", "--disable-shared", "--enable-static", "--disable-doc",
          cflags], "libtasn1", cwd=asn)
    must(["make", "-j8", "-C", "lib"], "libtasn1", cwd=asn)
    for name, src in (("wpe-tasn1-pkix", "libtasn1_pkix_der_fuzzer.c"),
                      ("wpe-tasn1-der", "asn1_decode_simple_der_fuzzer.c")):
        b = os.path.join(workdir, "fz-" + name)
        must(["gcc", *SAN, "-w", "-I", asn,
              "-I", os.path.join(asn, "lib", "includes"),
              "-I", os.path.join(asn, "fuzz"), "-o", b,
              os.path.join(asn, "fuzz", src), driver,
              os.path.join(asn, "lib", ".libs", "libtasn1.a")],
             "libtasn1's " + src)
        binaries[name] = b

    hb = os.path.join(ROOT, "third_party", "harfbuzz", "src")
    obj = os.path.join(workdir, "harfbuzz.o")
    must(["g++", *SAN, "-w", "-fno-exceptions", "-fno-rtti", "-c",
          os.path.join(hb, "harfbuzz.cc"), "-o", obj], "HarfBuzz")
    b = os.path.join(workdir, "fz-wpe-harfbuzz")
    objs = []
    for src in (os.path.join(FUZZ, "harfbuzz_harness.c"), driver):
        objs.append(os.path.join(workdir, os.path.basename(src) + ".hb.o"))
        must(["gcc", *SAN, "-w", "-I", hb, "-c", src, "-o", objs[-1]],
             "the HarfBuzz harness")
    must(["g++", *SAN, "-o", b, *objs, obj], "the HarfBuzz harness")
    binaries["wpe-harfbuzz"] = b
    return binaries


def wpe_seeds(corpus):
    """The WebP pictures above; certificates in DER, the form the
    PKIX fuzzer takes them in; and fonts: the system's, and t_wpedeps's
    own with its ligatures, kerning, small capitals and marks"""
    sys.path.insert(0, os.path.join(ROOT, "scripts", "tests"))
    import t_wpedeps                       # noqa: E402
    fonts = [open(os.path.join(ROOT, "fonts", f), "rb").read()
             for f in sorted(os.listdir(os.path.join(ROOT, "fonts")))
             if f.endswith(".ttf")]
    fonts.append(t_wpedeps.make_font())
    return {
        "wpe-webp": list(corpus.get("webp", [])),
        "wpe-tasn1-pkix": list(corpus["x509"]),
        "wpe-tasn1-der": [b"\x03\x05\x00" + b"wpe!", b"\x04\x03abc",
                          b"\x04\x81\x80" + bytes(128)] + list(corpus["x509"])[:4],
        "wpe-harfbuzz": fonts,
    }


# The libraries under the web engine's network process (Makefile, 'The
# network'): OpenSSL's own fuzzers - certificates, ASN.1, PEM and both
# ends of a TLS handshake - ours for nghttp2, whose archive has none,
# libpsl's and libsoup's own
OPENSSL_FUZZERS = ("x509", "asn1", "pem", "client", "server")
LIBPSL_FUZZERS = ("libpsl_fuzzer", "libpsl_load_fuzzer",
                  "libpsl_load_dafsa_fuzzer")
SOUP_FUZZERS = ("cookie_parse", "date_time", "decode_data_uri",
                "header_parsing", "headers_parse_request",
                "headers_parse_response", "content_sniffer")


def build_net(workdir):
    """OpenSSL, nghttp2, libpsl and libsoup built for the host under the
    sanitizers from the archives the Makefile names, libsoup against
    build_glib()'s GLib and the other two installed beside it; each
    fuzzer linked with tests/fuzz/onefile.c"""
    driver = os.path.join(FUZZ, "onefile.c")
    root = os.path.join(workdir, "net-root")
    binaries = {}

    ssl = unpack("OPENSSL_TAR", workdir, "openssl")
    # (as OSS-Fuzz builds it: FUZZING_BUILD_MODE lets a handshake past
    # the checks a fuzzer cannot satisfy, and its assembly reads words
    # at any alignment, on purpose)
    must(["./Configure", "linux-x86_64", "no-shared", "no-tests", "no-docs",
          "no-apps", "enable-asan", "enable-ubsan", "-DPEDANTIC",
          "-DFUZZING_BUILD_MODE_UNSAFE_FOR_PRODUCTION",
          "-fno-sanitize=alignment", "CC=gcc"], "OpenSSL", cwd=ssl)
    must(["make", "-j8", "build_libs"], "OpenSSL", cwd=ssl)
    fz = os.path.join(ssl, "fuzz")
    for name in OPENSSL_FUZZERS:
        b = os.path.join(workdir, "fz-openssl-" + name)
        must(["gcc", *SAN, "-fno-sanitize=alignment",
              "-DFUZZING_BUILD_MODE_UNSAFE_FOR_PRODUCTION", "-w",
              "-I", os.path.join(ssl, "include"), "-I", fz, "-o", b,
              os.path.join(fz, name + ".c"), os.path.join(fz, "fuzz_rand.c"),
              os.path.join(FUZZ, "openssl_shim.c"), driver,
              os.path.join(ssl, "libssl.a"), os.path.join(ssl, "libcrypto.a"),
              "-lpthread", "-ldl"], "OpenSSL's fuzz " + name)
        binaries["openssl-" + name] = b

    h2 = unpack("NGHTTP2_TAR", workdir, "nghttp2")
    must(["./configure", "--disable-shared", "--enable-static",
          "--enable-lib-only", "--prefix=" + root, "--libdir=" + root + "/lib",
          "CFLAGS=" + " ".join(SAN)], "nghttp2", cwd=h2)
    must(["make", "-j8", "-C", "lib", "install"], "nghttp2", cwd=h2)
    b = os.path.join(workdir, "fz-nghttp2")
    must(["gcc", *SAN, "-I", os.path.join(root, "include"), "-o", b,
          os.path.join(FUZZ, "nghttp2_harness.c"), driver,
          os.path.join(root, "lib", "libnghttp2.a")], "the nghttp2 harness")
    binaries["nghttp2"] = b

    psl = unpack("LIBPSL_TAR", workdir, "libpsl")
    must(["meson", "setup", "build", "--wrap-mode=nodownload",
          "--prefix=" + root, "--libdir=lib", "--buildtype=debugoptimized",
          "-Ddefault_library=static", "-Db_sanitize=address,undefined",
          "-Druntime=no", "-Dbuiltin=true", "-Dtests=false", "-Ddocs=false"],
         "libpsl", cwd=psl)
    must(["ninja", "-C", "build", "install"], "libpsl", cwd=psl)
    for name in LIBPSL_FUZZERS:
        b = os.path.join(workdir, "fz-" + name)
        # (they include the config.h meson wrote; their own driver,
        # main.c, reads the corpus directories itself)
        must(["gcc", *SAN, "-w", "-I", os.path.join(psl, "build"),
              "-I", os.path.join(psl, "include"),
              "-I", os.path.join(psl, "fuzz"), "-o", b,
              os.path.join(psl, "fuzz", name + ".c"), driver,
              os.path.join(root, "lib", "libpsl.a")], "libpsl's " + name)
        binaries[name.replace("_fuzzer", "").replace("_", "-")] = b

    soup = unpack("LIBSOUP_TAR", workdir, "libsoup")
    env = dict(os.environ, PKG_CONFIG_PATH=":".join(
        [os.path.join(root, "lib", "pkgconfig"),
         os.path.join(workdir, "glib-root", "lib", "pkgconfig")]))
    must(["meson", "setup", "build", "--wrap-mode=nodownload",
          "--prefix=" + root, "--libdir=lib", "--buildtype=debugoptimized",
          "-Ddefault_library=static", "-Db_sanitize=address,undefined",
          "-Dgssapi=disabled", "-Dntlm=disabled", "-Dbrotli=disabled",
          "-Dzstd=disabled", "-Dtls_check=false", "-Dintrospection=disabled",
          "-Dvapi=disabled", "-Ddocs=disabled", "-Ddoc_tests=false",
          "-Dtests=false", "-Dautobahn=disabled", "-Dinstalled_tests=false",
          "-Dsysprof=disabled", "-Dfuzzing=disabled",
          "-Dpkcs11_tests=disabled"], "libsoup", cwd=soup, env=env)
    must(["ninja", "-C", "build", "install"], "libsoup", cwd=soup, env=env)
    flags = subprocess.run(["pkg-config", "--static", "--cflags", "--libs",
                            "libsoup-3.0"], env=env, capture_output=True,
                           text=True, check=True).stdout.split()
    fz = os.path.join(soup, "fuzzing")
    for name in SOUP_FUZZERS:
        b = os.path.join(workdir, "fz-soup-" + name)
        must(["gcc", *SAN, "-DFUZZING_BUILD_MODE_UNSAFE_FOR_PRODUCTION",
              "-w", "-I", fz, "-o", b, os.path.join(fz, "fuzz_%s.c" % name),
              driver, *flags], "libsoup's fuzz_" + name)
        binaries["soup-" + name.replace("_", "-")] = b
    return binaries, {"psl": os.path.join(psl, "fuzz"), "soup": soup}


def h2_frame(kind, flags, stream, payload):
    return struct.pack(">I", len(payload))[1:] + bytes([kind, flags]) + \
        struct.pack(">I", stream) + payload


def tls_flights(workdir):
    """What both ends of a TLS handshake send first, as Python's ssl
    (the host's OpenSSL, a separate build) writes it: the client's
    hellos for OpenSSL's server fuzzer and the server's answers for its
    client fuzzer, in TLS 1.3 and 1.2, with RSA and ECDSA certificates
    from seeds()"""
    import ssl
    hellos, answers = [], []
    for tag in ("rsa", "p256"):
        for top in (ssl.TLSVersion.TLSv1_3, ssl.TLSVersion.TLSv1_2):
            srv = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
            srv.load_cert_chain(os.path.join(workdir, tag + ".pem"),
                                os.path.join(workdir, tag + ".key"))
            cli = ssl.SSLContext(ssl.PROTOCOL_TLS_CLIENT)
            cli.check_hostname = False
            cli.verify_mode = ssl.CERT_NONE
            cli.maximum_version = top
            cli.set_alpn_protocols(["h2", "http/1.1"])
            pipes = [ssl.MemoryBIO() for _ in range(4)]
            c = cli.wrap_bio(pipes[0], pipes[1], server_hostname="localhost")
            s = srv.wrap_bio(pipes[2], pipes[3], server_side=True)
            try:
                c.do_handshake()
            except ssl.SSLWantReadError:
                pass
            hello = pipes[1].read()
            pipes[2].write(hello)
            try:
                s.do_handshake()
            except ssl.SSLWantReadError:
                pass
            hellos.append(hello)
            answers.append(pipes[3].read())
    return hellos, answers


def net_seeds(workdir, corpus, dirs):
    """Certificates, keys and signatures from seeds() for OpenSSL's
    parsers and TLS flights for its handshakes; HTTP/2 frames as a
    server and a client send them; libpsl's and libsoup's corpora from
    their archives"""
    def files(d, limit=20000):
        if not os.path.isdir(d):
            return []
        return [open(os.path.join(d, f), "rb").read()
                for f in sorted(os.listdir(d))
                if os.path.isfile(os.path.join(d, f))
                and os.path.getsize(os.path.join(d, f)) <= limit]
    pem = [open(os.path.join(workdir, t + ext), "rb").read()
           for t in ("rsa", "p256", "p384") for ext in (".pem", ".key")]
    hellos, answers = tls_flights(workdir)

    settings = h2_frame(4, 0, 0, struct.pack(">HIHI", 3, 100, 4, 65535))
    ack = h2_frame(4, 1, 0, b"")
    # RFC 7541's examples: a response (C.6.1, Huffman-coded) and a
    # request (C.4.1); then indexed, literal and a table size update
    response = bytes.fromhex(
        "488264025885aec3771a4b6196d07abe941054d444a8200595040b8166e082a6"
        "2d1bff6e919d29ad171863c78f0b97c8e9ae82ae43d3")
    request = bytes.fromhex("828684418cf1e3c2e5f23a6ba0ab90f4ff")
    server = (settings + ack +
              h2_frame(1, 4, 1, response) +
              h2_frame(0, 8, 1, b"\x03hello, world\x00\x00\x00") +
              h2_frame(0, 1, 1, b"!") +
              h2_frame(8, 0, 0, struct.pack(">I", 1 << 20)) +
              h2_frame(6, 0, 0, b"12345678") +
              h2_frame(5, 4, 1, struct.pack(">I", 2) + b"\x88") +
              h2_frame(7, 0, 0, struct.pack(">II", 1, 0)))
    split = (settings + h2_frame(1, 0, 1, b"\x3f\xe1\x1f\x88") +
             h2_frame(9, 4, 1, b"\x5f\x09text/html") +
             h2_frame(3, 0, 1, struct.pack(">I", 8)))
    client = (settings + ack +
              h2_frame(1, 4 | 1, 1, request) +
              h2_frame(1, 4 | 0x20, 3, struct.pack(">IB", 1, 15) + request) +
              h2_frame(0, 1, 3, b"posted") +
              h2_frame(2, 0, 3, struct.pack(">IB", 0, 200)) +
              h2_frame(3, 0, 3, struct.pack(">I", 8)))

    psl = {name: files(os.path.join(dirs["psl"], name + ".in"))
           for name in LIBPSL_FUZZERS}
    soup = {name: files(os.path.join(dirs["soup"], "fuzzing", "corpus",
                                     "fuzz_" + name))
            for name in SOUP_FUZZERS}
    soup["content_sniffer"] = files(os.path.join(dirs["soup"], "tests",
                                                 "resources"))
    out = {
        "openssl-x509": list(corpus["x509"]),
        "openssl-asn1": (list(corpus["x509"]) + list(corpus["ecdsa"]) +
                         list(corpus["mbedtls-privkey"]) +
                         list(corpus["mbedtls-pubkey"])),
        "openssl-pem": pem,
        "openssl-client": answers,
        "openssl-server": hellos,
        "nghttp2": [server, split, client],
    }
    for name, seeds in psl.items():
        out[name.replace("_fuzzer", "").replace("_", "-")] = seeds
    for name, seeds in soup.items():
        out["soup-" + name.replace("_", "-")] = seeds
    return {k: v for k, v in out.items() if v}


def mbedtls_seeds(workdir):
    """Keys for Mbed TLS's key parsers, private and public, in DER and
    in PEM - the certificates come from seeds()"""
    pub, priv = [], []
    for tag in ("rsa", "p256", "p384"):
        key = os.path.join(workdir, tag + ".key")
        for form in ("DER", "PEM"):
            for args, bucket in ((["-in", key], priv),
                                 (["-in", key, "-pubout"], pub)):
                out = subprocess.run(["openssl", "pkey", *args, "-outform",
                                      form], capture_output=True, timeout=60)
                if out.returncode == 0:
                    bucket.append(out.stdout)
    return pub, priv
def build_fdt(workdir):
    """The ARM64 kernel's fdt.c, straight out of kernelarm64/, with the
    shared string.c it uses. Nothing to stub: it reads memory and
    nothing else."""
    binary = os.path.join(workdir, "fharness")
    cmd = ["gcc", "-I", os.path.join(ROOT, "kernelarm64"), "-fno-builtin",
           "-fsanitize=address,undefined", "-fno-sanitize-recover=all",
           "-fno-omit-frame-pointer", "-g", "-O1", "-Wall", "-Wextra",
           "-o", binary, os.path.join(FUZZ, "fdt_harness.c"),
           os.path.join(ROOT, "kernelarm64", "fdt.c"),
           os.path.join(ROOT, "kernel", "string.c")]
    out = subprocess.run(cmd, capture_output=True, text=True)
    if out.returncode != 0:
        print(out.stderr[:3000])
        raise SystemExit("the device tree harness could not be built")
    return binary


def make_fdt(mem_mib, cores, size_cells=2, more_memory=None, gic=2,
             bootargs=None, psci="hvc", initrd=None, mem_ranges=None,
             memreserve=(), resmem=None, resmem_cells=None,
             uart_status=None, screens=(), chosen_cells=None, timers=(),
             gic_icells=None, uart=True, extra=None):
    """A flattened device tree laid out the way QEMU's virt machine lays
    out its own: a UART, an interrupt controller (with a child node of
    its own), a memory node, the cores under /cpus next to a cpu-map
    that is not a core, and /chosen - with, given initrd=(start, end,
    cells), where a bootloader put the ramdisk. A phone's bootloader
    adds more: mem_ranges=[(base, size), ...] in one node in place of
    mem_mib's, the header's /memreserve/ pairs, and /reserved-memory
    with resmem=[(name, [(base, size), ...], {"no-map": b"", ...})] -
    in cells of its own if resmem_cells=(address, size). Its UART may
    carry a status (uart_status); screens=[(parent, base, size, props)]
    are simple-framebuffer nodes at the root ("/") or under /chosen,
    which takes cells of its own with chosen_cells=(address, size).
    timers=[(props, [specifier, ...])] are arm,armv8-timer nodes, each
    specifier a tuple of cells - as many as the interrupt controller's
    #interrupt-cells, which gic_icells writes into its node.
    extra(begin, prop, end, cells) writes nodes of its own first under
    the root - buses, with devices in them - and gic=0 and uart=False
    leave out the root's own controller and serial port.
    Written from the specification (v17), not by the code under test."""
    strings, names = bytearray(), {}
    st = bytearray()

    def name_at(n):
        if n not in names:
            names[n] = len(strings)
            strings.extend(n.encode() + b"\0")
        return names[n]

    def pad(b):
        return b + b"\0" * (-len(b) % 4)

    def begin(n):
        st.extend(struct.pack(">I", 1) + pad(n.encode() + b"\0"))

    def end():
        st.extend(struct.pack(">I", 2))

    def prop(n, v):
        st.extend(struct.pack(">III", 3, len(v), name_at(n)) + pad(v))

    def cells(*v):
        return b"".join(struct.pack(">I", x) for x in v)

    def reg(base, size):
        if size_cells == 2:
            return cells(base >> 32, base & 0xFFFFFFFF, size >> 32,
                         size & 0xFFFFFFFF)
        return cells(base >> 32, base & 0xFFFFFFFF, size)

    def screen(base, size, props, ac, sc):
        # "_cells" writes its reg in other cells than its parent's
        ac, sc = props.get("_cells", (ac, sc))
        begin("framebuffer@%x" % base)
        prop("compatible", b"simple-framebuffer\0")
        prop("reg", (cells(base >> 32, base & 0xFFFFFFFF) if ac == 2
                     else cells(base)) +
             (cells(size >> 32, size & 0xFFFFFFFF) if sc == 2
              else cells(size)))
        for k, v in props.items():
            if k != "_cells":
                prop(k, cells(v) if isinstance(v, int) else v)
        end()

    def memory(base, size):
        begin("memory@%x" % base)
        prop("reg", reg(base, size))
        prop("device_type", b"memory\0")
        end()

    begin("")
    prop("#address-cells", cells(2))
    prop("#size-cells", cells(size_cells))
    prop("compatible", b"linux,dummy-virt\0")
    if extra:
        extra(begin, prop, end, cells)
    if uart:
        begin("pl011@9000000")
        prop("reg", reg(0x09000000, 0x1000))
        prop("compatible", b"arm,pl011\0arm,primecell\0")
        if uart_status is not None:
            prop("status", uart_status)
        end()
    for parent, base, size, props in screens:
        if parent == "/":
            screen(base, size, props, 2, size_cells)
    for props, specs in timers:
        begin("timer")
        prop("compatible", b"arm,armv8-timer\0arm,armv7-timer\0")
        for k, v in props.items():
            prop(k, v)
        prop("interrupts", b"".join(cells(*s) for s in specs))
        end()
    if gic:
        begin("intc@8000000")
    if gic and gic_icells is not None:
        prop("#interrupt-cells", cells(gic_icells))
    if gic == 2:
        # The name it is known by is not the first in the list
        prop("compatible", b"arm,arm-v8-gic\0arm,cortex-a15-gic\0")
        prop("reg", reg(0x08000000, 0x10000) + reg(0x08010000, 0x10000))
        begin("v2m@8020000")
        prop("compatible", b"arm,gic-v2m-frame\0")
        prop("reg", reg(0x08020000, 0x1000))
        end()
    elif gic:
        prop("compatible", b"arm,gic-v3\0")
        prop("reg", reg(0x08000000, 0x10000) + reg(0x080A0000, 0xF60000))
    if gic:
        end()
    if mem_ranges:
        begin("memory@%x" % mem_ranges[0][0])
        prop("reg", b"".join(reg(b, n) for b, n in mem_ranges))
        prop("device_type", b"memory\0")
        end()
    else:
        memory(0x40000000, mem_mib << 20)
    if more_memory:
        memory(*more_memory)
    if resmem is not None:
        ac, sc = resmem_cells or (2, size_cells)

        def rreg(base, size):
            out = cells(base >> 32, base & 0xFFFFFFFF) if ac == 2 \
                else cells(base)
            return out + (cells(size >> 32, size & 0xFFFFFFFF) if sc == 2
                          else cells(size))
        begin("reserved-memory")
        prop("#address-cells", cells(ac))
        prop("#size-cells", cells(sc))
        prop("ranges", b"")
        for name, ranges, more in resmem:
            begin(name)
            # Some properties before the range, some after: the reader
            # must not care where in the node no-map is
            for k, v in more.items():
                if k != "no-map":
                    prop(k, v)
            if ranges:
                prop("reg", b"".join(rreg(b, n) for b, n in ranges))
            if "no-map" in more:
                prop("no-map", b"")
            end()
        end()
    begin("cpus")
    prop("#address-cells", cells(1))
    prop("#size-cells", cells(0))
    begin("cpu-map")
    begin("socket0")
    end()
    end()
    for i in range(cores):
        # virt's MPIDRs: eight cores to a cluster, the cluster in Aff1
        begin("cpu@%d" % i)
        prop("device_type", b"cpu\0")
        prop("reg", cells((i // 8) << 8 | i % 8))
        end()
    end()
    if psci:
        begin("psci")
        prop("compatible", b"arm,psci-1.0\0arm,psci-0.2\0arm,psci\0")
        prop("method", psci.encode() + b"\0")
        end()
    begin("chosen")
    if bootargs is not None:
        prop("bootargs", bootargs.encode() + b"\0")
    if initrd:
        start, stop, n = initrd
        word = (lambda v: cells(v >> 32, v & 0xFFFFFFFF)) if n == 2 else cells
        prop("linux,initrd-start", word(start))
        prop("linux,initrd-end", word(stop))
    prop("stdout-path", b"/pl011@9000000\0")
    # Where /chosen gives no cells of its own, its children take the
    # root's: Linux looks up the tree for them (of_n_addr_cells), and
    # phones' trees are made for Linux, not the specification's two
    # and one
    ac, sc = chosen_cells or (2, size_cells)
    if chosen_cells:
        prop("#address-cells", cells(ac))
        prop("#size-cells", cells(sc))
        prop("ranges", b"")
    for parent, base, size, props in screens:
        if parent == "/chosen":
            screen(base, size, props, ac, sc)
    end()
    end()
    st.extend(struct.pack(">I", 9))

    reserve = b"".join(struct.pack(">QQ", a, n) for a, n in memreserve) + \
        b"\0" * 16
    off_struct = 40 + len(reserve)
    off_strings = off_struct + len(st)
    total = off_strings + len(strings)
    header = struct.pack(">10I", 0xD00DFEED, total, off_struct, off_strings,
                         40, 17, 16, 0, len(strings), len(st))
    return header + reserve + bytes(st) + bytes(strings)


_GIC2 = " gic=v2 dist=0x8000000 cpu=0x8010000"
# virt's 256 MiB, nothing kept back
_R256 = " ranges=0x40000000+0x10000000 top=0x50000000 resv=-"
# Every tree but the cut-short one and the screens' has virt's serial
# port, and none a screen left lit
_UART = " uart=0x9000000 fb=- vtimer=-"
_NO_UART = " uart=- fb=- vtimer=-"


def _fb(w, h, stride, fmt):
    return {"width": w, "height": h, "stride": stride,
            "format": fmt.encode() + b"\0"}
FDT_TREES = [
    ("256 MiB and two cores", make_fdt(256, 2),
     "r=0 mem=256 MiB base=0x40000000 cpus=2" + _GIC2 +
     " args=- psci=hvc ids=0,1 initrd=-"
     " ranges=0x40000000+0x10000000 top=0x50000000 resv=-" + _UART),
    ("a gigabyte, four cores, smc and a command line",
     make_fdt(1024, 4, bootargs="selftest=brk quiet", psci="smc"),
     "r=0 mem=1024 MiB base=0x40000000 cpus=4" + _GIC2 +
     " args=selftest=brk quiet psci=smc ids=0,1,2,3 initrd=-"
     " ranges=0x40000000+0x40000000 top=0x80000000 resv=-" + _UART),
    # More cores than are kept: all counted, the first eight's MPIDRs
    # kept, and nothing written past them
    ("nine cores", make_fdt(256, 9),
     "r=0 mem=256 MiB base=0x40000000 cpus=9" + _GIC2 +
     " args=- psci=hvc ids=0,1,2,3,4,5,6,7 initrd=-"
     " ranges=0x40000000+0x10000000 top=0x50000000 resv=-" + _UART),
    # One-cell sizes, and memory in two places, the second above 4 GiB
    ("two memory ranges, one-cell sizes, no PSCI",
     make_fdt(512, 1, size_cells=1, more_memory=(0x100000000, 2048 << 20),
              psci=None),
     "r=0 mem=2560 MiB base=0x40000000 cpus=1" + _GIC2 +
     " args=- psci=- ids=0 initrd=-"
     " ranges=0x40000000+0x20000000,0x100000000+0x80000000 "
     "top=0x180000000 resv=-" + _UART),
    # The redistributors are its second range, where a v2 has its CPU
    # interface
    ("a GICv3", make_fdt(256, 1, gic=3),
     "r=0 mem=256 MiB base=0x40000000 cpus=1 gic=v3 dist=0x8000000 "
     "cpu=0x80a0000 args=- psci=hvc ids=0 initrd=-"
     " ranges=0x40000000+0x10000000 top=0x50000000 resv=-" + _UART),
    ("a tree cut short", make_fdt(256, 2)[:-40],
     "r=-1 mem=0 MiB base=0x0 cpus=0 gic=v0 dist=0x0 cpu=0x0 args=- "
     "psci=- ids= initrd=- ranges=- top=0x0 resv=-" + _NO_UART),
    # Where the ramdisk is: one cell each, as QEMU writes it, and two,
    # as U-Boot and a phone's bootloader do - above 4 GiB, where the
    # high word must not be lost
    ("a ramdisk in one-cell numbers", make_fdt(256, 1,
     initrd=(0x48000000, 0x481E8F35, 1)),
     "r=0 mem=256 MiB base=0x40000000 cpus=1" + _GIC2 +
     " args=- psci=hvc ids=0 initrd=0x48000000-0x481e8f35"
     " ranges=0x40000000+0x10000000 top=0x50000000 resv=-" + _UART),
    ("a ramdisk in two-cell numbers, above 4 GiB", make_fdt(
     512, 1, more_memory=(0x880000000, 4096 << 20),
     initrd=(0x8A0001234, 0x8A0400000, 2)),
     "r=0 mem=4608 MiB base=0x40000000 cpus=1" + _GIC2 +
     " args=- psci=hvc ids=0 initrd=0x8a0001234-0x8a0400000"
     " ranges=0x40000000+0x20000000,0x880000000+0x100000000 "
     "top=0x980000000 resv=-" + _UART),
    # A phone's memory, the way a Qualcomm bootloader leaves it: RAM in
    # ranges with holes, the header's /memreserve/, and /reserved-memory
    # - kept back and mapped, kept back and never mapped (no-map, after
    # its range or before it), two ranges in one region, a region
    # switched off, one with only a size (the kernel's to place) and
    # one in cells of the node's own, not the root's
    ("a phone's memory", make_fdt(
        0, 1,
        mem_ranges=[(0x80000000, 0x3A00000), (0x8B000000, 0x5000000),
                (0xA0000000, 0x60000000)],
        memreserve=[(0x9FF00000, 0x100000)],
        resmem=[("hyp@80000000", [(0x80000000, 0x600000)], {"no-map": b""}),
                ("splash@5c000000", [(0xE1000000, 0x2300000)], {}),
                ("modem@8b000000", [(0x8B000000, 0x1E00000),
                                     (0x8D000000, 0x100000)],
                 {"no-map": b"", "compatible": b"removed-dma-pool\0"}),
                ("off@90000000", [(0x90000000, 0x1000)],
                 {"no-map": b"", "status": b"disabled\0"}),
                ("on@91000000", [(0x91000000, 0x1000)],
                 {"status": b"okay\0"}),
                ("pool", [], {"size": struct.pack(">Q", 0x400000),
                              "reusable": b""})]),
     "r=0 mem=1674 MiB base=0x80000000 cpus=1" + _GIC2 +
     " args=- psci=hvc ids=0 initrd=- ranges=0x80000000+0x3a00000,"
     "0x8b000000+0x5000000,0xa0000000+0x60000000 top=0x100000000 "
     "resv=0x9ff00000+0x100000,0x80000000+0x600000!,0xe1000000+0x2300000,"
     "0x8b000000+0x1e00000!,0x8d000000+0x100000!,0x91000000+0x1000" + _UART),
    ("reserved memory in one-cell numbers", make_fdt(
        256, 1, resmem_cells=(1, 1),
        resmem=[("fb@48000000", [(0x48000000, 0x400000)], {"no-map": b""})]),
     "r=0 mem=256 MiB base=0x40000000 cpus=1" + _GIC2 +
     " args=- psci=hvc ids=0 initrd=-" + _R256.replace("resv=-",
     "resv=0x48000000+0x400000!") + _UART),
    # A region whose size runs past the end of the address space keeps
    # everything from its start up, not nothing
    ("a region past the end of the address space", make_fdt(
        256, 1, memreserve=[(0xFFFFFFFFFFFF0000, 0x20000)],
        resmem=[("wrap@4f000000", [(0x4F000000, 0xFFFFFFFFFFFFF000)],
                 {"no-map": b""})]),
     "r=0 mem=256 MiB base=0x40000000 cpus=1" + _GIC2 +
     " args=- psci=hvc ids=0 initrd=-" + _R256.replace("resv=-",
     "resv=0xffffffffffff0000+0x10000,0x4f000000+0xffffffffb1000000!") + _UART),
    # More than the kernel keeps: the rest counted, never dropped quietly
    ("seventy regions kept back", make_fdt(
        256, 1, resmem=[("r@%x" % (0x48000000 + i * 0x10000),
                         [(0x48000000 + i * 0x10000, 0x1000)], {})
                        for i in range(70)]),
     "r=0 mem=256 MiB base=0x40000000 cpus=1" + _GIC2 +
     " args=- psci=hvc ids=0 initrd=-" + _R256.replace("resv=-", "resv=" +
     ",".join("0x%x+0x1000" % (0x48000000 + i * 0x10000)
              for i in range(64))) + " lost=6" + _UART),
    # A phone's: its serial port disabled, its screen under /chosen in
    # /chosen's own cells (two and two), 1080x2400 at 0x9c000000
    ("a phone's screen under /chosen", make_fdt(
        256, 1, uart_status=b"disabled\0", chosen_cells=(2, 2),
        screens=[("/chosen", 0x9c000000, 1080 * 2400 * 4,
                  _fb(1080, 2400, 4320, "a8r8g8b8"))]),
     "r=0 mem=256 MiB base=0x40000000 cpus=1" + _GIC2 +
     " args=- psci=hvc ids=0 initrd=-" + _R256 +
     " uart=- fb=1080x2400@0x9c000000+0x9e3400,4320,1 vtimer=-"),
    # Screens that do not add up, before one that does: disabled, a
    # format it cannot draw, rows past the memory, rows narrower than
    # the pixels, memory past the end of the address space; the one
    # under /chosen in the root's cells (two and two)
    ("screens that do not add up", make_fdt(
        256, 1, uart_status=b"okay\0", screens=[
            ("/", 0x50000000, 0x1000, dict(_fb(32, 32, 128, "a8r8g8b8"),
                                           status=b"disabled\0")),
            ("/", 0x50100000, 0x1000, _fb(32, 32, 128, "x2r10g10b10")),
            ("/", 0x50200000, 0x1000, _fb(32, 33, 128, "a8r8g8b8")),
            ("/", 0x50300000, 0x1000, _fb(32, 32, 127, "a8r8g8b8")),
            ("/", 0xFFFFFFFFFFFFF000, 0x2000, _fb(32, 32, 128, "a8r8g8b8")),
            ("/chosen", 0x50400000, 0x96000, _fb(640, 480, 1280, "r5g6b5")),
        ]),
     "r=0 mem=256 MiB base=0x40000000 cpus=1" + _GIC2 +
     " args=- psci=hvc ids=0 initrd=-" + _R256 +
     " uart=0x9000000 fb=640x480@0x50400000+0x96000,1280,4 vtimer=-"),
    # /chosen in cells of two and one, its screen's reg written in two
    # and two: read as /chosen says, the screen is no size at all - and
    # is not to be taken when /chosen ends, read in the root's cells
    ("a screen not in /chosen's cells", make_fdt(
        256, 1, chosen_cells=(2, 1),
        screens=[("/chosen", 0x50400000, 0x96000,
                  dict(_fb(640, 480, 1280, "r5g6b5"), _cells=(2, 2)))]),
     "r=0 mem=256 MiB base=0x40000000 cpus=1" + _GIC2 +
     " args=- psci=hvc ids=0 initrd=-" + _R256 + _UART),
    # QEMU's timer: secure, non-secure physical, virtual, hypervisor -
    # PPIs 13, 14, 11 and 10; the virtual one is ID 27
    ("QEMU's timer", make_fdt(256, 1, timers=[({}, [
        (1, 13, 0x104), (1, 14, 0x104), (1, 11, 0x104), (1, 10, 0x104)])]),
     "r=0 mem=256 MiB base=0x40000000 cpus=1" + _GIC2 +
     " args=- psci=hvc ids=0 initrd=-" + _R256 +
     " uart=0x9000000 fb=- vtimer=27"),
    # An older Qualcomm phone's: PPIs 1, 2, 3 and 0, the virtual one ID
    # 19 - written in four cells, a GICv3 that splits PPIs between
    # clusters taking a fourth
    ("a Qualcomm phone's timer, in four cells", make_fdt(
        256, 1, gic=3, gic_icells=4, timers=[({}, [
            (1, 1, 0xF08, 0), (1, 2, 0xF08, 0), (1, 3, 0xF08, 0),
            (1, 0, 0xF08, 0)])]),
     "r=0 mem=256 MiB base=0x40000000 cpus=1 gic=v3 dist=0x8000000 "
     "cpu=0x80a0000 args=- psci=hvc ids=0 initrd=-" + _R256 +
     " uart=0x9000000 fb=- vtimer=19"),
    # Timers that name no virtual timer: one switched off, then one
    # whose third interrupt is a shared one (an SPI), which no core's
    # timer can be; the one after them is not read
    ("timers that name no virtual timer", make_fdt(256, 1, timers=[
        ({"status": b"disabled\0"}, [(1, 1, 4), (1, 2, 4), (1, 3, 4),
                                     (1, 0, 4)]),
        ({}, [(1, 1, 4), (1, 2, 4), (0, 5, 4), (1, 0, 4)]),
        ({}, [(1, 13, 4), (1, 14, 4), (1, 11, 4), (1, 10, 4)])]),
     "r=0 mem=256 MiB base=0x40000000 cpus=1" + _GIC2 +
     " args=- psci=hvc ids=0 initrd=-" + _R256 + _UART),
]


def _phone_soc(begin, prop, end, cells):
    """A phone's devices as Qualcomm lays them out: soc@0, a bus of two
    cells whose window is the CPU's addresses as they are, with the
    serial port in it - and in it a bus of one cell whose 0 is the CPU's
    0x8000000, with the interrupt controller, which has a window and a
    child (its ITS) of its own after its properties"""
    def bus(name, n, ranges):
        begin(name)
        prop("compatible", b"simple-bus\0")
        prop("#address-cells", cells(n))
        prop("#size-cells", cells(n))
        prop("ranges", ranges)
    bus("soc@0", 2, cells(0, 0, 0, 0, 0x10, 0))
    begin("serial@9000000")
    prop("compatible", b"arm,pl011\0arm,primecell\0")
    prop("reg", cells(0, 0x9000000, 0, 0x1000))
    end()
    bus("bus@8000000", 1, cells(0, 0, 0x8000000, 0x1000000))
    begin("interrupt-controller@0")
    prop("compatible", b"arm,gic-v3\0")
    prop("#interrupt-cells", cells(4))
    prop("#address-cells", cells(1))
    prop("#size-cells", cells(1))
    prop("ranges", b"")
    prop("reg", cells(0, 0x10000, 0xA0000, 0xF60000))
    begin("msi-controller@80000")
    prop("compatible", b"arm,gic-v3-its\0")
    prop("reg", cells(0x80000, 0x20000))
    end()
    end()
    end()
    end()


def _out_of_reach(begin, prop, end, cells):
    """Devices the CPU cannot reach, each before one it can: a bus
    with no 'ranges' (an interrupt controller at 0x2c000000), a PCI
    bridge in three cells, a window that runs past the end of the
    address space, and one that ends before its device (serial ports
    that would be read as 0x1000 and 0x9001000)"""
    begin("soc")
    prop("compatible", b"simple-bus\0")
    prop("#address-cells", cells(1))
    prop("#size-cells", cells(1))
    begin("interrupt-controller@2c000000")
    prop("compatible", b"arm,gic-400\0")
    prop("reg", cells(0x2C000000, 0x1000, 0x2C010000, 0x1000))
    end()
    end()
    begin("pcie@10000000")
    prop("compatible", b"pci-host-ecam-generic\0")
    prop("#address-cells", cells(3))
    prop("#size-cells", cells(2))
    prop("ranges", cells(0x2000000, 0, 0x10000000, 0, 0x10000000,
                         0, 0x2EFF0000))
    begin("serial@0")
    prop("compatible", b"arm,pl011\0arm,primecell\0")
    prop("reg", cells(0x2000000, 0, 0x10000000, 0, 0x1000))
    end()
    end()
    for name, window, at in (("bus@0", (0, 0xFFFFFFFF, 0xFFFFF000, 0x10000),
                              0x2000),
                             ("bus@1", (0, 0, 0x9000000, 0x1000), 0x1000)):
        begin(name)
        prop("compatible", b"simple-bus\0")
        prop("#address-cells", cells(1))
        prop("#size-cells", cells(1))
        prop("ranges", cells(*window))
        begin("serial@%x" % at)
        prop("compatible", b"arm,pl011\0arm,primecell\0")
        prop("reg", cells(at, 0x1000))
        end()
        end()


def _cellless_bus(begin, prop, end, cells):
    """A bus that gives no cells of its own, only a window of the same
    addresses: its children's 'reg' is in the root's two and two, as
    Linux looks up the tree for them (of_n_addr_cells) - read in the
    specification's two and one, the CPU interface is not where it is"""
    begin("bus")
    prop("compatible", b"simple-bus\0")
    prop("ranges", b"")
    begin("interrupt-controller@8000000")
    prop("compatible", b"arm,cortex-a15-gic\0")
    prop("reg", cells(0, 0x8000000, 0, 0x10000, 0, 0x8010000, 0, 0x10000))
    end()
    end()


def _one_end_too_many(tree):
    """The tree with one more END_NODE after the root's: a node closed
    that was never opened, which closes nothing (the fuzzer's find - a
    device judged at depth 0 read the cells of a node above the root)"""
    off_struct, off_strings = struct.unpack(">II", tree[8:16])
    size_struct = struct.unpack(">I", tree[36:40])[0]
    end = off_struct + size_struct - 4
    assert tree[end:end + 4] == struct.pack(">I", 9)
    st = tree[:end] + struct.pack(">I", 2) + tree[end:off_strings]
    head = bytearray(st[:40])
    struct.pack_into(">I", head, 4, len(tree) + 4)
    struct.pack_into(">I", head, 12, off_strings + 4)
    struct.pack_into(">I", head, 36, size_struct + 4)
    return bytes(head) + st[40:] + tree[off_strings:]


FDT_TREES += [
    ("one end too many", _one_end_too_many(make_fdt(256, 2)),
     "r=0 mem=256 MiB base=0x40000000 cpus=2" + _GIC2 +
     " args=- psci=hvc ids=0,1 initrd=-"
     " ranges=0x40000000+0x10000000 top=0x50000000 resv=-" + _UART),
    ("a bus with no cells of its own", make_fdt(
        256, 1, gic=0, extra=_cellless_bus),
     "r=0 mem=256 MiB base=0x40000000 cpus=1" + _GIC2 +
     " args=- psci=hvc ids=0 initrd=-" + _R256 + _UART),
    # A phone's: the interrupt controller two buses down, its
    # specifiers in four cells, which the timer at the root is read in
    ("a phone's devices under soc@0 and a bus inside it", make_fdt(
        256, 1, gic=0, uart=False, extra=_phone_soc, timers=[({}, [
            (1, 1, 0xF08, 0), (1, 2, 0xF08, 0), (1, 3, 0xF08, 0),
            (1, 0, 0xF08, 0)])]),
     "r=0 mem=256 MiB base=0x40000000 cpus=1 gic=v3 dist=0x8000000 "
     "cpu=0x80a0000 args=- psci=hvc ids=0 initrd=-" + _R256 +
     " uart=0x9000000 fb=- vtimer=19"),
    # None of them taken, and the tree not refused for them: the root's
    # own controller and serial port, after them, are
    ("devices out of the CPU's reach", make_fdt(
        256, 1, extra=_out_of_reach),
     "r=0 mem=256 MiB base=0x40000000 cpus=1" + _GIC2 +
     " args=- psci=hvc ids=0 initrd=-" + _R256 + _UART),
]


def fdt_layouts(binary, workdir):
    """The undamaged trees, held to what they were made with. Returns
    (name, got, want) for every one that differs."""
    wrong = []
    path = os.path.join(workdir, "tree.dtb")
    for name, tree, want in FDT_TREES:
        with open(path, "wb") as f:
            f.write(tree)
        run = subprocess.run([binary, path], capture_output=True, text=True,
                             timeout=30)
        got = run.stdout.strip()
        if run.returncode != 0 or got != want:
            wrong.append((name, got or run.stderr[:300], want))
    return wrong


def fonts():
    """The two fonts the system carries - as valid a start as any."""
    out = []
    for name in ("sans.ttf", "mono.ttf"):
        with open(os.path.join(ROOT, "fonts", name), "rb") as f:
            out.append(f.read())
    return out


def inet_sum(data):
    """The Internet checksum (RFC 1071) of some bytes"""
    if len(data) % 2:
        data += b"\0"
    s = sum(struct.unpack("!%dH" % (len(data) // 2), data))
    while s >> 16:
        s = (s & 0xFFFF) + (s >> 16)
    return ~s & 0xFFFF


def frames():
    """Valid Ethernet frames: ARP, ICMP, UDP and TCP - checksums and
    all, since the kernel drops a frame whose checksums do not add up
    before it looks any further"""
    mac_us = bytes([0x52, 0x54, 0x00, 0x12, 0x34, 0x56])
    mac_them = bytes([0x52, 0x55, 0x0a, 0x00, 0x02, 0x02])
    ip_us = bytes([10, 0, 2, 15])
    ip_them = bytes([10, 0, 2, 2])

    def eth(kind, payload):
        return mac_us + mac_them + kind + payload

    def ip(proto, payload):
        total = 20 + len(payload)
        if proto in (6, 17):
            pseudo = ip_them + ip_us + bytes([0, proto]) + \
                len(payload).to_bytes(2, "big")
            at = 16 if proto == 6 else 6
            c = inet_sum(pseudo + payload)
            payload = payload[:at] + c.to_bytes(2, "big") + payload[at + 2:]
        elif proto == 1:
            c = inet_sum(payload)
            payload = payload[:2] + c.to_bytes(2, "big") + payload[4:]
        hdr = (bytes([0x45, 0x00]) + total.to_bytes(2, "big") +
               b"\x00\x01\x00\x00\x40" + bytes([proto]) + b"\x00\x00" +
               ip_them + ip_us)
        hdr = hdr[:10] + inet_sum(hdr).to_bytes(2, "big") + hdr[12:]
        return eth(b"\x08\x00", hdr + payload)

    out = []

    arp = (b"\x00\x01\x08\x00\x06\x04\x00\x01" + mac_them + ip_them +
           b"\x00" * 6 + ip_us)
    out.append(eth(b"\x08\x06", arp))

    icmp = b"\x08\x00\x00\x00\x12\x34\x00\x01" + b"thread" * 4
    out.append(ip(1, icmp))

    udp_payload = b"a test query"
    udp = (b"\x30\x39" + (53).to_bytes(2, "big") +
           (8 + len(udp_payload)).to_bytes(2, "big") + b"\x00\x00" +
           udp_payload)
    out.append(ip(17, udp))

    tcp = (b"\x30\x39" + (5555).to_bytes(2, "big") +
           b"\x00\x00\x00\x01\x00\x00\x00\x00" +
           b"\x50\x02\xff\xff\x00\x00\x00\x00")
    out.append(ip(6, tcp))
    return out


def seeds(workdir):
    """Valid output data: certificates (RSA and two curves), a signature,
    an HTML page, an HTTP response, deflate streams and a JPEG."""
    def openssl(*args, **kw):
        subprocess.run(["openssl"] + list(args), check=True,
                       capture_output=True, timeout=120, **kw)

    j = lambda n: os.path.join(workdir, n)
    out = {"x509": [], "ecdsa": [], "html": [], "http": [],
           "inflate": [], "jpeg": [], "cookie": [], "gif": [], "png": [],
           "svg": [], "webp": [],
           "brotli": [], "woff": [], "exif": [], "sched": [], "market": [],
           "pkgcat": [], "pkgtar": []}

    for tag, keyargs in [("rsa", ["-newkey", "rsa:2048"]),
                         ("p256", ["-newkey", "ec", "-pkeyopt",
                                   "ec_paramgen_curve:prime256v1"]),
                         ("p384", ["-newkey", "ec", "-pkeyopt",
                                   "ec_paramgen_curve:secp384r1", "-sha384"])]:
        openssl("req", "-x509", *keyargs, "-nodes", "-keyout", j(tag + ".key"),
                "-out", j(tag + ".pem"), "-days", "3650",
                "-subj", "/CN=threados.test",
                "-addext", "subjectAltName=DNS:threados.test,DNS:*.test")
        openssl("x509", "-in", j(tag + ".pem"), "-outform", "DER",
                "-out", j(tag + ".der"))
        out["x509"].append(open(j(tag + ".der"), "rb").read())

    with open(j("msg"), "wb") as f:
        f.write(b"ThreadOS")
    openssl("dgst", "-sha256", "-sign", j("p256.key"), "-out", j("p256.sig"),
            j("msg"))
    out["ecdsa"].append(open(j("p256.sig"), "rb").read())

    out["html"].append(
        b"<html><head><title>x</title><style>a{}</style></head><body>"
        b"<h1>A heading</h1><p>Text with the entity &amp; and a link "
        b'<a href="/onwards">tutaj</a>.</p><ul><li>raz</li><li>dwa</li></ul>'
        b"<script>var x=1;</script></body></html>")
    out["html"].append(b"<p>" + b"a word " * 500 + b"</p>")

    out["http"].append(
        b"HTTP/1.1 200 OK\r\nContent-Type: text/html\r\n"
        b"Transfer-Encoding: chunked\r\nLocation: /somewhere\r\n\r\n")

    # The picture decoders. A deflate stream at three levels, because
    # level zero writes stored blocks and the other two write both
    # kinds of tree; and the test harness's own JPEG, which came from
    # an outside encoder.
    body = b"ThreadOS: a picture that can be compressed. " * 40
    for level in (0, 6, 9):
        out["inflate"].append(zlib.compress(body, level))
    out["inflate"].append(zlib.compress(bytes(range(256)) * 8, 9))
    raw = zlib.compressobj(9, zlib.DEFLATED, -15)   # no zlib wrapper
    out["inflate"].append(raw.compress(body) + raw.flush())

    out["gif"] += [g for g, _ in gif_samples()]
    out["png"] += [p for p, _ in png_samples()]

    # The pictures the SVG test draws: every part of SVG it knows
    sys.path.insert(0, os.path.join(ROOT, "scripts", "tests"))
    from svgcases import CASES             # noqa: E402
    out["svg"] += [svg.encode() for _, _, _, svg in CASES]

    # WebP pictures libwebp wrote: lossy, lossless, alpha, an animation -
    # the small ones, so a case runs quickly
    import webpcases                       # noqa: E402
    if webpcases.available():
        out["webp"] += [data for _, data, _ in webpcases.cases()
                        if len(data) < 12000]

    # Brotli streams libbrotli wrote - text, a font, at several qualities
    # and windows - and fonts as WOFF and WOFF2 that fontTools wrote
    import brotliref                       # noqa: E402
    font = open(os.path.join(ROOT, "fonts", "mono.ttf"), "rb").read()
    if brotliref.install():
        text = open(os.path.join(ROOT, "README.md"), "rb").read()[:20000]
        for data, q, w in [(text, 11, 22), (text, 5, 16), (text, 1, 10), (font[:30000], 11, 18)]:
            out["brotli"].append(brotliref.compress(data, quality=q, lgwin=w))
    try:
        import io
        from fontTools.ttLib import TTFont, woff2
        f = TTFont(io.BytesIO(font))
        f.flavor = "woff"
        b = io.BytesIO()
        f.save(b)
        out["woff"].append(b.getvalue())
        if brotliref.available():
            for tables in ({"glyf", "loca"}, {"glyf", "loca", "hmtx"}):
                b = io.BytesIO()
                woff2.compress(io.BytesIO(font), b, transform_tables=tables)
                out["woff"].append(b.getvalue())
    except ImportError:
        pass
    for k in ("brotli", "woff"):
        if not out[k]:
            del out[k]

    # Set-Cookie headers as sites send them, a line each
    out["cookie"].append(
        b"session=abc123; Path=/; HttpOnly\n"
        b"id=7; Domain=.example.com; Max-Age=3600; Secure\n"
        b"theme=dark; Path=/a; Expires=Wed, 21 Oct 2037 07:28:00 GMT\n"
        b"old=1; Expires=Thu, 01 Jan 1970 00:00:00 GMT\n"
        b"evil=1; Domain=other.org\n"
        b"session=; Path=/; Max-Age=0\n")
    out["cookie"].append(b"a=" + b"x" * 500 + b"; Path=/" + b"p" * 200)

    sys.path.insert(0, os.path.join(ROOT, "scripts"))
    from ptest import JPEG_IMAGE           # noqa: E402 - it lives there
    out["jpeg"].append(JPEG_IMAGE)
    out["exif"] += [e for e, _, _ in exif_samples()]
    # a schedule, its first eight bytes the minute its times count from,
    # and a record of when its tasks ran
    out["sched"] += [
        b"\x00\x00\x00\x00\x03\xc5\x4a\x18\n# tasks\n"
        b"daily 02:00 gmend --copy\nweekly sat 09:00 gpaint\n"
        b"hourly :45 gmon\ndayly 3:00 x\n",
        b"1a2b3c4d 63309240\n0badf00d 1\nzz 5\n",
        b"weekly sun 23:59 " + b"x" * 94 + b"\n\tdaily\t00:00\tgclock  \r\n"]
    # Market's catalogues: made as market_reads makes them
    rng = random.Random(7)
    out["market"] += [market_text(rng) for _ in range(6)]
    # pkg's catalogues and archives, made as pkgcat_reads and
    # pkgtar_reads make them
    out["pkgcat"] += [pkgcat_text(rng) for _ in range(6)]
    out["pkgtar"] += [pkgtar_case(rng)[0] for _ in range(6)]
    return out


def exif_samples():
    """Pictures with an Exif date, as (file, what Pillow reads as their
    date or None, and as the way up a JPEG is): a JPEG, a PNG and a WebP,
    each in both byte orders, with the date where cameras put it, only
    where an editor puts it, both (the camera's wins), a camera with no
    clock set (the next tag then), and none at all; and turned each of
    the eight ways, and one that does not exist"""
    from PIL import Image
    import io
    sys.path.insert(0, os.path.join(ROOT, "scripts"))
    from ptest import exif_tiff             # noqa: E402

    kinds = [({}, {0x9003: "2030:06:11 15:04:05"}),
             ({0x0132: "2029:12:24 08:00:59"}, {}),
             ({0x0132: "2001:02:03 04:05:06"}, {0x9003: "2030:01:31 23:59:58"}),
             ({}, {0x9003: "0000:00:00 00:00:00", 0x9004: "2028:07:04 12:00:00"}),
             ({0x010F: "Maker", 0x0110: "Model 7"}, {0x9003: "    :  :     :  :  "}),
             (None, None)]
    kinds += [({0x010F: "Maker", 0x0112: way}, {0x9003: "2030:06:11 15:04:05"})
              for way in range(1, 10)]
    out = []
    im = Image.new("RGB", (24, 16), (40, 90, 200))
    for big in (False, True):
        for ifd0, sub in kinds:
            tiff = exif_tiff(big, ifd0, sub) if ifd0 is not None else None
            for fmt, prefix in (("JPEG", b"Exif\0\0"), ("PNG", b""),
                                ("WEBP", b"Exif\0\0")):
                buf = io.BytesIO()
                if tiff:
                    im.save(buf, fmt, exif=prefix + tiff)
                else:
                    im.save(buf, fmt)
                data = buf.getvalue()
                read = Image.open(io.BytesIO(data)).getexif()
                want = None
                for v in (read.get_ifd(0x8769).get(0x9003),
                          read.get_ifd(0x8769).get(0x9004), read.get(0x0132)):
                    if want is None and exif_date_valid(v):
                        want = v
                way = read.get(0x0112, 1) if fmt == "JPEG" else 1
                out.append((data, want, way if way in range(1, 9) else 1))
    return out


def exif_date_valid(v):
    """What user/uexif.h takes for a date: the shape, and numbers a clock
    can show"""
    import re
    m = re.fullmatch(r"(\d{4}):(\d\d):(\d\d) (\d\d):(\d\d):(\d\d)", v or "")
    if not m:
        return False
    y, mo, d, h, mi, s = (int(x) for x in m.groups())
    return y >= 1 and 1 <= mo <= 12 and 1 <= d <= 31 and h <= 23 and \
        mi <= 59 and s <= 60


def exif_whens(binary):
    """The Gallery's Exif dates against Pillow's reading of the same
    files: the ones that came out different"""
    wrong = []
    for i, (data, want, way) in enumerate(exif_samples()):
        path = os.path.join(os.path.dirname(binary), "sample.exif")
        with open(path, "wb") as f:
            f.write(data)
        run = subprocess.run([binary, "exifwhen", path], capture_output=True,
                             text=True, timeout=30)
        got = run.stdout.split("\n")[:2]
        if got != [want or "none", str(way)]:
            wrong.append("sample %d: got %s, want %s, %d" % (i, got, want, way))
    return wrong


def sched_whens(binary, rng):
    """The schedule's times against Python's datetime: random tasks and a
    random minute, each task's line as the file keeps it, its number
    (FNV-1a of that line), when it was last due and when it is next.
    Returns what came out different."""
    import datetime
    epoch = datetime.datetime(1970, 1, 1)
    wdays = ["mon", "tue", "wed", "thu", "fri", "sat", "sun"]
    wrong = []
    for round_ in range(20):
        now = epoch + datetime.timedelta(
            minutes=rng.randrange(0, 100 * 366 * 1440))
        lines, want, bad = [], [], 0
        for _ in range(SCHED_ROUND):
            kind = rng.choice(["hourly", "daily", "weekly", "bad"])
            h, m = rng.randrange(24), rng.randrange(60)
            cmd = rng.choice(["gclock", "gmend --copy", "gcalc -x y"])
            if kind == "hourly":
                line = "hourly :%02d %s" % (m, cmd)
                prev = now.replace(minute=m, second=0)
                if prev > now:
                    prev -= datetime.timedelta(hours=1)
                step = datetime.timedelta(hours=1)
            elif kind == "daily":
                line = "daily %02d:%02d %s" % (h, m, cmd)
                prev = now.replace(hour=h, minute=m, second=0)
                if prev > now:
                    prev -= datetime.timedelta(days=1)
                step = datetime.timedelta(days=1)
            elif kind == "weekly":
                d = rng.randrange(7)
                line = "weekly %s %02d:%02d %s" % (wdays[d], h, m, cmd)
                prev = now.replace(hour=h, minute=m, second=0)
                while prev > now or prev.weekday() != d:
                    prev -= datetime.timedelta(days=1)
                step = datetime.timedelta(days=7)
            else:
                lines.append(rng.choice(["daily 24:00 x", "weekly xyz 01:00 x",
                                         "hourly 5 x", "daily 01:00",
                                         "nightly 01:00 x", "daily 1:00 x"]))
                bad += 1
                continue
            # the file may space a line out; the canonical form may not
            spaced = line.replace(" ", rng.choice([" ", "  ", "\t"]), 1)
            lines.append(spaced)
            h32 = 2166136261
            for b in line.encode():
                h32 = ((h32 ^ b) * 16777619) & 0xFFFFFFFF
            mins = lambda t: int((t - epoch).total_seconds()) // 60
            want.append("%s\t%08x\t%d\t%d" % (line, h32, mins(prev),
                                                mins(prev + step)))
        path = os.path.join(os.path.dirname(binary), "sched.txt")
        with open(path, "w") as f:
            f.write("%d\n" % (int((now - epoch).total_seconds()) // 60))
            f.write("\n".join(lines) + "\n")
        run = subprocess.run([binary, "schedwhen", path], capture_output=True,
                             text=True, timeout=30)
        got = run.stdout.splitlines()
        want.append("bad %d" % bad)
        for g, w in zip(got, want):
            if g != w:
                wrong.append("round %d: got %r, want %r" % (round_, g, w))
        if len(got) != len(want):
            wrong.append("round %d: %d lines, want %d" % (round_, len(got),
                                                          len(want)))
    return wrong


SCHED_ROUND = 30


# --- Market's catalogue (user/umarket.h), read here as the format says

MK_SIZES = {"id": 16, "name": 32, "name.pl": 32, "label": 16, "glyph": 8,
            "what": 96, "what.pl": 96, "summary": 128, "by": 32,
            "works": 64, "about": 640, "new": 112, "note": 48,
            "licence": 40, "built": 24, "libraries": 128, "source": 160,
            "file": 48}
MK_TEXT = ("name", "name.pl", "label", "glyph", "what", "what.pl", "summary",
           "by", "works", "about", "licence", "built", "libraries", "source")
MK_SECTIONS = ["other", "games", "work", "pictures", "developers"]
MK_USES = ["files", "network", "camera", "microphone", "location"]


def mk_cut(v, cap):
    """A value as a field of 'cap' bytes holds it: cut where it fits but
    not inside a character, control characters as spaces"""
    n = len(v)
    if n > cap - 1:
        n = cap - 1
        while n > 0 and (v[n] & 0xC0) == 0x80:
            n -= 1
    return bytes(0x20 if c < 0x20 else c for c in v[:n])


def mk_hex(v, n):
    if len(v) != 2 * n or any(c not in b"0123456789abcdefABCDEF" for c in v):
        return None
    return bytes.fromhex(v.decode())


def mk_number(v):
    return int(v) if 1 <= len(v) <= 9 and all(48 <= c <= 57 for c in v) \
        else None


def mk_id_ok(v):
    return 1 <= len(v) <= 15 and all(c in b"abcdefghijklmnopqrstuvwxyz"
                                     b"0123456789-" for c in v)


def mk_file_ok(v):
    ok = b"abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789-_."
    return 6 <= len(v) <= 47 and v[:1] != b"." and \
        all(c in ok for c in v) and v.endswith(b".tapp")


def py_market(t):
    """What the catalogue says, as user/umarket.h is to read it, in the
    lines tests/fuzz/harness.c's marketdump prints - or None"""
    head = b"ThreadOS market 1\n"
    if len(t) > 96 * 1024 or not t.startswith(head):
        return None
    apps, featured, signed, sig, cur = [], b"", 0, None, None

    def whole(a):
        return a["id"] and a["name"] and a["version"] and a["has_file"]

    at = len(head)
    while at < len(t):
        start = at
        end = t.find(b"\n", at)
        end = len(t) if end < 0 else end
        at = end + 1 if end < len(t) else end
        e = end - 1 if end > start and t[end - 1] == 13 else end
        line = t[start:e]
        sp = line.find(b" ")
        k, v = (line, b"") if sp < 0 else (line[:sp], line[sp + 1:])
        if k == b"signature":
            if any(c not in b"\n\r " for c in t[at:]):
                return None
            sig = mk_hex(v, 64)
            if sig is None:
                return None
            signed = start
            break
        if k == b"featured":
            if mk_id_ok(v):
                featured = mk_cut(v, 16)
            continue
        if k == b"app":
            if cur is not None and not whole(cur):
                apps.pop()
            cur = None
            if not mk_id_ok(v) or len(apps) >= 48 or \
                    any(a["id"] == v for a in apps):
                continue
            cur = {"id": v, "version": 0, "section": 0, "dye": 0x3F5EE8,
                   "news": [], "uses": {}, "has_file": False,
                   "file": b"", "size": 0, "sha": bytes(32)}
            for f in MK_TEXT:
                cur[f] = b""
            apps.append(cur)
            continue
        if cur is None or not k:
            continue
        key = k.decode("latin-1")
        if key in MK_TEXT:
            cur[key] = mk_cut(v, MK_SIZES[key])
        elif key == "version":
            cur["version"] = mk_number(v) or 0
        elif key == "section":
            name = v.decode("latin-1")
            cur["section"] = MK_SECTIONS.index(name) \
                if name in MK_SECTIONS[1:] else 0
        elif key == "dye":
            rgb = mk_hex(v, 3)
            if rgb is not None:
                cur["dye"] = int.from_bytes(rgb, "big")
        elif key == "new":
            if len(cur["news"]) < 4:
                cur["news"].append(mk_cut(v, MK_SIZES["new"]))
        elif key == "uses":
            sp = v.find(b" ")
            word, note = (v, b"") if sp < 0 else (v[:sp], v[sp + 1:])
            name = word.decode("latin-1")
            if name in MK_USES:
                cur["uses"][name] = mk_cut(note, MK_SIZES["note"])
        elif key == "file":
            cur["has_file"] = False
            parts = v.split(b" ", 2)
            if len(parts) < 3 or not mk_file_ok(parts[0]):
                continue
            size = mk_number(parts[1])
            sha = mk_hex(parts[2], 32)
            if not size or sha is None:
                continue
            cur.update(file=mk_cut(parts[0], 48), size=size, sha=sha,
                       has_file=True)
    if cur is not None and not whole(cur):
        apps.pop()
    out = [b"featured " + featured,
           b"signed %d %d" % (signed, sig is not None)]
    if sig is not None:
        out.append(b"sig " + sig.hex().encode())
    for a in apps:
        glyph = a["glyph"]
        if not glyph:
            n = 1
            while n < 4 and n < len(a["name"]) and \
                    (a["name"][n] & 0xC0) == 0x80:
                n += 1
            glyph = mk_cut(a["name"][:n], 8)
        out += [b"app " + a["id"], b"name " + a["name"],
                b"name.pl " + a["name.pl"], b"version %d" % a["version"],
                b"label " + a["label"],
                b"section " + MK_SECTIONS[a["section"]].encode(),
                b"dye %06x" % a["dye"], b"glyph " + glyph,
                b"what " + a["what"], b"what.pl " + a["what.pl"],
                b"summary " + a["summary"], b"by " + a["by"],
                b"works " + a["works"], b"about " + a["about"]]
        out += [b"new " + n for n in a["news"]]
        out += [b"uses %s %s" % (u.encode(), a["uses"][u])
                for u in MK_USES if u in a["uses"]]
        out += [b"licence " + a["licence"], b"built " + a["built"],
                b"libraries " + a["libraries"], b"source " + a["source"],
                b"file %s %d %s" % (a["file"], a["size"],
                                    a["sha"].hex().encode())]
    return b"\n".join(out) + b"\n"


def market_text(rng):
    """A catalogue as a server might send one: mostly right, with the
    things the format has to stand - values too long for their fields
    (cut through a two-byte letter), fields it does not know, apps not
    whole, the same app twice, names that are not names, a file line
    not as it should be, Windows' line ends, and a signature that is
    there, damaged, missing or followed by more"""
    words = ["thread", "knot", "warp", "weft", "\u017c\u00f3\u0142w",
             "loom", "shuttle", "x" * 30, "\u0105" * 20, "a\tb", "spool"]

    def text(n):
        return " ".join(rng.choice(words) for _ in range(n))

    lines = ["ThreadOS market 1"]
    if rng.random() < 0.7:
        lines.append("featured " + rng.choice(["app0", "app1", "Bad", "x" * 16]))
    for i in range(rng.randrange(0, 14)):
        aid = rng.choice(["app%d" % i] * 6 + ["app0", "UP", "a/b", "x" * 16,
                                              "", "ok-%d" % i])
        lines += ["", "app " + aid]
        fields = [("name", text(rng.randrange(1, 6))),
                  ("name.pl", text(2)), ("label", "1.%d" % i),
                  ("version", rng.choice([str(i + 1)] * 6 +
                                         ["0", "12a", "1" * 10, "",
                                          str(rng.randrange(1, 99999))])),
                  ("section", rng.choice(MK_SECTIONS + ["toys", ""])),
                  ("dye", rng.choice(["6A4FD6", "zzzzzz", "12345", "abcdef"])),
                  ("what", text(rng.randrange(1, 12))), ("what.pl", text(3)),
                  ("summary", text(rng.randrange(1, 20))), ("by", text(1)),
                  ("works", text(4)), ("about", text(rng.randrange(1, 120))),
                  ("licence", rng.choice(["MIT", "BSD-3-Clause", text(8)])),
                  ("built", "7c1e04a"), ("libraries", text(5)),
                  ("source", "https://example.org/" + "s" * rng.randrange(200)),
                  ("colour", "unknown field")]
        if rng.random() < 0.5:
            fields.append(("glyph", rng.choice(["S", "\u017b", "$", "", "LONGGLYPH"])))
        for _ in range(rng.randrange(0, 6)):
            fields.append(("new", text(rng.randrange(1, 30))))
        for _ in range(rng.randrange(0, 4)):
            fields.append(("uses", rng.choice(MK_USES + ["teleport"]) +
                           rng.choice(["", " " + text(rng.randrange(1, 10))])))
        sha = "%064x" % rng.getrandbits(256)
        fields.append(("file", rng.choice([
            "app%d.tapp %d %s" % (i, rng.randrange(1, 1 << 24), sha)] * 6 + [
            "app%d.tapp 0 %s" % (i, sha), "../x.tapp 5 %s" % sha,
            "app.zip 5 %s" % sha, "app%d.tapp 5 %s" % (i, sha[:-2]),
            "app%d.tapp 5" % i, "app%d.tapp %d %s" % (i, 7, sha.upper())])))
        rng.shuffle(fields)
        if rng.random() < 0.15:
            fields = fields[:rng.randrange(len(fields))]
        lines += ["%s %s" % kv for kv in fields]
    body = "\n".join(lines) + "\n\n"
    if rng.random() < 0.3:      # past the first line, which is exact
        body = lines[0] + "\n" + body[len(lines[0]) + 1:].replace("\n",
                                                                   "\r\n")
    sig = "%0128x" % rng.getrandbits(512)
    tail = rng.choice(["signature %s\n" % sig, "signature %s\n\n \n" % sig,
                       "signature %s\nmore\n" % sig, "signature %s\n" % sig[:-1],
                       ""])
    return (body + tail).encode()


def market_reads(binary, rng):
    """Catalogues read by user/umarket.h against the reading above:
    returns the ones that came out different"""
    wrong = []
    path = os.path.join(os.path.dirname(binary), "market.txt")
    for round_ in range(MARKET_ROUNDS):
        t = market_text(rng)
        with open(path, "wb") as f:
            f.write(t)
        run = subprocess.run([binary, "marketdump", path], capture_output=True,
                             timeout=30)
        want = py_market(t)
        want = b"not a catalogue\n" if want is None else want
        if run.stdout != want:
            got, exp = run.stdout.split(b"\n"), want.split(b"\n")
            at = next((i for i, (g, w) in enumerate(zip(got, exp)) if g != w),
                      min(len(got), len(exp)))
            wrong.append("round %d, line %d: got %r, want %r"
                         % (round_, at, got[at] if at < len(got) else None,
                            exp[at] if at < len(exp) else None))
    return wrong


MARKET_ROUNDS = 300


# --- pkg's catalogue (user/upkg.h), read here as the format says

PK_SIZES = {"label": 24, "arch": 16, "summary": 128, "about": 512,
            "licence": 48, "source": 160, "file": 64}


def pk_number(v):
    return int(v) if 1 <= len(v) <= 19 and all(48 <= c <= 57 for c in v) \
        else None


def pk_id_ok(v):
    return 1 <= len(v) <= 31 and all(
        c in b"abcdefghijklmnopqrstuvwxyz0123456789" or
        (i and c in b"-+.") for i, c in enumerate(v))


def pk_file_ok(v):
    ok = b"abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789-_.+"
    return 6 <= len(v) <= 63 and v[:1] != b"." and \
        all(c in ok for c in v) and v.endswith(b".tpkg")


def py_pkgcat(t):
    """What the catalogue says, as user/upkg.h is to read it, in the lines
    tests/fuzz/harness.c's pkgcatdump prints - or None"""
    head = b"ThreadOS packages 1\n"
    if len(t) > 64 * 1024 or not t.startswith(head):
        return None
    pkgs, signed, sig, cur = [], 0, None, None

    def whole(p):
        return p["id"] and p["version"] and p["arch"] and p["has_file"]

    at = len(head)
    while at < len(t):
        start = at
        end = t.find(b"\n", at)
        end = len(t) if end < 0 else end
        at = end + 1 if end < len(t) else end
        e = end - 1 if end > start and t[end - 1] == 13 else end
        line = t[start:e]
        sp = line.find(b" ")
        k, v = (line, b"") if sp < 0 else (line[:sp], line[sp + 1:])
        if k == b"signature":
            if any(c not in b"\n\r " for c in t[at:]):
                return None
            sig = mk_hex(v, 64)
            if sig is None:
                return None
            signed = start
            break
        if k == b"package":
            if cur is not None and not whole(cur):
                pkgs.pop()
            cur = None
            if not pk_id_ok(v) or len(pkgs) >= 64 or \
                    any(p["id"] == v for p in pkgs):
                continue
            cur = {"id": v, "version": 0, "size": 0, "depends": [],
                   "has_file": False, "file": b"", "fsize": 0,
                   "sha": bytes(32)}
            for f in PK_SIZES:
                cur.setdefault(f, b"")
            pkgs.append(cur)
            continue
        if cur is None:
            continue
        key = k.decode("latin-1")
        if key in PK_SIZES and key != "file":
            cur[key] = mk_cut(v, PK_SIZES[key])
        elif key == "version":
            n = pk_number(v)
            cur["version"] = n if n is not None and n <= 0xFFFFFFFF else 0
        elif key == "size":
            cur["size"] = pk_number(v) or 0
        elif key == "depends":
            cur["depends"] = [w for w in v.split(b" ") if pk_id_ok(w)][:8]
        elif key == "file":
            cur["has_file"] = False
            parts = v.split(b" ", 2)
            if len(parts) < 3 or not pk_file_ok(parts[0]):
                continue
            size = pk_number(parts[1])
            sha = mk_hex(parts[2], 32)
            if not size or size > 0xFFFFFFFF or sha is None:
                continue
            cur.update(file=parts[0], fsize=size, sha=sha, has_file=True)
    if cur is not None and not whole(cur):
        pkgs.pop()
    out = [b"signed %d %d" % (signed, sig is not None)]
    if sig is not None:
        out.append(b"sig " + sig.hex().encode())
    for p in pkgs:
        out += [b"package " + p["id"], b"version %d" % p["version"],
                b"label " + p["label"], b"arch " + p["arch"],
                b"summary " + p["summary"], b"about " + p["about"],
                b"licence " + p["licence"], b"source " + p["source"],
                b"size %d" % p["size"],
                b"depends" + b"".join(b" " + d for d in p["depends"]),
                b"file %s %d %s" % (p["file"], p["fsize"],
                                    p["sha"].hex().encode())]
    return b"\n".join(out) + b"\n"


def pkgcat_text(rng):
    """A catalogue as a server might send one: mostly what mkpkg.py
    writes, with what the format has to stand - values too long for
    their fields, names that are not names, packages not whole or twice,
    numbers past what they may be, a file line not as it should be,
    more dependencies than are kept, Windows' line ends, and a signature
    that is there, damaged, missing or followed by more"""
    words = ["python", "zlib", "\u017c\u00f3\u0142w", "lib", "x" * 40,
             "\u0105" * 30, "a\tb", "spool", "3.15"]

    def text(n):
        return " ".join(rng.choice(words) for _ in range(n))

    lines = ["ThreadOS packages 1"]
    for i in range(rng.randrange(0, 14)):
        pid = rng.choice(["pkg%d" % i] * 6 + ["pkg0", "Py", "a/b", "x" * 32,
                                              "", "-x", "lib%d+.x" % i])
        lines += ["", "package " + pid]
        sha = "%064x" % rng.getrandbits(256)
        fields = [("version", rng.choice([str(i + 1)] * 6 + [
                      "0", "1x", "4294967296", "4294967295", "1" * 20, ""])),
                  ("label", rng.choice(["3.15.3", text(6)])),
                  ("arch", rng.choice(["x86_64", "aarch64", "all",
                                       "x" * 20, ""])),
                  ("summary", text(rng.randrange(1, 30))),
                  ("about", text(rng.randrange(1, 150))),
                  ("licence", rng.choice(["PSF-2.0", text(12)])),
                  ("source", "https://example.org/" +
                   "s" * rng.randrange(200)),
                  ("size", rng.choice(["44040192", "0", "9" * 19, "9" * 20,
                                       "12a"])),
                  ("depends", " ".join(rng.choice(
                      ["zlib", "pkg0", "Bad", "a/b", "x" * 32, "", "ok+1"])
                      for _ in range(rng.randrange(0, 20)))),
                  ("file", rng.choice([
                      "pkg%d-1-x86_64.tpkg %d %s" % (
                          i, rng.randrange(1, 1 << 30), sha)] * 6 + [
                      "pkg%d.tpkg 0 %s" % (i, sha), "../x.tpkg 5 %s" % sha,
                      "p.tapp 5 %s" % sha, "pkg%d.tpkg 5 %s" % (i, sha[:-2]),
                      "pkg%d.tpkg 4294967296 %s" % (i, sha),
                      "pkg%d.tpkg 5" % i, "pkg%d.tpkg  5 %s" % (i, sha),
                      "pkg%d.tpkg 7 %s" % (i, sha.upper())])),
                  ("colour", "unknown field")]
        rng.shuffle(fields)
        if rng.random() < 0.15:
            fields = fields[:rng.randrange(len(fields))]
        lines += ["%s %s" % kv for kv in fields]
    body = "\n".join(lines) + "\n\n"
    if rng.random() < 0.3:
        body = lines[0] + "\n" + body[len(lines[0]) + 1:].replace("\n",
                                                                   "\r\n")
    sig = "%0128x" % rng.getrandbits(512)
    tail = rng.choice(["signature %s\n" % sig, "signature %s\n\n \n" % sig,
                       "signature %s\nmore\n" % sig,
                       "signature %s\n" % sig[:-1], ""])
    return (body + tail).encode()


def pkgcat_reads(binary, rng):
    """Catalogues read by user/upkg.h against the reading above, and the
    one mkpkg.py writes against what it was given: returns the ones that
    came out different"""
    wrong = []
    path = os.path.join(os.path.dirname(binary), "packages.txt")

    def compare(t, want, what):
        with open(path, "wb") as f:
            f.write(t)
        run = subprocess.run([binary, "pkgcatdump", path],
                             capture_output=True, timeout=30)
        if run.stdout != want:
            got, exp = run.stdout.split(b"\n"), want.split(b"\n")
            at = next((i for i, (g, w) in enumerate(zip(got, exp)) if g != w),
                      min(len(got), len(exp)))
            wrong.append("%s, line %d: got %r, want %r"
                         % (what, at, got[at] if at < len(got) else None,
                            exp[at] if at < len(exp) else None))

    for round_ in range(MARKET_ROUNDS):
        t = pkgcat_text(rng)
        want = py_pkgcat(t)
        compare(t, b"not a catalogue\n" if want is None else want,
                "round %d" % round_)

    # mkpkg.py's own catalogue, its signature replaced by one of known
    # bytes: every field must come back as it was given
    sys.path.insert(0, os.path.join(ROOT, "scripts"))
    import mkpkg
    p = {"id": "python", "version": 3, "label": "3.15.3", "arch": "x86_64",
         "summary": "The Python programming language",
         "about": "CPython: the interpreter and its standard library",
         "licence": "PSF-2.0", "source": "https://www.python.org/",
         "depends": ["zlib", "openssl"]}
    data = bytes(range(256)) * 3
    body = mkpkg.catalogue([(p, "python-3.15.3-3-x86_64.tpkg", data, 4096)])
    sig = bytes(range(64))
    want = (b"signed %d 1\nsig %s\npackage python\nversion 3\n"
            b"label 3.15.3\narch x86_64\n"
            b"summary The Python programming language\n"
            b"about CPython: the interpreter and its standard library\n"
            b"licence PSF-2.0\nsource https://www.python.org/\nsize 4096\n"
            b"depends zlib openssl\nfile python-3.15.3-3-x86_64.tpkg 768 %s\n"
            % (len(body), sig.hex().encode(),
               hashlib.sha256(data).hexdigest().encode()))
    compare(body + b"signature " + sig.hex().encode() + b"\n", want,
            "mkpkg.py's catalogue")
    return wrong


# --- pkg's archives (user/upkg.h) against Python's tarfile

def pk_part_ok(s):
    return s not in ("", ".", "..") and \
        not any(ord(c) < 0x20 or c in "\x7f/\\" for c in s)


def pk_path_ok(p):
    b = p.encode("utf-8", "surrogateescape")
    return len(b) <= 255 and (p == "usr" or p.startswith("usr/")) and \
        all(pk_part_ok(c) for c in p.split("/"))


def pk_target_ok(path, t):
    """user/upkg.h's: ways up, no further than usr/, then names"""
    parts = t.split("/")
    ups = 0
    while ups < len(parts) - 1 and parts[ups] == "..":
        ups += 1
    return ups <= path.count("/") - 1 and \
        all(pk_part_ok(c) for c in parts[ups:])


def fnv(data):
    h = 0xcbf29ce484222325
    for c in data:
        h = ((h ^ c) * 0x100000001b3) & 0xFFFFFFFFFFFFFFFF
    return h


def pkgtar_case(rng):
    """An archive as mkpkg.py or another tar might write one, and what pkg
    is to make of it, read by Python's tarfile: (bytes, the lines
    tests/fuzz/harness.c's pkgtardump is to print).

    The entries are mostly what a package holds; among them, what pkg
    must refuse - a path outside usr/ or with a way up, a link that
    points elsewhere, a hard link, a device, a GNU long name or a pax
    record - and the archive may be cut short or a header's checksum
    broken"""
    import io
    import tarfile
    names = ["usr", "usr/bin", "usr/bin/python3.15", "usr/lib/python3.15/os.py",
             "./usr/lib/x.py", "usr/share/doc/" + "d" * 90 + "/" + "f" * 60,
             "usr/" + "/".join(["p" * 30] * 7), "usr/\u017c\u00f3\u0142w.txt",
             "usr/bin/.hidden", "usr/lib/" + "n" * 99,
             "etc/passwd", "/usr/bin/x", "usr/../etc/shadow", "usr/a/./b",
             "usr//b", "usr/a\\b", "usr/a\x1bb", "usrx/a"]
    links = ["python3.15", "\u017c", "../x", "a/b", "../../lib/x", ".", "..",
             "/etc", "../", "a/../b", "a//b", "../../../../../../../../x",
             "./x"]
    kinds = [tarfile.REGTYPE] * 5 + [tarfile.DIRTYPE] * 2 + \
        [tarfile.SYMTYPE] * 2 + [tarfile.LNKTYPE, tarfile.FIFOTYPE,
                                 tarfile.CHRTYPE, tarfile.CONTTYPE]
    fmt = rng.choice([tarfile.USTAR_FORMAT] * 6 + [tarfile.GNU_FORMAT,
                                                   tarfile.PAX_FORMAT])
    # half of them as a package should be, so that the reading of whole
    # archives is held against tarfile as often as the refusals are
    if rng.random() < 0.5:
        names, links, kinds = names[:10], links[:3], kinds[:9]
        fmt = tarfile.USTAR_FORMAT
    buf = io.BytesIO()
    with tarfile.open(fileobj=buf, mode="w", format=fmt) as t:
        for i in range(rng.randrange(1, 12)):
            name = rng.choice(names)
            kind = rng.choice(kinds)
            ti = tarfile.TarInfo(name)
            ti.type = kind
            ti.mode = rng.choice([0o644, 0o755, 0o4755, 0o777, 0o600])
            ti.mtime = rng.choice([0, 1700000000])
            data = None
            if kind in (tarfile.REGTYPE, tarfile.CONTTYPE):
                data = bytes(rng.randrange(256)
                             for _ in range(rng.choice([0, 1, 511, 512, 513,
                                                        rng.randrange(3000)])))
                ti.size = len(data)
            elif kind in (tarfile.SYMTYPE, tarfile.LNKTYPE):
                ti.linkname = rng.choice(links)
            try:
                t.addfile(ti, io.BytesIO(data) if data is not None else None)
            except ValueError:
                pass            # a name ustar cannot hold: left out
    raw = buf.getvalue()

    # what pkg is to make of the archive, from tarfile's reading of it
    members = list(tarfile.open(fileobj=io.BytesIO(raw), mode="r:"))
    with tarfile.open(fileobj=io.BytesIO(raw), mode="r:") as t:
        datas = [t.extractfile(m).read() if m.isreg() else b""
                 for m in t.getmembers()]
    damage = rng.choice(["none"] * 5 + ["cut", "checksum", "noend"])
    if damage == "checksum" and members:
        k = rng.randrange(len(members))
        off = members[k].offset + 148
        raw = raw[:off] + (b"1" if raw[off:off + 1] != b"1" else b"2") + \
            raw[off + 1:]
        members = members[:k + 1]
    ends = [m.offset_data + (-(-m.size // 512) * 512 if m.isreg() else 0)
            for m in members]
    if damage == "noend" and members:
        raw = raw[:ends[-1]]
    cut = rng.randrange(len(raw) + 1) if damage == "cut" else len(raw)
    raw = raw[:cut]

    lines = []
    for i, m in enumerate(members):
        if cut == m.offset:
            return raw, b"\n".join(lines + [b"end"]) + b"\n"
        if damage == "checksum" and i == len(members) - 1:
            break
        if raw[m.offset + 156:m.offset + 157] not in (b"0", b"\0", b"5",
                                                        b"2"):
            break       # a hard link, a device, a long name, a pax record
        path = m.name
        while path.startswith("./"):
            path = path[2:]
        if not pk_path_ok(path):
            break
        if m.issym() and not pk_target_ok(path, m.linkname):
            break
        if cut < ends[i]:
            break
        kind = "file" if m.isreg() else "dir" if m.isdir() else "link"
        line = "%s %03o %d %d %016x %s" % (kind, m.mode & 0o777, m.size if
                                           m.isreg() else 0, m.mtime,
                                           fnv(datas[i]), path)
        if m.issym():
            line += " -> " + m.linkname
        lines.append(line.encode("utf-8", "surrogateescape"))
    else:
        rest = raw[ends[-1] if members else 0:]
        if not rest or (len(rest) >= 512 and not any(rest[:512])):
            return raw, b"\n".join(lines + [b"end"]) + b"\n"
    return raw, b"\n".join(lines + [b"refused"]) + b"\n"


def pkgtar_reads(binary, rng):
    """Archives read by user/upkg.h against Python's tarfile: returns the
    ones that came out different"""
    wrong = []
    path = os.path.join(os.path.dirname(binary), "pkg.tar")
    for round_ in range(MARKET_ROUNDS):
        raw, want = pkgtar_case(rng)
        with open(path, "wb") as f:
            f.write(raw)
        run = subprocess.run([binary, "pkgtardump", path],
                             capture_output=True, timeout=30)
        if run.stdout != want:
            keep = os.path.join(ROOT, "fuzz-pkgtar-%03d.tar" % round_)
            with open(keep, "wb") as f:
                f.write(raw)
            wrong.append("round %d (%s): got %r, want %r"
                         % (round_, keep, run.stdout[-300:], want[-300:]))
    return wrong


def gif_samples():
    """GIFs written by Pillow, with what Pillow reads back from each:
    plain and interlaced, a palette of 256 and of 4, one with a
    transparent colour - as (file, (w, h, rgba bytes))"""
    from PIL import Image
    import io
    out = []
    pics = []
    grad = Image.new("RGB", (37, 23))
    grad.putdata([(x * 7 % 256, y * 11 % 256, (x * y) % 256)
                  for y in range(23) for x in range(37)])
    pics.append((grad.quantize(256), {"interlace": False}))
    pics.append((grad.quantize(256), {"interlace": True}))
    small = Image.new("P", (16, 9))
    small.putpalette([255, 0, 0, 0, 255, 0, 0, 0, 255, 255, 255, 0])
    small.putdata([(x // 4 + y // 3) % 4 for y in range(9) for x in range(16)])
    pics.append((small, {"transparency": 2, "interlace": False}))
    for pic, kw in pics:
        f = io.BytesIO()
        pic.save(f, "GIF", **kw)
        data = f.getvalue()
        back = Image.open(io.BytesIO(data)).convert("RGBA")
        if "transparency" in kw:
            # (what is transparent may hold any colour; only alpha says)
            back.putdata([p if p[3] else (0, 0, 0, 0) for p in back.getdata()])
        out.append((data, (back.width, back.height, back.tobytes())))
    return out


def gif_pixels(binary):
    """Our GIF decoder against Pillow's, picture by picture: the files that
    came out different"""
    wrong = []
    for data, (w, h, rgba) in gif_samples():
        path = os.path.join(os.path.dirname(binary), "sample.gif")
        with open(path, "wb") as f:
            f.write(data)
        run = subprocess.run([binary, "gifpixels", path], capture_output=True,
                             text=True, timeout=30)
        lines = run.stdout.split()
        if len(lines) < 3 or lines[:2] != [str(w), str(h)] or \
                bytes.fromhex(lines[2]) != rgba:
            wrong.append("%dx%d: %s" % (w, h, " ".join(lines[:2])))
    return wrong


def png_samples():
    """PNGs written by Pillow, with what Pillow reads back from each: all
    five colour kinds - grey, grey with alpha, RGB, RGBA, a palette with
    a transparent entry - in pictures whose rows need every filter, as
    (file, (w, h, rgba bytes))"""
    from PIL import Image
    import io
    out = []
    w, h = 37, 23
    base = Image.new("RGBA", (w, h))
    base.putdata([((x * 7) & 255, (y * 11) & 255, (x * y) & 255,
                   (x * 13 + y * 5) & 255) for y in range(h) for x in range(w)])
    pics = []
    for mode in ("L", "LA", "RGB", "RGBA"):
        pics.append((base.convert(mode), {}))
    # palettes of 2, 4, 16 and 256 colours: Pillow writes them at 1, 2,
    # 4 and 8 bits a pixel; and grey at one bit
    for colours in (2, 4, 16, 256):
        pal = base.convert("RGB").quantize(colors=colours)
        pal.info["transparency"] = 1
        pics.append((pal, {"bits": max(1, (colours - 1).bit_length())}))
    pics.append((base.convert("1"), {}))
    for pic, extra in pics:
        b = io.BytesIO()
        pic.save(b, "PNG", optimize=False, **extra)
        data = b.getvalue()
        back = Image.open(io.BytesIO(data)).convert("RGBA")
        out.append((data, (w, h, back.tobytes())))
    # Sixteen bits a channel, RGBA, made here: Pillow reads such files
    # by clipping rather than scaling, so what is wanted is known from
    # the making instead - the top byte of every channel - and every
    # row has another of the five filters
    import struct
    import zlib as z

    def chunk(kind, body):
        return (struct.pack(">I", len(body)) + kind + body +
                struct.pack(">I", z.crc32(kind + body) & 0xFFFFFFFF))
    rows, want = b"", bytearray()
    prev = bytes(w * 8)
    for y in range(h):
        raw = bytearray()
        for x in range(w):
            for c in range(4):
                v = ((x * 1031 + y * 517 + c * 9973) * 2654435761) & 0xFFFF
                raw += struct.pack(">H", v)
                want.append(v >> 8)
        f = y % 5
        line = bytearray(raw)
        for i in range(len(raw)):
            a = raw[i - 8] if i >= 8 else 0
            b, c = prev[i], (prev[i - 8] if i >= 8 else 0)
            if f == 1:
                line[i] = (raw[i] - a) & 255
            elif f == 2:
                line[i] = (raw[i] - b) & 255
            elif f == 3:
                line[i] = (raw[i] - ((a + b) >> 1)) & 255
            elif f == 4:
                p_ = a + b - c
                pa, pb, pc = abs(p_ - a), abs(p_ - b), abs(p_ - c)
                pred = a if pa <= pb and pa <= pc else b if pb <= pc else c
                line[i] = (raw[i] - pred) & 255
        rows += bytes([f]) + bytes(line)
        prev = bytes(raw)
    data = (b"\x89PNG\r\n\x1a\n" +
            chunk(b"IHDR", struct.pack(">IIBBBBB", w, h, 16, 6, 0, 0, 0)) +
            chunk(b"IDAT", z.compress(rows, 9)) + chunk(b"IEND", b""))
    out.append((data, (w, h, bytes(want))))
    return out


def png_pixels(binary):
    """Every PNG of png_samples() through the decoder: the pixels that
    came out different from Pillow's"""
    wrong = []
    for data, (w, h, rgba) in png_samples():
        path = os.path.join(os.path.dirname(binary), "sample.png")
        with open(path, "wb") as f:
            f.write(data)
        run = subprocess.run([binary, "pngpixels", path], capture_output=True,
                             text=True, timeout=30)
        lines = run.stdout.split()
        if len(lines) < 3 or lines[:2] != [str(w), str(h)] or \
                bytes.fromhex(lines[2]) != rgba:
            wrong.append("%dx%d: %s" % (w, h, " ".join(lines[:2])))
    return wrong


def cookie_dates(binary, rng):
    """The cookie date reader against Python's calendar: dates as servers
    write them - RFC 1123, the old RFC 850 with two-digit years, and C's
    asctime - each must come out as the seconds timegm gives. Returns
    the dates it got wrong."""
    import calendar
    days = ["Mon", "Tue", "Wed", "Thu", "Fri", "Sat", "Sun"]
    long_days = ["Monday", "Tuesday", "Wednesday", "Thursday", "Friday",
                 "Saturday", "Sunday"]
    months = ["Jan", "Feb", "Mar", "Apr", "May", "Jun", "Jul", "Aug",
              "Sep", "Oct", "Nov", "Dec"]
    lines, want = [], []
    for _ in range(300):
        t = time.gmtime(rng.randrange(0, 3155760000))      # 1970 to 2069
        sec = calendar.timegm(t)
        wd, mon = t.tm_wday, months[t.tm_mon - 1]
        hms = "%02d:%02d:%02d" % (t.tm_hour, t.tm_min, t.tm_sec)
        lines += ["%s, %02d %s %d %s GMT" % (days[wd], t.tm_mday, mon,
                                             t.tm_year, hms),
                  "%s, %02d-%s-%02d %s GMT" % (long_days[wd], t.tm_mday, mon,
                                               t.tm_year % 100, hms),
                  "%s %s %2d %s %d" % (days[wd], mon, t.tm_mday, hms,
                                       t.tm_year)]
        want += [sec] * 3
    path = os.path.join(os.path.dirname(binary), "dates.txt")
    with open(path, "w") as f:
        f.write("\n".join(lines))
    run = subprocess.run([binary, "cookiedate", path], capture_output=True,
                         text=True, timeout=30)
    got = [int(x) for x in run.stdout.split()]
    return [(d, g, w) for d, g, w in zip(lines, got, want) if g != w] + \
        ([("(count)", len(got), len(want))] if len(got) != len(want) else [])


def mutate_disk(data, rng):
    """Damage where it is met: most of a volume is free space, so the
    bytes changed are in sectors that hold something - and half the time
    in the first ones, the numbers everything else is counted from"""
    b = bytearray(data)
    if not rng.randrange(20):
        return mutate(data, rng)
    held = [i for i in range(0, len(b), 512) if any(b[i:i + 512])]
    for _ in range(rng.randrange(1, 9)):
        at = rng.choice(held[:4] if not rng.randrange(4) else held)
        end = min(at + (64 if not at else 512), len(b))
        value = rng.choice([0, 1, 2, 0x0F, 0x10, 0x7F, 0x80, 0xE5, 0xF8, 0xFF,
                            rng.randrange(256)])
        first = rng.randrange(at, end)
        for i in range(first, min(first + rng.choice((1, 1, 1, 2, 4)), end)):
            b[i] = value
    return bytes(b)


def mutate_journal(data, rng):
    """Damage where a journal says something: its superblock, the first
    bytes of its first blocks - descriptors, revoke and commit blocks -
    its inode, and what the file system's superblock has about it. The
    numbers are ones that mean something there more often than not."""
    b = bytearray(data)
    bs = 1024 << struct.unpack_from("<I", b, 1024 + 24)[0]
    first = struct.unpack_from("<I", b, 1024 + 20)[0]
    isize = struct.unpack_from("<H", b, 1024 + 88)[0]
    table = struct.unpack_from("<I", b, (first + 1) * bs + 8)[0]
    inode = table * bs + 7 * isize
    log = [n * bs for n in struct.unpack_from("<12I", b, inode + 40)]
    for _ in range(rng.randint(1, 4)):
        kind = rng.randrange(8)
        if kind < 3:
            at = log[0] + 4 * rng.randrange(20)
        elif kind < 6:
            at = rng.choice(log[1:]) + 4 * rng.randrange(20)
        elif kind == 6:
            at = inode + rng.choice([0, 4, 28, 40, 44, 88, 92, 108])
        else:
            at = 1024 + rng.choice([92, 96, 100, 224, 232, 4, 24])
        value = rng.choice([0, 1, 2, 5, 12, 1023, 1024, 1025, 0xFFFFFFFF,
                            0x7FFFFFFF, rng.randrange(4096),
                            rng.getrandbits(32), 1 << rng.randrange(32)])
        struct.pack_into(rng.choice([">I", "<I"]), b, at, value)
    return bytes(b)


def mutate(data, rng):
    """Corrupting the data: truncation, byte changes, insertions, extreme
    lengths."""
    b = bytearray(data)
    how = rng.randrange(6)

    if how == 0 and len(b) > 1:                    # truncation
        del b[rng.randrange(1, len(b)):]
    elif how == 1 and b:                           # single bytes
        for _ in range(rng.randrange(1, 8)):
            b[rng.randrange(len(b))] = rng.randrange(256)
    elif how == 2 and b:                           # extreme values
        for _ in range(rng.randrange(1, 5)):
            b[rng.randrange(len(b))] = rng.choice([0x00, 0x01, 0x7f, 0x80,
                                                   0xfe, 0xff, 0x30, 0x82])
    elif how == 3 and len(b) > 4:                  # cutting a fragment out
        i = rng.randrange(len(b) - 2)
        del b[i:i + rng.randrange(1, min(64, len(b) - i))]
    elif how == 4:                                 # rubbish appended
        b += bytes(rng.randrange(256) for _ in range(rng.randrange(1, 64)))
    else:                                          # a fragment repeated
        if len(b) > 8:
            i = rng.randrange(len(b) - 4)
            b[i:i] = b[i:i + rng.randrange(1, 32)]
    return bytes(b)


def main():
    rng = random.Random(20260826)
    workdir = tempfile.mkdtemp(prefix="threados-fuzz-")
    failures = []

    try:
        binary = build(workdir)
        kbinary = build_kernel(workdir)
        tbinary = build_ttf(workdir)
        mbinaries = build_mbedtls(workdir)
        gbinaries, gfuzz = build_glib(workdir)
        mbinaries.update(gbinaries)
        mbinaries.update(build_media(workdir))
        mbinaries.update(build_wpe(workdir))
        mbinaries.update(build_gst(workdir))
        obinaries, oseeds = build_opus(workdir)
        mbinaries.update(obinaries)
        nbinaries, ndirs = build_net(workdir)
        mbinaries.update(nbinaries)
        hbinary = build_hid(workdir)
        gbinary = build_gatt(workdir)
        abinary = build_a2dp(workdir)
        mbinaries["wpa"] = build_wpa(workdir)
        mbinaries["wlan"] = build_wlan(workdir)
        mbinaries["tfs4"] = build_tfs4(workdir)
        mbinaries["fat"] = mbinaries["exfat"] = mbinaries["ntfs"] = \
            build_medfs(workdir)
        mbinaries["btkind"] = build_btkind(workdir)
        mbinaries["touchpad"] = build_touchpad(workdir)
        fbinary = build_fdt(workdir)
        corpus = seeds(workdir)
        corpus["frames"] = frames()
        corpus["ttf"] = fonts()
        corpus["hid"] = hid_seeds()
        corpus["touchpad"] = touchpad_seeds()
        corpus["wpa"] = wpa_seeds()
        corpus["wlan"] = wlan_seeds()
        corpus["tfs4"] = tfs4_seeds(workdir)
        if corpus["tfs4"]:
            mbinaries["journal"] = mbinaries["tfs4"]
            with open(tfs4_dirty(workdir)[0], "rb") as f:
                corpus["journal"] = [f.read()]
        corpus["fat"] = fat_seeds(workdir)
        corpus["exfat"] = exfat_seeds(workdir)
        corpus["ntfs"] = ntfs_seeds(workdir)
        corpus["btkind"] = btkind_seeds()
        corpus["fdt"] = [t for _, t, want in FDT_TREES
                         if want.startswith("r=0")]
        corpus["mbedtls-x509crt"] = list(corpus["x509"])
        corpus["mbedtls-pubkey"], corpus["mbedtls-privkey"] = \
            mbedtls_seeds(workdir)
        corpus.update(glib_seeds(gfuzz))
        corpus.update(media_seeds(corpus))
        corpus.update(wpe_seeds(corpus))
        corpus.update(gst_seeds(workdir))
        corpus.update(oseeds)
        corpus.update(net_seeds(workdir, corpus, ndirs))
        print("the harness is built, cases per parser: %d" % CASES)
        wrong = fdt_layouts(fbinary, workdir)
        print("  device trees against what they were made with: %d wrong"
              % len(wrong))
        for name, got, want in wrong:
            failures.append(("fdtlayout", name,
                             "got  %s\nwant %s" % (got, want)))
        wrong = tfs4_e2fsck(mbinaries["tfs4"], workdir, corpus["tfs4"])
        print("  TFS4's writing against e2fsck: %d wrong" % len(wrong))
        for what, why in wrong:
            failures.append(("tfs4e2fsck", what, why))
        wrong = fat_model(mbinaries["fat"], workdir)
        print("  FAT's writing against fsck.fat and mtools: %d wrong"
              % len(wrong))
        for what, why in wrong:
            failures.append(("fatmodel", what, why))
        wrong = exfat_model(mbinaries["exfat"], workdir)
        wrong += exfat_others(mbinaries["exfat"], corpus["exfat"], workdir)
        wrong += exfat_cuts(mbinaries["exfat"], workdir)
        print("  exFAT's writing against fsck.exfat and The Sleuth Kit: "
              "%d wrong" % len(wrong))
        for what, why in wrong:
            failures.append(("exfatmodel", what, why))
        wrong = ntfs_others(mbinaries["ntfs"], workdir)
        print("  NTFS read against what ntfs-3g wrote and The Sleuth Kit: "
              "%d wrong" % len(wrong))
        for what, why in wrong:
            failures.append(("ntfs", what, why))
        wrong = formats(mbinaries["exfat"], workdir)
        print("  Media made empty against fsck.exfat, fsck.fat and The "
              "Sleuth Kit: %d wrong" % len(wrong))
        for what, why in wrong:
            failures.append(("format", what, why))
        wrong = tfs4_crash_points(mbinaries["tfs4"], workdir,
                                  corpus["tfs4"])
        print("  TFS4 switched off mid-way against e2fsck: %d wrong"
              % len(wrong))
        for what, why in wrong:
            failures.append(("tfs4crash", what, why))
        wrong = tfs4_linux_journal(mbinaries["tfs4"], workdir)
        wrong += tfs4_journal_points(mbinaries["tfs4"], workdir)
        print("  TFS4's journal against e2fsck and debugfs: %d wrong"
              % len(wrong))
        for what, why in wrong:
            failures.append(("tfs4journal", what, why))
        bad = gif_pixels(binary)
        print("  GIFs against Pillow's reading of them: %d wrong" % len(bad))
        for b in bad:
            failures.append(("gifpixels", b, "the pixels differ"))
        bad = png_pixels(binary)
        print("  PNGs against Pillow's reading of them: %d wrong" % len(bad))
        for b in bad:
            failures.append(("pngpixels", b, "the pixels differ"))
        bad = exif_whens(binary)
        print("  Exif dates and ways up against Pillow's reading: %d wrong"
              % len(bad))
        for b in bad:
            failures.append(("exifwhen", b, "the dates differ"))
        bad = sched_whens(binary, rng)
        print("  schedule times against Python's datetime: %d wrong"
              % len(bad))
        for b in bad:
            failures.append(("schedwhen", b, "the times differ"))
        bad = market_reads(binary, rng)
        print("  Market's catalogues against a reading in Python: %d wrong"
              % len(bad))
        for b in bad:
            failures.append(("marketdump", b, "the readings differ"))
        bad = pkgcat_reads(binary, rng)
        print("  pkg's catalogues against a reading in Python: %d wrong"
              % len(bad))
        for b in bad:
            failures.append(("pkgcatdump", b, "the readings differ"))
        bad = pkgtar_reads(binary, rng)
        print("  pkg's archives against Python's tarfile: %d wrong"
              % len(bad))
        for b in bad:
            failures.append(("pkgtardump", b, "the readings differ"))
        bad, corpus["gatt"] = gatt_finds(gbinary, rng)
        print("  GATT: HID reports found against the server's database: "
              "%d wrong" % len(bad))
        for b in bad:
            failures.append(("gattfinds", b, "the findings differ"))
        bad, seeds_ = gatt_names(gbinary, rng)
        corpus["gatt"] += seeds_
        print("  GATT: device names read against the server's: %d wrong"
              % len(bad))
        for b in bad:
            failures.append(("gattnames", b, "the names differ"))
        bad = btkind_names(mbinaries["btkind"], rng)
        print("  Bluetooth names made fit to show against Python's UTF-8: "
              "%d wrong" % len(bad))
        for b in bad[:5]:
            failures.append(("btkindnames", b, "the names differ"))
        bad, corpus["a2dp"] = a2dp_finds(abinary, rng)
        print("  A2DP: the stream set up against the headphones' end "
              "points: %d wrong" % len(bad))
        for b in bad:
            failures.append(("a2dpfinds", b, "the stream differs"))
        wrong = fdt_layouts(fbinary, workdir)
        print("  device trees against what they were made with: %d wrong"
              % len(wrong))
        for name, got, want in wrong:
            failures.append(("fdtlayout", name,
                             "got  %s\nwant %s" % (got, want)))
        wrong = cookie_dates(binary, rng)
        print("  cookie dates against Python's calendar: %d wrong"
              % len(wrong))
        for d, g, w in wrong[:5]:
            failures.append(("cookiedate", d, "got %s, want %s" % (g, w)))

        for parser, base in corpus.items():
            crashes = 0
            for i in range(CASES):
                data = {"fat": mutate_disk, "exfat": mutate_exfat,
                        "ntfs": mutate_ntfs, "journal": mutate_journal}.get(
                    parser, mutate)(rng.choice(base), rng)
                path = os.path.join(workdir, "case.bin")
                with open(path, "wb") as f:
                    f.write(data)

                if parser == "frames":
                    cmd = [kbinary, path]
                elif parser == "ttf":
                    cmd = [tbinary, path]
                elif parser == "hid":
                    cmd = [hbinary, path]
                elif parser == "gatt":
                    cmd = [gbinary, path]
                elif parser == "a2dp":
                    cmd = [abinary, path]
                elif parser in mbinaries:
                    cmd = [mbinaries[parser], path]
                elif parser == "fdt":
                    cmd = [fbinary, path]
                else:
                    cmd = [binary, parser, path]
                run = subprocess.run(cmd, capture_output=True, timeout=30)
                if run.returncode != 0:
                    crashes += 1
                    keep = os.path.join(ROOT, "fuzz-%s-%03d.bin" % (parser, i))
                    with open(keep, "wb") as f:
                        f.write(data)
                    failures.append((parser, keep,
                                     run.stderr.decode(errors="replace")))
                    if crashes >= 3:
                        break
            print("  %-15s %4d cases, errors: %d" %
                  (parser, CASES, crashes))
    finally:
        shutil.rmtree(workdir, ignore_errors=True)

    if failures:
        print("\nERRORS FOUND:")
        for parser, path, err in failures[:5]:
            print("--- %s (%s) ---" % (parser, path))
            print("\n".join(err.strip().splitlines()[:12]))
        return 1

    print("\nEvery parser survived the corrupted data.")
    return 0


if __name__ == "__main__":
    sys.exit(main())
