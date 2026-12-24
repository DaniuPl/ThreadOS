#!/usr/bin/env python3
"""ThreadOS smoke test: SDL2, on ThreadOS's windows.

SDL 2.32 (third_party/sdl, `make sdl`) with a video driver of
ThreadOS's own (apps/sdl/SDL_threadosvideo.c): a window is a desktop
window taking its keys and the pointer as they are (SYS64_WIN_INPUT),
its OpenGL context is OSMesa's (Mesa's llvmpipe), and a swap copies
the picture into the window; a window drawn without OpenGL, through its
surface, is copied in the same way. sdltest (libc/tests/sdltest.c) is
an SDL program as a game is one - Luanti's context, OpenGL 3.2 with
the compatibility profile - and writes each event SDL gives it on the
serial port. The test works the program through QEMU and reads it
back:

- SDL chose ThreadOS's driver, and the display it reports is the
  screen QEMU gives the system;
- a window drawn through its surface, without OpenGL: the picture,
  every pixel of it, and Alt+F4 ending the program;
- the context is a compatibility profile of 3.2 or later, llvmpipe's,
  and the clipboard SDL sets is the desktop's to read back;
- the picture: the window one colour, the quarter that is bottom left
  in OpenGL's coordinates another - read off the screen pixel by
  pixel, so a picture upside down, mirrored or with red and blue
  swapped is caught;
- the keys: their scancodes are the USB HID usages (the
  specification's, as t_wininput), their names SDL's own; the text
  they type, between their press and release; Shift in the
  modifiers of a key pressed with it;
- the pointer: entering, where it is, the three buttons, the wheel,
  and leaving;
- relative mode (C), as a game turns its view: the movements add up
  past where the screen's edge would have stopped a pointer, and R
  gives the pointer back;
- F11: the whole screen, the picture drawn again at its size, every
  pixel of it - and back;
- the focus, lost and back, and the window closed with Alt+F4: the
  window's close event, SDL's quit, and the program ending well.

Run on its own or through scripts/run_tests.py.
"""

import os
import re
import shutil
import sys
import tempfile
import time

sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
from ptest import *          # noqa: F401,F403
from ptest import check, summary, no64, start_http_server, SERVED
from t_glfw import Events, in_order, find_window, wait_picture, window_corners

BUILD = os.path.dirname(os.path.abspath(KERNEL64 or "build/x"))
SDLTEST = os.path.join(BUILD, "user64", "sdltest.elf")

CW, CH = 320, 200             # libc/tests/sdltest.c's WIDTH and HEIGHT
# (and its colours are t_glfw's GROUND and CORNER, which find_window
# and wait_picture look for)

# QEMU's name for a key: its usage in the USB HID Usage Tables (1.5),
# 10 "Keyboard/Keypad Page (0x07)" - SDL's scancode - and the name
# SDL_GetKeyName gives the key it is on a US keyboard
KEYS = {
    "a": (0x04, "A"), "w": (0x1A, "W"), "z": (0x1D, "Z"),
    "1": (0x1E, "1"), "0": (0x27, "0"), "ret": (0x28, "Return"),
    "esc": (0x29, "Escape"), "backspace": (0x2A, "Backspace"),
    "tab": (0x2B, "Tab"), "spc": (0x2C, "Space"), "minus": (0x2D, "-"),
    "slash": (0x38, "/"), "f3": (0x3C, "F3"), "f12": (0x45, "F12"),
    "home": (0x4A, "Home"), "delete": (0x4C, "Delete"),
    "left": (0x50, "Left"), "up": (0x52, "Up"),
    "kp_enter": (0x58, "Keypad Enter"), "kp_5": (0x5D, "Keypad 5"),
    "ctrl": (0xE0, "Left Ctrl"), "shift": (0xE1, "Left Shift"),
    "ctrl_r": (0xE4, "Right Ctrl"),
}

# SDL's modifier bits (SDL_keycode.h)
KMOD_LSHIFT = 0x0001


def line(out, prefix):
    m = re.search(r"^\[sdltest\] %s ?(.*)$" % prefix, out, re.M)
    return m.group(1) if m else None


