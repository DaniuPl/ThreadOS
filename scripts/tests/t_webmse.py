#!/usr/bin/env python3
"""ThreadOS smoke test: a YouTube-like player in Weft (64-bit kernel).

YouTube plays a video through Media Source Extensions as a player of
its own: it reads a manifest, fetches the stream in segments of a
second or so - video and sound apart, each in a SourceBuffer of its
own - appends them from the page's timers as playing goes on, keeps
only a little ahead and lets go of what has been played, raises the
quality when the segments come quickly by appending the next
quality's initialisation segment into the same SourceBuffer, and on a
seek throws away what it has and fetches from the new place. This is
that player, on segments FFmpeg on the host makes as YouTube's are -
VP9 in WebM at two sizes and Opus, each file of one track, numbered 1:

  the page asks which types it can be fed: the two VP9 qualities and
  Opus, yes; AV1, which there is no decoder for, no - so that YouTube
  picks VP9

  clicked, the video starts playing at once (its 'playing' within a
  second), the page's own timers go on running while it plays - the
  longest the page's setInterval waited stays under a second - and
  the player never runs dry ('waiting') though it is never more than
  two seconds ahead: without ThreadOS's patch to WebKit
  (apps/webkit/patches/video-draw-timer.patch) the frames' drawing
  kept every timer of the page away while they ran late, the next
  segments were never fetched, and the video stopped two seconds in

  the quality changes three seconds in: the video is 640 x 480 from
  there on ('resize'), and the screen shows the larger quality's own
  frames - which carry a white badge in their corner that the smaller
  one's do not - in the colours FFmpeg on the host decodes them to

  what was played is let go: the SourceBuffer holds only the last
  seconds when the video ends, six seconds in, at 640 x 480

  the sound - a 1000 Hz tone as long as the video - comes out of the
  card for the six seconds

  clicked again, the player seeks back to 1.5 s: it throws away what
  it holds, fetches from there in the quality it has now, and plays to
  the end again

Run on its own or through scripts/run_tests.py.
"""

import json
import os
import re
import shutil
import subprocess
import sys
import tempfile
import time

sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from ptest import *          # noqa: F401,F403
from ptest import check, summary, make_iso64, no64, wav_tone, ROUTES
from t_webkit import wait_line, tell
from t_webmedia import (APPS, PAGE_HEAD, serve, open_page, close_weft,
                        video_origin, click_spot, close_to, ffmpeg)

# a second each, as t_webmedia's three and three more
COLOURS = ("c03030", "30a050", "3366cc", "d0c040", "b040b0", "40c0c0")
SECONDS = len(COLOURS)
# the larger quality's frames carry it in their top left corner, a
# quarter of the width and of the height: on the page's 320 x 240 box
# it covers (0, 0) to (80, 60)
BADGE = (0, 0, 160, 120)
SWITCH_AT = 3          # the segment the player raises the quality from

