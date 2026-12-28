#!/usr/bin/env python3
"""ThreadOS smoke test: how bright a laptop's screen is (kernel/backlight.c).

QEMU has no panel and no light. Three parts, each on its own:

  the Rust half on the host (tests/hw/intelbl_host.rs): what it reads and
  writes in each layout Intel's registers have had, and what it leaves
  alone

  a machine whose second display is made Intel's (scripts/panelmodel.py),
  with an embedded controller (scripts/ecmodel.py) that has the keys: the
  light as the firmware left it, a key pressed - event, AML, Notify,
  pulse - and the island saying so, the slider in Settings, the screen
  dark and lit again, and the level kept over a restart. How bright it is
  is read from the registers

  a machine with nothing but the firmware's _BCL and _BCM, which writes
  what it is told to a port QEMU keeps a file of: the levels it has and no
  others, from a USB keyboard's brightness keys and the shell

Run on its own or through scripts/run_tests.py.
"""

import os
import re
import shutil
import subprocess
import sys
import tempfile
import threading
import time

sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
from ptest import *          # noqa: F401,F403
from ptest import _kernel_define, check, summary, no64
import ecmodel
import firmware
import panelmodel
from firmware import line_with
from gdbstub import GdbStub
from usbredir import (Redir, HidDevice, HidInterface, BOOT_KEYBOARD,
                      usage_page, usage, usage_min, usage_max, logical_min,
                      logical_max, report_size, report_count, collection,
                      end_collection, input_)

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(
    os.path.abspath(__file__))))
SLOT = 0x10
SLIDER_W = _kernel_define("user/gsettings.c", "SLIDER_W")
KNOB = 18
SETTINGS = "/system.cfg"
ROW_Y = GSET_PANE_Y0 + GSET_CTRL_DY + GSET_CHIP_H // 2

# The firmware has a list of levels too, and is not to be asked
WITH_KEYS = """
DefinitionBlock ("", "SSDT", 2, "THREAD", "PANEL", 1)
{
    Scope (\\_SB)
    {
        Device (GFX0)
        {
            Name (_HID, "THRD0001")
            Name (MODE, 0xFF)
            Name (TOLD, Zero)
            Method (_DOS, 1, NotSerialized) { MODE = Arg0 }
            Device (LCD0)
            {
                Name (_ADR, 0x0400)
                Name (_BCL, Package () { 100, 50, 0, 50, 100 })
                Method (_BCM, 1, NotSerialized) { TOLD++ }
            }
        }
        Device (EC0)
        {
            Name (_HID, EisaId ("PNP0C09"))
            Name (_CRS, ResourceTemplate ()
            {
                IO (Decode16, 0x0062, 0x0062, 0x00, 0x01)
                IO (Decode16, 0x0066, 0x0066, 0x00, 0x01)
            })
            OperationRegion (ERAM, EmbeddedControl, Zero, 0xFF)
            Field (ERAM, ByteAcc, NoLock, Preserve)
            {
                Offset (0x10), MDOS, 8, NBCM, 8
            }
            Method (_Q11, 0, NotSerialized)
            {
                MDOS = ^^GFX0.MODE
                NBCM = ^^GFX0.TOLD
                Notify (^^GFX0.LCD0, 0x86)
            }
            Method (_Q12, 0, NotSerialized) { Notify (^^GFX0.LCD0, 0x87) }
        }
    }
}
"""

LEVELS = [0, 10, 25, 40, 60, 80, 100]

BY_FIRMWARE = """
DefinitionBlock ("", "SSDT", 2, "THREAD", "LEVELS", 1)
{
    Scope (\\_SB)
    {
        OperationRegion (LOGP, SystemIO, 0x05E9, One)
        Field (LOGP, ByteAcc, NoLock, Preserve) { LOGB, 8 }
        Device (GFX0)
        {
            Name (_HID, "THRD0001")
            Method (_DOS, 1, NotSerialized) { LOGB = (0x80 | Arg0) }
            Device (LCD0)
            {
                Name (_ADR, 0x0400)
                Name (_BCL, Package ()
                    { 80, 40, 100, 80, 60, 40, 25, 10, 0 })
                Method (_BCM, 1, NotSerialized) { LOGB = Arg0 }
                Method (_BQC, 0, NotSerialized) { Return (60) }
            }
        }
    }
}
"""

