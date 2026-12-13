#!/usr/bin/env python3
"""ThreadOS smoke test: Weft's gestures on the phone and the tablet.

Both with a multitouch panel (QEMU's virtio-multitouch-device, driven
through QMP's multitouch events), so that two fingers are two fingers
(kernelarm64/touch.c follows the one a touch began with and a second
one with it). Weft shows a page served from here which says in its
title, as it changes, its visualViewport - the magnification, where the
part shown begins on the page, how wide it is - and each click, where
on the page it landed.

  a pinch: two fingers 60 logical pixels apart, opened out to 180 -
  the page is drawn three times as large (WebKit's magnification, the
  page laid out as it was), and the page's point that was between the
  fingers is between them still: the part shown begins where that
  says, in CSS pixels; the pinch is no click

  a tap on the magnified page is a click where the finger was on it;
  a double tap zooms out to the whole page, and is no click - neither
  tap (a tap's click waits until a second cannot come, as a phone's
  browser's does). On the whole page a double tap zooms in on the
  point, twice as large - and the screen shows it: the page's blue box
  where the page says it is, twice its size

  and the same as any program hears them, without Weft: wintest says
  a pinch's middle and how far apart the fingers are, a double tap's
  second press, and back from the left edge while the window has it

  back from the left edge: with a page before this one Weft takes
  back (SYS64_WIN_BACK) and the swipe goes to that page, the phone
  staying in Weft; on the first page the swipe is the phone's, and it
  goes home

The tablet (t_arm64tablet's, 1280 x 800 logical) is pinched and double
tapped too, and goes back from its edge.
"""

import os
import re
import sys
import time

sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from ptest import *          # noqa: F401,F403
from ptest import (check, summary, noarm64, Phone, ROUTES, ARM64_INITRD,
                   start_http_server, _kernel_define as define)
from t_webkit import find_box, BLUE
from t_arm64weft import WEFT
from t_arm64tablet import Tablet, PANEL as TABLET_PANEL

MOB = "kernelarm64/mobile.c"
K = 2                       # both at 200%: the panel's pixels to a CSS one
BAR = define(MOB, "MOB_BAR_H")  # the status bar: windows begin below it
DOC_H = 3000

# The page. Its title follows its visualViewport, a fifth of a second
# behind, and says each click; the blue box and the link are where the
# test looks for them.
ZOOM = ("""<!doctype html><html><head><meta charset="utf-8">
<meta name="viewport" content="width=device-width">
<title>loading</title>
<style>
html, body { margin: 0; background: #f4f1ea; }
body { height: %dpx; position: relative; }
#box { position: absolute; left: 20px; top: 120px; width: 100px;
       height: 50px; background: #3366cc; }
#next { position: absolute; left: 20px; top: 200px; width: 140px;
        height: 60px; background: #22aa77; display: block; }
</style></head><body>
<div id="box"></div><a id="next" href="/two.html"></a>
<script>
var clicks = 0, last = '';
function where() {
  var v = visualViewport;
  return v.scale.toFixed(2) + ' ' + Math.round(v.pageLeft) + ' ' +
         Math.round(v.pageTop) + ' ' + Math.round(v.width);
}
document.addEventListener('click', function (e) {
  clicks++;
  document.title = 'clicked ' + clicks + ' at ' + Math.round(e.pageX) +
                   ',' + Math.round(e.pageY);
});
setInterval(function () {
  var w = where();
  if (w != last) {
    last = w;
    document.title = 'PREFIX ' + w;
  }
}, 200);
</script></body></html>""" % DOC_H)
PAGE_ONE = ZOOM.replace("PREFIX", "zoom").encode()
PAGE_TWO = ZOOM.replace("PREFIX", "two").encode()


def lines(q, seen):
    """The whole lines on the serial port from 'seen' on"""
    out = q.serial()[seen:].encode("latin1").decode("utf-8", "replace")
    return out.replace("\r", "").split("\n")[:-1]


def wait_for(q, seen, pred, timeout):
    """The first whole line from 'seen' on that 'pred' takes, or None"""
    end = time.time() + timeout
    while time.time() < end:
        for l in lines(q, seen):
            if pred(l):
                return l
        time.sleep(0.5)
    return None


def titles(q, seen):
    return [l[len("[weft] title "):] for l in lines(q, seen)
            if l.startswith("[weft] title ")]