# The player: the manifest the test makes, the page's own pump of
# segments run from the media element's timeupdate (a timer of the
# page's), the quality raised, the past let go, a seek. What it saw
# goes into the title for the test to read.
PLAYER = (PAGE_HEAD + """
<video id="v" playsinline></video>
<script>
const v = document.getElementById('v');
// One title a turn: WebKit hands the document's title on from a task
// of its own (Document::updateTitle), so two set in one turn - seeked
// and playing, say - would reach Weft as the second alone
const told = [];
const say = s => told.push(s);
let asked = 0, pass = 0, waits = 0, gap = 0, last = performance.now();
// and the longest the page's timers waited while the video played
setInterval(() => { const n = performance.now();
  if (asked && !v.paused && !v.ended) gap = Math.max(gap, n - last);
  last = n;
  if (told.length) document.title = told.shift(); }, 20);
async function main() {
  const m = await (await fetch('/manifest.json')).json();
  say('mse types ' + m.types.map(t =>
    MediaSource.isTypeSupported(t) ? 'yes' : 'no').join(' '));
  const ms = new MediaSource();
  v.src = URL.createObjectURL(ms);
  await new Promise(r => ms.addEventListener('sourceopen', r, { once: true }));
  ms.duration = m.duration;
  const mk = (reps, kind) => ({ reps, kind, rep: 0, inited: -1, next: 0,
    busy: false, sb: ms.addSourceBuffer(reps[0].type) });
  const tracks = [mk(m.video, 'video'), mk(m.audio, 'audio')];
  const get = async u => (await fetch('/' + u)).arrayBuffer();
  const done = (sb, f) => new Promise((ok, bad) => {
    sb.addEventListener('updateend', ok, { once: true });
    sb.addEventListener('error', bad, { once: true }); f(); });
  const ahead = t => { const b = t.sb.buffered;
    for (let i = 0; i < b.length; i++)
      if (b.start(i) <= v.currentTime + 0.05 && v.currentTime < b.end(i))
        return b.end(i) - v.currentTime;
    return 0; };
  async function pump(t) {
    if (t.busy) return;
    t.busy = true;
    try {
      while (t.next < t.reps[t.rep].segs.length && ahead(t) < 2.0) {
        if (t.kind == 'video' && t.next == %(switch)d && t.rep == 0)
          t.rep = 1;
        const r = t.reps[t.rep];
        if (t.inited != t.rep) {
          const init = await get(r.init);
          await done(t.sb, () => t.sb.appendBuffer(init));
          t.inited = t.rep;
        }
        const seg = await get(r.segs[t.next]);
        await done(t.sb, () => t.sb.appendBuffer(seg));
        t.next++;
        // what is more than a second behind, a whole segment at a time
        const b = t.sb.buffered, cut = Math.floor(v.currentTime) - 1;
        if (b.length && cut > b.start(0))
          await done(t.sb, () => t.sb.remove(b.start(0), cut));
      }
      if (tracks.every(t => t.next >= t.reps[t.rep].segs.length && !t.sb.updating)
          && ms.readyState == 'open')
        ms.endOfStream();
    } catch (e) { say('mse pump error ' + t.kind + ' ' + e); }
    t.busy = false;
  }
  for (const t of tracks) await pump(t);
  const held = t => { const b = t.sb.buffered; return b.length ?
    b.start(0).toFixed(1) + '-' + b.end(b.length - 1).toFixed(1) : 'none'; };
  say('mse ready ' + held(tracks[0]) + ' ' + held(tracks[1]));
  v.addEventListener('timeupdate', () => tracks.forEach(pump));
  v.addEventListener('playing', () => {
    if (asked) say('mse playing ' + pass + ' after ' +
                   Math.round(performance.now() - asked) + ' ms'); });
  v.addEventListener('waiting', () => { waits++;
    say('mse waiting at ' + v.currentTime.toFixed(2)); });
  v.addEventListener('resize', () => say('mse resize ' + v.videoWidth + 'x' +
    v.videoHeight + ' at ' + v.currentTime.toFixed(1)));
  v.addEventListener('seeked', () => say('mse seeked ' + v.currentTime.toFixed(1)));
  v.addEventListener('error', () => say('mse error ' +
    (v.error ? v.error.code + ' ' + v.error.message : '?')));
  v.addEventListener('ended', () => say('mse ended ' + pass + ' ' +
    v.currentTime.toFixed(1) + ' ' + v.videoWidth + 'x' + v.videoHeight +
    ' gap ' + Math.round(gap) + ' waits ' + waits + ' held ' +
    held(tracks[0]) + ' ' + held(tracks[1])));
  // as a person drags the bar back: all of it thrown away, fetched
  // again from there in the quality the player has now
  v.addEventListener('seeking', async () => {
    if (!pass) return;
    for (const t of tracks) {
      while (t.busy) await new Promise(r => setTimeout(r, 20));
      t.busy = true;
      if (t.sb.updating) t.sb.abort();
      await done(t.sb, () => t.sb.remove(0, Infinity));
      t.next = Math.floor(v.currentTime / m.segment);
      t.busy = false;
    }
    tracks.forEach(pump);
  });
  document.addEventListener('click', () => {
    if (v.ended) { pass++; v.currentTime = 1.5; }
    asked = performance.now(); gap = 0; waits = 0;
    v.play().catch(e => say('mse play refused ' + e.name));
  });
}
main().catch(e => say('mse failed ' + e));
</script></body></html>""" % {"switch": SWITCH_AT}).encode()