def startup(q, ev, out, W, H):
    """What sdltest says before its first frame, either way it draws"""
    v = line(out, "version")
    check("SDL 2.32.10, with ThreadOS's video driver (%s)" % v,
          v == "2.32.10 driver threados")
    d = line(out, "display")
    check("the display is the screen QEMU shows, %dx%d, eight bits a "
          "channel (%s)" % (W, H, d),
          d is not None and
          re.match(r"%dx%d SDL_PIXELFORMAT_(RGB888|XRGB8888)$" % (W, H), d)
          is not None)
    check("the clipboard SDL sets is the desktop's to read back (%s)"
          % line(out, "clipboard"),
          line(out, "clipboard") == "sdltest clipboard 42")
    check("the window is %dx%d (%s)" % (CW, CH, line(out, "ready")),
          (line(out, "ready") or "").startswith("%d %d focused " % (CW, CH)))
    # The desktop gives a new window the keys at its next frame, which
    # may come after SDL is first asked: then SDL says so as it comes.
    # Never before - the pointer, which is nowhere near, must not be
    # said to have entered either
    got = ev.wait_for(lambda g: "ready %d %d focused 1" % (CW, CH) in g or
                      "focus 1" in g)
    check("... and gets the keys from the desktop (%s)" % got[:4],
          "ready %d %d focused 1" % (CW, CH) in got or "focus 1" in got)
    check("... but not the pointer, which is elsewhere (%s)" % got[:6],
          "enter" not in got)
    check("the first frame drawn without an error (%s)" % line(out, "drawn"),
          line(out, "drawn") == "%d %d error 0" % (CW, CH))
    at = find_window(q)
    check("the window is on the screen, %dx%d of the ground colour "
          "(at %s)" % (CW, CH, at), at is not None)
    if at is None:
        return None
    n, bad, first = wait_picture(q, at[0], at[1], CW, CH, window_corners)
    check("the picture: the bottom left quarter in its colour, the "
          "rest in the ground's - every pixel (%d checked, %d "
          "wrong %s)" % (n, bad, first),
          bad == 0 and n >= CW * CH - 2 * 8 * 8)
    return at


def close(q, ev):
    """Alt+F4, and the program's end - three seconds of saving after it,
    longer than the desktop gives a program that does not answer"""
    ev.mark()
    start = len(q.serial())
    q.sendkey("alt-f4")
    want = ["close", "quit", "saving", "saved", "done 0"]
    got = ev.wait(want, timeout=30)
    check("Alt+F4: the window's close event, SDL's quit, and the "
          "program's loop ends, saving for 3 s before it goes (%s)" %
          got[-5:], in_order(got, want))
    out = q.wait_after(start, "[sdltest] done, exit code", timeout=30,
                       line=True)
    check("sdltest ended well, not taken away while it saved",
          "[sdltest] done, exit code 0 " in out)


def chat(q, ev):
    """A game's chat, as Luanti's: F2 turns SDL's text off and opens a
    box in a slow frame; the box turns the text back on after the first
    event that reaches it. Typed while that frame is drawn, the keys
    all come at once - their characters must not be judged before the
    box has had the one ahead of them"""
    ev.mark()
    q.sendkey("f2")
    got = ev.wait(["box open"])
    check("F2 opens the chat box (%s)" % got[-2:], "box open" in got)
    if "box open" not in got:
        return
    q.type_line("hello")
    got = ev.wait_for(lambda g: any(l.startswith("box: ") for l in g),
                      timeout=30)
    said = [l for l in got if l.startswith("box: ")]
    check("every key typed while the box opened is in it, once: "
          "'hello' (%s)" % said, said == ["box: hello"])


def keys(q, ev):
    for key, (usage, name) in KEYS.items():
        ev.mark()
        q.sendkey(key)
        down = "key down %d %s first" % (usage, name)
        up = "key up %d %s first" % (usage, name)
        got = ev.wait_for(lambda g: any(l.startswith(up) for l in g))
        ks = [" ".join(l.split(" mod ")[0].split()) for l in got
              if l.startswith("key ")]
        check("%s: scancode 0x%02X, SDL's %s, pressed and released, "
              "and no other key (%s)" % (key, usage, name, ks),
              ks == [down, up])
    ev.mark()
    q.sendkey("a")
    want = ["key down 4 A first mod 0x0", "text a", "key up 4 A first mod 0x0"]
    got = ev.wait(want)
    check("a types its text between its press and its release (%s)" % got,
          in_order(got, want))
    ev.mark()
    q.sendkey("shift-a")
    want = ["key down 225 Left Shift first mod 0x%x" % KMOD_LSHIFT,
            "key down 4 A first mod 0x%x" % KMOD_LSHIFT, "text A"]
    got = ev.wait(want)
    check("Shift+a: Shift first, then a with Left Shift held, typing "
          "A (%s)" % got, in_order(got, want))
    ev.wait_for(lambda g: sum(l.startswith("key up ") for l in g) >= 2)


