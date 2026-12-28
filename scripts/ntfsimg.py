"""NTFS volumes for the tests: made and filled by somebody else's driver.

mkntfs makes an empty one and ntfscp puts a file in its root, which is
as far as the programs of ntfs-3g go without mounting it. The library
under them goes all the way, and is called from here: folders of
thousands of names, files in a thousand pieces, holes, compressed files,
second names, lengths that end before the file does. Nothing here knows
how any of that is written, which is the point - kernel/rust/ntfs.rs is
read against what another driver wrote.

What nothing on Linux writes - a file Windows compacted, one that is in
a cloud - is put together from what the library does have: attributes
and "reparse points" with any bytes in them.

ntfs-3g is GPL and stays on the machine that runs the tests.
"""

import ctypes
import glob
import mmap
import os
import shutil
import stat
import struct
import subprocess

NEEDED = ("mkntfs", "ntfsfix", "fls", "icat")
ENV = dict(os.environ, LC_ALL="C.UTF-8")

DATA, INDEX_ROOT, END = 0x80, 0x90, 0xFFFFFFFF
A_READONLY, A_HIDDEN, A_SYSTEM = 1, 2, 4
A_OFFLINE, A_COMPRESSED = 0x1000, 0x800
ROOT = 5

_lib = None


def _library():
    """The library, whatever its number is this year"""
    global _lib
    if _lib is None:
        found = sorted(glob.glob("/usr/lib/*/libntfs-3g.so.*") +
                       glob.glob("/lib/*/libntfs-3g.so.*") +
                       glob.glob("/usr/lib*/libntfs-3g.so.*"))
        if not found:
            return None
        lib = ctypes.CDLL(found[0], use_errno=True)
        p, i, l, s = (ctypes.c_void_p, ctypes.c_int, ctypes.c_int64,
                      ctypes.c_char_p)
        for name, result, args in (
                ("ntfs_mount", p, (s, ctypes.c_ulong)),
                ("ntfs_umount", i, (p, i)),
                ("ntfs_inode_open", p, (p, ctypes.c_uint64)),
                ("ntfs_inode_close", i, (p,)),
                ("ntfs_pathname_to_inode", p, (p, p, s)),
                ("ntfs_create", p, (p, ctypes.c_uint32, p, ctypes.c_uint8,
                                    ctypes.c_uint32)),
                ("ntfs_link", i, (p, p, p, ctypes.c_uint8)),
                ("ntfs_delete", i, (p, s, p, p, p, ctypes.c_uint8)),
                ("ntfs_attr_open", p, (p, ctypes.c_uint32, p,
                                       ctypes.c_uint32)),
                ("ntfs_attr_pwrite", l, (p, l, l, p)),
                ("ntfs_attr_truncate", i, (p, l)),
                ("ntfs_attr_pclose", i, (p,)),
                ("ntfs_attr_close", None, (p,)),
                ("ntfs_attr_add", i, (p, ctypes.c_uint32, p, ctypes.c_uint8,
                                      p, l)),
                ("ntfs_set_ntfs_attrib", i, (p, p, ctypes.c_size_t, i)),
                ("ntfs_set_ntfs_reparse_data", i, (p, p, ctypes.c_size_t, i)),
                ("ntfs_set_ntfs_dos_name", i, (p, p, p, ctypes.c_size_t, i)),
                ("ntfs_inode_set_times", i, (p, p, ctypes.c_size_t, i)),
                ("ntfs_volume_rename", i, (p, p, i))):
            f = getattr(lib, name)
            f.restype, f.argtypes = result, args
        _lib = lib
    return _lib


def tools():
    return all(shutil.which(t) for t in NEEDED) and _library() is not None


def make(path, mib, cluster=None, label=None, sectors=None, start=0,
         sector=512):
    """An empty volume by mkntfs in a file of its own"""
    with open(path, "wb") as f:
        f.truncate(sectors * 512 if sectors else mib << 20)
    cmd = ["mkntfs", "-F", "-Q", "-q", "-p", str(start), "-H", "255",
           "-S", "63", "-s", str(sector)]
    if cluster:
        cmd += ["-c", str(cluster)]
    if label:
        cmd += ["-L", label]
    r = subprocess.run(cmd + [path], capture_output=True, text=True, env=ENV)
    if r.returncode:
        raise RuntimeError("mkntfs: " + r.stdout + r.stderr)
    return path


