"""What t_python runs with CPython on ThreadOS and with the same release
of CPython on this machine (Linux, glibc): every line it prints has to
be the same on both. It goes through the parts of Python that lean on
the system underneath - arithmetic in C, the hash and compression
modules built from their libraries, sqlite, threads, files, processes,
sockets and TLS - and prints only what does not depend on where it runs.

    python pyprog.py SERVER TCP_PORT TLS_PORT CA_FILE WORK_DIR

SERVER is the address of the test's echo servers: this machine, as the
program sees it (127.0.0.1 here, 10.0.2.2 from QEMU's network).
"""

import sys

SERVER, TCP_PORT, TLS_PORT, CA_FILE, WORK = (
    sys.argv[1], int(sys.argv[2]), int(sys.argv[3]), sys.argv[4], sys.argv[5])


SAID = []


def say(*what):
    """A line on the standard output, and kept for pyprog.out, which the
    test reads off the disk afterwards - so the file system has a say too"""
    line = " ".join(str(w) for w in what)
    SAID.append(line)
    print(line, flush=True)


say("python", "%d.%d.%d" % sys.version_info[:3], sys.implementation.name)

# --- numbers ----------------------------------------------------------
import math
import fractions
import decimal

say("int", pow(3, 100003, 10 ** 9 + 7), sum(map(int, str(math.factorial(300)))),
    (7 ** 222).bit_length(), divmod(-(10 ** 40) - 3, 97))
say("float", repr(0.1 + 0.2), repr(math.sqrt(2.0)), (1.5).hex(),
    float.fromhex("0x1.fffffffffffffp+1023"), repr(math.fsum([0.1] * 10)),
    "%.17g" % (2.0 / 3.0), round(2.675, 2), format(1e300 * 1e10))
say("float-parse", float("1.7976931348623157e308"), float("4.9e-324"),
    repr(float("0.1000000000000000055511151231257827")))
decimal.getcontext().prec = 60
say("decimal", decimal.Decimal(1) / decimal.Decimal(7),
    decimal.Decimal(2).sqrt(), decimal.Decimal("1.30") + decimal.Decimal("1.20"),
    type(decimal.Decimal(1)).__module__)
say("fraction", sum(fractions.Fraction(1, n) for n in range(1, 31)))
say("complex", (1 + 2j) * (3 - 4j), abs(3 + 4j))

# --- text -------------------------------------------------------------
import re
import unicodedata
import json
import textwrap
import difflib

say("re", re.findall(r"(\w+)@(\w+)\.org", "a@b.org, cc@dd.org; x@y.com"),
    re.sub(r"(\d+)", lambda m: str(int(m.group(1)) * 2), "1 22 333"),
    bool(re.fullmatch(r"(?i)thread(os)?", "THREADOS")))
word = "Zażółć gęślą jaźń"
say("unicode", len(word), len(word.encode("utf-8")),
    unicodedata.name("ą"), len(unicodedata.normalize("NFD", word)),
    word.upper().encode("utf-8").hex()[:32], unicodedata.unidata_version)
say("json", json.dumps({"b": [1, 2.5, None, True], "a": "é", "c": {}},
                       sort_keys=True),
    json.loads('{"x": [1e3, -0.0, "\\u0041"]}'))
say("textwrap", textwrap.wrap("the quick brown fox jumps over the lazy dog", 12))
say("difflib", list(difflib.unified_diff(["a\n", "b\n", "c\n"],
                                         ["a\n", "B\n", "c\n"], n=0))[2:])
say("format", f"{12345.6789:,.2f}|{255:#010x}|{'x':>4}|{3.0:g}|{1e-7:e}")

# --- bytes: hashes, compression, encodings ----------------------------
import hashlib
import hmac
import zlib
import gzip
import base64
import struct
import binascii

blob = b"ThreadOS " * 4096 + bytes(range(256))
say("sha256", hashlib.sha256(blob).hexdigest())
say("sha512", hashlib.sha512(blob).hexdigest()[:64])
say("sha3", hashlib.sha3_256(blob).hexdigest())
say("blake2", hashlib.blake2b(blob, digest_size=20).hexdigest())
say("md5", hashlib.md5(blob, usedforsecurity=False).hexdigest(),
    hashlib.sha1(blob).hexdigest())
