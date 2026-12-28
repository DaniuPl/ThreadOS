"""exFAT volumes for the tests: filled here, and read by other programs.

mkfs.exfat makes an empty one, and nothing a runner has puts files on it
without mounting it, which wants root and a kernel with the driver. So
they are put there by what follows, written from Microsoft's
specification and not from kernel/rust/exfat.rs - it even lays things
out as our driver never would: files in pieces, files whose end was
never written, other makers' entries. fsck.exfat finds such volumes in
order, which is checked wherever one is made.

What the driver wrote is judged by programs that know nothing of it:
fsck.exfat (exfatprogs) for the structure, and The Sleuth Kit's fls and
icat for the files.
"""

import os
import re
import shutil
import struct
import subprocess

NEEDED = ("mkfs.exfat", "fsck.exfat", "fls", "icat")
# (mkfs.exfat believes the locale about the label it is given)
ENV = dict(os.environ, LC_ALL="C.UTF-8")


def tools():
    return all(shutil.which(t) for t in NEEDED)


def rotated(data, bits, start=0):
    """The format's one checksum, in 16 and in 32 bits"""
    top, mask, s = bits - 1, (1 << bits) - 1, start
    for b in data:
        s = ((s >> 1 | (s & 1) << top) + b) & mask
    return s


def copy_held(src, dst, at, to, n):
    """n bytes from one file into another, leaving out what is a hole in
    the first: a card of 64 GiB with a few photos on it takes no longer
    than the photos"""
    end = at + n
    while at < end:
        try:
            first = os.lseek(src.fileno(), at, os.SEEK_DATA)
        except OSError:                  # nothing but a hole from here on
            break
        last = min(os.lseek(src.fileno(), first, os.SEEK_HOLE), end)
        while first < last:
            b = os.pread(src.fileno(), min(last - first, 1 << 20), first)
            os.pwrite(dst.fileno(), b, first - end + n + to)
            first += len(b)
        at = max(last, first)


def make(path, mib, cluster=None, label=None, sectors=None):
    """An empty volume by mkfs.exfat in a file of its own"""
    with open(path, "wb") as f:
        f.truncate(sectors * 512 if sectors else mib * 1024 * 1024)
    cmd = ["mkfs.exfat", "-q"]
    if cluster:
        cmd += ["-c", str(cluster)]
    if os.path.getsize(path) < 8 << 20:
        # (it starts the table and the clusters at whole megabytes, unless
        # told otherwise)
        cmd += ["-b", str(max(cluster or 4096, 4096))]
    if label:
        cmd += ["-L", label]
    r = subprocess.run(cmd + [path], capture_output=True, text=True, env=ENV)
    if r.returncode:
        raise RuntimeError("mkfs.exfat: " + r.stdout + r.stderr)


def make_card(path, mib, start=2048, **kw):
    """A card as it is sold: a partition table, and in it one partition
    of the kind that means NTFS or exFAT. Where it starts, in sectors."""
    part = path + ".part"
    count = mib * 2048 - start
    make(part, 0, sectors=count, **kw)
    table = bytearray(512)
    struct.pack_into("<BBBBBBBBII", table, 446, 0, 0, 0, 0, 7, 0, 0, 0,
                     start, count)
    table[510:] = b"\x55\xAA"
    with open(path, "wb") as f, open(part, "rb") as p:
        f.truncate(mib << 20)
        f.write(table)
        f.flush()
        copy_held(p, f, 0, start * 512, count * 512)
    os.unlink(part)
    return start


