#!/usr/bin/env python3
"""ThreadOS test: the libraries Luanti brings with it.

zstd 1.6.0, libzip 1.12.1, libogg 1.3.6 and libvorbis 1.3.7, each built
from its release into BUILD/libs64 by make luanti. libc/tests/gamedeps.c
asks them on ThreadOS what Luanti asks of them, about files made here
and fetched over HTTP, and every answer is worked out here by other
means:

  zstd: frames put together here byte by byte from the format's
  definition (RFC 8878) - raw blocks, a run-length block, a frame
  whose size takes one byte and one whose size takes two, and a
  skippable frame between them - come out as the bytes they hold; a
  frame with its magic number wrong is refused; 300 KB of text and
  noise compressed at levels 1, 3 and 19 and as a stream fed 4 KB at a
  time, as Luanti feeds it, come back to the same bytes (zlib's CRC,
  here Python's), the higher level no larger; and a frame made there
  says its size in its header, and zstd(1), where the host has it,
  reads it back to the bytes it was made of

  libzip: a zip Python's zipfile wrote - stored and deflated files, a
  directory, a name outside ASCII - read entry by entry as Luanti's
  extractZipFile reads one, every name, size, method and CRC what
  zipfile says and every byte read what was written; half of it
  refused; and a zip made there - deflated, stored, a directory -
  taken apart by zipfile, every CRC checked, every byte what it should
  be

  libogg and vorbisfile: two of Minetest Game's sounds decoded to the
  16-bit samples Luanti gives OpenAL: the channels and the rate their
  identification headers say, as many samples as their last page's
  granule position counts (both read here from the Ogg pages), not
  silence; where the host has FFmpeg, whose Vorbis decoder is its own,
  the loudness of every 4096 samples within a few per cent of its; and
  a file whose header is spoiled refused

Run on its own or through scripts/run_tests.py.
"""

import base64
import io
import os
import random
import re
import shutil
import struct
import subprocess
import sys
import tempfile
import zipfile
import zlib

sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
import ptest                 # noqa: E402
from ptest import *          # noqa: F401,F403,E402
from ptest import check, summary, no64, start_http_server  # noqa: E402

BUILD = os.path.dirname(os.path.abspath(KERNEL64 or "build/x"))
GAMEDEPS = os.path.join(BUILD, "user64", "gamedeps.elf")
SOUNDS = os.path.join(BUILD, "luanti-sdk", "usr", "share", "luanti", "games",
                      "minetest_game", "mods")
OGGS = {"a.ogg": os.path.join(SOUNDS, "tnt", "sounds", "tnt_explode.ogg"),
        "b.ogg": os.path.join(SOUNDS, "env_sounds", "sounds",
                              "env_sounds_lava.1.ogg")}

ZSTD_MAGIC = struct.pack("<I", 0xFD2FB528)


def zblock(kind, payload, size, last):
    """A block header (RFC 8878, 3.1.1.2): last-block bit, type, size"""
    return struct.pack("<I", size << 3 | kind << 1 | last)[:3] + payload


def zstd_frames():
    """Two frames and a skippable one between them -> (bytes, content)"""
    raw1 = b"Hello from the host, in a raw block. "
    raw2 = b" The end of the first frame."
    size = len(raw1) + 1000 + len(raw2)
    # Single segment, a two-byte content size (which counts from 256)
    first = (ZSTD_MAGIC + bytes([0x60]) + struct.pack("<H", size - 256) +
             zblock(0, raw1, len(raw1), 0) +
             zblock(1, b"z", 1000, 0) +
             zblock(0, raw2, len(raw2), 1))
    skip = struct.pack("<II", 0x184D2A53, 7) + b"skipped"
    raw3 = b"A second frame, its size in one byte."
    second = (ZSTD_MAGIC + bytes([0x20, len(raw3)]) +
              zblock(0, raw3, len(raw3), 1))
    return first + skip + second, raw1 + b"z" * 1000 + raw2 + raw3