def pointer(q, ev, x0, y0):
    ev.mark()
    q.mouse_goto(x0 + 50, y0 + 30)
    got = ev.wait(["enter", "motion 50 30"])
    check("the pointer comes in: entered, then where it is in the "
          "content (%s)" % got[-3:], in_order(got, ["enter", "motion 50 30"]))
    # SDL numbers the middle button 2 and the right one 3
    for qname, b in (("left", 1), ("right", 3), ("middle", 2)):
        ev.mark()
        q.mouse_button(True, qname)
        q.mouse_button(False, qname)
        want = ["button %d down at 50 30" % b, "button %d up at 50 30" % b]
        got = ev.wait(want)
        check("the %s button: SDL's %d, pressed and released where it "
              "was (%s)" % (qname, b, got), in_order(got, want))

    def wheeled(g):
        return sum(int(l.split()[2]) for l in g if l.startswith("wheel 0 "))
    ev.mark()
    q.mouse_wheel(2)
    got = ev.wait_for(lambda g: wheeled(g) >= 2)
    check("the wheel away from the person: 2 up (%s)" % got, wheeled(got) == 2)
    ev.mark()
    q.mouse_wheel(-3)
    got = ev.wait_for(lambda g: wheeled(g) <= -3)
    check("... and towards: 3 down (%s)" % got, wheeled(got) == -3)

    ev.mark()
    q.mouse_goto(x0 - 30, y0 + 30)
    got = ev.wait(["leave"])
    check("the pointer off the window: it left (%s)" % got, "leave" in got)
    ev.mark()
    q.mouse_goto(x0 + 40, y0 + 60)
    got = ev.wait(["enter", "motion 40 60"])
    check("... and back (%s)" % got[-2:],
          in_order(got, ["enter", "motion 40 60"]))


def relative(q, ev, x0, y0, W, H):
    cx, cy = CW // 2, CH // 2
    ev.mark()
    q.mouse_goto(x0 + cx, y0 + cy)
    ev.wait(["motion %d %d" % (cx, cy)])
    q.sendkey("c")
    got = ev.wait(["relative 0 1"])
    check("C: relative mouse mode, which the driver gives (%s)" % got,
          "relative 0 1" in got)

    def moved(g):
        dx = dy = 0
        for l in g:
            if l.startswith("moved "):
                dx += int(l.split()[1])
                dy += int(l.split()[2])
        return dx, dy
    ev.mark()
    q.mouse_move(37, -21)
    got = ev.wait_for(lambda g: moved(g) == (37, -21))
    check("the hand's movement comes as SDL's relative motion: 37, -21 "
          "(%s)" % (moved(got),), moved(got) == (37, -21))
    ev.mark()
    q.mouse_move(-(W + 300), H + 200)
    got = ev.wait_for(lambda g: moved(g) == (-(W + 300), H + 200), timeout=20)
    check("... all of it, past where the screen's edge would stop a "
          "pointer (%s)" % (moved(got),), moved(got) == (-(W + 300), H + 200))
    check("... and the pointer never left the window", "leave" not in got)
    ev.mark()
    q.mouse_button(True)
    q.mouse_button(False)
    got = ev.wait_for(lambda g: any(l.startswith("button 1 up") for l in g))
    bs = [" ".join(l.split()[:3]) for l in got if l.startswith("button ")]
    check("a click in relative mode: the window's (%s)" % bs,
          bs == ["button 1 down", "button 1 up"])
    ev.mark()
    q.sendkey("r")
    got = ev.wait(["relative off 0"])
    check("R: the pointer given back (%s)" % got, "relative off 0" in got)
    # the desktop keeps the held pointer in the window's middle
    q.mx, q.my = x0 + cx, y0 + cy


def fullscreen(q, ev, W, H):
    ev.mark()
    q.sendkey("f11")
    want = ["size %d %d" % (W, H), "drawn %d %d error 0" % (W, H)]
    got = ev.wait(want + ["fullscreen 1"], timeout=30)
    check("F11: the whole screen, and the picture drawn at its size "
          "(%s)" % got, in_order(got, want) and "fullscreen 1" in got)
    mx, my = q.mx, q.my

    def arrow(x, y):
        return mx - 2 <= x < mx + 18 and my - 2 <= y < my + 24
    n, bad, first = wait_picture(q, 0, 0, W, H, arrow)
    check("... every pixel of the screen the picture's - no bar, no "
          "dock, the quarter where it belongs (%d checked, %d wrong "
          "%s)" % (n, bad, first), bad == 0 and n >= W * H - 20 * 26)
    ev.mark()
    q.sendkey("f11")
    want = ["size %d %d" % (CW, CH), "drawn %d %d error 0" % (CW, CH)]
    got = ev.wait(want + ["fullscreen 0"], timeout=30)
    check("F11 again: the window back at its size, drawn again (%s)" % got,
          in_order(got, want) and "fullscreen 0" in got)
    at = find_window(q)
    check("... on the screen (at %s)" % (at,), at is not None)
    if at is not None:
        x0, y0 = at
        n, bad, first = wait_picture(
            q, x0, y0, CW, CH,
            lambda x, y: window_corners(x, y) or arrow(x0 + x, y0 + y))
        check("... with its picture (%d checked, %d wrong %s)"
              % (n, bad, first), bad == 0 and n >= 60000)
    return at


