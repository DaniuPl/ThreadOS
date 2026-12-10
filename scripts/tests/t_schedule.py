#!/usr/bin/env python3
"""ThreadOS test: the schedule - programs the desktop starts at a time.

~/.schedule (user/usched.h) names programs and the time of day to start
them; the desktop (kernel/desktop.c) reads it each minute and starts
them in the session of the person signed in, and keeps when each last
ran in ~/.schedule-ran, so that a task the machine was off for is
started once when it is next on. 'schedule' (user64/schedule.c) lists
and edits the file; Mend's copy at night is such a task (gmend --copy).

The guest's clock starts at 01:58:30 on Thursday 13 June 2030. The
home's schedule has, among others:

  daily 02:00 gclock         new: not started before 02:00, started at
                             02:00 - the guest's clock read off the
                             host's, not the line's own word
  daily 01:00 gcalc          last ran yesterday at 01:00 (the record,
                             written here under the number Python's
                             FNV-1a gives the line): missed this
                             morning while off, so started at sign-in
  daily 00:30 gnotes         ran today at 00:30: not started
  weekly sat 09:00 gpaint    not due: not started
  hourly :45 gmon            not due: not started
  dayly 03:00 oops           not a task: passed over, and named by
                             'schedule'
  daily 02:00 gmend --copy   Mend, with no window, copies the home to
                             the USB stick at 02:00 - mtools reads the
                             day's list off the stick

'schedule' lists each task with when it runs next, as Python's datetime
works it out from the guest's clock; 'schedule add' and 'schedule
remove' edit the file - read back off the disk image, with its comment
and the line that is not a task kept - and the record on the disk says
when each task ran. A second start, with ~/.schedule belonging to
somebody else, passes the file over and starts nothing, though a task
in it is overdue.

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
import ptest                 # noqa: E402
from ptest import *          # noqa: F401,F403,E402
from ptest import (check, summary, Ext2Image, make_mbr_fat_disk,  # noqa: E402
                   fat_get, MTOOLS_ENV)

START = datetime.datetime(2030, 6, 13, 1, 58, 30)
EPOCH = datetime.datetime(1970, 1, 1)
WDAYS = ["mon", "tue", "wed", "thu", "fri", "sat", "sun"]

SCHEDULE = """# the test's schedule
daily 02:00 gclock
daily 01:00 gcalc
daily 00:30 gnotes
weekly sat 09:00 gpaint
hourly :45 gmon
dayly 03:00 oops
daily 02:00 gmend --copy
"""


def fnv1a(text):
    h = 2166136261
    for b in text.encode():
        h ^= b
        h = (h * 16777619) & 0xFFFFFFFF
    return h


def minute(dt):
    return int((dt - EPOCH).total_seconds()) // 60


def next_due(line, now):
    """When a task line is next due after 'now' - datetime's arithmetic,
    not the system's"""
    f = line.split()
    if f[0] == "hourly":
        at = now.replace(minute=int(f[1][1:]), second=0, microsecond=0)
        while at <= now:
            at += datetime.timedelta(hours=1)
        return at
    if f[0] == "daily":
        h, m = map(int, f[1].split(":"))
        at = now.replace(hour=h, minute=m, second=0, microsecond=0)
        while at <= now:
            at += datetime.timedelta(days=1)
        return at
    h, m = map(int, f[2].split(":"))
    at = now.replace(hour=h, minute=m, second=0, microsecond=0)
    while at <= now or at.weekday() != WDAYS.index(f[1]):
        at += datetime.timedelta(days=1)
    return at


def make_disk(work, schedule, ran, owner=None):
    tree = os.path.join(work, "tree")
    subprocess.run(["rm", "-rf", tree])
    home = os.path.join(tree, "home/admin")
    os.makedirs(os.path.join(home, "Documents"))
    open(os.path.join(home, "Documents/notes.txt"), "wb").write(
        b"the notes, to be copied at night\n")
    open(os.path.join(home, ".schedule"), "w").write(schedule)
    open(os.path.join(home, ".schedule-ran"), "w").write(ran)
    os.makedirs(os.path.join(tree, "tmp"))
    img = os.path.join(work, "disk.img")
    subprocess.run(["rm", "-f", img])
    subprocess.run(["truncate", "-s", "64M", img], check=True)
    subprocess.run(["mke2fs", "-q", "-F", "-t", "ext2", "-b", "4096",
                    "-L", "ThreadOS", "-d", tree, img], check=True)
    if owner is not None:
        subprocess.run(["debugfs", "-w", "-R",
                        "sif /home/admin/.schedule uid %d" % owner, img],
                       check=True, capture_output=True)
    return img