def view(q, seen, prefix, want, timeout=90):
    """Waits for the page's title to say it is shown as 'want' says -
    (scale, left, top, width), each within a pixel or two - and gives
    the title that did, or the last that said where it was"""
    scale, left, top, width = want

    def fits(t):
        f = t.split()
        if len(f) != 5 or f[0] != prefix:
            return False
        s, l, tp, w = float(f[1]), int(f[2]), int(f[3]), int(f[4])
        return (abs(s - scale) < 0.011 and abs(l - left) <= 2 and
                abs(tp - top) <= 2 and abs(w - width) <= 2)
    end = time.time() + timeout
    while time.time() < end:
        for t in titles(q, seen):
            if fits(t):
                return t, True
        time.sleep(0.5)
    said = [t for t in titles(q, seen) if t.startswith(prefix + " ")]
    return (said[-1] if said else None), False


def held(scale0, left0, top0, mx, my, scale1, page_w, view_h):
    """Where the part shown begins once the page goes from scale0 to
    scale1 with its point at mx, my of the view kept there - as far as
    the page lets it go"""
    px, py = left0 + mx / scale0, top0 + my / scale0
    left = min(max(px - mx / scale1, 0), page_w - page_w / scale1)
    top = min(max(py - my / scale1, 0), DOC_H - view_h / scale1)
    return round(left), round(top)


def clicks_by(q, seen, title):
    """The clicks the page said up to (and with) this title - all of them
    when it is None"""
    said = titles(q, seen)
    upto = said[:said.index(title) + 1] if title in said else said
    return [t for t in upto if t.startswith("clicked ")]