def zdata():
    """300 KB: lines of text, and noise among them"""
    rng = random.Random(13)
    out = bytearray()
    i = 0
    while len(out) < 300000:
        if i % 7 == 6:
            out += bytes(rng.getrandbits(8) for _ in range(600))
        else:
            out += b"block %d of the map, %d nodes of stone and %d of air\n" \
                % (i, rng.randrange(4096), rng.randrange(4096))
        i += 1
    return bytes(out[:300000])


def in_zip():
    """A zip from zipfile -> (bytes, [(name, data, method)])"""
    rng = random.Random(7)
    data = b"".join(b"%d %s\n" % (i, bytes(rng.choice(b"abcdefgh")
                                           for _ in range(20)))
                    for i in range(4000))
    entries = [("hello.txt", b"Hello from Python's zipfile\n",
                zipfile.ZIP_STORED),
               ("dir/", b"", zipfile.ZIP_STORED),
               ("dir/data.bin", data, zipfile.ZIP_DEFLATED),
               ("snow\u2603.txt", "a snowman: \u2603\n".encode(),
                zipfile.ZIP_DEFLATED)]
    buf = io.BytesIO()
    with zipfile.ZipFile(buf, "w") as z:
        for name, body, method in entries:
            info = zipfile.ZipInfo(name, date_time=(2026, 12, 24, 12, 0, 0))
            info.compress_type = method
            if name.endswith("/"):
                info.external_attr = 0o40755 << 16 | 0x10
            z.writestr(info, body)
    return buf.getvalue(), entries


def readme():
    """The text gamedeps puts in out.zip, made the same way"""
    text = b""
    i = 0
    while len(text) + 40 < 3000:
        text += b"line %d of the readme, written here\n" % i
        i += 1
    return text


def ogg_facts(data):
    """(channels, rate, samples) from the Ogg pages: the identification
    header in the first page, the granule position of the last"""
    if data[:4] != b"OggS":
        return None
    nseg = data[26]
    packet = data[27 + nseg:27 + nseg + sum(data[27:27 + nseg])]
    if packet[:7] != b"\x01vorbis":
        return None
    channels = packet[11]
    rate = struct.unpack("<I", packet[12:16])[0]
    last = data.rfind(b"OggS")
    granule = struct.unpack("<q", data[last + 6:last + 14])[0]
    return channels, rate, granule


def loudness(pcm, channels):
    """The mean |sample| of each 4096 frames, as gamedeps works it out"""
    n = len(pcm) // 2
    samples = struct.unpack("<%dh" % n, pcm[:n * 2])
    block = 4096 * channels
    return [sum(abs(s) for s in samples[i:i + block]) // block
            for i in range(0, n - block + 1, block)]


def ffmpeg_pcm(path):
    if not shutil.which("ffmpeg"):
        return None
    r = subprocess.run(["ffmpeg", "-v", "error", "-i", path, "-f", "s16le",
                        "-acodec", "pcm_s16le", "-"], capture_output=True)
    return r.stdout if r.returncode == 0 else None


def said(out, prefix):
    m = re.search(r"^gamedeps: %s(.*)$" % re.escape(prefix), out, re.M)
    return m.group(1).strip() if m else None


