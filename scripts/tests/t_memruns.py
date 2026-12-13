#!/usr/bin/env python3
"""ThreadOS smoke test: frames in a row, when memory is in pieces.

Glass is blurred through two buffers of frames in a row
(kernel/gfx.c, blur_room), taken the first time glass is drawn and
again after the screen changes size. When the first run could be had
and the second could not, the first was kept by nobody: never given
back, and every later try - one each time glass is drawn - took
another, for as long as memory stayed in pieces.

Where a program's frames lie is the one thing a program cannot arrange,
so the kernel's shell does it ('lowmem'): it takes every run of a
buffer's length there is, then gives back one that lies between two it
holds - exactly one such run is left on the machine. Glass drawn then
('shape blur') must say it could not be, and leave that run free: the
shell takes it again. With memory whole again glass is drawn, and the
memory in use is what it was before plus the two buffers - nothing
lost on the way.

Run on its own or through scripts/run_tests.py.
"""

import os
import re
import sys
import tempfile

sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
from ptest import *          # noqa: F401,F403
from ptest import check, summary, no64, TEXT_MODE

PROMPT = "thread64>"
# kernel/gfx.c: blur_px starts at this many pixels, or an eighth of the
# screen when that is more
BLUR_PX = 81920


def frames_used(q):
    out = q.command("mem", "KiB free)", timeout=20, line=True)
    m = re.search(r"frames (\d+)/(\d+) used", out)
    return int(m.group(1)) if m else None


def blur(q):
    out = q.command("shape blur 2 20 20", "shape: blur", timeout=30,
                    line=True)
    m = re.search(r"shape: blur (drawn|too large)", out)
    return m.group(1) if m else out[-200:]


def runs(q):
    log = q.serial()
    fb = re.search(r"Framebuffer: (\d+)x(\d+)", log)
    check("the kernel says how large its screen is (%s)"
          % (fb.group(0) if fb else "nothing"), fb is not None)
    if not fb:
        return
    px = max(BLUR_PX, int(fb.group(1)) * int(fb.group(2)) // 8)
    pages = (px * 4 + 4095) // 4096

    q.command("login admin", "password:", timeout=20)
    q.command("thread", "logged in as", timeout=30)
    before = frames_used(q)

    out = q.command("lowmem hold %d" % pages, "lowmem: holding", timeout=120,
                    line=True)
    m = re.search(r"holding (\d+) runs of %d pages, no more to be had"
                  % pages, out)
    check("the shell takes every run of %d frames there is (%s)"
          % (pages, m.group(0) if m else out[-200:]),
          m is not None and int(m.group(1)) >= 3)
    if not m:
        return
    out = q.command("lowmem give", "lowmem: ", timeout=20, line=True)
    check("and gives back one between two it holds",
          "gave back one run of %d pages, between two held" % pages in out)
    # That one is there, and no other: taken, nothing more is to be had
    out = q.command("lowmem take", "lowmem: ", timeout=20, line=True)
    out2 = q.command("lowmem take", "lowmem: ", timeout=20, line=True)
    check("one run of %d frames is left on the machine, and only one"
          % pages,
          "took a run of %d pages" % pages in out and
          "no run of %d pages" % pages in out2)
    out = q.command("lowmem give", "lowmem: ", timeout=20, line=True)
    check("it is given back again", "gave back one run" in out)

    got = blur(q)
    check("glass with room for one buffer of two is not drawn (%s)" % got,
          got == "too large")
    out = q.command("lowmem take", "lowmem: ", timeout=20, line=True)
    check("and the run it found is free again afterwards: the shell "
          "takes it (%s)" % out.strip().split("\n")[-1],
          "took a run of %d pages" % pages in out)

    out = q.command("lowmem free", "lowmem: gave back", timeout=60,
                    line=True)
    check("every run goes back", re.search(r"gave back \d+ runs", out)
          is not None)
    got = blur(q)
    check("with memory whole again, glass is drawn (%s)" % got,
          got == "drawn")
    after = frames_used(q)
    check("and the memory in use is what it was plus the two buffers: "
          "%s frames used before, %s after, %d a buffer"
          % (before, after, pages),
          before is not None and after is not None and
          abs(after - before - 2 * pages) < pages // 2)


def main():
    print()
    print("--- frames in a row when memory is in pieces ---")
    reason = no64()
    if reason:
        print("SKIPPED: " + reason)
        return summary()
    slog = tempfile.mktemp(suffix=".log")
    q = Qemu(KERNEL, INITRD, append=TEXT_MODE, serial=slog, ram_mib=256,
             qemu="qemu-system-x86_64")
    try:
        q.wait_serial(PROMPT, timeout=120)
        runs(q)
    finally:
        q.close()
        if os.path.exists(slog):
            os.unlink(slog)
    return summary()


sys.exit(main())
