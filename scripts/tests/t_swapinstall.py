#!/usr/bin/env python3
"""ThreadOS smoke test: the swap file and the installer.

A machine started off the stick with a blank disk in it formats that
disk for itself and keeps its swap file there (kernel/swap.c). The
file is reserved through the file system, but the pages travel to it
as raw sectors, by numbers worked out once - so whatever writes over
those sectors writes over the pages programs keep there, and whatever
the swap writes after that lands in somebody else's data. The
installer is the thing that writes over a disk.

The pages here belong to swaptest64 holding memory: every word of it
filled with a pattern of its page and place, left alone while the
machine does something else, and read back - all of it - when the test
creates the file it waits for. A page that came back from the wrong
sectors differs in every word.

Five cases, in four machines:

  - the whole disk the swap file is on, asked for while memory is too
    full to take the swapped pages back: the installer says so and
    writes nothing - the disk keeps its file system and the programs
    their pages;
  - the same with room: the pages come back into memory before the
    disk is erased, every word of them; the swap file is made again on
    the new ThreadOS partition, and the swapping after the installation
    goes there - not into the EFI partition's fresh files, which are
    read back byte for byte by mtools, nor into the new file system,
    which e2fsck reads;
  - installing onto the machine's OTHER disk: the block layer is left
    pointed at the disk installed onto, and the swap file, which named
    no disk of its own, followed it - its pages read back from the new
    EFI partition and its writes landing in it. Both disks are read
    afterwards: the installed one byte for byte, the system's own by
    e2fsck;
  - the first case again through the installer's window (ginstal), the
    way a person meets it: started at the shell, it takes the whole
    screen, and the refusal has to say on it - in Polish here, the
    words a person reads - what is wrong and what to do about it, not
    merely that something did not work;
  - the shell's 'format' over the whole disk, the other thing that
    writes over the sectors the swap file lies in: refused while the
    pages cannot come back, the file system left as it was; with room,
    the pages back in memory first, and the new file system given a
    swap file of its own - which the swapping after it goes to, with
    e2fsck reading the disk afterwards.
"""

import os
import re
import shutil
import subprocess
import sys
import tempfile
import time

sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
from ptest import *          # noqa: F401,F403
from ptest import (check, summary, no64, mtools_ok, fat_get, gpt_read,
                   GUID_ESP4, GUID_TFS4, Ext2Image)
# The installer as t_ginstal reads it: its screens, its cards, its
# buttons
from t_ginstal import (installer_up, view, raw, choice_rect, mode_rect,
                       click, poll, read_where, read_check, read_work,
                       buttons, press, BTN, DANGER)

OVMF_CODE = "/usr/share/OVMF/OVMF_CODE_4M.fd"
OVMF_VARS = "/usr/share/OVMF/OVMF_VARS_4M.fd"
ROOT = os.path.dirname(os.path.dirname(os.path.dirname(
    os.path.abspath(__file__))))
BUILD = os.path.dirname(os.path.abspath(KERNEL64))
LOADER = os.path.join(BUILD, "BOOTX64.EFI")

DISK_MIB = 800
# How far beyond the free memory the second program reaches: that much
# of the two has to lie in the swap file (16 MiB) at once
OVER_MIB = 12
# The pages the first program has to have in the swap file when the
# installer starts for the test to say anything: 4 MiB of them
LEAST_SWAPPED = 1000
# Before the installer's window: past the free memory by more than the
# 4 MiB the refusal is to name, and not by so much that the window's own
# memory - pushed out into the same 16 MiB of swap file - fills it. Only
# the pages a run of frames for the window needs go out for it (it used
# to be thousands more, wherever the swapper's hand was), so the 4 MiB
# have to come from the programs themselves; and once memory has been
# full the pages that went out cannot all come back with room to spare.
WINDOW_OVER_MIB = 6


def blob(path):
    with open(path, "rb") as fh:
        return fh.read()


