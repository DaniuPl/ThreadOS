#!/usr/bin/env python3
"""ThreadOS smoke test: the boot image a phone's bootloader boots.

`fastboot boot threados-boot.img` hands a phone's bootloader an Android
boot image: a header page, the kernel and a ramdisk. The bootloader
puts the kernel in RAM as Linux, puts the ramdisk somewhere else and
names its place in the device tree's /chosen (linux,initrd-start and
-end). `make kernelarm64` packs build/threados-boot.img from the Image
and the initrd with scripts/mkbootimg.py.

  the packer: scripts/mkbootimg.py and AOSP's mkbootimg (the
  distribution's mkbootimg package) make the same bytes from the same
  Image and initrd, for every header version from 0 to 4. The command
  line is long enough to spill into version 0-2's second field, the
  versions and patch level are set, and version 2 carries a device
  tree. AOSP's unpack_bootimg reads the build's threados-boot.img back
  to the Image and the initrd it was made from.

  the ramdisk from the bootloader: QEMU, given the kernel and the
  ramdisk unpack_bootimg took out of threados-boot.img, starts them as
  a bootloader starts Linux. The kernel finds its image where /chosen
  says, holds back its pages, and a program from it runs at EL0.

  behind a vendor's ramdisk: a phone with a version 4 boot image puts
  the vendor's ramdisk first, then the boot image's, then a boot
  configuration. Given the initrd that way, 12345 bytes in, the kernel
  finds it there and the program runs.

  not ThreadOS's: a ramdisk with no image in it is reported as such,
  and the kernel still gets to the end.

Without the kernel reading /chosen, the initrd QEMU gave it went
unread: no program ran, and nothing was said of it.
"""

import os
import re
import shutil
import struct
import subprocess
import sys
import tempfile

sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
from ptest import *          # noqa: F401,F403
from ptest import (check, summary, noarm64, arm64_boot, ARM64_IMAGE,
                   ARM64_INITRD, ARM64_READY)

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(
    os.path.abspath(__file__))))
IMAGE = ARM64_IMAGE[:-len(".elf")] + ".img"
BOOTIMG = os.path.join(os.path.dirname(ARM64_IMAGE), "threados-boot.img")
PACKER = os.path.join(ROOT, "scripts", "mkbootimg.py")
LINKED = 0x40200000
PAGE = 4096

# AOSP's mkbootimg imports its GKI signing module at the top, and the
# distributions' package leaves the module out. Nothing here signs, so a
# module that refuses to stands in for it.
GKI_STUB = ("def generate_gki_certificate(*args, **kwargs):\n"
            "    raise SystemExit('nothing is signed here')\n")


def aosp(work):
    """AOSP's two tools and the environment they need, or None"""
    mk, unpack = shutil.which("mkbootimg"), shutil.which("unpack_bootimg")
    if not mk or not unpack:
        return None
    stub = os.path.join(work, "gki-stub", "gki")
    os.makedirs(stub, exist_ok=True)
    open(os.path.join(stub, "__init__.py"), "w").close()
    with open(os.path.join(stub, "generate_gki_certificate.py"), "w") as f:
        f.write(GKI_STUB)
    env = dict(os.environ, PYTHONPATH=os.path.dirname(stub))
    return mk, unpack, env