def _units(name):
    raw = name.encode("utf-16-le", "surrogatepass")
    return ctypes.create_string_buffer(raw + b"\0\0"), len(raw) // 2


def filetime(when):
    """(year, month, day, hour, minute, second) in Windows' count"""
    import calendar
    return (calendar.timegm(tuple(when) + (0, 0, 0)) + 11644473600) * 10**7


class Volume:
    """An NTFS volume open to be filled"""

    def __init__(self, path):
        self.lib = _library()
        self.path, self.cuts = path, []
        self.vol = self.lib.ntfs_mount(path.encode(), 0)
        if not self.vol:
            raise OSError(ctypes.get_errno(), "ntfs_mount", path)
        # That files in a folder marked compressed become so is a wish
        # the program that mounts it has to state: bit 6 of its state,
        # which is the third word of the structure
        state = ctypes.cast(self.vol, ctypes.POINTER(ctypes.c_ulong))
        state[2] |= 1 << 6

    def _want(self, ok, what):
        if not ok:
            raise OSError(ctypes.get_errno(), what)
        return ok

    def _open(self, path):
        if path in ("", "/"):
            ni = self.lib.ntfs_inode_open(self.vol, ROOT)
        else:
            ni = self.lib.ntfs_pathname_to_inode(self.vol, None,
                                                 path.encode())
        return self._want(ni, "open " + path)

    def _close(self, ni):
        self._want(self.lib.ntfs_inode_close(ni) == 0, "close")

    def _new(self, path, kind):
        folder, _, name = path.rpartition("/")
        raw, n = _units(name)
        where = self._open(folder)
        ni = self.lib.ntfs_create(where, 0, raw, n, kind)
        self._want(ni, "create " + path)
        self._close(where)
        return ni

    def _finish(self, ni, when, attributes):
        if attributes is not None:
            raw = struct.pack("<I", attributes)
            self._want(self.lib.ntfs_set_ntfs_attrib(
                ni, ctypes.create_string_buffer(raw, 4), 4, 0) == 0,
                "attributes")
        if when:
            t = filetime(when)
            raw = struct.pack("<4Q", t, t, t, t)
            self._want(self.lib.ntfs_inode_set_times(
                ni, ctypes.create_string_buffer(raw, 32), 32, 0) == 0,
                "times")
        self._close(ni)

    def mkdir(self, path, when=(2026, 7, 14, 12, 30, 44), attributes=None):
        self._finish(self._new(path, stat.S_IFDIR), when, attributes)

    def add(self, path, data=b"", size=None, at=0, when=(2026, 7, 14, 12, 30,
                                                         44),
            attributes=None, reparse=None, stream=None, written=None):
        """A file with 'data' from 'at' on, as long as 'size' says: what
        was never written is a hole. With 'written' the volume says that
        only so much of the data was: the rest is what somebody else left
        in the clusters, and not to be shown"""
        ni = self._new(path, stat.S_IFREG)
        self._pour(ni, data, at, size)
        if written is not None:
            # (the structure begins with the number of its record)
            number = ctypes.cast(ni, ctypes.POINTER(ctypes.c_uint64))[0]
            self.cuts.append((number, len(data), written))
        if stream:
            raw, n = _units(stream[0])
            self._want(self.lib.ntfs_attr_add(
                ni, DATA, raw, n, ctypes.create_string_buffer(stream[1]),
                len(stream[1])) == 0, "stream")
        if reparse:
            self._want(self.lib.ntfs_set_ntfs_reparse_data(
                ni, ctypes.create_string_buffer(reparse, len(reparse)),
                len(reparse), 0) == 0, "reparse")
        self._finish(ni, when, attributes)

    def _pour(self, ni, data, at=0, size=None):
        na = self._want(self.lib.ntfs_attr_open(ni, DATA, None, 0), "data")
        if size is not None and not data:
            self._want(self.lib.ntfs_attr_truncate(na, size) == 0, "size")
        done = 0
        while done < len(data):
            piece = data[done:done + (1 << 20)]
            n = self.lib.ntfs_attr_pwrite(na, at + done, len(piece), piece)
            self._want(n > 0, "write")
            done += n
        self._want(self.lib.ntfs_attr_pclose(na) == 0, "finish")
        if size is not None and data and size != at + len(data):
            self._want(self.lib.ntfs_attr_truncate(na, size) == 0, "size")
        self.lib.ntfs_attr_close(na)

    def write(self, path, at, data, size=None):
        ni = self._open(path)
        self._pour(ni, data, at, size)
        self._close(ni)

    def link(self, path, other):
        """A second name for the same file"""
        folder, _, name = other.rpartition("/")
        raw, n = _units(name)
        ni, where = self._open(path), self._open(folder)
        self._want(self.lib.ntfs_link(ni, where, raw, n) == 0, "link")
        self._close(ni)
        self._close(where)

    def dos_name(self, path, name):
        """The name of eight letters and three that Windows gives a file
        with a long one, next to it"""
        ni, where = self._open(path), self._open(path.rpartition("/")[0])
        # (it closes both)
        self._want(self.lib.ntfs_set_ntfs_dos_name(
            ni, where, name.encode(), len(name), 0) == 0, "short name")

    def remove(self, path):
        folder, _, name = path.rpartition("/")
        raw, n = _units(name)
        ni, where = self._open(path), self._open(folder)
        # (it closes both)
        self._want(self.lib.ntfs_delete(self.vol, path.encode(), ni, where,
                                        raw, n) == 0, "delete")

    def scatter(self, files, piece):
        """Files that grow a piece at a time in turn, so that none of
        them is next to itself: [(path, contents), ...]"""
        for path, _ in files:
            self.add(path)
        inodes = [self._open(path) for path, _ in files]
        streams = [self._want(self.lib.ntfs_attr_open(ni, DATA, None, 0),
                              "data") for ni in inodes]
        for at in range(0, max(len(d) for _, d in files), piece):
            for na, (path, d) in zip(streams, files):
                b = d[at:at + piece]
                if b:
                    self._want(self.lib.ntfs_attr_pwrite(
                        na, at, len(b), b) == len(b), "write " + path)
        for na, ni in zip(streams, inodes):
            self._want(self.lib.ntfs_attr_pclose(na) == 0, "finish")
            self.lib.ntfs_attr_close(na)
            self._close(ni)

    def close(self):
        self._want(self.lib.ntfs_umount(self.vol, 0) == 0, "umount")
        # The library has no way to leave a file so: into its record
        if self.cuts:
            with open(self.path, "r+b") as f, \
                    mmap.mmap(f.fileno(), 0) as image:
                for number, size, written in self.cuts:
                    for at in _written_at(image, number, size):
                        struct.pack_into("<Q", image, at, written)