def started(out, cmd):
    return "[schedule] started '%s'" % cmd in out


def main():
    print("--- the schedule ---")
    work = tempfile.mkdtemp()
    old_base = ptest.RTC_BASE
    try:
        yesterday_1am = START.replace(day=12, hour=1, minute=0, second=0)
        today_0030 = START.replace(hour=0, minute=30, second=0)
        ran = ("%08x %d\n" % (fnv1a("daily 01:00 gcalc"), minute(yesterday_1am)) +
               "%08x %d\n" % (fnv1a("daily 00:30 gnotes"), minute(today_0030)))
        img = make_disk(work, SCHEDULE, ran)
        stick = os.path.join(work, "stick.img")
        ok, start = make_mbr_fat_disk(stick, 64, fat32=False, label="MENDSTICK")
        check("mtools makes the stick", ok)
        ptest.RTC_BASE = START.isoformat()
        t0 = time.time()
        q = Qemu(KERNEL, INITRD, img, sata=True, usbdisk=stick, ram_mib=1024,
                 serial=os.path.join(work, "s.log"))
        try:
            first_start(q, t0, work)
        finally:
            q.close()
        on_disk(img, stick, start)

        # --- a second start: the file is somebody else's
        overdue = "%08x %d\n" % (fnv1a("daily 01:00 gcalc"), minute(yesterday_1am))
        img = make_disk(work, "daily 01:00 gcalc\n", overdue, owner=1234)
        t0 = time.time()
        q = Qemu(KERNEL, INITRD, img, sata=True, ram_mib=1024,
                 serial=os.path.join(work, "s2.log"))
        try:
            check("the second start reaches its desktop", q.wait_desktop())
            end = time.time() + 30
            while time.time() < end and "[schedule]" not in q.serial():
                time.sleep(0.5)
            out = q.serial()
            check("a ~/.schedule that is not the person's own is passed over",
                  "~/.schedule is not admin's own: passed over" in out)
            time.sleep(3)
            check("and nothing in it is started, though a task is overdue",
                  "[schedule] started" not in q.serial())
        finally:
            q.close()
    finally:
        ptest.RTC_BASE = old_base
        subprocess.run(["rm", "-rf", work])
    return summary()


def guest_now(t0):
    return START + datetime.timedelta(seconds=time.time() - t0)