TYPES = ['video/webm; codecs="vp09.00.20.08"',
         'video/webm; codecs="vp09.00.30.08"',
         'audio/webm; codecs="opus"',
         'video/mp4; codecs="av01.0.05M.08"']


def make_stream(work):
    """The segments, made by the host's FFmpeg as YouTube's are: each
    quality and the sound a DASH stream of its own - an initialisation
    segment and one-second media segments, one track numbered 1 - from
    the same six seconds. Returns (manifest, {name: bytes}, sources)."""
    src = os.path.join(work, "src.mkv")
    ins, chain = [], ""
    for i, c in enumerate(COLOURS):
        ins += ["-f", "lavfi", "-i",
                f"color=c=0x{c}:size=640x480:rate=25:duration=1"]
        chain += f"[{i}:v]"
    ins += ["-f", "lavfi", "-i", f"sine=frequency=1000:sample_rate=48000:"
            f"duration={SECONDS}"]
    if ffmpeg(*ins, "-filter_complex",
              f"{chain}concat=n={SECONDS}:v=1:a=0[v]", "-map", "[v]",
              "-map", f"{SECONDS}:a", "-ac", "2", "-c:v", "rawvideo",
              "-c:a", "pcm_s16le", src).returncode:
        return None, {}, {}
    vp9 = ["-c:v", "libvpx-vp9", "-g", "25", "-keyint_min", "25",
           "-deadline", "realtime", "-cpu-used", "8"]
    x, y, w, h = BADGE
    jobs = {
        "v0": ["-map", "0:v", "-vf", "scale=320:240", "-b:v", "150k"] + vp9,
        "v1": ["-map", "0:v", "-vf", f"drawbox=x={x}:y={y}:w={w}:h={h}:"
               "color=white:t=fill", "-b:v", "400k"] + vp9,
        "a": ["-map", "0:a", "-c:a", "libopus", "-b:a", "96k"],
    }
    blobs, reps, sources = {}, {}, {}
    for name, args in jobs.items():
        d = os.path.join(work, name)
        os.makedirs(d)
        r = subprocess.run(["ffmpeg", "-hide_banner", "-loglevel", "error",
                            "-y", "-i", src] + args +
                           ["-f", "dash", "-dash_segment_type", "webm",
                            "-seg_duration", "1", "-use_template", "1",
                            "-use_timeline", "0", "-init_seg_name",
                            "init.webm", "-media_seg_name",
                            "seg-$Number$.webm", "out.mpd"],
                           cwd=d, capture_output=True)
        segs = sorted((f for f in os.listdir(d) if f.startswith("seg-")),
                      key=lambda f: int(f[4:-5]))
        if r.returncode or not segs:
            return None, {}, {}
        whole = open(os.path.join(d, "init.webm"), "rb").read()
        blobs[f"{name}-init.webm"] = whole
        for f in segs:
            blob = open(os.path.join(d, f), "rb").read()
            blobs[f"{name}-{f}"] = blob
            whole += blob
        # the stream whole, as the player puts it together: FFmpeg
        # decodes it for the colours the screen should show
        sources[name] = os.path.join(work, f"{name}.webm")
        with open(sources[name], "wb") as fh:
            fh.write(whole)
        reps[name] = {"init": f"{name}-init.webm",
                      "segs": [f"{name}-{f}" for f in segs]}
    manifest = {
        "duration": SECONDS, "segment": 1, "types": TYPES,
        "video": [dict(reps["v0"], type=TYPES[0]),
                  dict(reps["v1"], type=TYPES[1])],
        "audio": [dict(reps["a"], type=TYPES[2])],
    }
    return manifest, blobs, sources


