"""A laptop's touchpad on I2C, for the tests: the controller and the
device, each by its own documentation.

DesignWare is Synopsys' DW_apb_i2c as its databook has it, at the level a
polling driver sees: the two queues, the flags, the abort, and which
registers may be written only while it is off. PadDevice is a device
speaking "HID over I2C" 1.0 with the reports of hidpad.Pad.

They live in memory the guest sees as registers, and are woken by
gdbstub.py when it touches them - but only while there is something to
say. In between the registers hold still, at values that make every
transfer end at once with an answer of zeros ("nothing new"), or with
nobody taking the address: the machine then runs undisturbed.
"""

import struct
import time

CON, TAR, DATA_CMD, SS_H, SS_L, FS_H, FS_L = (
    0x00, 0x04, 0x10, 0x14, 0x18, 0x1C, 0x20)
INTR_MASK, RAW_INTR, CLR_INTR, CLR_ABRT, CLR_STOP = 0x30, 0x34, 0x40, 0x54, 0x60
ENABLE, STATUS, TXFLR, RXFLR, SDA_HOLD, ABORT, ENABLED = (
    0x6C, 0x70, 0x74, 0x78, 0x7C, 0x80, 0x9C)
PARAMS, VERSION, TYPE = 0xF4, 0xF8, 0xFC
# Intel's, around them, where ACPI describes the controller
CLOCK, RESETS = 0x800, 0x804

DEPTH = 64