def gestures(q, lw, lh, port, phone):
    """The same gestures on a screen lw x lh logical; the tablet does
    the first pinch, a double tap out, and back from its edge"""
    page_w = lw                     # width=device-width
    win_h = lh - BAR
    q.wait_serial("[mobile] lock screen", timeout=180)
    q.touch([(lw // 2, lh - 80), (lw // 2, lh - lh // 4),
             (lw // 2, lh // 2)])
    t, ok = view(q, 0, "zoom", (1, 0, 0, page_w), 600)
    check(f"the page is shown whole, {page_w} CSS pixels wide ({t})", ok)
    if not ok:
        return

    # --- a pinch, opened out
    cx, cy = lw // 2, (300 if phone else 400)
    d0, d1 = (60, 180) if phone else (100, 250)
    scale = d1 / d0
    mx, my = cx, cy - BAR
    left, top = held(1, 0, 0, mx, my, scale, page_w, win_h)
    seen = len(q.serial())
    q.pinch(cx, cy, d0, d1)
    two = wait_for(q, seen, lambda l: l.startswith("[touch] two fingers"),
                   10)
    check(f"the shell sees two fingers ({two})", two is not None)
    said = wait_for(q, seen, lambda l: l.startswith("[weft] zoom "), 60)
    check(f"Weft zooms with the pinch to {scale:.2f} ({said})",
          said == f"[weft] zoom {scale:.2f} (pinch)")
    want = (scale, left, top, page_w / scale)
    t, ok = view(q, seen, "zoom", want)
    check(f"the page drawn {scale:g} times as large, the point between "
          f"the fingers kept between them: {want} ({t})", ok)
    check("and the pinch was no click on the page",
          not clicks_by(q, seen, t))

    # --- a tap, zoomed in: a click where the finger was on the page
    tx, ty = (100, 400) if phone else (400, 500)
    vx, vy = tx, ty - BAR
    at = (round(left + vx / scale), round(top + vy / scale))
    seen = len(q.serial())
    q.tap(tx, ty)
    first = wait_for(q, seen, lambda l: l.startswith("[weft] title clicked"),
                     60)
    m = re.match(r"\[weft\] title clicked \d+ at (\d+),(\d+)$", first or "")
    check(f"a tap on the magnified page clicks where the finger was on "
          f"it, {at} ({first})",
          m is not None and abs(int(m.group(1)) - at[0]) <= 2 and
          abs(int(m.group(2)) - at[1]) <= 2)

    # --- a double tap, zoomed in: out to the whole page
    time.sleep(1)
    seen = len(q.serial())
    q.double_tap(tx, ty)
    said = wait_for(q, seen, lambda l: l.startswith("[weft] zoom "), 60)
    check(f"a double tap zooms out to the whole page ({said})",
          said == "[weft] zoom 1.00 (double tap)")
    t, ok = view(q, seen, "zoom", (1, 0, 0, page_w))
    check(f"the page whole again ({t})", ok)
    time.sleep(1)
    clicked = clicks_by(q, seen, None)
    check(f"and the double tap was no click on the page, neither tap "
          f"({clicked})", clicked == [])

    if phone:
        # --- a double tap on the whole page: in, twice as large
        tx, ty = 30, 100 + BAR
        left, top = held(1, 0, 0, tx, ty - BAR, 2, page_w, win_h)
        seen = len(q.serial())
        q.double_tap(tx, ty)
        said = wait_for(q, seen, lambda l: l.startswith("[weft] zoom "), 60)
        check(f"a double tap on the whole page zooms in ({said})",
              said == "[weft] zoom 2.00 (double tap)")
        want = (2, left, top, page_w / 2)
        t, ok = view(q, seen, "zoom", want)
        check(f"twice as large, the tapped point kept under the finger: "
              f"{want} ({t})", ok)
        # the screen: the box (20,120 - 120,170 on the page) where that
        # puts it, twice its size
        box = ((20 - left) * 2 * K, BAR * K + (120 - top) * 2 * K,
               (120 - left) * 2 * K, BAR * K + (170 - top) * 2 * K)
        blue = None
        end = time.time() + 60
        while time.time() < end:
            sw, sh, at_ = q.screen_raw()
            blue = find_box(at_, sw, sh, BLUE)
            if blue and all(abs(a - b) <= 2 for a, b in zip(blue, box)):
                break
            time.sleep(1)
        check(f"and the screen shows it so: the blue box at {box} "
              f"({blue})", blue is not None and
              all(abs(a - b) <= 2 for a, b in zip(blue, box)))
        link = (round((90 - left) * 2), round((230 - top) * 2) + BAR)
    else:
        link = (90, 230 + BAR)

    # --- a link, then back from the left edge
    seen = len(q.serial())
    q.tap(*link)
    t, ok = view(q, seen, "two", (1, 0, 0, page_w), 120)
    check(f"the link's page comes, the whole of it ({t})", ok)
    taken = wait_for(q, seen, lambda l: re.match(
        r"\[winmob\] back is window \d+'s$", l), 30)
    check(f"with a page before it, Weft takes back ({taken})",
          taken is not None)
    seen = len(q.serial())
    edge = [(4, lh // 2), (40, lh // 2), (80, lh // 2), (120, lh // 2)]
    q.touch(edge)
    back = wait_for(q, seen, lambda l: l.startswith("[weft] load committed"),
                    120)
    check(f"in from the left edge goes back a page ({back})",
          back is not None and back.endswith("/zoom.html"))
    out = "\n".join(lines(q, seen))
    check("Weft's back, not the phone's: no home",
          "[mobile] back (the left edge)" in out and
          "[mobile] back is the program's" in out and
          "[weft] back: the page before" in out and
          "[mobile] home" not in out)
    let_go = wait_for(q, seen, lambda l: re.match(
        r"\[winmob\] back is the phone's, not window \d+'s$", l), 60)
    check(f"on the first page, back is the phone's again ({let_go})",
          let_go is not None)
    if not phone:
        return
    seen = len(q.serial())
    q.touch(edge)
    home = wait_for(q, seen, lambda l: l.startswith("[mobile] home"), 30)
    check(f"and in from the edge there goes home ({home})",
          home == "[mobile] home (back)")


def shell():
    """The gestures as any program hears them, without Weft: wintest says
    each event, in its window's pixels (logical, from below the status
    bar) - this part needs only the kernel and its initrd"""
    print("--- the gestures as a program hears them (wintest) ---")
    q = Phone(cores=2, mib=1024, append="run=wintest,back", multitouch=True)
    lw, lh = Phone.LOGICAL
    try:
        q.wait_serial("[wintest] window", timeout=120)
        mine = wait_for(q, 0, lambda l: l.startswith(
            "[wintest] back is mine"), 30)
        check(f"the window takes back ({mine})",
              mine == "[wintest] back is mine: 0")
        q.touch([(lw // 2, lh - 80), (lw // 2, lh - lh // 4),
                 (lw // 2, lh // 2)])
        q.wait_serial('[mobile] window "Win test"', timeout=20)

        # --- a pinch: the point between the fingers, how far apart
        cx, cy, d0, d1 = 180, 480, 40, 160
        seen = len(q.serial())
        q.pinch(cx, cy, d0, d1)
        rel = wait_for(q, seen, lambda l: l.startswith("[wintest] release"),
                       20)
        said = [l for l in lines(q, seen) if l.startswith("[wintest] ")]
        pinch = [tuple(map(int, m.groups())) for m in (re.match(
            r"\[wintest\] pinch (\d+),(\d+) apart (\d+)$", l)
            for l in said) if m]
        mid = (cx, cy - BAR)
        check(f"two fingers are a pinch about the point between them, "
              f"{mid} in the window, from {d0} apart to {d1}, then over "
              f"({pinch})",
              len(pinch) >= 3 and pinch[0] == mid + (d0,) and
              pinch[-2] == mid + (d1,) and pinch[-1] == mid + (0,) and
              all(p[:2] == mid for p in pinch) and
              all(a[2] < b[2] for a, b in zip(pinch, pinch[1:-1])))
        kinds = [l.split()[1] for l in said]
        check(f"and the first finger's press, no drags, its release "
              f"({kinds})",
              rel is not None and kinds[:2] == ["click", "press"] and
              kinds[-1] == "release" and
              set(kinds[2:-1]) == {"pinch"})

        # --- a double tap: its second press says so
        seen = len(q.serial())
        q.double_tap(300, 470)
        wait_for(q, seen, lambda l: l.startswith("[wintest] press") and
                 l.endswith("again"), 20)
        presses = [l for l in lines(q, seen)
                   if l.startswith("[wintest] press")]
        check(f"a double tap: the first press plain, the second again "
              f"({presses})",
              presses == ["[wintest] press 300,442",
                          "[wintest] press 300,442 again"])
        # the same two taps slower, or farther apart, are two taps
        for what, gap, second in (("half a second apart", 0.5, (300, 470)),
                                  ("40 pixels apart", 0.1, (340, 470))):
            seen = len(q.serial())
            q.double_tap(300, 470, gap=gap, second=second)
            wait_for(q, seen, lambda l: l.startswith(
                "[wintest] release %d," % second[0]) and
                len([m for m in lines(q, seen)
                     if m.startswith("[wintest] release")]) == 2, 20)
            presses = [l for l in lines(q, seen)
                       if l.startswith("[wintest] press")]
            check(f"two taps {what} are two first presses ({presses})",
                  len(presses) == 2 and
                  not any(p.endswith("again") for p in presses))

        # --- back from the left edge: the window's, once
        edge = [(4, lh // 2), (40, lh // 2), (80, lh // 2), (120, lh // 2)]
        seen = len(q.serial())
        q.touch(edge)
        let_go = wait_for(q, seen, lambda l: l.startswith(
            "[wintest] back is the phone's"), 20)
        out = "\n".join(lines(q, seen))
        check(f"in from the left edge is the window's back, not the "
              f"phone's ({let_go})",
              let_go == "[wintest] back is the phone's: 0" and
              "[mobile] back is the program's" in out and
              "[wintest] back 0,0" in out and "[mobile] home" not in out)
        seen = len(q.serial())
        q.touch(edge)
        home = wait_for(q, seen, lambda l: l.startswith("[mobile] home"), 20)
        check(f"given back, the edge is the phone's: home ({home})",
              home == "[mobile] home (back)" and
              "[wintest] back" not in "\n".join(lines(q, seen)))
    finally:
        q.close()


def run(phone):
    print("--- Weft's gestures on %s ---" % ("the phone" if phone else
                                             "a tablet"))
    ROUTES["/zoom.html"] = lambda h, b: (
        200, [("Content-Type", "text/html; charset=utf-8")], PAGE_ONE)
    ROUTES["/two.html"] = lambda h, b: (
        200, [("Content-Type", "text/html; charset=utf-8")], PAGE_TWO)
    port, stop = start_http_server()
    url = f"http://10.0.2.2:{port}/zoom.html"
    extra = ["-fw_cfg", "name=opt/threados/apps/weft,file=" + WEFT,
             "-netdev", "user,id=n0",
             "-device", "virtio-net-device,netdev=n0"]
    if phone:
        q = Phone(cores=4, mib=2048, append="theme=glass run=weft," + url,
                  extra=extra, multitouch=True)
        lw, lh = Phone.LOGICAL
    else:
        q = Tablet(cores=4, mib=2048,
                   append="panel=%dx%d run=weft,%s" % (*TABLET_PANEL, url),
                   extra=extra, multitouch=True)
        lw, lh = Tablet.LOGICAL
    try:
        touch = q.wait_serial("Touch:", 120)
        check("the panel is a multitouch one",
              touch is not None and "multitouch" in said_line(
                  q.serial(), "Touch:"))
        gestures(q, lw, lh, port, phone)
    finally:
        q.close()
        stop()


def main():
    print("--- Weft's gestures ---")
    why = noarm64()
    if why:
        print("SKIPPED: " + why)
        return summary()
    if not os.path.exists(ARM64_INITRD):
        print("SKIPPED: no ARM64 initrd (make kernelarm64)")
        return summary()
    shell()
    if not os.path.exists(WEFT):
        print("SKIPPED: Weft's part: no aarch64 weft.tapp (make weft-arm64)")
        return summary()
    run(True)
    run(False)
    return summary()


if __name__ == "__main__":
    sys.exit(main())
