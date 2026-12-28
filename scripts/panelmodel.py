"""A laptop's panel lit by Intel's graphics, for the tests.

QEMU has no such card, but it has a second VGA nobody uses, with sixteen
megabytes of memory where the registers would be. That becomes Intel's: for
as long as the kernel looks for the light its reads of the card's
configuration are answered here (gdbstub.py stops the machine at them), and
the registers of the pulse are words in that memory, put there as the
firmware leaves them and read back to see how bright the screen is.
"""

import re
import struct
import time

from gdbstub import RDI, RSI, symbol

RDX, RCX = 3, 2

CONTROL, PERIOD, DUTY = 0xC8250, 0xC8254, 0xC8258
OPREGION = 0x800000                     # shared with the firmware, there too
OWN_PANEL = 0x80000400


def bar_of(q, slot, n, timeout=60):
    """Where the machine's BIOS put a device's memory"""
    end = time.time() + timeout
    while time.time() < end:
        for bus in q.cmd({"execute": "query-pci"})["return"]:
            for d in bus["devices"]:
                for r in d["regions"] if d["slot"] == slot else ():
                    if r["bar"] == n and r["address"] > 0:
                        return r["address"]
        time.sleep(0.1)
    raise RuntimeError("the BIOS gave the device no address")


class Panel:
    """Broadwell's: the period in the upper half of a word, the duty below"""

    IDS = {0x00: 0x16168086, 0x08: 0x03000009}

    def __init__(self, stub, kernel, base, slot, period=7500, duty=7500):
        self.stub, self.base, self.slot = stub, base, slot
        self.period = period
        self.look = symbol(kernel, "backlight_start")
        self.done = symbol(kernel, "i2cdev_start")
        self.config = symbol(kernel, "pci_config_read")
        self.answered = 0
        area = bytearray(0x200)
        area[:16] = b"IntelGraphicsMem"
        struct.pack_into("<I", area, 0x58, 1)
        stub.physical(True)
        stub.write(base + OPREGION, bytes(area))
        self.put(CONTROL, 0xC0000000)
        self.put(PERIOD, period << 16 | duty)
        stub.physical(False)
        stub.stop_at(self.look, self.on_look)
        stub.stop_at(self.done, self.on_done)

    def put(self, reg, value):
        self.stub.write(self.base + reg, struct.pack("<I", value))

    def on_look(self):
        self.stub.pass_by(self.look)
        self.stub.stop_at(self.config, self.on_config)

    def on_done(self):
        self.stub.pass_by(self.done)
        self.stub.pass_by(self.config)

    def on_config(self):
        bus, slot, func, off = (self.stub.reg(r) & 0xFFFFFFFF
                                for r in (RDI, RSI, RDX, RCX))
        ids = dict(self.IDS)
        ids[0xFC] = self.base + OPREGION
        if (bus, slot, func) == (0, self.slot, 0) and off in ids:
            self.answered += 1
            self.stub.leave(ids[off])
        else:
            self.stub.step_in(self.config)

    # -- from the test, while the machine runs

    def word(self, q, reg):
        out = q.hmp("xp /1xw 0x%x" % (self.base + reg))["return"]
        return int(re.search(r": 0x([0-9a-f]+)", out).group(1), 16)

    def lit(self, q):
        """How much of the period, in thousandths"""
        both = self.word(q, PERIOD)
        if both >> 16 != self.period:
            return "the period is %d" % (both >> 16)
        return round((both & 0xFFFF) * 1000 / self.period)
