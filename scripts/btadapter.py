"""A Bluetooth adapter made up by a test: an HCI controller on USB.

QEMU has had no Bluetooth device for years, so this is one, plugged in
through usbredir (scripts/usbredir.py): the USB face every adapter has
(class 0xE0/0x01/0x01, commands as class requests on endpoint 0, events
on an interrupt endpoint, ACL data on two bulk ones), and behind it the
part of a controller that finds devices - written from the Core
specification (version 5.4, volume 4, part E), not from the driver.

Around it, three neighbours:

  a phone - classic Bluetooth, found by an inquiry. It gives its name in
  an extended inquiry result when the host asked for those (Write
  Inquiry Mode 2), and otherwise only to a Remote Name Request

  a watch - Bluetooth Low Energy, advertising with no name; the name is
  in its scan response, which only an ACTIVE scan asks for

  a keyboard with a touchpad - LE too, paired by typing six digits on
  it, and then an HID device over GATT (HOGP): an attribute database
  with a HID service whose Report Map describes keys, a pointer and
  media keys, and a Report characteristic for each, which notifies the
  host of a key or a movement once the host has switched it on. It can
  be carried out of reach and back, and it asks the host a question of
  its own (an MTU exchange), as real ones do.

and, when a test asks for them, headphones - classic Bluetooth again,
paired with no question asked (they have no screen and no buttons:
Just Works), and then an A2DP sink: scripts/btsink.py is their side of
L2CAP and AVDTP. They can be switched off, and on again, when they
connect to the host themselves, as headphones do.

and a controller as strict as a real one about what it says: an event
the host's event mask leaves out is not sent. That is the mistake that
hid every LE device from the first version of the driver - bit 61, the
LE meta event, is off after a reset. It holds only so many ACL packets
(Read Buffer Size) and says when each has gone (Number Of Completed
Packets); a host that sends more, or longer ones, is noted.

What the host sent is kept in 'commands', for the test to look at.
"""

import os
import random
import struct
import threading
import time

from usbredir import SUCCESS, STALL, TYPE_INTERRUPT, TYPE_BULK
import usbredir as u
import btsink

EVENTS_EP, ACL_OUT, ACL_IN = 1, 2, 2
EVENTS_MAXPACKET = 16          # small, as on many adapters: events in pieces

# Opcodes
RESET, SET_EVENT_MASK, READ_LOCAL_NAME = 0x0C03, 0x0C01, 0x0C14
WRITE_INQUIRY_MODE, WRITE_LE_HOST = 0x0C45, 0x0C6D
READ_VERSION, READ_BDADDR = 0x1001, 0x1009
INQUIRY, INQUIRY_CANCEL, REMOTE_NAME = 0x0401, 0x0402, 0x0419
LE_SCAN_PARAMS, LE_SCAN_ENABLE = 0x200B, 0x200C
# Connections and Secure Simple Pairing (7.1, 7.3.59)
CREATE_CONN, DISCONNECT, AUTH_REQUESTED = 0x0405, 0x0406, 0x0411
LINK_KEY_REPLY, LINK_KEY_NEG = 0x040B, 0x040C
IO_CAP_REPLY, USER_CONFIRM, USER_CONFIRM_NEG = 0x042B, 0x042C, 0x042D
SET_ENCRYPTION, WRITE_SSP_MODE = 0x0413, 0x0C56
CREATE_CONN_CANCEL, ACCEPT_CONN, REJECT_CONN = 0x0408, 0x0409, 0x040A
IO_CAP_NEG, READ_BUFFER_SIZE = 0x0434, 0x1005
HANDLE = 0x0042
HP_HANDLE = 0x0046              # the headphones' connection
LE_CREATE_CONN, LE_START_ENC = 0x200D, 0x2019
LE_CREATE_CANCEL = 0x200E
LE_ACCEPT_CLEAR, LE_ACCEPT_ADD = 0x2010, 0x2011
LE_HANDLE = 0x0044              # the watch's connection
KB_HANDLE = 0x0045              # the keyboard's
EB_HANDLE = 0x0047              # the nameless earbuds' (unnamed=True)

# The event mask after a reset (7.3.1): bits 0-44, and not the LE one
DEFAULT_MASK = 0x00001FFFFFFFFFFF


def addr_bytes(text):
    """'58:24:29:a1:b2:c3' as it travels: lowest byte first"""
    return bytes(int(x, 16) for x in reversed(text.split(":")))


def ad(kind, data):
    return bytes([len(data) + 1, kind]) + data


class Phone:
    addr = "58:24:29:a1:b2:c3"
    name = "Pixel 8"
    cod = 0x5A020C               # a smartphone, offering telephony and more
    rssi = -48


class Neighbour:
    """A classic device that is only ever found: a name to be asked
    for, and nothing else"""
    def __init__(self, addr, name, cod, rssi, names=None):
        self.addr, self.name, self.cod, self.rssi = addr, name, cod, rssi
        self.names = names           # how many name requests it answers
        self.asked = 0


class Headphones:
    """Classic Bluetooth headphones: no input, no output (Just Works),
    and an A2DP sink behind them"""
    addr = "4c:87:5d:0a:b0:01"
    name = "ThreadOS Headphones"
    cod = 0x240418               # audio: headphones, rendering
    rssi = -52
    handle = HP_HANDLE

    def __init__(self, seps=None, media_mtu=895):
        self.on = True               # switched on, and in reach
        self.connected = self.encrypted = False
        self.link_key = None         # kept across boots, as theirs is
        self.pairings = 0
        self.page = None             # a page of the host's, being answered
        self.requesting = False      # our Connection Request is out
        self.rejected = 0
        self.io_refused = 0
        self.seps = seps
        self.media_mtu = media_mtu
        self.sink = None             # this connection's L2CAP and AVDTP
        self.sinks = []              # every connection's
        self.l2 = b""                # an L2CAP frame being put together
        self.l2_want = 0


class LeDevice:
    """What an LE device's side of a connection keeps"""
    def __init__(self):
        self.around = True           # in reach, advertising
        self.connected = False
        self.encrypted = False
        self.smp = {}
        self.cccd = {}               # handle -> the value the host wrote
        self.att_log = []            # the host's ATT requests, in order
        self.host_said = []          # the host's answers to our questions
        self.att_asked = False       # a question of ours is out
        self.db = gatt_db(self.services())


class Watch(LeDevice):
    addr = "c0:ff:ee:00:11:22"   # a random static address
    name = "ThreadOS Watch"
    rssi = -61
    io_cap = 0x03                # no input, no output: Just Works
    handle = LE_HANDLE

    def services(self):
        return [gap(self.name, 0x00C1), battery()]


class Earbuds(LeDevice):
    """Earbuds that advertise no name at all - only GAP's Device Name
    has it, longer than one answer holds (19 bytes at the smallest MTU)
    and with a two-byte character across where that answer ends"""
    addr = "e8:ab:ba:00:00:01"   # random static
    name = "Kitchen earbuds Zo\u00eb's pair"
    rssi = -50
    handle = EB_HANDLE

    def services(self):
        return [gap(self.name, 0x0941), battery()]


