#!/usr/bin/env python3
"""ThreadOS smoke test: Bluetooth headphones (A2DP).

Headphones are paired once and from then on are where the sound goes:
every program that plays something - a tone from the shell, the beep -
is heard in them, at the loudness the volume says, and they come back
by themselves when they are switched on again. What makes that so:

  pairing them asks nothing (no screen, no buttons: "just works"), and
  on the pairing's own connection the host opens AVDTP over L2CAP,
  finds among the stream end points the headphones offer the one that
  takes SBC (not their microphone's source, not one in use, not an AAC
  or a video sink), configures it - 48 kHz, stereo, the bitpool the
  specification recommends for high quality - and opens the stream;
  the sound is SBC in RTP packets, as many frames to a packet as the
  headphones' MTU takes, sent at the pace it is played - never far
  ahead, which a real pair's buffer could not hold - in ACL packets no
  longer than the controller said it takes, and never more of them at
  once than it has room for (Number Of Completed Packets counted);
  decoded by FFmpeg's SBC decoder - written apart from the kernel's
  encoder - the left channel has the left note and the right the right
  one, at the level played, and not a sample lost or added;
  'volume 50' is 20 dB quieter in them; 'beep' beeps in them;
  after a while of quiet the stream is suspended, and started again
  when there is sound;
  the headphones' own pause holds the stream for a few seconds, after
  which the host plays the rest; their play button starts it at once;
  their own questions (the stream end points, the configuration) are
  answered, and a configuration of theirs is refused - the stream is
  configured from this side;
  switched off, the link drops and the host pages them again later -
  once, not over and over; switched on, they connect to the host and
  are let in, with the key kept and nothing asked;
  after a restart the host connects to them by itself, and headphones
  that take only joint stereo up to bitpool 35 get exactly that;
  forgotten ('bt forget'), they are let go and not paged again.

The headphones are scripts/btadapter.py's controller with
scripts/btsink.py's L2CAP and AVDTP behind it, written from the
specifications (Core 5.4 vol 3 part A, AVDTP 1.3, A2DP 1.3) - not from
the kernel - and as strict as they are: an option the host does not
know, a frame header that does not match the configuration, a packet
too long for the MTU or the controller, each is counted as an error.
"""

import math
import os
import shutil
import struct
import subprocess
import sys
import tempfile
import time

sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
from ptest import *          # noqa: F401,F403
from ptest import check, summary, no64
from usbredir import Redir
from btadapter import (BtAdapter, Headphones, CREATE_CONN, ACCEPT_CONN,
                       LINK_KEY_REPLY, IO_CAP_REPLY, DISCONNECT)
from btsink import (DISCOVER, GET_CAPS, SET_CONFIG, GET_CONFIG, OPEN, START,
                    SUSPEND, ACCEPT, REJECT_MSG, Sep, sbc_caps,
                    sbc_frame_length)

HEADPHONES = "4c:87:5d:0a:b0:01"
NAME = "ThreadOS Headphones"
RATE = 48000
FFMPEG = shutil.which("ffmpeg")


def said(q, mark, texts, timeout):
    """What the port said from 'mark' on, once one of 'texts' is in it
    (or the time is up)"""
    if isinstance(texts, str):
        texts = (texts,)
    end = time.time() + timeout
    out = q.serial()[mark:]
    while not any(t in out for t in texts) and time.time() < end:
        time.sleep(0.3)
        out = q.serial()[mark:]
    return out


def line_with(out, text):
    return next((l.strip() for l in out.splitlines() if text in l), "")


def wait_for(cond, timeout, step=0.1):
    end = time.time() + timeout
    while not cond() and time.time() < end:
        time.sleep(step)
    return cond()


def suspended_after(sink, n_suspends, timeout=10):
    """The host suspends the stream once it has been quiet a while: then
    everything it played has been sent"""
    return wait_for(lambda: len(sink.suspends) > n_suspends and
                    sink.state == "open", timeout)


