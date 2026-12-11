#!/usr/bin/env python3
"""ThreadOS smoke test: Now Playing in the phone's shade.

Weft on the phone tells the system what a page plays
(SYS64_NOW_PLAYING); the pulled-down shade puts it in a card at the
head of the notifications, with play or pause for it (kernelarm64/
mobile.c: np_card). A page's thirty seconds of a 1000 Hz tone, started
by a tap, and the shade pulled down over it:

  before anything plays there is no card - the notifications' heading
  where it always is, nothing white where the card's button would be

  as it plays, the card: "Now Playing", the page's title, and a white
  circle with pause's two bars; the notifications' heading moved down
  to make room for it

  a tap on the circle pauses the page - Weft hears it and says so, and
  nothing more comes out of the speaker - and the circle has play's
  triangle; a second tap plays it again: 1000 Hz once more, pause back

  from home, a tap on the rest of the card shows Weft's window again

  when the tone ends, the card goes and the heading is back in its
  place

The sound is checked in the file SDL's disk driver writes the phone's
speaker to, as t_arm64media does; the card by its pixels and by the
screen reader.
"""

import os
import sys
import tempfile
import time

sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from ptest import *          # noqa: F401,F403
from ptest import (check, summary, noarm64, Phone, ROUTES,
                   start_http_server)
from t_arm64sound import AUDIO, RATE, sound_env
from t_arm64weft import wait_line
from t_arm64media import WEFT, K, tones, start
from t_arm64apps import m, cc_unit, notes_area, CHARS, LW, WHITE, MUTED
import t_webmedia as wm

PER_S = RATE * 4                 # the speaker's file: 16-bit stereo


def card():
    """mobile.c's np_card, upright: the card's left, top and width"""
    width = 4 * cc_unit() + 3 * m("CC_GAP")
    w = min(LW - 24, width + 24)
    return (LW - w) // 2, m("CC_TOP") + width + m("CC_GAP"), w


def button():
    """The middle of the card's play or pause circle"""
    x, y, w = card()
    b = m("MOB_NP_BTN")
    return x + w - 12 - b // 2, y + m("MOB_NP_H") // 2


def shown(at):
    """What the card's circle shows: 'pause' (two dark bars either side
    of its white middle), 'play' (a dark triangle through its middle,
    white above and below its point) or None (no white circle there)"""
    cx, cy = button()

    def p(x, y):
        return at(x * K, y * K)

    def light(c):
        return min(c) > 200

    def dark(c):
        return max(c) < 80
    mid, top, bot = p(cx, cy), p(cx + 4, cy - 5), p(cx + 4, cy + 5)
    if light(mid) and dark(top) and dark(bot):
        return "pause"
    if dark(mid) and light(top) and light(bot):
        return "play"
    return None


def read(q, x0, x1, baseline, px, face="sans", fg=WHITE, scr=None):
    return q.find_ui(x0 * K, x1 * K, baseline * K, px=px * K, face=face,
                     fg=fg, charset=CHARS, screen=scr)


def heading(q, scr):
    """Where 'Notifications' is: 'up' where it is with no card, 'down'
    where the card pushes it, or what was read in its place"""
    head, cx, _ = notes_area()
    down = head + m("MOB_NP_H") + m("CC_GAP")
    if read(q, cx, cx + 140, head, 15, "bold", scr=scr) == "Notifications":
        return "up"
    if read(q, cx, cx + 140, down, 15, "bold", scr=scr) == "Notifications":
        return "down"
    return None


def wait_shown(q, want, timeout=15):
    """The screen once the card's circle shows 'want', or as it is when
    the time is up: (what it showed, the screen)"""
    end = time.time() + timeout
    while True:
        scr = q.screen_raw()
        got = shown(scr[2])
        if got == want or time.time() > end:
            return got, scr
        time.sleep(0.3)


