#!/usr/bin/env python3
"""ThreadOS test: OpenAL Soft, the sound LWJGL gives Java games.

OpenAL Soft 1.25.2 (third_party/openal-soft, `make openal`) plays
through a backend of ThreadOS's own (apps/openal/threados.cpp) into the
sound stream, sixteen-bit stereo at 48 kHz. libc/tests/altest.c asks of
it what a game does - Minecraft, through LWJGL, the same - and prints
each answer:

- the default device is ThreadOS's sound, mixing at the stream's rate;
  a device of another name is refused with ALC_INVALID_VALUE (the
  backend throws, OpenAL catches - C++ exceptions, libc/libceh.ld);
- AL calls made wrong report the errors the OpenAL 1.1 specification
  gives them, through alGetError (OpenAL Soft throws each inside
  itself and catches it at the API's edge);
- a 1000 Hz tone recorded at 44.1 kHz plays to its end, its offset
  moving all the while, and the device closes;

and QEMU's HDA, writing what it plays into a file, plays the tone: two
seconds of it, at 1000 Hz, resampled to 48 kHz on the way.

Run on its own or through scripts/run_tests.py.
"""

import os
import sys
import tempfile

sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
from ptest import *          # noqa: F401,F403
from ptest import check, summary, no64, wav_tone, start_http_server, SERVED

BUILD = os.path.dirname(os.path.abspath(KERNEL64 or "build/x"))
ALTEST = os.path.join(BUILD, "user64", "altest.elf")

# What altest prints, in order, when OpenAL does what the specification
# and the backend say
WANT = [
    "altest: a device of another name: refused, ALC_INVALID_VALUE",
    "altest: device ThreadOS Sound",
    "altest: the default ThreadOS Sound",
    "altest: mixing at 48000 Hz",
    "altest: OpenAL Soft, version 1.1 ALSOFT 1.25.2",
    "altest: a source that is not there: AL_INVALID_NAME",
    "altest: a property sources have not: AL_INVALID_ENUM",
    "altest: half a sample of data: AL_INVALID_VALUE",
    "altest: the tone in a buffer: AL_NO_ERROR",
    "altest: deleting the buffer a source holds: AL_INVALID_OPERATION",
    "altest: played to the end, the offset moved while it played",
    "altest: errors left: AL_NO_ERROR",
    "altest: closed: yes",
]


def main():
    print("--- OpenAL Soft ---")
    reason = no64()
    if reason:
        print("SKIPPED: " + reason)
        return summary()
    if not os.path.exists(ALTEST):
        print("SKIPPED: no altest - make openal")
        return summary()

    work = tempfile.mkdtemp()
    SERVED["/altest"] = open(ALTEST, "rb").read()
    port, stop = start_http_server()
    try:
        disk = os.path.join(work, "disk.img")
        with open(disk, "wb") as fh:
            fh.truncate(64 * 1024 * 1024)
        wav = os.path.join(work, "out.wav")
        q = Qemu(KERNEL, INITRD, disk, serial=os.path.join(work, "s.log"),
                 cpus=2, append="nodesktop", audio=wav,
                 qemu="qemu-system-x86_64")
        try:
            q.wait_serial("The 64-bit system is ready", timeout=90)
            q.wait_serial("[net] DHCP", timeout=60)
            out = q.command(f"run httpget 10.0.2.2 {port} /altest altest",
                            "[httpget] done", timeout=180, line=True)
            check("altest reaches ThreadOS's disk",
                  "[httpget] done, exit code 0" in out)
            before = os.path.getsize(wav) - 44 if os.path.exists(wav) else 0
            out = q.command("run altest", "[altest] done, exit code",
                            timeout=120, line=True).replace("\r", "")
            tone = wav_tone(wav, max(before, 0))
        finally:
            q.close()
    finally:
        stop()

    got = [l.strip() for l in out.split("\n")
           if l.strip().startswith("altest: ")]
    for want in WANT:
        check(want[len("altest: "):], want in got)
    check(f"... in that order, and nothing else ({len(got)} lines)",
          got == WANT)
    check("altest ended with code 0", "[altest] done, exit code 0" in out)
    peak, ms, hz = tone if tone else (0, 0, 0)
    check(f"QEMU played the tone: {hz:.1f} Hz for {ms:.0f} ms, peak {peak}",
          tone is not None and abs(hz - 1000) <= 20 and
          1800 <= ms <= 2300 and peak >= 2000)
    return summary()


sys.exit(main())