def first_start(q, t0, work):
    check("the desktop came up", q.wait_desktop())
    # the overdue task, at the first look after sign-in
    end = time.time() + 40
    while time.time() < end and not started(q.serial(), "gcalc"):
        time.sleep(0.3)
    out = q.serial()
    g = guest_now(t0)
    check(f"the task missed while the machine was off is started at sign-in "
          f"(guest clock {g:%H:%M:%S})",
          "[schedule] started 'gcalc' (missed while off)" in out and
          g < START.replace(hour=2, minute=0, second=0))
    check("the one that ran today already is not, nor the one due at 02:00 "
          "yet", not started(out, "gnotes") and not started(out, "gclock"))

    # 02:00
    end = time.time() + 150
    while time.time() < end and not (started(q.serial(), "gclock") and
                                     started(q.serial(), "gmend --copy")):
        time.sleep(0.25)
    g = guest_now(t0)
    out = q.serial()
    two = START.replace(hour=2, minute=0, second=0)
    check(f"at 02:00 the clock and Mend are started (seen at guest "
          f"{g:%H:%M:%S})",
          started(out, "gclock") and started(out, "gmend --copy") and
          two - datetime.timedelta(seconds=3) <= g <=
          two + datetime.timedelta(seconds=15))
    end = time.time() + 60
    while time.time() < end and "[mend] copied" not in q.serial():
        time.sleep(0.3)
    m = re.search(r"\[mend\] copied (\d+) files, (\d+) new or changed, to "
                  r"MENDSTICK", q.serial())
    check(f"Mend, with no window, copies the home to the stick "
          f"({m.group(0) if m else 'nothing'})", m and int(m.group(1)) >= 1)
    out = q.serial()
    check("the tasks not due are not started",
          not any(started(out, c) for c in ("gnotes", "gpaint", "gmon")) and
          "oops" not in out)

    # 'schedule' lists them with when each runs next - typed at the
    # shell behind the desktop, which has the keys once the bare desktop
    # is clicked (the clock the schedule started has them till then)
    q.click_desktop()
    seen = len(q.serial())
    q.type_line("run schedule")
    end = time.time() + 20
    while time.time() < end and "is not a task" not in q.serial()[seen:]:
        time.sleep(0.3)
    time.sleep(1)
    listing = q.serial()[seen:]
    now = guest_now(t0)
    tasks = [ln for ln in SCHEDULE.splitlines()
             if ln and not ln.startswith("#") and not ln.startswith("dayly")]
    wrong = []
    for n, line in enumerate(tasks, 1):
        due = next_due(line, now)
        want = "%2d  %-40s next %s %d %s %02d:%02d" % (
            n, line, due.strftime("%a"), due.day, due.strftime("%b"),
            due.hour, due.minute)
        if want not in listing:
            wrong.append(want)
    check(f"'schedule' lists the six tasks, each with when it runs next as "
          f"Python's datetime has it (missing: {wrong})", not wrong)
    check("and names the line that is not a task",
          'line 7 is not a task: "dayly 03:00 oops"' in listing)

    out = q.command("run schedule add weekly sun 10:00 gtasks", "scheduled:")
    due = next_due("weekly sun 10:00 gtasks", guest_now(t0))
    check(f"'schedule add' adds a task and says when it first runs ({due:%a %d %b})",
          "scheduled: weekly sun 10:00 gtasks - first %s %d %s 10:00" %
          (due.strftime("%a"), due.day, due.strftime("%b")) in out)
    out = q.command("run schedule add weekly sun 10:00 gtasks", "already")
    check("the same task twice is not added", "already scheduled" in out)
    out = q.command("run schedule add daily 25:00 gtasks", "not a task")
    check("an hour that is not one is refused", "schedule: not a task" in out)
    out = q.command("run schedule remove 1", "removed")
    check("'schedule remove 1' takes the first task out",
          "removed: daily 02:00 gclock" in out)
    time.sleep(1)


def on_disk(img, stick, start):
    e = Ext2Image(img)
    text = (e.read("/home/admin/.schedule") or b"").decode()
    want = SCHEDULE.replace("daily 02:00 gclock\n", "") + \
        "weekly sun 10:00 gtasks\n"
    check(f"on the disk, ~/.schedule is the file edited as asked, its "
          f"comment and the line that is not a task kept ({text!r})",
          text == want)
    ran = (e.read("/home/admin/.schedule-ran") or b"").decode()
    rec = {}
    for ln in ran.splitlines():
        f = ln.split()
        if len(f) == 2:
            rec[int(f[0], 16)] = int(f[1])
    two = minute(START.replace(hour=2, minute=0, second=0))
    signin = minute(START)
    checks = {
        "daily 02:00 gmend --copy": lambda m: m == two,
        "daily 01:00 gcalc": lambda m: signin <= m < two,
        "daily 00:30 gnotes": lambda m: m == minute(START.replace(
            hour=0, minute=30, second=0)),
        "weekly sat 09:00 gpaint": lambda m: signin <= m <= two + 2,
        "hourly :45 gmon": lambda m: signin <= m <= two + 2,
    }
    bad = [k for k, ok in checks.items() if fnv1a(k) not in rec or
           not ok(rec[fnv1a(k)])]
    check(f"~/.schedule-ran says when each task ran, under its line's "
          f"number (wrong: {bad})", not bad)
    day = START.strftime("%Y-%m-%d")
    man = fat_get(stick, start, "/MEND/days/%s.txt" % day) or b""
    lines = man.decode(errors="replace").splitlines()
    check(f"the stick has the night's copy: its list names the note "
          f"({lines[1:]})",
          lines and lines[0].startswith("#mend 1 ") and
          any(ln.startswith("Documents/notes.txt\t") for ln in lines[1:]))
    note = fat_get(stick, start, "/MEND/store/%s/Documents/notes.txt" % day)
    check("and the note's bytes", note == b"the notes, to be copied at night\n")


if __name__ == "__main__":
    sys.exit(main())