def blank(path, mib):
    with open(path, "wb") as fh:
        fh.truncate(mib * 1024 * 1024)


def after(q, start, texts, timeout, line=False):
    """What the port got since 'start' once one of 'texts' is in it (or
    the time is up) - with line=True once its line has ended too"""
    return q.wait_after(start, texts, timeout, line)


def mem(q):
    """(KiB free, (pages in the swap file, its size, evicted, fetched))"""
    out = q.command("mem", "Swap:", timeout=30, line=True)
    m = re.search(r"\((\d+) KiB free\)", out)
    s = re.search(r"Swap: (\d+)/(\d+) pages on disk "
                  r"\(evicted (\d+), fetched (\d+)\)", out)
    return (int(m.group(1)) if m else 0,
            tuple(int(x) for x in s.groups()) if s else None)


def hold(q, mib, name, timeout):
    """swaptest64 holding 'mib' MiB until the file /<name> appears: True
    once all of it is written"""
    start = len(q.serial())
    q.type_line("runw swaptest64 %d hold /%s" % (mib, name))
    out = after(q, start, ["[swaptest64 /%s] holding" % name,
                           "[swaptest64 /%s] sbrk" % name], timeout,
                line=True)
    return "[swaptest64 /%s] holding %d MiB" % (name, mib) in out


def release(q, name, timeout):
    """The file the holder waits for, and what it says of its memory
    then: 'whole', 'WRONG ...' or what it said instead. Back once the
    program has ended and its memory is free again."""
    start = len(q.serial())
    q.type_line("write /%s go" % name)
    out = after(q, start, ["has ended (code"], timeout)
    m = re.search(r"\[swaptest64 /%s\] (all \d+ pages came back whole|"
                  r"WRONG[^\n]*)" % name, out)
    if m:
        return "whole" if m.group(1).startswith("all") else m.group(1)
    tail = [ln for ln in out.splitlines() if "swaptest64" in ln or
            "ended" in ln or "fault" in ln.lower()]
    return "no answer: " + " | ".join(tail[-4:])


def make_stick(esp, shell=False):
    os.makedirs(os.path.join(esp, "EFI", "BOOT"))
    shutil.copy(LOADER, os.path.join(esp, "EFI", "BOOT", "BOOTX64.EFI"))
    shutil.copy(KERNEL64, os.path.join(esp, "threados64.bin"))
    shutil.copy(INITRD64, os.path.join(esp, "initrd64.img"))
    if shell:
        # The shell with no desktop in front of it: 'install' typed
        # there puts the installer's window on a screen of its own
        with open(os.path.join(esp, "cmdline.txt"), "w") as fh:
            fh.write("live\n")
    else:
        stick_starts_live(esp)       # this group types at the shell


def boot(q):
    out = q.wait_serial("The 64-bit system is ready", timeout=120)
    check("the live system formats the blank disk for itself",
          "TFS4: an empty disk formatted" in out)
    check("and keeps its swap file on it",
          re.search(r"Page swapping: \d+ KiB on the disk \(swap\.sys\)",
                    out) is not None)
    check("the stick's system reaches its desktop", q.wait_desktop())


def no_gpt_and_tfs4(path):
    """The disk as the live system formatted it: no GPT, its TFS4's
    superblock at the start of the disk"""
    with open(path, "rb") as fh:
        head = fh.read(4096)
    return head[512:520] != b"EFI PART" and head[1024 + 56:1024 + 58] == \
        b"\x53\xEF"