class Keyboard(LeDevice):
    addr = "d0:0d:fe:ed:00:33"   # random static too
    name = "ThreadOS Keyboard"
    rssi = -55
    io_cap = 0x02                # keyboard only: it types the digits shown
    handle = KB_HANDLE

    def services(self):
        return [gap(self.name, 0x03C1), battery(), hid_service(),
                (VENDOR_UUID, [])]


# --- GATT: an attribute database, from the Core specification (vol 3
# part G) and HOGP 1.0 - the server's side, written apart from the
# kernel's client ---------------------------------------------------------

PRIMARY, CHARACTERISTIC = 0x2800, 0x2803
CCCD, REPORT_REF = 0x2902, 0x2908
READ, WRITE_NR, WRITE, NOTIFY = 0x02, 0x04, 0x08, 0x10
VENDOR_UUID = bytes(range(0x10, 0x20))     # a vendor's own, 128 bits


def kbd_map():
    """A keyboard (report 1, with its lights as an output), a touchpad
    as a relative pointer (report 2) and media keys (report 3) - one
    Report Map, as combined devices describe themselves"""
    keys = (u.usage_page(0x01) + u.usage(0x06) + u.collection(1) +
            u.report_id(1) +
            u.usage_page(0x07) + u.usage_min(0xE0) + u.usage_max(0xE7) +
            u.logical_min(0) + u.logical_max(1) + u.report_size(1) +
            u.report_count(8) + u.input_(0x02) +
            u.report_count(1) + u.report_size(8) + u.input_(0x01) +
            u.report_count(5) + u.report_size(1) + u.usage_page(0x08) +
            u.usage_min(1) + u.usage_max(5) + u.output(0x02) +
            u.report_count(1) + u.report_size(3) + u.output(0x01) +
            u.report_count(6) + u.report_size(8) + u.logical_min(0) +
            u.logical_max(101) + u.usage_page(0x07) + u.usage_min(0) +
            u.usage_max(101) + u.input_(0x00) + u.end_collection())
    mouse = (u.usage_page(0x01) + u.usage(0x02) + u.collection(1) +
             u.report_id(2) + u.usage(0x01) + u.collection(0) +
             u.usage_page(0x09) + u.usage_min(1) + u.usage_max(3) +
             u.logical_min(0) + u.logical_max(1) + u.report_size(1) +
             u.report_count(3) + u.input_(0x02) +
             u.report_count(1) + u.report_size(5) + u.input_(0x01) +
             u.usage_page(0x01) + u.usage(0x30) + u.usage(0x31) +
             u.usage(0x38) + u.logical_min(-127) + u.logical_max(127) +
             u.report_size(8) + u.report_count(3) + u.input_(0x06) +
             u.end_collection() + u.end_collection())
    media = (u.usage_page(0x0C) + u.usage(0x01) + u.collection(1) +
             u.report_id(3) + u.logical_min(0) + u.logical_max(0x23C) +
             u.usage_min(0) + u.usage_max(0x23C) + u.report_size(16) +
             u.report_count(1) + u.input_(0x00) + u.end_collection())
    return keys + mouse + media


def char(uuid, props, value, descs=(), secure=False):
    return (uuid, props, value, list(descs), secure)


def gap(name, appearance):
    return (0x1800, [char(0x2A00, READ, name.encode("utf-8")),
                     char(0x2A01, READ, struct.pack("<H", appearance))])


def battery():
    return (0x180F, [char(0x2A19, READ | NOTIFY, b"\x5a", [(CCCD, b"\0\0")])])


def hid_service():
    """HOGP's HID service: its information, the Report Map, the protocol
    mode, a Report for each report - its Report Reference, and a CCCD
    where it notifies (the two in either order, as devices differ) - and
    the control point. All of it wants an encrypted link."""
    return (0x1812, [
        char(0x2A4A, READ, b"\x11\x01\x00\x02", secure=True),
        char(0x2A4B, READ, kbd_map(), secure=True),
        char(0x2A4E, READ | WRITE_NR, b"\x01", secure=True),
        char(0x2A4D, READ | NOTIFY, bytes(8),
             [(CCCD, b"\0\0"), (REPORT_REF, b"\x01\x01")], secure=True),
        char(0x2A4D, READ | WRITE | WRITE_NR, b"\0",
             [(REPORT_REF, b"\x01\x02")], secure=True),
        char(0x2A4D, READ | NOTIFY, bytes(4),
             [(REPORT_REF, b"\x02\x01"), (CCCD, b"\0\0")], secure=True),
        char(0x2A4D, READ | NOTIFY, bytes(2),
             [(CCCD, b"\0\0"), (REPORT_REF, b"\x03\x01")], secure=True),
        char(0x2A4C, WRITE_NR, b"\0", secure=True)])


class Attr:
    def __init__(self, handle, uuid, value, secure=False):
        self.handle, self.uuid, self.value = handle, uuid, value
        self.secure = secure
        self.end = handle            # a service's last handle


def gatt_db(services):
    """Handles from 1, in the order the specification lays them out:
    the service, then for each characteristic its declaration, its value
    and its descriptors"""
    db, h = [], 1
    for uuid, chars in services:
        svc = Attr(h, PRIMARY, struct.pack("<H", uuid)
                   if isinstance(uuid, int) else uuid)
        db.append(svc)
        h += 1
        for cu, props, value, descs, secure in chars:
            db.append(Attr(h, CHARACTERISTIC, struct.pack("<BHH", props,
                                                           h + 1, cu)))
            db.append(Attr(h + 1, cu, value, secure))
            h += 2
            for du, dv in descs:
                db.append(Attr(h, du, dv, secure))
                h += 1
        svc.end = h - 1
    return db


def att_error(op, handle, code):
    return struct.pack("<BBHB", 0x01, op, handle, code)