def judge_zstd(out, frames_content, data):
    got = said(out, "zstd frames:")
    want = "%d said, %d bytes, crc %08x" % (len(frames_content),
                                            len(frames_content),
                                            zlib.crc32(frames_content))
    check("zstd: frames made here from RFC 8878 - raw, RLE, a skippable "
          "one - come out as their bytes (%s)" % got, got == want)
    got = said(out, "zstd broken:")
    check("zstd: a frame with its magic number wrong is refused (%s)" % got,
          got == "Unknown frame descriptor")
    sizes = {}
    for level in (1, 3, 19):
        got = said(out, "zstd level %d:" % level)
        m = re.match(r"(\d+) to (\d+), back (\d+) crc ([0-9a-f]{8})$",
                     got or "")
        ok = (m is not None and int(m.group(1)) == len(data) and
              int(m.group(3)) == len(data) and
              int(m.group(4), 16) == zlib.crc32(data) and
              int(m.group(2)) < len(data) * 3 // 4)
        if m:
            sizes[level] = int(m.group(2))
        check("zstd level %d: 300 KB smaller, and back to the same bytes "
              "(%s)" % (level, got), ok)
    check("zstd: level 19 no larger than level 1 (%s)" % sizes,
          len(sizes) == 3 and sizes[19] <= sizes[1])
    got = said(out, "zstd stream:")
    m = re.match(r"(\d+) to (\d+), back (\d+) crc ([0-9a-f]{8})$", got or "")
    check("zstd: as a stream, 4 KB at a time in, 1000 bytes at a time "
          "out - the same bytes (%s)" % got,
          m is not None and int(m.group(3)) == len(data) and
          int(m.group(4), 16) == zlib.crc32(data) and
          int(m.group(2)) < len(data) * 3 // 4)
    frame = base64.b64decode(said(out, "zstd frame ") or "")
    fcs = None
    if frame[:4] == ZSTD_MAGIC:
        fhd = frame[4]
        fcs_size = [1 if fhd & 0x20 else 0, 2, 4, 8][fhd >> 6]
        at = 5 + (0 if fhd & 0x20 else 1) + [0, 1, 2, 4][fhd & 3]
        fcs = int.from_bytes(frame[at:at + fcs_size], "little") + \
            (256 if fcs_size == 2 else 0)
    check("zstd: a frame made there is zstd's, and its header says the "
          "2000 bytes it holds (%s)" % fcs, fcs == 2000)
    tool = shutil.which("zstd")
    if tool:
        r = subprocess.run([tool, "-d", "-c"], input=frame,
                           capture_output=True)
        check("... and zstd(1) here reads it back to them",
              r.returncode == 0 and r.stdout == data[:2000])
    else:
        print("      (no zstd(1) on this host to read it back with)")


def judge_zip(out, entries, made):
    got = said(out, "zip in.zip:")
    check("libzip: zipfile's zip opened, %d entries (%s)" %
          (len(entries), got), got == "%d entries" % len(entries))
    with zipfile.ZipFile(io.BytesIO(made)) as z:
        infos = z.infolist()
    for i, (name, body, method) in enumerate(entries):
        got = said(out, "zip entry %d " % i)
        info = infos[i]
        # the serial port's bytes are read as Latin-1: the UTF-8 name
        # comes as its bytes
        want = ("name %s size %d method %d crc %08x read %d crc %08x" %
                (name.encode().decode("latin1"), len(body), method,
                 info.CRC, len(body), zlib.crc32(body)))
        check("libzip: %s - its size, method and CRC as zipfile wrote "
              "them, and every byte read (%s)" % (name, got), got == want)
    got = said(out, "zip cut.zip:")
    check("libzip: half of the zip refused (%s)" % got,
          got is not None and got.startswith("refused, "))
    data = base64.b64decode(said(out, "zip out.zip ") or "")
    try:
        with zipfile.ZipFile(io.BytesIO(data)) as z:
            bad = z.testzip()
            names = [(i.filename, i.compress_type) for i in z.infolist()]
            texts = {n: z.read(n) for n, _ in names if not n.endswith("/")}
    except (zipfile.BadZipFile, KeyError, ValueError) as e:
        bad, names, texts = str(e), [], {}
    check("libzip: the zip made there is one zipfile reads, every CRC "
          "right (%s)" % bad, data != b"" and bad is None)
    check("... a deflated file, a stored one and a directory (%s)" % names,
          names == [("readme.txt", zipfile.ZIP_DEFLATED),
                    ("sub/raw.bin", zipfile.ZIP_STORED),
                    ("empty/", zipfile.ZIP_STORED)])
    check("... and the bytes in them those written",
          texts.get("readme.txt") == readme() and
          texts.get("sub/raw.bin") == bytes(range(256)))


def judge_ogg(out, files):
    for name, data in files.items():
        facts = ogg_facts(data)
        got = said(out, "ogg %s:" % name)
        m = re.match(r"channels (\d+) rate (\d+) frames (-?\d+) read (\d+) "
                     r"peak (\d+) crc", got or "")
        check("vorbisfile: %s - %s channel(s) at %s Hz, %s samples, as its "
              "Ogg pages say, all read, not silence (%s)" %
              ((name,) + (facts or (None,) * 3) + (got,)),
              m is not None and facts is not None and
              (int(m.group(1)), int(m.group(2)), int(m.group(3))) == facts and
              int(m.group(4)) == facts[2] and int(m.group(5)) > 1000)
        pcm = None
        with tempfile.NamedTemporaryFile(suffix=".ogg") as f:
            f.write(data)
            f.flush()
            pcm = ffmpeg_pcm(f.name)
        if pcm is None:
            print("      (no FFmpeg on this host to compare %s with)" % name)
            continue
        ours = [int(v) for v in
                (said(out, "ogg %s loudness" % name) or "").split()]
        theirs = loudness(pcm, facts[0] if facts else 1)
        worst = max((abs(a - b) - max(4, b * 3 // 100)
                     for a, b in zip(ours, theirs)), default=None)
        check("... the loudness of each of its %d blocks of 4096 samples "
              "within 3%% of FFmpeg's decoder's (worst over by %s)" %
              (len(theirs), worst),
              len(ours) == len(theirs) and len(ours) >= 4 and
              worst is not None and worst <= 0)
    got = said(out, "ogg broken.ogg:")
    # OV_ENOTVORBIS: the first packet is not Vorbis's
    check("vorbisfile: a file whose identification header is spoiled is "
          "refused, OV_ENOTVORBIS (%s)" % got, got == "refused, -132")


def main():
    print("--- the libraries Luanti brings: zstd, libzip, Ogg Vorbis ---")
    reason = no64()
    if reason:
        print("SKIPPED: " + reason)
        return summary()
    if not os.path.exists(GAMEDEPS) or not all(os.path.exists(p)
                                               for p in OGGS.values()):
        print("SKIPPED: no gamedeps or Minetest Game's sounds - make luanti")
        return summary()

    frames, frames_content = zstd_frames()
    data = zdata()
    made, entries = in_zip()
    oggs = {name: open(path, "rb").read() for name, path in OGGS.items()}
    broken_ogg = oggs["a.ogg"].replace(b"\x01vorbis", b"\x01vorbiZ", 1)
    files = {"gamedeps": open(GAMEDEPS, "rb").read(),
             "zframes.zst": frames,
             "broken.zst": b"\x29" + frames[1:],
             "zdata.bin": data,
             "in.zip": made,
             "cut.zip": made[:len(made) // 2],
             "broken.ogg": broken_ogg}
    files.update(oggs)
    for name, body in files.items():
        ptest.SERVED["/" + name] = body

    work = tempfile.mkdtemp()
    disk = os.path.join(work, "disk.img")
    with open(disk, "wb") as fh:
        fh.truncate(32 * 1024 * 1024)
    port, stop_http = start_http_server()
    try:
        q = Qemu(KERNEL, INITRD, disk, append=TEXT_MODE,
                 serial=os.path.join(work, "s.log"), ram_mib=512)
        try:
            q.wait_serial("thread64>", timeout=90)
            q.wait_serial("DHCP: granted", timeout=60)
            fetched = 0
            for name in files:
                out = q.command("run httpget 10.0.2.2 %d /%s %s"
                                % (port, name, name), "exit code", timeout=90,
                                line=True)
                fetched += "exit code 0" in out
            check("gamedeps and its files reach the disk (%d of %d)"
                  % (fetched, len(files)), fetched == len(files))
            start = len(q.serial())
            q.command("run gamedeps", "[gamedeps] done, exit code",
                      timeout=600, line=True)
            out = q.serial()[start:].replace("\r", "")
            v = said(out, "zstd ")
            check("zstd 1.6.0, libzip 1.12.1 and libvorbis 1.3.7 (%s)" % v,
                  v == "1.6.0, libzip 1.12.1, Xiph.Org libVorbis 1.3.7")
            judge_zstd(out, frames_content, data)
            judge_zip(out, entries, made)
            judge_ogg(out, oggs)
            check("gamedeps got to its end, with code 0",
                  "gamedeps: done" in out and
                  "[gamedeps] done, exit code 0" in out)
        finally:
            q.close()
    finally:
        stop_http()
        shutil.rmtree(work, ignore_errors=True)
    return summary()


if __name__ == "__main__":
    sys.exit(main())
