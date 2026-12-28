"""The shared part of the ThreadOS smoke test.

Everything needed to start the machine and check something on it: the
Qemu class, the HTTP and DNS servers for the network tests, certificate
generation and the check function itself.

The checks themselves live in scripts/tests/ - every group in its own
file, because every one needs its own machine, and those start in
parallel.
"""

import atexit
import base64
import http.server
import json
import os
import re
import shutil
import socket
import socketserver
import struct
import subprocess
import threading
import zlib
import sys
import tempfile
import time

# The kernel and its initrd. There used to be a 32-bit kernel beside
# this one, and tests written for it still say KERNEL and INITRD: they
# name the same images now, and Qemu boots them through GRUB (see
# Qemu.__init__), the way the 32-bit kernel was booted with -kernel.
KERNEL64 = sys.argv[1] if len(sys.argv) > 1 else "build/threados64.bin"
INITRD64 = sys.argv[2] if len(sys.argv) > 2 else "build/initrd64.img"
KERNEL, INITRD = KERNEL64, INITRD64
VGA_ADDR = 0xB8000
VGA_BYTES = 80 * 25 * 2
VIDEO_W = 320
VIDEO_H = 200

# The geometry of the desktop menu (kernel/desktop.c): the entries grow
# upwards from the taskbar, so every new program shifts the previous
# ones. We keep it in one place, so that adding an application does not
# break the click tests.
# The system starts straight into the desktop; the console tests force
# text mode with a kernel command line.
TEXT_MODE = "nodesktop"

# The disk image under TFS4 (the kernel formats an empty disk on the
# first start)
DISK_SIZE = 16 * 1024 * 1024

# The guest's clock: fixed, but later than the issue date of the
# certificates generated during the test
RTC_BASE = "2030-06-13T12:34:56"
RTC_DATE = "2030-06-13"

# The desktop's screen when a test does not ask for another: GRUB's own
# mode, which it hands the kernel with 'gfxpayload=keep' (boot_disc).
# It used to be the 32-bit kernel's 640x480; every default below that
# places something on the screen is for this size, and a test that
# boots another one passes its w and h.
SCREEN_W, SCREEN_H = 800, 600

def _menu_items():
    """The launch menu's entries, straight out of kernel/desktop.c"""
    full = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..",
                        "kernel", "desktop.c")
    with open(full) as fh:
        m = re.search(r"menu_items\[\] = \{([^}]*)\}", fh.read())
    # WEB_APP is the browser (kernel/desktop.c), named gweb here as the
    # tests name its tile
    return [name or "gweb" for name in
            re.findall(r'"([^"]+)"|\bWEB_APP\b', m.group(1))]


MENU_ITEMS = _menu_items()
MENU_X0 = 6                 # the menu opened from the bar hangs here


def menu_per_col(room):
    """How many programs stand in one column of the menu: all of them
    while the menu fits in 'room' (from the bar, or the screen's top, to
    the dock or the taskbar), half of them, rounded up, when it would not
    and they take two columns (menu_cols() in kernel/desktop.c)"""
    n = len(MENU_ITEMS)
    one = 2 * MENU_PAD + n * MENU_ROW + MENU_SEP + len(SESSION_ITEMS) * SESS_ROW
    return n if one <= room else (n + 1) // 2


def menu_height(room):
    return (2 * MENU_PAD + menu_per_col(room) * MENU_ROW + MENU_SEP +
            len(SESSION_ITEMS) * SESS_ROW)


def _bar_room(want=None, h=None):
    return work_bottom(want=want, h=SCREEN_H if h is None else h) - BAR_H


def menu_top(want=None, h=None):
    """Where the menu opened from the bar really hangs: at MENU_Y when it
    fits there, and higher - never above the bar - when it would reach
    into the dock (menu_at() in kernel/desktop.c). The thirteen programs
    and the system's five do not fit under MENU_Y on a 640x480 screen."""
    hgt = menu_height(_bar_room(want, h))
    bottom = work_bottom(want=want, h=SCREEN_H if h is None else h)
    return max(BAR_H, min(MENU_Y, bottom - hgt))


def menu_x(name, room=None):
    """How far right of the menu's left edge the entry's column starts:
    0, or MENU_W for the second column"""
    per = menu_per_col(_bar_room() if room is None else room)
    return (MENU_ITEMS.index(name) // per) * MENU_W


def menu_y(name, top=None, room=None):
    """The middle of the menu entry with the given name, in the menu
    opened from the mark on the bar - or one standing at 'top'."""
    per = menu_per_col(_bar_room() if room is None else room)
    idx = MENU_ITEMS.index(name) % per
    t = menu_top() if top is None else top
    return t + MENU_PAD + idx * MENU_ROW + MENU_ROW // 2


def _session_items():
    """The menu's system part, under the line: what is done to the
    session and the machine (kernel/desktop.c)"""
    full = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..",
                        "kernel", "desktop.c")
    with open(full) as fh:
        m = re.search(r"session_items\[SESS_N\] = \{([^}]*)\}", fh.read())
    return re.findall(r'"([^"]+)"', m.group(1))


SESSION_ITEMS = _session_items()