class DesignWare:
    """'mem' is a pair of functions: get(offset), put(offset, value)"""

    def __init__(self, get, put, devices, resets=False):
        self.get, self.put = get, put
        self.devices = devices              # address -> device
        self.resets = resets
        self.complaints = []                # what the databook forbids
        self.on = False
        self.fifo = []
        self.written = b""
        self.reading = None
        self.aborted = False
        self.started = False
        self.shapes = set()                 # (speed, high, low, hold) seen
        self.transfers = 0
        put(TYPE, 0x44570140)
        put(VERSION, 0x3230322A)            # "202*"
        put(PARAMS, (DEPTH - 1) << 16 | (DEPTH - 1) << 8)
        put(CON, 0x7F)
        put(TAR, 0x55)

    def attach(self, stub, base):
        """Before the machine runs. It is live at first: the driver is
        about to set the device up."""
        self.stub, self.base = stub, base
        self.watched = []
        self.live = False
        self.wake()

    def _watch(self, reg, kind, call):
        self.stub.watch(self.base + reg, 4, kind, call)
        self.watched.append((reg, kind))

    # -- quiet and live

    def settle(self):
        """Nothing to say from here on: the registers of a transfer that
        is always over, with zeros or with an abort"""
        for reg, kind in self.watched:
            self.stub.unwatch(self.base + reg, 4, kind)
        self.watched = []
        self.live = self.on = False
        self.still()

    def still(self):
        deaf = any(d.silent for d in self.devices.values())
        self.put(ENABLED, 0)
        self.put(DATA_CMD, 0)
        self.put(TXFLR, 0)
        self.put(RXFLR, DEPTH)
        self.put(STATUS, 0x0E)
        self.put(ABORT, 1 if deaf else 0)
        self.put(RAW_INTR, 1 << 6 if deaf else 1 << 9)

    def wake(self):
        """From the next transfer on, everything is told to the devices"""
        self._watch(ENABLE, "w", self.on_first_enable)

    def on_first_enable(self):
        if not self.get(ENABLE) & 1:
            return
        self.stub.calls["watch", self.base + ENABLE] = self.on_enable
        self.live = True
        for d in self.devices.values():
            d.calm = 0
        self.put(RAW_INTR, 0)
        self._watch(DATA_CMD, "w", self.on_command)
        self._watch(DATA_CMD, "r", self.on_fetched)
        self._watch(TAR, "w", lambda: self.only_off("the address"))
        self._watch(CON, "w", lambda: self.only_off("the mode"))
        self._watch(CLR_INTR, "r", lambda: self.put(RAW_INTR, 0))
        self._watch(CLR_ABRT, "r", self.on_abort_seen)
        self._watch(CLR_STOP, "r", lambda: self.put(
            RAW_INTR, self.get(RAW_INTR) & ~(1 << 9)))
        self.on_enable()

    def say(self, call, timeout=60):
        """From the test: call() gives a device something to say, and this
        is over when the system has heard it all"""
        self.stub.interrupt(lambda: (call(), self.wake()))
        return self.quiet(timeout)

    def quiet(self, timeout=60):
        end = time.time() + timeout
        time.sleep(0.1)
        while time.time() < end and self.stub.error is None:
            if not self.watched and not self.stub.wanted:
                return True
            time.sleep(0.02)
        return False

    def deafen(self):
        """From the test: whatever is silent now answers nothing"""
        self.stub.interrupt(self.still)

    def only_off(self, what):
        if self.on:
            self.complaints.append("%s changed while it was on" % what)

    def answers(self):
        """Out of reset and with a clock, where it has registers for that"""
        return not self.resets or (self.get(RESETS) & 3 == 3 and
                                   self.get(CLOCK) & 1)

    def on_enable(self):
        want = bool(self.get(ENABLE) & 1)
        self.put(ENABLE, int(want))         # (the abort bit clears itself)
        if want and not self.answers():
            self.complaints.append("switched on while held in reset")
            return
        if want and not self.on:
            con = self.get(CON)
            if con & 0x41 != 0x41:
                self.complaints.append("not the master (CON %#x)" % con)
            fast = con >> 1 & 3 == 2
            self.shapes.add((400 if fast else 100,
                             self.get(FS_H if fast else SS_H),
                             self.get(FS_L if fast else SS_L),
                             self.get(SDA_HOLD) & 0xFFFF))
        self.on = want
        self.put(ENABLED, int(want))
        self.fifo = []
        self.written, self.reading = b"", None
        self.aborted = self.started = False
        if not want and all(d.calm >= 3 for d in self.devices.values()):
            self.settle()
        else:
            self.show()

    def show(self):
        self.put(RXFLR, len(self.fifo))
        self.put(TXFLR, 0)
        # not full, empty; and something fetched
        self.put(STATUS, 0x06 | (8 if self.fifo else 0))
        self.put(DATA_CMD, self.fifo[0] if self.fifo else 0)

    def on_fetched(self):
        if not self.fifo:
            self.complaints.append("read from an empty queue")
        else:
            self.fifo.pop(0)
        self.show()

    def on_abort_seen(self):
        self.put(RAW_INTR, self.get(RAW_INTR) & ~(1 << 6))
        self.aborted = False

    def abort(self, why):
        self.aborted = True
        self.put(ABORT, why)
        self.put(RAW_INTR, self.get(RAW_INTR) | 1 << 6)
        self.started = False

    def on_command(self):
        cmd = self.get(DATA_CMD)
        if not self.on:
            self.complaints.append("a command while it was off")
        elif not self.aborted:              # after an abort the queue is flushed
            self.command(cmd)
        self.show()

    def command(self, cmd):
        device = self.devices.get(self.get(TAR) & 0x3FF)
        if not self.started:
            self.started = True
            self.written, self.reading = b"", None
            self.transfers += 1
            if device is None or not device.awake():
                self.abort(1)               # nobody took the address
                return
        if cmd & 1 << 8:
            if self.reading is None:
                if self.written and not cmd & 1 << 10:
                    self.complaints.append("turned round without a restart")
                self.reading = device.answer(self.written)
            if len(self.fifo) == DEPTH:
                self.complaints.append("more fetched than there is room for")
            self.fifo.append(self.reading[0] if self.reading else 0)
            self.reading = self.reading[1:]
        else:
            if self.reading is not None:
                self.complaints.append("wrote after reading")
            self.written += bytes([cmd & 0xFF])
        if cmd & 1 << 9:
            if self.reading is None:
                device.told(self.written)
            self.started = False
            self.put(RAW_INTR, self.get(RAW_INTR) | 1 << 9)


