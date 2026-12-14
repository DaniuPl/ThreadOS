#!/usr/bin/env python3
"""A start that stands still shows where it stands.

The loading screen (kernel/bootsplash.c) hides the kernel's words: they
go to the serial port, and a laptop has none. A start that stopped on a
real laptop left the bar half full and nothing else to go by. So the
timer counts the seconds the bar has not moved, and past SPLASH_STALL_S
the picture gives way to the console: the lines said meanwhile, the
step and what inside it, and the boot thread's place as addresses in
the kernel.

The stall here is a real one, not one the kernel was told to fake: the
machine's IDE disk is held by QEMU to 25 bytes a second, so every
sector the file system reads at the start takes the better part of
ATA_WAIT_MS, and the boot thread sits in the ATA driver's wait for
minutes. Then:

  the console is on the screen (read in the kernel's own 8x8 font), and
  its lines are the serial port's last ones - the two places the same
  words went

  the report names the step and the part the serial log shows it was
  in: past the ACPI line, short of the disk's

  its addresses, looked up in the kernel's symbol table with nm (not by
  the kernel), are the ATA driver's wait, the block layer, and kmain64
  below them - the calls the boot thread was really inside

  the disk let go (QMP block_set_io_throttle), the start goes on to the
  desktop: the report took nothing away from it

  and with the desktop up, the watch has stopped: a minute later there
  is still one report, and the desktop is still what the screen shows

Without the watch, the screen keeps the splash for as long as the disk
is held, and the first check fails.

Run on its own or through scripts/run_tests.py, which starts all the
groups in parallel.
"""

import os
import re
import subprocess
import sys
import tempfile
import time

sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
from ptest import *          # noqa: F401,F403
from ptest import check, summary, no64, gfx_mix, _kernel_define

STALL_S = _kernel_define("kernel/bootsplash.c", "SPLASH_STALL_S")
REPORT = "[boot] Nothing has moved for"
WHERE = "[boot] The boot thread is"


def symbols(kernel):
    """(address, name) of every function in the kernel image, sorted"""
    out = subprocess.run(["nm", "-n", kernel], capture_output=True,
                         text=True).stdout
    syms = []
    for line in out.splitlines():
        parts = line.split()
        if len(parts) == 3 and parts[1] in "tT":
            syms.append((int(parts[0], 16), parts[2]))
    return syms


def owner(syms, addr):
    """The function an address lies in: the last one starting at or
    below it"""
    name = None
    for a, n in syms:
        if a > addr:
            break
        name = n
    return name


def wrapped(line, cols=80):
    """A serial line as the 80-column console shows it"""
    return [line[i:i + cols].rstrip() for i in range(0, max(len(line), 1),
                                                     cols)]


