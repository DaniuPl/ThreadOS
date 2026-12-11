#!/usr/bin/env python3
"""An Android boot image (boot.img) around the ARM64 kernel.

What a phone's bootloader boots - `fastboot boot threados-boot.img`
loads one into RAM and starts it without writing anything to the
phone - is not a kernel file but this: a header page, then the kernel,
the ramdisk and, for the older headers, the device tree, each from a
page boundary (AOSP's system/tools/mkbootimg, include/bootimg/
bootimg.h). Version 2 is what Qualcomm phones before Android 11 take,
the tree in the image; versions 3 and 4 what phones since take - a
4 KiB page, no addresses, the tree from the phone's own vendor_boot
partition, and version 4's room for a signature that an unlocked
bootloader does not ask for.

Written the way AOSP's mkbootimg writes it, field for field, so that
the two make the same bytes from the same files (t_arm64image holds
them against each other) - with nothing to sign: this is for a phone
whose bootloader is unlocked.

    mkbootimg.py --kernel Image --ramdisk initrd --header_version 4 \\
                 --cmdline "..." -o boot.img
"""

import argparse
import hashlib
import struct
import sys

MAGIC = b"ANDROID!"
ARGS = 512                 # cmdline in headers 0-2
EXTRA_ARGS = 1024          # ... and the rest of it
V1_SIZE, V2_SIZE = 1648, 1660
V3_SIZE, V4_SIZE = 1580, 1584
V3_PAGE = 4096             # every page of a version 3 or 4 image


def pad(data, page):
    return data + bytes(-len(data) % page)


def os_version(text):
    """"14.0.0" as the header keeps it: seven bits a number"""
    parts = [int(p) for p in text.split(".")[:3]] if text else []
    parts += [0] * (3 - len(parts))
    a, b, c = parts
    if not (a < 128 and b < 128 and c < 128):
        raise ValueError("os_version " + text)
    return a << 14 | b << 7 | c


def patch_level(text):
    """"2024-06" as the header keeps it: the year since 2000, the month"""
    if not text:
        return 0
    y, m = (int(p) for p in text.split("-")[:2])
    if not (0 <= y - 2000 < 128 and 0 < m <= 12):
        raise ValueError("os_patch_level " + text)
    return (y - 2000) << 4 | m


def boot_image(kernel, ramdisk=b"", header_version=4, cmdline="", dtb=None,
               base=0x10000000, kernel_offset=0x00008000,
               ramdisk_offset=0x01000000, second_offset=0x00F00000,
               tags_offset=0x00000100, dtb_offset=0x01F00000, pagesize=2048,
               os_ver="", os_patch="", board=""):
    """The image's bytes"""
    line = cmdline.encode() + b"\0"
    osv = os_version(os_ver) << 11 | patch_level(os_patch)
    if header_version in (3, 4):
        if len(line) > ARGS + EXTRA_ARGS:
            raise ValueError("the command line is too long")
        head = struct.pack("<8sIIII4II%ds" % (ARGS + EXTRA_ARGS), MAGIC,
                           len(kernel), len(ramdisk), osv,
                           V4_SIZE if header_version == 4 else V3_SIZE,
                           0, 0, 0, 0, header_version, line)
        if header_version == 4:
            head += struct.pack("<I", 0)        # no signature
        return (pad(head, V3_PAGE) + pad(kernel, V3_PAGE) +
                pad(ramdisk, V3_PAGE))
    if header_version not in (0, 1, 2):
        raise ValueError("header version %d" % header_version)
    if len(line) > ARGS + EXTRA_ARGS - 1:
        raise ValueError("the command line is too long")
    if header_version == 2 and not dtb:
        raise ValueError("a version 2 image carries the device tree")
    name = board.encode() + b"\0"
    if len(name) > 16:
        raise ValueError("the board's name is too long")
    # The id: SHA-1 over each part and its size, an absent part as a size
    # of 0 - what a bootloader may hold the image against
    sha = hashlib.sha1()
    parts = [kernel, ramdisk, None]                 # no second stage
    if header_version > 0:
        parts.append(None)                          # no recovery dtbo
    if header_version > 1:
        parts.append(dtb)
    for p in parts:
        if p:
            sha.update(p)
            sha.update(struct.pack("<I", len(p)))
        else:
            sha.update(struct.pack("<I", 0))
    head = struct.pack("<8sIIIIIIIIII16s512s32s1024s", MAGIC,
                       len(kernel), base + kernel_offset, len(ramdisk),
                       base + ramdisk_offset if ramdisk else 0,
                       0, 0, base + tags_offset, pagesize, header_version,
                       osv, name, line[:ARGS - 1] + b"\0", sha.digest(),
                       line[ARGS - 1:])
    if header_version > 0:
        head += struct.pack("<IQ", 0, 0)            # recovery dtbo: none
        head += struct.pack("<I", V1_SIZE if header_version == 1
                            else V2_SIZE)
    if header_version > 1:
        head += struct.pack("<IQ", len(dtb), base + dtb_offset)
    out = pad(head, pagesize) + pad(kernel, pagesize) + pad(ramdisk, pagesize)
    if header_version == 2:
        out += pad(dtb, pagesize)
    return out


def main(argv):
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    num = lambda x: int(x, 0)                       # noqa: E731
    ap.add_argument("--kernel", required=True)
    ap.add_argument("--ramdisk")
    ap.add_argument("--dtb")
    ap.add_argument("--cmdline", default="")
    ap.add_argument("--header_version", type=num, default=4)
    ap.add_argument("--base", type=num, default=0x10000000)
    ap.add_argument("--kernel_offset", type=num, default=0x00008000)
    ap.add_argument("--ramdisk_offset", type=num, default=0x01000000)
    ap.add_argument("--tags_offset", type=num, default=0x00000100)
    ap.add_argument("--dtb_offset", type=num, default=0x01F00000)
    ap.add_argument("--pagesize", type=num, default=2048,
                    choices=(2048, 4096, 8192, 16384))
    ap.add_argument("--os_version", default="")
    ap.add_argument("--os_patch_level", default="")
    ap.add_argument("--board", default="")
    ap.add_argument("-o", "--output", required=True)
    a = ap.parse_args(argv)

    def read(path):
        return open(path, "rb").read() if path else b""
    image = boot_image(read(a.kernel), read(a.ramdisk), a.header_version,
                       a.cmdline, read(a.dtb) or None, a.base,
                       a.kernel_offset, a.ramdisk_offset,
                       tags_offset=a.tags_offset, dtb_offset=a.dtb_offset,
                       pagesize=a.pagesize, os_ver=a.os_version,
                       os_patch=a.os_patch_level, board=a.board)
    with open(a.output, "wb") as f:
        f.write(image)
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