def session_y(name, top=None, room=None):
    """The middle of one of the system entries, below the programs and
    the line between them"""
    idx = SESSION_ITEMS.index(name)
    t = menu_top() if top is None else top
    per = menu_per_col(_bar_room() if room is None else room)
    return (t + MENU_PAD + per * MENU_ROW + MENU_SEP +
            idx * SESS_ROW + SESS_ROW // 2)


PAGE = b"<html>ThreadOS TCP works</html>\n"

# Files a test wants the guest to be able to download: path -> bytes.
# Filled in BEFORE start_http_server() is called - the handler reads
# this dictionary on every request, so a test that has something of its
# own to hand over (a ciphertext prepared on the host, say) does not
# have to add a branch to the server.
SERVED = {}
# What came in POSTs, (path, body) - a form's fields, as the browser sent them
POSTED = []
# Paths answered by a function: fn(handler, body) -> (status, [(header,
# value)], body) - for what a fixed answer cannot do, like cookies. A
# body that is a list goes out a piece at a time, a second apart, with
# no length given: a slow page
ROUTES = {}
# Every request start_http_server() answered: (start, end, request line,
# connection) with time.monotonic() times - which came, in what order,
# over how many connections and how many at once
REQUESTS = []
# A page with a link and enough text that it has to be scrolled
LINK_PAGE = (b"<html><body><h1>The first page</h1>"
             + b"<p>A line filling page number one.</p>" * 40
             + b'<p>Go on to <a href="/second">the second page</a>.</p>'
             + b"</body></html>\n")
LINK_PAGE2 = (b"<html><body><h1>The second page</h1>"
              b"<p>The link worked.</p></body></html>\n")
# Past what a TFS4 inode's direct blocks and its indirect block reach
# with 4 KiB blocks (12 + 1024 blocks, 4 MiB and 48 KiB) - it reaches
# into the doubly indirect block
HUGE_LINES = 64000
HUGE_PAGE = (b"<p>ThreadOS TFS4: an indirect block, then a doubly indirect "
             b"one.</p>\n") * HUGE_LINES
# A page well past what the direct blocks hold (48 KiB) - it checks
# block allocation, the indirect block and TCP throughput
BIG_PAGE = b"<p>ThreadOS TFS4: block after block.</p>\n" * 3000


def make_gpt_disk(path, mib=800, esp_mib=100, third_type=None,
                  third_name=None):
    """A disk image with a GPT partition table on it: an EFI system
    partition, a Windows one and a Linux one - or, with third_type (the
    sixteen raw bytes of a type GUID), a third partition of that type,
    and with third_name, of that name (the one the installer gives its
    own: "ThreadOS").

    This is what a laptop's disk looks like, and the reason the test
    needs one is not the table itself - it is what must NOT happen to
    it. A system that formats whatever disk it does not recognise
    destroys exactly this, and the assertion that it did not is worth
    nothing without a real table to destroy."""
    import binascii
    import uuid
    sec = 512
    total = mib * 2048

    def guid(s):
        return uuid.UUID(s).bytes_le

    esp = esp_mib * 2048
    parts = [
        ("C12A7328-F81F-11D2-BA4B-00A0C93EC93B", 2048, 2048 + esp - 1,
         "EFI system partition"),
        ("EBD0A0A2-B9E5-4433-87C0-68B6B72699C7", 2048 + esp,
         2048 + esp + 409600 - 1, "Windows"),
        ("0FC63DAF-8483-4772-8E79-3D69D8477DE4", 2048 + esp + 409600,
         total - 34, third_name or "linux-root"),
    ]
    ent = bytearray(128 * 128)
    for i, (t, a, b, name) in enumerate(parts):
        e = bytearray(128)
        e[0:16] = (third_type if i == 2 and third_type is not None
                   else guid(t))
        e[16:32] = guid("11111111-2222-3333-4444-%012d" % i)
        e[32:40] = struct.pack("<Q", a)
        e[40:48] = struct.pack("<Q", b)
        nm = name.encode("utf-16-le")[:72]
        e[56:56 + len(nm)] = nm
        ent[i * 128:(i + 1) * 128] = e

    hdr = bytearray(92)
    hdr[0:8] = b"EFI PART"
    hdr[8:12] = struct.pack("<I", 0x00010000)
    hdr[12:16] = struct.pack("<I", 92)
    hdr[24:32] = struct.pack("<Q", 1)
    hdr[32:40] = struct.pack("<Q", total - 1)
    hdr[40:48] = struct.pack("<Q", 34)
    hdr[48:56] = struct.pack("<Q", total - 34)
    hdr[56:72] = guid("aaaaaaaa-bbbb-cccc-dddd-eeeeeeeeeeee")
    hdr[72:80] = struct.pack("<Q", 2)
    hdr[80:84] = struct.pack("<I", 128)
    hdr[84:88] = struct.pack("<I", 128)
    hdr[88:92] = struct.pack("<I", binascii.crc32(bytes(ent)) & 0xFFFFFFFF)
    hdr[16:20] = struct.pack("<I", binascii.crc32(bytes(hdr)) & 0xFFFFFFFF)

    # The protective MBR: one entry of type 0xEE covering everything, so
    # that a program which knows only the old format sees a full disk
    mbr = bytearray(sec)
    mbr[446 + 4] = 0xEE
    mbr[446 + 8:446 + 12] = struct.pack("<I", 1)
    mbr[446 + 12:446 + 16] = struct.pack("<I", min(total - 1, 0xFFFFFFFF))
    mbr[510] = 0x55
    mbr[511] = 0xAA

    # The copy at the end of the disk, which the format requires and a
    # real machine's disk has: the entries again, and behind them a
    # header pointing the other way. A test image without one is not
    # the shape of the thing being imitated.
    back = bytearray(92)
    back[0:8] = b"EFI PART"
    back[8:12] = struct.pack("<I", 0x00010000)
    back[12:16] = struct.pack("<I", 92)
    back[24:32] = struct.pack("<Q", total - 1)
    back[32:40] = struct.pack("<Q", 1)
    back[40:48] = struct.pack("<Q", 34)
    back[48:56] = struct.pack("<Q", total - 34)
    back[56:72] = guid("aaaaaaaa-bbbb-cccc-dddd-eeeeeeeeeeee")
    back[72:80] = struct.pack("<Q", total - 33)
    back[80:84] = struct.pack("<I", 128)
    back[84:88] = struct.pack("<I", 128)
    back[88:92] = struct.pack("<I", binascii.crc32(bytes(ent)) & 0xFFFFFFFF)
    back[16:20] = struct.pack("<I", binascii.crc32(bytes(back)) & 0xFFFFFFFF)

    head = bytearray(sec * 2048)
    head[0:sec] = mbr
    head[sec:sec + 92] = hdr
    head[2 * sec:2 * sec + len(ent)] = ent
    with open(path, "wb") as f:
        f.write(bytes(head))
        f.truncate(total * sec)
    with open(path, "r+b") as f:
        f.seek((total - 33) * sec)
        f.write(bytes(ent))
        f.seek((total - 1) * sec)
        f.write(bytes(back))

    # Something recognisable inside the first two partitions. A test
    # that formats the third one and then says "the table survived" has
    # proved less than it sounds: the table is 34 sectors and the
    # neighbours are hundreds of megabytes. These say whether the
    # neighbours survived too.
    with open(path, "r+b") as f:
        for i, (_, start, _, _) in enumerate(parts[:2]):
            f.seek(start * sec)
            f.write(NEIGHBOUR_MARK % i)


NEIGHBOUR_MARK = b"SOMEBODY-ELSES-DATA-%d-DO-NOT-TOUCH" + b"\0" * 8


# --- FAT, made and read back by somebody else ------------------------
#
# The EFI partition is FAT, and FAT is the one filesystem in this
# project that is not ours. So the images the tests read are made by
# mtools, and what the system writes into them is read back by mtools
# too - an independent implementation on the other side of every
# assertion. A driver that agrees only with itself has proved nothing.

MTOOLS_ENV = dict(os.environ, MTOOLS_SKIP_CHECK="1")


def mtools_ok():
    return shutil.which("mformat") is not None


_LOADER_DIR = None


def uefi_loader():
    """The UEFI loader of the build under test: the BOOTX64.EFI next to
    its kernel, not build/ in the repository, which may be another build
    altogether. A build made without one gets one built here, into a
    directory of its own - never into build/, whose images other groups
    may be booting at that moment. None when there is nothing to build
    it with; with the tools there, a loader that does not compile is a
    failed check, not a machine to skip."""
    global _LOADER_DIR
    near = os.path.join(os.path.dirname(os.path.abspath(KERNEL64)),
                        "BOOTX64.EFI")
    if os.path.exists(near):
        return near
    if not (shutil.which("clang") and shutil.which("lld-link")):
        return None
    if _LOADER_DIR is None:
        _LOADER_DIR = tempfile.mkdtemp()
        atexit.register(shutil.rmtree, _LOADER_DIR, True)
        root = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
        made = subprocess.run(["make", "BUILD=" + _LOADER_DIR, "efi"],
                              cwd=root, stdout=subprocess.PIPE,
                              stderr=subprocess.STDOUT, text=True,
                              errors="replace")
        path = os.path.join(_LOADER_DIR, "BOOTX64.EFI")
        check("the UEFI loader builds", os.path.exists(path))
        if not os.path.exists(path):
            print("      " + "\n      ".join(
                made.stdout.strip().splitlines()[-15:]))
    path = os.path.join(_LOADER_DIR, "BOOTX64.EFI")
    return path if os.path.exists(path) else None


def _mt(args, quiet=True):
    return subprocess.run(
        args, env=MTOOLS_ENV,
        stdout=subprocess.DEVNULL if quiet else subprocess.PIPE,
        stderr=subprocess.DEVNULL)


def _at(path, offset_sectors):
    return f"{path}@@{offset_sectors * 512}"


def fat_format(path, offset_sectors, sectors, fat32=True, label="ESPTEST"):
    """Puts a FAT filesystem into an image at an offset. Whether it
    comes out as FAT12, FAT16 or FAT32 follows from the size, which is
    the only thing that decides it - so the test asks the bytes
    afterwards rather than assuming."""
    args = ["mformat", "-i", _at(path, offset_sectors),
            "-T", str(sectors), "-v", label]
    if fat32:
        args.insert(1, "-F")
    return _mt(args + ["::"]).returncode == 0


def fat_mkdirs(path, offset_sectors, dirs):
    for d in dirs:
        if _mt(["mmd", "-i", _at(path, offset_sectors), "::" + d]).returncode:
            return False
    return True


def fat_put(path, offset_sectors, data, dest):
    """Puts bytes into the image under the given name."""
    tmp = tempfile.mktemp()
    with open(tmp, "wb") as fh:
        fh.write(data)
    try:
        return _mt(["mcopy", "-i", _at(path, offset_sectors), tmp,
                    "::" + dest]).returncode == 0
    finally:
        os.unlink(tmp)


def fat_get(path, offset_sectors, name):
    """The contents of a file, read out of the image by mtools.
    None when it is not there."""
    r = subprocess.run(["mtype", "-i", _at(path, offset_sectors), "::" + name],
                       env=MTOOLS_ENV, stdout=subprocess.PIPE,
                       stderr=subprocess.DEVNULL)
    return r.stdout if r.returncode == 0 else None


def fat_dir(path, offset_sectors, where="::"):
    """What mtools sees in the image - the whole tree, long names and
    all."""
    r = subprocess.run(["mdir", "-i", _at(path, offset_sectors), "-/", where],
                       env=MTOOLS_ENV, stdout=subprocess.PIPE,
                       stderr=subprocess.DEVNULL)
    return r.stdout.decode(errors="replace") if r.returncode == 0 else ""


def fat_minfo(path, offset_sectors):
    """What mtools says about the volume - somebody else's reading of
    the same boot sector, used where our own would be no evidence."""
    r = subprocess.run(["minfo", "-i", _at(path, offset_sectors)],
                       env=MTOOLS_ENV, stdout=subprocess.PIPE,
                       stderr=subprocess.DEVNULL)
    return r.stdout.decode(errors="replace") if r.returncode == 0 else ""


def fat_kind(path, offset_sectors):
    """Which of the three it is, counted from the boot sector the same
    way the driver counts it: from the number of clusters, not from the
    string somebody wrote into the sector - with the one exception the
    driver also makes, for a volume that was formatted as FAT32 while
    being too small to need it (its sixteen-bit 'sectors per FAT' is
    zero, and that leaves no doubt)."""
    with open(path, "rb") as fh:
        fh.seek(offset_sectors * 512)
        bs = fh.read(512)
    if len(bs) < 512 or bs[510] != 0x55 or bs[511] != 0xAA:
        return None
    spc = bs[13]
    reserved = struct.unpack_from("<H", bs, 14)[0]
    nfats = bs[16]
    root_entries = struct.unpack_from("<H", bs, 17)[0]
    total = struct.unpack_from("<H", bs, 19)[0] or \
        struct.unpack_from("<I", bs, 32)[0]
    fat_secs = struct.unpack_from("<H", bs, 22)[0] or \
        struct.unpack_from("<I", bs, 36)[0]
    if not spc or not total or not fat_secs:
        return None
    root_secs = (root_entries * 32 + 511) // 512
    clusters = (total - (reserved + nfats * fat_secs + root_secs)) // spc
    if not struct.unpack_from("<H", bs, 22)[0] and not root_entries:
        return "FAT32"
    return "FAT12" if clusters < 4085 else \
           "FAT16" if clusters < 65525 else "FAT32"


def wav_tone(path, since=0):
    """What is in the sound QEMU wrote, from byte 'since' on.

    QEMU only fills in the sizes in the header when it closes the file,
    and a test kills the machine rather than waiting for it - so the
    header is read for the format and the rest is taken as samples.

    Returns (peak, milliseconds, hertz) of the loud part, or None when
    there is no sound in it. The frequency is the median distance
    between upward zero crossings rather than their count over the
    whole span: one crossing missed at an edge shifts a count, and
    shifts nothing in a median."""
    with open(path, "rb") as fh:
        head = fh.read(44)
        if len(head) < 44 or head[:4] != b"RIFF":
            return None
        fh.seek(44 + since)
        body = fh.read()
    rate = struct.unpack_from("<I", head, 24)[0]
    ch = struct.unpack_from("<H", head, 22)[0]
    if not rate or not ch or len(body) < 4:
        return None
    n = len(body) // 2
    s = struct.unpack("<%dh" % n, body[:n * 2])
    left = s[0::ch]
    peak = max(abs(v) for v in left)
    if peak < 200:
        return None
    loud = [i for i, v in enumerate(left) if abs(v) > peak // 3]
    a, b = loud[0], loud[-1]
    seg = left[a:b + 1]
    cross = [i for i in range(1, len(seg)) if seg[i - 1] <= 0 < seg[i]]
    ms = (b - a + 1) * 1000.0 / rate
    if len(cross) < 3:
        return (peak, ms, 0.0)
    gaps = sorted(cross[i] - cross[i - 1] for i in range(1, len(cross)))
    return (peak, ms, rate / float(gaps[len(gaps) // 2]))


def gpt_read(path):
    """Reads a GPT the way a firmware would, and says whether it holds
    together: the protective MBR, both headers, both CRCs.

    Written out here rather than asked of the system, because a table
    the system wrote and the system reads back proves only that it is
    consistent with itself. A firmware checks the CRCs and quietly
    decides a table is damaged; a test that does not check them would
    pass on a disk no machine will boot.

    Returns (ok, [(type_guid_first4, first_lba, last_lba, name), ...],
    problem) - the list is empty when the table does not hold."""
    import binascii
    with open(path, "rb") as fh:
        data = fh.read(34 * 512)
        fh.seek(0, 2)
        total = fh.tell() // 512
        fh.seek((total - 33) * 512)
        tail = fh.read(33 * 512)

    if data[510] != 0x55 or data[511] != 0xAA:
        return False, [], "no MBR signature"
    if data[446 + 4] != 0xEE:
        return False, [], "the MBR is not protective (type %#x)" % data[446 + 4]

    def header(buf, where):
        if buf[:8] != b"EFI PART":
            return None, "no 'EFI PART' in %s" % where
        size = struct.unpack_from("<I", buf, 12)[0]
        if size < 92 or size > 512:
            return None, "an odd header size in %s" % where
        want = struct.unpack_from("<I", buf, 16)[0]
        got = binascii.crc32(buf[:16] + b"\0\0\0\0" + buf[20:size]) & 0xFFFFFFFF
        if want != got:
            return None, "a bad header checksum in %s" % where
        return struct.unpack_from("<QQQQ", buf, 24), None

    prim, why = header(data[512:1024], "the main header")
    if prim is None:
        return False, [], why
    back, why = header(tail[32 * 512:33 * 512], "the copy at the end")
    if back is None:
        return False, [], why
    if prim[0] != 1 or prim[1] != total - 1:
        return False, [], "the main header points somewhere else"
    if back[0] != total - 1 or back[1] != 1:
        return False, [], "the copy at the end points somewhere else"

    n = struct.unpack_from("<I", data, 512 + 80)[0]
    size = struct.unpack_from("<I", data, 512 + 84)[0]
    crc = struct.unpack_from("<I", data, 512 + 88)[0]
    ents = data[2 * 512:2 * 512 + n * size]
    if (binascii.crc32(ents) & 0xFFFFFFFF) != crc:
        return False, [], "a bad checksum of the entry table"
    if ents != tail[:n * size]:
        return False, [], "the copy of the table at the end is different"

    out = []
    for i in range(n):
        e = ents[i * size:(i + 1) * size]
        if e[:16] == b"\0" * 16:
            continue
        first, last = struct.unpack_from("<QQ", e, 32)
        name = e[56:128].decode("utf-16-le").split("\0")[0]
        out.append((e[:4], first, last, name))
    return True, out, ""


GUID_ESP4 = bytes([0x28, 0x73, 0x2A, 0xC1])       # C12A7328-...
GUID_TFS4 = b"THRE"                                # ours, and it says so


def make_mbr_fat_disk(path, mib=64, fat32=False, label="SMALLFAT"):
    """A disk with the old table on it and one FAT partition - the
    shape of a memory stick, and the second of the two tables the
    system has to find its way around."""
    sec = 512
    total = mib * 2048
    start = 2048
    count = total - start
    mbr = bytearray(sec)
    mbr[446 + 4] = 0x0C if fat32 else 0x0E     # FAT32 LBA / FAT16 LBA
    mbr[446 + 8:446 + 12] = struct.pack("<I", start)
    mbr[446 + 12:446 + 16] = struct.pack("<I", count)
    mbr[510] = 0x55
    mbr[511] = 0xAA
    with open(path, "wb") as fh:
        fh.write(bytes(mbr))
        fh.truncate(total * sec)
    return fat_format(path, start, count, fat32=fat32, label=label), start


def neighbours_intact(path, mib=800, which=(0, 1)):
    """Are the marked partitions still carrying what was put in them?
    Read from the host, not asked of the system.

    'which' picks the ones to look at: a test that deliberately writes
    into one of them - putting a FAT filesystem on the EFI partition,
    say - has to leave that one out, or it will find its own doing and
    call it damage."""
    sec = 512
    starts = [2048, 2048 + 204800]
    with open(path, "rb") as f:
        for i, start in enumerate(starts):
            if i not in which:
                continue
            f.seek(start * sec)
            if f.read(len(NEIGHBOUR_MARK % i)) != NEIGHBOUR_MARK % i:
                return False
    return True


def gpt_intact(path):
    """Is the table still there? The signature of the protective MBR
    and the header that follows it."""
    with open(path, "rb") as f:
        d = f.read(1024)
    return (len(d) >= 1024 and d[510] == 0x55 and d[511] == 0xAA and
            d[512:520] == b"EFI PART")


def make_bmp(w=64, h=48):
    """A 24-bit BMP with four quarters: red, green, blue and white.
    Those four are in the screen's palette exactly, so a picture drawn
    from this file has to come out in exactly those colours - which is
    what tells a working decoder from a decoder that draws something."""
    stride = (w * 3 + 3) & ~3
    pixels = bytearray()
    for y in range(h):                      # BMP rows run bottom-up
        row = bytearray()
        for x in range(w):
            top = (h - 1 - y) < h // 2
            left = x < w // 2
            if top and left:
                bgr = (0, 0, 255)           # red, as BGR
            elif top:
                bgr = (0, 255, 0)           # green
            elif left:
                bgr = (255, 0, 0)           # blue
            else:
                bgr = (255, 255, 255)       # white
            row += bytes(bgr)
        row += b"\0" * (stride - len(row))
        pixels += row

    dib = bytes([40, 0, 0, 0]) + w.to_bytes(4, "little") \
        + h.to_bytes(4, "little") + (1).to_bytes(2, "little") \
        + (24).to_bytes(2, "little") + (0).to_bytes(4, "little") \
        + len(pixels).to_bytes(4, "little") + b"\0" * 16
    head = b"BM" + (14 + len(dib) + len(pixels)).to_bytes(4, "little") \
        + b"\0\0\0\0" + (14 + len(dib)).to_bytes(4, "little")
    return head + dib + bytes(pixels)


BMP_IMAGE = make_bmp()


def make_png(w=64, h=48):
    """The same four quarters as the BMP, as a PNG: truecolour, eight
    bits a channel, one filter byte per row and the whole thing in a
    zlib stream. Written by hand (zlib is in the standard library, an
    image library is not), so the test brings its own picture."""
    import struct

    def colour(x, y):
        top, left = y < h // 2, x < w // 2
        if top and left:
            return (255, 0, 0)
        if top:
            return (0, 255, 0)
        if left:
            return (0, 0, 255)
        return (255, 255, 255)

    def paeth(a, b, c):
        p = a + b - c
        pa, pb, pc = abs(p - a), abs(p - b), abs(p - c)
        return a if pa <= pb and pa <= pc else (b if pb <= pc else c)

    # A different filter on every row, going round all five. They are
    # where a decoder usually breaks, and a picture whose rows are all
    # unfiltered says nothing about the other four.
    rows = [[v for x in range(w) for v in colour(x, y)] for y in range(h)]
    raw = bytearray()
    for y in range(h):
        f = y % 5
        raw.append(f)
        line, above = rows[y], (rows[y - 1] if y else [0] * (w * 3))
        for i in range(w * 3):
            a = line[i - 3] if i >= 3 else 0
            b = above[i]
            c = above[i - 3] if i >= 3 else 0
            v = line[i]
            if f == 1:
                v -= a
            elif f == 2:
                v -= b
            elif f == 3:
                v -= (a + b) // 2
            elif f == 4:
                v -= paeth(a, b, c)
            raw.append(v & 0xFF)

    def chunk(tag, body):
        return (struct.pack(">I", len(body)) + tag + body
                + struct.pack(">I", zlib.crc32(tag + body) & 0xffffffff))

    ihdr = struct.pack(">IIBBBBB", w, h, 8, 2, 0, 0, 0)
    return (b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", ihdr)
            + chunk(b"IDAT", zlib.compress(bytes(raw), 9))
            + chunk(b"IEND", b""))


PNG_IMAGE = make_png()


# The same four quarters again, this time as a baseline JPEG.
#
# This one is not written here: a JPEG encoder is a second half of the
# work the decoder does, and a picture shaped by our own arithmetic
# would flatter it. These bytes came out of an outside encoder (Go's
# image/jpeg, quality 90, 4:2:0), so the test asks the decoder to read
# somebody else's file - which is the only kind that matters.
#
# 4:2:0 means the colour is stored at half resolution and put back by
# the decoder, so the quarters are read well inside their corners,
# away from the boundaries where a lossy format is allowed to smudge.
JPEG_IMAGE = base64.b64decode(
    "/9j/2wCEAAMCAgMCAgMDAwMEAwMEBQgFBQQEBQoHBwYIDAoMDAsKCwsNDhIQDQ4RDgsL"
    "EBYQERMUFRUVDA8XGBYUGBIUFRQBAwQEBQQFCQUFCRQNCw0UFBQUFBQUFBQUFBQUFBQU"
    "FBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFP/AABEIADAAQAMBIgACEQED"
    "EQH/xAGiAAABBQEBAQEBAQAAAAAAAAAAAQIDBAUGBwgJCgsQAAIBAwMCBAMFBQQEAAAB"
    "fQECAwAEEQUSITFBBhNRYQcicRQygZGhCCNCscEVUtHwJDNicoIJChYXGBkaJSYnKCkq"
    "NDU2Nzg5OkNERUZHSElKU1RVVldYWVpjZGVmZ2hpanN0dXZ3eHl6g4SFhoeIiYqSk5SV"
    "lpeYmZqio6Slpqeoqaqys7S1tre4ubrCw8TFxsfIycrS09TV1tfY2drh4uPk5ebn6Onq"
    "8fLz9PX29/j5+gEAAwEBAQEBAQEBAQAAAAAAAAECAwQFBgcICQoLEQACAQIEBAMEBwUE"
    "BAABAncAAQIDEQQFITEGEkFRB2FxEyIygQgUQpGhscEJIzNS8BVictEKFiQ04SXxFxgZ"
    "GiYnKCkqNTY3ODk6Q0RFRkdISUpTVFVWV1hZWmNkZWZnaGlqc3R1dnd4eXqCg4SFhoeI"
    "iYqSk5SVlpeYmZqio6Slpqeoqaqys7S1tre4ubrCw8TFxsfIycrS09TV1tfY2dri4+Tl"
    "5ufo6ery8/T19vf4+fr/2gAMAwEAAhEDEQA/APnSiiivww/1TCiiigD7Gooor8SP+Y8K"
    "KKKAPjmivAqK/wBUP+JZf+px/wCUP/ux/tV/xMN/1Kv/ACt/9yPfaK8Coo/4ll/6nH/l"
    "D/7sH/Ew3/Uq/wDK3/3I/UOiv0Yor+H/APiGf/UZ/wCU/wD7c/zj/wCIPf8AUf8A+Uv/"
    "ALofnPRX6MUUf8Qz/wCoz/yn/wDbh/xB7/qP/wDKX/3Q/mkooor/AHDP1cKKKKAP6W6K"
    "KK/ysPuAooooA//Z")

# A gradient, as a baseline JPEG - the picture that shows what a
# palette costs.
#
# The four quarters above are four flat fields, and a palette of two
# hundred and fifty six holds those perfectly well; a decoder could
# lose almost all its colours and still pass. This one has red rising
# left to right and green top to bottom, so it is three thousand
# distinct colours in three thousand pixels - and a screen speaking in
# indices cannot show more than a few dozen of them whatever it does.
#
# From the same outside encoder (Go's image/jpeg, quality 95).
JPEG_GRADIENT = base64.b64decode(
    "/9j/2wCEAAIBAQEBAQIBAQECAgICAgQDAgICAgUEBAMEBgUGBgYFBgYGBwkIBgcJBwYG"
    "CAsICQoKCgoKBggLDAsKDAkKCgoBAgICAgICBQMDBQoHBgcKCgoKCgoKCgoKCgoKCgoK"
    "CgoKCgoKCgoKCgoKCgoKCgoKCgoKCgoKCgoKCgoKCgoKCv/AABEIADAAQAMBIgACEQED"
    "EQH/xAGiAAABBQEBAQEBAQAAAAAAAAAAAQIDBAUGBwgJCgsQAAIBAwMCBAMFBQQEAAAB"
    "fQECAwAEEQUSITFBBhNRYQcicRQygZGhCCNCscEVUtHwJDNicoIJChYXGBkaJSYnKCkq"
    "NDU2Nzg5OkNERUZHSElKU1RVVldYWVpjZGVmZ2hpanN0dXZ3eHl6g4SFhoeIiYqSk5SV"
    "lpeYmZqio6Slpqeoqaqys7S1tre4ubrCw8TFxsfIycrS09TV1tfY2drh4uPk5ebn6Onq"
    "8fLz9PX29/j5+gEAAwEBAQEBAQEBAQAAAAAAAAECAwQFBgcICQoLEQACAQIEBAMEBwUE"
    "BAABAncAAQIDEQQFITEGEkFRB2FxEyIygQgUQpGhscEJIzNS8BVictEKFiQ04SXxFxgZ"
    "GiYnKCkqNTY3ODk6Q0RFRkdISUpTVFVWV1hZWmNkZWZnaGlqc3R1dnd4eXqCg4SFhoeI"
    "iYqSk5SVlpeYmZqio6Slpqeoqaqys7S1tre4ubrCw8TFxsfIycrS09TV1tfY2dri4+Tl"
    "5ufo6ery8/T19vf4+fr/2gAMAwEAAhEDEQA/APxY0nwMOP3X6V0+k+Beg8r68V3+k+Be"
    "n7n9K6bSfAo4/cfpX2+M4h31PD4a4q+H3jgNI8DdP3X6V0+k+Bhx+6/Su/0nwKMj9z+l"
    "dPpPgXp+5/SvlMbxD5n9BcNcU/D7xwGk+Beg8r68V0+keBuBiL9K77SfAo4/cfpXUaT4"
    "F6fuf0r5PG8Q+Z/QPDXFO3vHn+k+Bhx+6/Sun0nwL0/dfpXf6T4F6fuf0rp9J8C8j9z+"
    "lfKYziHfU/oLhrir4fePlbSfAo4/c/pXTaT4F6fuP0r0DSfAp4/c/pXTaT4F6fuP0r0M"
    "bxDvqf8APTw1xS/d944DSPAvT9x+ldPpPgUcfuf0rv8ASPAvI/cfpXT6T4FPH7n9K+Tx"
    "nEO+p/QPDXFXw+8ef6T4F6fuP0rqNI8CjAxB+ld/pPgXp+4/Sun0nwKeP3P6V8njeId9"
    "T+guGeKtV7x5/pPgUcfuf0rp9J8C9P3H6V3+k+BTx+5/Sun0nwLyP3H6V8njOIfM/oLh"
    "ril+77x8raT4F6fuf0rptJ8C9P3P6V6BpPgU8Hyf0rptJ8Cnj9yfyr0MZxDvqf8APTw1"
    "xT8PvHAaR4Fzj9z+ldPpPgXp+5/Su/0nwIcj9z+ldPpPgU8Hyf0r5TG8Q+Z/QPDXFPw+"
    "8ef6T4F6fuf0rqNI8C9P3P6V32k+BTx+5P5V1Gk+BSQB5P6V8njeIfM/oHhninb3jz/S"
    "fAvT9z+ldPpPgXp+5/Su/wBJ8Cng+T+ldPpPgQ8fuf0r5PGcQ76n9BcNcU/D7x//2Q==")


def exif_tiff(big=False, ifd0=None, sub=None):
    """An Exif block's TIFF, written here byte by byte as a camera writes
    one: tags in the first directory (ifd0) and in the Exif directory
    (sub, which the first links to by tag 0x8769), text as ASCII and a
    number as SHORT, in either
    byte order - Pillow only ever writes the Intel one. A JPEG wants
    b"Exif\\0\\0" in front of it; a PNG's eXIf chunk and a WebP's EXIF
    chunk take it as it is. What a test expects from it is read back by
    Pillow, not taken from here."""
    e = ">" if big else "<"

    def directory(tags, at, link):
        entries = []
        n = len(tags) + (link is not None)
        data_at = at + 2 + n * 12 + 4
        data = b""
        for tag in sorted(tags):
            if isinstance(tags[tag], int):
                entries.append((tag, struct.pack(e + "HHIHH", tag, 3, 1,
                                                 tags[tag], 0)))
                continue
            value = tags[tag].encode() + b"\0"
            if len(value) <= 4:
                field = value.ljust(4, b"\0")
            else:
                field = struct.pack(e + "I", data_at + len(data))
                data += value + b"\0" * (len(value) & 1)
            entries.append((tag, struct.pack(e + "HHI", tag, 2, len(value)) +
                            field))
        if link is not None:
            entries.append((0x8769, struct.pack(e + "HHII", 0x8769, 4, 1,
                                                link)))
        entries.sort()
        return (struct.pack(e + "H", n) + b"".join(b for _, b in entries) +
                struct.pack(e + "I", 0) + data)

    head = (b"MM" if big else b"II") + struct.pack(e + "HI", 42, 8)
    ifd0 = ifd0 or {}
    if not sub:
        return head + directory(ifd0, 8, None)
    first = directory(ifd0, 8, 0)
    first = directory(ifd0, 8, 8 + len(first))
    return head + first + directory(sub, 8 + len(first), None)


_FONT8X8 = None


def font8x8():
    """The console font read straight from the kernel's header: a
    pattern of eight bytes -> a character. A single source of truth -
    when the font changes, the tests read the new one."""
    global _FONT8X8
    if _FONT8X8 is None:
        path = os.path.join(os.path.dirname(os.path.abspath(__file__)),
                               "..", "kernel", "include", "font8x8.h")
        with open(path) as fh:
            src = fh.read()
        rows = re.findall(r"\{((?:0x[0-9A-Fa-f]{2},){7}0x[0-9A-Fa-f]{2})\}",
                             src)
        _FONT8X8 = {}
        for i, w in enumerate(rows):
            pattern = tuple(int(v, 16) for v in w.split(","))
            _FONT8X8.setdefault(pattern, chr(0x20 + i))
    return _FONT8X8


def _kernel_define(path, name):
    """A #define straight out of a kernel source file - so a number the
    desktop is built with and the number a test computes positions with
    cannot drift apart."""
    full = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..",
                        path)
    with open(full) as fh:
        m = re.search(r"#define\s+%s\s+(\d+)" % name, fh.read())
    return int(m.group(1))


def _look():
    """Every number in kernel/include/look.h - the desktop's sizes and
    both themes' colours - plus the aurora's clouds, read straight from
    the file the kernel is built with."""
    full = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..",
                        "kernel", "include", "look.h")
    with open(full) as fh:
        src = fh.read()
    vals = {}
    for m in re.finditer(r"^#define\s+(\w+)\s+([^\\\n]+)$", src, re.M):
        expr = m.group(2).split("/*")[0].strip()
        try:
            vals[m.group(1)] = int(eval(expr, {}, dict(vals)))
        except Exception:
            pass
    for theme in ("DARK", "LIGHT"):
        m = re.search(r"#define AURORA_%s_CLOUDS((?:[^\n]*\\\n)*[^\n]*)"
                      % theme, src)
        vals["AURORA_%s_CLOUDS" % theme] = [
            tuple(int(v, 0) for v in c.split(","))
            for c in re.findall(r"\{([^}]*)\}", m.group(1))]
    return vals


LOOK = _look()
globals().update({k: v for k, v in LOOK.items() if not k.startswith("_")})

# The size of the desktop's lettering
UI_PX = _kernel_define("kernel/include/uitext.h", "UI_PX")
# ... and of the programs', which draw through user/udraw.h
UD_PX = _kernel_define("user/udraw.h", "UD_PX")

# The settings window (user/gsettings.c): sections down the left, the
# open one on the right, a setting per row (its name, then its control
# below it), and the line at the bottom that says what became of a change
_GS = "user/gsettings.c"
GSET_W = _kernel_define(_GS, "W0")
GSET_H = _kernel_define(_GS, "H0")
GSET_SIDE_W = _kernel_define(_GS, "SIDE_W")
GSET_SIDE_Y0 = _kernel_define(_GS, "SIDE_Y0")
GSET_SIDE_H = _kernel_define(_GS, "SIDE_H")
GSET_PANE_X = _kernel_define(_GS, "PANE_X")
GSET_HEAD_BASE = _kernel_define(_GS, "HEAD_BASE")
GSET_PANE_Y0 = _kernel_define(_GS, "PANE_Y0")
GSET_ROW_H = _kernel_define(_GS, "ROW_H")
GSET_CTRL_DY = _kernel_define(_GS, "CTRL_DY")
GSET_CHIP_W = _kernel_define(_GS, "CHIP_W")
GSET_CHIP_H = _kernel_define(_GS, "CHIP_H")
GSET_CHIP_GAP = _kernel_define(_GS, "CHIP_GAP")
GSET_FIELD_W = _kernel_define(_GS, "FIELD_W")
GSET_SAVE_W = _kernel_define(_GS, "SAVE_W")
GSET_INFO_H = _kernel_define(_GS, "INFO_H")
GSET_INFO_X = _kernel_define(_GS, "INFO_X")
GSET_NOTE_DY = _kernel_define(_GS, "NOTE_DY")
GSET_PASS_W = _kernel_define(_GS, "PASS_W")
GSET_PASS_H = _kernel_define(_GS, "PASS_H")
GSET_SW_W = _kernel_define(_GS, "SW_W")
GSET_SW_H = _kernel_define(_GS, "SW_H")
GSET_SW_GAP = _kernel_define(_GS, "SW_GAP")
GSET_SIDE_TEXT_X = _kernel_define(_GS, "SIDE_TEXT_X")
# In the order down the left; Updates is last, being the 64-bit
# system's alone, so that the rest stand in the same place in both
GSET_SECTIONS = ["Wi-Fi", "Bluetooth", "Network", "Sound", "General",
                 "Appearance", "Desktop & Dock", "Display", "Screen Lock",
                 "Mouse", "Files", "Region", "About", "Devices"]
GSET_SECTIONS64 = GSET_SECTIONS + ["Updates"]
GSET_OPENS_ON = "General"


def gset_section(name):
    """The middle of a section's line down the left, in the content"""
    i = GSET_SECTIONS.index(name)
    return GSET_SIDE_W // 2, GSET_SIDE_Y0 + i * GSET_SIDE_H + GSET_SIDE_H // 2


def gset_ctrl_y(row):
    """The top of the control of the open section's row 'row'"""
    return GSET_PANE_Y0 + row * GSET_ROW_H + GSET_CTRL_DY


def gset_chip(row, k):
    """The middle of the k-th choice in a row of them"""
    return (GSET_PANE_X + k * (GSET_CHIP_W + GSET_CHIP_GAP) + GSET_CHIP_W // 2,
            gset_ctrl_y(row) + GSET_CHIP_H // 2)


def gset_swatch(k):
    """The middle of background k's swatch under Appearance"""
    return (GSET_PANE_X + k * (GSET_SW_W + GSET_SW_GAP) + GSET_SW_W // 2,
            gset_ctrl_y(1) + GSET_SW_H // 2)


def gset_field(row):
    """The middle of a row's field, and of its Save button"""
    y = gset_ctrl_y(row) + GSET_CHIP_H // 2
    return ((GSET_PANE_X + GSET_FIELD_W // 2, y),
            (GSET_PANE_X + GSET_FIELD_W + 8 + GSET_SAVE_W // 2, y))


# The clock (user/gclock.c): its size and the time on it
GCLOCK_W = _kernel_define("user/gclock.c", "W")
GCLOCK_H = _kernel_define("user/gclock.c", "H")
GCLOCK_PX = _kernel_define("user/gclock.c", "TIME_PX")
GCLOCK_TIME_Y = _kernel_define("user/gclock.c", "TIME_Y")
GCLOCK_TIME_H = _kernel_define("user/gclock.c", "TIME_H")


# The file manager (user/gfiles.c): its size, its rows and the status
# line along its bottom
GFILES_W = _kernel_define("user/gfiles.c", "W0")
GFILES_H = _kernel_define("user/gfiles.c", "H0")
GFILES_HEAD_H = _kernel_define("user/gfiles.c", "HEAD_H")
GFILES_ROW_Y0 = _kernel_define("user/gfiles.c", "ROW_Y0")
GFILES_ROW_H = _kernel_define("user/gfiles.c", "ROW_H")
GFILES_FOOT_H = _kernel_define("user/gfiles.c", "FOOT_H")
GFILES_NAME_X = _kernel_define("user/gfiles.c", "NAME_X")
# The list starts right of the folder tree; a click on a row lands on
# its name
GFILES_LIST_X = _kernel_define("user/gfiles.c", "LIST_X")
GFILES_ROW_X = GFILES_NAME_X + 20
# The second bar: Up, New folder, Cut, Copy, Paste from the left
GFILES_TOOL_H = _kernel_define("user/gfiles.c", "TOOL_H")
GFILES_TOOLS = [("up", _kernel_define("user/gfiles.c", "UP_W")),
                ("new", _kernel_define("user/gfiles.c", "NEW_W")),
                ("cut", _kernel_define("user/gfiles.c", "CUT_W")),
                ("copy", _kernel_define("user/gfiles.c", "COPY_W")),
                ("paste", _kernel_define("user/gfiles.c", "PASTE_W"))]
GFILES_TOOL_GAP = _kernel_define("user/gfiles.c", "TOOL_GAP")
# The folder tree down the left
GFILES_TREE_W = _kernel_define("user/gfiles.c", "TREE_W")
GFILES_TREE_Y0 = _kernel_define("user/gfiles.c", "TREE_Y0")
GFILES_TREE_ROW_H = _kernel_define("user/gfiles.c", "TREE_ROW_H")
GFILES_TREE_STEP = _kernel_define("user/gfiles.c", "TREE_STEP")


# The kit's question panel (user/ugui.h): a band across the middle of
# a window, a bold question at its top and two answers at its bottom
UG_MODAL_H = _kernel_define("user/ugui.h", "UG_MODAL_H")
UG_BTN_W = _kernel_define("user/ugui.h", "UG_BTN_W")
UG_BTN_H = _kernel_define("user/ugui.h", "UG_BTN_H")


def ug_modal(ch):
    """Where the question panel of a window ch tall is, in its content:
    its top 'y', the baseline of its question, and the middles of its
    two answers"""
    y = max((ch - UG_MODAL_H) // 2, 0)
    by = y + UG_MODAL_H - UG_BTN_H - 12
    yes_x = 10 + 12
    no_x = yes_x + UG_BTN_W + 10
    return {"y": y, "title": y + 22,
            "yes": (yes_x + UG_BTN_W // 2, by + UG_BTN_H // 2),
            "no": (no_x + UG_BTN_W // 2, by + UG_BTN_H // 2)}


# ... and its picker: a title, a list of names, a line to type in and
# the two answers
UG_ROW = _kernel_define("user/ugui.h", "UG_ROW")
UG_PICK_ROWS = _kernel_define("user/ugui.h", "UG_PICK_ROWS")
UG_PICK_H = 30 + UG_PICK_ROWS * UG_ROW + 8 + 22 + 10 + UG_BTN_H + 12


def ug_pick(ch):
    """Where the picker of a window ch tall is, in its content: the
    baseline of its title, the top of its list, the middle of its row
    r (row_y(r)) and the middles of its two answers"""
    y = max((ch - UG_PICK_H) // 2, 2)
    list_y = y + 30
    by = y + UG_PICK_H - UG_BTN_H - 12
    yes_x = 10 + 12
    no_x = yes_x + UG_BTN_W + 10
    return {"y": y, "title": y + 20, "list_y": list_y,
            "row_y": lambda r: list_y + r * UG_ROW + UG_ROW // 2,
            "yes": (yes_x + UG_BTN_W // 2, by + UG_BTN_H // 2),
            "no": (no_x + UG_BTN_W // 2, by + UG_BTN_H // 2)}


# The file manager's three buttons, held against the right edge of its
# heading: Remove, then Open, then Rename
GFILES_DEL_W = _kernel_define("user/gfiles.c", "DEL_W")
GFILES_EDIT_W = _kernel_define("user/gfiles.c", "EDIT_W")
GFILES_RENAME_W = _kernel_define("user/gfiles.c", "NAME_W")


def gfiles_button(which, cw=None):
    """The middle of the file manager's button 'remove', 'open' or
    'rename', in its content"""
    cw = cw or GFILES_W
    del_x = cw - 10 - GFILES_DEL_W
    edit_x = del_x - 6 - GFILES_EDIT_W
    name_x = edit_x - 6 - GFILES_RENAME_W
    x = {"remove": del_x + GFILES_DEL_W // 2,
         "open": edit_x + GFILES_EDIT_W // 2,
         "rename": name_x + GFILES_RENAME_W // 2}[which]
    return x, GFILES_HEAD_H // 2


# The picture viewer (user/gimg.c): its status line along the bottom
GIMG_STATUS_H = _kernel_define("user/gimg.c", "STATUS_H")
GIMG_STATUS_PX = _kernel_define("user/gimg.c", "STATUS_PX")


def gfiles_tool(which):
    """The middle of the file manager's tool 'up', 'new', 'cut', 'copy'
    or 'paste', in its content"""
    x = 10
    for name, w in GFILES_TOOLS:
        if name == which:
            return x + w // 2, GFILES_HEAD_H + 1 + (GFILES_TOOL_H - 1) // 2
        x += w + GFILES_TOOL_GAP
    raise KeyError(which)


def gfiles_tree_y(i):
    """The middle of line i of the file manager's folder tree"""
    return GFILES_TREE_Y0 + i * GFILES_TREE_ROW_H + GFILES_TREE_ROW_H // 2


def gfiles_tree_name_x(depth):
    """Where a folder's name starts in the tree, 'depth' folders down"""
    return 8 + depth * GFILES_TREE_STEP + 28


def gfiles_row_y(r):
    """The middle of the file manager's row r (counted from the top of
    what is shown), in its content"""
    return GFILES_ROW_Y0 + r * GFILES_ROW_H + GFILES_ROW_H // 2


# The terminal (user/gterm.c): its size, and the grid its letters sit on
TERM_W = _kernel_define("user/gterm.c", "W0")
TERM_H = _kernel_define("user/gterm.c", "H0")
TERM_PAD = _kernel_define("user/gterm.c", "PAD")
TERM_ROW_H = _kernel_define("user/gterm.c", "ROW_H")
TERM_CELL = _kernel_define("user/gterm.c", "CELL")
TERM_PX = _kernel_define("user/gterm.c", "TERM_PX")
TERM_BASE = _kernel_define("user/gterm.c", "TERM_BASE")
TERM_COLS = (TERM_W - 2 * TERM_PAD) // TERM_CELL
TERM_ROWS = (TERM_H - 2 * TERM_PAD) // TERM_ROW_H


# Where a window's content starts below its top edge: the frame line
# and the title bar
CONTENT_DY = 1 + TITLE_H


def rgb(v):
    return ((v >> 16) & 0xFF, (v >> 8) & 0xFF, v & 0xFF)


def theme(name="dark"):
    """One theme's colours from look.h, by their lower-case names:
    theme("light")["title_bg"] is LIGHT_TITLE_BG as (r, g, b); the
    alphas (..._a) stay numbers."""
    pre = name.upper() + "_"
    out = {}
    for k, v in LOOK.items():
        if k.startswith(pre) and not k.startswith("AURORA"):
            key = k[len(pre):].lower()
            out[key] = v if key.endswith("_a") else rgb(v)
    return out


def _tdiv(a, b):
    """C's division: towards zero"""
    q = abs(a) // abs(b)
    return q if (a >= 0) == (b >= 0) else -q


def aurora_px(x, y, w=SCREEN_W, h=SCREEN_H, dark=True):
    """One pixel of the aurora, by the arithmetic kernel/aurora.c spells
    out - whole numbers, in the same order, so the very same value."""
    t = "DARK" if dark else "LIGHT"
    top, bottom = LOOK["AURORA_%s_TOP" % t], LOOK["AURORA_%s_BOTTOM" % t]
    p = []
    for ch in range(3):
        a = (top >> (16 - 8 * ch)) & 0xFF
        b = (bottom >> (16 - 8 * ch)) & 0xFF
        p.append(a + _tdiv((b - a) * y, h - 1) if h > 1 else a)
    X, Y = 2 * x + 1, 2 * y + 1
    for cx, cy, r, colour, strength in LOOK["AURORA_%s_CLOUDS" % t]:
        cx2, cy2 = 2 * (cx * w // 1000), 2 * (cy * h // 1000)
        rr = (2 * (r * w // 1000)) ** 2
        d2 = (X - cx2) ** 2 + (Y - cy2) ** 2
        if d2 >= rr:
            continue
        tt = (rr - d2) * 256 // rr
        a = (((tt * tt) >> 8) * strength) >> 8
        for ch in range(3):
            col = (colour >> (16 - 8 * ch)) & 0xFF
            p[ch] = (p[ch] * (256 - a) + col * a) >> 8
    return tuple(p)


def near(px, want, tol=40):
    return all(abs(px[i] - want[i]) <= tol for i in range(3))


def _box(vals, r):
    """One pass of kernel/gfx.c's box: len(vals) - 2r averages, each the
    sum times 65536/n rounded, plus a half, over 65536"""
    n = 2 * r + 1
    inv = (65536 + n // 2) // n
    out, s = [], sum(vals[:n])
    for i in range(len(vals) - 2 * r):
        out.append((s * inv + 32768) >> 16)
        if i + n < len(vals):
            s += vals[i + n] - vals[i]
    return out


def gfx_blur_ref(img, x, y, w, h, r):
    """gfx_blur() on a picture held as rows of (r, g, b): two passes of
    the box each way over the rectangle, reading what lies around it
    (the nearest pixel past the picture's edge), writing only inside.
    Returns a new picture."""
    ph, pw = len(img), len(img[0])
    e = 2 * r
    out = [list(row) for row in img]
    chans = []
    for ch in range(3):
        ext = []
        for j in range(h + 2 * e):
            sy = min(max(y - e + j, 0), ph - 1)
            ext.append([img[sy][min(max(x - e + i, 0), pw - 1)][ch]
                        for i in range(w + 2 * e)])
        a = [_box(row, r) for row in ext]
        a = list(zip(*[_box(list(c), r) for c in zip(*a)]))
        a = [_box(list(row), r) for row in a]
        a = list(zip(*[_box(list(c), r) for c in zip(*a)]))
        chans.append(a)
    for j in range(h):
        for i in range(w):
            out[y + j][x + i] = (chans[0][j][i], chans[1][j][i], chans[2][j][i])
    return out


def gfx_mix(over, under, a):
    """kernel/gfx.c's mix, channel by channel"""
    return tuple((o * a + u * (255 - a) + 127) // 255
                 for o, u in zip(over, under))


def frost_ref(x, y, w, h, blur, tint, a, sw, sh, dark=True):
    """gfx_frost() over the bare aurora, as a function of (x, y): what
    lies under text written on glass that is not the bar's - the
    kiosk's button, say. Exact away from the round corners."""
    e = 2 * blur
    px0, py0 = max(x - e, 0), max(y - e, 0)
    px1, py1 = min(x + w + e, sw), min(y + h + e, sh)
    img = [[aurora_px(xx, yy, sw, sh, dark) for xx in range(px0, px1)]
           for yy in range(py0, py1)]
    img = gfx_blur_ref(img, x - px0, y - py0, w, h, blur)
    tint = rgb(tint) if isinstance(tint, int) else tint

    def under(xx, yy):
        return gfx_mix(tint, img[yy - py0][xx - px0], a)
    return under


_BAR_GLASS = {}


def bar_glass(dark=True, w=SCREEN_W, h=SCREEN_H):
    """The menu bar's glass as kernel/desktop.c draws it once: the strip
    of the aurora under it, blurred, then the theme's tint laid over -
    as rows of (r, g, b), BAR_H of them. Exact, so a pixel of the bar
    that nothing is drawn on can be held to it."""
    key = (dark, w, h)
    if key not in _BAR_GLASS:
        strip = min(BAR_H + 4 * BAR_BLUR, h)
        img = [[aurora_px(x, y, w, h, dark) for x in range(w)]
               for y in range(strip)]
        img = gfx_blur_ref(img, 0, 0, w, BAR_H, BAR_BLUR)
        t = theme("dark" if dark else "light")
        _BAR_GLASS[key] = [[gfx_mix(t["bar_tint"], img[y][x], t["bar_a"])
                            for x in range(w)] for y in range(BAR_H)]
    return _BAR_GLASS[key]


def aurora_samples(at, w, h, scale=1, step=8, tol=8, dark=True):
    """How many of the points on a grid 'step' apart show the bare aurora
    - out of how many. A screen of w x h physical pixels, each logical
    pixel 'scale' of them across."""
    lw, lh = w // scale, h // scale
    hit = total = 0
    for y in range(0, h, step):
        for x in range(0, w, step):
            total += 1
            if near(at(x, y), aurora_px(x // scale, y // scale, lw, lh, dark),
                    tol):
                hit += 1
    return hit, total


def on_bar(x, y):
    """What lies under the menu bar's text: its glass (dark theme)"""
    return bar_glass()[y][x]


def ui_font_baseline_in(px, top, height):
    """The baseline the kernel gives text of size px centred in a band -
    the same arithmetic as ui_font_baseline_in() in kernel/uitext.c."""
    cap = (px * 73 + 50) // 100
    return top + (height + cap) // 2


def ui_baseline_in(top, height):
    return ui_font_baseline_in(UI_PX, top, height)


def ui_text_width(text, px, face="sans"):
    """How wide the kernel makes a text (ui_font_width): the glyphs'
    advances summed in 64ths of a pixel, rounded up"""
    font = UiFont.shared(px, face)
    return (sum(font.glyph(ch)[0] for ch in text) + 63) >> 6


# --- the first start (kernel/welcome.c) ----------------------------------

# Letters a reading may also find, beyond UiFont.CHARSET: the Polish
# ones, and the dot the first start puts between two choices
POLISH = "ąćęłńóśźżĄĆĘŁŃÓŚŹŻ·"

_WELCOME_SRC = {}


def welcome_define(name):
    """A #define of kernel/welcome.c - a measure, or a colour in hex"""
    if not _WELCOME_SRC:
        full = os.path.join(os.path.dirname(os.path.abspath(__file__)),
                            "..", "kernel", "welcome.c")
        with open(full) as fh:
            for m in re.finditer(r"^#define\s+(\w+)\s+(0x[0-9A-Fa-f]+|\d+)\b",
                                 fh.read(), re.M):
                _WELCOME_SRC[m.group(1)] = int(m.group(2), 0)
    return _WELCOME_SRC[name]


def welcome_measure(name, lw, lh):
    """One of the first start's measures as it picks them for a logical
    screen lw x lh: the design's from WZ_BIG_W x WZ_BIG_H up, the
    smaller set (_S) below that"""
    big = lw >= welcome_define("WZ_BIG_W") and lh >= welcome_define("WZ_BIG_H")
    return welcome_define(name if big else name + "_S")


def welcome_rgb(name):
    v = welcome_define(name)
    return ((v >> 16) & 0xFF, (v >> 8) & 0xFF, v & 0xFF)


# Which of its headings, where: the first step's larger one, every other
# step's, and the last step's "All set," under the profile's knot
WELCOME_HEADINGS = {"hero": ("WZ_HERO_BASE", "WZ_HERO_PX"),
                    "h1": ("WZ_H1_BASE", "WZ_H1_PX"),
                    "done": ("WZ_DONE_BASE", "WZ_H1_PX")}


# --- where things are on the desktop (kernel/desktop.c) -----------------

MAX_DOCK_WINDOWS = 12           # MAX_WIN in kernel/desktop.c
def _dock_apps():
    """The programs a dock nobody configured holds, in order, by the name
    they run under (kernel/desktop.c's icons[])"""
    full = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..",
                        "kernel", "desktop.c")
    with open(full) as fh:
        m = re.search(r"icons\[ICON_MAX\] = \{(.*?)\n\};", fh.read(), re.S)
    return [b or "gweb" for _, b in
            re.findall(r'\{"([^"]+)", (?:"([^"]+)"|WEB_APP)', m.group(1))]


DOCK_APPS = _dock_apps()
DOCK_N = len(DOCK_APPS)         # the programs in a dock nobody configured


def dock_index(app):
    """Where a program's tile is in the dock, by its name - 'gweb' or
    'web' for the browser"""
    return DOCK_APPS.index("gweb" if app == "web" else app)


# --- the island (kernel/desktop.c): black, lettered in white -----------

ISL_BG, ISL_FG = (0, 0, 0), (255, 255, 255)
HDA_LEVELS = _kernel_define("kernel/include/hda.h", "HDA_LEVELS")


def island_volume(q, w=SCREEN_W, screen=None):
    """What the island says about loudness - '85%', 'Off' - or '' while
    it is not saying it"""
    x = (w - ISL_VOL_W) // 2 + ISL_TEXT_X
    return q.read_ui(x, ui_font_baseline_in(ISL_PX, ISL_TOP, ISL_VOL_H),
                     ISL_VOL_W - ISL_TEXT_X - 8, px=ISL_PX, face="bold",
                     fg=ISL_FG, screen=screen)


def island_slider(q, w=SCREEN_W, screen=None):
    """How much of the island's slider is filled, in pixels: the white
    along its middle row (the rest of the track is grey)"""
    _, _, at = screen or q.screen_raw()
    x0 = (w - ISL_VOL_W) // 2 + ISL_BAR_X
    y = ISL_TOP + ISL_VOL_H // 2
    return sum(1 for x in range(x0, x0 + ISL_BAR_W) if min(at(x, y)) >= 200)


def island_name(q, w=SCREEN_W, screen=None, np=False):
    """The name the island shows while something plays, or ''; np: the
    program said what it plays, and its play or pause takes the room
    right of the name"""
    x = (w - ISL_PLAY_W) // 2 + ISL_NAME_X
    room = island_np_x(w) - 8 - x if np else ISL_PLAY_W - ISL_NAME_X - 60
    return q.read_ui(x, ui_font_baseline_in(ISL_PX, ISL_TOP, ISL_PLAY_H),
                     room, px=ISL_PX, fg=ISL_FG, screen=screen)


def island_np_x(w=SCREEN_W):
    """The left edge of the island's play or pause"""
    return island_level_x(0, w) - ISL_NP_GAP - ISL_NP_W


ISL_DIM = (0xB4, 0xB4, 0xB4)


def island_note(q, w=SCREEN_W, screen=None):
    """(title, line) of the notification the island shows, ('', '')
    when it shows none"""
    scr = screen or q.screen_raw()
    x = (w - ISL_NOTE_W) // 2 + ISL_NOTE_TEXT_X
    room = ISL_NOTE_W - ISL_NOTE_TEXT_X - ISL_MORE_RIGHT
    return (q.read_ui(x, ISL_TOP + ISL_NOTE_TITLE_Y, room - 30,
                      px=ISL_NOTE_PX, face="bold", fg=ISL_FG, screen=scr),
            q.read_ui(x, ISL_TOP + ISL_NOTE_BODY_Y, room, px=ISL_NOTE_PX,
                      fg=ISL_DIM, screen=scr))


def island_more(q, w=SCREEN_W, screen=None):
    """'+N' when N more notifications wait behind the shown one"""
    x1 = (w + ISL_NOTE_W) // 2 - ISL_MORE_RIGHT
    return q.find_ui(x1 - 40, x1, ISL_TOP + ISL_NOTE_TITLE_Y,
                     px=ISL_NOTE_PX, face="bold", fg=ISL_DIM, screen=screen)


def island_level_x(i, w=SCREEN_W):
    lev_w = HDA_LEVELS * ISL_LEV_W + (HDA_LEVELS - 1) * ISL_LEV_GAP
    return ((w - ISL_PLAY_W) // 2 + ISL_PLAY_W - ISL_LEV_RIGHT - lev_w +
            i * (ISL_LEV_W + ISL_LEV_GAP))


def island_levels(q, w=SCREEN_W, screen=None):
    """The heights of the island's level bars, in pixels: down the
    middle of each, what is not the island's black"""
    _, _, at = screen or q.screen_raw()
    return [sum(1 for y in range(ISL_TOP, ISL_TOP + ISL_PLAY_H)
                if max(at(island_level_x(i, w) + ISL_LEV_W // 2, y)) > 80)
            for i in range(HDA_LEVELS)]


def island_level_px(peak):
    """The bar the desktop draws for a block whose loudest sample is
    'peak' (of 32767) - kernel/hda.c's scaling, then desktop.c's"""
    level = min(255, peak * 255 // 32767)
    return ISL_LEV_MIN + (ISL_LEV_MAX - ISL_LEV_MIN) * level // 255


def dock_geom(n_l=DOCK_N, n_w=0, want=None, w=SCREEN_W, h=SCREEN_H):
    """The dock as dock_geom() lays it out: its glass, its tile size and
    where every tile is - programs first, then the windows on this
    desktop. 'tiles' holds each tile's (x, y) top left corner."""
    want = want or DOCK_TILE_M
    n = n_l + n_w
    fixed = (2 * DOCK_PAD + (n - 1) * DOCK_GAP if n else 2 * DOCK_PAD) + \
        (DOCK_SEP - DOCK_GAP if n_l and n_w else 0)
    room = w - 2 * DOCK_MARGIN
    t = want
    if n and fixed + n * t > room:
        t = (room - fixed) // n
    t = max(t, DOCK_TILE_MIN)
    dw, dh = fixed + n * t, want + 2 * DOCK_PAD
    x, y = (w - dw) // 2, h - DOCK_BOTTOM - dh
    ty = y + DOCK_PAD + (want - t) // 2
    tiles = []
    for k in range(n):
        tx = x + DOCK_PAD + k * (t + DOCK_GAP)
        if n_l and k >= n_l:
            tx += DOCK_SEP - DOCK_GAP
        tiles.append((tx, ty))
    return dict(x=x, y=y, w=dw, h=dh, tile=t, ty=ty, tiles=tiles,
                n_l=n_l, n_w=n_w)


def dock_tile(k, n_l=DOCK_N, n_w=0, **kw):
    """The middle of the k-th tile - the place to click"""
    g = dock_geom(n_l, n_w, **kw)
    tx, ty = g["tiles"][k]
    return tx + g["tile"] // 2, ty + g["tile"] // 2


def dock_window(j, n_w, n_l=DOCK_N, **kw):
    """The middle of the tile of the j-th window on this desktop"""
    return dock_tile(n_l + j, n_l, n_w, **kw)


def work_bottom(want=None, h=SCREEN_H):
    """Where windows end: above the dock (work_bottom())"""
    return dock_geom(want=want, h=h)["y"] - DOCK_BOTTOM


def cascade(slot, ww, wh, w=SCREEN_W, h=SCREEN_H):
    """Where a new window of ww x wh (its frame) opens, the way
    desktop_win_create() places it: a step of twelve down and right per
    slot, and three steps back up for as long as it would not fit
    between the bar and the dock"""
    k = slot
    while k > 0 and (70 + k * 12 + ww > w or
                     30 + k * 12 + wh > work_bottom(h=h)):
        k -= 3
    k = max(k, 0)
    return 70 + k * 12, 30 + k * 12


def bar_clock_x(w=SCREEN_W):
    return w - BAR_RIGHT - BAR_CLOCK_W


def bar_desk_x(d=0, w=SCREEN_W):
    """The left edge of desktop d's cell on the bar"""
    return bar_clock_x(w) - BAR_ITEM_GAP - 4 * DESK_CELL + d * DESK_CELL


def bar_load_x(w=SCREEN_W):
    return bar_desk_x(0, w) - BAR_ITEM_GAP - LOAD_W


def bar_show_x(w=SCREEN_W):
    return bar_load_x(w) - BAR_ITEM_GAP - SHOW_W


BAR_MID = BAR_H // 2
# The mark at the left end of the bar, which opens the menu
LOGO_XY = (BAR_LOGO_X + BAR_LOGO_D // 2, BAR_MID)


def light_xy(wx, wy, k):
    """The middle of a window's light: 0 close, 1 minimise, 2 zoom"""
    return (wx + LIGHT_X + k * LIGHT_STEP + LIGHT_D // 2,
            wy + (TITLE_H - LIGHT_D) // 2 + 1 + LIGHT_D // 2)


def title_baseline(wy):
    return ui_font_baseline_in(TITLE_PX, wy, TITLE_H)


class UiFont:
    """The desktop's TrueType lettering, as FreeType draws it.

    The kernel's glyphs equal FreeType's to within 2/255 of coverage
    (scripts/tests/t_ttf.py holds it to that), so FreeType's glyphs are
    what the screen reader matches the screen against. Placed exactly as
    the kernel places them: the pen moves in 1/64 px by the font's
    advances, and each glyph goes to the pen's nearest whole pixel."""

    _shared = {}
    CHARSET = ("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ"
               "0123456789 .,:;-_()[]/*!?'\"+=<>@#%&")

    def __init__(self, px=None, face="sans"):
        import freetype
        self.px = px or UI_PX
        path = os.path.join(os.path.dirname(os.path.abspath(__file__)),
                            "..", "fonts", face + ".ttf")
        self.face = freetype.Face(path)
        self.face.set_pixel_sizes(0, self.px)
        self.ascent = (self.face.size.ascender + 63) >> 6
        self.descent = (-self.face.size.descender + 63) >> 6
        self.cache = {}

    @classmethod
    def shared(cls, px=None, face="sans"):
        key = (px or UI_PX, face)
        if key not in cls._shared:
            cls._shared[key] = UiFont(px, face)
        return cls._shared[key]

    def glyph(self, ch):
        g = self.cache.get(ch)
        if g is None:
            import freetype
            self.face.load_char(ch, freetype.FT_LOAD_RENDER |
                                freetype.FT_LOAD_NO_HINTING)
            gl = self.face.glyph
            b = gl.bitmap
            a = bytes(v for r in range(b.rows)
                      for v in b.buffer[r * b.pitch:r * b.pitch + b.width])
            g = (gl.advance.x, gl.bitmap_left, gl.bitmap_top, b.width,
                 b.rows, a)
            self.cache[ch] = g
        return g


# --- shapes, by their true areas ------------------------------------------

SHAPE_SUB = 16                  # samples per pixel, each way


def in_rrect(x, y, rx, ry, rw, rh, r):
    """Whether (x, y) is inside a rectangle with corners of radius r"""
    r = min(r, rw / 2, rh / 2)
    cx, cy = rx + rw / 2, ry + rh / 2
    qx = abs(x - cx) - (rw / 2 - r)
    qy = abs(y - cy) - (rh / 2 - r)
    if qx <= 0 or qy <= 0:
        return qx <= r and qy <= r
    return qx * qx + qy * qy <= r * r


def in_line(x, y, x0, y0, x1, y1, t):
    """Whether (x, y) is inside a line t thick with round ends"""
    dx, dy = x1 - x0, y1 - y0
    l2 = dx * dx + dy * dy
    u = 0 if l2 == 0 else max(0.0, min(1.0, ((x - x0) * dx + (y - y0) * dy) / l2))
    px, py = x0 + u * dx, y0 + u * dy
    return (x - px) ** 2 + (y - py) ** 2 <= (t / 2) ** 2


def shape_area(inside, pw, ph):
    """How much of every pixel of a pw x ph picture the shape covers,
    out of 255: each pixel cut into SHAPE_SUB x SHAPE_SUB pieces and
    the ones whose middles are 'inside' counted"""
    out = []
    for py in range(ph):
        row = []
        for px in range(pw):
            n = 0
            for j in range(SHAPE_SUB):
                y = py + (j + 0.5) / SHAPE_SUB
                for i in range(SHAPE_SUB):
                    if inside(px + (i + 0.5) / SHAPE_SUB, y):
                        n += 1
            row.append(n * 255 // (SHAPE_SUB * SHAPE_SUB))
        out.append(row)
    return out



def check_area(label, ours, ref, max_diff=20, mean_diff=1.0):
    """Holds a drawn shape (rows of 0..255) up against its true area:
    every pixel within max_diff, and on average within mean_diff"""
    if ours is None:
        check("%s: the system printed the shape" % label, False)
        return
    worst, total, n = 0, 0, 0
    for ro, rr in zip(ours, ref):
        for a, b in zip(ro, rr):
            d = abs(a - b)
            worst = max(worst, d)
            total += d
            n += 1
    lit = sum(1 for r in ours for v in r if v)
    check("%s: within %d of the exact area - worst %d, mean %.2f over %d "
          "pixels (%d lit)" % (label, max_diff, worst, total / n, n, lit),
          lit > 0 and worst <= max_diff and total / n <= mean_diff)


def ui_text_colour(bg, inkiest, colours):
    """Which of 'colours' text is in, when no pixel of it is wholly
    covered - red on a dark surface may never reach its own red. Every
    pixel of the text lies on the way from the background to the text's
    colour, the inkiest one furthest along it: the colour whose way
    passes closest to that pixel is the one."""
    best, best_err = None, None
    for c in colours:
        d = [c[i] - bg[i] for i in range(3)]
        n = sum(v * v for v in d)
        if not n:
            continue
        t = sum((inkiest[i] - bg[i]) * d[i] for i in range(3)) / n
        if t < 0.5 or t > 1.02:
            continue
        err = sum(abs(bg[i] + t * d[i] - inkiest[i]) for i in range(3))
        if best_err is None or err < best_err:
            best, best_err = c, err
    return best if best_err is not None and best_err < 12 else None


def ui_mix(text, under, a):
    """The kernel's mixing of a glyph's coverage with what is under it
    (kernel/uitext.c), channel by channel."""
    return tuple((t * a + u * (255 - a) + 127) // 255
                 for t, u in zip(text, under))


DNS_HINT = ("port 53 is taken, or out of reach - run as root, or "
            "once: sudo sysctl -w net.ipv4.ip_unprivileged_port_start=53")


def start_dns_server(answer_ip=(10, 0, 2, 2), only=None):
    """A very simple DNS server on the host: to every question about an A
    record it answers with the same address. Thanks to that the path
    'name -> address' can be checked with no network outside at all.
    With 'only' (a name suffix), any other name gets NXDOMAIN - so a
    test can see a lookup fail too.

    It has to be port 53 and no other: the guest asks 10.0.2.2:53 and
    QEMU's user network sends that at the host's port 53, with no way to
    remap it. Binding a port below 1024 needs root, which a CI runner
    has not got - so a refusal comes back as (stop, False) and the group
    says why it is giving up, instead of a traceback that looks like a
    bug in the system.

    Port 53 is one for the whole host, and SO_REUSEADDR lets another
    group's server bind it as well - and take the questions meant for
    this one: t_net's answers every name, so the name t_socket expects
    nobody to know came back found when the two ran at once. Groups
    with a server of their own take turns, by a lock on a file, held
    until the server has let go of the port (or the process ends).

    Returns (stop, ok)."""
    import fcntl
    lock = open(os.path.join(tempfile.gettempdir(),
                             "threados-test-dns.lock"), "a")
    fcntl.flock(lock, fcntl.LOCK_EX)
    sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    sock.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    try:
        sock.bind(("0.0.0.0", 53))
    except OSError:
        sock.close()
        lock.close()
        return (lambda: None), False
    stop = threading.Event()

    def serve():
        sock.settimeout(0.5)
        while not stop.is_set():
            try:
                data, addr = sock.recvfrom(512)
            except socket.timeout:
                continue
            except OSError:
                break
            if len(data) < 12:
                continue
            # a question ends with a zero name byte + QTYPE + QCLASS
            i = 12
            while i < len(data) and data[i]:
                i += data[i] + 1
            qend = i + 5
            if only:
                labels, j = [], 12
                while j < len(data) and data[j]:
                    labels.append(data[j + 1:j + 1 + data[j]].decode(
                        "ascii", "replace").lower())
                    j += data[j] + 1
                if not ".".join(labels).endswith(only):
                    sock.sendto(data[:2] + b"\x81\x83" + data[4:6] +
                                b"\x00\x00\x00\x00\x00\x00" +
                                data[12:qend], addr)
                    continue
            header = data[:2] + b"\x81\x80" + data[4:6] + b"\x00\x01" \
                     + b"\x00\x00\x00\x00"
            answer = (b"\xc0\x0c"            # a pointer to the name from the question
                      + b"\x00\x01\x00\x01"  # type A, class IN
                      + b"\x00\x00\x00\x3c"  # TTL 60 s
                      + b"\x00\x04" + bytes(answer_ip))
            sock.sendto(header + data[12:qend] + answer, addr)
        sock.close()
        lock.close()

    threading.Thread(target=serve, daemon=True).start()
    return stop.set, True


CERT_DER = None          # the HTTPS server's certificate (for the trust store)
CERT_DER_EC = None       # the same, but on the P-256 curve
CERT_DER_P384 = None     # and on the P-384 curve (a SHA-384 signature)


def make_test_cert(dirpath, ec=False, p384=False):
    """A self-signed certificate for threados.test: a SubjectAltName with
    the name and a wildcard, the CA flag (so it can serve as a trust
    root too) and a ten-year validity, so that it covers the guest's
    fixed clock. We do it with the openssl tool - it is everywhere TLS
    is tested."""
    import subprocess

    tag = "p384" if p384 else ("ec" if ec else "rsa")
    certfile = os.path.join(dirpath, "cert-%s.pem" % tag)
    keyfile = os.path.join(dirpath, "key-%s.pem" % tag)
    derfile = os.path.join(dirpath, "cert-%s.der" % tag)

    if p384:
        keyargs = ["-newkey", "ec", "-pkeyopt",
                   "ec_paramgen_curve:secp384r1", "-sha384"]
    elif ec:
        keyargs = ["-newkey", "ec", "-pkeyopt",
                   "ec_paramgen_curve:prime256v1"]
    else:
        keyargs = ["-newkey", "rsa:2048"]

    subprocess.run(
        ["openssl", "req", "-x509"] + keyargs + ["-keyout", keyfile,
         "-out", certfile, "-days", "3650", "-nodes",
         "-subj", "/CN=threados.test",
         "-addext", "subjectAltName=DNS:threados.test,DNS:*.threados.test"],
        check=True, capture_output=True, timeout=120)
    subprocess.run(
        ["openssl", "x509", "-in", certfile, "-outform", "DER", "-out", derfile],
        check=True, capture_output=True, timeout=60)

    with open(derfile, "rb") as f:
        return certfile, keyfile, f.read()


def make_chain_certs(dirpath):
    """A real chain: root -> intermediate -> the server's certificate.
    We trust only the root, so ThreadOS has to walk the whole path of
    signatures rather than merely compare one certificate."""
    import subprocess

    def run(args, **kw):
        subprocess.run(args, check=True, capture_output=True, timeout=120, **kw)

    j = lambda name: os.path.join(dirpath, name)

    with open(j("ca.ext"), "w") as f:
        f.write("basicConstraints=critical,CA:TRUE\n"
                "keyUsage=critical,keyCertSign,cRLSign\n")
    with open(j("leaf.ext"), "w") as f:
        f.write("basicConstraints=critical,CA:FALSE\n"
                "subjectAltName=DNS:threados.test\n")

    # the root
    run(["openssl", "req", "-x509", "-newkey", "rsa:2048", "-nodes",
         "-keyout", j("root.key"), "-out", j("root.pem"), "-days", "3650",
         "-subj", "/CN=ThreadOS Test Root",
         "-addext", "basicConstraints=critical,CA:TRUE"])

    # the intermediate signed by the root
    run(["openssl", "req", "-new", "-newkey", "rsa:2048", "-nodes",
         "-keyout", j("int.key"), "-out", j("int.csr"),
         "-subj", "/CN=ThreadOS Test Intermediate"])
    run(["openssl", "x509", "-req", "-in", j("int.csr"),
         "-CA", j("root.pem"), "-CAkey", j("root.key"), "-CAcreateserial",
         "-out", j("int.pem"), "-days", "3650", "-extfile", j("ca.ext")])

    # the server's certificate signed by the intermediate
    run(["openssl", "req", "-new", "-newkey", "rsa:2048", "-nodes",
         "-keyout", j("leaf.key"), "-out", j("leaf.csr"),
         "-subj", "/CN=threados.test"])
    run(["openssl", "x509", "-req", "-in", j("leaf.csr"),
         "-CA", j("int.pem"), "-CAkey", j("int.key"), "-CAcreateserial",
         "-out", j("leaf.pem"), "-days", "3650", "-extfile", j("leaf.ext")])

    # the server sends its certificate together with the intermediate
    with open(j("chain.pem"), "w") as out:
        out.write(open(j("leaf.pem")).read())
        out.write(open(j("int.pem")).read())

    run(["openssl", "x509", "-in", j("root.pem"), "-outform", "DER",
         "-out", j("root.der")])
    with open(j("root.der"), "rb") as f:
        return j("chain.pem"), j("leaf.key"), f.read()


CERT_DER_ROOT = None     # the root of the chain (for the trust store)


def start_https_chain_server():
    """An HTTPS server presenting a two-level chain."""
    global CERT_DER_ROOT
    import ssl

    tmpdir = tempfile.mkdtemp(prefix="threados-chain-")
    try:
        chainfile, keyfile, root_der = make_chain_certs(tmpdir)
    except BaseException:
        return None, lambda: None
    CERT_DER_ROOT = root_der

    class Handler(http.server.BaseHTTPRequestHandler):
        protocol_version = "HTTP/1.1"

        def do_GET(self):
            self.send_response(200)
            self.send_header("Content-Type", "text/html")
            self.send_header("Content-Length", str(len(PAGE)))
            self.end_headers()
            self.wfile.write(PAGE)

        def log_message(self, *args):
            pass

    ctx = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
    ctx.load_cert_chain(chainfile, keyfile)
    ctx.minimum_version = ssl.TLSVersion.TLSv1_3
    srv = socketserver.TCPServer(("0.0.0.0", 0), Handler)
    srv.socket = ctx.wrap_socket(srv.socket, server_side=True)
    threading.Thread(target=srv.serve_forever, daemon=True).start()
    return srv.server_address[1], srv.shutdown


def start_https_server(ec=False, p384=False):
    """An HTTPS server (TLS 1.3) on the host with a certificate generated
    on the fly - with an RSA key or on the P-256 curve. Thanks to that
    the test needs nothing from outside.
    Returns (port, stop), or (None, stop) when openssl is missing."""
    global CERT_DER, CERT_DER_EC, CERT_DER_P384
    import ssl

    tmpdir = tempfile.mkdtemp(prefix="threados-tls-")
    try:
        certfile, keyfile, der = make_test_cert(tmpdir, ec, p384)
    except BaseException:                # a missing openssl is no reason to
        return None, lambda: None        # bring the whole test down
    if p384:
        CERT_DER_P384 = der
    elif ec:
        CERT_DER_EC = der
    else:
        CERT_DER = der

    class Handler(http.server.BaseHTTPRequestHandler):
        protocol_version = "HTTP/1.1"

        def do_GET(self):
            self.send_response(200)
            self.send_header("Content-Type", "text/html")
            self.send_header("Content-Length", str(len(PAGE)))
            self.end_headers()
            self.wfile.write(PAGE)

        def log_message(self, *args):
            pass

    ctx = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
    ctx.load_cert_chain(certfile, keyfile)
    ctx.minimum_version = ssl.TLSVersion.TLSv1_3
    srv = socketserver.TCPServer(("0.0.0.0", 0), Handler)
    srv.socket = ctx.wrap_socket(srv.socket, server_side=True)
    threading.Thread(target=srv.serve_forever, daemon=True).start()
    return srv.server_address[1], srv.shutdown


_AESREF = None          # the compiled helper, False when it cannot be built


def aesref(mode, key, nonce, aad, plain, taglen=16):
    """What OpenSSL makes of the same input - or None when the helper
    cannot be built here (no compiler, no libcrypto headers).

    The AES test needs an opinion that shares no line of code with ours;
    scripts/aesref.c is that opinion, compiled once per run."""
    global _AESREF

    if _AESREF is None:
        src = os.path.join(os.path.dirname(os.path.abspath(__file__)),
                           "aesref.c")
        out = tempfile.mktemp(suffix="-aesref")
        r = subprocess.run(["cc", "-O2", "-o", out, src, "-lcrypto"],
                           capture_output=True)
        _AESREF = out if r.returncode == 0 else False

    if not _AESREF:
        return None

    r = subprocess.run([_AESREF, mode, key.hex(), nonce.hex(), aad.hex(),
                        plain.hex(), str(taglen)], capture_output=True)
    if r.returncode != 0:
        return None
    parts = r.stdout.decode().split()
    ct = bytes.fromhex(parts[0]) if parts and parts[0] else b""
    tag = bytes.fromhex(parts[1]) if len(parts) > 1 else b""
    return ct, tag


def start_tls12_server(cipher, ec, dirpath, groups="X25519"):
    """OpenSSL's s_server speaking TLS 1.2 alone, with one cipher and one
    group for the key exchange, for a certificate of its own (RSA, or
    ECDSA on P-256) that it serves files from dirpath with.

    Returns (port, stop, der) - der is the certificate, for the guest to
    take as a trust root. (None, stop, None) when openssl is missing."""
    try:
        certfile, keyfile, der = make_test_cert(dirpath, ec)
    except BaseException:
        return None, lambda: None, None
    sock = socket.socket()
    sock.bind(("0.0.0.0", 0))
    port = sock.getsockname()[1]
    sock.close()
    log = open(os.path.join(dirpath, "s_server.log"), "wb")
    proc = subprocess.Popen(
        ["openssl", "s_server", "-tls1_2", "-cipher", cipher,
         "-groups", groups, "-cert", certfile, "-key", keyfile,
         "-accept", str(port), "-naccept", "8", "-WWW"],
        stdout=log, stderr=subprocess.STDOUT, cwd=dirpath)
    time.sleep(1.0)

    def stop():
        proc.kill()
        log.close()

    return port, stop, der


def start_suite_server(suite, dirpath=None):
    """An HTTPS server that will agree to ONE cipher suite.

    Python's ssl module cannot narrow the TLS 1.3 suites (set_ciphers
    reaches only the older ones), so this one is OpenSSL's own
    's_server'. It also says, in its log, what it agreed on - so the
    test does not have to take the client's word for which suite was
    used.

    Returns (port, stop, log) - log() gives back everything the server
    has printed so far. (None, stop, log) when openssl is missing.
    """
    tmpdir = dirpath or tempfile.mkdtemp(prefix="threados-suite-")
    try:
        certfile, keyfile, _ = make_test_cert(tmpdir)
    except BaseException:
        return None, lambda: None, lambda: ""

    sock = socket.socket()
    sock.bind(("0.0.0.0", 0))
    port = sock.getsockname()[1]
    sock.close()

    out = tempfile.mktemp(suffix="-sserver.log")
    fh = open(out, "wb")
    proc = subprocess.Popen(
        ["openssl", "s_server", "-tls1_3", "-ciphersuites", suite,
         "-cert", certfile, "-key", keyfile, "-accept", str(port),
         "-naccept", "8", "-WWW"],
        stdout=fh, stderr=subprocess.STDOUT, cwd=tmpdir)
    time.sleep(1.0)

    def log():
        fh.flush()
        try:
            with open(out, "rb") as r:
                return r.read().decode(errors="replace")
        except OSError:
            return ""

    def stop():
        proc.kill()
        fh.close()

    return port, stop, log


def start_http_server():
    """An HTTP server on the host - the guest reaches it through the slirp
    gateway (10.0.2.2), so the TCP test needs no network outside."""

    class Handler(http.server.BaseHTTPRequestHandler):
        protocol_version = "HTTP/1.1"

        def do_POST(self):
            """A form sent as a POST: answered with SERVED["POST <path>
            <body>"], so a page comes back only for exactly that body"""
            n = int(self.headers.get("Content-Length") or 0)
            body = self.rfile.read(n)
            POSTED.append((self.path, body))
            if self.route(body):
                return
            blob = SERVED.get("POST %s %s" % (self.path,
                                              body.decode(errors="replace")))
            self.send_response(200 if blob is not None else 404)
            blob = blob if blob is not None else b"no such form"
            self.send_header("Content-Type", "text/html")
            self.send_header("Content-Length", str(len(blob)))
            self.end_headers()
            self.wfile.write(blob)

        def route(self, body):
            fn = ROUTES.get(self.path.split("?")[0])
            if not fn:
                return False
            status, headers, blob = fn(self, body)
            self.send_response(status)
            for k, v in headers:
                self.send_header(k, v)
            if isinstance(blob, list):
                self.send_header("Connection", "close")
                self.end_headers()
                self.close_connection = True
                try:
                    for part in blob:
                        self.wfile.write(part)
                        self.wfile.flush()
                        time.sleep(1)
                except OSError:
                    pass             # the client went: it was stopped
                return True
            self.send_header("Content-Length", str(len(blob)))
            self.end_headers()
            self.wfile.write(blob)
            return True

        def do_GET(self):
            if self.route(b""):
                return
            blob = SERVED.get(self.path)
            if blob is not None:
                self.send_response(200)
                self.send_header("Content-Type", "application/octet-stream")
                self.send_header("Content-Length", str(len(blob)))
                self.end_headers()
                self.wfile.write(blob)
                return

            if self.path.startswith("/old"):      # a redirect
                self.send_response(302)
                self.send_header("Location", "/chunks")
                self.send_header("Content-Length", "0")
                self.end_headers()
                return

            if self.path.startswith("/chunks"):    # chunked encoding
                self.send_response(200)
                self.send_header("Content-Type", "text/html")
                self.send_header("Transfer-Encoding", "chunked")
                self.end_headers()
                for i in range(0, len(PAGE), 7):    # deliberately small pieces
                    part = PAGE[i:i + 7]
                    self.wfile.write(b"%x\r\n" % len(part) + part + b"\r\n")
                self.wfile.write(b"0\r\n\r\n")
                return

            if self.path.startswith("/huge"):
                self.send_response(200)
                self.send_header("Content-Type", "text/html")
                self.send_header("Content-Length", str(len(HUGE_PAGE)))
                self.end_headers()
                self.wfile.write(HUGE_PAGE)
                return

            if self.path.startswith("/links") or self.path.startswith("/second"):
                body = (LINK_PAGE2 if self.path.startswith("/second")
                        else LINK_PAGE)
                self.send_response(200)
                self.send_header("Content-Type", "text/html")
                self.send_header("Content-Length", str(len(body)))
                self.end_headers()
                self.wfile.write(body)
                return

            if self.path.endswith(".png"):
                self.send_response(200)
                self.send_header("Content-Type", "image/png")
                self.send_header("Content-Length", str(len(PNG_IMAGE)))
                self.end_headers()
                self.wfile.write(PNG_IMAGE)
                return

            if self.path.endswith(".jpg") or self.path.endswith(".jpeg"):
                body = (JPEG_GRADIENT if "gradient" in self.path
                        else JPEG_IMAGE)
                self.send_response(200)
                self.send_header("Content-Type", "image/jpeg")
                self.send_header("Content-Length", str(len(body)))
                self.end_headers()
                self.wfile.write(body)
                return

            if self.path.endswith(".bmp"):
                self.send_response(200)
                self.send_header("Content-Type", "image/bmp")
                self.send_header("Content-Length", str(len(BMP_IMAGE)))
                self.end_headers()
                self.wfile.write(BMP_IMAGE)
                return

            if self.path.startswith("/rootca") and CERT_DER_ROOT:
                self.send_response(200)
                self.send_header("Content-Type", "application/octet-stream")
                self.send_header("Content-Length", str(len(CERT_DER_ROOT)))
                self.end_headers()
                self.wfile.write(CERT_DER_ROOT)
                return

            if self.path.startswith("/p384cert") and CERT_DER_P384:
                self.send_response(200)
                self.send_header("Content-Type", "application/octet-stream")
                self.send_header("Content-Length", str(len(CERT_DER_P384)))
                self.end_headers()
                self.wfile.write(CERT_DER_P384)
                return

            if self.path.startswith("/eccert") and CERT_DER_EC:
                self.send_response(200)
                self.send_header("Content-Type", "application/octet-stream")
                self.send_header("Content-Length", str(len(CERT_DER_EC)))
                self.end_headers()
                self.wfile.write(CERT_DER_EC)
                return

            if self.path.endswith(".der") and CERT_DER:
                self.send_response(200)
                self.send_header("Content-Type", "application/octet-stream")
                self.send_header("Content-Length", str(len(CERT_DER)))
                self.end_headers()
                self.wfile.write(CERT_DER)
                return

            body = BIG_PAGE if self.path.startswith("/big") else PAGE
            self.send_response(200)
            self.send_header("Content-Type", "text/html")
            self.send_header("Content-Length", str(len(body)))
            self.end_headers()
            self.wfile.write(body)

        def log_message(self, *args):
            pass

        def handle_one_request(self):
            start = time.monotonic()
            super().handle_one_request()
            # (a connection's end reads an empty line: the request line
            # of the one before is still there, and is no new request)
            if getattr(self, "raw_requestline", b""):
                REQUESTS.append((start, time.monotonic(), self.requestline,
                                 id(self.connection)))

    # a thread for each connection: a browser fetches several things at
    # once, and keeps a connection open for the next
    srv = socketserver.ThreadingTCPServer(("0.0.0.0", 0), Handler)
    srv.daemon_threads = True
    threading.Thread(target=srv.serve_forever, daemon=True).start()
    return srv.server_address[1], srv.shutdown


# Set PTEST_SERIAL_CUT=1 and a wait on the serial port hands back only
# what it is sure of: the port up to the text it waited for (to the end
# of that text's line, for wait_serial_line). Whatever comes after may
# or may not be in the log when the wait looks - the port reaches it a
# byte at a time - so a check that reads past its wait passes on an
# idle machine and fails now and then on a loaded one. Cut, it fails
# every time.
SERIAL_CUT = os.environ.get("PTEST_SERIAL_CUT") == "1"
# ...and where the last such wait was made, for the FAIL that follows
_LAST_WAIT = []


class Qemu:
    def __init__(self, kernel, initrd=None, disk=None, hostfwd_port=None,
                 append=None, ram_mib=None, sata=False, nvme=False,
                 usbkbd=False, usbmouse=False, no_i8042=False,
                 cdrom=None, serial=None, qemu="qemu-system-x86_64",
                 uefi=None, esp=None, disk2=None, audio=None, usbdisk=None,
                 usbhub=False, behind_hub=False, usbnic=False,
                 nic="rtl8139", cpus=None, devices=None, edid=None,
                 cpu_model=None, rawnet=None, slirp=""):
        self.qmp_path = tempfile.mktemp(suffix=".qmp")
        self.dump_path = tempfile.mktemp(suffix=".vga")
        # The kernel is Multiboot 2, which QEMU's -kernel does not load:
        # a test that names it and no disc gets a GRUB disc made for it
        if kernel == KERNEL64 and not cdrom and not uefi and not esp:
            cdrom = boot_disc(append)
            append = None
        if qemu == "qemu-system-i386":
            qemu = "qemu-system-x86_64"
        # The 64-bit kernel needs a processor with long mode, and
        # qemu-system-i386 does not pretend to be one
        cmd = [qemu,
               "-display", "none", "-no-reboot",
               # The screen tells no resolution of its own (no EDID):
               # the desktop then starts in GRUB's mode, SCREEN_W x
               # SCREEN_H, the size every click and every reading in
               # these tests is laid out for. The tests of the panel's
               # own resolution turn it back on with a size of their
               # choosing (edid=).
               # The card is the standard VGA in its usual slot either
               # way - only what it says about the screen differs.
               "-vga", "none", "-device",
               "VGA,addr=02.0,edid=off" if edid is None else
               "VGA,addr=02.0,edid=on,xres=%d,yres=%d%s"
               % (edid[0], edid[1],
                  ",vgamem_mb=%d" % edid[2] if len(edid) > 2 else ""),
               # A fixed RTC date -> a deterministic test of the 'date' command.
               # It has to be later than the moment the test certificates
               # were issued, otherwise TLS will rightly reject them as
               # "not yet valid".
               "-rtc", "base=" + RTC_BASE,
               # The network card in user mode: the gateway 10.0.2.2
               # answers ARP and ICMP echo, so 'ping' can be tested with
               # no network on the host at all
               # rawnet=(ours, theirs): the card on a hub with the user
               # network (DHCP and all, as usual) and a UDP socket of the
               # test's - every frame the system sends reaches the port
               # 'theirs' on the host as well, and a frame sent to the
               # port 'ours' reaches the card as if off the wire
               *(["-netdev", "hubport,id=n0,hubid=0",
                  "-netdev", "user,id=u0",
                  "-netdev", "hubport,id=h1,hubid=0,netdev=u0",
                  "-netdev", "dgram,id=d0,local.type=inet,"
                             "local.host=127.0.0.1,local.port=%d,"
                             "remote.type=inet,remote.host=127.0.0.1,"
                             "remote.port=%d" % rawnet,
                  "-netdev", "hubport,id=h2,hubid=0,netdev=d0"]
                 if rawnet else
                 ["-netdev",
                  "user,id=n0" + (f",hostfwd=tcp::{hostfwd_port}-:"
                                  f"{hostfwd_port}" if hostfwd_port else "")
                  # slirp=",net=192.168.76.0/24": a network of its own,
                  # whose lease cannot be mistaken for the fallback
                  # address (10.0.2.15, QEMU's default network's)
                  + slirp]),
               # The network card: RTL8139 by default, with e1000 and
               # VirtIO available to the tests. The netdev layer chooses
               # the driver, not the network code.
               *(["-device", nic + ",netdev=n0"] if nic else []),
               "-qmp", f"unix:{self.qmp_path},server,nowait"]
        # Under UEFI the firmware takes a good part of QEMU's 128 MiB, and
        # the loader needs the kernel and the initrd in one piece each
        # (boot/efi/efiboot.c): with WebKit's engine in it the initrd no
        # longer found the room. A machine to boot UEFI is bigger.
        if not ram_mib and (uefi or esp):
            ram_mib = 256
        if ram_mib:
            cmd += ["-m", str(ram_mib)]
        if cpu_model:
            # QEMU's default processor lacks RDRAND and RDSEED; "max"
            # has every instruction QEMU can do
            cmd += ["-cpu", cpu_model]
        if cpus:
            # More than one core. The firmware lists them in an ACPI
            # table, and the system wakes them with an INIT-SIPI signal
            cmd += ["-smp", str(cpus)]
        if usbkbd == "hub":
            # The keyboard NOT in the machine's socket but behind a hub
            # plugged into it - a docking station, seen from the
            # machine's side. Everything behind a hub was invisible
            # until the hubs themselves were understood.
            cmd += ["-device", "qemu-xhci,id=xhci",
                    "-device", "usb-hub,id=hub,bus=xhci.0,port=2",
                    "-device", "usb-kbd,bus=xhci.0,port=2.1"]
        elif usbkbd == "xhci":
            # An xHCI controller: the only one newer boards have. It is
            # the same keyboard, only on a different bus - and whether
            # the system sees it the same way is for the test to settle,
            # not for an assumption
            cmd += ["-device", "qemu-xhci,id=xhci",
                    "-device", "usb-kbd,bus=xhci.0"]
        elif usbkbd:
            # A USB keyboard instead of PS/2 - that is what every
            # machine newer than roughly 2010 looks like
            cmd += ["-usb", "-device", "usb-kbd"]
        if usbmouse == "xhci":
            # A pointer on the same bus. Newer laptops have no PS/2
            # port at all, and then this is the only pointer there is.
            if usbkbd != "xhci":
                cmd += ["-device", "qemu-xhci,id=xhci"]
            cmd += ["-device", "usb-mouse,bus=xhci.0"]
        elif usbmouse:
            cmd += ["-usb", "-device", "usb-mouse"]
        if usbnic:
            # The Ethernet card in a docking station: the same slirp
            # network, reached through the USB bus instead of the PCI
            # one. The card speaks RNDIS, which is what nearly every
            # USB Ethernet adapter offers.
            if usbkbd not in ("xhci", "hub") and usbmouse != "xhci":
                cmd += ["-device", "qemu-xhci,id=xhci"]
            cmd += ["-device", "usb-net,bus=xhci.0,netdev=n0"]
        if usbhub:
            # A hub in the socket, and the keyboard behind it. This is
            # what a docking station looks like from the machine's
            # side, and until hubs were understood everything behind
            # one was simply invisible.
            if usbkbd not in ("xhci", "hub") and usbmouse != "xhci":
                cmd += ["-device", "qemu-xhci,id=xhci"]
            if usbkbd != "hub":
                cmd += ["-device", "usb-hub,id=hub,bus=xhci.0,port=2"]
        if usbdisk:
            # A stick in the socket: a file on the host, a disk on the
            # bus. Whatever the system writes to it lands in that file,
            # which is how the test reads the result with somebody
            # else's tools.
            if (usbkbd not in ("xhci", "hub") and usbmouse != "xhci"
                    and not usbhub):
                cmd += ["-device", "qemu-xhci,id=xhci"]
            place = ",bus=xhci.0" + (",port=2.1" if behind_hub else "")
            cmd += ["-drive", "if=none,id=pendrive,format=raw,file=" + usbdisk,
                    "-device", "usb-storage,drive=pendrive" + place]
        if audio:
            # An HD Audio controller with a codec on it, and the sound
            # written to a file instead of a speaker. That file is the
            # whole point: what the machine plays can then be read back
            # here, sample by sample, instead of being taken on trust.
            cmd += ["-audiodev", "wav,id=snd0,path=" + audio,
                    "-device", "intel-hda",
                    "-device", "hda-output,audiodev=snd0"]
        if no_i8042:
            # A machine with no 8042 controller: no PS/2 keyboard and
            # no PS/2 mouse, which is what an ultrabook made in the
            # last few years actually is. Everything has to arrive over
            # USB or not at all.
            cmd += ["-machine", "pc,i8042=off"]
        # A machine started at its text shell from a disc made for it
        # (boot_disc) has its console on the framebuffer: GRUB gives the
        # 64-bit kernel one even when asked for text. Every line it
        # writes also goes to the serial port, so that is where the
        # screen is read from - and a port is opened for it when the
        # test did not ask for one.
        self.text_on_serial = (not cdrom and not esp and not uefi and
                               "nodesktop" in (append or "").split())
        # A port is there in any case: close() reads on it whether the
        # kernel has written its disk back (settle)
        if not serial:
            serial = tempfile.mktemp(suffix=".log")
            self._own_serial = serial
        self.serial_path = serial
        if serial:
            # When the console draws on the framebuffer, there is nothing
            # left to read in the VGA character buffer - we collect the
            # text from the serial port
            cmd += ["-serial", "file:" + serial]
        if uefi:
            # Instead of a BIOS, flash memory with UEFI firmware (OVMF):
            # the code separately (read-only) and separately the
            # variables the firmware writes - hence a copy of the
            # variables file for every run
            code, nvram = uefi
            cmd += ["-drive", "if=pflash,format=raw,unit=0,readonly=on,"
                              "file=" + code,
                    "-drive", "if=pflash,format=raw,unit=1,file=" + nvram]
        if esp:
            # A directory served as a FAT disk: QEMU builds the
            # filesystem out of it as it goes, and the firmware sees
            # exactly what it sees on a stick - an EFI system partition
            # with \\EFI\\BOOT\\BOOTX64.EFI in it. Nothing is loaded from
            # the command line here: whatever the loader does not find
            # by itself, the machine will not get.
            cmd += ["-drive", f"file=fat:rw:{esp},format=raw,media=disk"]
        if cdrom:
            # Booting as from a real board: the kernel is loaded by GRUB
            cmd += ["-cdrom", cdrom, "-boot", "d"]
        elif not esp and not uefi:
            # Under UEFI firmware with no disc and no stick the machine
            # boots off its disk, the way an installed one does - and
            # QEMU refuses -kernel for a 64-bit ELF in any case
            cmd += ["-kernel", kernel]
            if append:
                cmd += ["-append", append]
            if initrd:
                cmd += ["-initrd", initrd]
        if disk and nvme:
            # An NVMe disk: with no controller in between - the device
            # sits straight on PCI Express
            cmd += ["-drive", f"id=nvm0,file={disk},if=none,format=raw",
                    "-device", "nvme,drive=nvm0,serial=threados"]
        elif disk and sata:
            # A disk behind an AHCI controller - that is what every newer board
# looks like
            cmd += ["-device", "ich9-ahci,id=ahci",
                    "-drive", f"id=sata0,file={disk},if=none,format=raw",
                    "-device", "ide-hd,drive=sata0,bus=ahci.0"]
        elif disk:
            cmd += ["-hda", disk]
        if devices:
            # Anything else, word for word. A machine that exists to
            # test one controller says exactly which controller and
            # what hangs off which of its ports; a keyword for every
            # such layout would be a second, worse copy of QEMU's own
            # syntax.
            cmd += list(devices)
        if disk2:
            # A second disk on the same controller, which has to be
            # declared by then - hence the position. A machine with
            # more than one disk is the only place where "which disk"
            # is a question at all, and a test that never asks it is a
            # test that never sees the answer.
            cmd += ["-drive", f"id=sata1,file={disk2},if=none,format=raw",
                    "-device", "ide-hd,drive=sata1,bus=ahci.1"]
        self._start(cmd)

    def _start(self, cmd):
        """QEMU started with 'cmd', and its QMP socket connected"""
        self.proc = subprocess.Popen(
            cmd, stdout=subprocess.DEVNULL, stderr=subprocess.PIPE)

        # Wait until QEMU puts up the QMP socket (the start is sometimes slow)
        sock = socket.socket(socket.AF_UNIX)
        deadline = time.time() + 10
        while True:
            if self.proc.poll() is not None:
                raise RuntimeError("QEMU ended too early:\n"
                                   + self.proc.stderr.read().decode())
            try:
                sock.connect(self.qmp_path)
                break
            except (FileNotFoundError, ConnectionRefusedError):
                if time.time() > deadline:
                    raise
                time.sleep(0.2)
        # A time limit on an answer. Without it a read from the socket
        # waits forever: when QEMU dies or hangs in the middle of a
        # command, the whole test stops for good instead of reporting an
        # error - and there is nobody to wake it from that.
        sock.settimeout(self.QMP_TIMEOUT)
        self.sock = sock
        self.f = sock.makefile("rwb")
        self.f.readline()  # the QMP banner
        self.cmd({"execute": "qmp_capabilities"})
        _LIVE.append(self)

    # The longest command is a screenshot at high resolution -
    # seconds are enough with enormous room to spare
    QMP_TIMEOUT = 60

    def cmd(self, msg):
        self.f.write((json.dumps(msg) + "\n").encode())
        self.f.flush()
        while True:
            try:
                raw = self.f.readline()
            except (socket.timeout, TimeoutError):
                raise RuntimeError(
                    f"QMP did not answer in {self.QMP_TIMEOUT} s to: {msg}")
            if not raw:                  # a closed socket = QEMU died
                raise RuntimeError(f"QEMU disconnected during: {msg}")
            resp = json.loads(raw)
            if "return" in resp or "error" in resp:
                if "error" in resp:
                    raise RuntimeError(f"QMP error: {resp}")
                return resp

    def hmp(self, command):
        return self.cmd({"execute": "human-monitor-command",
                         "arguments": {"command-line": command}})

    def screen(self):
        if getattr(self, "text_on_serial", False):
            # The last twenty-five lines the console wrote - what a text
            # screen would show
            lines = self.serial().replace("\r", "").split("\n")
            return "\n".join(ln.rstrip() for ln in lines[-25:]).rstrip()
        self.hmp(f'pmemsave {VGA_ADDR} {VGA_BYTES} "{self.dump_path}"')
        raw = open(self.dump_path, "rb").read()
        lines = []
        for y in range(25):
            chars = raw[y * 160:(y + 1) * 160:2]
            lines.append(chars.decode("cp437", "replace").rstrip())
        return "\n".join(lines).rstrip()

    def boot_grace(self):
        """What is left of the first minute after a machine started off a
        disc made for it. GRUB and the kernel's own checks take longer
        than QEMU loading a kernel itself used to, the more so with
        several machines at once - and a test written against that faster
        start waits for the same things, only later."""
        return max(0.0, getattr(self, "_boot_until", 0) - time.time())

    def wait_for(self, text, timeout=30):
        """Waits until the given text appears on the VGA screen.

        Thirty seconds, not fifteen: a full run starts four machines at
        once, and four kernels booting on one host take longer than one
        does. The wait is for a THING TO HAPPEN, so waiting longer
        weakens nothing - it only stops a busy host from being reported
        as a broken kernel."""
        deadline = time.time() + timeout + self.boot_grace()
        while time.time() < deadline:
            screen = self.screen()
            if text in screen:
                return screen
            time.sleep(0.3)
        raise RuntimeError(f"timeout: '{text}' never appeared on the screen")

    # The desktop's background where the tests look for it: the aurora
    # of the dark theme, which is what a machine nobody configured has
    DESK_BG = aurora_px(600, 300)

    def welcome_heading(self, text, kind="h1", k=16, screen=None):
        """What the first start shows as its heading where 'text' would
        stand - centred, Inter Bold, in its heading colour - on a panel
        drawn at k/16 of its logical size. Read from a little before
        where the text would begin to a little after it ends, so that
        nothing else on the line (the pointer) is taken for its start."""
        w, h, at = screen = screen or self.screen_raw()
        lw, lh = w * 16 // k, h * 16 // k
        base_name, px_name = WELCOME_HEADINGS[kind]
        px = (welcome_measure(px_name, lw, lh) * k + 8) // 16
        base = welcome_measure(base_name, lw, lh) * k // 16
        wd = ui_text_width(text, px, "interb")
        x0 = max(0, w // 2 - wd // 2 - 8)
        return self.find_ui(x0, min(w, x0 + wd + 16), base, px=px,
                            face="interb", fg=welcome_rgb("C_TEXT"),
                            screen=screen, charset=UiFont.CHARSET + POLISH)

    def wait_welcome_heading(self, text, kind="h1", k=16, timeout=30):
        """Until the first start shows 'text' as its heading"""
        deadline = time.time() + timeout
        while time.time() < deadline:
            try:
                if text in self.welcome_heading(text, kind, k):
                    return True
            except Exception:
                pass
            time.sleep(0.3)
        return False

    def drive_welcome(self, display, login, password, light=False, k=16,
                      timeout=30, style="mac"):
        """Through the first start with the keyboard, from its first
        step: the language and the network as they are, the profile
        given here (the login typed over the one made from the name),
        the light Linen when asked for, and the style: the bar and dock,
        chosen here as a person would choose it, because that is the
        desktop most of these tests find their way about on - or
        style="weave", what the first start comes to by itself. Each
        step's heading is waited for before its keys go: True when all
        were seen."""
        seen = True
        self.sendkey("ret")
        seen &= self.wait_welcome_heading("Connect to a network", k=k,
                                          timeout=timeout)
        self.sendkey("ret")
        seen &= self.wait_welcome_heading("Make it yours", k=k,
                                          timeout=timeout)
        self.type_line(display, enter=False)
        self.sendkey("tab")
        self.type_line(login, enter=False)
        self.sendkey("tab")
        if password:
            self.type_line(password, enter=False)
        self.sendkey("tab")
        if password:
            self.type_line(password, enter=False)
        if light:
            # past the dyes to the light, and one along: Night, Linen
            self.sendkey("tab")
            self.sendkey("tab")
            self.sendkey("right")
        self.sendkey("ret")
        seen &= self.wait_welcome_heading("How should your desktop work?",
                                          k=k, timeout=timeout)
        if style == "mac":
            self.sendkey("left")
            self.sendkey("left")
        self.sendkey("ret")
        seen &= self.wait_welcome_heading("All set, " + display, "done",
                                          k=k, timeout=timeout)
        self.sendkey("ret")
        return seen

    def style(self):
        """The desktop's style as the kernel said it last: "Weave", "Mac",
        "Windows", or "" before there is a desktop"""
        said = re.findall(r"\[desktop\] the (\w+) style", self.serial())
        return said[-1] if said else ""

    def wait_style(self, name, timeout=10):
        """Until the desktop is in that style. A system starts in Weave, so
        what the port has held since the start says nothing"""
        end = time.time() + timeout
        while time.time() < end and self.style() != name:
            time.sleep(0.3)
        return self.style() == name

    def weave_hint(self, w, h, at, k=16):
        """The start of the hint under the sign-in screen's field, over
        Weave's ground: up to the screen's middle, where on the smaller
        ones a thread of the background crosses it"""
        px = (UI_PX * k + 8) // 16
        v = LOOK["NIGHT_GROUND"]
        dark = gfx_mix((0, 0, 0), ((v >> 16) & 255, (v >> 8) & 255, v & 255),
                       90)
        wide = ui_text_width("Tab selects a field; Enter signs in", px,
                             "inter")
        fy = h * 16 // k * 2 // 3 - LOCK_FIELD_H
        return self.find_ui(w // 2 - wide // 2 - 6, w // 2,
                            (fy + LOCK_FIELD_H + 22) * k // 16, px=px,
                            face="inter", fg=(0xD8, 0xD8, 0xDC),
                            under=lambda x, y: dark, screen=(w, h, at))

    @staticmethod
    def loom_up(w, h, at):
        """Is Weave's desktop on the screen: the loom's cloth between its
        left edge and the spool, from top to bottom of it? (Not on the
        first start or the sign-in screen.) Its size is the panel's, so at
        any of the scales"""
        for k in (16, 24, 32):
            x = (LOOK["LOOM_SIDE"] + LOOK["LOOM_PAD"] // 2) * k // 16
            top = h - (LOOK["LOOM_GAP"] + LOOK["LOOM_H"]) * k // 16
            ys = range(top + 16 * k // 16, top + 44 * k // 16, 3)
            for name in ("NIGHT_BAR_TINT", "LINEN_BAR_TINT"):
                v = LOOK[name]
                want = ((v >> 16) & 255, (v >> 8) & 255, v & 255)
                if all(near(at(x, y), want, 10) for y in ys) and \
                        not near(at(x, top - 8 * k // 16), want, 3):
                    return True
        return False

    def wait_desktop(self, timeout=120, ready=None):
        """Waits until the compositor draws the desktop. In graphics mode
        the VGA text buffer (0xB8000) stops being a window onto what can
        be seen, so we look for readiness in pixels rather than in
        text. Fresh disks stop at profile setup; the shared desktop
        fixtures create a known administrator before continuing. (Which
        takes its time - the password is hashed, the home made - on a
        host running four machines at once: two minutes by default, and a test
        does not cut that short - it costs nothing when the desktop is quick.)

        The desktop is there when a place nothing stands on is the bare
        aurora; a test that put something else behind the desktop - a
        wallpaper - says what to look for instead: ready(at, w, h).

        That is the desktop with a bar and a dock, which most tests find
        their way about on. A system comes in Weave (t_weave and the
        other groups of its own start there): the first start is gone
        through with the bar and dock chosen, and a machine that has no
        first start, for want of a disk, is told 'set layout mac'."""
        deadline = time.time() + timeout
        login_sent = False
        style_sent = False
        setup_sent = False
        while time.time() < deadline:
            try:
                w, h, at = self.screen_raw()
                if not setup_sent and w >= 640:
                    # The first start (kernel/welcome.c), the whole
                    # screen - drawn larger on a dense panel, as the
                    # sign-in screen below is
                    for k in (16, 24, 32):
                        if k != 16 and w * 16 // k < 640:
                            continue
                        if "Welcome to ThreadOS" in self.welcome_heading(
                                "Welcome to ThreadOS", "hero", k,
                                screen=(w, h, at)):
                            self.drive_welcome("Test Admin", "admin",
                                               "thread", k=k)
                            setup_sent = True
                            break
                want = aurora_px(600, 300, w, h) if w >= 640 else self.DESK_BG
                if w >= 640 and (ready(at, w, h) if ready else
                                 all(abs(at(600, 300)[i] - want[i]) <= 25
                                     for i in range(3))):
                    self._size = (w, h)
                    return True
                if not login_sent and w >= 640:
                    under = lambda x, y: gfx_mix(
                        (0, 0, 0), aurora_px(x, y, w, h), 90)
                    # The sign-in screen is laid out in logical pixels
                    # and drawn at the panel's: on a dense panel the
                    # hint under the field is one and a half or two
                    # times larger, and lower (k in sixteenths, as in
                    # kernel/desktop.c's P())
                    for k in (16, 24, 32):
                        lw, lh = w * 16 // k, h * 16 // k
                        if k != 16 and lw < 640:
                            continue
                        fy = lh * 2 // 3 - LOCK_FIELD_H
                        hint = self.find_ui(
                            80 * k // 16, w - 80 * k // 16,
                            (fy + LOCK_FIELD_H + 22) * k // 16,
                            px=(UI_PX * k + 8) // 16,
                            fg=(0xD8, 0xD8, 0xDC), under=under,
                            screen=(w, h, at)) or self.weave_hint(w, h, at, k)
                        if "signs in" in hint or "Tab selects" in hint:
                            self.type_line("thread")
                            login_sent = True
                            break
                if not style_sent and self.style() == "Weave" and \
                        self.loom_up(w, h, at):
                    self.sudo("set layout mac")
                    style_sent = True
            except Exception:
                pass
            time.sleep(0.3)
        raise RuntimeError("timeout: the desktop never appeared")

    def sendkey(self, key):
        self.hmp(f"sendkey {key}")
        time.sleep(0.1)

    def mouse_move(self, dx, dy):
        """A PS/2 mouse carries only small deltas in one packet, so we
        split larger jumps into steps - otherwise the cursor lands
        somewhere other than where the test wanted."""
        while dx or dy:
            sx = max(-100, min(100, dx))
            sy = max(-100, min(100, dy))
            self.cmd({"execute": "input-send-event", "arguments": {"events": [
                {"type": "rel", "data": {"axis": "x", "value": sx}},
                {"type": "rel", "data": {"axis": "y", "value": sy}}]}})
            dx -= sx
            dy -= sy
            time.sleep(0.05)
        time.sleep(0.15)

    def mouse_home(self):
        """Pushes the cursor into the top left corner (the compositor holds
        it within the screen's bounds) and zeroes the tracked position -
        a calibration before clicking on particular places. The push is
        as long as the screen is wide and tall: from the middle of a
        1920x1080 panel, 800 to the left is not the edge."""
        w, h = self.size()
        self.mouse_move(-max(w, 800), -max(h, 600))
        self.mx, self.my = 0, 0

    def mouse_button(self, down, button="left"):
        """Says the button's state twice, the second time once the hold
        is over. QEMU's PS/2 mouse puts a packet in a queue of sixteen
        bytes only when there is room in it: when the guest has not
        read the last moves yet - a busy host leaves it waiting - the
        press makes no packet, the release that follows clears the
        state, and the click never happened. Said again, the state
        goes out with the first packet there is room for (the system
        counts a press by its change, so a second 'down' is not a
        second click)."""
        event = {"execute": "input-send-event", "arguments": {"events": [
            {"type": "btn", "data": {"button": button, "down": down}}]}}
        self.cmd(event)
        time.sleep(0.2)
        self.cmd(event)

    def mouse_wheel(self, notches=1):
        """Turns the wheel. Positive is away from the person, which is
        what two fingers sliding UP a touchpad send. QEMU's PS/2 mouse
        only sends this once the guest has asked for the IntelliMouse
        packet, so a test that sees it has proved the asking worked."""
        button = "wheel-up" if notches > 0 else "wheel-down"
        for _ in range(abs(notches)):
            self.cmd({"execute": "input-send-event", "arguments": {"events": [
                {"type": "btn", "data": {"button": button, "down": True}}]}})
            self.cmd({"execute": "input-send-event", "arguments": {"events": [
                {"type": "btn", "data": {"button": button, "down": False}}]}})
            time.sleep(0.15)
        time.sleep(0.3)

    # Tracking the cursor's position (the desktop starts in the middle of
# 320x200)
    mx, my = 160, 100

    def mouse_goto(self, tx, ty):
        self.mouse_move(tx - self.mx, ty - self.my)
        self.mx, self.my = tx, ty

    def mouse_click(self):
        self.mouse_button(True)
        self.mouse_button(False)

    def double_click(self):
        """Two clicks close enough together to be one double click. The
        desktop counts them within 0.6 s and Files within 0.5 s, and two
        mouse_click()s spend 0.8 s - on a busy host the second can come
        too late. Each state still lasts a few frames, so that the
        desktop, which looks at the buttons once a frame, sees it."""
        for down in (True, False, True, False):
            self.cmd({"execute": "input-send-event", "arguments": {"events": [
                {"type": "btn", "data": {"button": "left", "down": down}}]}})
            time.sleep(0.12)
        time.sleep(0.2)

    def mouse_right_click(self):
        self.mouse_button(True, "right")
        self.mouse_button(False, "right")

    def screen_pixels(self):
        """A screenshot (QMP screendump) -> (scale_x, scale_y, a pixel
        function in framebuffer coordinates 320x200). QEMU doubles mode
        13h when displaying it, hence the scaling."""
        ppm = tempfile.mktemp(suffix=".ppm")
        self.cmd({"execute": "screendump", "arguments": {"filename": ppm}})
        data = open(ppm, "rb").read()
        os.unlink(ppm)
        idx, fields = 2, []
        while len(fields) < 3:
            while data[idx] in b" \t\n\r":
                idx += 1
            s = idx
            while data[idx] not in b" \t\n\r":
                idx += 1
            fields.append(int(data[s:idx]))
        idx += 1
        w, h, _ = fields
        px = data[idx:]
        sx, sy = w // VIDEO_W, h // VIDEO_H

        def at(fx, fy):
            x, y = fx * sx + 1, fy * sy + 1
            o = (y * w + x) * 3
            return (px[o], px[o + 1], px[o + 2])
        return sx, sy, at

    # --- the desktop, the way a person uses it -----------------------

    def click(self, x, y):
        """The pointer first, and the button only once it is there: the
        desktop decides what a press is by where the pointer is on the
        frame the button goes down, and a move and a press sent in one
        breath can land in one frame with the press first."""
        self.mouse_goto(x, y)
        time.sleep(0.4)
        self.mouse_click()

    def click_desktop(self):
        """A click on the bare desktop, where no window and no tile ever
        stands in these tests: nobody has the focus then, and the keys
        go to the kernel's shell"""
        self.click(self.size()[0] - 8, 34)
        time.sleep(0.3)

    def reveal_bar(self, x=None):
        """The bar hides after three seconds nobody uses it, and the
        pointer at the top edge brings it back - for as long as it
        stays there (bar_visible() in kernel/desktop.c). The pointer is
        left at (x, 1): the middle of the bar by default, where nothing
        a test reads is drawn."""
        if x is None:
            x = self.size()[0] // 2
        self.mouse_goto(x, 1)
        # A frame or two for the compositor to draw it again
        time.sleep(0.5)

    # The shortcuts on a desktop nobody rearranged, in the order
    # desktop_icon_default_rect() lays them out in kernel/desktop.c
    SHORTCUTS = ("Home", "Files", "Trash")

    def open_shortcut(self, name):
        """A double click on one of the desktop's shortcuts - Home opens
        the account's home in Files, Files its Desktop folder, Trash its
        Trash - where a desktop nobody rearranged has it, and with no
        window over it"""
        i = self.SHORTCUTS.index(name)
        self.mouse_goto(10 + i * 88 + 38, BAR_H + 8 + 34)
        time.sleep(0.4)
        self.double_click()

    def open_menu(self):
        """A click on the mark at the left end of the bar"""
        self.mouse_goto(LOGO_XY[0], 1)
        time.sleep(0.3)
        self.click(*LOGO_XY)
        time.sleep(0.6)

    # The size of the screen the desktop draws on: what the loader set
    # (SCREEN_W x SCREEN_H in QEMU, unless the test gave the screen an
    # EDID). Measured the first time something is placed by it.
    _size = None

    def size(self):
        if not self._size:
            w, h, _ = self.screen_raw()
            if w >= 640:
                self._size = (w, h)
        return self._size or (SCREEN_W, SCREEN_H)

    def _wh(self, kw):
        w, h = self.size()
        kw.setdefault("w", w)
        kw.setdefault("h", h)
        return kw

    # How many application windows the dock holds. Tests that open or
    # close windows some other way update this count themselves.
    n_win = 0

    def launch_menu(self, name):
        """Starts a program from the menu, by the name it runs under - in
        the second column when the menu has two and it stands there"""
        self.open_menu()
        h = self.size()[1]
        room = _bar_room(h=h)
        self.click(MENU_X0 + menu_x(name, room) + 60,
                   menu_y(name, top=menu_top(h=h), room=room))
        self.n_win += 1

    def launch_dock(self, k, n_w=None, **kw):
        """Starts the k-th program in the dock, or the one by that name.
        Where its tile is depends on how many windows the dock holds as
        well (n_w, by default what this object has counted) - the dock is
        as wide as what is in it."""
        if isinstance(k, str):
            k = dock_index(k)
        self.click(*dock_tile(k, n_w=self.n_win if n_w is None else n_w,
                              **self._wh(kw)))
        self.n_win += 1

    def dock_windows(self, want=None, n_l=DOCK_N):
        """How many window tiles the dock holds, read off the screen:
        every window's tile has a dot under it, and the dock is as wide
        as what is in it - so for the right count, and only for it,
        there is a dot under every place the layout gives a window."""
        _, _, at = self.screen_raw()
        t = theme("dark")
        for n in range(MAX_DOCK_WINDOWS, 0, -1):
            g = dock_geom(n_l=n_l, n_w=n, want=want, **self._wh({}))
            ok = True
            for j in range(n):
                tx, ty = g["tiles"][n_l + j]
                p = at(tx + g["tile"] // 2, ty + g["tile"] + 1 + DOCK_DOT // 2)
                if not (near(p, t["dot"], 60) or near(p, t["accent"], 60)):
                    ok = False
                    break
            if ok:
                return n
        return 0

    def dock_focus(self, n_w, n_l=DOCK_N, want=None):
        """Which window's tile has the accent dot under it - the window
        with the focus, counted among the windows on this desktop; -1
        when none has"""
        _, _, at = self.screen_raw()
        g = dock_geom(n_l=n_l, n_w=n_w, want=want, **self._wh({}))
        acc = theme("dark")["accent"]
        for j in range(n_w):
            tx, ty = g["tiles"][n_l + j]
            if near(at(tx + g["tile"] // 2,
                       ty + g["tile"] + 1 + DOCK_DOT // 2), acc, 50):
                return j
        return -1

    def read_hint(self, top):
        """The hint whose box has its top edge at 'top': the box is found
        by its colour - the longest run of it across the screen - and
        the text read from where the desktop puts it, eight pixels into
        the box"""
        w, _, at = self.screen_raw()
        t = theme("dark")
        y = top + 3                       # above the letters
        best, run = (0, 0), 0
        for x in range(w + 1):
            if x < w and near(at(x, y), t["hint_bg"], 12):
                run += 1
                if run > best[0]:
                    best = (run, x - run + 1)
            else:
                run = 0
        if best[0] < 20:
            return ""
        x0 = best[1] - 1                  # the box's edge, under its line
        return self.read_ui(x0 + 8, ui_baseline_in(top, HINT_H),
                            width=best[0], fg=t["hint_text"])

    def dock_hint(self, k, n_l=DOCK_N, n_w=0, want=None):
        """Points at the k-th tile and reads the name that comes up over
        it"""
        g = dock_geom(n_l=n_l, n_w=n_w, want=want, **self._wh({}))
        tx, ty = g["tiles"][k]
        cx = tx + g["tile"] // 2
        self.mouse_goto(cx, ty + 5)
        time.sleep(1.5)
        return self.read_hint(g["y"] - 6 - HINT_H)

    def is_background(self, x, y, tol=6, dark=True):
        """Is (x, y) the bare aurora - no window, no shadow over it?"""
        w, h, at = self.screen_raw()
        return near(at(x, y), aurora_px(x, y, w, h, dark=dark), tol)

    def wait_background(self, x, y, tol=6, timeout=4, dark=True):
        w, h = self.size()
        return self.wait_pixel(x, y, aurora_px(x, y, w, h, dark=dark), tol,
                               timeout)

    def has_focus(self, wx, wy):
        """Does the window at (wx, wy) have the focus? Its close light is
        red then, and grey when it has not - so the pointer must not be
        over the lights when this is asked."""
        _, _, at = self.screen_raw()
        return near(at(*light_xy(wx, wy, 0)), rgb(LIGHT_CLOSE), 30)

    def wait_focus(self, wx, wy, want=True, timeout=4):
        deadline = time.time() + timeout
        while time.time() < deadline:
            if self.has_focus(wx, wy) == want:
                return True
            time.sleep(0.2)
        return False

    def wait_pixel(self, x, y, want, tol=40, timeout=4):
        """Waits until the pixel (x,y) reaches the colour 'want' (with a
        tolerance). It removes flakiness: the hi-res compositor refreshes
        more slowly than events arrive. Returns True/False."""
        deadline = time.time() + timeout
        while time.time() < deadline:
            _, _, at = self.screen_raw()
            p = at(x, y)
            if all(abs(p[i] - want[i]) <= tol for i in range(3)):
                return True
            time.sleep(0.2)
        return False

    def screen_raw(self):
        """A screenshot in native coordinates (with no scaling) -
        (width, height, a pixel function). For the VESA modes."""
        ppm = tempfile.mktemp(suffix=".ppm")
        self.cmd({"execute": "screendump", "arguments": {"filename": ppm}})
        data = open(ppm, "rb").read()
        os.unlink(ppm)
        idx, fields = 2, []
        while len(fields) < 3:
            while data[idx] in b" \t\n\r":
                idx += 1
            s = idx
            while data[idx] not in b" \t\n\r":
                idx += 1
            fields.append(int(data[s:idx]))
        idx += 1
        w, h, _ = fields
        px = data[idx:]
        self._last_pixels = px

        def at(x, y):
            o = (y * w + x) * 3
            return (px[o], px[o + 1], px[o + 2])
        return w, h, at


    def read_ui(self, x, baseline, width=320, charset=None, px=None,
                face="sans", under=None, fg=None, screen=None, colours=None):
        """Text the desktop drew in its TrueType lettering, starting at
        pen position x on the given baseline - what the kernel's
        ui_text() would have been called with.

        Read one glyph at a time, the way the kernel drew it: at the pen,
        every character is tried - its FreeType glyph mixed with the
        background exactly as the kernel mixes - and the one that best
        explains the pixels between this pen position and the next is
        taken; then the pen moves on by that character's advance. What
        has been read so far is painted into the expectation, so a glyph
        that leans into its neighbour does not count against it. The
        text ends where nothing but background follows.

        The background is the commonest colour in the band and the text
        colour the one furthest from it - a fully covered pixel is
        exactly the text colour, so the extreme is the right one.

        'px' and 'face' say which lettering: the bar, the titles and the
        menu are a size up from the rest, and titles are bold. 'under',
        when given, says what lies under the text pixel by pixel - glass
        is not one colour, and text on it is mixed with what is really
        there. 'fg' is the text's colour when it is known - a short
        text, a single '3', may not have two pixels wholly covered to
        learn it from. 'screen' is a (w, h, at) already taken, for
        reading many things off one picture. 'colours', when fg is not
        known, are the colours the text may be in: the one the inkiest
        pixel lies on the way to is taken."""
        font = UiFont.shared(px, face)
        w, h, at = screen or self.screen_raw()
        top, bot = baseline - font.ascent, baseline + font.descent
        x1 = min(w, x + width)
        if x < 0 or top < 0 or bot > h or x1 <= x:
            return ""
        # The colours come from the beginning of the band only: text
        # starts at the pen, while what stands further right - the
        # buttons of a title bar, a red close among them - is not text
        # and must not be taken for its colour
        counts = {}
        for yy in range(top, bot):
            for xx in range(x, min(x1, x + 120)):
                p = at(xx, yy)
                counts[p] = counts.get(p, 0) + 1
        bg = max(counts, key=counts.get)
        far = [(sum(abs(a - b) for a, b in zip(p, bg)), p)
               for p, c in counts.items() if c >= 2]
        if not far or max(far)[0] < 60:
            return ""                       # nothing but background
        if not fg and colours:
            fg = ui_text_colour(bg, max(far)[1], colours)
        fg = fg or max(far)[1]

        # The band once, as rows of tuples: everything below reads it
        # thousands of times
        # A few pixels to the left as well: a glyph may start before
        # the pen (DejaVu's 'T' does, by a pixel)
        bx = max(0, x - 4)
        band = [[at(xx, yy) for xx in range(bx, x1)] for yy in range(top, bot)]
        if under:
            painted = [[under(xx, yy) for xx in range(bx, x1)]
                       for yy in range(top, bot)]
        else:
            painted = [[bg] * (x1 - bx) for _ in range(bot - top)]
        chars = charset or UiFont.CHARSET
        pen = x << 6
        out = []
        blanks = 0
        while True:
            gx = (pen + 32) >> 6
            if gx >= x1:
                break
            # Strictly first; if nothing fits, once more without holding
            # the background past a letter's advance against it
            for relax in (False, True):
                best = None
                for ch in chars:
                    adv, left, gtop, gw, gh, a = font.glyph(ch)
                    nx = (pen + adv + 32) >> 6
                    x_lo = min(gx, gx + left)
                    x_hi = max(nx, gx + left + gw)
                    if x_hi > x1 or x_hi <= x_lo or x_lo < bx:
                        continue
                    err = 0
                    gy0 = baseline - gtop - top      # the glyph's first row, in the band
                    for r in range(bot - top):
                        prow, brow = painted[r], band[r]
                        gr = r - gy0
                        inside = 0 <= gr < gh
                        for xx in range(x_lo, x_hi):
                            exp = prow[xx - bx]
                            v = 0
                            if inside:
                                k = xx - gx - left
                                if 0 <= k < gw:
                                    v = a[gr * gw + k]
                                    if v:
                                        exp = ui_mix(fg, exp, v)
                            # Past the advance, where the next letter begins
                            # (an f leans into the o after it): on a second
                            # try only the candidate's own ink is held
                            # against the screen
                            if relax and xx >= nx and not v:
                                continue
                            got = brow[xx - bx]
                            err += (abs(exp[0] - got[0]) + abs(exp[1] - got[1])
                                    + abs(exp[2] - got[2]))
                            if best is not None and err > best[0] * (x_hi - x_lo) * (bot - top):
                                break
                        if best is not None and err > best[0] * (x_hi - x_lo) * (bot - top):
                            break
                    score = err / ((x_hi - x_lo) * (bot - top))
                    if best is None or score < best[0]:
                        best = (score, ch, adv, left, gtop, gw, gh, a)
                if best is not None and best[0] <= 12:
                    break
            if best is None or best[0] > 12:
                break
            score, ch, adv, left, gtop, gw, gh, a = best
            if ch == " ":
                blanks += 1
                if blanks > 2:
                    break
            else:
                blanks = 0
            gy0 = baseline - gtop - top
            for r in range(gh):
                for k in range(gw):
                    v = a[r * gw + k]
                    rr, cc = gy0 + r, gx + left + k - bx
                    if v and 0 <= rr < bot - top and 0 <= cc < x1 - bx:
                        painted[rr][cc] = ui_mix(fg, painted[rr][cc], v)
            out.append(ch)
            pen += adv
        return "".join(out).rstrip()

    def find_ui(self, x0, x1, baseline, charset=None, px=None, face="sans",
                under=None, fg=None, screen=None, colours=None):
        """Text whose start is not known - a title centred in its bar,
        the clock set against the end of the bar: the first column
        between x0 and x1 where anything stands out from the background
        is where the ink begins, and the pen is a pixel or two either
        side of it. Each of those is read and the longest reading wins."""
        font = UiFont.shared(px, face)
        w, h, at = screen = screen or self.screen_raw()
        top, bot = baseline - font.ascent, baseline + font.descent
        x1 = min(x1, w)
        if top < 0 or bot > h or x1 <= x0:
            return ""
        counts = {}
        for yy in range(top, bot):
            for xx in range(x0, x1):
                p = at(xx, yy)
                counts[p] = counts.get(p, 0) + 1
        bg = max(counts, key=counts.get)
        # The ground the ink stands out from: what lies under the text,
        # when that is known (an aurora is not one colour), otherwise
        # the band's commonest colour
        ground = under or (lambda xx, yy: bg)
        start = None
        for xx in range(x0, x1):
            if any(sum(abs(a - b) for a, b in zip(at(xx, yy), ground(xx, yy)))
                   > 90 for yy in range(top, bot)):
                start = xx
                break
        if start is None:
            return ""
        best = ""
        # A glyph may begin well right of its pen - a '1' in large type
        # by a sixth of the size - so the pen is looked for further left
        reach = 2 + font.px // 6
        for pen in range(start - reach, start + 2):
            got = self.read_ui(pen, baseline, width=x1 - pen,
                               charset=charset, px=px, face=face,
                               under=under, fg=fg, screen=screen,
                               colours=colours).lstrip()
            # A pen too far left reads a space first, and then the text
            # a little off - a reading that has to start with a space is
            # not where the text starts
            if len(got) > len(best):
                best = got
        return best

    def gset_heading(self, cx, cy, dark=True, screen=None):
        """The name of the open section, in bold over its pane"""
        return self.read_ui(cx + GSET_PANE_X, cy + GSET_HEAD_BASE, 200,
                            px=16, face="bold",
                            fg=theme("dark" if dark else "light")["app_text"],
                            screen=screen)

    def gset_side(self, cx, cy, i, chosen=False, dark=True, screen=None):
        """Section i's name down the left: on the accent when open"""
        t = theme("dark" if dark else "light")
        top = GSET_SIDE_Y0 + i * GSET_SIDE_H
        return self.read_ui(cx + GSET_SIDE_TEXT_X,
                            cy + ui_font_baseline_in(UD_PX, top, GSET_SIDE_H),
                            GSET_SIDE_W - GSET_SIDE_TEXT_X - 4, px=UD_PX,
                            fg=t["accent_text" if chosen else "app_text"],
                            screen=screen)

    def gset_info(self, cx, cy, i, dark=True, screen=None):
        """Line i of a section of figures (Network, About): its value"""
        top = GSET_PANE_Y0 + i * GSET_INFO_H
        return self.read_ui(cx + GSET_PANE_X + GSET_INFO_X,
                            cy + ui_font_baseline_in(UD_PX, top, GSET_INFO_H),
                            GSET_W - GSET_PANE_X - GSET_INFO_X - 8, px=UD_PX,
                            fg=theme("dark" if dark else "light")["app_text"],
                            screen=screen)

    def gset_asks(self, cx, cy, cw=None, ch=None, screen=None):
        """The title of the password panel over the settings window, ''
        when there is none"""
        cw, ch = cw or GSET_W, ch or GSET_H
        px = GSET_PANE_X + (cw - GSET_PANE_X - GSET_PASS_W) // 2 - 10
        py = (ch - GSET_PASS_H) // 2
        return self.read_ui(cx + px + 14, cy + py + 24, GSET_PASS_W - 20,
                            px=UD_PX, face="bold",
                            fg=theme("dark")["app_text"], screen=screen)

    def gset_field_text(self, cx, cy, row, screen=None):
        """What a field of the open section holds"""
        top = gset_ctrl_y(row)
        return self.read_ui(cx + GSET_PANE_X + 8,
                            cy + ui_font_baseline_in(UD_PX, top, GSET_CHIP_H),
                            GSET_FIELD_W - 12, px=UD_PX,
                            fg=theme("dark")["app_text"], screen=screen)

    def gset_status(self, cx, cy, ch=None, screen=None):
        """What became of the last change, at the bottom of the pane: in
        bold, in whichever colour it says it in"""
        t = theme("dark")
        return self.read_ui(cx + GSET_PANE_X, cy + (ch or GSET_H) - GSET_NOTE_DY,
                            GSET_W - GSET_PANE_X - 8, px=UD_PX, face="bold",
                            colours=[t["app_good"], t["app_danger"],
                                     t["app_dim"]], screen=screen)

    def gclock_time(self, cx, cy, dark=True, screen=None):
        """The 'HH:MM:SS' on the clock whose content starts at (cx, cy):
        bold, centred in its band"""
        t = theme("dark" if dark else "light")
        base = cy + ui_font_baseline_in(GCLOCK_PX, GCLOCK_TIME_Y,
                                        GCLOCK_TIME_H)
        return self.find_ui(cx, cx + GCLOCK_W, base, charset="0123456789:",
                            px=GCLOCK_PX, face="bold", fg=t["app_text"],
                            screen=screen)

    def gfiles_rows(self, cx, cy, cw=None, ch=None, dark=True, screen=None,
                    charset=None):
        """The file manager's list as it stands: (name, size, picked) per
        row. A folder's name is bold, a file's plain, and its size - or
        the word 'folder' - is set against the right edge; the picked
        row wears the accent with its text on it."""
        t = theme("dark" if dark else "light")
        w, h, at = scr = screen or self.screen_raw()
        cw, ch = cw or GFILES_W, ch or GFILES_H
        out = []
        r = 0
        while GFILES_ROW_Y0 + (r + 1) * GFILES_ROW_H <= ch - GFILES_FOOT_H:
            y = GFILES_ROW_Y0 + r * GFILES_ROW_H
            picked = near(at(cx + GFILES_LIST_X + 8, cy + gfiles_row_y(r)),
                          t["accent"], 6)
            base = cy + ui_font_baseline_in(UD_PX, y, GFILES_ROW_H)
            ink = t["accent_text" if picked else "app_text"]
            name = ""
            for face in ("sans", "bold"):
                got = self.read_ui(cx + GFILES_NAME_X, base, 200, px=UD_PX,
                                   face=face, fg=ink, screen=scr,
                                   charset=charset)
                if len(got) > len(name):
                    name = got
            if not name:
                break
            size = self.find_ui(cx + cw - 110, cx + cw - 6, base, px=UD_PX,
                                fg=t["accent_text" if picked else "app_dim"],
                                screen=scr)
            out.append((name, size, picked))
            r += 1
        return out

    def gfiles_tree(self, cx, cy, ch=None, dark=True, screen=None):
        """The file manager's folder tree as it stands: (depth, name,
        here) per line - 'here' is the folder the list shows, which
        wears the accent with its name in bold on it. The depth is
        found from where the name starts."""
        t = theme("dark" if dark else "light")
        w, h, at = scr = screen or self.screen_raw()
        ch = ch or GFILES_H
        out = []
        i = 0
        while GFILES_TREE_Y0 + (i + 1) * GFILES_TREE_ROW_H <= ch - GFILES_FOOT_H:
            y = GFILES_TREE_Y0 + i * GFILES_TREE_ROW_H
            here = near(at(cx + 5, cy + gfiles_tree_y(i)), t["accent"], 6)
            base = cy + ui_font_baseline_in(11, y, GFILES_TREE_ROW_H)
            ink = t["accent_text" if here else "app_text"]
            # The folder's small picture says how far in it is: the
            # first depth whose picture is there, from the left (a row
            # below the arrow, which shares its colour on the accent)
            icon = t["accent_text"] if here else (0x5A, 0xB4, 0xF5)
            depth = None
            for d in range(8):
                x = cx + 8 + d * GFILES_TREE_STEP + 17
                if x >= cx + GFILES_TREE_W:
                    break
                if near(at(x, cy + y + 13), icon, 30):
                    depth = d
                    break
            if depth is None:
                break
            x = cx + gfiles_tree_name_x(depth)
            name = self.read_ui(x, base, cx + GFILES_TREE_W - x, px=11,
                                face="bold" if here else "sans", fg=ink,
                                screen=scr)
            out.append((depth, name, here))
            i += 1
        return out

    def gfiles_clipboard(self, cx, cy, dark=True):
        """What the file manager says is waiting to be pasted, right of
        its tools"""
        t = theme("dark" if dark else "light")
        x = 10 + sum(w + GFILES_TOOL_GAP for _, w in GFILES_TOOLS) + 6
        base = cy + ui_font_baseline_in(11, GFILES_HEAD_H + 1,
                                        GFILES_TOOL_H - 1)
        return self.read_ui(cx + x, base, GFILES_W - x - 4, px=11,
                            fg=t["app_dim"])

    def gfiles_heading(self, cx, cy, dark=True):
        """Where the file manager is: the bold heading at its top left"""
        t = theme("dark" if dark else "light")
        return self.read_ui(cx + 12, cy + ui_font_baseline_in(
            13, 0, GFILES_HEAD_H), 150, px=13, face="bold", fg=t["app_text"])

    def ug_pick_read(self, cx, cy, ch, dark=True):
        """The picker of a program built on the kit: (its title, the
        names on its list)"""
        t = theme("dark" if dark else "light")
        p = ug_pick(ch)
        w, h, at = scr = self.screen_raw()
        title = self.read_ui(cx + 22, cy + p["title"], 300, px=UD_PX,
                             face="bold", fg=t["app_text"], screen=scr)
        names = []
        for r in range(UG_PICK_ROWS):
            chosen = near(at(cx + 24, cy + p["row_y"](r)), t["accent"], 6)
            base = cy + ui_font_baseline_in(UD_PX, p["list_y"] + r * UG_ROW,
                                            UG_ROW)
            names.append(self.read_ui(
                cx + 26, base, 300, px=UD_PX, screen=scr,
                fg=t["accent_text" if chosen else "app_text"]))
        return title, names

    def ug_question(self, cx, cy, ch, dark=True):
        """The question a program built on the kit is asking - the bold
        line at the top of its panel"""
        t = theme("dark" if dark else "light")
        return self.read_ui(cx + 22, cy + ug_modal(ch)["title"], 300,
                            px=UD_PX, face="bold", fg=t["app_text"])

    def gfiles_status(self, cx, cy, ch=None, dark=True):
        """The status line along the bottom of the file manager"""
        t = theme("dark" if dark else "light")
        base = cy + ui_font_baseline_in(11, (ch or GFILES_H) - GFILES_FOOT_H,
                                        GFILES_FOOT_H)
        return self.read_ui_lines(cx + 8, cx + GFILES_W - 4, [base], px=11,
                                  colours=[t["app_text"], t["app_dim"],
                                           t["accent"]])

    def gimg_status(self, cx, cy, cw, ch, dark=True):
        """What the picture viewer's status line says"""
        t = theme("dark" if dark else "light")
        base = cy + ui_font_baseline_in(GIMG_STATUS_PX, ch - GIMG_STATUS_H,
                                        GIMG_STATUS_H)
        return self.read_ui(cx + 8, base, cw - 12, px=GIMG_STATUS_PX,
                            fg=t["app_text"])

    def term_rows(self, cx, cy, cols=TERM_COLS, rows=TERM_ROWS,
                  screen=None):
        """The terminal whose content starts at (cx, cy), a line per row"""
        return self.read_cells(cx + TERM_PAD, cy + TERM_PAD, cols, rows,
                               cell=TERM_CELL, row_h=TERM_ROW_H,
                               base=TERM_BASE, px=TERM_PX, face="mono",
                               screen=screen)

    _cell_masks = {}

    def read_cells(self, ox, oy, cols, rows, cell=8, row_h=16, base=12,
                   px=12, face="mono", screen=None, extra=""):
        """Text on a grid of cells - a terminal's, drawn with ud_cells():
        every character's pen at the left edge of its cell, the baseline
        'base' below the top of its row. One line per row, trailing
        blanks dropped.

        Each cell is read on its own, so text in any colour on any
        ground - a selection's accent, the prompt's green - reads the
        same: the ground is the cell's commonest colour, the ink its
        inkiest pixel, and how far every pixel is from one towards the
        other is held up against each character's FreeType coverage,
        placed where the kernel places it. The two bottom rows of a
        cell are left out, and its last column: that is where a cursor
        is drawn - under a letter, or between two - where no letter
        reaches."""
        w, h, at = screen or self.screen_raw()
        key = (cell, row_h, base, px, face, extra)
        if key not in Qemu._cell_masks:
            font = UiFont.shared(px, face)
            masks = {}
            for ch in [chr(c) for c in range(33, 127)] + list(extra):
                adv, left, top, gw, gh, a = font.glyph(ch)
                m = [0] * ((cell - 1) * (row_h - 2))
                for r in range(gh):
                    yy = base - top + r
                    if not 0 <= yy < row_h - 2:
                        continue
                    for k in range(gw):
                        xx = left + k
                        if 0 <= xx < cell - 1:
                            m[yy * (cell - 1) + xx] = a[r * gw + k]
                masks[ch] = m
            Qemu._cell_masks[key] = masks
        masks = Qemu._cell_masks[key]
        out = []
        for r in range(rows):
            line = ""
            for c in range(cols):
                x0, y0 = ox + c * cell, oy + r * row_h
                if x0 + cell > w or y0 + row_h > h:
                    line += " "
                    continue
                p = [at(x0 + i, y0 + j) for j in range(row_h - 2)
                     for i in range(cell - 1)]
                counts = {}
                for v in p:
                    counts[v] = counts.get(v, 0) + 1
                bg = max(counts, key=counts.get)
                far = max(p, key=lambda v: sum(abs(a - b)
                                               for a, b in zip(v, bg)))
                d = [far[i] - bg[i] for i in range(3)]
                n2 = sum(v * v for v in d)
                if sum(abs(v) for v in d) < 60 or not n2:
                    line += " "
                    continue
                cov = [max(0, min(255, 255 * sum((v[i] - bg[i]) * d[i]
                                                  for i in range(3)) // n2))
                       for v in p]
                best, best_err = "?", None
                for ch, m in masks.items():
                    err = sum(abs(a - b) for a, b in zip(cov, m))
                    if best_err is None or err < best_err:
                        best, best_err = ch, err
                line += best
            out.append(line.rstrip())
        return out

    def read_ui_lines(self, x0, x1, baselines, px=None,
                      faces=("sans", "bold"), screen=None, gap=14,
                      colours=None, charset=None):
        """A page of TrueType text - what a program wrote into its
        window through user/udraw.h - one line per baseline, the lines
        joined with newlines.

        A line is not one piece of text: a name and a size in a column
        further right, a label and its value. So each line is cut where
        the ink stops for 'gap' pixels or more, every piece is read on
        its own - from where its ink starts, and in its own colour,
        since a line may be text with a quieter number after it - and
        the pieces are joined with a space. A piece is tried in each of
        'faces' - a heading is bold - and the longest reading wins."""
        w, h, at = screen = screen or self.screen_raw()
        font = UiFont.shared(px, faces[0])
        x1 = min(x1, w)
        lines = []
        for base in baselines:
            top, bot = base - font.ascent, base + font.descent
            if top < 0 or bot > h:
                lines.append("")
                continue
            counts = {}
            for yy in range(top, bot):
                for xx in range(x0, x1):
                    p = at(xx, yy)
                    counts[p] = counts.get(p, 0) + 1
            bg = max(counts, key=counts.get)
            ink = [any(sum(abs(a - b) for a, b in zip(at(xx, yy), bg)) > 40
                       for yy in range(top, bot)) for xx in range(x0, x1)]
            pieces, start, last = [], None, None
            for i, on in enumerate(ink):
                if on:
                    if start is None:
                        start = i
                    elif i - last > gap:
                        pieces.append((start, last))
                        start = i
                    last = i
            if start is not None:
                pieces.append((start, last))
            words = []
            for a, b in pieces:
                got = ""
                for f in faces:
                    one = self.find_ui(x0 + a, x0 + b + 8, base, px=px,
                                       face=f, screen=screen, colours=colours,
                                       charset=charset)
                    if len(one) > len(got):
                        got = one
                if got:
                    words.append(got)
            lines.append(" ".join(words))
        return "\n".join(lines)

    def read_page(self, x0, y0, x1, y1, px, fg, want=None, screen=None):
        """A line of text a web page put somewhere in this box, whose
        baseline is not known. litehtml places every word on its own, at
        a whole pixel, so a line is not one run of the pen: it is read a
        word at a time, the words being the runs of ink with more than a
        few pixels of ground between them. Every baseline in the box is
        tried; with 'want' the first reading equal to it ends the search,
        otherwise the longest wins."""
        w, h, at = screen = screen or self.screen_raw()
        font = UiFont.shared(px, "sans")
        best = ""
        for base in range(y0 + font.ascent, y1):
            band = range(base - font.ascent, min(base + font.descent, h))
            counts = {}
            for yy in band:
                for xx in range(x0, x1):
                    counts[at(xx, yy)] = counts.get(at(xx, yy), 0) + 1
            ground = max(counts, key=counts.get)
            runs = []
            for xx in range(x0, x1):
                if any(at(xx, yy) != ground for yy in band):
                    # (the letters of a word stand further apart the
                    # bigger they are: a quarter of the size and more is
                    # a space)
                    if runs and xx - runs[-1][1] <= max(3, px // 4):
                        runs[-1][1] = xx
                    else:
                        runs.append([xx, xx])
            words = [self.find_ui(a - 2, b + 2, base, px=px, fg=fg,
                                  screen=screen) for a, b in runs]
            got = " ".join(words) if words and all(words) else ""
            if want is not None and got == want:
                return got
            if len(got) > len(best):
                best = got
        return best

    def window_title(self, wx, wy, ww=None):
        """A window's name as its title bar shows it: kernel/desktop.c
        draws it in bold, centred in the bar and clear of the three
        lights. Without the window's width it is read to a fixed
        distance."""
        x0 = wx + LIGHT_X + 2 * LIGHT_STEP + LIGHT_D + 6
        x1 = wx + ww - 4 if ww else x0 + 300
        return self.find_ui(x0, x1, title_baseline(wy), px=TITLE_PX,
                            face="bold")

    def read_text(self, x0, y0, cols, rows, line_h=8):
        """Text drawn in the 8x8 font ANYWHERE on the screen.

        The console is not the only thing in this system written with
        that font: every window is. So the reading is the same in both
        cases and lives in one place - a block of cols x rows
        characters starting at (x0, y0), with lines every line_h pixels
        (windows put them further apart than the console does).

        We read it the way a human would: the colour most common across
        the whole block is the background, the rest are glyphs - and
        the pattern of eight bytes is looked up in the same font the
        kernel drew with.

        The background is computed for the WHOLE block, not for a
        single cell: there are characters with more glyph pixels than
        background ones ('0', 'N', 'B', 'W'), and computed separately
        they would come out inverted.
        """
        w, h, _ = self.screen_raw()
        px = self._last_pixels
        if x0 < 0 or y0 < 0 or x0 + cols * 8 > w or y0 + rows * line_h > h:
            return ""

        counts = {}
        for y in range(rows * line_h):
            o = ((y0 + y) * w + x0) * 3
            band = px[o:o + cols * 8 * 3]
            for i in range(0, len(band), 3):
                p = band[i:i + 3]
                counts[p] = counts.get(p, 0) + 1
        if not counts:
            return ""
        background = max(counts, key=counts.get)

        font = font8x8()
        out = []
        for row in range(rows):
            chars = []
            for col in range(cols):
                pattern = []
                for y in range(8):
                    o = ((y0 + row * line_h + y) * w + x0 + col * 8) * 3
                    band = px[o:o + 24]
                    b = 0
                    for x in range(8):
                        if band[x * 3:x * 3 + 3] != background:
                            b |= 1 << x
                    pattern.append(b)
                chars.append(font.get(tuple(pattern), "?"))
            out.append("".join(chars).rstrip())
        return "\n".join(out).rstrip()

    def screen_fbcon(self):
        """The console text read from the FRAMEBUFFER.

        GRUB, seeing a request for a video mode in the kernel's header,
        always gives graphics - the character memory at 0xB8000 then
        stays empty and screen() reads nothing out of it. The console
        draws itself then, in an 8x8 font, in an 80x25 block in the
        middle of the screen (kernel/fbcon.c).
        """
        w, h, _ = self.screen_raw()
        return self.read_text((w - 80 * 8) // 2, (h - 25 * 8) // 2, 80, 25)

    def wait_fbcon(self, text, timeout=15):
        """Waits until the text appears on the console drawn in the
        framebuffer. Returns the whole screen (also after the time runs
        out - the assertion belongs to the caller)."""
        end = time.time() + timeout
        screen_text = ""
        while time.time() < end:
            screen_text = self.screen_fbcon()
            if text in screen_text:
                return screen_text
            time.sleep(0.4)
        return screen_text

    # What a character is called on the way to QEMU. Anything with a
    # name of its own is here; a capital letter is handled in
    # type_line, because there are twenty-six of those and one rule.
    KEYNAMES = {" ": "spc", "\n": "ret", "-": "minus", ".": "dot",
                ":": "shift-semicolon", ";": "semicolon",
                "/": "slash", ">": "shift-dot", "<": "shift-comma",
                "|": "shift-backslash", "&": "shift-7",
                "#": "shift-3", "!": "shift-1", "@": "shift-2",
                "$": "shift-4", "%": "shift-5", "^": "shift-6",
                "*": "shift-8", "(": "shift-9", ")": "shift-0",
                "_": "shift-minus", "+": "shift-equal", "=": "equal",
                "?": "shift-slash", "'": "apostrophe",
                '"': "shift-apostrophe", ",": "comma",
                "[": "bracket_left", "]": "bracket_right",
                "{": "shift-bracket_left", "}": "shift-bracket_right",
                "\\": "backslash", "`": "grave_accent",
                "~": "shift-grave_accent"}

    def type_line(self, text, enter=True):
        """Types the text, and Enter after it unless told otherwise -
        an editor is a place where what is typed does not end with
        pressing Enter."""
        for ch in text:
            if ch.isupper():
                # QEMU has no key called 'T' - a capital is the shift
                # key and the letter, and typing one without saying so
                # simply loses it
                self.sendkey("shift-" + ch.lower())
                continue
            self.sendkey(self.KEYNAMES.get(ch, ch))
        if enter:
            self.sendkey("ret")
        time.sleep(0.3)

    def serial(self):
        """Everything the kernel wrote to the serial port."""
        if not self.serial_path or not os.path.exists(self.serial_path):
            return ""
        with open(self.serial_path, "rb") as fh:
            return fh.read().decode("latin1")

    def command(self, cmd, text=None, timeout=20, line=False):
        """Types a command and hands back WHAT ARRIVED on the port after it.

        Without cutting off the older content a false alarm is easy: the
        shell echoes the typed line, so the file name is on the port even
        when the command found nothing - and the previous command's
        result lies there until the end of the run.

        With line=True the text's line has to have ended as well - for
        a check that reads what follows the text on it (see
        wait_serial_line)."""
        self.shells_up()
        start = len(self.serial())
        self.type_line(cmd)
        if text is None:
            time.sleep(0.5)
            return self.serial()[start:]
        return self.wait_after(start, text, timeout, line)

    def sudo(self, cmd, text=None, timeout=30, password="thread",
             line=False):
        """'sudo cmd' at the kernel's shell, and what arrived on the port
        after it - until 'text' did, when it is given (and its line
        ended, with line=True, as for command()). The shell asks
        for the password only when it is not already the administrator's
        (the shell behind a desktop signed in as one is), so the
        password is typed only when asked for: typed unasked it would
        be a command of its own."""
        self.shells_up()
        start = len(self.serial())
        self.type_line("sudo " + cmd)
        end = time.time() + timeout
        asked = False
        while time.time() < end:
            fresh = self.serial()[start:]
            if not asked and "password: " in fresh:
                asked = True
                self.type_line(password)
            elif text is not None and line and \
                    self.line_end(fresh, text) >= 0:
                return self.sure(fresh, self.line_end(fresh, text))
            elif text is not None and not line and text in fresh:
                return self.sure(fresh, fresh.find(text) + len(text))
            elif text is None and re.search(r"64[>#] ", fresh):
                # the prompt is back: it is done. Not "\nthread64": the
                # port ends a line with "\n\r" (kernel/serial.c)
                done = re.search(r"64[>#] ", fresh)
                return self.sure(fresh, done.end())
            time.sleep(0.3)
        return self.serial()[start:]

    def to_prompt(self, cmd, text, timeout=20):
        """What the kernel's shell says to 'cmd', to the prompt after
        it: for a listing whose every line counts, or a check that a
        line is NOT there - the answer reaches the port a byte at a
        time, and a read once 'text' is in can miss what follows. The
        prompt is looked for after 'text' (the first words of the
        answer): the last command's may still be on its way."""
        start = len(self.serial())
        self.command(cmd, text, timeout=timeout)
        head = max(self.serial().find(text, start), start)
        tail = self.wait_after(head, ["64> ", "64# "], timeout)
        return self.serial()[start:head] + tail

    def ps(self, timeout=10):
        """The kernel shell's 'ps' list, whole"""
        return self.to_prompt("ps", "NAME", timeout)

    # Every console runs a shell of its own (kernel64/shell64.c)
    CONSOLES = _kernel_define("kernel/include/vga.h", "CONSOLE_COUNT")

    def shells_up(self, timeout=30):
        """Until every console's shell has printed its first prompt, in
        the boot the log is in now - command() and sudo() type only
        then. The four print theirs in whatever order their threads
        run - the keyboard's, the first console's, after its list of
        commands, often last - and a command typed once the first
        prompt is in could take what is still to come for what it
        waits for: another console's prompt for its own, a word of the
        list for its answer. A boot into the installer starts no
        shell."""
        end = time.time() + timeout
        while time.time() < end:
            out = self.serial()
            ready = out.rfind("The 64-bit system is ready")
            if ready < 0 or "The installer is starting" in out[ready:] or \
                    len(re.findall(r"64[>#]", out[ready:])) >= self.CONSOLES:
                return
            time.sleep(0.1)

    # How ACPICA's start ends (kernel/power.c), whichever way it goes,
    # or that it had no tables to read (kernel64/kmain64.c)
    ACPICA_SAID = ["ACPI: the firmware's AML runs", "ACPI: ACPICA stopped",
                   "ACPI: no tables"]

    def wait_acpica(self, timeout=120):
        """Until ACPICA has said what it says at the start: it reads
        the firmware's tables in a thread of its own, beside the
        shell, and on a busy host its lines come after the prompt -
        among what the first program run prints, for a test that
        holds that to the host's line by line. True once it has."""
        said = self.wait_after(0, self.ACPICA_SAID, timeout)
        return any(t in said for t in self.ACPICA_SAID)

    def frame_rate(self):
        """How many frames a second the desktop draws now, by its own
        count ('screen' in the kernel's shell, which must have the keys);
        None when it does not say. Everything the desktop shows for a
        while is timed in its frames, which an emulated machine draws
        more slowly than fifty a second - so a test that holds such a
        while to a bound in seconds works it out from this."""
        said = self.command("screen", " a second", timeout=15)
        m = re.search(r"frames:\s+(\d+) a second", said)
        return int(m.group(1)) if m and int(m.group(1)) > 0 else None

    def wait_serial(self, text, timeout=20):
        deadline = time.time() + timeout + self.boot_grace()
        while time.time() < deadline:
            out = self.serial()
            if text in out:
                self.not_stale(text, out.find(text))
                return self.sure(out, out.find(text) + len(text))
            time.sleep(0.3)
        raise RuntimeError(f"timeout: '{text}' did not appear on the serial port")

    def not_stale(self, text, at):
        """A wait over the whole log that finds its text from before the
        last finger went down (a Phone's touch or hold) was answered by
        an earlier screen or page, not by that finger: the phone's shell
        says the same words each time one opens again. Such a wait
        passes at once whether the finger did anything or not, so it
        fails here, on every run, instead of only when the host is slow;
        wait_after from an offset taken before the finger is the wait
        it meant."""
        if at < getattr(self, "finger_at", 0):
            raise RuntimeError(
                f"stale wait: '{text}' was on the serial port (at {at}) "
                f"before the last finger went down (at {self.finger_at}); "
                "wait with wait_after from an offset taken before it")

    @staticmethod
    def sure(out, upto):
        """What a wait hands back: all of 'out', or under
        PTEST_SERIAL_CUT only the first 'upto' characters - the part
        the wait made sure of."""
        if not SERIAL_CUT:
            return out
        f = sys._getframe(1)
        while f and f.f_code.co_filename == __file__:
            f = f.f_back
        if f:
            _LAST_WAIT[:] = ["%s:%d" % (os.path.basename(f.f_code.co_filename),
                                        f.f_lineno)]
        return out[:upto]

    @staticmethod
    def line_end(out, text):
        """Just past the newline that ends the line of the text's
        latest appearance in 'out' - and with it every line before; -1
        while there is no such line yet"""
        at = out.rfind(text)
        end = out.find("\n", at) if at >= 0 else -1
        return end + 1 if end >= 0 else -1

    def wait_serial_line(self, text, timeout=20):
        """wait_serial for a check that reads what follows the text on
        its line. The port reaches the log a byte at a time, so a read
        can land between a line's first words and the rest of it - with
        four machines at once, the UEFI loader's "ACPI:" was once there
        without its address. The line counts once its newline is in
        (line_end)."""
        deadline = time.time() + timeout + self.boot_grace()
        while time.time() < deadline:
            out = self.serial()
            upto = self.line_end(out, text)
            if upto >= 0:
                self.not_stale(text, out.find(text))
                return self.sure(out, upto)
            time.sleep(0.3)
        raise RuntimeError(f"timeout: the line with '{text}' did not end "
                           "on the serial port")

    def wait_after(self, since, text, timeout=20, line=False):
        """What arrived on the port from offset 'since' on - the log's
        length taken before a command, a click or a key - once 'text'
        is in it; with line=True once the line it is on has ended too,
        for a check that reads what follows the text on it. 'text' may
        be a list of texts, any of which will do. A timeout does not
        raise: what came is handed back for the checks to judge."""
        texts = [text] if isinstance(text, str) else list(text)
        end = time.time() + timeout
        while time.time() < end:
            fresh = self.serial()[since:]
            ends = []
            for t in texts:
                if line:
                    upto = self.line_end(fresh, t)
                else:
                    at = fresh.find(t)
                    upto = at + len(t) if at >= 0 else -1
                if upto >= 0:
                    ends.append(upto)
            if ends:
                return self.sure(fresh, min(ends))
            time.sleep(0.3)
        return self.serial()[since:]

    def wait_exit(self, timeout=20):
        """Waits until QEMU ends by itself (a power off)."""
        deadline = time.time() + timeout
        while time.time() < deadline:
            if self.proc.poll() is not None:
                return True
            time.sleep(0.3)
        return False

    # What the kernel says once its power button has had the disk
    # written back (kernel/power.c), and how long that may take
    SETTLED = "[acpi] the disk is up to date"
    SETTLE_TIMEOUT = 15

    def settle(self):
        """The disk as the system leaves it when it is switched off:
        TFS4 keeps what is written in a cache and writes it back in the
        background, so a machine killed at once leaves its disk as a
        power cut would - names and data still in memory. The power
        button has the kernel write everything back first (and say so),
        as it does before any question about switching off. Only for a
        machine that has a TFS4 volume (the cache is TFS4's) and is
        still running; True when the disk was written back."""
        if self.proc.poll() is not None or "] TFS4: " not in self.serial():
            return False
        start = len(self.serial())
        try:
            self.cmd({"execute": "system_powerdown"})
        except RuntimeError:
            return False
        deadline = time.time() + self.SETTLE_TIMEOUT
        while time.time() < deadline:
            if self.SETTLED in self.serial()[start:]:
                return True
            if self.proc.poll() is not None:
                return False
            time.sleep(0.2)
        return False

    def close(self, settle=True):
        """The machine gone. 'settle' (the default) switches it off as
        a person would first - see settle(); a test of what a power cut
        leaves says settle=False."""
        if settle:
            self.settle()
        if self in _LIVE:
            _LIVE.remove(self)
        self.proc.kill()
        # Until it has really gone it holds the locks on its disk
        # images, and the next machine started on the same disk is
        # refused ("Failed to get write lock") - on a busy host that
        # takes a moment after the kill
        try:
            self.proc.wait(timeout=20)
        except subprocess.TimeoutExpired:
            pass
        for p in (self.qmp_path, self.dump_path,
                  getattr(self, "_own_serial", None)):
            if p and os.path.exists(p):
                os.unlink(p)


# --- Counting the results -------------------------------------------
# Every group runs in its own process and prints its results to the
# output. The runner adds them up - thanks to that the groups do not
# have to care about one another or pass anything between themselves.
failures = []


def pmm_used(screen_text):
    """How many frames are taken according to the last PMM line on the
    'mem' screen."""
    m = re.findall(r"PMM:\s+(\d+)/", screen_text)
    return int(m[-1]) if m else None


# The machines running now - so that a failed check can show what was
# on their screens. Set PTEST_SHOTS to a directory and every FAIL leaves
# a picture there: a failure in a test that reads pixels is otherwise a
# sentence about a screen nobody saw.
_LIVE = []


def check(name, cond):
    print(("OK:   " if cond else "FAIL: ") + name)
    if not cond:
        failures.append(name)
        if _LAST_WAIT:
            print("      (cut after the wait at %s)" % _LAST_WAIT[0])
        where = os.environ.get("PTEST_SHOTS")
        for i, q in enumerate(_LIVE if where else []):
            try:
                path = os.path.join(where, "%s-%d-%d.ppm" % (
                    os.path.basename(sys.argv[0]).replace(".py", ""),
                    len(failures), i))
                q.cmd({"execute": "screendump",
                       "arguments": {"filename": path}})
                print("      the screen: " + path)
            except Exception:
                pass


def summary():
    """Ends the group's process: 0 = everything passed."""
    if failures:
        print(f"FAILED: {len(failures)} assertion(s) did not pass")
        return 1
    return 0



def stick_starts_live(esp):
    """A stick (a directory QEMU serves as the ESP) that starts the Live
    desktop with its shell behind it, not the installer threadboot
    starts from a stick - through the stick's own command line,
    cmdline.txt (boot/efi/efiboot.c). For the groups that type at that
    shell."""
    with open(os.path.join(esp, "cmdline.txt"), "w") as fh:
        fh.write("desktop live\n")


def make_iso64(workdir, iso, graphics=False, text=False, cmdline="",
               kernel=None, initrd=None, gfxmode=None, tapps=()):
    """Assembles a disc with the 64-bit kernel and its initrd.

    The kernel cannot be started through -kernel: QEMU loads only
    Multiboot 1 images that way, and this is Multiboot 2. So a disc with
    GRUB on it it is. 'graphics' turns graphics mode on from the loader
    (the desktop and the console on the framebuffer). 'text' demands
    text mode: GRUB gives a framebuffer of its own accord and the console
    then draws in it instead of in the VGA character memory the tests
    look for at 0xB8000. 'cmdline' is what the kernel is started with.
    'gfxmode' ("1920x1080") is the mode GRUB sets with graphics, which
    is the one the loading screen is drawn in; GRUB picks otherwise.
    'tapps' are application packages (.tapp, scripts/mktapp.py) to hand
    over beside the initrd, as the disc's GRUB does with /boot/apps.

    Returns True when the disc was created.
    """
    kernel = kernel or KERNEL64
    initrd = initrd if initrd is not None else INITRD64
    os.makedirs(workdir + "/boot/grub", exist_ok=True)
    shutil.copy(kernel, workdir + "/boot/threados64.bin")
    mod = ""
    if initrd and os.path.exists(initrd):
        shutil.copy(initrd, workdir + "/boot/initrd64.img")
        mod = "    module2 /boot/initrd64.img initrd64\n"
    if tapps:
        os.makedirs(workdir + "/boot/apps", exist_ok=True)
    for t in tapps:
        name = os.path.basename(t)
        shutil.copy(t, workdir + "/boot/apps/" + name)
        mod += "    module2 /boot/apps/%s tapp\n" % name
    header = ("insmod all_video\n" +
              ("set gfxmode=%s\n" % gfxmode if gfxmode else "") +
              "set gfxpayload=keep\n" if graphics
              else "set gfxpayload=text\n" if text else "")
    with open(workdir + "/boot/grub/grub.cfg", "w") as fh:
        fh.write(header + "set timeout=0\nset default=0\n"
                 'menuentry "ThreadOS 64" {\n'
                 "    multiboot2 /boot/threados64.bin" +
                 (" " + cmdline if cmdline else "") + "\n" + mod + "}\n")
    return subprocess.run(["grub-mkrescue", "-o", iso, workdir],
                          stdout=subprocess.DEVNULL,
                          stderr=subprocess.DEVNULL).returncode == 0


_boot_discs = {}


def boot_disc(append=None):
    """A GRUB disc that starts the kernel the way QEMU's -kernel started
    the 32-bit one: at the desktop, unless the command line says
    TEXT_MODE. One disc per command line, made once per test process."""
    words = (append or "").split()
    text = TEXT_MODE in words
    words = [w for w in words if w != TEXT_MODE]
    if not text and "desktop" not in words:
        words.insert(0, "desktop")
    cmdline = " ".join(words)
    key = (cmdline, text)
    if key not in _boot_discs:
        work = tempfile.mkdtemp(prefix="bootdisc")
        # Fifty megabytes a disc, and a full run makes hundreds: gone
        # with the test that made it, or the run fills the disk
        atexit.register(shutil.rmtree, work, True)
        iso = os.path.join(work, "boot.iso")
        if not make_iso64(os.path.join(work, "root"), iso,
                          graphics=not text, text=text, cmdline=cmdline):
            raise RuntimeError("grub-mkrescue could not make a boot disc")
        _boot_discs[key] = iso
    return _boot_discs[key]


def no64():
    """Every group asks this before it starts a machine, and it used to
    answer with a reason to skip. There is no other kernel to test now:
    without the image, GRUB to put it on a disc or QEMU to start it,
    nothing a group checks can be checked - and a group that checked
    nothing must not pass. So the group ends here, failed (its own
    'if reason: SKIPPED' is never reached), and None means it can run."""
    reason = None
    if KERNEL64 is None or not os.path.exists(KERNEL64):
        reason = "no 64-bit image '%s' (make)" % KERNEL64
    elif shutil.which("grub-mkrescue") is None:
        reason = "no grub-mkrescue"
    elif shutil.which("qemu-system-x86_64") is None:
        reason = "no qemu-system-x86_64"
    if reason:
        check("the machine can be started: " + reason, False)
        sys.exit(summary())
    return None


# --- A TFS3 disk image, read on the host -----------------------------
#
# Written from kernel/tfs3.c's description of the layout, not from its
# code, so a test can see what the kernel left on the disk: a file a
# program wrote, byte for byte, and which blocks the bitmap says are
# taken. Read-only. TFS3 is the format before TFS4, frozen: a disk that
# holds it is moved to TFS4 at its first start, and the tests that
# check that move (t_tfs3migrate, t_fsbounds) read what was there.

TFS_BLOCK = _kernel_define("kernel/include/tfs3.h", "TFS3_BLOCK")
TFS_FILES = _kernel_define("kernel/include/tfs3.h", "TFS3_MAX_FILES")
TFS_DIRECT = _kernel_define("kernel/include/tfs3.h", "TFS3_DIRECT")
TFS_NAME = _kernel_define("kernel/include/tfs3.h", "TFS3_NAME_MAX") + 1
TFS_BITMAP = _kernel_define("kernel/tfs3.c", "BITMAP_START")
TFS_BITMAP_BLOCKS = _kernel_define("kernel/tfs3.c", "BITMAP_BLOCKS")


class TfsImage:
    """The files and the block bitmap of a TFS3 filesystem in an image,
    starting at sector 'base' (0 = the whole disk)"""

    def __init__(self, path, base=0):
        with open(path, "rb") as fh:
            fh.seek(base * 512)
            self.data = fh.read()
        if self.data[:4] != b"TFS3":
            raise ValueError("no TFS3 superblock")
        _, self.ninodes, self.nblocks, self.data_start = struct.unpack_from(
            "<8sIII", self.data, 0)
        at = TFS_BLOCK * TFS_BITMAP
        self.bitmap = self.data[at:at + TFS_BLOCK * TFS_BITMAP_BLOCKS]
        at += TFS_BLOCK * TFS_BITMAP_BLOCKS          # the inode table
        table = self.data[at:at + TFS_FILES * 128]
        self.inodes = []
        for i in range(TFS_FILES):
            raw = table[i * 128:(i + 1) * 128]
            name = raw[:TFS_NAME].split(b"\0")[0].decode("utf-8", "replace")
            size, used, typ, parent = struct.unpack_from("<IBBh", raw,
                                                         TFS_NAME)
            ptrs = struct.unpack_from("<%dIII" % TFS_DIRECT, raw,
                                      TFS_NAME + 8)
            self.inodes.append(dict(name=name, size=size, used=used,
                                    dir=typ & 1, owner=typ >> 1,
                                    parent=parent,
                                    direct=ptrs[:TFS_DIRECT],
                                    indirect=ptrs[TFS_DIRECT],
                                    dindirect=ptrs[TFS_DIRECT + 1]))

    def _block(self, n):
        return self.data[n * TFS_BLOCK:(n + 1) * TFS_BLOCK]

    def _ptrs(self, n):
        return struct.unpack("<%dI" % (TFS_BLOCK // 4), self._block(n)) \
            if n else (0,) * (TFS_BLOCK // 4)

    def blocks_of(self, ino):
        """Every block the inode holds, pointer blocks included, in
        file order (holes as 0)"""
        data = list(ino["direct"])
        meta = []
        if ino["indirect"]:
            meta.append(ino["indirect"])
            data += self._ptrs(ino["indirect"])
        if ino["dindirect"]:
            meta.append(ino["dindirect"])
            for p in self._ptrs(ino["dindirect"]):
                if p:
                    meta.append(p)
                    data += self._ptrs(p)
                else:
                    data += (0,) * (TFS_BLOCK // 4)
        return data, meta

    def path(self, slot):
        parts = []
        while slot >= 0:
            parts.append(self.inodes[slot]["name"])
            slot = self.inodes[slot]["parent"]
        return "/" + "/".join(reversed(parts))

    def find(self, path):
        for i, ino in enumerate(self.inodes):
            if ino["used"] and not ino["dir"] and self.path(i) == path:
                return ino
        return None

    def read(self, path):
        """A file's bytes, as the kernel would read them: holes are
        zeros, and the file ends at its size"""
        ino = self.find(path)
        if ino is None:
            return None
        data, _ = self.blocks_of(ino)
        out = bytearray()
        for b in data[:(ino["size"] + TFS_BLOCK - 1) // TFS_BLOCK]:
            out += self._block(b) if b else bytes(TFS_BLOCK)
        return bytes(out[:ino["size"]])

    def taken(self, n):
        return bool(self.bitmap[n // 8] >> (n % 8) & 1)

    def leaks(self):
        """Blocks the bitmap says are taken that no inode holds, and
        blocks an inode holds past its size (which a cut-back file
        should have given up)"""
        held, past = set(), []
        for ino in self.inodes:
            if not ino["used"]:
                continue
            data, meta = self.blocks_of(ino)
            want = (ino["size"] + TFS_BLOCK - 1) // TFS_BLOCK
            past += [b for b in data[want:] if b]
            held.update(b for b in data if b)
            held.update(meta)
        free_but_held = [b for b in held if not self.taken(b)]
        taken_not_held = [b for b in range(self.data_start, self.nblocks)
                          if self.taken(b) and b not in held]
        return taken_not_held, past, free_but_held


# --- A TFS4 (ext2) image, read on the host ----------------------------
#
# TFS4 is the ext2 format, so the host has an implementation to read it
# with that shares nothing with kernel/tfs4.c: Linux's e2fsprogs. What a
# test asked of TfsImage it asks of debugfs, dumpe2fs and e2fsck here -
# a file's bytes, its owner and mode, the orphan list - and whether the
# blocks the bitmaps mark as taken are exactly those files hold (the
# question TfsImage.leaks() answered) is e2fsck's pass 5, which also
# finds a file holding blocks past its size.

def e2fsprogs_missing():
    """The e2fsprogs tool a TFS4 image cannot be read without, or None"""
    for tool in ("debugfs", "e2fsck", "dumpe2fs"):
        if shutil.which(tool) is None:
            return tool
    return None


def _dq(path):
    """A path as one of debugfs's arguments: in quotes, which its parser
    takes, so that a name with spaces in it stays one name"""
    return '"%s"' % path.replace('"', '\\"')


class Ext2Image:
    """The TFS4 file system in an image: the whole of it (base 0), or
    'sectors' long from sector 'base' (a partition, copied out to a file
    of its own, since debugfs reads a file system from its first byte).
    The copy leaves holes where the partition is zeros: a laptop-sized
    partition (t_tfs3big) is mostly empty, and whole it would not fit
    where the tests run."""

    def __init__(self, path, base=0, sectors=None):
        self.path = path
        self._copy = None
        if base or sectors:
            fd, self._copy = tempfile.mkstemp(suffix=".ext2")
            zero = bytes(1 << 20)
            with open(path, "rb") as src, os.fdopen(fd, "wb") as dst:
                src.seek(base * 512)
                left = None if sectors is None else sectors * 512
                while left is None or left > 0:
                    chunk = src.read(1 << 20 if left is None
                                     else min(1 << 20, left))
                    if not chunk:
                        break
                    if chunk == zero[:len(chunk)]:
                        dst.seek(len(chunk), 1)
                    else:
                        dst.write(chunk)
                    if left is not None:
                        left -= len(chunk)
                dst.truncate()
            self.path = self._copy
            atexit.register(self.close)

    def close(self):
        if self._copy and os.path.exists(self._copy):
            os.unlink(self._copy)

    def debugfs(self, request, write=False):
        cmd = ["debugfs"] + (["-w"] if write else []) + ["-R", request,
                                                          self.path]
        r = subprocess.run(cmd, capture_output=True)
        return r.stdout.decode("utf-8", "replace"), \
            r.stderr.decode("utf-8", "replace")

    def stat(self, path):
        """What debugfs says of a name (not following a link): type,
        mode, uid, gid, size, links, mtime, dtime - or None when there
        is no such name"""
        out, err = self.debugfs("stat " + _dq(path))
        if "Inode:" not in out:
            return None
        m = {}
        for key, pat, base in [("type", r"Type:\s+(\w+)", None),
                               ("mode", r"Mode:\s+(\d+)", 8),
                               ("uid", r"User:\s+(\d+)", 10),
                               ("gid", r"Group:\s+(\d+)", 10),
                               ("size", r"Size:\s+(\d+)", 10),
                               ("links", r"Links:\s+(\d+)", 10),
                               ("mtime", r"mtime:\s+0x([0-9a-f]+)", 16),
                               ("dtime", r"dtime:\s+0x([0-9a-f]+)", 16)]:
            g = re.search(pat, out)
            m[key] = (g.group(1) if base is None else int(g.group(1), base)) \
                if g else None
        return m

    def exists(self, path):
        return self.stat(path) is not None

    def read(self, path):
        """A file's bytes, as Linux reads them; None when it is not a
        file there"""
        st = self.stat(path)
        if st is None or st["type"] != "regular":
            return None
        fd, out = tempfile.mkstemp(suffix=".dump")
        os.close(fd)
        try:
            self.debugfs("dump %s %s" % (_dq(path), out))
            with open(out, "rb") as fh:
                return fh.read()
        finally:
            os.unlink(out)

    def names(self, path):
        """The names in a directory, "." and ".." left out"""
        out, _ = self.debugfs("ls -p " + _dq(path))
        names = []
        for line in out.splitlines():
            # /ino/mode/uid/gid/name/size/
            parts = line.split("/")
            if len(parts) >= 7 and parts[5] not in (".", ".."):
                names.append(parts[5])
        return names

    def put(self, path, data, mode=0o100600, uid=0, gid=0):
        """A file written in the image by debugfs: whatever was under
        the name goes, and the new file gets the given mode and owner.
        Whole-disk images only - a partition is read from a copy."""
        if self._copy:
            raise ValueError("put() writes the whole-disk image only")
        fd, src = tempfile.mkstemp(suffix=".put")
        with os.fdopen(fd, "wb") as fh:
            fh.write(data)
        fd, cmds = tempfile.mkstemp(suffix=".cmds")
        with os.fdopen(fd, "w") as fh:
            fh.write("rm %s\nwrite %s %s\nsif %s mode 0%o\n"
                     "sif %s uid %d\nsif %s gid %d\n"
                     % (path, src, path, path, mode, path, uid, path, gid))
        try:
            subprocess.run(["debugfs", "-w", "-f", cmds, self.path],
                           capture_output=True)
        finally:
            os.unlink(src)
            os.unlink(cmds)
        return self.read(path) == data

    def tree(self, top="/"):
        """Every path under a directory, directories included, by
        listing each in turn (lost+found left out)"""
        found, todo = [], [top.rstrip("/") or "/"]
        while todo and len(found) < 100000:
            d = todo.pop()
            out, _ = self.debugfs("ls -p " + _dq(d))
            for line in out.splitlines():
                parts = line.split("/")        # /ino/mode/uid/gid/name/size/
                if len(parts) < 7 or parts[5] in (".", "..", "") or \
                        (d == "/" and parts[5] == "lost+found"):
                    continue
                path = (d if d != "/" else "") + "/" + parts[5]
                found.append(path)
                if parts[2].startswith("04"):
                    todo.append(path)
        return sorted(found)

    def orphans(self):
        """The inodes on the superblock's orphan list - files removed
        while open when the machine stopped - as (inode, stat) pairs,
        following the chain through each one's dtime"""
        out = subprocess.run(["dumpe2fs", "-h", self.path],
                             capture_output=True, text=True).stdout
        g = re.search(r"First orphan inode:\s+(\d+)", out)
        found, ino = [], int(g.group(1)) if g else 0
        while ino and len(found) < 1000:
            st = self.stat("<%d>" % ino)
            if st is None:
                break
            found.append((ino, st))
            ino = st["dtime"] or 0
        return found

    def fsck(self):
        """e2fsck -fn: (clean, the lines it would have fixed). Its exit
        code is 0 even for a wrong free count, so the report is read
        too; the guest's clock is fixed in 2030 (RTC_BASE), so e2fsck
        is told not to trust the host's rather than call every time
        stamp an error."""
        fd, conf = tempfile.mkstemp(suffix=".conf")
        with os.fdopen(fd, "w") as f:
            f.write("[options]\n\tbroken_system_clock = 1\n")
        try:
            r = subprocess.run(["e2fsck", "-fn", self.path],
                               capture_output=True, text=True,
                               env=dict(os.environ, E2FSCK_CONFIG=conf))
        finally:
            os.unlink(conf)
        report = r.stdout + r.stderr
        problems = [l.strip() for l in report.splitlines() if "?" in l]
        return r.returncode == 0 and not problems, problems


# --- the ARM64 kernel -------------------------------------------------
#
# It is booted straight from its ELF image (QEMU's virt loads one with
# -kernel) and says everything on the serial port, so none of the x86
# machinery above applies. The image is built next to the x86 ones.

ARM64_IMAGE = os.path.join(os.path.dirname(os.path.abspath(KERNEL)),
                           "threados-arm64.elf")
ARM64_READY = "The ARM64 kernel is ready."


def noarm64():
    """The reason an ARM64 test cannot be run, or None when it can"""
    if not os.path.exists(ARM64_IMAGE):
        return "no ARM64 image (make kernelarm64)"
    if shutil.which("qemu-system-aarch64") is None:
        return "no qemu-system-aarch64 (apt install qemu-system-arm)"
    return None


def arm64_boot(machine="virt", cpu="cortex-a72", mib=256, cores=1,
               append=None, timeout=30, initrd=None, extra=(), load=None):
    """Runs the ARM64 kernel until it says it is ready or that it is
    stopping (or the time is up) and returns everything it said, with
    the carriage returns taken out. 'initrd' is handed over through
    fw_cfg, as the phone's is. 'load' is QEMU's words for the kernel,
    when not -kernel with the ELF file."""
    log = tempfile.mktemp(suffix=".log")
    cmd = ["qemu-system-aarch64", "-machine", machine, "-cpu", cpu,
           "-m", str(mib), "-smp", str(cores), "-display", "none",
           "-no-reboot", "-monitor", "none", "-serial", "file:" + log] + \
        list(load or ["-kernel", ARM64_IMAGE])
    if append:
        cmd += ["-append", append]
    if initrd:
        cmd += ["-fw_cfg", "name=opt/threados/initrd,file=" + initrd]
    cmd += list(extra)
    p = subprocess.Popen(cmd, stdout=subprocess.DEVNULL,
                         stderr=subprocess.PIPE)
    text = ""
    try:
        deadline = time.time() + timeout
        while time.time() < deadline and p.poll() is None:
            if os.path.exists(log):
                with open(log, "rb") as f:
                    text = f.read().decode(errors="replace")
                # A check reads the stopping line to its end, and QEMU
                # is killed as soon as this loop ends: the line counts
                # once its newline is in, as in wait_serial_line
                if ARM64_READY in text or \
                        Qemu.line_end(text, "stopping") >= 0:
                    break
            time.sleep(0.2)
    finally:
        if p.poll() is None:
            p.kill()
        p.wait()
        if os.path.exists(log):
            with open(log, "rb") as f:
                text = f.read().decode(errors="replace")
            os.unlink(log)
    return text.replace("\r", "")


ARM64_INITRD = os.path.join(os.path.dirname(os.path.abspath(KERNEL)),
                            "initrd-arm64.img")


class Phone(Qemu):
    """ThreadOS mobile: the ARM64 kernel on QEMU's virt machine as a phone
    - ramfb for its screen, a virtio tablet for its touchscreen, the
    phone's initrd through fw_cfg, the clock at RTC_BASE - driven as the
    PC is, through QMP: screen_raw() and the screen reader work as they
    do there, and touch() is the finger."""

    LOGICAL = (360, 640)          # kernelarm64/mobile.c's screen
    RANGE = 32767                 # the tablet's axes, and the panel's

    def __init__(self, cores=4, mib=1024, cpu="cortex-a72", append=None,
                 extra=(), multitouch=False):
        """multitouch: a panel that follows fingers, more than one
        (virtio-multitouch-device), for a pinch - rather than the tablet,
        a pen of one"""
        self.multitouch = multitouch
        self._ids = {}            # each finger's tracking id, while down
        self._next_id = 0
        self.qmp_path = tempfile.mktemp(suffix=".qmp")
        self.dump_path = tempfile.mktemp(suffix=".ppm")
        self.serial_path = tempfile.mktemp(suffix=".log")
        self._own_serial = self.serial_path
        self.text_on_serial = False
        self.started = time.time()
        self.finger_at = 0        # the log's length when a finger last went down
        self._start(["qemu-system-aarch64", "-machine", "virt", "-cpu", cpu,
                     "-m", str(mib), "-smp", str(cores), "-display", "none",
                     "-no-reboot", "-monitor", "none",
                     "-serial", "file:" + self.serial_path,
                     "-device", "ramfb", "-device",
                     "virtio-multitouch-device" if multitouch
                     else "virtio-tablet-device",
                     "-global", "virtio-mmio.force-legacy=false",
                     "-fw_cfg", "name=opt/threados/initrd,file=" + ARM64_INITRD,
                     "-rtc", "base=" + RTC_BASE,
                     "-qmp", "unix:%s,server,nowait" % self.qmp_path,
                     "-kernel", ARM64_IMAGE] +
                    (["-append", append] if append else []) + list(extra))

    def _abs(self, x, y):
        w, h = self.LOGICAL
        return [{"type": "abs", "data": {"axis": "x",
                 "value": round(x * self.RANGE / (w - 1))}},
                {"type": "abs", "data": {"axis": "y",
                 "value": round(y * self.RANGE / (h - 1))}}]

    def _send(self, events):
        self.cmd({"execute": "input-send-event",
                  "arguments": {"events": events}})

    def _finger(self, slot, kind, point=None):
        """A multitouch panel's finger: 'begin' down, 'update' moved, 'end'
        up. QEMU sends a finger's slot and tracking id (-1, gone) for
        the first two kinds and the last; the axes after it ('data') are
        about that finger."""
        if kind == "begin":
            self._next_id += 1
            self._ids[slot] = self._next_id
        tid = -1 if kind == "end" else self._ids[slot]
        ev = [{"type": "mtt", "data": {"type": kind, "slot": slot,
                                        "tracking-id": tid, "axis": "x",
                                        "value": 0}}]
        if point is not None:
            w, h = self.LOGICAL
            for axis, v, n in (("x", point[0], w), ("y", point[1], h)):
                ev.append({"type": "mtt", "data": {
                    "type": "data", "slot": slot, "tracking-id": tid,
                    "axis": axis, "value": round(v * self.RANGE / (n - 1))}})
        return ev

    def _down(self, x, y):
        if self.multitouch:
            self._send(self._finger(0, "begin", (x, y)))
        else:
            self._send(self._abs(x, y) + [{"type": "btn", "data": {
                "down": True, "button": "left"}}])

    def _move(self, x, y):
        self._send(self._finger(0, "update", (x, y)) if self.multitouch
                   else self._abs(x, y))

    def _up(self):
        self._send(self._finger(0, "end") if self.multitouch else
                   [{"type": "btn", "data": {"down": False,
                                             "button": "left"}}])

    def touch(self, points, settle=0.6, hold=0):
        """A finger down at the first point, through the others and up at
        the last - logical pixels of the phone's screen - held still there
        'hold' seconds before it lifts"""
        self.finger_at = len(self.serial())
        self._down(*points[0])
        time.sleep(0.05)
        for p in points[1:]:
            self._move(*p)
            time.sleep(0.05)
        time.sleep(hold)
        self._up()
        time.sleep(settle)

    def tap(self, x, y):
        self.touch([(x, y)])

    def double_tap(self, x, y, gap=0.1, settle=0.6, second=None):
        """Two taps at a point, the second down 'gap' seconds after the
        first lifted - well inside a double tap's 300 ms - or at the
        point 'second'"""
        self.finger_at = len(self.serial())
        for i, p in enumerate(((x, y), second or (x, y))):
            self._down(*p)
            time.sleep(0.05)
            self._up()
            time.sleep(gap if i == 0 else settle)

    def two_fingers(self, a, b, settle=0.6):
        """Two fingers on the multitouch panel: the first down at a[0], the
        second at b[0] after it, then both moving a step at a time along
        a and b - each step one report, both fingers in it - and the
        second lifting before the first"""
        assert self.multitouch, "two fingers need Phone(multitouch=True)"
        self.finger_at = len(self.serial())
        self._send(self._finger(0, "begin", a[0]))
        time.sleep(0.05)
        self._send(self._finger(1, "begin", b[0]))
        time.sleep(0.05)
        for pa, pb in zip(a[1:], b[1:]):
            self._send(self._finger(0, "update", pa) +
                       self._finger(1, "update", pb))
            time.sleep(0.05)
        self._send(self._finger(1, "end"))
        time.sleep(0.05)
        self._send(self._finger(0, "end"))
        time.sleep(settle)

    def pinch(self, cx, cy, d0, d1, steps=8):
        """Two fingers either side of cx, cy, level, d0 apart, moved out
        (or in) until they are d1 apart - logical pixels; d0 and d1 even,
        so that each finger is on a whole pixel"""
        a, b = [], []
        for i in range(steps + 1):
            half = (d0 + (d1 - d0) * i // steps) // 2
            a.append((cx - half, cy))
            b.append((cx + half, cy))
        self.two_fingers(a, b)

    def hold(self, x, y, seconds=1.2):
        """A finger down at a point, held still that long, and up"""
        self.finger_at = len(self.serial())
        self._down(x, y)
        time.sleep(seconds)
        self._up()
        time.sleep(0.6)


def said_line(text, start):
    """The first line of 'text' that starts so, or 'no line'"""
    return next((l for l in text.splitlines() if l.startswith(start)),
                "no line")


def arm64_image_end():
    """Where the ARM64 kernel ends in memory, .bss and all: the highest
    end of its loadable segments, read from the ELF file's own program
    headers rather than from anything the kernel says"""
    with open(ARM64_IMAGE, "rb") as f:
        elf = f.read()
    if elf[:4] != b"\x7fELF" or elf[4] != 2:
        return None
    phoff, = struct.unpack_from("<Q", elf, 0x20)
    phentsize, phnum = struct.unpack_from("<HH", elf, 0x36)
    end = 0
    for i in range(phnum):
        p_type, _, _, _, p_paddr, _, p_memsz = struct.unpack_from(
            "<IIQQQQQ", elf, phoff + i * phentsize)
        if p_type == 1:                      # PT_LOAD
            end = max(end, p_paddr + p_memsz)
    return end


# The C library's line on a crash (libc/overlay/src/threados/crash.c):
# "[crash] name (pid P, thread T): SIGNAL at PC (sp SP[, lr LR]); called
# from A B ..." - the return addresses it found, nearest first
CRASH_LINE = re.compile(
    r"^\[crash\] (\S+) \(pid (\d+), thread (\d+)\): (\S+) at (0x[0-9a-f]+) "
    r"\(sp 0x[0-9a-f]+(?:, lr 0x[0-9a-f]+)?\); called from((?: 0x[0-9a-f]+)*)$",
    re.M)


def crash_reports(text):
    """The crash lines in 'text', by pid: (program, signal, pc, [return
    addresses])"""
    return {int(m.group(2)): (m.group(1), m.group(4), int(m.group(5), 16),
                              [int(a, 16) for a in m.group(6).split()])
            for m in CRASH_LINE.finditer(text)}


def object_sizes(obj, nm="nm"):
    """The sizes of the functions in an object file, as the toolchain's
    nm reads its symbol table"""
    p = subprocess.run([nm, "-S", obj], capture_output=True, text=True)
    sizes = {}
    for line in p.stdout.splitlines():
        f = line.split()
        if len(f) == 4 and f[2] in "tT":
            sizes[f[3]] = int(f[1], 16)
    return sizes


def check_abortwhere(text, obj, nm, where, fault_end):
    """abortwhere (libc/tests/abortwhere.c) crashed three ways: each crash
    left a line, and the line names the program's own functions, in the
    order the calls were made, nearest first - each found by its start,
    which the program printed, and its length in the object file, which
    the toolchain reads. fault_end is what wait() says of a program its
    kernel ended after a fault - the kernels differ there, and the line
    is not to change it"""
    names = ("outer", "middle", "deepest", "decoy", "decoy_down")
    m = re.search(r"^abortwhere: outer (0x[0-9a-f]+), middle (0x[0-9a-f]+), "
                  r"deepest (0x[0-9a-f]+), decoy (0x[0-9a-f]+), "
                  r"decoy_down (0x[0-9a-f]+)$", text, re.M)
    sizes = object_sizes(obj, nm)
    funcs = {}
    if m:
        for i, name in enumerate(names):
            if sizes.get(name):
                start = int(m.group(i + 1), 16)
                funcs[name] = (start, start + sizes[name])
    check(f"{where}: abortwhere says where its functions start, and its "
          f"object how long they are ({ {n: (hex(s), hex(e)) for n, (s, e) in funcs.items()} })",
          len(funcs) == len(names))
    if len(funcs) < len(names):
        return
    reports = crash_reports(text)

    def returns_into(addresses, names):
        """Whether the addresses hold, in this order, one just after a
        call in each function named: a return address is the end of its
        call, so it lies after the function's first byte and at most at
        its end"""
        i = 0
        for a in addresses:
            if i < len(names) and funcs[names[i]][0] < a <= funcs[names[i]][1]:
                i += 1
        return i == len(names)

    # abort() with no handler is the kernel's kill on both, which wait()
    # says as SIGKILL; with one, musl's abort() ends the program itself
    for way, signal, code in (("abort", "SIGABRT", "signal 9"),
                              ("abort with a handler", "SIGABRT", "exit 134"),
                              ("fault with a handler", "SIGSEGV", fault_end)):
        pid = re.search(r"^abortwhere: %s, pid (\d+)$" % way, text, re.M)
        ended = re.search(r"^abortwhere: %s ended: (\w+ -?\d+)$" % way,
                          text, re.M)
        got = reports.get(int(pid.group(1))) if pid else None
        check(f"{where}: {way}: the library says the program died of "
              f"{signal} ({got and got[:2]})",
              got is not None and got[0] == "abortwhere" and got[1] == signal)
        if got is None:
            continue
        name, sig, pc, addresses = got
        if signal == "SIGSEGV":
            ok = funcs["deepest"][0] <= pc < funcs["deepest"][1] and \
                returns_into(addresses, ["middle", "outer"])
            what = "the fault in deepest, called from middle, from outer"
        else:
            ok = returns_into(addresses, ["deepest", "middle", "outer"])
            what = "abort() called from deepest, from middle, from outer"
        check(f"{where}: {way}: and where: {what} (at {hex(pc)}, called "
              f"from {[hex(a) for a in addresses[:8]]})", ok)
        # decoy's calls were over before the crash; their return
        # addresses lie below the frames still open, where the system
        # call that abort() makes has its own
        over = [hex(a) for a in addresses
                if any(funcs[n][0] < a <= funcs[n][1]
                       for n in ("decoy", "decoy_down"))]
        check(f"{where}: {way}: and only from calls still open, none from "
              f"decoy's, which were over ({over})", not over)
        check(f"{where}: {way}: the child still ends as it did "
              f"(got {ended and ended.group(1)}; before: {code})",
              ended is not None and ended.group(1) == code)


def host_jitmem(work):
    """jitmem (libc/tests/jitmem.c) built against this machine's own C
    library and run: its lines, or None when it does not build. It uses
    the processor's own instructions, so this machine's build says the
    same as ThreadOS's on either processor."""
    exe = os.path.join(work, "jitmem-host")
    src = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..",
                       "libc", "tests", "jitmem.c")
    if subprocess.run(["gcc", "-O2", "-w", "-pthread", "-o", exe,
                       src]).returncode:
        return None
    p = subprocess.run([exe], cwd=work, capture_output=True, text=True,
                       timeout=120)
    return p.stdout.splitlines() + p.stderr.splitlines()


def check_jitmem(where, got, code, want):
    """jitmem's lines on ThreadOS against those of this machine's build
    (host_jitmem): code written into memory asked for executable runs,
    after its page was thrown away, a gigabyte of it, a thread's, after
    fork; memory that was not asked for so does not run. The '~' line is
    the machine's own: ThreadOS refuses to make data executable after
    the fact, where Linux does it"""
    check(f"{where}: jitmem builds and runs on this machine",
          want is not None)
    if want is None:
        return
    plain_w = [l for l in want if not l.startswith("~")]
    plain_g = [l for l in got if not l.startswith("~")]
    diff = [(w, g) for w, g in zip(plain_w, plain_g) if w != g]
    check(f"{where}: jitmem prints what glibc's build on Linux prints, "
          f"line for line ({len(plain_g)} lines; first differences: "
          f"{diff[:4]}; ThreadOS's last: {plain_g[-3:]})",
          not diff and len(plain_w) == len(plain_g))
    check(f"{where}: the code it wrote ran, and returned what it was "
          f"written to (42, 43, 44, 45 and 46)",
          "a code page: 42" in got and "written over: 43" in got and
          "and new code there: 44" in got and
          "a gigabyte: first page 45, last page 46" in got)
    check(f"{where}: data, the heap and the stack did not run: each jump "
          f"was a SIGSEGV at its first instruction",
          got.count("  SIGSEGV, at its first instruction, code 2") == 3 and
          got.count("  the child ended with exit 7") == 3)
    check(f"{where}: and making data executable is refused "
          f"({[l for l in got if l.startswith('~')]})",
          "~mprotect PROT_EXEC on data: Permission denied" in got)
    check(f"{where}: jitmem ends with 0 (got {code})", code == 0)