class Volume:
    """A volume being filled. 'at': where it starts in the file, in
    bytes."""

    def __init__(self, path, at=0):
        self.f = open(path, "r+b")
        self.at = at
        boot = self._read(0, 512)
        assert boot[3:11] == b"EXFAT   "
        self.sector = 1 << boot[108]
        self.cluster = self.sector << boot[109]
        self.table, _, self.heap, self.clusters, self.root = \
            struct.unpack_from("<5I", boot, 80)
        self.dirs = {"": [self.root, None]}
        self.used = {self.root: 1}
        root = self._read(self._where(self.root), self.cluster)
        for i in range(0, len(root), 32):
            e = root[i:i + 32]
            clus, size = struct.unpack_from("<IQ", e, 20)
            if e[0] == 0x81:
                self.bitmap = clus
                self.bits = bytearray(self._read(self._where(clus), size))
            elif e[0] == 0x82:
                self.capital = self._capitals(
                    self._read(self._where(clus), size))
            elif e[0] == 0:
                self.used[self.root] = i // 32
                break
        self.next = self.clusters // 8

    def _read(self, at, n):
        self.f.seek(self.at + at)
        return self.f.read(n)

    def _write(self, at, data):
        self.f.seek(self.at + at)
        self.f.write(data)

    def _where(self, c):
        return self.heap * self.sector + (c - 2) * self.cluster

    @staticmethod
    def _capitals(raw):
        table, units = [], struct.unpack("<%dH" % (len(raw) // 2), raw)
        i = 0
        while i < len(units):
            if units[i] == 0xFFFF and i + 1 < len(units):
                table += range(len(table), len(table) + units[i + 1])
                i += 1
            else:
                table.append(units[i])
            i += 1
        return table + list(range(len(table), 65536))

    def allocate(self, n, apart=0):
        """n clusters, with 'apart' free ones left between every two"""
        got, c = [], self.next
        while len(got) < n:
            assert c < self.clusters, "the volume is full"
            if self.bits[c >> 3] >> (c & 7) & 1:
                c += 1
                continue
            self.bits[c >> 3] |= 1 << (c & 7)
            got.append(c + 2)
            c += 1 + apart
        self.next = c
        return got

    def read(self, clusters, off, n):
        """What a file of these clusters holds at 'off'"""
        out = b""
        while len(out) < n:
            at = off + len(out)
            room = self.cluster - at % self.cluster
            out += self._read(self._where(clusters[at // self.cluster])
                              + at % self.cluster, min(room, n - len(out)))
        return out

    def _chain(self, clusters):
        for c, to in zip(clusters, clusters[1:] + [0xFFFFFFFF]):
            self._write(self.table * self.sector + c * 4,
                        struct.pack("<I", to))

    def _enter(self, folder, entries):
        """Entries into a directory made here, of one cluster"""
        c, n = self.dirs[folder][0], self.used[self.dirs[folder][0]]
        assert (n + len(entries) // 32) * 32 < self.cluster
        self._write(self._where(c) + n * 32, entries)
        self.used[c] = n + len(entries) // 32

    def add(self, path, data=None, size=None, valid=None, pieces=None,
            apart=None, chained=False, attributes=0x20, extra=b"",
            when=(2026, 7, 14, 12, 30, 45)):
        """A file of 'data', or of 'size' bytes with 'pieces' ({offset:
        bytes}) in them and nothing written for the rest. 'apart': its
        clusters are that far from each other; 'chained': next to each
        other, and yet in the table."""
        folder, name = path.rsplit("/", 1)
        if data is not None:
            size, pieces = len(data), {0: data} if data else {}
        n = -(-size // self.cluster)
        clusters = self.allocate(n, apart or 0)
        whole = not chained and \
            clusters == list(range(clusters[0], clusters[0] + n)) \
            if clusters else False
        if clusters and not whole:
            self._chain(clusters)
        for at, b in (pieces or {}).items():
            while b:
                room = self.cluster - at % self.cluster
                self._write(self._where(clusters[at // self.cluster])
                            + at % self.cluster, b[:room])
                at, b = at + min(room, len(b)), b[room:]
        self._set(folder, name, attributes, clusters, whole, size,
                  size if valid is None else valid, when, extra)
        return clusters

    def mkdir(self, path, when=(2026, 7, 14, 12, 30, 44)):
        folder, name = path.rsplit("/", 1)
        clusters = self.allocate(1)
        self._write(self._where(clusters[0]), bytes(self.cluster))
        self.dirs[path] = clusters
        self.used[clusters[0]] = 0
        self._set(folder, name, 0x10, clusters, True, self.cluster,
                  self.cluster, when, b"")

    def _set(self, folder, name, attributes, clusters, whole, size, valid,
             when, extra):
        y, mo, d, h, mi, s = when
        stamp = (y - 1980) << 25 | mo << 21 | d << 16 | h << 11 | mi << 5 \
            | s // 2
        raw = name.encode("utf-16-le")
        units = struct.unpack("<%dH" % (len(raw) // 2), raw)
        hashed = rotated(struct.pack("<%dH" % len(units), *(
            self.capital[u] for u in units)), 16)
        names = b"".join(
            b"\xC1\0" + raw[i:i + 30].ljust(30, b"\0")
            for i in range(0, len(raw), 30))
        second = struct.pack(
            "<BBBBHHQIIQ", 0xC0, 3 if whole else 1, 0, len(units), hashed, 0,
            valid, 0, clusters[0] if clusters else 0, size) + names + extra
        odd = s % 2 * 100
        first = bytearray(struct.pack(
            "<BBHHHIIIBBBBB7x", 0x85, len(second) // 32, 0, attributes, 0,
            stamp, stamp, stamp, odd, odd, 0x88, 0x88, 0x88))
        whole_set = first[:2] + first[4:] + second
        struct.pack_into("<H", first, 2, rotated(whole_set, 16))
        self._enter(folder, bytes(first) + second)

    def close(self):
        self._write(self._where(self.bitmap), bytes(self.bits))
        self.f.close()


# --- what other programs find ----------------------------------------------

def check(path, at=0):
    """What fsck.exfat has to say against a volume: "" = nothing"""
    whole = path
    if at:
        whole, size = path + ".part", os.path.getsize(path) - at
        with open(path, "rb") as f, open(whole, "wb") as p:
            p.truncate(size)
            copy_held(f, p, at, 0, size)
    r = subprocess.run(["fsck.exfat", "-n", whole], capture_output=True,
                       text=True, errors="replace", env=ENV)
    said = r.stdout + r.stderr
    if at:
        os.unlink(whole)
    return "" if r.returncode == 0 and ": clean" in said else said


def account(path, at=0, contents=None):
    """The books of a volume, which fsck.exfat does not keep: every
    cluster belongs to one thing at most, and the bitmap marks those that
    belong to something and no others. ([what is wrong], {path: (size,
    valid, in one piece, pieces)}, bytes free). With a dictionary for
    'contents', every file's go there."""
    v = Volume(path, at)
    wrong, seen, owner = [], {}, {}
    fat = struct.unpack("<%dI" % (v.clusters + 2), v._read(
        v.table * v.sector, (v.clusters + 2) * 4))

    def take(first, whole, size, what):
        n, c, got = -(-size // v.cluster), first, []
        while len(got) < n or not size:
            if not 2 <= c < v.clusters + 2:
                wrong.append("%s: a chain that leads to %#x" % (what, c))
                break
            if c in owner:
                wrong.append("%s and %s: both have cluster %d"
                             % (what, owner[c], c))
                break
            owner[c] = what
            got.append(c)
            c = c + 1 if whole else fat[c]
            if not whole and c == 0xFFFFFFFF:
                if len(got) < n:
                    wrong.append("%s: %d clusters of %d" % (what, len(got),
                                                            n))
                break
        else:
            if n and not whole:
                wrong.append("%s: the chain goes on behind it" % what)
        return got

    def folder(name, clusters):
        raw = b"".join(v._read(v._where(c), v.cluster) for c in clusters)
        i, ended = 0, False
        while i < len(raw):
            kind = raw[i]
            if ended and kind:
                wrong.append("%s/: an entry behind the end" % name)
                return
            ended |= kind == 0
            clus, size = struct.unpack_from("<IQ", raw, i + 20)
            if kind in (0x81, 0x82):
                take(clus, False, size, "a table")
            if kind != 0x85:
                if kind in (0xC0, 0xC1):
                    wrong.append("%s/: part of a set with no beginning"
                                 % name)
                i += 32
                continue
            n = 32 * (1 + raw[i + 1])
            e = raw[i:i + n]
            units = b"".join(e[k + 2:k + 32] for k in range(64, n, 32)
                             if e[k] == 0xC1)[:2 * e[35]]
            child = name + "/" + units.decode("utf-16-le", "replace")
            if rotated(e[:2] + e[4:], 16) != struct.unpack_from(
                    "<H", e, 2)[0]:
                wrong.append("%s: the checksum" % child)
            capitals = struct.pack("<%dH" % e[35], *(
                v.capital[u] for u in struct.unpack("<%dH" % e[35], units)))
            if rotated(capitals, 16) != struct.unpack_from("<H", e, 36)[0]:
                wrong.append("%s: the hash of its name" % child)
            valid, = struct.unpack_from("<Q", e, 40)
            clus, size = struct.unpack_from("<IQ", e, 52)
            got = take(clus, bool(e[33] & 2), size, child) if size else []
            if not size and (clus or e[33] & 2):
                wrong.append("%s: empty, and has clusters" % child)
            if valid > size or not e[33] & 1:
                wrong.append("%s: %d bytes valid of %d, flags %d"
                             % (child, valid, size, e[33]))
            for k in range(64, n, 32):
                if e[k] == 0xE1:
                    c, more = struct.unpack_from("<IQ", e, k + 20)
                    take(c, bool(e[k + 1] & 2), more, child + " (addition)")
            pieces = sum(b != a + 1 for a, b in zip(got, got[1:])) + bool(got)
            isdir = e[4] & 0x10
            if child in seen:
                wrong.append("%s: there twice" % child)
            seen[child] = (size, valid, bool(e[33] & 2), pieces)
            if contents is not None and not isdir and \
                    len(got) * v.cluster >= valid:
                contents[child] = v.read(got, 0, valid) + bytes(size - valid)
            if isdir:
                if size != valid or size % v.cluster or not size:
                    wrong.append("%s/: %d bytes, %d valid" % (child, size,
                                                              valid))
                folder(child, got)
            i += n

    folder("", take(v.root, False, 0, "/"))
    for c in range(2, v.clusters + 2):
        marked = v.bits[c - 2 >> 3] >> (c - 2 & 7) & 1
        if marked != (c in owner):
            wrong.append("cluster %d is marked %s and belongs to %s" % (
                c, "used" if marked else "free", owner.get(c, "nobody")))
    free = v.clusters - sum(bin(b).count("1") for b in v.bits)
    v.f.close()
    return wrong[:20], seen, free * v.cluster


def files(path, at=0, contents=True):
    """{path: contents}, None for a folder, as The Sleuth Kit finds them.
    (It knows nothing of a file's valid length: what was never written
    is whatever the clusters held before.)"""
    where = ["-f", "exfat", "-o", str(at // 512), path]
    out, folders = {}, [("", [])]
    while folders:
        # (one folder at a time: with -r it also looks into folders that
        # were removed, and says nothing of it)
        above, number = folders.pop()
        r = subprocess.run(["fls", "-u"] + where + number,
                           capture_output=True, env=ENV)
        for line in r.stdout.decode("utf-8", errors="replace").splitlines():
            m = re.match(r"\S/(\S) (\d+):\t(.*)$", line)
            if not m or m.group(3).startswith("$") or \
                    m.group(3).endswith(" (Volume Label Entry)"):
                continue
            name = above + "/" + m.group(3)
            if m.group(1) == "d":
                out[name] = None
                folders.append((name, [m.group(2)]))
            elif m.group(1) == "r":
                out[name] = subprocess.run(
                    ["icat"] + where + [m.group(2)],
                    capture_output=True).stdout if contents else b""
    return out


def _of_the_root(path, at, kind):
    """The first entry of a kind in the root directory, and the volume"""
    v = Volume(path, at)
    root = v._read(v._where(v.root), v.cluster)
    return v, next((root[i:i + 32] for i in range(0, len(root), 32)
                    if root[i] == kind), None)


def label(path, at=0):
    """What the volume is called"""
    v, e = _of_the_root(path, at, 0x83)
    v.f.close()
    return e[2:2 + 2 * e[1]].decode("utf-16-le") if e else ""


def capitals(path, at=0):
    """The table of capital letters as it lies there"""
    v, e = _of_the_root(path, at, 0x82)
    clus, size = struct.unpack_from("<IQ", e, 20)
    raw = v._read(v._where(clus), size)
    v.f.close()
    return raw


def state(path, at=0):
    """What the volume says of itself: (being written to, percent used)"""
    with open(path, "rb") as f:
        f.seek(at)
        boot = f.read(512)
    return bool(boot[106] & 2), boot[112]
