#!/usr/bin/env python3
"""ThreadOS smoke test: a laptop's touchpad on I2C.

Nearly every laptop since 2013 has its touchpad on an I2C bus, where
nothing can be found by looking: the firmware's AML says what is there.
No QEMU has such a bus, controller or touchpad, so the test brings its
own: an SSDT compiled by Intel's iasl, and behind the registers it points
at a model of the DesignWare controller and of a "HID over I2C" device
(scripts/i2cmodel.py, each written from its documentation), woken through
QEMU's debugger's port whenever the kernel touches a register
(scripts/gdbstub.py). The kernel is the one that ships, and does not know.

  what fingers mean (kernel/rust/touchpad.rs, on the host): the movement
  for a movement of the finger on pads that count and measure it
  differently, taps, double taps, dragging, scrolling, the corner, palms,
  a hand that types

  a precision touchpad whose controller only the AML knows, held in
  reset and without power until the driver sees to both, asleep when it
  is first asked: it is found, told to report fingers, and moves the
  pointer by exactly what the finger moved; a tap, two fingers sliding
  and two tapping reach a window; three fingers come in two reports; it
  dies and comes back; and the driver breaks none of the controller's
  rules on the way

  a pad on a controller that is a PCI device, which only knows how to be
  a mouse: that is what it is taken for

Run on its own or through scripts/run_tests.py.
"""

import mmap
import os
import re
import shutil
import struct
import subprocess
import sys
import tempfile
import time

sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
from ptest import *          # noqa: F401,F403
from ptest import check, summary, no64
from gdbstub import GdbStub
from hidpad import Pad, INCH, item, PAGE, USAGE, COLLECTION, END, ID, UMIN, \
    UMAX, LMIN, LMAX, SIZE, COUNT, INPUT
import i2cmodel

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(
    os.path.abspath(__file__))))

# --- what fingers mean, on the host ----------------------------------------


