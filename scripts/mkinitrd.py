#!/usr/bin/env python3
"""Packs files into a ThreadOS initrd (the TIRD format).

Format: "TIRD" | u32 count | entries {name[16], u32 offset, u32 size} | data

Usage: mkinitrd.py output.img name=file [name=file ...]
       mkinitrd.py output.img --from full.img --without name [name ...]

The second makes an initrd out of another by leaving programs out: the one
that is given to people, without what only the tests run. A name the other
does not have is an error, so that the list cannot outlive its programs.
"""

import struct
import sys


def unpack(path):
    """[(name, contents)] of an initrd"""
    with open(path, "rb") as fh:
        data = fh.read()
    if data[:4] != b"TIRD":
        raise ValueError("%s is not an initrd" % path)
    files = []
    for i in range(struct.unpack_from("<I", data, 4)[0]):
        name, at, size = struct.unpack_from("<16sII", data, 8 + 24 * i)
        files.append((name.rstrip(b"\0").decode(), data[at:at + size]))
    return files


def main():
    if len(sys.argv) < 3:
        print(__doc__)
        return 1

    out_path = sys.argv[1]
    if sys.argv[2] == "--from":
        if len(sys.argv) < 6 or sys.argv[4] != "--without":
            print(__doc__)
            return 1
        files, without = unpack(sys.argv[3]), set(sys.argv[5:])
        missing = without - {name for name, _ in files}
        if missing:
            print("error: %s has no %s" % (sys.argv[3],
                                           ", ".join(sorted(missing))))
            return 1
        return pack(out_path, [f for f in files if f[0] not in without])

    files = []
    for spec in sys.argv[2:]:
        name, _, path = spec.partition("=")
        if not path:
            print(f"error: '{spec}' is not in the form name=file")
            return 1
        if len(name.encode()) > 15:
            print(f"error: the name '{name}' is too long (max 15 characters)")
            return 1
        files.append((name, open(path, "rb").read()))
    return pack(out_path, files)


def pack(out_path, files):
    header_size = 8 + 24 * len(files)
    out = bytearray(b"TIRD")
    out += struct.pack("<I", len(files))

    offset = header_size
    for name, data in files:
        out += struct.pack("<16sII", name.encode(), offset, len(data))
        offset += len(data)
    for _, data in files:
        out += data

    with open(out_path, "wb") as f:
        f.write(out)
    print(f"initrd: {len(files)} files, {len(out)} B -> {out_path}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
