#!/usr/bin/env python3
"""ThreadOS smoke test: the TFS4 file system on the disk.

A file written by a ring 3 process and a file written from the kernel's
shell are to be the same file seen by both - and both are to survive a
restart of the machine. That last part matters most here: everything
else can be faked with a cache, and a SECOND BOOT on the same disk image
cannot. After the second boot the disk image is also read on the host,
by Linux's e2fsprogs (TFS4 is the ext2 format), not the kernel's code.
A file is also written while QEMU holds the disk to four operations a
second, and it has to arrive whole.

Everything is read from the serial port: GRUB gives the kernel a
framebuffer, so the VGA character memory says nothing.

Run on its own or through scripts/run_tests.py, which starts all the
groups in parallel.
"""

import os
import sys
import tempfile
import time

sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
from ptest import *          # noqa: F401,F403
from ptest import check, summary, Ext2Image

PROMPT = "64>"
RING3 = "ThreadOS 64: a file written from ring 3"   # user64/fileio64.c
TEXT = "hello-from-the-tfs-disk"
SLOW = "the disk was slow, and this is here whole"


def main():
    disk = tempfile.mktemp(suffix=".img")
    with open(disk, "wb") as f:
        f.write(b"\0" * DISK_SIZE)
    slog = tempfile.mktemp(suffix=".log")

    q = Qemu(KERNEL, INITRD, disk, append=TEXT_MODE, serial=slog)
    try:
        boot = q.wait_serial("thread64>", timeout=90)
        check("the first boot formatted the empty disk",
              "TFS4: an empty disk formatted" in boot)
        q.wait_serial("[net] DHCP", timeout=30)
        time.sleep(0.5)

        # A ring 3 process writes and reads a file with syscalls
        out = q.command("run fileio64", "[fileio64] done", timeout=40,
                        line=True)
        check("a ring 3 process wrote and read a file off the disk",
              "written and read back match byte for byte" in out
              and "[fileio64] done, exit code 0" in out)

        # The kernel's shell: write -> cat (a write and a read within
        # one boot)
        out = q.command("write greeting " + TEXT, PROMPT)
        check("writing a file from the kernel's shell",
              "write: 'greeting' written" in out)
        out = q.command("cat greeting", PROMPT)
        check("reading the written file back (cat)", TEXT in out)

        # fls shows both files - the ring 3 one too, so it is one disk
        out = q.command("fls", "Used:")
        check("fls lists both files on the disk",
              "greeting  (" in out and "zring3  (" in out)

        out = q.command("cat nofile", PROMPT)
        check("cat reports that the file is missing",
              "there is no file 'nofile'" in out)

        # A ring 3 'cat': it reads a file through a descriptor and
        # writes to descriptor 1 - the file the kernel shell wrote
        out = q.command("run ucat64 greeting", "[ucat64] done", timeout=30,
                        line=True)
        check("a ring 3 cat reads the shell's file through an fd",
              TEXT in out.split("run ucat64 greeting", 1)[-1]
              and "[ucat64] done, exit code 0" in out)
    finally:
        q.close()

    # --- Persistence: a second boot on THE SAME disk ---
    print("--- a second boot (the same disk) ---")
    slog2 = tempfile.mktemp(suffix=".log")
    q2 = Qemu(KERNEL, INITRD, disk, append=TEXT_MODE, serial=slog2)
    try:
        boot = q2.wait_serial("thread64>", timeout=90)
        check("the second boot found the file system and did not format "
              "it again",
              "+ TFS ready" in boot and "formatted" not in boot)
        q2.wait_serial("[net] DHCP", timeout=30)
        time.sleep(0.5)

        out = q2.command("fls", "Used:")
        check("the files survived the restart (fls)",
              "greeting  (" in out and "zring3  (" in out)
        out = q2.command("cat greeting", PROMPT)
        check("the file's content survived the restart (cat)", TEXT in out)
        out = q2.command("cat zring3", PROMPT)
        check("the file written by ring 3 survived the restart", RING3 in out)

        # --- a new name, without moving a single block ---------------
        out = q2.command("run core mv greeting powitanie", "[core] done",
                         line=True)
        check("mv ends without an error", "[core] done, exit code 0" in out)
        out = q2.command("fls", "Used:")
        check("mv gives a new name, and the old one goes",
              "powitanie  (" in out and "greeting  (" not in out)
        out = q2.command("cat powitanie", PROMPT)
        check("and the content is the same", TEXT in out)

        # The rules a rename has: the name must be free, and the source
        # must exist. A rename that overwrites is a delete nobody asked
        # for.
        out = q2.command("run core mv powitanie zring3", "[core] done",
                         line=True)
        check("it does not allow a name that is taken",
              "mv: cannot move 'powitanie' to 'zring3'" in out
              and "[core] done, exit code 1" in out)
        out = q2.command("run core mv nosuchfile whatever", "[core] done",
                         line=True)
        check("and it does not rename something that is not there",
              "mv: cannot move 'nosuchfile'" in out
              and "[core] done, exit code 1" in out)
        out = q2.command("fls", "Used:")
        check("after both refusals the files are as they were",
              "powitanie  (" in out and "zring3  (" in out
              and "whatever" not in out)
        out = q2.command("cat zring3", PROMPT)
        check("and the file whose name was asked for is untouched",
              RING3 in out)

        # --- a slow disk ------------------------------------------------
        # QEMU's throttling holds the disk to four operations a second,
        # and a sector's flush keeps it busy for a quarter of one: the
        # driver used to give up after a number of looks at its status,
        # which a busy host's disk outlasted, and a write that had worked
        # came back as failed - the file system then lost what it wrote
        # beside it (t_tfs3migrate's swap file, one block short)
        q2.cmd({"execute": "block_set_io_throttle", "arguments": {
            "device": "ide0-hd0", "bps": 0, "bps_rd": 0, "bps_wr": 0,
            "iops": 4, "iops_rd": 0, "iops_wr": 0}})
        out = q2.command("write slow.txt " + SLOW, PROMPT, timeout=600)
        check("on a disk held to four operations a second, a file written "
              "from the shell is written",
              "write: 'slow.txt' written" in out and
              "could not" not in out)
        q2.cmd({"execute": "block_set_io_throttle", "arguments": {
            "device": "ide0-hd0", "bps": 0, "bps_rd": 0, "bps_wr": 0,
            "iops": 0, "iops_rd": 0, "iops_wr": 0}})
    finally:
        q2.close()

    # --- The image read on the host --------------------------------
    # By Linux's debugfs and e2fsck: a rename that copied the blocks and
    # left the old ones taken would show here as blocks the bitmap marks
    # that no file holds, and a name changed only in a cache as the old
    # name
    try:
        img = Ext2Image(disk)
        check("on the disk image: the renamed file holds the shell's text",
              (img.read("/powitanie") or b"").decode(errors="replace")
              .strip() == TEXT)
        check("on the disk image: the ring 3 file holds what the program "
              "wrote",
              (img.read("/zring3") or b"").decode(errors="replace")
              .strip() == RING3)
        check("on the disk image: the old name is gone",
              not img.exists("/greeting"))
        check("on the disk image: the file written while the disk was "
              "slow holds what was written",
              (img.read("/slow.txt") or b"").decode(errors="replace")
              .strip() == SLOW)
        clean, problems = img.fsck()
        check(f"on the disk image: every block taken belongs to a file, "
              f"none past a file's end - e2fsck -fn finds nothing to fix "
              f"({problems[:3]})", clean)
    finally:
        for f in (disk, slog, slog2):
            if os.path.exists(f):
                os.unlink(f)

    return summary()


if __name__ == "__main__":
    sys.exit(main())