def packer(work, tools):
    mk, unpack, env = tools
    tree = os.path.join(work, "tree.dtb")
    with open(tree, "wb") as f:
        # Any bytes: both tools carry a version 2 image's tree unread
        f.write(bytes(range(256)) * 37)
    # Past 512 bytes, which version 0-2 headers keep in a field of their
    # own before the rest
    line = "console=ttyMSM0,115200n8 " + " ".join(
        "threados.word%d=%d" % (i, i * i) for i in range(60))
    for version in range(5):
        args = ["--kernel", IMAGE, "--ramdisk", ARM64_INITRD,
                "--header_version", str(version), "--cmdline", line,
                "--os_version", "14.1.2", "--os_patch_level", "2024-06"]
        if version < 3:
            args += ["--board", "threados"]
        if version == 2:
            args += ["--dtb", tree]
        theirs = os.path.join(work, "aosp%d.img" % version)
        ours = os.path.join(work, "ours%d.img" % version)
        a = subprocess.run(["python3", mk] + args + ["-o", theirs],
                           capture_output=True, text=True, env=env)
        b = subprocess.run(["python3", PACKER] + args + ["-o", ours],
                           capture_output=True, text=True)
        same = (a.returncode == 0 and b.returncode == 0 and
                open(theirs, "rb").read() == open(ours, "rb").read())
        check("version %d: the same bytes as AOSP's mkbootimg (%s, %s)" % (
              version, os.path.getsize(theirs) if a.returncode == 0 else
              a.stderr.strip()[-200:], os.path.getsize(ours)
              if b.returncode == 0 else b.stderr.strip()[-200:]), same)

    # The build's own image, read back by AOSP's reader
    out = os.path.join(work, "unpacked")
    r = subprocess.run(["python3", unpack, "--boot_img", BOOTIMG,
                        "--out", out], capture_output=True, text=True)
    said = r.stdout
    version = re.search(r"boot image header version: (\d+)", said)
    kernel = os.path.join(out, "kernel")
    ramdisk = os.path.join(out, "ramdisk")
    check("unpack_bootimg reads threados-boot.img: header version %s" % (
          version.group(1) if version else r.stderr.strip()[-200:]),
          r.returncode == 0 and version is not None and
          version.group(1) == "4")
    check("and finds in it the Image and the initrd, byte for byte",
          os.path.exists(kernel) and os.path.exists(ramdisk) and
          open(kernel, "rb").read() == open(IMAGE, "rb").read() and
          open(ramdisk, "rb").read() == open(ARM64_INITRD, "rb").read())
    return kernel, ramdisk


def line_of(said, start):
    for l in said.splitlines():
        if l.startswith(start):
            return l
    return None


def kernel_pages():
    """The kernel's pages, .bss and all, from the ELF file"""
    data = open(ARM64_IMAGE, "rb").read()
    phoff, = struct.unpack_from("<Q", data, 0x20)
    phentsize, phnum = struct.unpack_from("<HH", data, 0x36)
    end = 0
    for i in range(phnum):
        p_type, _, _, vaddr, _, _, memsz, _ = struct.unpack_from(
            "<IIQQQQQQ", data, phoff + i * phentsize)
        if p_type == 1:
            end = max(end, vaddr + memsz)
    return (end - LINKED + PAGE - 1) // PAGE


def boot(kernel, ramdisk):
    return arm64_boot(mib=512, cores=2, timeout=90,
                      append="run=hello,from,the,ramdisk",
                      load=["-kernel", kernel, "-initrd", ramdisk])


def hello_ran(said):
    hello = line_of(said, "hello from EL0")
    end = line_of(said, "[proc] hello (pid")
    return (hello == "hello from EL0, pid 1, args hello from the ramdisk"
            and end == "[proc] hello (pid 1) ended with code 7"), hello