MEDIA_KEYS = (
    usage_page(0x0C) + usage(0x01) + collection(1) +
    logical_min(0) + logical_max(0x23C) + usage_min(0) + usage_max(0x23C) +
    report_size(16) + report_count(1) + input_(0x00) + end_collection())
BRIGHTER, DARKER = 0x6F, 0x70


def wait_for(read, want, timeout=15):
    end = time.time() + timeout
    got = read()
    while got != want and time.time() < end:
        time.sleep(0.3)
        got = read()
    return got


def pulse(percent):
    """What the system is to make of it: 0 is dim, not dark"""
    return round(40 + 960 * percent / 100)


def told(q, command="brightness"):
    out = q.command(command, "brightness: ", timeout=20, line=True)
    return next((ln.strip() for ln in out.replace("\r", "").splitlines()
                 if ln.startswith("brightness: ")), "")


def volume(q):
    out = q.command("volume", "volume: ", timeout=20, line=True)
    return next((ln.strip() for ln in out.replace("\r", "").splitlines()
                 if ln.startswith("volume: ")), "")


def on_disk(q, line, timeout=15):
    """Whether the file of the settings comes to have this line: what is
    in force is one thing, what a restart finds another"""
    def has():
        out = q.command("cat " + SETTINGS, "timefmt=", timeout=15, line=True)
        return line in out.replace("\r", "").split("\n")
    return wait_for(has, True, timeout)