def main():
    reason = no64()
    if reason:
        print("SKIPPED: " + reason)
        return summary()
    check("bootsplash.c waits a while before it calls a start stalled "
          "(%s s)" % STALL_S, STALL_S >= 20)

    work = tempfile.mkdtemp(prefix="bootstall-")
    disk = os.path.join(work, "disk.img")
    with open(disk, "wb") as fh:
        fh.truncate(16 * 1024 * 1024)
    log = os.path.join(work, "serial.log")
    held = ("throttling.bps-total=25,throttling.bps-total-max=25,"
            "throttling.bps-total-max-length=1,"
            "throttling.iops-total=1,throttling.iops-total-max=1")
    q = Qemu(KERNEL, INITRD, serial=log, devices=[
        "-drive", "id=ide0,file=%s,if=none,format=raw,%s" % (disk, held),
        "-device", "ide-hd,drive=ide0,bus=ide.0,unit=0,id=hd0"])
    try:
        # The report comes STALL_S after the last step; the start up to
        # the disk takes well under a minute even with four machines
        start = time.time()
        screen = ""
        end = start + STALL_S + 150
        while time.time() < end:
            screen = q.screen_fbcon()
            if REPORT in screen and WHERE in screen:
                break
            time.sleep(1)
        shown = REPORT in screen and WHERE in screen
        check("the console takes the screen with the report (%.0f s after "
              "QEMU started)" % (time.time() - start), shown)
        serial = q.serial()
        print("      the screen:\n" + "\n".join(
            "      | " + line for line in screen.splitlines()))
        if not shown:
            # what follows reads the report: without one there is
            # nothing more to check
            return summary()

        # The same words on the screen as on the serial port: the rows
        # down to the report's last, line for line, as the serial log's
        # lines wrapped at 80 columns (whatever a thread said after it
        # may follow below)
        lines = [l.rstrip() for l in serial.replace("\r", "").split("\n")]
        upto = max(i for i, l in enumerate(lines) if l.startswith(WHERE))
        before = []
        for l in lines[max(0, upto - 8):upto]:
            before += wrapped(l)
        before = [r for r in before if r.strip()]
        last = wrapped(lines[upto])
        rows = [r for r in screen.splitlines() if r.strip()]
        k = next((i for i, r in enumerate(rows) if r.startswith(WHERE)), -1)
        got = rows[max(0, k - len(before)):k + len(last)] if k >= 0 else []
        check("the screen's rows are the serial log's last lines (%d rows)"
              % len(before + last), got == before + last)

        # Gone from the screen: the bar, and the mark above it. The bar's
        # track is white over black at the splash's strength, a colour
        # the console's sixteen do not have; the mark is pure white
        w, h, at = q.screen_raw()
        track = gfx_mix((255, 255, 255), (0, 0, 0),
                        _kernel_define("kernel/bootsplash.c",
                                       "SPLASH_TRACK_A"))
        bar_w = min(w - 64, _kernel_define("kernel/bootsplash.c",
                                           "SPLASH_BAR_W"))
        bar_y = h // 2 + _kernel_define("kernel/bootsplash.c",
                                        "SPLASH_BAR_DY")
        left = [at(x, y) for y in range(bar_y, bar_y + 6)
                for x in range((w - bar_w) // 2, (w + bar_w) // 2)]
        check("the splash's bar is gone (%d of its pixels in the track's "
              "colour)" % left.count(track), left.count(track) == 0)

        # The step, and the part of it the serial log shows
        m = re.search(r"Nothing has moved for (\d+) s: '([^']*)'(?: - (.*))?",
                      serial)
        check("the report counts the seconds the bar stood still (%s)"
              % (m and m.group(1)), m and int(m.group(1)) == STALL_S)
        check("it names the step: 'Checking system services' - the file "
              "system (%s)" % (m and m.group(0)),
              m and m.group(2) == "Checking system services"
              and (m.group(3) or "").strip() == "the file system")
        check("the serial log agrees: ACPI said its line, the disk had "
              "not yet", "[ OK ] ACPI: tables from" in serial[:m.start()]
              and "Disk " not in serial[:m.start()] if m else False)

        # The addresses, in the kernel's own symbol table
        w = re.search(r"\[boot\] The boot thread is (running, at ([0-9a-f]+)"
                      r"|waiting)\. Calls:((?: [0-9a-f]+)*)", serial)
        syms = symbols(KERNEL)
        at = owner(syms, int(w.group(2), 16)) if w and w.group(2) else None
        calls = [owner(syms, int(a, 16))
                 for a in (w.group(3).split() if w else [])]
        print("      at %s, calls: %s" % (at, " ".join(map(str, calls))))
        check("the boot thread was caught running in the ATA driver's wait "
              "(%s)" % at, at is not None and at.startswith("ata_"))
        check("its calls go through the block layer to the file system "
              "and kmain64 (%d addresses)" % len(calls),
              any(c and c.startswith("ata_read") for c in calls)
              and any(c and c.startswith("blk_read") for c in calls)
              and "kmain64" in calls
              and calls.index("kmain64") > max(
                  i for i, c in enumerate(calls)
                  if c and c.startswith("blk_read")))

        # Let the disk go: the start was only slow
        q.cmd({"execute": "block_set_io_throttle", "arguments": {
            "id": "hd0", "bps": 0, "bps_rd": 0, "bps_wr": 0,
            "iops": 0, "iops_rd": 0, "iops_wr": 0}})
        up = q.wait_desktop(timeout=180)
        check("with the disk let go the start goes on to the desktop", up)
        check("and the console is off the screen",
              REPORT not in q.screen_fbcon())

        # The desktop has the screen: the watch must have stopped there,
        # or it would report the desktop's start STALL_S later
        time.sleep(STALL_S + 15)
        serial = q.serial()
        check("a minute on, there is still one report (%d)"
              % serial.count(REPORT), serial.count(REPORT) == 1)
        check("and the desktop is still what the screen shows",
              REPORT not in q.screen_fbcon()
              and q.wait_desktop(timeout=30))
    finally:
        q.close()
    return summary()


if __name__ == "__main__":
    sys.exit(main())
