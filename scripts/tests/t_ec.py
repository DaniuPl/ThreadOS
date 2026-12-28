#!/usr/bin/env python3
"""ThreadOS smoke test: a laptop's embedded controller (kernel/ec.c).

The battery, the lid and the keys held with Fn are behind a second small
computer, which the firmware's AML asks through ACPI's EmbeddedControl
space, and which has events of its own. QEMU's machine has none. The test
brings the firmware's side in ASL, compiled by iasl, and the controller as
a model that answers at the two ports (scripts/ecmodel.py) and notes every
breach of the specification: a byte written before the last was taken, an
answer read before it was there, half a number read, the lock shared with
the firmware not held.

  a controller found as a device: a battery read through it; its level
  changed and the event that says so; an event nobody has a method for; an
  answer that never comes, asked for again; fields wider than a number and
  narrower than a byte; nobody at the ports any more, and the battery keeps
  its last level

  a controller named by the table ECDT, whose device does not say where it
  is: used by a device's _INI, which runs before devices are looked for

  an event of the chipset's (a processor plugged in, which QEMU's own
  firmware has a method for): heard, and heard again

Run on its own or through scripts/run_tests.py.
"""

import os
import re
import shutil
import struct
import sys
import tempfile
import threading
import time

sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
from ptest import *          # noqa: F401,F403
from ptest import check, summary, no64
import ecmodel
import firmware
from firmware import line_with
from gdbstub import GdbStub

LAPTOP = """
DefinitionBlock ("", "SSDT", 2, "THREAD", "LAPTOP", 1)
{
    Scope (\\_SB)
    {
        Device (EC0)
        {
            Name (_HID, EisaId ("PNP0C09"))
            Name (_GPE, 0x17)
            Name (HERE, Zero)
            Name (SEEN, Zero)
            %s
            Method (_REG, 2, NotSerialized)
            {
                If (Arg0 == 3) { HERE = Arg1 }
            }
            Method (_INI, 0, NotSerialized) { SEEN = SIZE }

            OperationRegion (ERAM, EmbeddedControl, Zero, 0xFF)
            Field (ERAM, ByteAcc, NoLock, Preserve)
            {
                Offset (0x10), BSTA, 8,
                Offset (0x12), BREM, 16, BFUL, 16, BVOL, 16,
                Offset (0x20), SERL, 128,
                Offset (0x40), COPY, 128,
                Offset (0x60), LOW1, 3, FANS, 2, HIG3, 3, COUN, 8,
                Offset (0x70), SIZE, 8, SAW, 8
            }
            Method (_Q25, 0, NotSerialized) { Notify (BAT0, 0x80) }
            Method (_Q30, 0, NotSerialized)
            {
                COPY = SERL
                FANS = 2
                COUN++
            }
            Method (_QA1, 0, NotSerialized) { SAW = SEEN }
        }
        Device (BAT0)
        {
            Name (_HID, EisaId ("PNP0C0A"))
            Method (_STA, 0, NotSerialized) { Return (0x1F) }
            Method (_BIF, 0, NotSerialized)
            {
                Local0 = Package (0x0D) {
                    Zero, 50000, 0, One, 12000, 4000, 2000, 100, 100,
                    "TB01", "0001", "LION", "ThreadOS test" }
                If (^^EC0.HERE) { Local0 [2] = ^^EC0.BFUL }
                Return (Local0)
            }
            Method (_BST, 0, NotSerialized)
            {
                Local0 = Package (0x04) { 0, 1000, 0xFFFFFFFF, 12000 }
                If (^^EC0.HERE)
                {
                    Local0 [0] = ^^EC0.BSTA
                    Local0 [2] = ^^EC0.BREM
                    Local0 [3] = ^^EC0.BVOL
                }
                Return (Local0)
            }
        }
    }
}
"""