def plain(kernel, ramdisk):
    said = boot(kernel, ramdisk)
    size = os.path.getsize(ramdisk)
    got = re.search(r"initrd: (\d+) files, (\d+) bytes, from the "
                    r"bootloader \(at (0x[0-9a-f]+)\)", said)
    check("the kernel takes the ramdisk /chosen names (%s)" % (
          line_of(said, "initrd:")),
          got is not None and int(got.group(2)) == size)
    # What is held back: the kernel, the tree and the ramdisk, to the
    # page. The ramdisk's place is the kernel's word above; the tree's
    # size is its own.
    pages = re.search(r"Pages: \d+ free of \d+, (\d+) under the device "
                      r"tree and the kernel and the ramdisk", said)
    tree = re.search(r"Device tree: (\d+) bytes at (0x[0-9a-f]+)", said)
    if got and tree:
        at = int(got.group(3), 16)
        tree_at, tree_size = int(tree.group(2), 16), int(tree.group(1))
        want = (kernel_pages() +
                (tree_at + tree_size + PAGE - 1) // PAGE - tree_at // PAGE +
                (at + size + PAGE - 1) // PAGE - at // PAGE)
    else:
        want = None
    check("its pages are held back with the kernel's and the tree's, "
          "no more (%s; want %s)" % (pages.group(1) if pages else None, want),
          pages is not None and want is not None and
          int(pages.group(1)) == want)
    ok, hello = hello_ran(said)
    check("a program from it runs at EL0 and ends with its code (%s)" % hello,
          ok and ARM64_READY in said)
    if not ok:
        print(said[-1500:])
    return int(got.group(1)) if got else None


def behind_vendor(work, kernel, ramdisk, files):
    # A vendor's ramdisk is a cpio archive, compressed or not; its
    # length is whatever it is, so the boot image's may start at any
    # byte. This one holds a false start: "TIRD" with a listing longer
    # than the ramdisk.
    vendor = (b"070701" + b"0" * 104 + b"TIRD" + struct.pack("<I", 999999) +
              os.urandom(12345 - 6 - 104 - 8))
    config = b"androidboot.hardware=qcom\nandroidboot.serialno=0\n" + \
        b"#BOOTCONFIG\n"
    joined = os.path.join(work, "joined.img")
    with open(joined, "wb") as f:
        f.write(vendor + open(ramdisk, "rb").read() + config)
    said = boot(kernel, joined)
    got = re.search(r"initrd: (\d+) files, (\d+) bytes, from the "
                    r"bootloader \(at 0x[0-9a-f]+, (\d+) bytes in\)", said)
    size = os.path.getsize(ramdisk) + len(config)
    check("after a vendor's 12345 bytes the image is found where it starts, "
          "the same %s files, up to the end of the boot configuration (%s)"
          % (files, line_of(said, "initrd:")),
          got is not None and got.group(3) == "12345" and
          files is not None and int(got.group(1)) == files and
          int(got.group(2)) == size)
    ok, hello = hello_ran(said)
    check("and a program from it runs (%s)" % hello, ok)
    if not ok:
        print(said[-1500:])


def not_ours(work, kernel):
    other = os.path.join(work, "other.img")
    with open(other, "wb") as f:
        f.write(b"070701" + os.urandom(50000))
    said = boot(kernel, other)
    got = line_of(said, "initrd:")
    check("a ramdisk with no ThreadOS image in it is said to be one (%s)"
          % got, got is not None and re.fullmatch(
              r"initrd: the bootloader's ramdisk \(50006 bytes at "
              r"0x[0-9a-f]+\) holds no ThreadOS image", got) is not None)
    check("and the kernel still gets to the end", ARM64_READY in said)


def main():
    print("--- the boot image a phone's bootloader boots ---")
    why = noarm64()
    if why:
        print("SKIPPED: " + why)
        return summary()
    for need in (IMAGE, ARM64_INITRD, BOOTIMG):
        if not os.path.exists(need):
            print("SKIPPED: no %s (make kernelarm64)" % need)
            return summary()
    work = tempfile.mkdtemp()
    try:
        tools = aosp(work)
        if not tools:
            print("SKIPPED: no AOSP mkbootimg and unpack_bootimg to hold "
                  "the image against (apt install mkbootimg)")
            return summary()
        kernel, ramdisk = packer(work, tools)
        if os.path.exists(kernel) and os.path.exists(ramdisk):
            files = plain(kernel, ramdisk)
            behind_vendor(work, kernel, ramdisk, files)
        not_ours(work, IMAGE)
    finally:
        shutil.rmtree(work, ignore_errors=True)
    return summary()


if __name__ == "__main__":
    sys.exit(main())