say("hmac", hmac.new(b"key", blob, "sha256").hexdigest())
say("pbkdf2", hashlib.pbkdf2_hmac("sha256", b"secret", b"salt", 1000).hex())
packed = zlib.compress(blob, 9)
say("zlib", zlib.crc32(blob), zlib.adler32(blob), zlib.decompress(packed) == blob,
    len(packed) < len(blob) // 50)
say("gzip", gzip.decompress(gzip.compress(blob, mtime=0)) == blob)
say("base64", base64.b64encode(blob[-40:]).decode(), base64.b32encode(b"ThreadOS").decode())
say("struct", struct.pack("<iQd3s", -2, 2 ** 63 + 5, 0.5, b"abc").hex(),
    struct.unpack(">hI", b"\xff\xfe\x00\x00\x01\x00"), binascii.crc_hqx(blob, 0))

# --- containers, standard library -------------------------------------
import collections
import itertools
import heapq
import bisect
import random
import datetime
import dataclasses
import enum
import tomllib
import csv
import io
import pickle

say("collections", collections.Counter("mississippi").most_common(3),
    list(collections.deque(range(10), maxlen=3)))
say("itertools", list(itertools.islice(itertools.permutations("abcd", 2), 5)),
    list(itertools.accumulate([1, 2, 3, 4], lambda a, b: a * b)))
heap = [5, 1, 8, 3, 9, 2]
heapq.heapify(heap)
say("heapq", [heapq.heappop(heap) for _ in range(3)], bisect.bisect([1, 3, 5, 7], 4))
random.seed(20261214)
say("random", random.random(), random.randint(1, 10 ** 12),
    random.sample(range(100), 5), random.choice("warp weft".split()))
day = datetime.date(2026, 12, 14)
moment = datetime.datetime(2026, 12, 14, 17, 41, 11, 123456,
                           tzinfo=datetime.timezone(datetime.timedelta(hours=1)))
say("datetime", day.isoformat(), day.weekday(), day + datetime.timedelta(days=100),
    moment.astimezone(datetime.timezone.utc).isoformat(),
    moment.strftime("%A %d %B %Y %H:%M:%S %j"),
    datetime.datetime.strptime("2024-02-29", "%Y-%m-%d"))


@dataclasses.dataclass(order=True)
class Knot:
    thread: int
    name: str = "knot"


class Colour(enum.Flag):
    RED = 1
    GREEN = 2
    BLUE = 4


say("dataclass", sorted([Knot(3), Knot(1, "a")]), Colour.RED | Colour.BLUE)
say("tomllib", tomllib.loads('a = 1\n[b]\nc = ["x", 2.5]\nd = 1979-05-27T07:32:00Z'))
rows = list(csv.reader(io.StringIO('a,"b,c",d\n1,"2\n3",4\n')))
say("csv", rows)
say("pickle", pickle.loads(pickle.dumps({"k": [1, (2, 3)], "s": {4}})))

# --- errors -----------------------------------------------------------
import traceback

try:
    {}["missing"]
except KeyError as e:
    say("exception", traceback.format_exception_only(e)[-1].strip())
try:
    compile("x = (1,\n", "<test>", "exec")
except SyntaxError as e:
    say("syntax", e.msg, e.lineno)

# --- sqlite -----------------------------------------------------------
import sqlite3

db = sqlite3.connect(":memory:")
db.execute("create table knot (id integer primary key, thread text, weight real)")
db.executemany("insert into knot (thread, weight) values (?, ?)",
               [("warp", 1.5), ("weft", 2.25), ("warp", 3.0), ("weft", -1)])
say("sqlite", db.execute("select thread, count(*), sum(weight) from knot "
                         "group by thread order by thread").fetchall(),
    db.execute("select group_concat(id, '-') from knot where weight > 0").fetchone())

# --- threads ----------------------------------------------------------
import threading
import concurrent.futures

total = [0]
lock = threading.Lock()


def add(n):
    for i in range(n):
        with lock:
            total[0] += i


workers = [threading.Thread(target=add, args=(20000,)) for _ in range(8)]
for w in workers:
    w.start()
for w in workers:
    w.join()
say("threads", total[0])
with concurrent.futures.ThreadPoolExecutor(max_workers=4) as pool:
    say("pool", list(pool.map(lambda n: sum(range(n)), [10, 1000, 100000])))
local = threading.local()
seen = []


def remember(n):
    local.n = n
    seen.append(local.n)


ts = [threading.Thread(target=remember, args=(n,)) for n in range(5)]
for t in ts:
    t.start()
for t in ts:
    t.join()
say("thread-local", sorted(seen))

# --- files ------------------------------------------------------------
import os
import shutil
import pathlib
import tempfile

base = tempfile.mkdtemp(dir=WORK)
p = pathlib.Path(base, "notes")
p.mkdir()
(p / "a.txt").write_text("first line\nsecond line\n", encoding="utf-8")
with open(p / "b.bin", "wb") as f:
    f.write(blob)
    f.seek(5)
    f.write(b"XYZ")
shutil.copy(p / "a.txt", p / "c.txt")
os.rename(p / "c.txt", p / "d.txt")
with open(p / "b.bin", "rb") as f:
    f.seek(-4, os.SEEK_END)
    tail = f.read()
say("files", sorted(os.listdir(p)), os.path.getsize(p / "b.bin"),
    hashlib.sha256((p / "b.bin").read_bytes()).hexdigest()[:16], tail.hex(),
    (p / "d.txt").read_text().splitlines())
say("walk", sorted((os.path.relpath(r, base), sorted(fs)) for r, _, fs in os.walk(base)))
shutil.rmtree(base)
say("removed", os.path.exists(base))

# --- processes --------------------------------------------------------
import subprocess

child = subprocess.run([sys.executable, "-c",
                        "import sys; print(sys.argv[1:], 6 * 7); sys.exit(3)",
                        "one", "two"], capture_output=True, text=True)
say("subprocess", child.returncode, child.stdout.strip())
piped = subprocess.run([sys.executable, "-c",
                        "import sys; print(sys.stdin.read().upper())"],
                       input="through a pipe", capture_output=True, text=True)
say("pipe", piped.stdout.strip())

# --- network ----------------------------------------------------------
import socket
import ssl

with socket.create_connection((SERVER, TCP_PORT), timeout=30) as s:
    s.sendall(b"echo over TCP\n")
    got = b""
    while not got.endswith(b"\n"):
        got += s.recv(100)
say("tcp", got.decode().strip())
ctx = ssl.create_default_context(cafile=CA_FILE)
with socket.create_connection((SERVER, TLS_PORT), timeout=30) as raw:
    with ctx.wrap_socket(raw, server_hostname="threados.test") as s:
        s.sendall(b"echo over TLS\n")
        got = b""
        while not got.endswith(b"\n"):
            got += s.recv(100)
        say("tls", got.decode().strip(), s.version(),
            dict(x[0] for x in s.getpeercert()["subject"])["commonName"])

# --- asyncio ----------------------------------------------------------
import asyncio


async def echo_async():
    reader, writer = await asyncio.open_connection(SERVER, TCP_PORT)
    writer.write(b"echo through asyncio\n")
    await writer.drain()
    line = await reader.readline()
    writer.close()
    await writer.wait_closed()
    return line.decode().strip()


async def counting(n):
    await asyncio.sleep(0.01 * n)
    return n * n


async def main():
    squares = await asyncio.gather(*(counting(n) for n in range(5)))
    return squares, await echo_async()


say("asyncio", asyncio.run(main()))

# --- ctypes -----------------------------------------------------------
import ctypes


class Pair(ctypes.Structure):
    _fields_ = [("a", ctypes.c_int32), ("b", ctypes.c_double)]


buf = ctypes.create_string_buffer(b"threads", 16)
ctypes.memmove(buf, b"THR", 3)
arr = (ctypes.c_int * 5)(5, 4, 3, 2, 1)
say("ctypes", ctypes.sizeof(Pair), ctypes.sizeof(ctypes.c_long), buf.value,
    sum(arr), Pair(7, 0.25).b)

say("the end")
with open(os.path.join(WORK, "pyprog.out"), "w", encoding="utf-8") as out:
    out.write("\n".join(SAID) + "\n")
