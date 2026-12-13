# Weft: what is left to do

Weft (the WebKit WPE browser, `apps/webkit/`) is set aside for now while
other work goes ahead. This is where it stopped, so that it can be
picked up again without reading the whole journal. Each item says what
is missing, what is known and how it should be tested.

## 1. The phone's media test fails (`arm64media`)

The first run of `t_arm64media` on the media-enabled aarch64 WebKit
(`make weft-arm64` with GStreamer) never gets to the video page: Weft
prints `[weft] load finished ` with an empty URL and then every check
times out. `arm64weft` (pages without media) and `arm64gst` (GStreamer
alone) pass, so the fault is between them.

Known so far:
- the empty URL suggests the first load is `about:blank` or that the
  `run=` argument list was split at a comma and Weft got no page;
- the PC's `webmedia` passes with the same pages.

To do: log the argument Weft receives, load the page by itself, then
find what differs from the PC (the GStreamer plugin registry, the sink,
the decoder elements built for aarch64). The test itself stays as it
is: it fails until the phone plays.

## 2. Now Playing on the phone (Control Center)

On the PC the island shows what a page plays, with a play/pause button,
and it hides five seconds after a pause (`t_webmedia`,
`island_play_pause`). On the phone, `kernelarm64/mobile.c` already draws
a Now Playing card in the pulled-down shade (`np_fit()`), but nothing
tests it. It needs item 1 first.

To do: a check in `t_arm64media` that the shade's card names the page's
media, that a tap pauses it (the sound stops, read from the virtio-sound
model) and that the card goes away after the hold.

## 3. YouTube and YouTube Music

By hand (`make run`, the network through QEMU): youtube.com's home page
and its search work. A watch page ended the web process with code 134,
an abort(). The `[crash]` line (libc/overlay/src/threados/crash.c),
read with `addr2line -f -C -e build/webkit/wpe/bin/wpewebproc`, showed
why: the page calls `document.startViewTransition()` from a frame
callback, the transition turns compositing on, and a page drawn without
accelerated compositing (no EGL) has no layers to give it -
`FrameRenderer::graphicsLayerFactory()` is `RELEASE_ASSERT_NOT_REACHED()`.
`view-transition-without-compositing.patch` skips such a transition
(its update still runs), and `t_webkit` holds a page that starts one
to Chromium's result.

With the patch the watch page opens and its player starts: the
controls, 0:00 of the video's length, a spinner - and after two minutes
still no frame and no sound. Why is not known yet: the next try, a
direct load of the watch page with a probe of the video element's state,
got Google's "unusual traffic" CAPTCHA page instead, where it stopped.
To find out next, at a normal pace and without going round the CAPTCHA:
whether the video element gets a MediaSource and buffers anything
(`--eval` with a probe in the title; the kernel shell's line is 255
characters), and what the player says (its console; Weft does not print
it yet). One likely part of it: JavaScriptCore was built without its
JIT (ENABLE_C_LOOP, the interpreter alone), and QEMU without KVM, as in
the cloud machine this was tried on, adds its own slowdown, so YouTube's
player script may simply need far longer than two minutes there. A
second try 35 minutes later met the CAPTCHA page again. Pages' scripts
now run compiled, by the baseline, DFG and regular-expression JITs
(`t_jsc`, and the page of hot code in `t_webkit`), so
the next try starts from there.

Done: `t_webmse` plays a local page through MSE the way YouTube does -
each quality its own DASH stream, appended segment by segment from the
page's timeupdate, two seconds ahead, the quality raised mid-way, what
was played removed, a seek back - and compares the screen and the sound
with what the host's FFmpeg decodes. It found that the page's timers
stood still for two seconds after play() (`video-draw-timer.patch`).

Known, not fixed:
- a SourceBuffer's track has to keep its track number from one
  initialisation segment to the next: GStreamer's matroskademux stops
  with "Unexpected new TrackNumber" when a new quality numbers it
  differently, and WebKit reports a decode error. YouTube's files all
  number their one track 1; FFmpeg's DASH muxer, given several streams
  at once, numbers them 1, 2, 3 (so the test encodes each on its own).
  The MSE specification allows the change and Chromium takes it;
- no AV1 or HEVC decoder is built (FFmpeg's), so `isTypeSupported`
  says no to them and YouTube has to choose VP9 or H.264;
- `getVideoPlaybackQuality()` counts no frames
  (`totalVideoFrames` is 0), so dropped frames cannot be measured yet;
- YouTube Music not tried.

## 4. Gestures: pinch, double-tap, edge swipe

Done (`t_arm64gesture`, see the journal): the touchscreen follows a
second finger, programs hear a pinch (`WEV_PINCH`), a double tap's
second press (`WEV_PRESS_AGAIN`) and back from the left edge when they
take it (`SYS64_WIN_BACK`); Weft pinches and double taps the page with
WebKit's magnification, keeping the point under the fingers, and goes
back a page from the edge.

Still to do:
- a swipe in from the right edge goes forward (the phone has no such
  gesture yet: the right edge is nobody's);
- a double tap zooms to twice the size on the point; a phone's browser
  fits the block of text under the finger to the screen's width
  (`elementFromPoint`, its box, a magnification from that);
- the page's own `touch-action` and `user-scalable=no` are not asked:
  Weft zooms every page.

## 5. The glass bar and the shell's look

- a floating glass bar for Weft (Liquid Glass, refraction at the rim,
  following the system's light or dark look) in place of the band on
  the phone;
- the phone shell's texts in Polish when the system's language is
  Polish (they are English everywhere now);
- an option to show or hide the home indicator;
- the camera in pages (`getUserMedia`) through the UVC driver on the
  PC.

Each with a screen test like `t_arm64tablet`.

## 6. A rare start-up crash in musl's malloc

Very rarely Weft dies as it starts with a fault in musl's `alloc_slot`
(a read at NULL+8). It has not been seen in the last runs and could not
be reproduced.

To do: run Weft's start 200 times in a loop (`t_arm64weft` and
`t_webkit` with a repeat count), and when it happens look at the
`ctx` of mallocng and at which thread was in `malloc` at the time
(a thread started before `__libc.threaded` was set would explain it).

## Paused Bluetooth items (not Weft, kept here so they are not lost)

- **HID over GATT**: Bluetooth keyboards and mice (HOGP). LE pairing
  is done (`kernel/bt.c`); what is left is the ATT/GATT client, finding
  the HID service, reading the report map into the kernel's HID parser
  and subscribing to the input reports.
- **A2DP**: sound to headphones. L2CAP channels, SDP, AVDTP and an SBC
  encoder (a library, brought in properly under `third_party/`).