def _written_at(image, number, size):
    """Where the record of a file has how much of its data was written:
    one place, and another where the table's copy is long enough"""
    found = []
    at = image.find(b"FILE")
    while at >= 0:
        if at % 1024 == 0 and \
                struct.unpack_from("<I", image, at + 44)[0] == number:
            a = at + struct.unpack_from("<H", image, at + 20)[0]
            while struct.unpack_from("<I", image, a)[0] not in (DATA, END):
                a += struct.unpack_from("<I", image, a + 4)[0]
            if struct.unpack_from("<I", image, a)[0] == DATA and \
                    image[a + 8] and struct.unpack_from(
                        "<2Q", image, a + 48) == (size, size):
                # (the last two bytes of a sector are kept elsewhere)
                assert a // 512 == (a + 64) // 512
                found.append(a + 56)
        at = image.find(b"FILE", at + 4)
    assert found, "no record of file %d" % number
    return found


def text(rng, n):
    """What packs, with stretches that do not"""
    words = (b"raport ", b"The quick ", bytes(9), b"ThreadOS\n", b"abcabcabc")
    out = []
    while n > 0:
        w = rng.randbytes(rng.randrange(1, 9000)) if not rng.randrange(40) \
            else rng.choice(words) * rng.randrange(1, 600)
        out.append(w[:n])
        n -= len(w)
    return b"".join(out)


