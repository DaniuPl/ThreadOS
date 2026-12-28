"""A laptop's embedded controller, for the tests, as chapter 12 of the ACPI
specification has it: two ports, 256 bytes and events with a number.

QEMU has no such thing. The kernel reads and writes the two ports in two
functions of its own (kernel/ec.c), and gdbstub.py stops the machine there:
the model says what the port holds, and the machine goes on.

    ec = Ec(stub, KERNEL)
    ec.ram[0x20] = 73
    ec.say(0x25)                      # an event, until all is quiet again

Between two calls of say() the machine runs undisturbed, with nobody at the
ports; a key sent to a machine that stands still would be lost.
"""

import time

from gdbstub import RDI, RSI, symbol

DATA, COMMAND = 0x62, 0x66
OUT, IN, BURST, EVENT = 0x01, 0x02, 0x10, 0x20


class Ec:
    def __init__(self, stub, kernel, ram=None, slow=3, held=None, wide=()):
        self.stub = stub
        self.places = (symbol(kernel, "ec_port_in"),
                       symbol(kernel, "ec_port_out"))
        self.ram = bytearray(ram or 256)
        self.slow = slow                    # looks until it has moved on
        self.held = held                    # the global lock is ours?
        self.wide = wide                    # bytes that are half a number
        self.events = []
        self.asked = 0
        self.complaints = []                # what the specification forbids
        self.reads, self.writes, self.queries = [], [], []
        self.touched = time.time()
        self.taking = 0                     # looks until IN is clear
        self.making = 0                     # looks until OUT is set
        self.output = None
        self.burst = False
        self.command = None
        self.address = None
        self.lost = 0                       # bytes read to keep quiet about
        self.there = False

    # -- there or not

    def wake(self):
        if not self.there:
            self.stub.stop_at(self.places[0], self.on_in)
            self.stub.stop_at(self.places[1], self.on_out)
            self.there = True

    def rest(self):
        if self.there:
            self.stub.pass_by(self.places[0])
            self.stub.pass_by(self.places[1])
            self.there = False

    def say(self, *events, timeout=60, more=lambda: False):
        """From the test: these events, and back when the system has asked
        for them all, done what the firmware's methods say, and asked
        nothing for a second - or for as long as more() wants"""
        self.start(*events)
        return self.quiet(timeout, more)

    def start(self, *events):
        """say() without waiting: quiet() is to be called some time"""
        self.touched = time.time() + 1
        self.stub.interrupt(lambda: (self.events.extend(events), self.wake()))

    def quiet(self, timeout=60, more=lambda: False):
        end = time.time() + timeout
        ok = True
        while (self.events or time.time() - self.touched < 1 or more()):
            if time.time() > end or self.stub.error:
                ok = False
                break
            time.sleep(0.05)
        done = []
        self.stub.interrupt(lambda: (self.rest(), done.append(1)))
        while not done and time.time() < end + 10 and not self.stub.error:
            time.sleep(0.02)
        return ok

    # -- the ports

    def wrong(self, what):
        self.complaints.append(what)

    def on_in(self):
        port = self.stub.reg(RDI) & 0xFFFF
        if port == COMMAND:
            value = ((OUT if self.output is not None and not self.making
                      else 0) | (IN if self.taking else 0) |
                     (BURST if self.burst else 0) |
                     (EVENT if self.events else 0))
            self.taking = max(0, self.taking - 1)
            if not self.taking:
                self.making = max(0, self.making - 1)
            if self.command is not None or value & ~EVENT:
                self.touched = time.time()
        elif port == DATA:
            if self.output is None or self.making:
                self.wrong("the data port read with nothing in it")
            value, self.output = self.output or 0, None
        else:
            self.wrong("port %x read" % port)
            value = 0xFF
        self.stub.leave(value)

    def answer(self, value):
        if self.lost and self.command == 0x80:
            self.lost -= 1
        else:
            self.output, self.making = value, self.slow
        self.command = None

    def on_out(self):
        port, value = self.stub.reg(RDI) & 0xFFFF, self.stub.reg(RSI) & 0xFF
        self.touched = time.time()
        if self.taking:
            self.wrong("%02x written to port %x before the last byte was "
                       "taken" % (value, port))
        if self.output is not None:
            self.wrong("%02x written to port %x with an answer waiting"
                       % (value, port))
        if self.held and not self.held():
            self.wrong("used without the global lock")
        self.taking = self.slow
        if port == COMMAND:
            self.command, self.address = value, None
            self.asked += 1
            if value == 0x82:
                self.burst = True
                self.answer(0x90)
            elif value == 0x83:
                self.burst, self.command = False, None
            elif value == 0x84:
                what = self.events.pop(0) if self.events else 0
                self.queries.append(what)
                self.answer(what)
            elif value not in (0x80, 0x81):
                self.wrong("no command %02x" % value)
        elif port != DATA or self.command not in (0x80, 0x81):
            self.wrong("%02x written to port %x for no reason"
                       % (value, port))
        elif self.address is None:
            self.address = value
            if self.command == 0x80:
                self.reads.append(value)
                if value in self.wide and not self.burst:
                    self.wrong("half of the number at %02x read, and time "
                               "to change it before the other" % value)
                self.answer(self.ram[value])
        else:
            self.ram[self.address] = value
            self.writes.append((self.address, value))
            self.command = None
        self.stub.leave()
