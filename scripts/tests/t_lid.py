#!/usr/bin/env python3
"""ThreadOS smoke test: a laptop asleep with its lid closed (kernel/suspend.c).

QEMU's machine has no lid. The test brings one in ASL, with a power button
and a button with a moon on it that are devices of the firmware's, and
moves them through a modelled embedded controller (scripts/ecmodel.py).
What sleeping is, is measured from outside: how much of the host's
processor QEMU takes, and how many interrupts of the timer arrived.

  the depth a core is left in, on the host: worked out of what processors
  that were sold say in CPUID

  in text mode, on four cores, with a program that computes without end:
  the lid closed, the program does not get a step further, the machine
  takes next to nothing, and keys pressed by the closed lid do nothing;
  opened, it goes on, and no time was lost or gained. The power button
  wakes it with the lid still down, and does not switch it off. An opening
  nobody was told of is seen all the same. 'suspend' and the button with
  the moon, with the lid up: any key wakes it. 'lidsleep' at 0: nothing

  on the desktop, with a panel whose light is ours (scripts/panelmodel.py):
  dark with the lid closed, as bright as before with it open, locked if
  that is what was asked for, and the switch for it all in Settings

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
from ptest import check, summary, no64
import ecmodel
import firmware
import panelmodel
import struct
from firmware import line_with
from gdbstub import GdbStub
from panelmodel import bar_of

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(
    os.path.abspath(__file__))))
SLOT = 0x10
CLOSED, OPENED, UNSAID, BUTTON, MOON = 0x61, 0x62, 0x63, 0x64, 0x65

LAPTOP = """
DefinitionBlock ("", "SSDT", 2, "THREAD", "LID", 1)
{
    Scope (\\_SB)
    {
        Name (LIDS, One)
        Device (LID0)
        {
            Name (_HID, EisaId ("PNP0C0D"))
            Method (_LID, 0, NotSerialized) { Return (LIDS) }
        }
        Device (PWRB) { Name (_HID, EisaId ("PNP0C0C")) }
        Device (SLPB) { Name (_HID, EisaId ("PNP0C0E")) }
        Device (EC0)
        {
            Name (_HID, EisaId ("PNP0C09"))
            Name (_CRS, ResourceTemplate ()
            {
                IO (Decode16, 0x0062, 0x0062, 0x00, 0x01)
                IO (Decode16, 0x0066, 0x0066, 0x00, 0x01)
            })
            Method (_Q61, 0, NotSerialized)
            {
                LIDS = Zero
                Notify (LID0, 0x80)
            }
            Method (_Q62, 0, NotSerialized)
            {
                LIDS = One
                Notify (LID0, 0x80)
            }
            Method (_Q63, 0, NotSerialized) { LIDS = One }
            Method (_Q64, 0, NotSerialized) { Notify (PWRB, 0x80) }
            Method (_Q65, 0, NotSerialized) { Notify (SLPB, 0x80) }
        }
    }
}
"""

# CPUID's leaf 5, EDX, as processors have it, and the state Linux's
# intel_idle calls C6 on them, or its C1 where that is none of the first
# three
DEPTHS = [("Sandy Bridge", 0x00021120, 0x20),
          ("Haswell", 0x00042120, 0x20),
          ("Broadwell and Skylake", 0x11142120, 0x20),
          ("Bay Trail", 0x33000020, 0x00),
          ("nothing said", 0, 0x00)]


def wait_for(read, good, timeout=15):
    end = time.time() + timeout
    got = read()
    while not good(got) and time.time() < end:
        time.sleep(0.2)
        got = read()
    return got


def on_the_host(work, said):
    src, prog = os.path.join(work, "depth.c"), os.path.join(work, "depth")
    with open(src, "w") as fh:
        fh.write('#include <stdio.h>\n#include "suspend.h"\n'
                 'int main(void) {\n' +
                 "".join('printf("%%x\\n", suspend_depth(0x%xu));\n' % edx
                         for _, edx, _ in DEPTHS) + "return 0; }\n")
    made = subprocess.run(
        ["gcc", "-I", os.path.join(ROOT, "kernel", "include"), "-o", prog,
         src], capture_output=True, text=True)
    said(made.returncode == 0, "it builds for the host %s"
         % made.stderr[-400:])
    if made.returncode:
        return
    got = subprocess.run([prog], capture_output=True, text=True).stdout.split()
    for (name, edx, want), have in zip(DEPTHS, got):
        said(int(have, 16) == want, "%s (%08x): a core is left in state %s"
             % (name, edx, have))
    said(len(got) == len(DEPTHS), "all of them asked")


class Machine:
    """What it costs, and what it says"""

    def __init__(self, q):
        self.q = q

    def cpu(self):
        """Seconds of the host's processor QEMU has had"""
        with open("/proc/%d/stat" % self.q.proc.pid) as fh:
            f = fh.read().rsplit(")", 1)[1].split()
        return (int(f[11]) + int(f[12])) / os.sysconf("SC_CLK_TCK")

    def timer(self):
        """Interrupts of the timer so far"""
        m = re.search(r"^\s*0: (\d+)", self.q.hmp("info irq")["return"], re.M)
        return int(m.group(1)) if m else -1

    def rates(self, seconds):
        """Of both, in a second"""
        t, c, i = time.time(), self.cpu(), self.timer()
        time.sleep(seconds)
        t, c, i = time.time() - t, self.cpu() - c, self.timer() - i
        return c / t, i / t

    def log(self):
        return self.q.serial().replace("\r", "")

    def after(self, begun, text, timeout=30):
        """The first whole line with it since 'begun', '' if none came"""
        def line():
            return next((ln for ln in self.log()[begun:].split("\n")[:-1]
                         if text in ln), "")
        return wait_for(line, bool, timeout)