def fill(v, rng, cluster, scale):
    """Everything a volume can have on it, by another driver, a 'scale'
    of 1 being a few megabytes: {path: its contents, None for a folder,
    or the number of the error it has to be refused with}"""
    want = {}

    def folder(path, **how):
        v.mkdir(path, **how)
        want[path] = None

    def put(path, data=b"", **how):
        v.add(path, data, **how)
        whole = bytes(how.get("at", 0)) + data
        if "written" in how:
            whole = data[:how["written"]] + bytes(len(data) - how["written"])
        size = how.get("size", len(whole))
        want[path] = whole[:size] + bytes(size - len(whole[:size]))

    put("/hello.txt", b"Hello from Windows\r\n")
    put("/empty")
    put("/noise.bin", rng.randbytes(int(300_001 * scale)))
    folder("/Users")
    folder("/Users/\u017b\u00f3\u0142\u0107 i ja\u017a\u0144")
    put("/Users/\u017b\u00f3\u0142\u0107 i ja\u017a\u0144/Zdj\u0119cie "
        "\U0001F4F7.jpg", rng.randbytes(20_000))
    put("/Users/" + "\u732b" * 200 + ".jpeg", b"a name of six hundred bytes")
    # Two that only a system with other ideas of names keeps apart
    put("/Users/README", b"in capitals")
    put("/Users/readme", b"in small letters")
    put("/hole.bin", b"the end of it", at=int(900_000 * scale))
    put("/longer.bin", b"x" * 5000, size=300_000)
    put("/never written.bin", b"what somebody else had there" * 9000,
        written=70_001)
    put("/not one byte written.bin", rng.randbytes(50_000), written=0)
    put("/streams.txt", b"main", stream=("Zone.Identifier", b"ZoneId=3\r\n"))
    put("/A long name for DOS.text", b"dos")
    v.dos_name("/A long name for DOS.text", "ALONGN~1.TEX")
    v.link("/hello.txt", "/Users/a second name.txt")
    want["/Users/a second name.txt"] = want["/hello.txt"]

    # Folders whose names take blocks of their own, one of them thinned
    # out again, which leaves blocks behind that are not in use
    folder("/many")
    for i in range(int(700 * scale)):
        put("/many/file number %05d.txt" % i, b"%d" % i)
    for i in range(0, int(700 * scale), 3):
        if i % 100:
            v.remove("/many/file number %05d.txt" % i)
            del want["/many/file number %05d.txt" % i]

    # Files in so many pieces that the list of them is in many records
    size = int(600 * scale) * max(cluster, 1024)
    if cluster <= 16384:
        a, b = rng.randbytes(size), rng.randbytes(size - 1000)
        v.scatter([("/one", a), ("/two", b)], max(cluster, 1024))
        want["/one"], want["/two"] = a, b
    if cluster <= 4096:
        folder("/packed", attributes=A_COMPRESSED)
        put("/packed/text", text(rng, 300_001))
        put("/packed/noise", rng.randbytes(100_000))
        put("/packed/little", b"it stays in the record")
        a = text(rng, int(1_500_000 * scale))
        b = text(rng, int(1_400_000 * scale))
        v.scatter([("/packed/log 1", a), ("/packed/log 2", b)], 13107)
        want["/packed/log 1"], want["/packed/log 2"] = a, b

    # What is not in the file: compacted by Windows, away in a cloud
    for path, reparse, attributes in (
            ("/compacted.dll", struct.pack("<IHH4I", 0x80000017, 16, 0,
                                           1, 2, 1, 0), None),
            ("/away.docx", struct.pack("<IHH4I", 0x9000001A, 16, 0,
                                       0, 0, 0, 0), A_OFFLINE)):
        v.add(path, size=70_000, reparse=reparse, attributes=attributes)
        want[path] = 38
    return want


def files(path, at=0):
    """What The Sleuth Kit finds: {path: contents, or None for a folder}"""
    listing = subprocess.run(["fls", "-o", str(at), "-f", "ntfs", "-r", "-p",
                              "-u", path], capture_output=True, env=ENV)
    out = {}
    for line in listing.stdout.decode("utf-8", "surrogateescape").split("\n"):
        # "r/r 64-128-2:\tfolder/name", with ":stream" at the end of one
        # that is not the contents
        kind, _, rest = line.partition(" ")
        where, _, name = rest.partition(":\t")
        parts = where.split("-")
        if len(parts) < 3 or name.startswith("$") or \
                ":" in name.rpartition("/")[2]:
            continue
        if kind.endswith("d"):
            if parts[1] == "144":
                out[name] = None
        elif parts[1] == "128":
            r = subprocess.run(["icat", "-o", str(at), "-f", "ntfs", path,
                                where], capture_output=True)
            out[name] = r.stdout
    return out