def open_display(q):
    """Settings on its Display page: where its content starts"""
    W, H = q.size()
    q.launch_dock("gsettings")
    end = time.time() + 20
    while time.time() < end:
        for slot in range(8):
            x, y = cascade(slot, GSET_W + 2, GSET_H + TITLE_H + 2, w=W, h=H)
            if q.window_title(x, y, GSET_W + 2) == "Settings":
                cx, cy = x + 1, y + CONTENT_DY
                sx, sy = gset_section("Display")
                q.click(cx + sx, cy + sy)
                q.mouse_goto(W - 20, H // 2)
                return cx, cy
        time.sleep(0.3)
    return None


def slider_says(q, at):
    top = GSET_PANE_Y0 + GSET_CTRL_DY
    return q.read_ui(at[0] + GSET_PANE_X + SLIDER_W + 12,
                     at[1] + ui_font_baseline_in(UD_PX, top, GSET_CHIP_H),
                     60, px=UD_PX, face="sans", fg=theme("dark")["app_text"])


def on_the_host(work, said):
    prog = os.path.join(work, "intelbl")
    made = subprocess.run(
        ["rustc", "--edition", "2021", "-O", "-C", "overflow-checks=on", "-o",
         prog, os.path.join(ROOT, "tests/hw/intelbl_host.rs")],
        capture_output=True, text=True)
    said(made.returncode == 0, "the driver builds for the host %s"
         % made.stderr[-600:])
    if made.returncode:
        return
    run = subprocess.run([prog], capture_output=True, text=True, timeout=60)
    lines = run.stdout.splitlines()
    for ln in lines:
        said(ln.startswith("ok "), ln.partition(" ")[2])
    said(run.returncode == 0 and len(lines) == 9,
         "all nine sets of registers looked at (%d)" % len(lines))


def intels(work, name, aml, disk, duty):
    gdb = os.path.join(work, name + ".gdb")
    q = Qemu(KERNEL, INITRD, disk=disk,
             serial=os.path.join(work, name + ".log"),
             audio=os.path.join(work, name + ".wav"),
             devices=["-acpitable", "file=" + aml,
                      "-device", "secondary-vga,addr=%x" % SLOT,
                      "-gdb", "unix:%s,server=on,wait=off" % gdb])
    try:
        base = bar_of(q, SLOT, 0)
        stub = GdbStub(gdb)
        panel = panelmodel.Panel(stub, KERNEL, base, SLOT, duty=duty)
        ec = ecmodel.Ec(stub, KERNEL)
        ec.wake()
        stub.run()
        up = line_with(q, "Brightness: ", 120)
        ec.quiet()
    except BaseException:
        q.close()
        raise
    return q, stub, panel, ec, up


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


def by_pulse(work, said):
    aml = firmware.compile_asl(work, "keys", WITH_KEYS)
    said(aml is not None, "iasl compiles the laptop's firmware")
    if not aml:
        return
    disk = os.path.join(work, "disk.img")
    with open(disk, "wb") as fh:
        fh.truncate(64 << 20)

    q, stub, panel, ec, up = intels(work, "first", aml, disk, 4500)
    try:
        said(up == "[ OK ] Brightness: the graphics' own pulse, at 58%",
             "the light is Intel's, and the firmware's levels are not used "
             "(%s)" % up)
        if not up:
            return                      # nothing to turn up or down
        said(panel.lit(q) == 600,
             "it stays as the firmware left it: %s of 1000" % panel.lit(q))
        words = [panel.word(q, panelmodel.OPREGION + at)
                 for at in (0x100, 0x104, 0x120, 0x124, 0x140, 0x160)]
        own = panelmodel.OWN_PANEL
        said(words == [1, 0, own, 0, own, own],
             "the firmware is told of a driver and of the panel: %s"
             % ["%x" % w for w in words])
        said(q.wait_desktop(), "the desktop came up")
        q.mouse_home()
        q.mouse_goto(q.size()[0] - 60, q.size()[1] // 2)

        # The keys, held by the embedded controller
        ec.say(0x11)
        got = wait_for(lambda: island_volume(q), "70%")
        lit = panel.lit(q)
        said(got == "70%" and lit == pulse(70),
             "the key for brighter: the island says '%s', and it is (%s of "
             "1000)" % (got, lit))
        fill = wait_for(lambda: abs(island_slider(q) - 70 * ISL_BAR_W // 100)
                        <= 1, True, 10)
        said(fill, "its slider is filled as far (%d px)" % island_slider(q))
        said(ec.ram[0x10] == 4 and ec.ram[0x11] == 0,
             "the firmware was told to leave the light alone (_DOS %d), and "
             "was not asked to change it (_BCM %d times)"
             % (ec.ram[0x10], ec.ram[0x11]))
        ec.say(0x12, 0x12, 0x12)
        got = wait_for(lambda: island_volume(q), "40%")
        lit = panel.lit(q)
        said(got == "40%" and lit == pulse(40),
             "darker, three times: '%s', %s of 1000" % (got, lit))

        # The slider on the island, which is still there
        q.sendkey("volumeup")
        loud = wait_for(lambda: island_volume(q), "85%")
        said(loud == "85%" and panel.lit(q) == pulse(40),
             "the volume's key is the volume's still ('%s')" % loud)
        ec.say(0x11)
        wait_for(lambda: island_volume(q), "50%")
        W = q.size()[0]
        q.mouse_goto(W // 2, ISL_TOP + ISL_VOL_H // 2)
        q.mouse_wheel(-2)
        got = wait_for(lambda: island_volume(q), "40%")
        said(got == "40%" and panel.lit(q) == pulse(40),
             "the wheel over it: '%s', %s of 1000" % (got, panel.lit(q)))
        said("volume: 85%" in volume(q), "... and the volume is where it was")

        # Settings
        at = open_display(q)
        said(at is not None, "Settings opens")
        if at:
            got = wait_for(lambda: slider_says(q, at), "40%")
            said(got == "40%", "Display has the brightness ('%s')" % got)
            x = GSET_PANE_X + KNOB // 2 + (SLIDER_W - KNOB) * 3 // 4 + 1
            q.click(at[0] + x, at[1] + ROW_Y)
            q.mouse_goto(W - 20, q.size()[1] // 2)
            got = wait_for(lambda: slider_says(q, at), "75%")
            lit = wait_for(lambda: panel.lit(q), pulse(75))
            said(got == "75%" and lit == pulse(75),
                 "its slider pressed at three quarters: '%s', %s of 1000"
                 % (got, lit))

        # Dark while nobody looks
        q.click_desktop()
        said("saved" in q.sudo("set screenoff 8", "saved"),
             "the screen is to go dark after eight seconds")
        lit = wait_for(lambda: panel.lit(q), 0, 40)
        said(lit == 0, "the light goes out with it (%s)" % lit)
        q.mouse_move(3, 0)
        lit = wait_for(lambda: panel.lit(q), pulse(75), 20)
        said(lit == pulse(75), "and is back as it was at a touch (%s)" % lit)
        q.click_desktop()
        q.sudo("set screenoff 0", "saved")

        got = told(q, "brightness 30")
        said(got == "brightness: 30%, by the graphics' own pulse" and
             panel.lit(q) == pulse(30), "the shell sets it: %s" % got)
        said(on_disk(q, "brightness=30"), "it is written down")
        q.sendkey("volumeup")
        loud = wait_for(lambda: island_volume(q), "90%")
        said(loud == "90%" and on_disk(q, "volume=90"),
             "and so is the volume, turned up by its key ('%s')" % loud)
        said(stub.error is None and not ec.complaints,
             "no mistake in the models: %s %s" % (stub.error, ec.complaints))
    finally:
        q.close()

    # The firmware starts it at full again
    q, stub, panel, ec, up = intels(work, "second", aml, disk, 7500)
    try:
        lit = panel.lit(q)
        said(up.endswith("at 30%") and lit == pulse(30),
             "after a restart it is as chosen, not as the firmware has it "
             "(%s; %s of 1000)" % (up, lit))
        got = volume(q)
        said("volume: 90%" in got, "and so is the volume (%s)" % got)
    finally:
        q.close()


def by_levels(work, said):
    aml = firmware.compile_asl(work, "levels", BY_FIRMWARE)
    said(aml is not None, "iasl compiles the firmware with levels")
    if not aml:
        return
    kept = os.path.join(work, "port")
    keys = HidDevice([HidInterface(1, 1, BOOT_KEYBOARD, ep=1),
                      HidInterface(0, 0, MEDIA_KEYS, ep=2)],
                     product=0x0003, name="keyboard with a sun on it")
    usb = Redir(keys)
    disk = os.path.join(work, "levels.img")
    with open(disk, "wb") as fh:
        fh.truncate(64 << 20)
    q = Qemu(KERNEL, INITRD, append=TEXT_MODE, disk=disk,
             serial=os.path.join(work, "levels.log"),
             audio=os.path.join(work, "levels.wav"),
             devices=["-acpitable", "file=" + aml,
                      "-chardev", "file,id=port,path=" + kept,
                      "-device", "isa-debugcon,iobase=0x5e9,chardev=port",
                      "-device", "qemu-xhci,id=xhci", *usb.qemu_args(0)])

    def asked():
        with open(kept, "rb") as fh:
            return list(fh.read())
    try:
        up = line_with(q, "Brightness: ", 90)
        said(up == "[ OK ] Brightness: the firmware's 7 levels, at 60%",
             "the firmware's levels, and where it is (%s)" % up)
        if not up:
            return
        said(asked() == [0x84],
             "it is told once to leave the light to the system, and "
             "nothing is changed: %s" % asked())
        wait_for(lambda: usb.reading(2), True, 30)
        want = [0x84]

        def press(key, level):
            usb.press(2, [key, 0], [0, 0])
            want.append(level)
            got = wait_for(asked, want, 10)
            said(got == want, "%s: %d (%s)"
                 % ("brighter" if key == BRIGHTER else "darker", level,
                    got[1:]))
        press(BRIGHTER, 80)
        press(BRIGHTER, 100)
        for level in (80, 60, 40, 25, 10, 0):
            press(DARKER, level)
        got = told(q, "brightness 33")
        want.append(40)
        said(got == "brightness: 40%, by the firmware's levels" and
             wait_for(asked, want, 10) == want,
             "33 is not one of them, 40 is (%s)" % got)
        got = q.command("brightness 101", "0-100", timeout=15)
        said("brightness: 0-100" in got and asked() == want,
             "101 is refused")

        # An ordinary user's knobs are kept like the administrator's
        q.command("logout", "an ordinary user again", timeout=15)
        q.command("brightness 60", "brightness: ", timeout=15)
        said(on_disk(q, "brightness=60"),
             "what an ordinary user chose is written down")
        q.command("volume 35", "volume: ", timeout=15)
        said(on_disk(q, "volume=35"), "and so is how loud")
    finally:
        q.close()
        usb.close()


def main():
    reason = no64()
    if reason:
        print("SKIPPED: " + reason)
        return summary()
    for tool, package in (("iasl", "acpica-tools"), ("rustc", "rustc")):
        if not shutil.which(tool):
            print("SKIPPED: %s is not installed (%s)" % (tool, package))
            return summary()
    work = tempfile.mkdtemp()
    print("=== how bright the screen is ===")
    try:
        # At once, each with its lines together
        parts = [(p, []) for p in (on_the_host, by_pulse, by_levels)
                 if len(sys.argv) < 4 or sys.argv[3] == p.__name__]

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