def focus(q, ev, x0, y0):
    ev.mark()
    q.click_desktop()
    got = ev.wait(["focus 0"])
    check("a click on the desktop: the focus lost (%s)" % got[-3:],
          "focus 0" in got)
    ev.mark()
    q.sendkey("z")
    time.sleep(1.5)
    check("... and a key then is not the window's (%s)" % ev.lines(),
          not any(l.startswith("key ") for l in ev.lines()))
    ev.mark()
    q.click(x0 + 10, y0 + 10)
    got = ev.wait(["focus 1"])
    check("a click in it gives the focus back (%s)" % got[-3:],
          "focus 1" in got)


def main():
    print("--- SDL2 on ThreadOS windows ---")
    reason = no64()
    if reason:
        print("SKIPPED: " + reason)
        return summary()
    if not os.path.exists(SDLTEST):
        print("SKIPPED: no sdltest - make sdl, then make " + SDLTEST)
        return summary()

    work = tempfile.mkdtemp()
    try:
        SERVED["/sdltest"] = open(SDLTEST, "rb").read()
        port, stop = start_http_server()
        disk = os.path.join(work, "disk.img")
        with open(disk, "wb") as fh:
            fh.truncate(160 * 1024 * 1024)
        q = Qemu(KERNEL, INITRD, disk, serial=os.path.join(work, "s.log"),
                 cpus=2, ram_mib=1024)
        try:
            check("the desktop came up", q.wait_desktop())
            q.wait_serial("[net] DHCP", timeout=60)
            out = q.command(f"run httpget 10.0.2.2 {port} /sdltest sdltest",
                            "[httpget] done", timeout=240, line=True)
            check("sdltest reaches ThreadOS's disk",
                  "[httpget] done, exit code 0" in out)
            W, H = q.size()
            q.mouse_home()
            q.mouse_goto(W - 60, H // 2)

            # --- a window drawn through its surface ---------------
            q.click_desktop()
            ev = Events(q, "sdltest")
            out = q.command("run sdltest surface", "[sdltest] drawn",
                            timeout=120).replace("\r", "")
            check("without OpenGL: no context was made",
                  line(out, "renderer") is None)
            at = startup(q, ev, out, W, H)
            if at is not None:
                close(q, ev)

            # --- OpenGL, and everything a game does ----------------
            q.mouse_goto(W - 60, H // 2)
            q.click_desktop()
            ev = Events(q, "sdltest")
            out = q.command("run sdltest", "[sdltest] drawn",
                            timeout=300).replace("\r", "")
            r = line(out, "renderer")
            check("the context is Mesa's llvmpipe (%s)" % r,
                  r is not None and r.startswith("llvmpipe (LLVM "))
            gl = line(out, "gl") or ""
            mv = re.match(r"(\d+)\.(\d+) \(Compatibility Profile\) Mesa ", gl)
            check("asked for 3.2 with the compatibility profile: one of "
                  "3.2 or later (%s)" % gl,
                  mv is not None and
                  (int(mv.group(1)), int(mv.group(2))) >= (3, 2))
            check("... with the depth and stencil asked for (%s)"
                  % line(out, "context"),
                  line(out, "context") ==
                  "3.2 profile compatibility depth 24 stencil 8")
            # the version line comes after every function is looked up:
            # without it, the absence of complaints says nothing
            check("OpenGL's functions found, and SDL reported no error",
                  gl != "" and "[sdltest] no " not in out)
            at = startup(q, ev, out, W, H)
            if at is None:
                return summary()
            x0, y0 = at
            keys(q, ev)
            pointer(q, ev, x0, y0)
            relative(q, ev, x0, y0, W, H)
            at = fullscreen(q, ev, W, H)
            if at is not None:
                focus(q, ev, at[0], at[1])
            chat(q, ev)
            close(q, ev)
        finally:
            q.close()
            stop()
    finally:
        shutil.rmtree(work, ignore_errors=True)
    return summary()


if __name__ == "__main__":
    sys.exit(main())