def installed(target, files, what):
    """The disk the installer made, read by other people's tools: the
    table, the EFI partition's files byte for byte, our partition by
    e2fsck. The partition, for a look inside it."""
    ok, parts, why = gpt_read(target)
    check("%s: the GPT holds together%s" % (what, "" if ok else ": " + why),
          ok and len(parts) == 2)
    if not ok or len(parts) != 2:
        return None
    check("%s: an EFI partition and ours" % what,
          parts[0][0] == GUID_ESP4 and parts[1][0] == GUID_TFS4)
    for path, want in files:
        got = fat_get(target, parts[0][1], path)
        check("%s: %s byte for byte (%d B)%s" % (
            what, path, len(want),
            "" if got == want else ": %s" % (
                "missing" if got is None else "%d B, first difference at %d"
                % (len(got), next((i for i in range(min(len(got), len(want)))
                                   if got[i] != want[i]), -1)))),
              got is not None and got == want)
    part = Ext2Image(target, parts[1][1], parts[1][2] - parts[1][1] + 1)
    clean, problems = part.fsck()
    check("%s: e2fsck -fn finds nothing to fix in our partition (%s)"
          % (what, problems[:3]), clean)
    return part


def whole_disk(esp, work, files):
    """One disk: the live system's file system and swap file on it,
    and the installer asked for the whole of it"""
    target = os.path.join(work, "disk.img")
    nvram = os.path.join(work, "vars1.fd")
    slog = os.path.join(work, "serial1.log")
    blank(target, DISK_MIB)
    shutil.copy(OVMF_VARS, nvram)

    q = Qemu(KERNEL, INITRD, esp=esp, disk=target, sata=True, serial=slog,
             qemu="qemu-system-x86_64", uefi=(OVMF_CODE, nvram))
    try:
        boot(q)
        free, swap = mem(q)
        check("the swap file is there and empty (%s)" % (swap,),
              swap is not None and swap[0] == 0 and swap[1] > 0)
        a = free // 1024 // 2
        b = free // 1024 - a + OVER_MIB
        check("the first program holds %d MiB" % a, hold(q, a, "goA", 180))
        check("the second %d MiB, %d past the free memory"
              % (b, OVER_MIB), hold(q, b, "goB", 300))
        free, swap = mem(q)
        check("and their pages lie in the swap file (%s pages)"
              % (swap[0] if swap else "-"),
              swap is not None and swap[0] >= LEAST_SWAPPED)

        # --- memory too full to take the pages back: no
        start = len(q.serial())
        q.type_line("install text whole")
        plan = after(q, start, ["Type ERASE", "install:"], 60)
        check("the plan for the whole disk is offered", "Type ERASE" in plan)
        start = len(q.serial())
        q.type_line("ERASE")
        out = after(q, start, ["Done", "nothing was written",
                               "I cannot write"], 240)
        check("with the swapped pages unable to come back, the installer "
              "says why and writes nothing",
              "the swap file on this disk" in out and
              "nothing was written" in out and "Done" not in out)
        check("the disk still has its file system, and no partition table",
              no_gpt_and_tfs4(target))
        state = release(q, "goB", 300)
        check("the second program's pages came back whole after the "
              "refusal (%s)" % state, state == "whole")

        # --- room now: the pages come back, then the disk is erased
        free, swap = mem(q)
        check("the first program's pages still lie in the swap file when "
              "the installer starts (%s pages)" % (swap[0] if swap else "-"),
              swap is not None and swap[0] >= LEAST_SWAPPED)
        start = len(q.serial())
        q.type_line("install text whole")
        after(q, start, ["Type ERASE"], 60)
        start = len(q.serial())
        q.type_line("ERASE")
        out = after(q, start, ["Done", "nothing was written",
                               "I cannot write"], 300)
        check("with room, the whole disk is installed",
              "partition table (GPT) - done" in out and
              "ThreadOS partition (TFS4) - done" in out and "Done" in out)
        m = re.search(r"Page swapping: off, (\d+) pages back in memory", out)
        check("the swapped pages come back into memory before the disk is "
              "erased (%s)" % (m.group(1) if m else "-"),
              m is not None and int(m.group(1)) >= LEAST_SWAPPED and
              m.start() < out.find("partition table (GPT) - done"))
        again = re.search(r"Page swapping: \d+ KiB on the disk "
                          r"\(swap\.sys\)", out)
        check("and the swap file is made again, on the new partition",
              m is not None and again is not None and
              m.start() < again.start() <
              out.find("ThreadOS partition (TFS4) - done"))
        free, swap = mem(q)
        check("the swap file is in use again, and empty (%s)" % (swap,),
              swap is not None and swap[0] == 0 and swap[1] > 0)
        evicted = swap[2] if swap else 0

        state = release(q, "goA", 300)
        check("every word of the first program's memory came back after "
              "the installer erased the disk its pages lay on (%s)" % state,
              state == "whole")

        # The swapping after the installation: as much again past the
        # free memory, out to the swap file and back
        free, swap = mem(q)
        c = free // 1024 + OVER_MIB
        out = q.command("run swaptest64 %d" % c, "[swaptest64] done",
                        timeout=300)
        check("a program swaps after the installation, and its pages come "
              "back whole", "pages came back whole" in out)
        free, swap = mem(q)
        check("its pages really went out to the swap file (%s evicted)"
              % ((swap[2] - evicted) if swap else "-"),
              swap is not None and swap[2] - evicted >= LEAST_SWAPPED)
    finally:
        q.close()

    part = installed(target, files, "the whole disk")
    if part:
        st = part.stat("/swap.sys")
        check("the swap file lies in the new partition's file system (%s B)"
              % (st["size"] if st else "-"),
              st is not None and st["size"] >= 1024 * 1024)
        part.close()


