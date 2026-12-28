"""A precision touchpad, for the tests: its report descriptor and its
reports, made by hand from Microsoft's "Windows Precision Touchpad
Implementation Guide" - which is what kernel/rust/touchpad.rs has to
read off a real one - in the few layouts makers use.
"""

import struct


def item(tag, value, size=None):
    """One short item of a descriptor"""
    if size is None:
        size = 0 if value is None else 1 if -128 <= value < 128 else \
            2 if -32768 <= value < 32768 else 4
        # an unsigned number that would read back negative takes the next
        # size, except where nobody minds the sign (usages, sizes)
    code = {0: 0, 1: 1, 2: 2, 4: 3}[size]
    data = b"" if value is None else (value & (1 << 8 * size) - 1).to_bytes(size, "little")
    return bytes([tag << 2 | code]) + data


# tag << 2 | type, HID 1.11, 6.2.2
INPUT, OUTPUT, FEATURE, COLLECTION, END = 0x20, 0x24, 0x2C, 0x28, 0x30
PAGE, LMIN, LMAX, PMIN, PMAX, EXP, UNIT, SIZE, ID, COUNT, PUSH, POP = (
    0x01, 0x05, 0x09, 0x0D, 0x11, 0x15, 0x19, 0x1D, 0x21, 0x25, 0x29, 0x2D)
USAGE, UMIN, UMAX = 0x02, 0x06, 0x0A

CM, INCH = 0x11, 0x13


class Pad:
    """'fingers' to a report, 'points' across and down, 'size' in
    hundredths of 'unit' (None: the pad does not say)"""

    REPORT, MODE, SWITCHES = 4, 3, 5

    def __init__(self, fingers=5, points=(3200, 2200), size=(1050, 700),
                 unit=CM, mouse=True, ids=True, confidence=True):
        self.fingers = fingers
        self.points = points
        self.ids = ids
        d = b""
        if mouse:
            # what it pretends to be until it is asked for more
            d += (item(PAGE, 1) + item(USAGE, 2) + item(COLLECTION, 1) +
                  item(ID, 2) + item(USAGE, 1) + item(COLLECTION, 0) +
                  item(PAGE, 9) + item(UMIN, 1) + item(UMAX, 2) +
                  item(LMIN, 0) + item(LMAX, 1) + item(SIZE, 1) +
                  item(COUNT, 2) + item(INPUT, 2) + item(COUNT, 6) +
                  item(INPUT, 3) + item(PAGE, 1) + item(USAGE, 0x30) +
                  item(USAGE, 0x31) + item(LMIN, -127) + item(LMAX, 127) +
                  item(SIZE, 8) + item(COUNT, 2) + item(INPUT, 6) +
                  item(END, None) + item(END, None))
        d += item(PAGE, 0x0D) + item(USAGE, 5) + item(COLLECTION, 1)
        if ids:
            d += item(ID, self.REPORT)
        for _ in range(fingers):
            d += (item(PAGE, 0x0D) + item(USAGE, 0x22) + item(COLLECTION, 2) +
                  item(LMIN, 0) + item(LMAX, 1) + item(SIZE, 1))
            if confidence:
                d += item(USAGE, 0x47) + item(USAGE, 0x42) + item(COUNT, 2)
            else:
                d += item(USAGE, 0x42) + item(COUNT, 1)
            d += (item(INPUT, 2) + item(COUNT, 2 if confidence else 3) +
                  item(INPUT, 3) +
                  item(USAGE, 0x51) + item(LMAX, 15) + item(SIZE, 4) +
                  item(COUNT, 1) + item(INPUT, 2) +
                  item(PAGE, 1) + item(SIZE, 16))
            if size:
                d += item(EXP, 0x0E) + item(UNIT, unit)
            for usage, points_, length in ((0x30, points[0], size and size[0]),
                                           (0x31, points[1], size and size[1])):
                d += item(LMAX, points_, 2)
                if size:
                    d += item(PMIN, 0) + item(PMAX, length, 2)
                d += item(USAGE, usage) + item(INPUT, 2)
            d += item(PMIN, 0) + item(PMAX, 0) + item(UNIT, 0) + item(EXP, 0)
            d += item(END, None)
        d += (item(PAGE, 0x0D) + item(USAGE, 0x56) + item(LMAX, 0xFFFF, 4) +
              item(SIZE, 16) + item(COUNT, 1) + item(INPUT, 2) +   # time
              item(USAGE, 0x54) + item(LMAX, 127) + item(SIZE, 8) +
              item(INPUT, 2) +                                     # how many
              item(PAGE, 9) + item(UMIN, 1) + item(UMAX, 3) + item(LMAX, 1) +
              item(SIZE, 1) + item(COUNT, 3) + item(INPUT, 2) +
              item(COUNT, 5) + item(INPUT, 3))
        if ids:
            d += (item(PAGE, 0x0D) + item(USAGE, 0x55) + item(ID, 6) +
                  item(LMAX, 15) + item(SIZE, 8) + item(COUNT, 1) +
                  item(FEATURE, 2))
        d += item(END, None)
        if ids:
            d += (item(PAGE, 0x0D) + item(USAGE, 0x0E) + item(COLLECTION, 1) +
                  item(ID, self.MODE) + item(USAGE, 0x22) + item(COLLECTION, 2) +
                  item(USAGE, 0x52) + item(LMAX, 10) + item(SIZE, 8) +
                  item(COUNT, 1) + item(FEATURE, 2) + item(END, None) +
                  item(USAGE, 0x22) + item(COLLECTION, 0) +
                  item(ID, self.SWITCHES) + item(USAGE, 0x57) +
                  item(USAGE, 0x58) + item(LMAX, 1) + item(SIZE, 1) +
                  item(COUNT, 2) + item(FEATURE, 2) + item(COUNT, 6) +
                  item(FEATURE, 3) + item(END, None) + item(END, None))
        self.descriptor = d
        self.length = int(ids) + 5 * fingers + 4

    def reports(self, fingers, buttons=0, stamp=0):
        """'fingers' is a list of (number, x, y) or (number, x, y, state)
        in points; state 3 is a finger, 1 one the pad has no confidence
        in, 2 one just lifted. As many reports as it takes: the first says
        how many there are, the others 0."""
        out = []
        rest = list(fingers)
        first = True
        while rest or first:
            now, rest = rest[:self.fingers], rest[self.fingers:]
            r = bytes([self.REPORT]) if self.ids else b""
            for k in range(self.fingers):
                if k < len(now):
                    n, x, y, *state = now[k]
                    state = state[0] if state else 3
                    # confidence in bit 0, the tip in bit 1
                    bits = {3: 3, 1: 2, 2: 1}[state]
                    r += struct.pack("<BHH", bits | n << 4, x, y)
                else:
                    r += bytes(5)
            r += struct.pack("<HBB", stamp & 0xFFFF,
                             len(fingers) if first else 0, buttons)
            out.append(r)
            first = False
        return out
