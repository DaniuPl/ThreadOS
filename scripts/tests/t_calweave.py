#!/usr/bin/env python3
"""ThreadOS test: Calendar, drawn in Weave, on an iCalendar file.

user/gcal.c draws itself as docs/weave/canvas/Calendar.dc.html has it
when the style is Weave - the week by the hour, the month small at the
side, the calendars to show or hide - and keeps its events in
~/.calendar.ics, an iCalendar file (RFC 5545). The file here is written
as another program would write one: CRLF lines, a title folded over
two lines with an escaped comma, an event that ends by DURATION, an
all-day one, one with a place and an alarm this calendar does not
draw. The guest's clock is fixed (ptest's RTC_BASE: Thursday 13 June
2030, 12:34), so the week is known.

  Calendar opens in Weave, reads the file's 9 events and 4 calendars,
  and shows the week of 10 June: "10 – 16 June" over it
  each event is where its day and hours put it - its title read off
  the screen inside its block: Stand-up, Kernel review (and "10:00 –
  11:30", from PT1H30M), Gym, Design review, Tea with Ania, Release
  0.1.0, and the folded title unfolded and unescaped ("Week notes,
  plans..."); the all-day "Birthday: Ola" on Sunday's head
  now is a line in the accent across Thursday, at 12:3x
  Work hidden takes Stand-up and Kernel review off the week and leaves
  Gym; shown again, they come back
  a click on Wednesday at 15:10 makes an event at 15:00; "Dentist"
  typed and Enter keeps it and saves the file, and it is drawn there
  Gym opened and Down twice moves it to 9:30; Enter saves
  Tea with Ania opened, Delete takes it away
  Month says "June 2030" and puts "10:00 Release 0.1.0" in 14 June's
  square; Right goes to "July 2030", Home back; Day says "Thursday 13
  June" with Design review in it

and the file, read off the disk image afterwards, is parsed by the
icalendar library (an implementation of RFC 5545 that is not ours):
the events are those left, Gym at 9:30-10:30, Dentist at 15:00-16:00
with a UID and a DTSTAMP, Kernel review ending at 11:30, the birthday
a DATE, Design review with its LOCATION and its alarm, the folded
title whole, X-WR-CALNAME kept; and every line is CRLF and no longer
than 75 octets.

Run on its own or through scripts/run_tests.py.
"""

import datetime
import os
import re
import subprocess
import sys
import tempfile
import time

sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
from ptest import *          # noqa: F401,F403
from ptest import (check, summary, LOOK, _kernel_define, UiFont, rgb,
                   Ext2Image)

L = LOOK
SRC = "user/gcal.c"
SW, SH = 1440, 900

LONG = ("Week notes, plans and a long title that goes on to be folded "
        "under itself")

ICS = """BEGIN:VCALENDAR
VERSION:2.0
PRODID:-//Test//Test//EN
X-WR-CALNAME:Mine
BEGIN:VEVENT
UID:a1
DTSTAMP:20300601T100000Z
DTSTART:20300610T090000
DTEND:20300610T100000
SUMMARY:Stand-up
CATEGORIES:Work
END:VEVENT
BEGIN:VEVENT
UID:a2
DTSTAMP:20300601T100000Z
DTSTART:20300610T130000
DTEND:20300610T150000
SUMMARY:Weave: shuttle states
CATEGORIES:ThreadOS
END:VEVENT
BEGIN:VEVENT
UID:a3
DTSTAMP:20300601T100000Z
DTSTART:20300611T100000
DURATION:PT1H30M
SUMMARY:Kernel review
CATEGORIES:Work
END:VEVENT
BEGIN:VEVENT
UID:a4
DTSTAMP:20300601T100000Z
DTSTART:20300612T083000
DTEND:20300612T093000
SUMMARY:Gym
CATEGORIES:Home
END:VEVENT
BEGIN:VEVENT
UID:a5
DTSTAMP:20300601T100000Z
DTSTART:20300613T110000
DTEND:20300613T123000
SUMMARY:Design review
CATEGORIES:ThreadOS
LOCATION:Room 4
BEGIN:VALARM
ACTION:DISPLAY
TRIGGER:-PT15M
DESCRIPTION:Soon
END:VALARM
END:VEVENT
BEGIN:VEVENT
UID:a6
DTSTAMP:20300601T100000Z
DTSTART:20300613T170000
DTEND:20300613T180000
SUMMARY:Tea with Ania
CATEGORIES:Home
END:VEVENT
BEGIN:VEVENT
UID:a7
DTSTAMP:20300601T100000Z
DTSTART:20300614T100000
DURATION:PT2H
SUMMARY:Release 0.1.0
CATEGORIES:ThreadOS
END:VEVENT
BEGIN:VEVENT
UID:a8
DTSTAMP:20300601T100000Z
DTSTART;VALUE=DATE:20300616
DTEND;VALUE=DATE:20300617
SUMMARY:Birthday: Ola
CATEGORIES:Birthdays
END:VEVENT
BEGIN:VEVENT
UID:a9
DTSTAMP:20300601T100000Z
DTSTART:20300614T150000
DTEND:20300614T160000
SUMMARY:Week notes\\, plans and a long title that goes on to be fol
 ded under itself
CATEGORIES:Work
END:VEVENT
END:VCALENDAR
""".replace("\n", "\r\n")