AS_DEVICE = """
            Name (_GLK, One)
            Name (_CRS, ResourceTemplate ()
            {
                IO (Decode16, 0x0062, 0x0062, 0x00, 0x01)
                IO (Decode16, 0x0066, 0x0066, 0x00, 0x01)
            })
"""

SERIAL = bytes(range(0x81, 0x91))


def level(ec, state, left, full=40000):
    ec.ram[0x10] = state
    struct.pack_into("<HHH", ec.ram, 0x12, left, full, 12000)


def battery(q):
    out = q.command("battery", "battery:", timeout=20, line=True)
    return next((ln.strip() for ln in out.splitlines()
                 if ln.startswith("battery:")), "")


def acpi(q):
    """What the shell's 'acpi' says of the controller"""
    out = q.command("acpi", "battery:", timeout=20, line=True)
    return out.replace("\r", "")


def machine(work, name, aml, more=()):
    gdb = os.path.join(work, name + ".gdb")
    q = Qemu(KERNEL, INITRD, append=TEXT_MODE,
             serial=os.path.join(work, name + ".log"),
             devices=["-acpitable", "file=" + aml, *more,
                      "-gdb", "unix:%s,server=on,wait=off" % gdb])
    return q, GdbStub(gdb)


def as_device(work, said):
    aml = firmware.compile_asl(work, "device", LAPTOP % AS_DEVICE)
    said(aml is not None, "iasl compiles the laptop's firmware")
    if not aml:
        return
    q, stub = machine(work, "device", aml, ["-smp", "1,maxcpus=3"])
    lock = []

    def held():
        if not lock:
            lock.append(firmware.global_lock(stub.read))
        return struct.unpack("<I", stub.read(lock[0], 4))[0] & 2

    ec = ecmodel.Ec(stub, KERNEL, held=held, wide=range(0x12, 0x18))
    level(ec, 2, 29200)
    ec.ram[0x20:0x30] = SERIAL
    ec.ram[0x60] = 0xE5                    # 101 00 101
    try:
        ec.wake()
        stub.run()
        up = line_with(q, "the firmware's AML runs", 120)
        ec.quiet()
        said("a battery" in up and "an embedded controller" in up,
             "the controller is found, and the battery behind it (%s)" % up)
        got = battery(q)
        said(got == "battery: 73%, charging (29200 of 40000 mWh)",
             "the battery as the controller has it (%s)" % got)

        level(ec, 1, 10000)
        before = len(ec.reads)
        ok = ec.say(0x25)
        got = battery(q)
        said(ok and ec.queries.count(0x25) == 1 and
             got == "battery: 25%, discharging (10000 of 40000 mWh)",
             "it says that the level changed, and that is read (%s; %d "
             "bytes)" % (got, len(ec.reads) - before))

        # Three at once, one of them nobody's
        ok = ec.say(0x30, 0x77, 0x30)
        said(ok and [x for x in ec.queries if x] == [0x25, 0x30, 0x77, 0x30],
             "three events, asked for one after the other: %s"
             % ["%02X" % x for x in ec.queries])
        said(bytes(ec.ram[0x40:0x50]) == SERIAL,
             "sixteen bytes read and written as one: %s"
             % bytes(ec.ram[0x40:0x50]).hex())
        said(ec.ram[0x60] == 0xF5 and ec.ram[0x61] == 2,
             "two bits changed and the six around them left: %02x, and "
             "both events counted: %d" % (ec.ram[0x60], ec.ram[0x61]))

        # The next answer never comes: the question is put again
        level(ec, 2, 20000)

        ec.lost = 1
        ok = ec.say(0x25)
        got = battery(q)
        said(ok and ec.lost == 0 and
             got == "battery: 50%, charging (20000 of 40000 mWh)",
             "an answer that never came is asked for again (%s)" % got)

        # Nobody at the ports now, as all the while between two say()
        time.sleep(11)                     # two readings
        got = battery(q)
        said(got == "battery: 50%, charging (20000 of 40000 mWh)",
             "a controller that says nothing costs the battery nothing at "
             "first (%s)" % got)
        got = acpi(q)
        said("ports 62 and 66, shared with the firmware" in got and
             "_Q25: 2 time(s)\n" in got and "_Q30: 2 time(s)\n" in got and
             "_Q77: 1 time(s), and the firmware has no method for it" in got,
             "'acpi' tells of it: %s"
             % [ln.strip() for ln in got.splitlines() if "_Q" in ln])
        said(not ec.complaints and ec.asked > 60 and stub.error is None,
             "no rule broken in %d commands: %s %s"
             % (ec.asked, ec.complaints[:4], stub.error))

        # The chipset's own events
        def events():
            m = re.search(r"(\d+) of them the chipset's", acpi(q))
            return int(m.group(1)) if m else -1
        seen = [events()]
        for i in (1, 2):
            q.hmp("device_add qemu64-x86_64-cpu,id=c%d,socket-id=0,"
                  "core-id=%d,thread-id=0" % (i, i))
            end = time.time() + 10
            n = events()
            while n == seen[-1] and time.time() < end:
                time.sleep(0.3)
                n = events()
            seen.append(n)
        said(seen == [0, 1, 2],
             "a processor plugged in is an event, and so is the next: %s"
             % seen)
    finally:
        q.close()