def other_disk(esp, work, files):
    """Two disks: the live system on the first, the installer asked for
    the whole of the second"""
    first = os.path.join(work, "first.img")
    second = os.path.join(work, "second.img")
    nvram = os.path.join(work, "vars2.fd")
    slog = os.path.join(work, "serial2.log")
    blank(first, DISK_MIB)
    blank(second, DISK_MIB)
    shutil.copy(OVMF_VARS, nvram)

    q = Qemu(KERNEL, INITRD, esp=esp, disk=first, disk2=second, sata=True,
             serial=slog, qemu="qemu-system-x86_64",
             uefi=(OVMF_CODE, nvram))
    try:
        boot(q)
        free, swap = mem(q)
        a = free // 1024 // 2
        b = free // 1024 - a + OVER_MIB
        check("two disks: a program holds %d MiB" % a,
              hold(q, a, "goA", 180))
        out = q.command("run swaptest64 %d" % b, "[swaptest64] done",
                        timeout=300)
        check("and another pushes its pages out to the swap file",
              "pages came back whole" in out)
        free, swap = mem(q)
        check("they lie in the swap file on the first disk (%s pages)"
              % (swap[0] if swap else "-"),
              swap is not None and swap[0] >= LEAST_SWAPPED)
        evicted = swap[2] if swap else 0

        start = len(q.serial())
        q.type_line("install text whole 2")
        plan = after(q, start, ["Type ERASE", "install:"], 60)
        # (the stick the machine started from is a disk too, counted
        # after the two behind the AHCI controller)
        check("the plan is for the second disk",
              "Type ERASE" in plan and
              re.search(r"Disk 2 of \d+: AHCI", plan) is not None)
        start = len(q.serial())
        q.type_line("ERASE")
        out = after(q, start, ["Done", "nothing was written",
                               "I cannot write"], 300)
        check("the second disk is installed",
              "ThreadOS partition (TFS4) - done" in out and "Done" in out)
        check("and the swap file on the first disk stays as it was",
              "Page swapping: off" not in out)

        state = release(q, "goA", 300)
        check("every word of the program's memory came back from the swap "
              "file on the first disk (%s)" % state, state == "whole")
        free, swap = mem(q)
        c = free // 1024 + OVER_MIB
        out = q.command("run swaptest64 %d" % c, "[swaptest64] done",
                        timeout=300)
        check("a program swaps after the installation, its pages whole",
              "pages came back whole" in out)
        free, swap2 = mem(q)
        check("its pages went out to the swap file (%s evicted)"
              % ((swap2[2] - evicted) if swap2 else "-"),
              swap2 is not None and swap2[2] - evicted >= LEAST_SWAPPED)
    finally:
        q.close()

    part = installed(second, files, "the second disk")
    if part:
        part.close()
    sys_disk = Ext2Image(first)
    clean, problems = sys_disk.fsck()
    check("the first disk's file system, which holds the swap file, is "
          "whole too (%s)" % (problems[:3],), clean)
    st = sys_disk.stat("/swap.sys")
    check("and the swap file is still in it (%s B)"
          % (st["size"] if st else "-"),
          st is not None and st["size"] >= 1024 * 1024)