def text_mode(work, said):
    aml = firmware.compile_asl(work, "lid", LAPTOP)
    said(aml is not None, "iasl compiles the laptop's firmware")
    if not aml:
        return
    gdb = os.path.join(work, "text.gdb")
    disk = os.path.join(work, "text.img")
    with open(disk, "wb") as fh:
        fh.truncate(64 << 20)
    q = Qemu(KERNEL, INITRD, append=TEXT_MODE, disk=disk,
             serial=os.path.join(work, "text.log"),
             audio=os.path.join(work, "text.wav"),
             devices=["-acpitable", "file=" + aml, "-smp", "4",
                      "-gdb", "unix:%s,server=on,wait=off" % gdb])
    m = Machine(q)
    try:
        stub = GdbStub(gdb)
        ec = ecmodel.Ec(stub, KERNEL)
        ec.wake()
        stub.run()
        up = line_with(q, "the firmware's AML runs", 120)
        ec.quiet()
        said(up.endswith(", a lid"), "the lid is found (%s)" % up)

        q.wait_serial("thread64>", timeout=60)
        q.type_line("run naptest 4")
        said(m.after(0, "[nap] seconds of work: 2", 40),
             "a program computes, and says so every second")
        busy, often = m.rates(3)

        def closed():
            begun = len(m.log())
            ec.say(CLOSED)
            m.after(begun, "[acpi] asleep: ")
            return begun

        # --- closed, and opened ---------------------------------------------
        t = time.time()
        begun = closed()
        said("asleep: the lid was closed" in m.log()[begun:],
             "the lid closed: the machine goes to sleep")
        time.sleep(1)
        there = len(m.log())
        idle, seldom = m.rates(6)
        said(idle < 0.25 * busy and busy > 0.5,
             "it takes next to nothing of the processor: %.2f, and %.2f "
             "while the program ran" % (idle, busy))
        said(10 < seldom < 30 and often > 60,
             "the timer comes a fifth as often: %.0f in a second, and %.0f "
             "before" % (seldom, often))
        for key in ("a", "ret", "spc"):
            q.sendkey(key)
        q.mouse_move(40, 10)
        time.sleep(2)
        said("[nap]" not in m.log()[there:] and
             "awake" not in m.log()[there:],
             "the program is not a step further, and keys pressed by the lid "
             "change nothing (%r)" % m.log()[there:])
        begun = len(m.log())
        ec.say(OPENED)
        line = m.after(begun, "[acpi] awake: ")
        still = m.after(begun, "[nap] stood still for ticks: ")
        slept = time.time() - t
        said("awake: the lid was opened, after" in line,
             "opened, it wakes (%s)" % line)
        ticks = int(still.rsplit(" ", 1)[1]) if still else 0
        # (from the event's way through the firmware to the line on the
        # port: a second or two of it are not sleep)
        said(ticks and slept - 4 < ticks / 100 < slept + 0.5,
             "the program goes on, and by its clock %.1f s have passed (%.1f "
             "by the wall's)" % (ticks / 100, slept))
        begun = len(m.log())
        said(m.after(begun, "[nap] seconds of work: "), "it computes again")
        again, often = m.rates(3)
        said(again > 0.6 * busy and often > 60,
             "at the pace it had: %.2f, %.0f interrupts in a second"
             % (again, often))

        # --- the power button, with the lid down -----------------------------
        begun = closed()
        time.sleep(3)               # (two seconds are a nap to the program)
        q.cmd({"execute": "system_powerdown"})
        line = m.after(begun, "[acpi] awake: ")
        said("awake: the power button" in line and
             m.after(begun, "[nap] seconds of work: "),
             "the power button wakes it with the lid down (%s)" % line)
        time.sleep(3)
        said(q.proc.poll() is None and
             "[acpi] the power button" not in m.log()[begun:] and
             m.log()[begun:].count("asleep") == 1,
             "it is not switched off by it, and stays awake")
        begun = len(m.log())
        ec.say(OPENED)
        time.sleep(1)
        said("asleep" not in m.log()[begun:], "the lid opened then: nothing")

        # --- opened, and nobody said so ---------------------------------------
        begun = closed()
        time.sleep(3)
        ec.say(UNSAID)
        line = m.after(begun, "[acpi] awake: ")
        said("awake: the lid was opened" in line,
             "an opening the firmware keeps to itself is seen too (%s)" % line)

        # --- not to sleep -----------------------------------------------------
        # (and first the button that is a device: the program waits for one
        # more)
        begun = closed()
        time.sleep(3)
        ec.say(BUTTON)
        line = m.after(begun, "[acpi] awake: ")
        said("awake: the power button" in line,
             "a power button that is a device wakes it as well (%s)" % line)
        ec.say(OPENED)
        said(m.after(begun, "[nap] done after ", 40), "the program ends")
        time.sleep(2)
        rest = m.log()[begun:].split("[nap] done after ")[-1]
        said(rest.count("thread64> ") == 1 and rest.endswith("thread64> "),
             "and the shell has heard nothing of what the lid had pressed "
             "(%r)" % rest)

        # --- in the middle of a song ------------------------------------------
        # The card reads its ring of 43 ms round and round by itself, and
        # nobody is there to put anything new into it
        wav = os.path.join(work, "text.wav")

        def so_far():
            return max(os.path.getsize(wav) // 4 * 4, 44)

        def heard(since):
            """Seconds of a tone the card gave out since then"""
            with open(wav, "rb") as fh:
                fh.seek(since)
                data = fh.read()
            data = data[:len(data) // 4 * 4]
            left = struct.unpack("<%dh" % (len(data) // 2), data)[::2]
            return sum(abs(v) > 500 for v in left) / 48000
        begun = len(m.log())
        q.command("volume 90", "volume:", timeout=20)
        at = so_far()
        q.type_line("run naptest 1 tone")
        playing = m.after(begun, "[nap] seconds of work: 2", 40)
        before = heard(at)
        closed()
        time.sleep(1)
        at = so_far()
        time.sleep(4)
        silent = heard(at)
        at = so_far()
        ec.say(OPENED)
        ended = m.after(begun, "[nap] played to the end, ", 40)
        said(playing and before > 1,
             "a program plays a tone (%.1f s of it heard)" % before)
        said(silent == 0, "the lid closed: silence (%.1f s of a tone heard in "
             "four)" % silent)
        said(ended, "opened, it plays on to its end")

        said("saved" in q.sudo("set lidsleep 0", "saved"), "'lidsleep' at 0")
        begun = len(m.log())
        ec.say(CLOSED)
        time.sleep(2)
        out = q.command("uptime", "up", timeout=20)
        said("asleep" not in m.log()[begun:] and "up" in out,
             "the lid closed: nothing happens")
        ec.say(OPENED)

        # --- asked to, with the lid up ----------------------------------------
        begun = len(m.log())
        q.type_line("suspend")
        line = m.after(begun, "[acpi] asleep: ")
        time.sleep(2)
        early = "awake" in m.log()[begun:]
        q.sendkey("x")
        woken = m.after(begun, "[acpi] awake: ")
        said("asleep: asked to" in line and not early and
             "awake: somebody is here" in woken,
             "'suspend' sends it to sleep, and a key wakes it (%s, %s)"
             % (line, woken))
        begun = len(m.log())
        ec.say(MOON)
        line = m.after(begun, "[acpi] asleep: ")
        time.sleep(1)
        q.mouse_move(30, 0)
        woken = m.after(begun, "[acpi] awake: ")
        said("asleep: asked to" in line and
             "awake: somebody is here" in woken,
             "so does the button with the moon, and the mouse wakes it "
             "(%s, %s)" % (line, woken))
        out = q.command("ping 10.0.2.2", "ms", timeout=20, line=True)
        said("10.0.2.2" in out and "ms" in out, "the network is there")
        said("already holds" not in m.log() and "PANIC" not in m.log() and
             stub.error is None and not ec.complaints,
             "nothing went wrong under it: %s %s"
             % (stub.error, ec.complaints))
    finally:
        q.close()


def settings_on(q, section):
    """Settings on a page of it: where its content starts"""
    W, H = q.size()
    q.launch_dock("gsettings")
    end = time.time() + 20
    while time.time() < end:
        for slot in range(8):
            x, y = cascade(slot, GSET_W + 2, GSET_H + TITLE_H + 2, w=W, h=H)
            if q.window_title(x, y, GSET_W + 2) == "Settings":
                cx, cy = x + 1, y + CONTENT_DY
                sx, sy = gset_section(section)
                q.click(cx + sx, cy + sy)
                q.mouse_goto(W - 20, H // 2)
                return cx, cy
        time.sleep(0.3)
    return None


def picture(q):
    """The screen, a dot in every eighth, without the bar and its clock"""
    w, h, at = q.screen_raw()
    return [at(x, y) for y in range(BAR_H + 4, h, 8) for x in range(0, w, 8)]


def on_the_desktop(work, said):
    aml = firmware.compile_asl(work, "desk", LAPTOP)
    said(aml is not None, "iasl compiles the laptop's firmware")
    if not aml:
        return
    gdb = os.path.join(work, "desk.gdb")
    disk = os.path.join(work, "desk.img")
    with open(disk, "wb") as fh:
        fh.truncate(64 << 20)
    q = Qemu(KERNEL, INITRD, disk=disk,
             serial=os.path.join(work, "desk.log"),
             devices=["-acpitable", "file=" + aml,
                      "-device", "secondary-vga,addr=%x" % SLOT,
                      "-gdb", "unix:%s,server=on,wait=off" % gdb])
    m = Machine(q)
    try:
        base = bar_of(q, SLOT, 0)
        stub = GdbStub(gdb)
        panel = panelmodel.Panel(stub, KERNEL, base, SLOT, duty=4500)
        ec = ecmodel.Ec(stub, KERNEL)
        ec.wake()
        stub.run()
        up = line_with(q, "Brightness: ", 120)
        ec.quiet()
        said(q.wait_desktop() and panel.lit(q) == 600,
             "the desktop is up, and its light on (%s)" % up)
        q.mouse_home()
        q.mouse_goto(q.size()[0] - 60, q.size()[1] // 2)

        def closed():
            begun = len(m.log())
            ec.say(CLOSED)
            return m.after(begun, "[acpi] asleep: ")

        def opened():
            begun = len(m.log())
            ec.say(OPENED)
            return m.after(begun, "[acpi] awake: ")

        # --- the switch -------------------------------------------------------
        at = settings_on(q, "Screen Lock")
        said(at is not None, "Settings opens")
        if not at:
            return
        y = GSET_PANE_Y0 + GSET_ROW_H - 2 + GSET_CHIP_H + 4
        words = wait_for(lambda: q.read_ui(
            at[0] + GSET_PANE_X + 24,
            at[1] + ui_font_baseline_in(UD_PX, y, GSET_CHIP_H), 220,
            px=UD_PX, face="sans", fg=theme("dark")["app_text"]),
            lambda s: "lid" in s)
        said(words == "Sleep when the lid closes",
             "its page has the lid: '%s'" % words)

        def kept(line):
            q.click_desktop()              # the shell's keys, not Settings'
            out = q.command("cat /system.cfg", "timefmt=", timeout=15,
                            line=True)
            return line in out.replace("\r", "").split("\n")

        def press():
            q.click(at[0] + GSET_PANE_X + 8, at[1] + y + GSET_CHIP_H // 2)
            q.mouse_goto(q.size()[0] - 60, q.size()[1] // 2)
        press()
        said(wait_for(lambda: kept("lidsleep=0"), bool, 10),
             "pressed, it is off, and written down")
        begun = len(m.log())
        ec.say(CLOSED)
        time.sleep(2)
        said("asleep" not in m.log()[begun:],
             "the lid closed then: no sleep")
        said(panel.lit(q) == 600, "and the light is on")
        ec.say(OPENED)
        press()
        said(wait_for(lambda: kept("lidsleep=1"), bool, 10),
             "pressed again, it is on")

        # --- closed, and opened -----------------------------------------------
        # The pointer where it is put again below, with the lid closed
        q.mouse_goto(q.size()[0] - 60, q.size()[1] // 2)
        time.sleep(1)
        before = picture(q)
        line = closed()
        dark = wait_for(lambda: max(max(p) for p in picture(q)),
                        lambda v: v == 0, 10)
        said("the lid was closed" in line and dark == 0 and
             panel.lit(q) == 0,
             "the lid closed: nothing on the screen (%s), and no light (%s)"
             % (dark, panel.lit(q)))
        idle, seldom = m.rates(5)
        said(idle < 0.15 and seldom < 30,
             "the desktop asks for next to nothing: %.2f of a processor, the "
             "timer %.0f times in a second" % (idle, seldom))
        q.sendkey("meta_l")
        q.click(at[0] + GSET_PANE_X + 8, at[1] + y + GSET_CHIP_H // 2)
        q.mouse_goto(q.size()[0] - 60, q.size()[1] // 2)
        time.sleep(1)
        said(panel.lit(q) == 0 and "awake" not in m.log().split(
            "asleep: ")[-1], "a key and a click in there: still dark")
        line = opened()
        after = wait_for(lambda: picture(q), lambda p: p == before, 15)
        same = sum(a == b for a, b in zip(before, after))
        w = q.size()[0]
        other = [(i % (w // 8) * 8, BAR_H + 4 + i // (w // 8) * 8)
                 for i, (a, b) in enumerate(zip(before, after)) if a != b][:4]
        said("the lid was opened" in line and same == len(before),
             "opened, every dot is as it was (%d of %d%s), and what was "
             "pressed went nowhere"
             % (same, len(before), "; not %s" % other if other else ""))
        # (the firmware's 600 were a level of 58%, and that is 597)
        lit = wait_for(lambda: panel.lit(q), lambda v: v == 597, 10)
        said(lit == 597 and kept("lidsleep=1"),
             "it is as bright as before (%s)" % lit)

        # --- and locked, for who wants it so ----------------------------------
        q.click_desktop()
        said("saved" in q.sudo("set lockafter 0", "saved"),
             "the lock is to come as the screen goes dark")
        closed()
        time.sleep(2)
        opened()

        def lock_says():
            w, h, px = q.screen_raw()
            fy = h * 2 // 3 - LOCK_FIELD_H
            return q.find_ui(
                80, w - 80, fy + LOCK_FIELD_H + 22, px=UI_PX,
                fg=(0xD8, 0xD8, 0xDC), screen=(w, h, px),
                under=lambda x, y: gfx_mix((0, 0, 0),
                                           aurora_px(x, y, w, h), 90))
        got = wait_for(lock_says, lambda s: "unlock" in s, 15)
        said("unlock" in got, "opened, the lock is there ('%s')" % got)
        said("already holds" not in m.log() and "PANIC" not in m.log() and
             stub.error is None and not ec.complaints,
             "nothing went wrong under it: %s %s"
             % (stub.error, ec.complaints))
    finally:
        q.close()


def main():
    reason = no64()
    if reason:
        print("SKIPPED: " + reason)
        return summary()
    if not shutil.which("iasl"):
        print("SKIPPED: iasl is not installed (acpica-tools)")
        return summary()
    work = tempfile.mkdtemp()
    print("=== asleep with the lid closed ===")
    try:
        # One after the other: they measure the processor
        for part in (on_the_host, text_mode, on_the_desktop):
            if len(sys.argv) > 3 and sys.argv[3] != part.__name__:
                continue
            print("--- %s ---" % part.__name__.replace("_", " "))
            part(work, lambda ok, what: check(what, bool(ok)))
    finally:
        shutil.rmtree(work, ignore_errors=True)
    return summary()


sys.exit(main())
