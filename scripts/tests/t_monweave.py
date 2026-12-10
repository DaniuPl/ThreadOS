#!/usr/bin/env python3
"""ThreadOS test: Monitor, drawn in Weave, with the kernel's figures.

user/gmon.c draws itself as docs/weave/canvas/MonitorW.dc.html has it
when the style is Weave: the cores, the memory, the disk and the
network as cards with a line of the last minute each, and under them
the programs - what each takes of the processor and the memory, what
goes through its sockets, its threads - with End it on each. The
figures are new in the kernel: ticks each core had work in and each
thread was found running on (scheduler_tick), the pages of a
program's space, the disks' and the network card's bytes
(SYS64_MACHSTAT, SYS64_PROCSTAT).

On two cores, an AHCI disk and an RTL8139, at the design's screen
size, with 'hog' running - a program that touches 48 MiB, every page,
and then spins:

  Monitor opens in the design's window
  hog heads the list, with a share of the processor a program that
  never stops takes of two cores (a core's worth: 30..55 %), the 48
  MiB it touched (48..50 MiB: its own image and stack are a few pages
  more), and 1 thread; the Cores card says at least what hog takes
  the Disk card names the AHCI disk QEMU was given (SATA), the Network
  card the card it was given (RTL8139)
  End it on hog's row ends it: the kernel says it was killed, and its
  row goes
  Cores lists the cores QEMU was given - Core 0 and Core 1, no third

Run on its own or through scripts/run_tests.py.
"""

import os
import re
import subprocess
import sys
import tempfile
import time

sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
from ptest import *          # noqa: F401,F403
from ptest import (check, summary, LOOK, _kernel_define, UiFont, rgb)

L = LOOK
SRC = "user/gmon.c"
SW, SH = 1440, 900


def d(name):
    return _kernel_define(SRC, name)


def width(s, face, px):
    f = UiFont.shared(px, face)
    return (sum(f.glyph(c)[0] for c in s) + 63) >> 6