def att_serve(dev, m, mtu=23):
    """One request of the host's, answered as a GATT server does"""
    dev.att_log.append(m)
    op = m[0]
    db = dev.db
    if op == 0x02 and len(m) == 3:                       # Exchange MTU
        return struct.pack("<BH", 0x03, mtu)
    if op in (0x10, 0x08, 0x04) and len(m) >= 5:
        start, end = struct.unpack("<HH", m[1:5])
        if start == 0 or start > end:
            return att_error(op, start, 0x01)            # invalid handle
        inside = [a for a in db if start <= a.handle <= end]
        if op == 0x04:                                   # Find Information
            if not inside:
                return att_error(op, start, 0x0A)
            out = b""
            for a in inside[:(mtu - 2) // 4]:
                if not isinstance(a.uuid, int):
                    break
                out += struct.pack("<HH", a.handle, a.uuid)
            return b"\x05\x01" + out
        want = struct.unpack("<H", m[5:7])[0] if len(m) == 7 else None
        if want is None:
            return att_error(op, start, 0x04)            # invalid PDU
        hits = [a for a in inside if a.uuid == want]
        if not hits:
            return att_error(op, start, 0x0A)            # not found
        if hits[0].secure and not dev.encrypted:
            return att_error(op, hits[0].handle, 0x05)
        # every entry of one answer is as long as the first
        if op == 0x10:
            size = 4 + len(hits[0].value)
            entries = [struct.pack("<HH", a.handle, a.end) + a.value
                       for a in hits if 4 + len(a.value) == size]
        else:
            size = 2 + len(hits[0].value[:mtu - 4])
            entries = [struct.pack("<H", a.handle) + a.value[:mtu - 4]
                       for a in hits if 2 + len(a.value[:mtu - 4]) == size]
        out = b""
        for e in entries:
            if 2 + len(out) + size > mtu:
                break
            out += e
        return bytes([op + 1, size]) + out
    if op in (0x0A, 0x0C, 0x12) and len(m) >= 3:
        handle = struct.unpack("<H", m[1:3])[0]
        a = next((a for a in db if a.handle == handle), None)
        if a is None:
            return att_error(op, handle, 0x01)
        if a.secure and not dev.encrypted:
            return att_error(op, handle, 0x05)           # authentication
        if op == 0x0A:
            return b"\x0b" + a.value[:mtu - 1]
        if op == 0x0C:
            if len(m) != 5:
                return att_error(op, handle, 0x04)
            off = struct.unpack("<H", m[3:5])[0]
            if off > len(a.value):
                return att_error(op, handle, 0x07)       # invalid offset
            return b"\x0d" + a.value[off:off + mtu - 1]
        if a.uuid != CCCD or len(m) != 5:
            return att_error(op, handle, 0x03)           # not writable
        dev.cccd[handle] = struct.unpack("<H", m[3:5])[0]
        return b"\x13"
    return att_error(op, 0, 0x06)                        # not supported


def report_handle(dev, report_id):
    """The value handle of an input Report, and its CCCD's"""
    db = dev.db
    for i, a in enumerate(db):
        if a.uuid == REPORT_REF and a.value == bytes([report_id, 1]):
            # the Report's value is the last 0x2A4D value before it
            value = next(b for b in reversed(db[:i]) if b.uuid == 0x2A4D)
            cccd = next(b for b in db[db.index(value) + 1:]
                        if b.uuid in (CCCD, CHARACTERISTIC))
            return value.handle, (cccd.handle if cccd.uuid == CCCD
                                  else None)
    return None, None


# The HID Usage Tables (1.4, chapter 10): what each character is typed
# with - written from the tables, not from the kernel's own map
USAGE = {**{chr(ord("a") + i): (0x04 + i, 0) for i in range(26)},
         **{chr(ord("A") + i): (0x04 + i, 0x02) for i in range(26)},
         **{str(i): (0x1E + i - 1, 0) for i in range(1, 10)},
         "0": (0x27, 0), "\n": (0x28, 0), " ": (0x2C, 0), "-": (0x2D, 0),
         "=": (0x2E, 0), "/": (0x38, 0), ".": (0x37, 0), ",": (0x36, 0),
         "!": (0x1E, 0x02), "@": (0x1F, 0x02), "#": (0x20, 0x02),
         "_": (0x2D, 0x02), "+": (0x2E, 0x02), ":": (0x33, 0x02),
         ";": (0x33, 0), "?": (0x38, 0x02), "(": (0x26, 0x02),
         ")": (0x27, 0x02)}


class BtAdapter:
    vendor, product = 0x1209, 0x0B70
    address = "00:1b:dc:0f:4e:21"
    local_name = "ThreadOS test adapter"

    def __init__(self, eir=True, headphones=None, acl=(310, 6), crowd=False,
                 unnamed=False):
        # eir=False: an adapter from before extended inquiry results
        # (Bluetooth 2.0), which refuses inquiry mode 2 - the phone's
        # name then has to be asked for
        self.eir = eir
        # crowd=True: a flat in a town. Twenty LE advertisers with no
        # name, heard before anything else, three to an event; and two
        # more classic devices, answering an inquiry in one event, one
        # after the other: a laptop heard in the first search only, and
        # a loudspeaker that answers one name request and then is too
        # far for a page
        self.crowd = crowd
        # unnamed=True: devices that say no name. Earbuds whose name is
        # only in GATT; Apple earbuds' case, which takes no connection
        # and says only Apple's "proximity pairing" bytes; a mouse that
        # says its appearance and does not answer a connection; and a
        # car stereo, classic, whose name request is never answered
        self.unnamed = unnamed
        self.earbuds = Earbuds() if unnamed else None
        self.case_addr = "6a:1b:2c:3d:4e:5f"     # resolvable private
        self.mouse_addr = "c4:4d:00:00:00:03"    # random static
        self.car = Neighbour("00:1e:7c:12:34:56", "Car stereo", 0x240420,
                             -64, names=0)
        self.searches = 0
        self.laptop = Neighbour("a4:c3:f0:10:20:30", "Work laptop",
                                0x1C010C, -70)
        self.speaker = Neighbour("00:02:5b:44:55:66", "Kitchen speaker",
                                 0x240414, -66, names=1)
        self.strangers = ["c1:5e:00:00:00:%02x" % k for k in range(20)]
        self.hp = headphones
        self.acl_len, self.acl_num = acl
        self.acl_lock = threading.Lock()
        self.inflight = 0            # ACL packets of the host's we hold
        self.most_inflight = 0
        self.to_complete = 0         # sent on, to be reported done
        self.acl_sizes = []          # the length of every packet to them
        self.acl_wrong = []          # what the host did a controller won't take
        if headphones:
            threading.Thread(target=self.completer, daemon=True).start()
        self.device = struct.pack("<BBHBBBBHHHBBBB", 18, 1, 0x0200,
                                  0xE0, 0x01, 0x01, 64, self.vendor,
                                  self.product, 0x0100, 1, 2, 0, 1)
        body = struct.pack("<BBBBBBBBB", 9, 4, 0, 0, 3, 0xE0, 0x01, 0x01, 0)
        body += struct.pack("<BBBBHB", 7, 5, 0x80 | EVENTS_EP, 3,
                            EVENTS_MAXPACKET, 1)
        body += struct.pack("<BBBBHB", 7, 5, ACL_OUT, 2, 64, 0)
        body += struct.pack("<BBBBHB", 7, 5, 0x80 | ACL_IN, 2, 64, 0)
        self.config = struct.pack("<BBHBBBBB", 9, 2, 9 + len(body), 1, 1,
                                  0, 0x80, 50) + body
        self.requests = []
        self.commands = []           # (opcode, parameters), in order
        self.pending = []            # events to send after the transfer
        self.redir = None
        self.lock = threading.Lock()
        self.phone, self.watch, self.keyboard = Phone(), Watch(), Keyboard()
        self.le_keys = {}            # LE device address -> (ltk, ediv, rand)
        self.le_disconnects = 0      # LE links the host closed
        self.typed = None            # the digits a person typed on the keyboard
        self.smp_log = []            # what the host sent over SMP
        self.reset()

    # --- the USB face ----------------------------------------------------

    def attach(self, redir):
        self.redir = redir

    def iface_infos(self):
        return [(0xE0, 0x01, 0x01)]

    def endpoints(self):
        return [(0x80 | EVENTS_EP, TYPE_INTERRUPT, 1, 0, EVENTS_MAXPACKET),
                (ACL_OUT, TYPE_BULK, 0, 0, 64),
                (0x80 | ACL_IN, TYPE_BULK, 0, 0, 64)]

    def string(self, index):
        if index == 0:
            return struct.pack("<BBH", 4, 3, 0x0409)
        text = {1: "ThreadOS tests", 2: "Bluetooth adapter"}.get(index)
        if text is None:
            return None
        raw = text.encode("utf-16-le")
        return struct.pack("<BB", 2 + len(raw), 3) + raw

    def control(self, rtype, req, value, index, length, data):
        self.requests.append((rtype, req, value, index))
        if rtype == 0x80 and req == 6:                 # GET_DESCRIPTOR
            kind, i = value >> 8, value & 0xFF
            out = {1: self.device, 2: self.config}.get(kind)
            if kind == 3:
                out = self.string(i)
            return (SUCCESS, out[:length]) if out else (STALL, b"")
        if rtype == 0x80 and req == 0:
            return SUCCESS, b"\0\0"[:length]
        if rtype == 0x20 and len(data) >= 3:           # an HCI command
            op, plen = struct.unpack("<HB", data[:3])
            self.command(op, bytes(data[3:3 + plen]))
            return SUCCESS, b""
        if rtype & 0x80 == 0:
            return SUCCESS, b""
        return STALL, b""

    def after_control(self):
        with self.lock:
            out, self.pending = self.pending, []
        for ev in out:
            self.send_event(ev)

    def send_event(self, ev):
        """One event, in pieces of the endpoint's size"""
        if not self.redir:
            return
        try:
            for at in range(0, len(ev), EVENTS_MAXPACKET):
                self.redir.report(EVENTS_EP, ev[at:at + EVENTS_MAXPACKET])
        except OSError:
            pass                # a late event after the machine went away

    # --- the controller --------------------------------------------------

    def reset(self):
        self.mask = DEFAULT_MASK
        self.le_mask = 0x1F
        self.inquiry_mode = 0
        self.scan_active = False
        self.scanning = False
        self.inquiring = False
        self.ssp = False
        self.connected = False
        self.initiating = None       # an LE Create Connection waiting
        self.accept = set()          # the filter accept list
        for d in (getattr(self, "watch", None), getattr(self, "keyboard", None),
                  getattr(self, "earbuds", None)):
            if d:
                d.connected = d.encrypted = False

    # What the phone's controller and ours agreed, in a pairing: the six
    # digits both screens show and the link key - the controllers' own
    # (elliptic curve, f1..f3 of 7.7.7), made up here
    number = None
    link_key = None             # kept across resets: the phone keeps it too
    pairings = 0

    def allowed(self, bit):
        return bool(self.mask >> bit & 1)

    def event(self, code, params, later=None):
        ev = bytes([code, len(params)]) + params
        if later is None:
            with self.lock:
                self.pending.append(ev)
        else:
            threading.Timer(later, self.send_event, (ev,)).start()

    def complete(self, op, params=b"\0"):
        self.event(0x0E, struct.pack("<BH", 1, op) + params)

    def status(self, op, st=0):
        self.event(0x0F, struct.pack("<BBH", st, 1, op))

    def command(self, op, p):
        self.commands.append((op, p))
        if op == RESET:
            self.reset()
            self.complete(op)
        elif op == SET_EVENT_MASK and len(p) == 8:
            self.mask = struct.unpack("<Q", p)[0]
            self.complete(op)
        elif op == READ_BDADDR:
            self.complete(op, b"\0" + addr_bytes(self.address))
        elif op == READ_LOCAL_NAME:
            name = self.local_name.encode()
            self.complete(op, b"\0" + name + bytes(248 - len(name)))
        elif op == READ_BUFFER_SIZE:
            # ACL length and count, SCO length and count
            self.complete(op, struct.pack("<BHBHH", 0, self.acl_len, 64,
                                          self.acl_num, 0))
        elif op == READ_VERSION:
            # HCI 4.0 (6), revision, LMP 4.0, maker 0x0002 (Intel), subversion
            self.complete(op, struct.pack("<BBHBHH", 0, 6, 0x1000, 6, 2,
                                          0x0100))
        elif op == WRITE_INQUIRY_MODE and len(p) == 1 and \
                p[0] <= (2 if self.eir else 1):
            self.inquiry_mode = p[0]
            self.complete(op)
        elif op == WRITE_LE_HOST:
            self.complete(op)
        elif op == LE_SCAN_PARAMS and len(p) == 7:
            self.scan_active = p[0] == 1
            self.complete(op)
        elif op == LE_SCAN_ENABLE and len(p) == 2:
            self.scanning = p[0] == 1
            self.complete(op)
            if self.scanning:
                self.advertise()
        elif op == INQUIRY and len(p) == 5:
            self.status(op)
            self.inquiring = True
            self.inquire(p[3] * 1.28)
        elif op == INQUIRY_CANCEL:
            self.inquiring = False
            self.complete(op)
        elif op == REMOTE_NAME and len(p) == 10:
            self.status(op)
            others = (self.laptop, self.speaker) if self.crowd else ()
            if self.unnamed:
                others += (self.car,)
            for d in (self.phone, self.hp) + others:
                if d and p[:6] == addr_bytes(d.addr) and self.allowed(7):
                    name = d.name.encode()
                    d.asked = getattr(d, "asked", 0) + 1
                    if getattr(d, "names", None) is not None and \
                            d.asked > d.names:
                        # out of reach now: the page times out (0x04)
                        self.event(0x07, b"\x04" + p[:6] + bytes(248),
                                   later=0.6)
                        continue
                    self.event(0x07, b"\0" + p[:6] + name +
                               bytes(248 - len(name)), later=0.4)
        elif op == WRITE_SSP_MODE and len(p) == 1:
            self.ssp = p[0] == 1
            self.complete(op)
        elif op in (LE_CREATE_CONN, LE_START_ENC, LE_CREATE_CANCEL,
                    LE_ACCEPT_CLEAR, LE_ACCEPT_ADD):
            self.le(op, p)
        elif op == DISCONNECT and len(p) == 3 and \
                self.le_by_handle(struct.unpack("<H", p[:2])[0]):
            self.status(op)
            self.le_disconnects += 1
            self.le_disconnect(self.le_by_handle(
                struct.unpack("<H", p[:2])[0]), 0x16)
        elif self.hp_owns(op, p):
            self.hp_command(op, p)
        elif op in (CREATE_CONN, AUTH_REQUESTED, LINK_KEY_REPLY, LINK_KEY_NEG,
                    IO_CAP_REPLY, USER_CONFIRM, USER_CONFIRM_NEG,
                    SET_ENCRYPTION, DISCONNECT):
            self.pairing(op, p)
        elif op == CREATE_CONN_CANCEL and len(p) == 6:
            self.complete(op, b"\x02" + p)      # no such connection asked for
        elif op in (ACCEPT_CONN, REJECT_CONN, IO_CAP_NEG):
            self.status(op, 0x02)
        elif op == WRITE_INQUIRY_MODE:
            self.complete(op, b"\x12")        # invalid parameters
        else:
            self.complete(op, b"\x01")                 # unknown command

    def inquire(self, seconds):
        """The phone answers a little after the inquiry starts, in the
        form the inquiry mode says - if the mask lets that form through;
        the headphones, when there are any and they are on, just after"""
        heard = [self.phone]
        if self.hp and self.hp.on:
            heard.append(self.hp)
        for k, ph in enumerate(heard):
            self.answer_inquiry(ph, 0.5 + 0.15 * k)
        if self.unnamed:
            self.answer_inquiry(self.car, 0.9, named=False)
        self.searches += 1
        if self.crowd and self.inquiry_mode == 1 and self.allowed(33):
            # Two answers in one event, each device's fields together -
            # as BlueZ and Android read them (struct inquiry_info_rssi)
            two = [d for d in (self.laptop, self.speaker)
                   if d is self.speaker or self.searches == 1]
            body = b""
            for d in two:
                body += (addr_bytes(d.addr) + b"\x01\x00" +
                         struct.pack("<I", d.cod)[:3] +
                         struct.pack("<H", 0x2222) + struct.pack("<b", d.rssi))
            self.event(0x22, bytes([len(two)]) + body, later=0.8)
        if self.allowed(0):
            # (a test's inquiry need not take the whole of its length)
            self.event(0x01, b"\0", later=min(seconds, 2.0))

    def answer_inquiry(self, ph, later, named=True):
        a, cod = addr_bytes(ph.addr), struct.pack("<I", ph.cod)[:3]
        clock = struct.pack("<H", 0x1234)
        mode = self.inquiry_mode
        if mode == 2 and self.allowed(46):
            eir = (ad(0x09, ph.name.encode()) if named else b"") + \
                ad(0x01, b"\x06")
            self.event(0x2F, b"\x01" + a + b"\x01\x00" + cod + clock +
                       struct.pack("<b", ph.rssi) + eir + bytes(240 - len(eir)),
                       later=later)
        elif mode == 1 and self.allowed(33):
            self.event(0x22, b"\x01" + a + b"\x01\x00" + cod + clock +
                       struct.pack("<b", ph.rssi), later=later)
        elif self.allowed(1):
            self.event(0x02, b"\x01" + a + b"\x01\x00\x00" + cod + clock,
                       later=later)

    def advertise(self):
        """The watch advertises with no name; its scan response has it.
        Nothing reaches the host without the LE meta event in its mask."""
        if not (self.allowed(61) and self.le_mask >> 1 & 1):
            return
        if self.crowd:
            # first, the strangers: no name, three reports to an event
            for k in range(0, len(self.strangers), 3):
                reports = b""
                group = self.strangers[k:k + 3]
                for j, a in enumerate(group):
                    data = ad(0x01, b"\x06") + ad(0xFF, bytes([0x06, 0x00,
                                                               k + j]))
                    reports += (bytes([0x00, 1]) + addr_bytes(a) +
                                bytes([len(data)]) + data +
                                struct.pack("<b", -75 - (k + j)))
                self.event(0x3E, bytes([0x02, len(group)]) + reports,
                           later=0.05 + 0.02 * k)
        if self.unnamed:
            def one(kind, addr, data, rssi):
                return (b"\x02\x01" + bytes([kind, 1]) + addr_bytes(addr) +
                        bytes([len(data)]) + data + struct.pack("<b", rssi))
            eb = self.earbuds
            # the earbuds: connectable, flags and a battery service, and
            # a scan response with nothing in it
            self.event(0x3E, one(0x00, eb.addr, ad(0x01, b"\x06") +
                                 ad(0x03, b"\x0f\x18"), eb.rssi), later=0.2)
            if self.scan_active:
                self.event(0x3E, one(0x04, eb.addr, b"", eb.rssi), later=0.22)
            # the case: non-connectable, Apple's company and type 0x07
            self.event(0x3E, one(0x03, self.case_addr,
                                 ad(0xFF, bytes.fromhex("4c0007190220")),
                                 -58), later=0.24)
            # the mouse: connectable, its appearance (0x03C2, a mouse)
            self.event(0x3E, one(0x00, self.mouse_addr, ad(0x01, b"\x06") +
                                 ad(0x19, b"\xc2\x03"), -60), later=0.26)
        for k, w in enumerate((self.watch, self.keyboard)):
            a = addr_bytes(w.addr)
            adv = ad(0x01, b"\x06") + ad(0xFF, b"\x4c\x00\x10\x05")
            report = lambda kind, data, a=a, w=w: (
                b"\x02\x01" + bytes([kind, 1]) + a + bytes([len(data)]) +
                data + struct.pack("<b", w.rssi))
            self.event(0x3E, report(0x00, adv), later=0.3 + 0.1 * k)
            if self.scan_active:
                self.event(0x3E, report(0x04, ad(0x09, w.name.encode())),
                           later=0.35 + 0.1 * k)

    def pairing(self, op, p):
        """The phone's side of a connection and of Secure Simple Pairing,
        as the controller tells its host: every event behind the mask bit
        the specification gives it (bit = event code - 1)"""
        ph = addr_bytes(self.phone.addr)
        h = struct.pack("<H", HANDLE)
        if op == CREATE_CONN:
            if len(p) != 13:
                return self.status(op, 0x12)
            self.status(op)
            if p[:6] == ph and self.allowed(2):
                self.connected = True
                self.event(0x03, b"\0" + h + ph + b"\x01\x00", later=0.3)
        elif op == AUTH_REQUESTED:
            self.status(op, 0 if len(p) == 2 and p == h else 0x02)
            if p == h and self.allowed(22):
                self.event(0x17, ph, later=0.1)          # Link Key Request
        elif op == LINK_KEY_REPLY and len(p) == 22:
            self.complete(op, b"\0" + p[:6])
            ok = self.link_key is not None and p[6:] == self.link_key
            if self.allowed(5):
                self.event(0x06, (b"\0" if ok else b"\x06") + h, later=0.1)
        elif op == LINK_KEY_NEG and len(p) == 6:
            self.complete(op, b"\0" + p)
            if self.ssp and self.allowed(48):          # IO Capability Request
                self.event(0x31, ph, later=0.1)
        elif op == IO_CAP_REPLY and len(p) == 9:
            self.complete(op, b"\0" + p[:6])
            self.number = random.randint(0, 999999)
            if self.allowed(49):     # the phone: a display and yes/no, MITM
                self.event(0x32, ph + b"\x01\x00\x03", later=0.1)
            if self.allowed(50):     # User Confirmation Request
                self.event(0x33, ph + struct.pack("<I", self.number),
                           later=0.2)
        elif op == USER_CONFIRM and len(p) == 6:
            self.complete(op, b"\0" + p)
            self.link_key = os.urandom(16)
            self.pairings += 1
            if self.allowed(53):
                self.event(0x36, b"\0" + ph, later=0.1)
            if self.allowed(23):     # authenticated, P-192
                self.event(0x18, ph + self.link_key + b"\x05", later=0.15)
            if self.allowed(5):
                self.event(0x06, b"\0" + h, later=0.2)
        elif op == USER_CONFIRM_NEG and len(p) == 6:
            self.complete(op, b"\0" + p)
            if self.allowed(53):
                self.event(0x36, b"\x05" + ph, later=0.1)
            if self.allowed(5):
                self.event(0x06, b"\x05" + h, later=0.2)
        elif op == SET_ENCRYPTION and len(p) == 3:
            self.status(op)
            if self.allowed(7):
                self.event(0x08, b"\0" + h + bytes([p[2]]), later=0.1)
        elif op == DISCONNECT and len(p) == 3:
            self.status(op)
            self.connected = False
            if self.allowed(4):
                self.event(0x05, b"\0" + p[:2] + b"\x16", later=0.1)
        else:
            self.complete(op, b"\x12")

    # --- LE: a connection, and the device's side of legacy pairing ----------
    #
    # The Security Manager Protocol (Core 5.4 vol 3 part H) as a watch or
    # a keyboard runs it, written here from the specification with
    # OpenSSL's AES - not from the driver: c1 and s1 (2.2.3, 2.2.4), the
    # confirm values checked, the short term key, and over the encrypted
    # link the long term key and identity handed over.

    @staticmethod
    def e(k, p):
        from cryptography.hazmat.primitives.ciphers import (Cipher,
                                                            algorithms, modes)
        enc = Cipher(algorithms.AES(k[::-1]), modes.ECB()).encryptor()
        return enc.update(p[::-1])[::-1]       # little-endian in and out

    def c1(self, k, r, preq, pres, iat, rat, ia, ra):
        p1 = bytes([iat, rat]) + preq + pres
        p2 = ra + ia + bytes(4)
        x = self.e(k, bytes(a ^ b for a, b in zip(r, p1)))
        return self.e(k, bytes(a ^ b for a, b in zip(x, p2)))

    def s1(self, k, r1, r2):
        return self.e(k, r2[:8] + r1[:8])

    def le_devices(self):
        return [d for d in (self.watch, self.keyboard, self.earbuds) if d]

    def le_device(self, addr):
        for d in self.le_devices():
            if addr_bytes(d.addr) == addr:
                return d
        return None

    def le_by_handle(self, handle):
        for d in self.le_devices():
            if d.handle == handle & 0x0FFF and d.connected:
                return d
        return None

    def le_connect(self, d, later=0.3):
        """The device answered the connection request: connected, as
        the central (role 0), no encryption yet"""
        self.initiating = None
        d.connected, d.encrypted, d.smp = True, False, {"tk": bytes(16)}
        d.cccd = {}
        self.event(0x3E, b"\x01\x00" + struct.pack("<H", d.handle) +
                   b"\x00\x01" + addr_bytes(d.addr) +
                   struct.pack("<HHHB", 0x28, 0, 0x1F4, 0), later=later)

    def le_initiate(self):
        """An initiation waiting: connect the first device it takes that
        is in reach and not connected already"""
        p = self.initiating
        if p is None or not (self.allowed(61) and self.le_mask & 1):
            return
        if p[4] == 1:                       # the filter accept list
            wanted = [d for d in self.le_devices()
                      if addr_bytes(d.addr) in self.accept]
        else:
            d = self.le_device(p[6:12])
            wanted = [d] if d else []
        for d in wanted:
            if d.around and not d.connected:
                self.le_connect(d)
                return

    def le(self, op, p):
        if op == LE_CREATE_CONN:
            if len(p) != 25:
                return self.status(op, 0x12)
            if self.initiating is not None:
                return self.status(op, 0x0C)     # command disallowed
            self.status(op)
            self.initiating = p
            self.le_initiate()
        elif op == LE_CREATE_CANCEL:
            if self.initiating is None:
                return self.complete(op, b"\x0c")
            self.initiating = None
            self.complete(op)
            self.event(0x3E, b"\x01\x02" + bytes(17), later=0.05)
        elif op == LE_ACCEPT_CLEAR:
            if self.initiating is not None and self.initiating[4] == 1:
                return self.complete(op, b"\x0c")
            self.accept = set()
            self.complete(op)
        elif op == LE_ACCEPT_ADD and len(p) == 7:
            if self.initiating is not None and self.initiating[4] == 1:
                return self.complete(op, b"\x0c")
            self.accept.add(p[1:7])
            self.complete(op)
        elif op == LE_START_ENC and len(p) == 28:
            self.status(op)
            d = self.le_by_handle(struct.unpack("<H", p[:2])[0])
            ltk, ediv, rand = p[12:28], p[10:12], p[2:10]
            ok = d is not None and (
                ltk == d.smp.get("stk") or
                self.le_keys.get(d.addr) == (ltk, ediv, rand))
            if self.allowed(7):
                self.event(0x08, (b"\0" if ok else b"\x06") + p[:2] +
                           (b"\x01" if ok else b"\x00"), later=0.1)
            if not ok:
                return
            d.encrypted = True
            if ltk == d.smp.get("stk"):
                # paired: the keys, over the encrypted link
                k = (os.urandom(16), os.urandom(2), os.urandom(8))
                self.le_keys[d.addr] = k
                self.pairings += 1
                self.smp_send(d, b"\x06" + k[0], 0.2)
                self.smp_send(d, b"\x07" + k[1] + k[2], 0.25)
                self.smp_send(d, b"\x08" + os.urandom(16), 0.3)
                self.smp_send(d, b"\x09\x01" + addr_bytes(d.addr), 0.35)
            elif d is self.keyboard:
                # back with a key kept: a question of its own, as real
                # keyboards ask the host for a larger MTU
                self.att_send(d, b"\x02" + struct.pack("<H", 64), 0.15)

    def le_disconnect(self, d, reason, later=0.1):
        d.connected = d.encrypted = False
        if self.allowed(4):
            self.event(0x05, b"\0" + struct.pack("<H", d.handle) +
                       bytes([reason]), later=later)

    def bulk_out(self, ep, data):
        """ACL data from the host: an L2CAP frame in one piece"""
        if self.hp and len(data) >= 4 and \
                struct.unpack("<H", data[:2])[0] & 0x0FFF == self.hp.handle:
            self.hp_acl(data)
            return
        if len(data) < 8:
            return
        handle, n = struct.unpack("<HH", data[:4])
        ln, cid = struct.unpack("<HH", data[4:8])
        d = self.le_by_handle(handle)
        if d is None:
            return
        m = bytes(data[8:8 + ln])
        if cid == 6:
            self.smp_rx(d, m)
        elif cid == 4 and m:
            if m[0] in (0x03, 0x01) and d.att_asked:     # our question's answer
                d.att_asked = False
                d.host_said.append(m)
            elif m[0] & 1 == 0 and not m[0] & 0x40:       # a request
                self.att_send(d, att_serve(d, m), 0.01)

    def acl_send(self, d, cid, msg, later):
        pkt = struct.pack("<HH", d.handle | 0x2000, 4 + len(msg)) + \
            struct.pack("<HH", len(msg), cid) + msg
        if not later:                   # in order with the ones before
            if self.redir:
                self.redir.bulk_in(ACL_IN, pkt)
            return
        threading.Timer(later, lambda: self.redir and
                        self.redir.bulk_in(ACL_IN, pkt)).start()

    def smp_send(self, d, msg, later=0.05):
        self.acl_send(d, 6, msg, later)

    def att_send(self, d, msg, later=0.02):
        if msg[0] == 0x02:
            d.att_asked = True
        self.acl_send(d, 4, msg, later)

    def smp_rx(self, d, m):
        self.smp_log.append(m)
        st = d.smp
        ia, ra = addr_bytes(self.address), addr_bytes(d.addr)
        if m[0] == 0x01 and len(m) == 7:         # Pairing Request
            st["preq"] = m
            st["pres"] = bytes([0x02, d.io_cap, 0, 0x01, 16, 0,
                                m[6] & 0x03])
            self.smp_send(d, st["pres"])
        elif m[0] == 0x03 and len(m) == 17:      # the host's confirm
            st["mconfirm"] = m[1:]
            threading.Thread(target=self.smp_confirm, args=(d,),
                             daemon=True).start()
        elif m[0] == 0x04 and len(m) == 17:      # the host's random
            mrand = m[1:]
            want = self.c1(st["tk"], mrand, st["preq"], st["pres"], 0, 1,
                           ia, ra)
            if want != st["mconfirm"]:
                self.smp_send(d, b"\x05\x04")   # confirm value failed
                return
            self.smp_send(d, b"\x04" + st["srand"])
            st["stk"] = self.s1(st["tk"], st["srand"], mrand)

    def smp_confirm(self, d):
        """The device's confirm: at once, or - a keyboard - once the
        person has typed the digits shown on the host"""
        st = d.smp
        if d.io_cap == 0x02:
            end = time.time() + 60
            while self.typed is None and time.time() < end:
                time.sleep(0.1)
            if self.typed is None:
                return
            st["tk"] = struct.pack("<I", self.typed) + bytes(12)
        st["srand"] = os.urandom(16)
        self.smp_send(d, b"\x03" + self.c1(st["tk"], st["srand"], st["preq"],
                                            st["pres"], 0, 1,
                                            addr_bytes(self.address),
                                            addr_bytes(d.addr)))

    # --- the headphones: a classic connection, and A2DP over it -------------

    def hp_owns(self, op, p):
        """Is this command about the headphones (their address, or their
        connection's handle)?"""
        hp = self.hp
        if not hp:
            return False
        if op in (CREATE_CONN, LINK_KEY_REPLY, LINK_KEY_NEG, IO_CAP_REPLY,
                  USER_CONFIRM, USER_CONFIRM_NEG, CREATE_CONN_CANCEL,
                  ACCEPT_CONN, REJECT_CONN, IO_CAP_NEG):
            return p[:6] == addr_bytes(hp.addr)
        if op in (AUTH_REQUESTED, SET_ENCRYPTION, DISCONNECT):
            return len(p) >= 2 and hp.connected and \
                struct.unpack("<H", p[:2])[0] & 0x0FFF == hp.handle
        return False

    def hp_command(self, op, p):
        hp = self.hp
        a, h = addr_bytes(hp.addr), struct.pack("<H", hp.handle)
        if op == CREATE_CONN:
            if len(p) != 13:
                return self.status(op, 0x12)
            if hp.connected or hp.page:
                return self.status(op, 0x0B)     # it exists already
            self.status(op)
            # a page answered, or one that times out - in a second here,
            # not the 5.12 s of a real one
            hp.page = threading.Timer(0.3 if hp.on else 1.0, self.hp_paged)
            hp.page.start()
        elif op == CREATE_CONN_CANCEL:
            page, hp.page = hp.page, None
            if page is None:
                return self.complete(op, b"\x02" + a)
            page.cancel()
            self.complete(op, b"\0" + a)
            if self.allowed(2):
                self.event(0x03, b"\x02" + h + a + b"\x01\x00")
        elif op == ACCEPT_CONN and len(p) == 7:
            if not hp.requesting:
                return self.status(op, 0x02)
            hp.requesting = False
            self.status(op)
            self.hp_connect(later=0.1)
        elif op == REJECT_CONN and len(p) == 7:
            if not hp.requesting:
                return self.status(op, 0x02)
            hp.requesting = False
            hp.rejected += 1
            self.status(op)
            if self.allowed(2):
                self.event(0x03, bytes([p[6]]) + h + a + b"\x01\x00",
                           later=0.05)
        elif op == AUTH_REQUESTED:
            self.status(op)
            if self.allowed(22):
                self.event(0x17, a, later=0.05)   # Link Key Request
        elif op == LINK_KEY_REPLY and len(p) == 22:
            self.complete(op, b"\0" + a)
            ok = hp.link_key is not None and p[6:] == hp.link_key
            if self.allowed(5):
                self.event(0x06, (b"\0" if ok else b"\x06") + h, later=0.05)
        elif op == LINK_KEY_NEG:
            self.complete(op, b"\0" + a)
            if self.ssp and self.allowed(48):
                self.event(0x31, a, later=0.05)   # IO Capability Request
        elif op == IO_CAP_REPLY and len(p) == 9:
            self.complete(op, b"\0" + a)
            # no input, no output, no out-of-band data, dedicated bonding
            # without MITM protection: nothing to compare
            if self.allowed(49):
                self.event(0x32, a + b"\x03\x00\x02", later=0.05)
            if self.allowed(50):
                self.event(0x33, a + struct.pack("<I", 0), later=0.1)
        elif op == IO_CAP_NEG and len(p) == 7:
            self.complete(op, b"\0" + a)
            hp.io_refused += 1
            if self.allowed(53):
                self.event(0x36, b"\x18" + a, later=0.05)
            if self.allowed(5):
                self.event(0x06, b"\x18" + h, later=0.1)
        elif op == USER_CONFIRM:
            self.complete(op, b"\0" + a)
            hp.link_key = os.urandom(16)
            hp.pairings += 1
            if self.allowed(53):
                self.event(0x36, b"\0" + a, later=0.05)
            if self.allowed(23):     # unauthenticated, P-192
                self.event(0x18, a + hp.link_key + b"\x04", later=0.08)
            if self.allowed(5):
                self.event(0x06, b"\0" + h, later=0.12)
        elif op == USER_CONFIRM_NEG:
            self.complete(op, b"\0" + a)
            if self.allowed(5):
                self.event(0x06, b"\x05" + h, later=0.1)
        elif op == SET_ENCRYPTION and len(p) == 3:
            self.status(op)
            hp.encrypted = p[2] == 1
            if self.allowed(7):
                self.event(0x08, b"\0" + h + bytes([p[2]]), later=0.05)
            # what real headphones ask first, once the link is up
            threading.Timer(0.15, lambda s=hp.sink: s and s.ask_info()).start()
        elif op == DISCONNECT and len(p) == 3:
            self.status(op)
            self.hp_drop(0x16, later=0.05)

    def hp_paged(self):
        hp = self.hp
        if hp.page is None:
            return                          # withdrawn meanwhile
        hp.page = None
        if hp.on:
            self.hp_connect(later=None)
        elif self.allowed(2):               # page timeout
            self.event(0x03, b"\x04" + struct.pack("<H", hp.handle) +
                       addr_bytes(hp.addr) + b"\x01\x00")
        self.flush_later()

    def hp_send(self, cid, payload):
        """An L2CAP frame from the headphones, in one ACL packet"""
        self.acl_send(self.hp, cid, payload, 0)

    def hp_connect(self, later):
        hp = self.hp
        hp.connected, hp.encrypted = True, False
        hp.l2, hp.l2_want = b"", 0
        with self.acl_lock:
            self.inflight = self.to_complete = 0
        hp.sink = btsink.Sink(self.hp_send, seps=hp.seps,
                              media_mtu=hp.media_mtu)
        hp.sinks.append(hp.sink)
        if self.allowed(2):
            self.event(0x03, b"\0" + struct.pack("<H", hp.handle) +
                       addr_bytes(hp.addr) + b"\x01\x00", later=later)

    def hp_drop(self, reason, later=None):
        hp = self.hp
        hp.connected = hp.encrypted = False
        with self.acl_lock:
            self.inflight = self.to_complete = 0
        if self.allowed(4):
            self.event(0x05, b"\0" + struct.pack("<H", hp.handle) +
                       bytes([reason]), later=later)

    def hp_acl(self, data):
        """An ACL packet of the host's for the headphones: no longer than
        the controller said it takes, no more of them waiting than it
        holds; the L2CAP frame put together from its pieces"""
        hp = self.hp
        flags, n = struct.unpack("<HH", data[:4])
        pb = (flags >> 12) & 3
        body = bytes(data[4:4 + n])
        with self.acl_lock:
            self.inflight += 1
            self.most_inflight = max(self.most_inflight, self.inflight)
            if self.inflight > self.acl_num:
                self.acl_wrong.append("%d packets held, %d room"
                                      % (self.inflight, self.acl_num))
            self.to_complete += 1
        self.acl_sizes.append(n)
        if n > self.acl_len or n != len(body):
            self.acl_wrong.append("a packet of %d bytes, at most %d"
                                  % (n, self.acl_len))
        if not hp.connected or not hp.sink:
            return
        if pb in (0, 2):
            if hp.l2_want:
                self.acl_wrong.append("a frame started before the last ended")
            if len(body) < 4:
                self.acl_wrong.append("a start without its L2CAP header")
                return
            hp.l2, hp.l2_want = body, 4 + struct.unpack("<H", body[:2])[0]
        elif pb == 1:
            if not hp.l2_want:
                self.acl_wrong.append("a continuation of nothing")
                return
            hp.l2 += body
        else:
            self.acl_wrong.append("packet boundary flags %d" % pb)
            return
        if len(hp.l2) > hp.l2_want:
            self.acl_wrong.append("a frame longer than its header says")
            hp.l2, hp.l2_want = b"", 0
        elif len(hp.l2) == hp.l2_want:
            cid = struct.unpack("<H", hp.l2[2:4])[0]
            frame, hp.l2, hp.l2_want = hp.l2[4:], b"", 0
            hp.sink.frame(cid, frame)

    def completer(self):
        """The packets go out over the air a few milliseconds after they
        came, and the host is told (Number Of Completed Packets, which
        no event mask switches off)"""
        while True:
            time.sleep(0.004)
            with self.acl_lock:
                k, self.to_complete = self.to_complete, 0
                self.inflight -= k
            if k and self.hp.connected:
                self.send_event(bytes([0x13, 5, 1]) +
                                struct.pack("<HH", self.hp.handle, k))

    def switch_off(self):
        """The headphones switched off: the link is lost (as far as the
        host knows, the other side ended it)"""
        hp = self.hp
        hp.on = False
        if hp.connected:
            self.hp_drop(0x13, later=0.05)
            self.flush_later()

    def switch_on(self):
        """Switched on: they connect to the last host they played from"""
        hp = self.hp
        hp.on = True
        if not hp.connected and self.allowed(3):
            hp.requesting = True
            self.event(0x04, addr_bytes(hp.addr) +
                       struct.pack("<I", hp.cod)[:3] + b"\x01", later=0.05)
            self.flush_later()

    # --- the keyboard, in a person's hands ---------------------------------

    def notify(self, report_id, value):
        """A report, sent the way HOGP sends one: a notification of the
        Report's value - if the host switched that one on, over a link
        that is up and encrypted. False when nothing could be sent."""
        d = self.keyboard
        h, cccd = report_handle(d, report_id)
        if not (d.connected and d.encrypted and cccd and
                d.cccd.get(cccd) == 1):
            return False
        self.att_send(d, b"\x1b" + struct.pack("<H", h) + bytes(value), 0)
        return True

    def type_text(self, text, gap=0.06):
        """Each character pressed and let go, as the Usage Tables say it
        is typed. False as soon as a report could not be sent."""
        for ch in text:
            usage, mods = USAGE[ch]
            if not self.notify(1, bytes([mods, 0, usage, 0, 0, 0, 0, 0])):
                return False
            time.sleep(gap)
            self.notify(1, bytes(8))
            time.sleep(gap)
        return True

    def move(self, dx, dy, buttons=0, wheel=0):
        return self.notify(2, struct.pack("<Bbbb", buttons, dx, dy, wheel))

    def media(self, usage):
        ok = self.notify(3, struct.pack("<H", usage))
        time.sleep(0.06)
        self.notify(3, b"\0\0")
        return ok

    def carry_away(self):
        """Out of reach: the link times out, as far as the host knows"""
        d = self.keyboard
        d.around = False
        if d.connected:
            self.le_disconnect(d, 0x08, later=0.05)    # supervision timeout
            self.flush_later()

    def bring_back(self):
        d = self.keyboard
        d.around = True
        self.le_initiate()
        self.flush_later()

    def flush_later(self):
        """Events made outside a command go out now, not after the next"""
        threading.Timer(0.01, self.after_control).start()

    # --- for the test ------------------------------------------------------

    def sent(self, op):
        """The parameters of every command of this opcode the host sent"""
        return [p for o, p in self.commands if o == op]