class Hand:
    """Fingers over time, and what the pointer was told of it"""

    def __init__(self, binary, work, pad):
        self.binary, self.work, self.pad = binary, work, pad
        self.data = struct.pack("<H", len(pad.descriptor)) + pad.descriptor
        self.now = 1000
        self.key = -10 ** 6                  # when a key was last pressed

    def frame(self, fingers, buttons=0, ms=10):
        for r in self.pad.reports(fingers, buttons, self.now * 10):
            self.data += struct.pack("<IIH", self.now, self.now - self.key,
                                     len(r)) + r
        self.now += ms

    def wait(self, ms):
        for _ in range(ms // 10):
            self.data += struct.pack("<IIH", self.now, self.now - self.key, 0)
            self.now += 10

    def tap(self, *at, ms=60):
        """Fingers put down at these places and lifted"""
        for _ in range(ms // 10):
            self.frame([(i, x, y) for i, (x, y) in enumerate(at)])
        self.frame([])

    def slide(self, start, step, n, others=()):
        x, y = start
        for k in range(n):
            self.frame([(0, int(x + k * step[0]), int(y + k * step[1]))] +
                       [(i + 1, a + k * step[0], b + k * step[1])
                        for i, (a, b) in enumerate(others)])

    def acts(self):
        """[(when, dx, dy, buttons, wheel)]"""
        path = os.path.join(self.work, "hand")
        with open(path, "wb") as fh:
            fh.write(self.data)
        out = subprocess.run([self.binary, path], capture_output=True,
                             text=True)
        self.said = out.stdout.splitlines()
        self.head = [ln for ln in self.said if ln[:1].isalpha()]
        if out.returncode:
            raise RuntimeError(out.stderr)
        return [tuple(int(v) for v in ln.split()) for ln in self.said
                if ln[:1].isdigit()]


def moved(acts):
    return sum(a[1] for a in acts), sum(a[2] for a in acts)


def presses(acts):
    """The buttons as they changed, without the times between"""
    out = []
    for a in acts:
        if not out or out[-1] != a[3]:
            out.append(a[3])
    return out


def on_the_host(work):
    print("--- what fingers mean ---")
    binary = os.path.join(work, "touchpad")
    r = subprocess.run(["rustc", "--edition", "2021", "-O",
                        "-C", "overflow-checks=on", "-o", binary,
                        os.path.join(ROOT, "tests", "hw", "touchpad_host.rs")],
                       capture_output=True, text=True)
    check("touchpad.rs builds on the host %s" % r.stderr[-300:],
          r.returncode == 0)
    if r.returncode:
        return

    def hand(**pad):
        return Hand(binary, work, Pad(**pad))

    # The same pad, 100 by 70 mm, described by four makers
    kinds = [("in centimetres", dict(points=(2000, 1400), size=(1000, 700))),
             ("in inches, twice the points",
              dict(points=(4000, 2800), size=(394, 276), unit=INCH)),
             ("that does not say", dict(points=(2000, 1400), size=None)),
             ("without report ids, a finger to a report",
              dict(points=(2000, 1400), size=(1000, 700), ids=False,
                   mouse=False, fingers=1, confidence=False))]
    for name, kind in kinds:
        h = hand(**kind)
        per_mm = kind["points"][0] // 100
        # 0.2 mm in 10 ms: slow, where a millimetre is 9 points
        h.slide((10 * per_mm, 10 * per_mm), (per_mm // 5, 0), 55)
        dx, dy = moved(h.acts())
        # 54 steps make 10.8 mm; the first five are within the slop or
        # end it
        check("a pad %s: %s; 9.8 mm to the right are %d, %d" % (
            name, h.head[0], dx, dy), abs(dx - 88) <= 2 and dy == 0)
        want = [] if kind.get("ids") is False else ["set 3 03", "set 5 03"]
        check("... and it is told to report fingers: %s" % h.head[1:-1],
              h.head[1:-1] == want)

    # 79 mm to the right and 38 up, in 4.8 s and in 0.24 s
    h = hand()
    h.slide((200, 1500), (5, -2.5), 481)
    slow = moved(h.acts())
    h = hand()
    h.slide((200, 1500), (100, -50), 25)
    fast = moved(h.acts())
    check("the same way done fast goes further: %s, %s" % (slow, fast),
          2.4 < fast[0] / slow[0] < 3.2)
    check("... in the same direction, on a pad whose points are not square",
          all(abs(m[1] / m[0] + (50 * 70 / 2200) / (100 * 105 / 3200)) < 0.02
              for m in (slow, fast)))

    h = hand()
    h.tap((1000, 1000))
    h.wait(400)
    a = h.acts()
    check("a tap is a click: %s" % a, presses(a) == [1, 0] and
          moved(a) == (0, 0))
    h = hand()
    h.tap((1000, 1000), ms=400)
    h.wait(400)
    check("a finger that stays is none", h.acts() == [])
    h = hand()
    h.tap((1000, 1000))
    h.wait(70)
    h.tap((1010, 990))
    h.wait(400)
    a = presses(h.acts())
    check("two taps are a double click: %s" % a, a == [1, 0, 1, 0])
    h = hand()
    h.tap((1000, 1000))
    h.wait(70)
    h.slide((1000, 1000), (6, 0), 40)
    during = h.now
    h.frame([])
    h.wait(400)
    a = h.acts()
    drag = [x for x in a if x[1]]
    check("a tap and then a slide drags: %d movements, held %s"
          % (len(drag), presses(a)),
          len(drag) > 20 and all(x[3] == 1 for x in drag) and
          presses(a) == [1, 0] and a[-1][0] >= during)

    for n, button in ((2, 2), (3, 4)):
        h = hand()
        h.tap(*[(800 + 400 * k, 1000) for k in range(n)])
        h.wait(400)
        a = presses(h.acts())
        check("%d fingers tapping are button %d: %s" % (n, button, a),
              a == [button, 0])

    for name, step, sign in (("down", 25, -1), ("up", -25, 1)):
        h = hand()
        h.slide((1000, 1100), (0, step), 40, others=[(1500, 1100)])
        h.frame([])
        h.wait(400)
        a = h.acts()
        turned = sum(x[4] for x in a)
        # 39 steps of 0.8 mm are 31 mm, and a notch is 4
        check("two fingers sliding %s turn the wheel by %d and do nothing "
              "else" % (name, turned), turned == sign * 7 and
              moved(a) == (0, 0) and presses(a) == [0])
    h = hand()
    h.slide((1000, 500), (0, 25), 20, others=[(1500, 500)])
    # one finger a little before the other, somewhere else
    h.frame([(1, 1500, 1000)])
    h.frame([(1, 1504, 1003)])
    h.frame([])
    h.wait(300)
    a = h.acts()
    check("lifted one after the other they leave the pointer alone (%s, %s)"
          % (moved(a), presses(a)), moved(a) == (0, 0) and
          presses(a) == [0])

    for name, at, button in (("in the middle", [(1600, 900)], 1),
                             ("in the right corner", [(2900, 2100)], 2),
                             ("in the left corner", [(300, 2100)], 1),
                             ("with two fingers", [(900, 900), (1500, 900)],
                              2)):
        h = hand()
        fingers = [(i, x, y) for i, (x, y) in enumerate(at)]
        for b in (0, 0, 1, 1, 1, 0, 0):
            h.frame(fingers, buttons=b)
        h.frame([])
        h.wait(300)
        a = presses(h.acts())
        check("the pad pressed %s is button %d: %s" % (name, button, a),
              a == [button, 0])

    h = hand()
    for k in range(40):
        h.frame([(0, 3000, 500 + 20 * k, 1)])    # no confidence in it
    h.frame([])
    h.wait(300)
    check("the side of a hand does nothing", h.acts() == [])
    h = hand()
    for k in range(40):
        h.frame([(0, 3000, 500 + 20 * k, 1), (1, 1000 + 4 * k, 900)])
    a = h.acts()
    check("... and does not keep a finger from pointing: %s" % (moved(a),),
          moved(a)[0] > 20 and moved(a)[1] == 0 and all(
              x[4] == 0 for x in a))

    h = hand()
    h.key = h.now
    h.tap((1000, 1000))
    h.wait(600)
    check("a touch while typing is no tap", h.acts() == [])
    h = hand()
    h.key = h.now
    h.slide((500, 1000), (5, 0), 100)            # a second of it
    h.frame([])
    h.wait(300)
    a = h.acts()
    check("... but a finger that stays on points once the keys are quiet: "
          "%s from %s" % (moved(a), a[0][0] if a else None),
          a and a[0][0] >= 1400 and moved(a)[0] > 60 and
          presses(a) == [0])

    h = hand(fingers=2)
    h.tap((800, 1000), (1200, 1000), (1600, 1000))
    h.wait(400)
    a = presses(h.acts())
    check("three fingers in reports of two are three: %s" % a, a == [4, 0])


# --- the machine -----------------------------------------------------------

SLOT = 0x10                  # where the "controller" sits on the PCI bus

# The controller of a laptop from 2014: at an address only its _CRS
# knows. (Here it asks the PCI device lending the memory.) POWR is the
# touchpad's supply, whose switch is one more word of that memory.
ACPI_SSDT = """
DefinitionBlock ("", "SSDT", 2, "THREAD", "TOUCHPAD", 1)
{
    External (\\_SB.PCI0, DeviceObj)
    Scope (\\_SB.PCI0)
    {
        Device (SHM0)
        {
            Name (_ADR, 0x00%02X0000)
            OperationRegion (CFG, PCI_Config, 0x18, 0x04)
            Field (CFG, DWordAcc, NoLock, Preserve) { BARL, 32 }
        }
        PowerResource (POWR, 0, 0)
        {
            Method (_STA) { Return (One) }
            Method (_ON, 0, Serialized)
            {
                OperationRegion (SWI, SystemMemory,
                                 (^^SHM0.BARL & 0xFFFFFFF0) + 0x2000, 0x04)
                Field (SWI, DWordAcc, NoLock, Preserve) { SUPP, 32 }
                SUPP = One
            }
            Method (_OFF) { }
        }
        Device (I2C1)
        {
            Name (_HID, "INT33C3")
            Name (_UID, One)
            Name (FMCN, Package () { 0x48, 0xA0, 0x09 })
            Method (_CRS, 0, Serialized)
            {
                Name (RBUF, ResourceTemplate ()
                {
                    Memory32Fixed (ReadWrite, 0, 0x1000, BAR0)
                })
                CreateDWordField (RBUF, BAR0._BAS, BASE)
                BASE = ^^SHM0.BARL & 0xFFFFFFF0
                Return (RBUF)
            }
            Device (TPD0)
            {
                Name (_HID, "ELAN0501")
                Name (_CID, "PNP0C50")
                Name (_UID, One)
                Name (_PR0, Package () { POWR })
                Method (_STA) { Return (0x0F) }
                Method (_DSM, 4, Serialized)
                {
                    If (Arg0 == ToUUID ("3cdff6f7-4267-4555-ad05-b30a3d8938de"))
                    {
                        If (Arg2 == Zero) { Return (Buffer () { 0x03 }) }
                        If (Arg2 == One) { Return (0x20) }
                    }
                    Return (Buffer () { 0x00 })
                }
                Name (_CRS, ResourceTemplate ()
                {
                    I2cSerialBusV2 (0x0015, ControllerInitiated, 400000,
                        AddressingMode7Bit, "\\\\_SB.PCI0.I2C1", 0x00,
                        ResourceConsumer, , Exclusive, )
                    GpioInt (Level, ActiveLow, Shared, PullUp, 0x0000,
                        "\\\\_SB.PCI0.I2C1", 0x00, ResourceConsumer, , )
                        { 0x0037 }
                })
            }
        }
    }
}
""" % SLOT

# One from 2018: a function of the chipset on PCI, and the device's
# AML in the way another maker writes it
PCI_SSDT = """
DefinitionBlock ("", "SSDT", 2, "THREAD", "TOUCHPAD", 1)
{
    External (\\_SB.PCI0, DeviceObj)
    Scope (\\_SB.PCI0)
    {
        Device (I2C0) { Name (_ADR, 0x00%02X0000) }
        Scope (I2C0)
        {
            // for the board's other model: no touch screen on this one
            Device (TCS0)
            {
                Name (_HID, "WCOM0001")
                Name (_CID, "PNP0C50")
                Method (_STA) { Return (Zero) }
            }
            Device (ETPD)
            {
                Name (_HID, "SYNA0001")
                Name (_CID, "PNP0C50")
                Method (_CRS, 0, Serialized)
                {
                    Name (SBFB, ResourceTemplate ()
                    {
                        I2cSerialBusV2 (0x0000, ControllerInitiated, 100000,
                            AddressingMode7Bit, "^^I2C0", 0x00,
                            ResourceConsumer, ADDR, Exclusive, )
                    })
                    CreateWordField (SBFB, ADDR._ADR, SADR)
                    SADR = 0x2C
                    Return (SBFB)
                }
                Method (_DSM, 4, Serialized) { Return (0x20) }
            }
        }
    }
}
""" % SLOT


def compile_ssdt(work, name, asl):
    src = os.path.join(work, name + ".asl")
    with open(src, "w") as fh:
        fh.write(asl)
    out = subprocess.run(["iasl", "-p", os.path.join(work, name), src],
                         capture_output=True, text=True)
    aml = os.path.join(work, name + ".aml")
    if out.returncode or not os.path.exists(aml):
        print(out.stdout + out.stderr)
        return None
    return aml


def bar_of(q, slot, n, timeout=60):
    """Where the machine's BIOS put a device's memory"""
    end = time.time() + timeout
    while time.time() < end:
        for bus in q.cmd({"execute": "query-pci"})["return"]:
            for d in bus["devices"]:
                if d["slot"] != slot:
                    continue
                for r in d["regions"]:
                    if r["bar"] == n and r["address"] > 0:
                        return r["address"]
        time.sleep(0.1)
    raise RuntimeError("the BIOS gave the device no address")


def line_with(q, text, timeout=60):
    """The whole line of the log with 'text' in it, '' if it never came"""
    end = time.time() + timeout
    while time.time() < end:
        for ln in q.serial().replace("\r", "").split("\n")[:-1]:
            if text in ln:
                return ln.replace("thread64> ", "").strip()
        time.sleep(0.2)
    return ""


def where(q):
    out = q.command("mouse", "wheel=", timeout=20)
    m = re.search(r"mouse: x=(\d+) y=(\d+)", out)
    return (int(m.group(1)), int(m.group(2))) if m else None


class Window:
    """What user64/wininput.c's window hears"""

    def __init__(self, q):
        self.q = q
        self.mark()

    def mark(self):
        self.since = len(self.q.serial())

    def heard(self, want, timeout=20):
        """Until an event like 'want' has come; all that came"""
        end = time.time() + timeout
        while True:
            got = re.findall(r"\[wininput\] ([^\r\n]*)\n",
                             self.q.serial()[self.since:].replace("\r", ""))
            if any(re.match(want, g) for g in got) or time.time() > end:
                return got
            time.sleep(0.1)

    def buttons(self, last):
        """The buttons it heard of until this one: 129 is the left going
        down and 1 coming up, 130 and 2 the right, then where"""
        return [g[7:] for g in self.heard("button %s " % last)
                if g.startswith("button")]


def frames(start, step, n, others=()):
    x, y = start
    return [[(0, x + k * step[0], y + k * step[1])] +
            [(i + 1, a + k * step[0], b + k * step[1])
             for i, (a, b) in enumerate(others)] for k in range(n)]


def precision(work):
    print("--- a precision touchpad, by the firmware's word alone ---")
    aml = compile_ssdt(work, "acpi", ACPI_SSDT)
    check("iasl compiles the firmware's description", aml is not None)
    if not aml:
        return
    size = 64 * 1024
    shm = os.path.join(work, "regs")
    with open(shm, "wb") as fh:
        fh.truncate(size)
    fd = os.open(shm, os.O_RDWR)
    mem = mmap.mmap(fd, size)

    def get(off):
        return struct.unpack_from("<I", mem, off)[0]

    def put(off, v):
        struct.pack_into("<I", mem, off, v)

    pad = Pad(fingers=2, points=(2000, 1400), size=(1000, 700))
    dev = i2cmodel.PadDevice(pad, sleepy=2, power=lambda: get(0x2000) == 1)
    dw = i2cmodel.DesignWare(get, put, {0x15: dev}, resets=True)
    gdb = os.path.join(work, "gdb")
    disk = os.path.join(work, "disk.img")
    with open(disk, "wb") as fh:
        fh.truncate(16 * 1024 * 1024)
    q = Qemu(KERNEL, INITRD, disk, serial=os.path.join(work, "acpi.log"),
             devices=["-acpitable", "file=" + aml,
                      "-object", "memory-backend-file,id=regs,share=on,"
                      "size=%d,mem-path=%s" % (size, shm),
                      "-device", "ivshmem-plain,memdev=regs,addr=%x" % SLOT,
                      "-gdb", "unix:%s,server=on,wait=off" % gdb])
    try:
        base = bar_of(q, SLOT, 2)
        stub = GdbStub(gdb)
        dw.attach(stub, base)
        stub.run()
        # (before any key is sent: see gdbstub.py)
        said = line_with(q, "is a touchpad", 90)
        dw.quiet()
        check("the touchpad is found and speaks (%s)" % said,
              said == "[ OK ] I2C: 04f3:31a5 at 0x15 is a touchpad")
        if not said:
            return                  # nothing to put a finger on
        check("... 100 by 70 mm of it",
              line_with(q, "100 by 70 mm", 10) != "")
        check("it was woken, reset and told to report fingers: %s"
              % dev.orders, [o for o in dev.orders if o != "power on"] ==
              ["reset", "set 3 03", "set 5 03"] and
              dev.orders[0] == "power on")
        check("the bus runs as the firmware measured it: %s" % dw.shapes,
              dw.shapes == {(400, 0x48, 0xA0, 9)})

        check("the desktop came up", q.wait_desktop())
        q.mouse_home()
        q.mouse_goto(q.size()[0] - 60, q.size()[1] // 2)
        q.click_desktop()
        out = q.command("devices", "i2c 21", timeout=30, line=True)
        ln = [x.strip() for x in out.splitlines() if "i2c 21" in x]
        check("the list of devices has it: %s" % ln, ln ==
              ["i2c 21  04f3:31a5  Elan touchpad - working (i2chid)"])

        # 0.2 mm a report: 9 points to the millimetre. The first report
        # is where the finger is put down; four more are within the slop
        # and the fifth ends it (kernel/rust/touchpad.rs)
        q.mouse_home()
        q.mouse_goto(300, 200)
        before = where(q)
        dw.say(lambda: dev.touch(frames((400, 400), (4, 0), 55) + [[]]))
        after = where(q)
        check("9.8 mm of finger to the right: %s, then %s" % (before, after),
              before == (300, 200) and after == (388, 200))
        dw.say(lambda: dev.touch(frames((1500, 1000), (-4, -4), 55) + [[]]))
        after = where(q)
        check("... and back, and up: %s" % (after,), after == (300, 112))

        # A window hears it as it hears a mouse
        q.command("run wininput", "[wininput] ready", timeout=40)
        box = None
        end = time.time() + 20
        while box is None and time.time() < end:
            w, h, at = q.screen_raw()
            found = [(x, y) for y in range(0, h, 4) for x in range(0, w, 4)
                     if at(x, y) == (0x30, 0x6C, 0x9A)]
            if len(found) > 1500:
                box = min(x for x, _ in found), min(y for _, y in found)
        check("a window that says what it hears", box is not None)
        if not box:
            return
        q.mouse_home()               # (the touchpad moved it since)
        q.mouse_goto(box[0] + 100, box[1] + 60)
        time.sleep(0.5)
        w = Window(q)
        dw.say(lambda: dev.touch([[(3, 800, 700)]] * 4 + [[]]))
        got = w.buttons("1")
        check("a tap is a click there: %s" % got, len(got) == 2 and
              got[0].startswith("129 ") and got[1].startswith("1 ") and
              got[0].split()[1:] == got[1].split()[1:])
        w.mark()
        dw.say(lambda: dev.touch(
            [[(3, 800, 700), (4, 1200, 700)]] * 4 + [[]]))
        got = [g.split()[0] for g in w.buttons("2")]
        check("two fingers tapping are the right button: %s" % got,
              got == ["130", "2"])
        q.sendkey("esc")
        # Three fingers take this pad two reports: a system that lost the
        # second would take them for two
        time.sleep(1)
        w.mark()
        dw.say(lambda: dev.touch(
            [[(3, 600, 700), (4, 1000, 700), (5, 1400, 700)]] * 4 + [[]]))
        got = [g.split()[0] for g in w.buttons("4")]
        check("three are the middle one: %s" % got, got == ["132", "4"])

        # The hand that types brushes the pad. (Several tries: a busy
        # host can take longer over the tap than the pad is ignored for.)
        for _ in range(4):
            time.sleep(1)
            w.mark()
            q.hmp("sendkey a")
            dw.say(lambda: dev.touch([[(3, 800, 700)]] * 4 + [[]]))
            time.sleep(1)
            dw.say(lambda: dev.touch([[(3, 800, 700)]] * 4 + [[]]))
            w.heard("button 1 ")
            time.sleep(0.5)
            got = [g.split()[0] for g in w.buttons("1")]
            if len(got) == 2:
                break
        check("a tap right after a key is not one, a second later it is: %s"
              % got, got == ["129", "1"])

        # The device dies with the pad held down, and comes back
        w.mark()
        dw.say(lambda: dev.touch([[(6, 700, 700)]] * 3, buttons=1))
        got = [g.split()[0] for g in w.buttons("129")]
        check("the pad pressed is held (%s)" % got, got == ["129"])
        w.mark()
        told = len(dev.orders)
        dev.silent = True
        dw.deafen()
        said = line_with(q, "it is started again", 60)
        check("a touchpad that stops answering is noticed (%s)" % said,
              "0x15" in said)
        got = [g.split()[0] for g in w.buttons("1")]
        check("... and lets go of what it held (%s)" % got, got == ["1"])

        def back():
            dev.silent = False
        dw.say(back)
        check("... and is set up anew once it is back: %s"
              % dev.orders[told:], "reset" in dev.orders[told:] and
              "set 3 03" in dev.orders[told:])
        q.mouse_home()
        q.mouse_goto(box[0] + 40, box[1] + 60)
        time.sleep(0.5)
        w.mark()
        dw.say(lambda: dev.touch(frames((400, 400), (4, 0), 30) + [[]]))
        got = [g for g in w.heard("move") if g.startswith("move")]
        check("... and points again: %s" % got[-1:], bool(got))

        check("no rule of the controller's was broken in %d transfers (%d "
              "stops): %s" % (dw.transfers, stub.stops, dw.complaints[:5]),
              dw.transfers > 100 and not dw.complaints)
        check("the model had no accident of its own: %s" % stub.error,
              stub.error is None)
    finally:
        q.close()
        mem.close()
        os.close(fd)


# A pad that never heard of fingers: three buttons, X, Y and a wheel
MOUSE = (item(PAGE, 1) + item(USAGE, 2) + item(COLLECTION, 1) +
         item(ID, 1) + item(USAGE, 1) + item(COLLECTION, 0) +
         item(PAGE, 9) + item(UMIN, 1) + item(UMAX, 3) + item(LMIN, 0) +
         item(LMAX, 1) + item(SIZE, 1) + item(COUNT, 3) + item(INPUT, 2) +
         item(COUNT, 5) + item(INPUT, 3) + item(PAGE, 1) +
         item(USAGE, 0x30) + item(USAGE, 0x31) + item(USAGE, 0x38) +
         item(LMIN, -127) + item(LMAX, 127) + item(SIZE, 8) +
         item(COUNT, 3) + item(INPUT, 6) + item(END, None) + item(END, None))


def on_pci(work):
    print("--- a touchpad that is a mouse, on a controller on PCI ---")
    aml = compile_ssdt(work, "pci", PCI_SSDT)
    check("iasl compiles the firmware's description", aml is not None)
    if not aml:
        return
    gdb = os.path.join(work, "gdb2")
    # A second graphics card nobody uses has what a controller has: a
    # BAR 0 the BIOS found a place for, and memory behind it
    q = Qemu(KERNEL, INITRD, append=TEXT_MODE,
             serial=os.path.join(work, "pci.log"),
             devices=["-acpitable", "file=" + aml,
                      "-device", "secondary-vga,addr=%x" % SLOT,
                      "-gdb", "unix:%s,server=on,wait=off" % gdb])
    try:
        base = bar_of(q, SLOT, 0)
        stub = GdbStub(gdb)

        def get(off):
            return struct.unpack("<I", stub.read(base + off, 4))[0]

        def put(off, v):
            stub.write(base + off, struct.pack("<I", v))

        dev = i2cmodel.PadDevice(layout=MOUSE, longest=5, vendor=0x06CB,
                                 product=0x7E7E)
        dw = i2cmodel.DesignWare(get, put, {0x2C: dev})
        dw.attach(stub, base)
        stub.run()
        said = line_with(q, "acts as a mouse", 90)
        dw.quiet()
        check("the touchpad is found and taken for what it is (%s)" % said,
              said == "[ OK ] I2C: 06cb:7e7e at 0x2c is a touchpad that "
              "acts as a mouse")
        if not said:
            return
        # 100 kHz, and the firmware measured nothing: the driver's own
        # numbers, long enough for a controller clocked at 216 MHz
        ((speed, high, low, hold),) = dw.shapes
        check("a slow bus, and slow enough: %d kHz, %d and %d clocks"
              % (speed, high, low), speed == 100 and high >= 4.0 * 216 and
              low >= 4.7 * 216 and 0 < hold < low)
        out = q.command("devices", "i2c 44", timeout=30, line=True)
        ln = [x.strip() for x in out.splitlines()
              if "i2c 44" in x or "pci 0:%d.0" % SLOT in x]
        check("the controller and the device are both on the list: %s" % ln,
              len(ln) == 2 and ln[0].endswith("working (dwi2c)") and
              ln[1] == "i2c 44  06cb:7e7e  Synaptics touchpad - working "
              "(i2chid)")
        q.command("mouse", "wheel=", timeout=20)
        dw.say(lambda: dev.add(
            [bytes([1, 0, 0x81, 0x81, 0])] * 4 +         # into the corner
            [bytes([1, 0, 30, 20, 0]), bytes([1, 0, 12, 0xFB, 0])]))
        got = where(q)
        check("it moves the pointer: %s" % (got,), got == (42, 15))
        check("no rule of the controller's was broken in %d transfers: %s"
              % (dw.transfers, dw.complaints[:5]),
              dw.transfers > 10 and not dw.complaints)
        check("the model had no accident of its own: %s" % stub.error,
              stub.error is None)
    finally:
        q.close()


def main():
    print()
    print("=== a touchpad on I2C ===")
    reason = no64()
    if reason:
        print("SKIPPED: " + reason)
        return summary()
    if not shutil.which("iasl"):
        print("SKIPPED: no iasl")
        return summary()
    work = tempfile.mkdtemp()
    try:
        for part in (on_the_host, precision, on_pci):
            if len(sys.argv) < 4 or sys.argv[3] == part.__name__:
                part(work)
    finally:
        shutil.rmtree(work, ignore_errors=True)
    return summary()


if __name__ == "__main__":
    sys.exit(main())