def pull_down(q):
    seen = len(q.serial())
    q.touch([(180, 8), (180, 150), (180, 300)])
    line = wait_line(q, seen, "[mobile] shade (opened)", 30)
    time.sleep(0.6)                  # its first frame on the screen
    return line


def push_up(q):
    seen = len(q.serial())
    q.touch([(180, 500), (180, 350), (180, 200)])
    return wait_line(q, seen, "[mobile] shade (closed)", 30)


def at(path):
    """How far the speaker's file has got, in bytes"""
    return os.path.getsize(path) if os.path.exists(path) else 0


def heard(path, a, b):
    """The tones in the speaker's file between bytes a and b, as
    t_arm64media's tones() finds them"""
    a -= a % 4
    b -= b % 4
    if b <= a:
        return []
    cut = path + ".part"
    with open(path, "rb") as fh:
        fh.seek(a)
        body = fh.read(b - a)
    with open(cut, "wb") as fh:
        fh.write(body)
    try:
        return tones(cut)
    finally:
        os.unlink(cut)


def tone(found):
    """Whether what was heard is the page's 1000 Hz"""
    return len(found) == 1 and abs(found[0][1] - 1000) <= 20


def main():
    print("--- Now Playing in the phone's shade ---")
    why = noarm64()
    if why:
        print("SKIPPED: " + why)
        return summary()
    if not os.path.exists(WEFT):
        print("SKIPPED: no aarch64 weft.tapp (make weft-arm64)")
        return summary()
    import shutil
    if not shutil.which("ffmpeg"):
        print("SKIPPED: no FFmpeg on this machine to make the tone with")
        return summary()

    work = tempfile.mkdtemp()
    long_webm = os.path.join(work, "long.webm")
    made = wm.ffmpeg("-f", "lavfi", "-i", "sine=frequency=1000:"
                     "sample_rate=48000:duration=30", "-ac", "2", "-c:a",
                     "libopus", "-b:a", "96k", long_webm)
    # Thirty seconds, not t_webmedia's twenty: reading the card off the
    # screen takes seconds a time, and the tone has to last past the
    # tap from home
    check("the host's FFmpeg makes thirty seconds of 1000 Hz",
          made.returncode == 0 and os.path.exists(long_webm))
    if made.returncode != 0:
        return summary()
    wm.serve("long.webm", open(long_webm, "rb").read(), "audio/webm")
    ROUTES["/long.html"] = lambda h, body: (
        200, [("Content-Type", "text/html; charset=utf-8")], wm.LONG)
    _, speaker = sound_env(work, 120)
    port, stop = start_http_server()
    q = Phone(cores=4, mib=2048,
              append=f"run=weft,http://10.0.2.2:{port}/long.html",
              extra=["-fw_cfg", "name=opt/threados/apps/weft,file=" + WEFT,
                     "-netdev", "user,id=n0",
                     "-device", "virtio-net-device,netdev=n0",
                     "-global", "virtio-mmio.force-legacy=false"] + AUDIO)
    try:
        q.wait_serial("[mobile] lock screen", timeout=180)
        q.touch([(180, 560), (180, 420), (180, 300)])
        ready = wait_line(q, 0, "[weft] title long ready", 600)
        check(f"Weft loads the page ({ready})", ready is not None)
        if ready is None:
            return summary()

        # Nothing plays yet: no card
        opened = pull_down(q)
        scr = q.screen_raw()
        before = (shown(scr[2]), heading(q, scr))
        check(f"before the page plays the shade has no Now Playing card - "
              f"the notifications' heading in its place, no circle "
              f"({opened}; {before})",
              opened is not None and before == (None, "up"))
        push_up(q)

        org = start(q, "[weft] title long ready", 0)
        mark = 0
        playing = wait_line(q, mark, "[weft] now playing: playing", 120)
        told = wait_line(q, mark, "[mobile] now playing playing", 30)
        check(f"tapped, the page plays and Weft tells the system "
              f"({playing}; {told})", org is not None and
              playing is not None and told is not None)
        if told is None:
            return summary()

        # The card, with pause
        opened = pull_down(q)
        got, scr = wait_shown(q, "pause")
        x, y, w = card()
        b = m("MOB_NP_BTN")
        label = read(q, x + 8, x + w - 12 - b - 8, y + 22, 12, fg=MUTED,
                     scr=scr)
        title = read(q, x + 8, x + w - 12 - b - 8, y + 44, 15, "bold",
                     scr=scr)
        where = heading(q, scr)
        check(f"pulled down, the shade has the card: {label!r}, the page's "
              f"title {title!r}, a white circle with pause's bars ({got}); "
              f"the notifications' heading moved down for it ({where})",
              opened is not None and label == "Now Playing" and
              title in ("long ready", "long playing") and got == "pause"
              and where == "down")

        # Pause from the card
        before = heard(speaker, at(speaker) - 3 * PER_S // 2, at(speaker))
        mark = len(q.serial())
        q.tap(*button())
        asked = wait_line(q, mark, "[mobile] now playing: pause", 20)
        paused = wait_line(q, mark, "[weft] pause from the system: 1 media",
                           30)
        said = wait_line(q, mark, "[weft] now playing: paused", 30)
        stop_at = at(speaker)
        got, scr = wait_shown(q, "play")
        title = read(q, x + 8, x + w - 12 - b - 8, y + 44, 15, "bold",
                     scr=scr)
        time.sleep(3)
        hush = heard(speaker, stop_at + PER_S, at(speaker))
        closed = "[mobile] shade (closed)" in q.serial()[mark:]
        check(f"a tap on the circle pauses the page: 1000 Hz before "
              f"({before}), nothing out of the speaker after ({asked}; "
              f"{paused}; {said}; {hush})", tone(before) and
              asked is not None and paused is not None and said is not None
              and hush == [])
        check(f"and the card stays, naming the page, with play's triangle "
              f"({got}; {title!r}; the shade closed: {closed})",
              got == "play" and title == "long playing" and not closed)

        # Play again
        mark = resumed = len(q.serial())
        q.tap(*button())
        asked = wait_line(q, mark, "[mobile] now playing: play", 20)
        played = wait_line(q, mark, "[weft] play from the system: 1 media",
                           30)
        said = wait_line(q, mark, "[weft] now playing: playing", 30)
        go_at = at(speaker)
        got, scr = wait_shown(q, "pause")
        time.sleep(3)
        back = heard(speaker, go_at + PER_S, at(speaker))
        check(f"a second tap plays it again: 1000 Hz ({asked}; {played}; "
              f"{said}; {back}), pause on the circle again ({got})",
              asked is not None and played is not None and said is not None
              and tone(back) and got == "pause")
        push_up(q)

        # From home, the rest of the card goes back to Weft
        mark = len(q.serial())
        q.touch([(180, 632), (180, 560), (180, 470)])
        home = wait_line(q, mark, "[mobile] home", 20)
        pull_down(q)
        mark = len(q.serial())
        q.tap(x + 60, y + m("MOB_NP_H") // 2)
        window = wait_line(q, mark, "[mobile] window ", 20)
        page = wm.video_origin(q, K, timeout=30)
        check(f"from home ({home}), a tap on the rest of the card shows "
              f"Weft's window again ({window}; the page at {page})",
              home is not None and window is not None and
              window.endswith("(now playing)") and page is not None)

        # The tone's end: the card goes
        ended = wait_line(q, resumed, "[mobile] now playing nothing", 90)
        opened = pull_down(q)
        time.sleep(0.6)
        scr = q.screen_raw()
        after = (shown(scr[2]), heading(q, scr))
        check(f"when the page's sound ends the card goes, the heading back "
              f"in its place ({ended}; {opened}; {after})",
              ended is not None and opened is not None and
              after == (None, "up"))
    finally:
        q.close()
        stop()
    return summary()


if __name__ == "__main__":
    sys.exit(main())