def decode(sbc):
    """FFmpeg's SBC decoder: the two channels, as lists of samples"""
    if not FFMPEG or not sbc:
        return None, None
    out = subprocess.run([FFMPEG, "-hide_banner", "-loglevel", "error",
                          "-f", "sbc", "-i", "-", "-f", "s16le", "-ac", "2",
                          "-"], input=bytes(sbc), capture_output=True,
                         timeout=60).stdout
    pcm = struct.unpack("<%dh" % (len(out) // 2), out[:len(out) // 2 * 2])
    return list(pcm[0::2]), list(pcm[1::2])


def goertzel(x, f):
    """The amplitude of one frequency in x"""
    w = 2 * math.pi * f / RATE
    c = 2 * math.cos(w)
    s1 = s2 = 0.0
    for v in x:
        s0 = v + c * s1 - s2
        s2, s1 = s1, s0
    return math.sqrt(max(s1 * s1 + s2 * s2 - c * s1 * s2, 0)) / len(x) * 2


def tone_span(ch, floor):
    """Where the sound is: the first and the last sample above 'floor'"""
    loud = [i for i, v in enumerate(ch) if abs(v) > floor]
    return (loud[0], loud[-1] + 1) if loud else (0, 0)


def notes(L, R, start, freqs):
    """Each channel's amplitude at each frequency, over a tenth of a
    second from 'start' (a whole number of periods of every note)"""
    seg = slice(start, start + RATE // 10)
    return ({f: goertzel(L[seg], f) for f in freqs},
            {f: goertzel(R[seg], f) for f in freqs})


def played(q, sink, cmd, frames, timeout=60):
    """Runs a sound command, waits for the stream to go quiet, and hands
    back the program's output and the SBC it put on the air"""
    at, n_susp = len(sink.sbc), len(sink.suspends)
    tone = cmd.startswith("run sndtone")
    out = q.command(cmd, "sndtone:" if tone else "beep:", timeout=timeout)
    if tone:
        mark = len(q.serial()) - len(out)
        out = said(q, mark, ("frames played", "stopped", "no sound"),
                   timeout)
    suspended_after(sink, n_susp)
    return out, bytes(sink.sbc[at:])


def rtp_sound(sink, first):
    """The RTP packets from index 'first' on: consecutive sequence
    numbers, timestamps that advance by the samples each one carries
    (a gap only forward), the same number of frames in each"""
    pk = sink.packets[first:]
    seq_ok = all((b[1] - a[1]) & 0xFFFF == 1 for a, b in zip(pk, pk[1:]))
    stamp_ok = all(((b[2] - a[2]) & 0xFFFFFFFF) >= a[3] * 128 and
                   ((b[2] - a[2]) & 0xFFFFFFFF) < RATE * 60
                   for a, b in zip(pk, pk[1:]))
    exact = sum(1 for a, b in zip(pk, pk[1:])
                if ((b[2] - a[2]) & 0xFFFFFFFF) == a[3] * 128)
    return pk, seq_ok, stamp_ok, exact


def boot(work, name, disk, bt):
    r = Redir(bt)
    q = Qemu(KERNEL, INITRD, append=TEXT_MODE, disk=disk, sata=True,
             serial=os.path.join(work, name + ".log"),
             devices=["-device", "qemu-xhci,id=xhci", *r.qemu_args(0)])
    return q, r


def check_tone(label, L, R, total, left=440, right=1000, level=None):
    """The decoded tone: its length, its notes, each on its own side;
    the amplitude of the left note is handed back"""
    if L is None:
        print("  (FFmpeg not found: %s not decoded)" % label)
        return None
    a, b = tone_span(L, 400)
    check("%s: every sample there, none added (%d decoded, %d played)"
          % (label, b - a, total), abs((b - a) - total) <= 256)
    nl, nr = notes(L, R, a + RATE // 2, (left, right))
    check("%s: the left channel has the left note, %d Hz (%d against %d)"
          % (label, left, nl[left], nl[right]),
          nl[left] > 1000 and nl[right] < nl[left] / 100)
    check("%s: the right channel the right note, %d Hz (%d against %d)"
          % (label, right, nr[right], nr[left]),
          nr[right] > 1000 and nr[left] < nr[right] / 100)
    if level:
        check("%s: at the level played, %d (%.0f, %.0f)"
              % (label, level, nl[left], nr[right]),
              abs(20 * math.log10(nl[left] / level)) < 0.5 and
              abs(20 * math.log10(nr[right] / level)) < 0.5)
    return nl[left]


def first_boot(work, disk, bt):
    hp = bt.hp
    q, r = boot(work, "a", disk, bt)
    try:
        q.wait_serial("thread64>", timeout=90)
        q.wait_serial("[ OK ] Bluetooth:", timeout=60)
        out = q.command("bt scan 4", "bt: devices heard", timeout=90)
        check("a search hears the headphones, by name (%s)"
              % line_with(out, HEADPHONES),
              NAME in line_with(out, HEADPHONES))

        # --- paired: nothing asked, A2DP on the same connection ---------
        mark = len(q.serial())
        q.type_line("bt pair " + HEADPHONES)
        out = said(q, mark, (NAME + " connected: sound", "no sound",
                             "not paired"), 60)
        check("paired and encrypted, nothing asked (they have no screen "
              "and no buttons)",
              "[bt] paired with %s, encrypted" % NAME in out and
              "does it show" not in out and hp.pairings == 1)
        line = line_with(out, NAME + " connected")
        check("the sound connected: SBC at 48 kHz, stereo, bitpool 51 "
              "('%s')" % line,
              line == "[bt] %s connected: sound (SBC, 48 kHz, stereo, "
                      "bitpool 51)" % NAME)
        sink = hp.sink
        sigs = [c for c, _ in sink.commands]
        asked = [d[0] >> 2 for c, d in sink.commands if c == GET_CAPS]
        check("the stream end points found, the capabilities asked only "
              "of free audio sinks - the AAC one, then the SBC one - and "
              "that one configured and opened (%s, asked %s)"
              % ([hex(s) for s in sigs], asked),
              sigs == [DISCOVER, GET_CAPS, GET_CAPS, SET_CONFIG, OPEN] and
              asked == [3, 4] and sink.config and sink.config[0] == 4)
        cfg = sink.config[1] if sink.config else b""
        check("configured as 48 kHz stereo, 16 blocks, 8 subbands, "
              "loudness, bitpool up to 51 (%s)" % cfg.hex(),
              cfg[:2] == b"\x12\x15" and len(cfg) == 4 and cfg[3] == 51 and
              2 <= cfg[2] <= 51)
        opts = sink.host_options
        check("the host's L2CAP configuration: its MTU and nothing else, "
              "on both channels (%s)" % opts,
              sorted(k for k, _ in opts) == ["media", "sig"] and
              all(o == [(1, struct.pack("<H", 672))] for _, o in opts))
        check("the headphones' question about the host's features "
              "answered: not supported (%s)"
              % [a.hex() for a in sink.info_answers],
              sink.info_answers == [b"\x02\x00\x01\x00"])
        check("nothing the headphones found wrong so far (%s)"
              % sink.errors[:3], sink.errors == [])
        out = q.command("bt", "( 'bt scan'", timeout=20)
        check("'bt' says they are connected, and as what",
              "paired:  %s  %s  - connected: sound (SBC, 48 kHz, stereo, "
              "bitpool 51)" % (HEADPHONES, NAME) in out)

        # --- a tone, left and right ---------------------------------------
        q.command("volume 100", "volume:")
        first = len(sink.packets)
        starts = len(sink.starts)
        out, sbc = played(q, sink, "run sndtone 3000 440 1000 16000", 144000)
        check("the tone played to the end ('%s')"
              % line_with(out, "sndtone:"),
              "sndtone: 144000 frames played" in out)
        check("the stream started for it, and suspended after the quiet",
              len(sink.starts) == starts + 1 and sink.state == "open")
        L, R = decode(sbc)
        full = check_tone("3 s at 16000", L, R, 144000, level=16000)
        pk, seq_ok, stamp_ok, exact = rtp_sound(sink, first)
        per = sorted(set(p[3] for p in pk))
        check("RTP: consecutive sequence numbers, timestamps that advance "
              "by the samples sent (%d packets, %d exactly)"
              % (len(pk), exact),
              len(pk) > 100 and seq_ok and stamp_ok and
              exact >= len(pk) - 3)
        check("seven 114-byte frames to a packet: as many as an MTU of "
              "895 takes (%s)" % per, per == [7])
        # the pace: the first 3 s of sound in about 3 s, never more than a
        # fraction of a second ahead of the clock
        t0, s0 = pk[0][0], pk[0][2]
        lead = max((p[2] - s0) / RATE - (p[0] - t0) for p in pk)
        tone = [p for p in pk if (p[2] - s0) < 144000]
        # the samples themselves, not the timestamps: a stream that falls
        # behind skips its stamps forward, and 3 s of stamps then come in
        # 3 s with a fraction of the sound in them
        sent = sum(p[3] * 128 for p in tone)
        span = tone[-1][0] - t0 if tone else 0
        check("sent at the pace it plays: 3 s of tone (%d samples) over "
              "%.2f s, at most %.0f ms ahead of the clock"
              % (sent, span, lead * 1000),
              sent >= 144000 - 7 * 128 and 2.5 <= span <= 4.5 and
              lead <= 0.2)
        check("ACL packets no longer than the controller's 310 bytes - an "
              "RTP packet in three of them - and never more held than its "
              "10 buffers (most %d; %s)" % (bt.most_inflight,
                                            bt.acl_wrong[:3]),
              bt.acl_wrong == [] and max(bt.acl_sizes) == 310 and
              bt.most_inflight <= 10)
        check("nothing the headphones found wrong in the sound (%s)"
              % sink.errors[:3], sink.errors == [] and sink.late == 0)

        # --- quieter --------------------------------------------------------
        q.command("volume 50", "volume:")
        out, sbc = played(q, sink, "run sndtone 1500 440 1000 16000", 72000)
        L, R = decode(sbc)
        half = check_tone("at volume 50", L, R, 72000)
        if full and half:
            db = 20 * math.log10(half / full)
            check("'volume 50' is 20 dB quieter in the headphones "
                  "(%.2f dB)" % db, abs(db + 20) < 0.5)

        # --- the beep -------------------------------------------------------
        out, sbc = played(q, sink, "beep 880 300", 0)
        check("'beep' says where it beeps ('%s')" % line_with(out, "beep:"),
              "beep: 880 Hz for 300 ms (%s)" % NAME in out)
        L, R = decode(sbc)
        if L is not None:
            a, b = tone_span(L, 200)
            nl, _ = notes(L, R, a + RATE // 20, (880, 440, 1000))
            check("and it is heard in them: 880 Hz for 300 ms (%d samples, "
                  "%s)" % (b - a, {k: round(v) for k, v in nl.items()}),
                  abs((b - a) - 14400) <= 512 and nl[880] > 300 and
                  nl[880] > 20 * max(nl[440], nl[1000]))

        # --- their pause and play buttons -----------------------------------
        q.command("volume 100", "volume:")
        at, first = len(sink.sbc), len(sink.packets)
        hold_starts = len(sink.starts)
        mark = len(q.serial())
        q.type_line("run sndtone 8000 440 1000 16000")
        wait_for(lambda: len(sink.packets) > first + 30, 10)
        a = sink.pause()
        tp = time.monotonic()
        check("the headphones pause the stream (%s)" % (a,),
              a is not None and a[0] == ACCEPT)
        time.sleep(2.5)
        during = [p for p in sink.packets[first:] if p[0] > tp + 0.05]
        check("while paused: no sound, and the host does not start it again "
              "at once (%d packets, %d starts)"
              % (len(during), len(sink.starts) - hold_starts),
              not during and sink.late == 0 and
              len(sink.starts) == hold_starts + 1)
        wait_for(lambda: len(sink.starts) > hold_starts + 1, 5)
        again = sink.starts[hold_starts + 1:]
        check("a few seconds later it plays the rest by itself (%.1f s)"
              % (again[0] - tp if again else -1),
              again and 2.8 <= again[0] - tp <= 5.5)
        time.sleep(1)
        a = sink.pause()
        tp = time.monotonic()
        time.sleep(0.8)
        b = sink.play()
        # from the moment the accept was read: sound may follow it at once
        tr = sink.starts[-1] if b and b[0] == ACCEPT else time.monotonic()
        resumed = wait_for(lambda: any(p[0] > tr for p in sink.packets), 2)
        check("paused again and played from the headphones: the sound "
              "comes back at once (%s, %s)" % (a, b),
              a and a[0] == ACCEPT and b and b[0] == ACCEPT and resumed and
              not [p for p in sink.packets if tp + 0.05 < p[0] < tr])
        out = said(q, mark, ("frames played", "stopped", "no sound"), 30)
        check("the program played all of it ('%s')"
              % line_with(out, "sndtone:"),
              "sndtone: 384000 frames played" in out)
        suspended_after(sink, len(sink.suspends) - 1)
        L, R = decode(bytes(sink.sbc[at:]))
        check_tone("8 s, paused twice", L, R, 384000, level=16000)
        check("nothing the headphones found wrong (%s)" % sink.errors[:3],
              sink.errors == [] and sink.late == 0)

        # --- their questions ------------------------------------------------
        a = sink.ask(DISCOVER)
        check("asked, the host says what it has: one audio source, in use "
              "(%s)" % (a,), a == (ACCEPT, DISCOVER, bytes([1 << 2 | 2, 0])))
        a = sink.ask(GET_CONFIG, bytes([1 << 2]))
        check("and what it configured: the transport and the same SBC "
              "configuration (%s)" % (a,),
              a == (ACCEPT, GET_CONFIG, bytes([1, 0, 7, 6, 0, 0]) + cfg))
        a = sink.ask(SET_CONFIG, bytes([1 << 2, 4 << 2, 1, 0, 7, 6, 0, 0]) +
                     cfg)
        check("a configuration of theirs is refused: it is in use (%s)"
              % (a,), a is not None and a[0] == REJECT_MSG and
              a[2][-1:] == b"\x13")

        # --- switched off, and on -------------------------------------------
        pages = len([p for p in bt.sent(CREATE_CONN) if p[:6] == hp_addr()])
        mark = len(q.serial())
        bt.switch_off()
        out = said(q, mark, NAME + " disconnected", 20)
        check("switched off, the link is seen to drop",
              "[bt] %s disconnected" % NAME in out)
        time.sleep(8)
        tried = len([p for p in bt.sent(CREATE_CONN)
                     if p[:6] == hp_addr()]) - pages
        check("the host pages them again, but not over and over: once in "
              "8 s (%d)" % tried, tried == 1)
        mark = len(q.serial())
        keys = len(bt.sent(LINK_KEY_REPLY))
        bt.switch_on()
        out = said(q, mark, (NAME + " connected: sound", "no sound"), 30)
        acc = bt.sent(ACCEPT_CONN)
        check("switched on, they connect and are let in, the host leaving "
              "them the central (%s)" % [x.hex() for x in acc],
              acc and acc[-1] == hp_addr() + b"\x01" and
              "[bt] %s connected: sound (SBC, 48 kHz, stereo, bitpool 51)"
              % NAME in out)
        check("with the key kept - no pairing, nothing asked",
              len(bt.sent(LINK_KEY_REPLY)) == keys + 1 and
              hp.pairings == 1 and len(bt.sent(IO_CAP_REPLY)) == 1)
        sink = hp.sink
        out, sbc = played(q, sink, "run sndtone 1000 440 1000 16000", 48000)
        check("and the sound is in them again ('%s')"
              % line_with(out, "sndtone:"),
              "sndtone: 48000 frames played" in out)
        L, R = decode(sbc)
        check_tone("after switching on", L, R, 48000, level=16000)
        check("nothing the headphones found wrong (%s)" % sink.errors[:3],
              sink.errors == [])
    finally:
        q.close()
        r.close()


def hp_addr():
    return bytes.fromhex(HEADPHONES.replace(":", ""))[::-1]


def second_boot(work, disk, key):
    """A restart: the host connects to them by itself. These take only
    joint stereo, up to bitpool 35, through an MTU of 672 - and the
    controller is another kind: four buffers of 1021 bytes."""
    hp = Headphones(seps=[Sep(2, info=sbc_caps(modes=0x01, hi=35))],
                    media_mtu=672)
    hp.link_key = key
    bt = BtAdapter(eir=True, headphones=hp, acl=(1021, 4))
    q, r = boot(work, "b", disk, bt)
    try:
        q.wait_serial("thread64>", timeout=90)
        out = said(q, 0, (NAME + " connected: sound", "no sound"), 60)
        line = line_with(out, NAME + " connected")
        check("after a restart they are connected by the host itself, in "
              "joint stereo at bitpool 35 ('%s')" % line,
              # the shell's prompt may stand before it on the line
              line.endswith("[bt] %s connected: sound (SBC, 48 kHz, joint "
                            "stereo, bitpool 35)" % NAME) and
              any(p[:6] == hp_addr() for p in bt.sent(CREATE_CONN)))
        sink = hp.sink
        cfg = sink.config[1] if sink.config else b""
        check("configured as they asked: joint stereo, bitpool up to 35 "
              "(%s)" % cfg.hex(), cfg[:1] == b"\x11" and cfg[3:] == b"\x23")
        q.command("volume 100", "volume:")
        first = len(sink.packets)
        out, sbc = played(q, sink, "run sndtone 1500 440 1000 16000", 72000)
        check("a tone played to them ('%s')" % line_with(out, "sndtone:"),
              "sndtone: 72000 frames played" in out)
        L, R = decode(sbc)
        check_tone("joint stereo", L, R, 72000, level=16000)
        size = sbc_frame_length(sbc[:4]) if len(sbc) >= 4 else 0
        per = sorted(set(p[3] for p in sink.packets[first:]))
        want = min(15, (672 - 13) // size) if size else -1
        check("as many %d-byte frames to a packet as an MTU of 672 takes: "
              "%d (%s)" % (size, want, per), per == [want])
        check("each packet in one ACL packet of the controller's 1021 "
              "bytes, at most its 4 held (%d; %s)"
              % (bt.most_inflight, bt.acl_wrong[:3]),
              bt.acl_wrong == [] and bt.most_inflight <= 4 and
              max(bt.acl_sizes) < 1021)
        check("nothing the headphones found wrong (%s)" % sink.errors[:3],
              sink.errors == [] and sink.late == 0)

        # --- forgotten -------------------------------------------------------
        out = q.command("bt forget " + HEADPHONES, "bt:", timeout=20)
        check("'bt forget' forgets them", "bt: forgotten" in out)
        check("and lets them go at once",
              wait_for(lambda: not hp.connected, 5) and
              any(p[:2] == struct.pack("<H", hp.handle)
                  for p in bt.sent(DISCONNECT)))
        pages = len(bt.sent(CREATE_CONN))
        time.sleep(7)
        out = q.command("bt", "( 'bt scan'", timeout=20)
        check("they are not paged again, nor listed as paired",
              len(bt.sent(CREATE_CONN)) == pages and HEADPHONES not in out)
    finally:
        q.close()
        r.close()


def main():
    print()
    print("--- Bluetooth: headphones (A2DP) ---")
    reason = no64()
    if reason:
        print("SKIPPED: " + reason)
        return summary()
    work = tempfile.mkdtemp()
    disk = os.path.join(work, "disk.img")
    with open(disk, "wb") as fh:
        fh.truncate(DISK_SIZE)
    try:
        hp = Headphones()
        bt = BtAdapter(eir=True, headphones=hp, acl=(310, 10))
        first_boot(work, disk, bt)
        time.sleep(1)
        second_boot(work, disk, hp.link_key)
    finally:
        if os.environ.get("BT_KEEP"):
            print("kept:", work)
        else:
            for f in os.listdir(work):
                os.unlink(os.path.join(work, f))
            os.rmdir(work)
    return summary()


if __name__ == "__main__":
    sys.exit(main())