class PadDevice:
    """A touchpad at the other end: 'pad' is a hidpad.Pad, or None for
    one that only knows how to be a mouse ('layout' is its descriptor)"""

    DESCRIPTOR, LAYOUT, INPUT, COMMAND, DATA = 0x20, 0x21, 0x24, 0x22, 0x23

    def __init__(self, pad=None, layout=None, vendor=0x04F3, product=0x31A5,
                 longest=None, sleepy=0, power=None):
        self.pad = pad
        self.layout = layout or pad.descriptor
        self.longest = 2 + (longest or pad.length)
        self.ids = vendor, product
        self.queue = []
        self.gap = False
        self.orders = []                    # what it was told, in words
        self.mode = 0
        self.on = False
        self.sleepy = sleepy                # refuses so many times at first
        self.power = power                  # a question: is there any?
        self.silent = False
        self.calm = 0                       # times asked with nothing to say

    # -- the bus side

    def awake(self):
        if self.silent or (self.power and not self.power()):
            return False
        if self.sleepy:
            self.sleepy -= 1
            return False
        return True

    def answer(self, written):
        if not written:
            return self.report()
        self.calm = 0
        reg = int.from_bytes(written[:2], "little")
        if reg == self.DESCRIPTOR:
            return struct.pack(
                "<HHHHHHHHHHHHHI", 30, 0x0100, len(self.layout), self.LAYOUT,
                self.INPUT, self.longest, 0, 0, self.COMMAND, self.DATA,
                self.ids[0], self.ids[1], 1, 0)
        if reg == self.LAYOUT:
            return self.layout
        self.orders.append("read of register %#x" % reg)
        return b""

    def told(self, w):
        self.calm = 0
        if int.from_bytes(w[:2], "little") != self.COMMAND or len(w) < 4:
            self.orders.append("nonsense " + w.hex())
            return
        low, opcode, rest = w[2], w[3], w[4:]
        if opcode == 8:
            self.on = low & 3 == 0
            self.orders.append("power %s" % ("on" if self.on else "off"))
        elif opcode == 1:
            self.queue.clear()
            self.mode = 0
            self.orders.append("reset")
        elif opcode == 3:
            kind, report = low >> 4 & 3, low & 15
            reg, length = struct.unpack_from("<HH", rest)
            body = rest[4:]
            if (kind != 3 or reg != self.DATA or length != len(body) + 2 or
                    not body or body[0] != report):
                self.orders.append("a report that makes no sense: " + w.hex())
                return
            self.orders.append("set %d %s" % (report, body[1:].hex()))
            if self.pad and report == self.pad.MODE:
                self.mode = body[1]
        else:
            self.orders.append("command %d" % opcode)

    def report(self):
        # One at a time, as if they came at the pace it is asked
        if self.gap or not self.queue or not self.on:
            self.calm = 0 if self.queue or not self.on else self.calm + 1
            self.gap = False
            return bytes(self.longest)
        self.calm = 0
        r = self.queue.pop(0)
        self.gap = not r[0] & 0x80
        r = r[1:]
        return struct.pack("<H", len(r) + 2) + r

    # -- the finger's side (called by DesignWare.say)

    def add(self, reports, together=False):
        """Reports to give out, one each time it is asked and then
        nothing once; those of one moment in one go"""
        for i, r in enumerate(reports):
            more = together and i < len(reports) - 1
            self.queue.append(bytes([0x80 if more else 0]) + r)

    def touch(self, frames, buttons=0):
        """Frames of fingers (hidpad's reports()); told only to a system
        that asked for fingers, as a real one would"""
        if self.mode != 3:
            self.orders.append("a finger nobody asked for")
            return
        for f in frames:
            self.add(self.pad.reports(f, buttons), together=True)