def through_the_window(work):
    """One disk, as in whole_disk, and the installer's own window asked
    for the whole of it while memory is too full to take the swapped
    pages back"""
    esp = os.path.join(work, "shellstick")
    target = os.path.join(work, "disk3.img")
    nvram = os.path.join(work, "vars3.fd")
    slog = os.path.join(work, "serial3.log")
    make_stick(esp, shell=True)
    blank(target, DISK_MIB)
    shutil.copy(OVMF_VARS, nvram)

    q = Qemu(KERNEL, INITRD, esp=esp, disk=target, sata=True, serial=slog,
             qemu="qemu-system-x86_64", uefi=(OVMF_CODE, nvram))
    try:
        out = q.wait_serial("thread64>", timeout=120)
        check("started at its shell, the live system formats the blank "
              "disk and keeps its swap file on it",
              "TFS4: an empty disk formatted" in out and
              re.search(r"Page swapping: \d+ KiB on the disk \(swap\.sys\)",
                        out) is not None)
        said = q.sudo("set language pl", "language = pl")
        check("the installer will speak Polish",
              "language = pl" in said)

        free, swap = mem(q)
        a = free // 1024 // 2
        b = free // 1024 - a + WINDOW_OVER_MIB
        check("a program holds %d MiB" % a, hold(q, a, "goA", 180))
        check("and another %d MiB, %d past the free memory"
              % (b, WINDOW_OVER_MIB), hold(q, b, "goB", 300))

        seen = len(q.serial())
        q.type_line("install")
        # The whole screen wants a run of frames four times the window's,
        # and with memory this full there may be none: the installer then
        # stays a window in the kiosk's frame - drawn, not a blank screen
        # every draw of which was refused
        name, _, ground, aurora, n = installer_up(q, 90, window=True)
        vx, vy, vw, vh = view()
        check("'install' puts the installer on the screen, drawn: on the "
              "whole of it, or with no memory for a buffer that size in its "
              "window (%s; '%s', its ground %d/%d along the edges)"
              % ("the whole screen" if vw is None else
                 "a %dx%d window" % (vw, vh), name, ground, n),
              name == "ThreadOS" and ground == n)
        if name != "ThreadOS":
            return
        screen = raw(q)
        x, y, w, h = choice_rect("install", screen)
        click(q, x + w // 2, y + h // 2)

        # A disk with no table cannot take ThreadOS beside anything: that
        # card says so, and nothing can go on until the whole disk is
        # chosen
        text = poll(q, read_where, "Dysk nie ma tablicy partycji")
        check("the installer says the disk has no partition table",
              "Dysk nie ma tablicy partycji" in text)
        check("and offers nothing to go on with beside it",
              [c for _, _, c in buttons(q)] == [BTN])
        x, y, w, h = mode_rect("whole", screen)
        click(q, x + w // 2, y + h // 2)
        text = poll(q, read_where, "Wszystko na tym dysku zostanie usunięte")
        check("the whole disk, which it says will be erased",
              "Wszystko na tym dysku zostanie usunięte" in text and
              [c for _, _, c in buttons(q)] == [BTN, DANGER])
        press(q, DANGER)
        text = poll(q, lambda q: read_check(q, 6) + read_check(q, 7),
                    "Wpisz ERASE")
        check("and asks for the word", "Wpisz ERASE" in text)
        q.type_line("ERASE")

        deadline = time.time() + 120
        text = ""
        while time.time() < deadline:
            text = read_work(q)
            if "Operacja się nie powiodła" in text or "Gotowe" in text:
                break
            time.sleep(0.5)
        check("the installer says it did not work",
              "Operacja się nie powiodła" in text and "Gotowe" not in text)
        check("and why: the programs' memory in this disk's swap file, "
              "with no room for it in RAM",
              "pliku wymiany na tym dysku" in text and
              "brakuje miejsca" in text)
        check("what to do about it, and that nothing was written",
              "Zamknij program albo uruchom ponownie" in text and
              "Niczego nie zapisano" in text)
        check("instead of only naming the step it stopped at",
              "Zatrzymano na" not in text)
        m = re.search(r"Page swapping: (\d+) KiB of programs' memory lies "
                      r"in the swap file", q.serial()[seen:])
        check("the kernel refused for the pages in the swap file (%s KiB)"
              % (m.group(1) if m else "-"),
              m is not None and int(m.group(1)) >= LEAST_SWAPPED * 4)
    finally:
        q.close()

    check("the disk still has its file system, and no partition table",
          no_gpt_and_tfs4(target))


def kept_file(q):
    """What 'cat /kept' says: the file system before a format keeps the
    file, the one a format makes has no such thing"""
    start = len(q.serial())
    q.type_line("cat /kept")
    out = after(q, start, ["before the format", "there is no file"], 20)
    return ("there" if "before the format" in out else
            "gone" if "there is no file" in out else "no answer")


def format_over(work):
    """One disk, as in whole_disk, and the shell's 'format' asked for
    the whole of it: first while memory is too full to take the swapped
    pages back, then with room"""
    esp = os.path.join(work, "formatstick")
    target = os.path.join(work, "disk4.img")
    nvram = os.path.join(work, "vars4.fd")
    slog = os.path.join(work, "serial4.log")
    make_stick(esp, shell=True)
    blank(target, DISK_MIB)
    shutil.copy(OVMF_VARS, nvram)

    q = Qemu(KERNEL, INITRD, esp=esp, disk=target, sata=True, serial=slog,
             qemu="qemu-system-x86_64", uefi=(OVMF_CODE, nvram))
    try:
        out = q.wait_serial("thread64>", timeout=120)
        check("format: the live system formats the blank disk and keeps "
              "its swap file on it",
              "TFS4: an empty disk formatted" in out and
              re.search(r"Page swapping: \d+ KiB on the disk \(swap\.sys\)",
                        out) is not None)
        q.command("write /kept before the format", "write:", timeout=20)

        free, swap = mem(q)
        a = free // 1024 // 2
        b = free // 1024 - a + OVER_MIB
        check("format: a program holds %d MiB" % a, hold(q, a, "goA", 180))
        check("format: and another %d MiB, %d past the free memory"
              % (b, OVER_MIB), hold(q, b, "goB", 300))
        free, swap = mem(q)
        check("format: their pages lie in the swap file (%s pages)"
              % (swap[0] if swap else "-"),
              swap is not None and swap[0] >= LEAST_SWAPPED)

        said = q.sudo("format", "Type YES")
        said += q.command("YES", "format:", timeout=120, line=True)
        check("with the swapped pages unable to come back, 'format' says "
              "so and formats nothing",
              "nothing was formatted" in said and
              "format: it did not work" in said)
        kept = kept_file(q)
        check("the file system is the one that was there (/kept %s)" % kept,
              kept == "there")
        state = release(q, "goB", 300)
        check("the second program's pages came back whole after the "
              "refusal (%s)" % state, state == "whole")
        free, swap = mem(q)
        check("the first program's pages still lie in the swap file when "
              "'format' is asked again (%s pages)"
              % (swap[0] if swap else "-"),
              swap is not None and swap[0] >= LEAST_SWAPPED)

        said = q.sudo("format", "Type YES")
        said += q.command("YES", "format:", timeout=300, line=True)
        m = re.search(r"Page swapping: off, (\d+) pages back in memory", said)
        check("with room, the swapped pages come back into memory before "
              "the disk is formatted (%s)" % (m.group(1) if m else "-"),
              m is not None and int(m.group(1)) >= LEAST_SWAPPED)
        check("the whole disk is formatted",
              "format: done - the whole disk is a ThreadOS TFS4 now" in said)
        check("and the new file system gets a swap file of its own",
              re.search(r"Page swapping: \d+ KiB on the disk \(swap\.sys\)",
                        said) is not None)
        kept = kept_file(q)
        check("the old file system is gone (/kept %s)" % kept,
              kept == "gone")

        state = release(q, "goA", 300)
        check("every word of the first program's memory came back after "
              "the format wrote over the sectors its pages lay in (%s)"
              % state, state == "whole")
        free, swap = mem(q)
        check("the new swap file is in use, and empty (%s)" % (swap,),
              swap is not None and swap[0] == 0 and swap[1] > 0)
        evicted = swap[2] if swap else 0
        c = free // 1024 + OVER_MIB
        out = q.command("run swaptest64 %d" % c, "[swaptest64] done",
                        timeout=300)
        check("a program swaps through the new swap file, its pages whole",
              "pages came back whole" in out)
        free, swap2 = mem(q)
        check("its pages went out to the swap file (%s evicted)"
              % ((swap2[2] - evicted) if swap2 else "-"),
              swap2 is not None and swap2[2] - evicted >= LEAST_SWAPPED)
    finally:
        q.close()

    disk = Ext2Image(target)
    clean, problems = disk.fsck()
    check("format: e2fsck -fn finds nothing to fix in the new file system "
          "(%s)" % (problems[:3],), clean)
    st = disk.stat("/swap.sys")
    check("and its swap file lies in it (%s B)" % (st["size"] if st else "-"),
          st is not None and st["size"] >= 1024 * 1024)


def main():
    print()
    print("--- the swap file and the installer ---")

    reason = no64()
    if reason:
        print("SKIPPED: " + reason)
        return summary()
    if not mtools_ok():
        print("SKIPPED: no mtools")
        return summary()
    if not os.path.exists(LOADER):
        subprocess.run(["make", "BUILD=" + BUILD, "efi"], cwd=ROOT,
                       stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    if not os.path.exists(LOADER):
        print("SKIPPED: no build/BOOTX64.EFI (apt install clang lld)")
        return summary()
    if not os.path.exists(OVMF_CODE) or not os.path.exists(OVMF_VARS):
        print("SKIPPED: no OVMF firmware")
        return summary()
    if shutil.which("debugfs") is None:
        print("SKIPPED: no debugfs (e2fsprogs)")
        return summary()

    work = tempfile.mkdtemp()
    esp = os.path.join(work, "stick")
    files = [("/EFI/ThreadOS/BOOTX64.EFI", blob(LOADER)),
             ("/EFI/ThreadOS/threados64.bin", blob(KERNEL64)),
             ("/EFI/ThreadOS/initrd64.img", blob(INITRD64)),
             ("/EFI/BOOT/BOOTX64.EFI", blob(LOADER))]
    try:
        make_stick(esp)
        whole_disk(esp, work, files)
        other_disk(esp, work, files)
        through_the_window(work)
        format_over(work)
    finally:
        shutil.rmtree(work, ignore_errors=True)
    return summary()


if __name__ == "__main__":
    sys.exit(main())