def host_pixel(path, at, x, y):
    """The pixel (x, y) of the frame 'at' seconds in, on the page's
    320 x 240 box, as FFmpeg on the host decodes and scales it"""
    raw = subprocess.run(["ffmpeg", "-hide_banner", "-loglevel", "error",
                          "-ss", str(at), "-i", path, "-frames:v", "1",
                          "-vf", "scale=320:240", "-f", "rawvideo",
                          "-pix_fmt", "rgb24", "-"],
                         capture_output=True).stdout
    if len(raw) < 320 * 240 * 3:
        return None
    o = (y * 320 + x) * 3
    return tuple(raw[o:o + 3])


def badge_shown(q, org):
    """Whether the corner of the video is the larger quality's white"""
    _, _, at = q.screen_raw()
    return min(at(org[0] + 20, org[1] + 15)) >= 215


def main():
    print()
    print("--- A YouTube-like player in Weft (64-bit kernel) ---")
    reason = no64()
    if reason:
        print("SKIPPED: " + reason)
        return summary()
    if not os.path.exists(APPS):
        print("SKIPPED: no weft.tapp - make webkit")
        return summary()
    if not shutil.which("ffmpeg"):
        print("SKIPPED: no FFmpeg on this machine to make the media with")
        return summary()

    work = tempfile.mkdtemp()
    try:
        manifest, blobs, sources = make_stream(work)
        check(f"the host's FFmpeg makes the segments ({len(blobs)} files)",
              manifest is not None)
        if manifest is None:
            return summary()
        for name, blob in blobs.items():
            serve(name, blob, "audio/webm" if name.startswith("a-")
                  else "video/webm")
        serve("manifest.json", json.dumps(manifest).encode(),
              "application/json")
        ROUTES["/player.html"] = lambda h, body: (
            200, [("Content-Type", "text/html; charset=utf-8")], PLAYER)
        # what the screen should show: the first quality's red, then the
        # larger one's cyan at the end, and its badge in the corner
        first = host_pixel(sources["v0"], 0.5, 160, 120)
        last = host_pixel(sources["v1"], SECONDS - 0.5, 160, 120)
        corner0 = host_pixel(sources["v0"], 0.5, 20, 15)
        corner1 = host_pixel(sources["v1"], 0.5, 20, 15)
        check(f"and only the larger quality has the white badge (FFmpeg: "
              f"{corner0} at the smaller's corner, {corner1} at the "
              f"larger's)", corner0 is not None and min(corner0) < 215 and
              corner1 is not None and min(corner1) >= 215)
        port, stop = start_http_server()
        iso = os.path.join(work, "t.iso")
        wav = os.path.join(work, "out.wav")
        try:
            check("the disc with the kernel and Weft builds",
                  make_iso64(os.path.join(work, "iso"), iso, graphics=True,
                             tapps=[APPS]))
            q = Qemu(KERNEL, INITRD, cdrom=iso, audio=wav, cpus=2,
                     serial=os.path.join(work, "serial.log"),
                     qemu="qemu-system-x86_64", ram_mib=2048)
            try:
                q.wait_serial("thread64>", timeout=120)
                q.wait_serial("[net] DHCP", timeout=60)
                q.type_line("desktop")
                q.wait_serial("The desktop is starting", timeout=30)
                check("the desktop comes up", q.wait_desktop())
                q.mouse_home()
                player(q, port, wav, first, last)
            finally:
                q.close()
        finally:
            stop()
    finally:
        shutil.rmtree(work, ignore_errors=True)
    return summary()