def baseline(top, h, px):
    return top + (h + (px * 73 + 50) // 100) // 2


def mib(text):
    """'48.2 MiB' -> 48.2; anything else -> None"""
    m = re.fullmatch(r"([0-9]+)(?:[.,]([0-9]))? (KiB|MiB|GiB|B)", text)
    if not m:
        return None
    v = int(m.group(1)) + (int(m.group(2)) / 10 if m.group(2) else 0)
    return v * {"B": 1 / 1048576, "KiB": 1 / 1024, "MiB": 1,
                "GiB": 1024}[m.group(3)]


def main():
    print("--- Monitor in Weave ---")
    work = tempfile.mkdtemp()
    try:
        tree = os.path.join(work, "tree")
        os.makedirs(os.path.join(tree, "home/admin"))
        img = os.path.join(work, "disk.img")
        subprocess.run(["truncate", "-s", "64M", img], check=True)
        subprocess.run(["mke2fs", "-q", "-F", "-t", "ext2", "-b", "4096",
                        "-L", "ThreadOS", "-d", tree, img], check=True)
        q = Qemu(KERNEL, INITRD, img, sata=True, ram_mib=1024, edid=(SW, SH),
                 cpus=2, serial=os.path.join(work, "s.log"))
        try:
            run(q)
        finally:
            q.close()
    finally:
        subprocess.run(["rm", "-rf", work])
    return summary()


def run(q):
    check("the desktop came up", q.wait_desktop())
    W, H = q.size()
    away = (W - 4, H // 2)
    q.click_desktop()
    check("'layout weave'", "saved" in q.sudo("set layout weave", "saved"))
    end = time.time() + 10
    while time.time() < end and "the Weave style" not in q.serial():
        time.sleep(0.3)
    time.sleep(2)
    R = L["WEAVE_WIN_R"]
    acc = rgb(L["NIGHT_ACCENT"])

    def front(timeout=30):
        last = None
        end = time.time() + timeout
        while time.time() < end:
            q.mouse_goto(*away)
            _, _, at = q.screen_raw()
            got = None
            for y in range(0, H - 200):
                for x in range(0, W - 100, 2):
                    if at(x, y) == acc and at(x + 99, y) == acc and \
                            at(x, y + 2) == acc and at(x, y + 3) != acc:
                        got = (x - R, y)
                        break
                if got:
                    break
            if got and got == last:
                return got
            last = got
            time.sleep(0.5)
        return None

    def wait_after(seen, text, timeout=20):
        end = time.time() + timeout
        while time.time() < end:
            out = q.serial()[seen:]
            if text in out:
                return out
            time.sleep(0.2)
        return q.serial()[seen:]

    q.type_line("runw hog 48")
    out = wait_after(0, "[hog] holding 48 MiB", 30)
    check("hog holds its 48 MiB", "[hog] holding 48 MiB" in out)
    seen = len(q.serial())
    q.type_line("runw gmon")
    out = wait_after(seen, "[monitor] weave", 60)
    fw = front()
    m = re.search(r"\[monitor\] weave (\d+) (\d+)", out)
    check(f"Monitor opens in Weave ({fw}, {m.group(0) if m else None})",
          fw is not None and m is not None and
          (int(m.group(1)), int(m.group(2))) == (d("WV_W"), d("WV_H")))
    if not fw or not m:
        return
    ox, oy = fw[0] + 1, fw[1] + L["WEAVE_TITLE_H"] + 1
    cw, ch = d("WV_W"), d("WV_H")
    pad = d("WV_PAD")
    ty = d("WV_CARDS_Y") + d("WV_CARD_H") + d("WV_GAP")
    rows_y0 = ty + d("WV_HEAD_H")
    row_h = d("WV_ROW_H")
    rpx = d("WV_ROW_PX")
    px0, px1 = pad + 16, cw - pad - 16
    name_x = px0 + d("WV_TILE") + 10
    gap = d("WV_COL_GAP")
    end_x = px1 - d("WV_END_W")
    th_x = end_x - gap - d("WV_TH_W")
    net_x = th_x - gap - d("WV_NET_W")
    mem_x = net_x - gap - d("WV_MEM_W")
    cpu_x = mem_x - gap - d("WV_CPU_W")

    def rows(scr=None):
        """The list as [(name, cpu, memory, threads)]"""
        scr = scr or q.screen_raw()
        got = []
        for i in range((ch - pad - rows_y0) // row_h):
            y = rows_y0 + i * row_h
            b = oy + baseline(y, row_h, rpx)
            name = max((q.read_ui(ox + name_x, b, 200, px=rpx, face=f,
                                  screen=scr) for f in ("inter", "interb")),
                       key=len)
            if not name:
                break
            cpu = q.find_ui(ox + cpu_x, ox + cpu_x + d("WV_CPU_W") + 1, b,
                            px=rpx, face="jbmono", screen=scr)
            mem = q.find_ui(ox + mem_x, ox + mem_x + d("WV_MEM_W") + 1, b,
                            px=rpx, face="jbmono", screen=scr)
            th = q.find_ui(ox + th_x, ox + th_x + d("WV_TH_W") + 1, b,
                           px=rpx, face="jbmono", screen=scr)
            got.append((name, cpu, mem, th))
        return got

    def pct(s):
        m = re.fullmatch(r"(\d+) %", s or "")
        return int(m.group(1)) if m else None

    # --- hog in the list ------------------------------------------------
    listed = []
    hog = None
    end = time.time() + 30
    while time.time() < end:
        q.mouse_goto(*away)
        # One picture for the list and the cards: both change every second
        scr = q.screen_raw()
        listed = rows(scr)
        hog = next((r for r in listed if r[0] == "hog"), None)
        if hog and pct(hog[1]) is not None and pct(hog[1]) >= 30 and \
                listed[0][0] == "hog":
            break
        time.sleep(1)
    print(f"      the list: {listed}")
    c = pct(hog[1]) if hog else None
    mm = mib(hog[2]) if hog else None
    check(f"hog heads the list with a core's worth of two (30..55 %: "
          f"{hog[1] if hog else None})",
          hog is not None and listed[0][0] == "hog" and c is not None and
          30 <= c <= 55)
    check(f"its memory is the 48 MiB it touched, and a little ({hog[2] if hog else None})",
          mm is not None and 48 <= mm <= 50)
    check(f"one thread ({hog[3] if hog else None})", hog is not None and
          hog[3] == "1")

    # --- the cards ------------------------------------------------------
    cwid = (cw - 2 * pad - 3 * d("WV_GAP")) // 4
    cy = d("WV_CARDS_Y")

    def card_value(k):
        x = pad + k * (cwid + d("WV_GAP"))
        return q.find_ui(ox + x + cwid // 2, ox + x + cwid - 8,
                         oy + cy + d("WV_VALUE_BASE"), px=d("WV_VALUE_PX"),
                         face="jbmono", screen=scr)

    def card_sub(k):
        x = pad + k * (cwid + d("WV_GAP"))
        return q.read_ui(ox + x + d("WV_CARD_IN"), oy + cy + d("WV_SUB_BASE"),
                         cwid - 2 * d("WV_CARD_IN"), px=d("WV_SUB_PX"),
                         face="inter", screen=scr,
                         charset=UiFont.CHARSET + "·")
    cores = pct(card_value(0))
    check(f"the Cores card says at least what hog takes "
          f"({card_value(0)!r} >= {c})",
          cores is not None and c is not None and cores >= c - 2)
    disk, net = card_sub(2), card_sub(3)
    check(f"the Disk card names the AHCI disk ({disk!r}) and the Network "
          f"card the RTL8139 ({net!r})",
          disk.startswith("SATA") and net.startswith("RTL8139"))

    # --- End it -----------------------------------------------------------
    at = next((i for i, r in enumerate(listed) if r[0] == "hog"), None)
    seen = len(q.serial())
    if at is not None:
        bw = width("End it", "interb", d("WV_BTN_PX")) + 20
        q.click(ox + px1 - bw // 2, oy + rows_y0 + at * row_h + row_h // 2)
        q.mouse_goto(*away)
    out = wait_after(seen, "(hog) killed", 10)
    gone = None
    end = time.time() + 10
    while time.time() < end:
        q.mouse_goto(*away)
        names = [r[0] for r in rows()]
        if "hog" not in names:
            gone = names
            break
        time.sleep(1)
    check(f"End it ends hog: the kernel says so, and its row goes ({gone})",
          "[monitor] ended hog" in out and "(hog) killed" in out and
          gone is not None)

    # --- Cores --------------------------------------------------------------
    tx = pad + 3
    widths = [width(n, "interb", d("WV_SEG_PX")) + 2 * d("WV_SEG_IN")
              for n in ("Programs", "Cores", "Disks", "Network")]
    x_cores = tx + widths[0] + 2 + widths[1] // 2
    seen = len(q.serial())
    q.click(ox + x_cores, oy + d("WV_SEG_Y") + d("WV_SEG_H") // 2)
    q.mouse_goto(*away)
    out = wait_after(seen, "[monitor] tab Cores", 10)
    time.sleep(1.5)
    scr = q.screen_raw()
    names = []
    for i in range(4):
        y = rows_y0 + i * row_h
        names.append(q.read_ui(ox + name_x, oy + baseline(y, row_h, rpx), 200,
                               px=rpx, face="inter", screen=scr))
    check(f"Cores lists the two cores QEMU was given ({names})",
          "[monitor] tab Cores" in out and names[:2] == ["Core 0", "Core 1"]
          and names[2] == "")
    q.sendkey("alt-f4")
    time.sleep(1)


if __name__ == "__main__":
    sys.exit(main())