def by_table(work, said):
    aml = firmware.compile_asl(work, "table", LAPTOP % "")
    said(aml is not None, "iasl compiles the one without ports")
    if not aml:
        return
    ecdt = firmware.table(
        work, "ecdt", "ECDT", firmware.port(0x66) + firmware.port(0x62) +
        struct.pack("<IB", 0, 0x17) + b"\\_SB.EC0\0")
    q, stub = machine(work, "table", aml, ["-acpitable", ecdt])
    ec = ecmodel.Ec(stub, KERNEL, slow=1)
    level(ec, 2, 36000)
    ec.ram[0x70] = 0x5A
    try:
        ec.wake()
        stub.run()
        up = line_with(q, "the firmware's AML runs", 120)
        ec.quiet()
        said("an embedded controller" in up,
             "the controller of the table ECDT (%s)" % up)
        said(ec.reads[:1] == [0x70],
             "the first to use it is a device's _INI: %s"
             % ["%02x" % r for r in ec.reads[:4]])
        got = battery(q)
        said(got == "battery: 90%, charging (36000 of 40000 mWh)",
             "_REG has told the battery that it may ask (%s)" % got)
        ec.say(0xA1)
        said(ec.ram[0x71] == 0x5A,
             "what _INI read was right: %02x" % ec.ram[0x71])
        said(not ec.complaints and stub.error is None,
             "no rule broken in %d commands: %s %s"
             % (ec.asked, ec.complaints[:4], stub.error))
    finally:
        q.close()


def main():
    reason = no64()
    if reason:
        print("SKIPPED: " + reason)
        return summary()
    if not shutil.which("iasl"):
        print("SKIPPED: iasl is not installed (apt install acpica-tools)")
        return summary()
    work = tempfile.mkdtemp()
    print("=== a laptop's embedded controller ===")
    try:
        # Two machines at once, each with its lines together
        parts = [(as_device, []), (by_table, [])]

        def run(part, lines):
            try:
                part(work, lambda ok, what: lines.append((what, bool(ok))))
            except Exception as e:
                lines.append(("%s: %r" % (part.__name__, e), False))
        threads = [threading.Thread(target=run, args=p) for p in parts]
        for t in threads:
            t.start()
        for t in threads:
            t.join()
        for part, lines in parts:
            print("--- %s ---" % part.__name__.replace("_", " "))
            for what, ok in lines:
                check(what, ok)
    finally:
        shutil.rmtree(work, ignore_errors=True)
    return summary()


sys.exit(main())