def player(q, port, wav, first, last):
    seen, done = open_page(q, port, "/player.html")
    check(f"Weft loads the player ({done})", done is not None)
    if done is None:
        return
    types = wait_line(q, seen, "[weft] title mse types", 60)
    check(f"it can be fed both VP9 qualities and Opus, and not AV1, which "
          f"there is no decoder for ({types})",
          types == "[weft] title mse types yes yes yes no")
    ready = wait_line(q, seen, "[weft] title mse ready", 120)
    org = video_origin(q) if ready else None
    check(f"the player has the first two seconds of the video in its "
          f"SourceBuffer, and the sound from the start ({ready}; the video "
          f"at {org})", ready is not None and
          ready.startswith("[weft] title mse ready 0.0-2.0 0.0-") and
          org is not None)
    if ready is None or org is None:
        tell(q, seen)
        close_weft(q, seen)
        return
    x, y = org[0] + 160, org[1] + 120
    shown0, end = None, time.time() + 30
    while time.time() < end and not close_to(shown0, first):
        _, _, at = q.screen_raw()
        shown0 = at(x, y)
    check(f"its first frame is on the screen, in FFmpeg's colour ({shown0}; "
          f"FFmpeg {first}) and without the larger quality's badge",
          close_to(shown0, first) and not badge_shown(q, org))
    before = max(os.path.getsize(wav) - 44, 0) if os.path.exists(wav) else 0
    q.click(*click_spot(org))
    playing = wait_line(q, seen, "[weft] title mse playing 0 after", 60)
    ms = int(playing.split()[-2]) if playing else None
    check(f"clicked, it plays at once ({playing})",
          ms is not None and ms < 1000)
    resize = wait_line(q, seen, "[weft] title mse resize 640x480", 60)
    badge, cyan = False, None
    end = time.time() + 60
    while resize and not (badge and close_to(cyan, last)) and \
            time.time() < end:
        badge = badge or badge_shown(q, org)
        _, _, at = q.screen_raw()
        cyan = at(x, y)
    check(f"three seconds in the quality goes up: the video is 640 x 480 "
          f"({resize}), the screen shows the larger quality's frames, its "
          f"badge in the corner ({badge}), to its last colour ({cyan}; "
          f"FFmpeg {last})", resize is not None and badge and
          close_to(cyan, last))
    ended = wait_line(q, seen, "[weft] title mse ended 0", 60)
    if ended is None:
        tell(q, seen)
        close_weft(q, seen)
        return
    words = ended.split()
    # [weft] title mse ended 0 6.0 640x480 gap N waits N held V A
    gap, waits = int(words[8]), int(words[10])
    held = words[12]
    check(f"it ends six seconds in, at 640 x 480 ({ended})",
          words[5:7] == [f"{SECONDS}.0", "640x480"])
    check(f"the page's timers ran all along: the longest its setInterval "
          f"of 20 ms waited while the video played was {gap} ms",
          gap < 1000)
    check(f"and the player, never more than two seconds ahead, never ran "
          f"dry ({waits} 'waiting')", waits == 0)
    check(f"what was played was let go: the video's SourceBuffer holds "
          f"only the end ({held})",
          float(held.split("-")[0]) >= 1.0)
    # QEMU writes the card's sound out in its own time: read it again
    # until the whole tone is there, or long enough that it never will be
    deadline = time.time() + 10
    tone = wav_tone(wav, before)
    while (tone is None or tone[1] < SECONDS * 1000 - 800) and \
            time.time() < deadline:
        time.sleep(0.25)
        tone = wav_tone(wav, before)
    check(f"and its sound came out of the card for the six seconds "
          f"(peak, ms, Hz: {tone})", tone is not None and
          abs(tone[2] - 1000) <= 20 and
          SECONDS * 1000 - 800 <= tone[1] <= SECONDS * 1000 + 800)
    q.click(*click_spot(org))
    seeked = wait_line(q, seen, "[weft] title mse seeked", 60)
    again = wait_line(q, seen, "[weft] title mse ended 1", 90)
    # (the seek ends playing, and the page reads the time when its
    # 'seeked' comes round, which can be a frame or two on)
    at = float(seeked.split()[-1]) if seeked else None
    check(f"clicked again, it seeks back to 1.5 s, fetches from there and "
          f"plays to the end again ({seeked}; {again})",
          at is not None and 1.5 <= at < 2.0 and again is not None and
          again.split()[5:7] == [f"{SECONDS}.0", "640x480"])
    out = q.serial()[seen:].replace("\r", "").split("\n")
    errors = [l for l in out if re.match(r"\[weft\] title mse (pump error|"
                                         r"error|failed|play refused)", l)]
    check(f"and no append, remove or play was refused on the way "
          f"({errors[:3]})", not errors)
    if again is None:
        tell(q, seen)
    close_weft(q, seen)


if __name__ == "__main__":
    sys.exit(main())