def d(name):
    return _kernel_define(SRC, name)


def width(s, face, px):
    f = UiFont.shared(px, face)
    return (sum(f.glyph(c)[0] for c in s) + 63) >> 6


def baseline(top, h, px):
    return top + (h + (px * 73 + 50) // 100) // 2


CHARS = UiFont.CHARSET + "–"


def main():
    print("--- Calendar in Weave ---")
    try:
        import icalendar
    except ImportError:
        check("the icalendar library is there to read the file with "
              "(pip install icalendar)", False)
        return summary()
    work = tempfile.mkdtemp()
    try:
        tree = os.path.join(work, "tree")
        os.makedirs(os.path.join(tree, "home/admin"))
        with open(os.path.join(tree, "home/admin/.calendar.ics"), "w",
                  newline="") as fh:
            fh.write(ICS)
        img = os.path.join(work, "disk.img")
        subprocess.run(["truncate", "-s", "64M", img], check=True)
        subprocess.run(["mke2fs", "-q", "-F", "-t", "ext2", "-b", "4096",
                        "-L", "ThreadOS", "-d", tree, img], check=True)
        q = Qemu(KERNEL, INITRD, img, sata=True, ram_mib=1024, edid=(SW, SH),
                 serial=os.path.join(work, "s.log"))
        try:
            run(q)
        finally:
            q.close()
        the_file(icalendar, Ext2Image(img).read("/home/admin/.calendar.ics"))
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
        # To the end of the line: what a program says about a
        # step - figures, names - follows the words waited for
        return q.wait_after(seen, text, timeout, line=True)

    q.type_line("cd /home/admin")
    time.sleep(0.5)
    seen = len(q.serial())
    q.type_line("runw gcal")
    out = wait_after(seen, "[calendar] view", 60)
    fw = front()
    m = re.search(r"\[calendar\] weave (\d+) (\d+)", out)
    check(f"Calendar opens in Weave ({fw}, {m.group(0) if m else None})",
          fw is not None and m is not None and
          (int(m.group(1)), int(m.group(2))) == (d("WV_W"), d("WV_H")))
    check("it reads the file: 9 events, 4 calendars, the week of 10 June",
          "[calendar] file /home/admin/.calendar.ics: 9 events, 4 calendars"
          in out and "[calendar] view Week 2030-06-10" in out)
    if not fw or not m:
        return
    ox, oy = fw[0] + 1, fw[1] + L["WEAVE_TITLE_H"] + 1
    cw, ch = d("WV_W"), d("WV_H")
    side = d("WV_SIDE_W")
    gx0 = side + d("WV_GUTTER")
    gy0 = d("WV_HEAD_H") + d("WV_DAYS_H")
    hour_h = d("WV_HOUR_H")
    top = d("WV_START_HOUR")

    def col(i, nd=7):
        return gx0 + i * ((cw - gx0) // nd)

    def colw(i, nd=7):
        return cw - col(i, nd) if i == nd - 1 else (cw - gx0) // nd

    def head_title(scr=None):
        return q.read_ui(ox + side + 18,
                         oy + baseline(0, d("WV_HEAD_H"), d("WV_TITLE_PX")),
                         600, px=d("WV_TITLE_PX"), face="interb",
                         screen=scr, charset=CHARS)

    def block_at(day, start, nd=7, scr=None, what="title"):
        """The title (or time) of the block an event starting at 'start'
        on column 'day' would be drawn as - one lane"""
        x = ox + col(day, nd) + 4
        y = oy + gy0 + (start - top * 60) * hour_h // 60 + 2
        if what == "title":
            return q.read_ui(x + 8, y + 3 + 4 + d("WV_EV_PX"),
                             colw(day, nd) - 16, px=d("WV_EV_PX"),
                             face="interb", screen=scr, charset=CHARS)
        return q.read_ui(x + 8, y + 3 + 4 + d("WV_EV_PX") + 15,
                         colw(day, nd) - 16, px=d("WV_EVT_PX"),
                         face="inter", screen=scr, charset=CHARS)

    def poll(fn, want, timeout=10):
        got = None
        end = time.time() + timeout
        while time.time() < end:
            q.mouse_goto(*away)
            got = fn()
            if want(got):
                return got
            time.sleep(0.3)
        return got

    # --- the week ------------------------------------------------------
    t = poll(head_title, lambda s: s == "10 – 16 June")
    check(f"the week's name: {t!r}", t == "10 – 16 June")
    scr = q.screen_raw()
    want = [(0, 9 * 60, "Stand-up"), (1, 10 * 60, "Kernel review"),
            (2, 8 * 60 + 30, "Gym"), (3, 11 * 60, "Design review"),
            (3, 17 * 60, "Tea with Ania"), (4, 10 * 60, "Release 0.1.0")]
    got = [(day, s, block_at(day, s, scr=scr)) for day, s, _ in want]
    print(f"      the blocks: {[g[2] for g in got]}")
    check("each event is on its day at its hour",
          [g[2] for g in got] == [w[2] for w in want])
    kt = block_at(1, 10 * 60, scr=scr, what="time")
    check(f"Kernel review ends where its DURATION puts it ({kt!r})",
          kt == "10:00 – 11:30")
    wn = block_at(4, 15 * 60, scr=scr)
    check(f"the folded title, unfolded and unescaped ({wn!r})",
          wn.startswith("Week notes, plans"))
    sun = col(6)
    bday = q.read_ui(ox + sun + 16,
                     oy + baseline(d("WV_HEAD_H") + d("WV_ALLDAY_Y"),
                                   d("WV_ALLDAY_H"), d("WV_ALLDAY_PX")),
                     colw(6) - 24, px=d("WV_ALLDAY_PX"), face="interb",
                     screen=scr)
    check(f"the all-day event on Sunday's head ({bday!r})",
          bday == "Birthday: Ola")
    # now: 12:34 at boot, a minute or few later now
    _, _, at = scr
    tx = ox + col(3) + colw(3) // 2
    ys = [y for y in range(oy + gy0, oy + ch) if at(tx, y) == acc]
    lo = oy + gy0 + (12 * 60 + 34 - top * 60) * hour_h // 60
    hi = oy + gy0 + (12 * 60 + 45 - top * 60) * hour_h // 60
    check(f"now is a line across Thursday at 12:3x (rows {ys[:4]}, "
          f"{lo}..{hi})", bool(ys) and lo <= ys[0] <= hi and
          len(ys) <= 3)

    # --- a calendar hidden and shown ------------------------------------
    rows = {}
    for i in range(4):
        y = d("WV_CAL_LIST_Y") + i * d("WV_CAL_ROW")
        rows[q.read_ui(ox + d("WV_SIDE_PAD") + 26,
                       oy + baseline(y, d("WV_CAL_ROW"), d("WV_CAL_PX")),
                       180, px=d("WV_CAL_PX"), face="inter",
                       screen=scr)] = y
    check(f"the calendars, as the file has them ({list(rows)})",
          sorted(rows) == ["Birthdays", "Home", "ThreadOS", "Work"])
    if "Work" in rows:
        seen = len(q.serial())
        q.click(ox + d("WV_SIDE_PAD") + 40, oy + rows["Work"] + 13)
        wait_after(seen, "[calendar] hid Work")
        s2 = poll(lambda: (block_at(0, 9 * 60), block_at(1, 10 * 60),
                           block_at(2, 8 * 60 + 30)),
                  lambda g: g[0] != "Stand-up" and g[1] != "Kernel review")
        check(f"Work hidden: Stand-up and Kernel review go, Gym stays "
              f"({s2})", s2[0] != "Stand-up" and s2[1] != "Kernel review"
              and s2[2] == "Gym")
        seen = len(q.serial())
        q.click(ox + d("WV_SIDE_PAD") + 40, oy + rows["Work"] + 13)
        wait_after(seen, "[calendar] showed Work")
        s3 = poll(lambda: (block_at(0, 9 * 60), block_at(1, 10 * 60)),
                  lambda g: g == ("Stand-up", "Kernel review"))
        check(f"shown again, they come back ({s3})",
              s3 == ("Stand-up", "Kernel review"))

    # --- a new event ----------------------------------------------------
    seen = len(q.serial())
    q.click(ox + col(2) + colw(2) // 2,
            oy + gy0 + (15 * 60 + 10 - top * 60) * hour_h // 60)
    out = wait_after(seen, "[calendar] new")
    check("a click on Wednesday at 15:10 makes an event at 15:00",
          "[calendar] new 20300612T150000" in out)
    q.type_line("Dentist")
    out = wait_after(seen, "[calendar] saved")
    check("'Dentist' and Enter keep it and save the file",
          "[calendar] kept Dentist" in out and
          "[calendar] saved 10 events" in out)
    dt = poll(lambda: block_at(2, 15 * 60), lambda s: s == "Dentist")
    check(f"and it is drawn there ({dt!r})", dt == "Dentist")

    # --- Gym, moved -------------------------------------------------------
    seen = len(q.serial())
    gy = oy + gy0 + (8 * 60 + 30 - top * 60) * hour_h // 60 + 12
    q.click(ox + col(2) + 30, gy)
    wait_after(seen, "[calendar] opened Gym")
    q.sendkey("down")
    q.sendkey("down")
    time.sleep(0.5)
    q.sendkey("ret")
    out = wait_after(seen, "[calendar] saved")
    g = poll(lambda: block_at(2, 9 * 60 + 30), lambda s: s == "Gym")
    check(f"Gym opened, Down twice: it is at 9:30 ({g!r}), and saved",
          "[calendar] opened Gym" in out and "[calendar] saved" in out
          and g == "Gym")

    # --- Tea with Ania, deleted -----------------------------------------
    seen = len(q.serial())
    bx = col(3) + 4
    by = gy0 + (17 * 60 - top * 60) * hour_h // 60 + 2
    bw = colw(3) - 8
    q.click(ox + bx + 30, oy + by + 12)
    wait_after(seen, "[calendar] opened Tea with Ania")
    # where the event, opened, stands: beside its block, inside the window
    pw, pin = d("WV_POP_W"), d("WV_POP_PAD")
    px = bx + bw + 8
    if px + pw > cw - 8:
        px = bx - 8 - pw
    nrows, rx = 1, 0
    for name in ("Work", "ThreadOS", "Home", "Birthdays"):
        w_ = 16 + 6 + width(name, "inter", d("WV_POP_PX")) + 12
        if rx and rx + w_ > pw - 2 * pin:
            nrows += 1
            rx = 0
        rx += w_
    ph = (3 + pin + 22 + 20 + 10 + nrows * d("WV_POP_CHIP_H") + 10 +
          d("WV_POP_BTN_H") + pin)
    py = by
    if py + ph > ch - 8:
        py = ch - 8 - ph
    btn_y = py + ph - pin - d("WV_POP_BTN_H")
    btn_w = (pw - 2 * pin - 10) // 2
    q.click(ox + px + pin + btn_w // 2, oy + btn_y + d("WV_POP_BTN_H") // 2)
    # The save, said after the deletion
    out = wait_after(seen, "[calendar] saved")
    gone = poll(lambda: block_at(3, 17 * 60), lambda s: s != "Tea with Ania")
    check(f"Delete takes Tea with Ania away ({gone!r})",
          "[calendar] deleted Tea with Ania" in out and
          "[calendar] saved 9 events" in out and gone != "Tea with Ania")

    # --- Month, Day -------------------------------------------------------
    def seg(i):
        return q.click(ox + seg_x(i), oy + d("WV_HEAD_H") // 2)

    def seg_x(i):
        total = 6 + sum(width(n, "interb", d("WV_BTN_PX")) + 24
                        for n in ("Day", "Week", "Month"))
        x = cw - 18 - total + 3
        for n in ("Day", "Week", "Month")[:i]:
            x += width(n, "interb", d("WV_BTN_PX")) + 24
        return x + (width(("Day", "Week", "Month")[i], "interb",
                          d("WV_BTN_PX")) + 24) // 2

    seen = len(q.serial())
    seg(2)
    out = wait_after(seen, "[calendar] view Month")
    t = poll(head_title, lambda s: s == "June 2030")
    mcol = (cw - side) // 7
    mgy = d("WV_HEAD_H") + d("WV_MONTH_DOW_H")
    cell_h = (ch - mgy) // 6
    # June 2030 starts on a Saturday: the grid on Monday 27 May; 14 June
    # is in its third row, fifth column
    cx, cy = side + 4 * mcol, mgy + 2 * cell_h
    chip = q.read_ui(ox + cx + 18, oy + baseline(cy + 32, d("WV_MCHIP_H") - 2,
                                                 d("WV_ALLDAY_PX")),
                     mcol - 24, px=d("WV_ALLDAY_PX"), face="inter",
                     charset=CHARS)
    check(f"Month: {t!r}, the grid from 27 May, and 14 June's square says "
          f"{chip!r}", t == "June 2030" and
          "[calendar] view Month 2030-05-27" in out and
          chip.startswith("10:00 Release"))
    seen = len(q.serial())
    q.sendkey("right")
    t = poll(head_title, lambda s: s == "July 2030")
    q.sendkey("home")
    t2 = poll(head_title, lambda s: s == "June 2030")
    check(f"Right goes to {t!r}, Home back to {t2!r}",
          t == "July 2030" and t2 == "June 2030")
    seen = len(q.serial())
    seg(0)
    out = wait_after(seen, "[calendar] view Day")
    t = poll(head_title, lambda s: s == "Thursday 13 June")
    dr = poll(lambda: block_at(0, 11 * 60, nd=1), lambda s: s ==
              "Design review")
    check(f"Day: {t!r}, with {dr!r} in it", t == "Thursday 13 June" and
          "[calendar] view Day 2030-06-13" in out and dr == "Design review")
    time.sleep(1)


def the_file(icalendar, data):
    check("the file is on the disk image", bool(data))
    if not data:
        return
    lines = data.split(b"\r\n")
    check("every line ends in CRLF, none longer than 75 octets",
          lines[-1] == b"" and all(b"\n" not in l and len(l) <= 75
                                   for l in lines[:-1]))
    try:
        cal = icalendar.Calendar.from_ical(data)
    except Exception as e:          # noqa: BLE001
        check(f"icalendar reads the file ({e})", False)
        return
    check(f"X-WR-CALNAME kept ({cal.get('X-WR-CALNAME')!r})",
          str(cal.get("X-WR-CALNAME")) == "Mine")
    evs = {str(e.get("SUMMARY")): e for e in cal.walk("VEVENT")}
    check(f"the events left: {sorted(evs)}", sorted(evs) == sorted([
        "Stand-up", "Weave: shuttle states", "Kernel review", "Gym",
        "Design review", "Release 0.1.0", "Birthday: Ola", LONG,
        "Dentist"]))

    def span(name):
        e = evs.get(name)
        if e is None:
            return None
        s = e.decoded("DTSTART")
        if "DTEND" in e:
            return s, e.decoded("DTEND")
        return s, s + e.decoded("DURATION")

    dt = datetime.datetime
    check(f"Gym at 9:30-10:30 ({span('Gym')})",
          span("Gym") == (dt(2030, 6, 12, 9, 30), dt(2030, 6, 12, 10, 30)))
    den = evs.get("Dentist")
    check(f"Dentist at 15:00-16:00, in a calendar, with a UID and a DTSTAMP "
          f"({span('Dentist')})",
          span("Dentist") == (dt(2030, 6, 12, 15), dt(2030, 6, 12, 16)) and
          den is not None and str(den.get("UID", "")) and
          "DTSTAMP" in den and str(den.get("CATEGORIES").cats[0]) == "Work")
    check(f"Kernel review ends at 11:30 ({span('Kernel review')})",
          span("Kernel review") == (dt(2030, 6, 11, 10),
                                     dt(2030, 6, 11, 11, 30)))
    b = span("Birthday: Ola")
    check(f"the birthday is a DATE, one day ({b})",
          b == (datetime.date(2030, 6, 16), datetime.date(2030, 6, 17)))
    dr = evs.get("Design review")
    alarms = list(dr.walk("VALARM")) if dr is not None else []
    check("Design review keeps its LOCATION and its alarm",
          dr is not None and str(dr.get("LOCATION")) == "Room 4" and
          len(alarms) == 1 and
          alarms[0].decoded("TRIGGER") == datetime.timedelta(minutes=-15))
    uids = [str(e.get("UID")) for e in cal.walk("VEVENT")]
    check("the UIDs are the file's, and the new one's own",
          len(set(uids)) == len(uids) and
          {"a1", "a2", "a3", "a4", "a5", "a7", "a8", "a9"} <= set(uids))


if __name__ == "__main__":
    sys.exit(main())
