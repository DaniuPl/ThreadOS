#!/usr/bin/env python3
"""ThreadOS smoke test: the disk, the file system and the network
(64-bit kernel).

The controller's registers lie high up, outside the memory described
at startup - without adding them to the mapping the first read from a
BAR would end in a page fault.

At the end a second boot on THE SAME disk. That is the only proof that a
file really lies on the disk and not in memory - and the first moment at
which anything in this kernel survives the machine being switched off.

Run on its own or through scripts/run_tests.py, which starts all the
groups in parallel.
"""

import os
import re
import shutil
import sys
import tempfile
import time

sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
from ptest import *          # noqa: F401,F403
from ptest import check, summary, make_iso64, no64


def main():
    reason = no64()
    if reason:
        print("SKIPPED: " + reason)
        return summary()

    d = tempfile.mkdtemp()
    iso = tempfile.mktemp(suffix=".iso")
    slog = tempfile.mktemp(suffix=".log")
    slog2 = tempfile.mktemp(suffix=".log")
    # A disk behind an AHCI controller: it was this path that required
    # adding the controller's registers to the mapping
    disk = tempfile.mktemp(suffix=".img")
    with open(disk, "wb") as fh:
        fh.write(b"\0" * DISK_SIZE)

    try:
        check("the disc with the 64-bit kernel builds", make_iso64(d, iso))
        if not os.path.exists(iso):
            return summary()

        q23 = Qemu(KERNEL, INITRD, cdrom=iso, serial=slog, disk=disk,
                   sata=True, qemu="qemu-system-x86_64")
        try:
            # The kernel reaches the shell by itself; everything this
            # group checks happens only afterwards
            q23.wait_serial("thread64>", timeout=90)

            # The disk: the controller's registers lie high up,
            # outside the memory described at startup - without
            # adding them to the mapping the first read from a BAR
            # would end in a page fault.
            # One line speaks about both layers: what the driver
            # found and whether the file system stood on it
            dsk = q23.wait_serial_line("] Disk ", timeout=30)
            m = re.search(r"\] Disk (.+?) \+ TFS (\w+) "
                          r"\((\d+) sectors\)", dsk)
            check("the 64-bit kernel finds the disk through PCI and AHCI"
                  + (f" ({m.group(1)}, {m.group(3)} sectors)"
                     if m else ""),
                  m is not None and "AHCI" in m.group(1)
                  and int(m.group(3)) > 0)
            check("the TFS comes up on the disk seen through AHCI",
                  m is not None and m.group(2) == "ready")
            # The disk was empty: the file system on it was WRITTEN
            # through the controller, not merely found there
            check("the TFS formatted the empty disk through AHCI",
                  re.search(r"TFS4: an empty disk formatted \(\d+ blocks",
                            q23.serial()) is not None)

            # Writing a raw sector is the admin's to do: the shell
            # starts as a plain user, so it goes through sudo
            io = q23.sudo("disk", "disk: sector", line=True)
            m = re.search(r"disk: sector (\d+) written and "
                          r"read back, differences (\d+)", io)
            check("writing and reading a sector through DMA give the same thing back"
                  + (f" (sector {m.group(1)})" if m else ""),
                  m is not None and m.group(2) == "0")

            # The program's heap. Asking for memory costs
            # nothing - payment is for the pages actually touched,
            # because they come into being only under your fingers.
            #
            # This program is also a test of SSE in user code along
            # the way: the compiler vectorizes its loop copying 4 KiB
            # and puts a movdqa there, which without SSE enabled ends
            # in an exception.
            # The bill is on the same line as the exit code, after it
            hp = q23.command("run heap64", "[heap64] done, exit code",
                             timeout=45, line=True)
            m = re.search(r"asking for (\d+) KiB \((\d+) pages\)", hp)
            check("the program asks the kernel for memory as it runs"
                  + (f" ({m.group(1)} KiB)" if m else ""),
                  m is not None and int(m.group(2)) >= 1000)
            check("the memory gives back what the program wrote into it",
                  "of them, and every one gave back what I wrote" in hp)
            check("the heap break comes back once the memory is given back",
                  "the break came home" in hp)
            check("below its own heap the kernel does not let go",
                  "below its own heap the kernel does not let go" in hp)
            # And the bill: 1024 pages asked for, four used
            m2 = re.search(r"frames (\d+) -> (\d+), "
                           r"heap pages (\d+)", hp)
            check("the pages come into being only when they are touched"
                  + (f" (of {m.group(2) if m else '?'} "
                     f"asked for: {m2.group(3)})" if m2 else ""),
                  m2 is not None and 1 <= int(m2.group(3)) <= 8)
            check("not one frame is left after the program"
                  + (f" ({m2.group(1)} -> {m2.group(2)})"
                     if m2 else ""),
                  m2 is not None
                  and int(m2.group(2)) <= int(m2.group(1)))

            # The program's arguments. Until now 'echo' had to be
            # built into the shell, because there was no way of
            # passing a program a single word.
            ue = q23.command("run uecho64 one two three",
                             "[uecho64] done, exit code", timeout=40,
                             line=True)
            # On a line of its own: the echo of the command holds the
            # same three words
            check("the program gets its arguments from the command line",
                  re.search(r"\n\r?one two three\r?\n", ue) is not None)
            check("and it ends with no error",
                  "[uecho64] done, exit code 0" in ue)

            # A tool that until recently had to sit inside the
            # kernel: it takes the file name from an argument, opens
            # it with a descriptor and reads
            q23.type_line("write zargv content for ucat")
            q23.wait_serial("write: 'zargv' written", timeout=30)
            uc = q23.command("run ucat64 zargv", "[ucat64] done, exit code",
                             timeout=40, line=True)
            check("the program reads the file named in the argument",
                  "content for ucat" in uc
                  and "[ucat64] done, exit code 0" in uc)

            # Its own end: the run before left the same line in the log
            ub = q23.command("run ucat64", "[ucat64] done, exit code",
                             timeout=40, line=True)
            check("with no argument the program says what it is missing",
                  "ucat64: give a file name" in ub
                  and "exit code 1" in ub)

            # The network: the card, the IP layer, DHCP and TCP. The
            # card driver needs explicit casts of addresses, because
            # the card addresses memory with 32 bits.
            kar = q23.wait_serial_line("] Network: RTL8139", timeout=40)
            check("the 64-bit kernel finds the network card",
                  re.search(r"Network: RTL8139 ([0-9a-f]+:){5}",
                            kar) is not None)
            dh = q23.wait_serial_line("[net] DHCP", timeout=40)
            m = re.search(r"DHCP: granted (\d+\.\d+\.\d+\.\d+), "
                          r"gateway (\d+\.\d+\.\d+\.\d+)", dh)
            check("the IP address comes off the network through DHCP"
                  + (f" ({m.group(1)}, gateway {m.group(2)})"
                     if m else ""),
                  m is not None)

            ifc = q23.command("ifconfig", "RX ", timeout=25)
            check("ifconfig shows the address, netmask, gateway and DNS",
                  re.search(r"IP \d+\.\d+\.\d+\.\d+  netmask ", ifc)
                  is not None)

            # The gateway's answer is the only proof that frames really
            # go out and come back - the rest is only configuration
            pg = q23.command("ping 10.0.2.2", "--- statistics", timeout=40,
                             line=True)
            m = re.search(r"sent (\d+), received (\d+)", pg)
            check("the gateway answers a ping"
                  + (f" ({m.group(2)}/{m.group(1)})" if m else ""),
                  m is not None and m.group(1) == m.group(2)
                  and int(m.group(2)) > 0)

            ar = q23.command("arp", "10.0.2.2  ", timeout=25, line=True)
            check("the ARP table knows the gateway's hardware address",
                  re.search(r"10\.0\.2\.2  ([0-9a-f]+:){5}", ar)
                  is not None)

            # Directories. The file system stopped being flat,
            # and the working directory belongs to the task - so a
            # program sees the one the shell stood in.
            q23.type_line("mkdir project")
            mk = q23.wait_serial("mkdir: 'project' created",
                                 timeout=25)
            check("the shell creates a directory",
                  "mkdir: 'project' created" in mk)
            q23.type_line("cd project")
            pw = q23.command("pwd", "/project", timeout=25)
            check("going into a directory changes the working path",
                  "/project" in pw)

            q23.type_line("write plan directories work")
            q23.wait_serial("write: 'plan' written", timeout=25)
            ul = q23.command("run uls64", "uls64: entries", timeout=40,
                             line=True)
            check("a program inherits the working directory from the shell",
                  "uls64: /project" in ul)
            check("and it sees only its own entries in there",
                  "plan  (17 B)" in ul and "uls64: entries 1" in ul)

            # Its own count: the run above left the same words behind
            q23.type_line("cd ..")
            ul2 = q23.command("run uls64", "uls64: entries", timeout=40,
                              line=True)
            check("going up comes back to the root directory",
                  "uls64: /" in ul2)
            check("a directory shows as a directory, not a file",
                  "project/  (directory)" in ul2)

            rm = q23.command("rm nosuchthing", "rm: there is no", timeout=25,
                             line=True)
            check("removing a file that is not there does not fake success",
                  "rm: there is no 'nosuchthing'" in rm)

            # A file as seen by the PROGRAM: a descriptor is an
            # ordinary number in its own table, and the inode that
            # number points at is known only to the kernel
            fio = q23.command("run fileio64", "[fileio64] done, exit code",
                              timeout=45, line=True)
            check("a ring 3 program creates a file and writes into it",
                  "creating a file and writing into it from ring 3" in fio)
            m = re.search(r"match byte for byte \((\d+) B\)", fio)
            check("reading the file gives back what the program wrote"
                  + (f" ({m.group(1)} B)" if m else ""),
                  m is not None and int(m.group(1)) > 0)
            check("the kernel does not open a file that is not there",
                  "the kernel does not open a file that is not there" in fio)
            check("the program confirms the result with its exit code",
                  "[fileio64] done, exit code 0" in fio)

            # The disk seen through the block layer, from the shell
            wr = q23.command("write note writes to the disk",
                             "write: 'note' written", timeout=30, line=True)
            check("the shell writes a file to the disk",
                  re.search(r"write: 'note' written \(\d+ B\)",
                            wr) is not None)
            fl = q23.command("fls", "Used:", timeout=25)
            check("the file shows in the root directory listing",
                  re.search(r"note  \(\d+ B\)", fl) is not None)
            # What cat prints, not the echo of the 'write' above
            ct = q23.command("cat note", "writes to the disk", timeout=25)
            check("reading the file gives back what was written",
                  "writes to the disk" in ct)

            ticks = q23.wait_serial_line("The timer ticks:", timeout=25)
            m = re.search(r"The timer ticks: (\d+) -> (\d+)", ticks)
            check("hardware interrupts arrive (the timer ticks"
                  + (f" {m.group(1)} -> {m.group(2)})" if m else ")"),
                  m is not None and int(m.group(2)) - int(m.group(1)) >= 100)
            # And the same on the screen: the console drawn by our own code
            w, h, at = q23.screen_raw()
            x0, y0 = (w - 640) // 2, (h - 200) // 2
            lit = sum(1 for y in range(y0, y0 + 200)
                      for x in range(x0, x0 + 640)
                      if at(x, y) != (0, 0, 0))
            check(f"the 64-bit console draws on the framebuffer "
                  f"({lit} pixels)", lit > 2000)
        finally:
            q23.close()

        # A second boot on THE SAME disk. That is the only proof that a
        # file really lies on the disk and not in memory - and the first
        # moment at which anything in this kernel survives the machine
        # being switched off.
        q2 = Qemu(KERNEL, INITRD, cdrom=iso, serial=slog2, disk=disk,
                  sata=True, qemu="qemu-system-x86_64")
        try:
            again = q2.wait_serial_line("+ TFS", timeout=60)
            check("a second boot finds the filesystem ready",
                  "+ TFS ready" in again
                  and "formatted" not in again)
            q2.wait_serial("thread64>", timeout=40)
            fl2 = q2.command("fls", "Used:", timeout=25)
            check("the file survived the machine being switched off",
                  re.search(r"note  \(\d+ B\)", fl2) is not None)
            ct2 = q2.command("cat note", "writes to the disk", timeout=25)
            check("and it holds exactly the same content",
                  "writes to the disk" in ct2)
            # A file written by a PROGRAM is to survive too - the
            # path through a descriptor ends on the same disk as the
            # path through the kernel
            ct3 = q2.command("cat zring3", "written from ring 3", timeout=25)
            check("a file written by a program survived the restart too",
                  "ThreadOS 64: a file written from ring 3" in ct3)
        finally:
            q2.close()
    finally:
        shutil.rmtree(d, ignore_errors=True)
        for f in (iso, slog, slog2, disk):
            if os.path.exists(f):
                os.unlink(f)

    return summary()


if __name__ == "__main__":
    sys.exit(main())
