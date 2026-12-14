#!/usr/bin/env python3
"""ThreadOS smoke test: installing beside, and starting ThreadOS afresh.

A disk that had ThreadOS on it before has a partition of ours with
somebody's accounts in it. Installed beside the other system, the new
ThreadOS keeps that partition as it is - its accounts, its settings,
its files - and starts at their lock screen. The third way empties
that one partition, and only it: the new system starts at its Welcome,
and the other system, the EFI partition's other files and the table
are as they were.

The disk here is a laptop's after an earlier ThreadOS: an EFI partition
with Windows' loader and an old ThreadOS's files in it, a Windows
partition, and a partition of ours that Linux's mke2fs made with an
account's settings and a file in a home folder. The stick starts the
installer on the whole screen, as a stick does; this group picks the
way on that screen, in Polish, reads what each screen says, types the
word, and then reads the disk back on the host: the table and the
neighbours byte for byte (mtools, the marks make_gpt_disk left), and
our partition through debugfs and e2fsck. At the end the disk is
booted on its own, and has to begin with the Welcome.

The text installer says the same in the console: on a disk with no
partition of ours it refuses, and on one with it, it names the
partition and wants ERASE, not YES.

Run on its own or through scripts/run_tests.py.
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
from ptest import (check, summary, no64, make_gpt_disk, gpt_intact, gpt_read,
                   neighbours_intact, mtools_ok, fat_format, fat_mkdirs,
                   fat_put, fat_get, GUID_TFS4, Ext2Image)
# The installer as t_ginstal reads it
from t_ginstal import (installer_up, raw, lay, choice_rect, mode_rect,
                       fresh_rect, click, poll, read_start, read_where,
                       read_fresh, read_check, read_done, buttons,
                       button_words, press, size_mib, BTN, ACCENT, DANGER)

ESP_START = 2048
ESP_SECTORS = 204800
OURS_START = 2048 + ESP_SECTORS + 409600      # make_gpt_disk's third
OURS_TYPE = b"THREADOS-TFS4\x00\x00\x01"
OLD_FS_MIB = 64                               # what the old mke2fs made

OVMF_CODE = "/usr/share/OVMF/OVMF_CODE_4M.fd"
OVMF_VARS = "/usr/share/OVMF/OVMF_VARS_4M.fd"
ROOT = os.path.dirname(os.path.dirname(os.path.dirname(
    os.path.abspath(__file__))))
BUILD = os.path.dirname(os.path.abspath(KERNEL64))
LOADER = os.path.join(BUILD, "BOOTX64.EFI")

FOREIGN = b"MZ-this-is-somebody-elses-bootmgfw-" * 300
# Windows' copy of its loader under the name a firmware falls back to:
# no program the firmware can start, so it goes on down its list
FOREIGN_FALLBACK = b"MZ-somebody-elses-loader-in-EFI-BOOT-" * 200
OLD_KERNEL = b"an-older-threados-kernel-" * 2000
OLD_NOTE = b"written by the ThreadOS that was here before\n"


def blob(path):
    with open(path, "rb") as fh:
        return fh.read()


def old_threados(path, work):
    """The laptop after an earlier ThreadOS: its partition (of our
    type, named as the installer names it) holds an account's settings
    and a file in the account's home; the EFI partition holds Windows'
    loader and the old system's kernel"""
    make_gpt_disk(path, third_type=OURS_TYPE, third_name="ThreadOS")
    tree = os.path.join(work, "old-" + os.path.basename(path))
    os.makedirs(os.path.join(tree, "home", "admin"))
    # Settings from before the account database: the system takes them
    # as an account that exists (kernel/user.c), so there is no Welcome
    with open(os.path.join(tree, "system.cfg"), "w") as fh:
        fh.write("language=en\ntheme=dark\n")
    with open(os.path.join(tree, "home", "admin", "old.txt"), "wb") as fh:
        fh.write(OLD_NOTE)
    made = subprocess.run(["mke2fs", "-q", "-F", "-t", "ext2", "-b", "4096",
                           "-L", "ThreadOS", "-E",
                           "offset=%d" % (OURS_START * 512), "-d", tree,
                           path, "%dM" % OLD_FS_MIB],
                          capture_output=True).returncode == 0
    made = made and fat_format(path, ESP_START, ESP_SECTORS, fat32=True,
                               label="LAPTOPESP")
    fat_mkdirs(path, ESP_START, ["/EFI", "/EFI/Microsoft",
                                 "/EFI/Microsoft/Boot", "/EFI/ThreadOS",
                                 "/EFI/BOOT"])
    fat_put(path, ESP_START, FOREIGN, "/EFI/Microsoft/Boot/bootmgfw.efi")
    fat_put(path, ESP_START, FOREIGN_FALLBACK, "/EFI/BOOT/BOOTX64.EFI")
    fat_put(path, ESP_START, OLD_KERNEL, "/EFI/ThreadOS/threados64.bin")
    return made


def ours(path):
    """Our partition as the host reads it: (first sector, sectors)"""
    ok, parts, _ = gpt_read(path)
    if not ok or len(parts) != 3:
        return None
    return parts[2][1], parts[2][2] - parts[2][1] + 1


def fs_bytes(part):
    """How much of the partition the file system in it says it spans"""
    out, _ = part.debugfs("stats")
    count = re.search(r"Block count:\s+(\d+)", out)
    size = re.search(r"Block size:\s+(\d+)", out)
    return int(count.group(1)) * int(size.group(1)) if count and size else 0


def stick(where, live):
    os.makedirs(os.path.join(where, "EFI", "BOOT"))
    shutil.copy(LOADER, os.path.join(where, "EFI", "BOOT", "BOOTX64.EFI"))
    shutil.copy(KERNEL64, os.path.join(where, "threados64.bin"))
    shutil.copy(INITRD64, os.path.join(where, "initrd64.img"))
    if live:
        stick_starts_live(where)     # the text part types at the shell
    # otherwise threadboot hands the kernel 'install': the installer on
    # the whole screen, as a stick starts


def in_the_window(work):
    """The way a person takes: the stick's installer, Polish, beside the
    other system with ThreadOS's partition emptied"""
    esp = os.path.join(work, "stick")
    target = os.path.join(work, "laptop.img")
    nvram = os.path.join(work, "vars.fd")
    slog = os.path.join(work, "serial.log")
    slog2 = os.path.join(work, "serial2.log")
    slog3 = os.path.join(work, "serial3.log")
    stick(esp, live=False)

    check("the laptop's disk after an earlier ThreadOS is ready (GPT, "
          "FAT32 from mtools, our partition from mke2fs)",
          old_threados(target, work))
    where = ours(target)
    check("its table holds together, with our partition third", where)
    if not where:
        return
    start, sectors = where
    part_mib = sectors // 2048
    ok, table_before, _ = gpt_read(target)
    old = Ext2Image(target, start, sectors)
    check("the old partition holds the account's settings and its file, "
          "as the host reads it (so their absence later means something)",
          old.read("/home/admin/old.txt") == OLD_NOTE and
          old.exists("/system.cfg") and
          fs_bytes(old) == OLD_FS_MIB * 1024 * 1024)
    old.close()

    want_loader = blob(LOADER)
    want_kernel = blob(KERNEL64)
    want_initrd = blob(INITRD64)

    shutil.copy(OVMF_VARS, nvram)
    q = Qemu(KERNEL, INITRD, esp=esp, disk=target, sata=True, serial=slog,
             qemu="qemu-system-x86_64", uefi=(OVMF_CODE, nvram))
    try:
        name, _, ground, aurora, n = installer_up(q, 120)
        check("the stick starts the installer on the whole screen ('%s', "
              "%d of %d samples its ground)" % (name, ground, n),
              name == "ThreadOS" and ground == n)
        if name != "ThreadOS":
            return
        screen = raw(q)
        L = lay(screen)
        # The language chip at the top right: Polish, for this boot
        click(q, L.w - L.m("EDGE") - 20, L.b(20, 12) + L.b(32, 28) // 2)
        text = poll(q, read_start, "Wypróbuj")
        check("the language chip turns the installer to Polish (%r)"
              % text[:80], "Wypróbuj" in text and "Działa z nośnika" in text)

        x, y, w, h = choice_rect("install", screen)
        click(q, x + w // 2, y + h // 2)
        text = poll(q, lambda q: read_where(q, fresh=True),
                    "Gdzie zainstalować ThreadOS?")
        check("installing asks where", "Gdzie zainstalować ThreadOS?" in text)
        check("beside the other system is the way already chosen, and the "
              "partition of ours stays as it is after (%r)" % text,
              "EFI + ThreadOS" in text and
              "ThreadOS · bez zmian" in text and
              "Windows · bez zmian" in text and
              "inny system nadal się uruchomi" in text)
        check("the way on is the thread's colour, as for any install beside",
              [c for _, _, c in buttons(q)] == [BTN, ACCENT])

        # The row under the cards: there because this disk has a
        # partition of ours, and it names which
        row = poll(q, read_fresh, "Zacznij ThreadOS od nowa")
        check("under the cards a row offers to start ThreadOS afresh, "
              "naming our partition (%r)" % row,
              "Zacznij ThreadOS od nowa" in row and
              "ThreadOS · #3 · " + size_mib(part_mib) in row)
        check("and says what that erases, and where it starts",
              "konta, ustawienia i pliki" in row and
              "Zacznie od powitania" in row)

        fx, fy, fw, fh = fresh_rect(screen)
        click(q, fx + fw // 2, fy + fh // 2)
        text = poll(q, lambda q: read_where(q, fresh=True), "wyczyszczona")
        check("ticked, the disk after has our partition emptied, and only "
              "it: Windows still untouched",
              "ThreadOS · wyczyszczona" in text and
              "Windows · bez zmian" in text and
              "ThreadOS · bez zmian" not in text)
        check("and the line under the bars says so in red words",
              "Partycja ThreadOS zostanie wyczyszczona; inny system nadal "
              "się uruchomi." in text)
        check("the way on turns madder, as for anything that erases",
              [c for _, _, c in buttons(q)] == [BTN, DANGER])

        # Unticked, beside again - and ticked once more
        click(q, fx + fw // 2, fy + fh // 2)
        text = poll(q, lambda q: read_where(q, fresh=True),
                    "ThreadOS · bez zmian")
        check("a second click unticks it: beside, keeping the partition",
              "ThreadOS · bez zmian" in text and "wyczyszczona" not in text
              and [c for _, _, c in buttons(q)] == [BTN, ACCENT])
        click(q, fx + fw // 2, fy + fh // 2)
        poll(q, lambda q: read_where(q, fresh=True), "wyczyszczona")
        # The whole disk's card turns it off with the beside way, and
        # the beside card brings back the way that was ticked
        x, y, w, h = mode_rect("whole", screen)
        click(q, x + w // 2, y + h // 2)
        text = poll(q, lambda q: read_where(q, fresh=True), "partycje: 3")
        check("the whole disk is still the other card",
              "Wszystko na tym dysku zostanie usunięte" in text)
        x, y, w, h = mode_rect("beside", screen)
        click(q, x + w // 2, y + h // 2)
        text = poll(q, lambda q: read_where(q, fresh=True), "wyczyszczona")
        check("and back on the beside card, starting afresh is still "
              "ticked", "ThreadOS · wyczyszczona" in text)
        check("still nothing on the disk has changed",
              fat_get(target, ESP_START, "/EFI/ThreadOS/threados64.bin")
              == OLD_KERNEL)
        press(q, DANGER)

        # --- What will change. Four things written (our partition
        # emptied, the loader, the system, the boot entry - the name the
        # firmware falls back to is Windows'), five left alone (Windows,
        # the EFI partition's files, that loader, the other disks - the
        # stick is one - and the stick): the word's panel is under five
        text = poll(q, lambda q: read_check(q, 5), "Wpisz ERASE")
        check("the list of what is written begins with our partition "
              "emptied, and what that takes",
              "Partycja ThreadOS zostanie wyczyszczona" in text and
              "#3 · %s · konta, ustawienia i pliki" % size_mib(part_mib)
              in text)
        check("then the files beside the other system",
              "threadboot, program rozruchowy" in text and
              "System: jądro i initrd" in text and
              "Wpis rozruchowy ThreadOS" in text)
        check("and Windows among what is not touched - our partition not",
              "Windows, " in text and "ThreadOS, " not in text)
        check("nor Windows' loader under the name the firmware falls back "
              "to", "/EFI/BOOT/BOOTX64.EFI" in text and
              "Cudzy — zostaje" in text)
        check("it asks for ERASE, not YES, and says what for",
              "Wpisz ERASE wielkimi literami, aby wyczyścić partycję "
              "ThreadOS i zainstalować" in text)
        q.type_line("YES")
        text = poll(q, lambda q: read_check(q, 5),
                    "to nie jest wymagane słowo ERASE")
        check("YES, the word for beside, is not the word here",
              "to nie jest wymagane słowo ERASE" in text)
        q.type_line("ERASE", enter=False)
        deadline = time.time() + 10
        while time.time() < deadline and \
                [c for _, _, c in buttons(q)] != [BTN, DANGER]:
            time.sleep(0.5)
        check("ERASE wakes the button, madder, to erase and install",
              [c for _, _, c in buttons(q)] == [BTN, DANGER] and
              "Wymaż i zainstaluj" in button_words(q))
        q.type_line("")
        done = poll(q, read_done, "ThreadOS jest na tym komputerze",
                    timeout=180)
        check("the installation runs to the end",
              "ThreadOS jest na tym komputerze" in done)
        check("beside the other system, in the boot menu",
              "obok innego systemu" in done)
    finally:
        q.close()

    # --- the disk, as the host reads it
    ok, table_after, why = gpt_read(target)
    check("the table holds together and is the same table: the same "
          "partitions where they were%s" % ("" if ok else ": " + why),
          ok and [(p[0], p[1], p[2]) for p in table_after]
          == [(p[0], p[1], p[2]) for p in table_before])
    check("our partition is still of our type", ok and
          table_after[2][0] == GUID_TFS4)
    check("the Windows partition is untouched",
          neighbours_intact(target, which=(1,)))
    check("Windows' loader on the EFI partition is untouched",
          fat_get(target, ESP_START, "/EFI/Microsoft/Boot/bootmgfw.efi")
          == FOREIGN)
    check("and so is its copy the firmware falls back to",
          fat_get(target, ESP_START, "/EFI/BOOT/BOOTX64.EFI")
          == FOREIGN_FALLBACK)
    for path, want in (("/EFI/ThreadOS/BOOTX64.EFI", want_loader),
                       ("/EFI/ThreadOS/threados64.bin", want_kernel),
                       ("/EFI/ThreadOS/initrd64.img", want_initrd)):
        got = fat_get(target, ESP_START, path)
        check("%s byte for byte, over the old one (%d B)" % (path, len(want)),
              got == want)
    part = Ext2Image(target, start, sectors)
    check("the old account's file is gone from our partition",
          part.read("/home/admin/old.txt") is None and
          not part.exists("/home/admin/old.txt"))
    check("and so are its settings", not part.exists("/system.cfg"))
    spans = fs_bytes(part)
    check("the partition holds a new file system, the whole of it, not "
          "the old 64 MiB one with files deleted (%d MiB)" % (spans >> 20),
          spans >= (sectors * 512) * 95 // 100)
    clean, problems = part.fsck()
    check("e2fsck -fn finds nothing to fix in it (%s)" % problems[:3], clean)
    part.close()

    # --- the disk on its own. Windows' loader (here a file that is no
    # program) fails, and OVMF stops at its own shell, which it keeps
    # ahead of entries added later; a laptop goes on to Windows. Either
    # way ThreadOS is the entry picked from the firmware's boot menu,
    # which is what BootNext is: that entry, once. (No network card:
    # OVMF would try the network first, and give up only slowly.)
    q2 = Qemu(KERNEL, INITRD, disk=target, sata=True, nic=None,
              serial=slog2, qemu="qemu-system-x86_64",
              uefi=(OVMF_CODE, nvram))
    number = None
    try:
        q2.wait_serial("Shell> ", timeout=120)
        time.sleep(1)
        seen = len(q2.serial())
        q2.type_line("bcfg boot dump")
        dump = q2.wait_after(seen, "Shell> ", timeout=30)
        flat = re.sub(r"\x1b\[[0-9;]*[A-Za-z]", "", dump)
        entry = re.search(r"Boot([0-9A-F]{4})\s+Desc\s+- ThreadOS\s+"
                          r"DevPath\s+- (\S+)", flat)
        check("the firmware lists the entry the installer made: ThreadOS, "
              "the loader in its own directory (%s)"
              % (entry.group(2) if entry else "not there"),
              entry is not None and
              entry.group(2).endswith("\\EFI\\ThreadOS\\BOOTX64.EFI"))
        if entry:
            number = entry.group(1)
            seen = len(q2.serial())
            q2.type_line("setvar BootNext -guid "
                         "8be4df61-93ca-11d2-aa0d-00e098032b8c -bs -rt -nv "
                         "=%s%s" % (number[2:], number[:2]))
            q2.wait_after(seen, "Shell> ", timeout=30)
    finally:
        q2.close()
    if not number:
        return

    q3 = Qemu(KERNEL, INITRD, disk=target, sata=True, nic=None,
              serial=slog3, qemu="qemu-system-x86_64",
              uefi=(OVMF_CODE, nvram))
    try:
        out = q3.wait_serial("threadboot: ThreadOS", timeout=60)
        check("the entry starts threadboot from the disk, with no stick",
              "threadboot" in out)
        out = q3.wait_serial("The 64-bit system is ready", timeout=120)
        check("which starts the installed system, on the TFS in our "
              "partition", "TFS ready" in out)
        check("and reaches its desktop", q3.wait_desktop())
        check("through the Welcome, which made the profile - the old "
              "account is not there to sign in to",
              "[welcome] made admin" in q3.serial())
        out = q3.command("write kept.txt the-new-system", "write:",
                         timeout=20, line=True)
        check("and keeps a file on that partition", "written" in out)
    finally:
        q3.close()
    part = Ext2Image(target, start, sectors)
    check("which the host reads back from it",
          part.read("/home/admin/kept.txt") == b"the-new-system\n")
    part.close()


def in_the_console(work):
    """'install text fresh': refused on a disk with no partition of
    ours, and on one with it a plan that names it and wants ERASE"""
    esp = os.path.join(work, "livestick")
    plain = os.path.join(work, "plain.img")
    second = os.path.join(work, "second.img")
    nvram = os.path.join(work, "vars4.fd")
    slog = os.path.join(work, "serial4.log")
    stick(esp, live=True)
    make_gpt_disk(plain)
    fat_format(plain, ESP_START, ESP_SECTORS, fat32=True, label="PLAINESP")
    check("a second laptop's disk with ThreadOS on it",
          old_threados(second, work))
    where = ours(second)
    if not where:
        return

    shutil.copy(OVMF_VARS, nvram)
    q = Qemu(KERNEL, INITRD, esp=esp, disk=plain, disk2=second, sata=True,
             serial=slog, qemu="qemu-system-x86_64", uefi=(OVMF_CODE, nvram))
    try:
        q.wait_serial("The 64-bit system is ready", timeout=120)
        check("the live stick reaches its desktop", q.wait_desktop())
        out = q.command("install text fresh", "start afresh", timeout=40,
                        line=True)
        check("on a disk with no partition of ours there is nothing to "
              "start afresh, and it says so",
              "there is no ThreadOS partition on this disk to start afresh"
              in out)
        out = q.command("install text fresh 2", "Type ERASE", timeout=40)
        check("on the disk with one, the plan names it: its number and "
              "its size",
              "THE ThreadOS PARTITION (number 3, %d MiB) WILL BE EMPTIED"
              % (where[1] // 2048) in out)
        check("and says what goes with it",
              "its accounts, its settings and every file on it are erased"
              in out and "starts at its Welcome again" in out)
        check("and that the other partitions are not touched",
              "I do NOT touch: the partition table, the other partitions"
              in out)
        out = q.command("YES", "install:", timeout=20, line=True)
        check("YES is not the word for it: nothing is written",
              "nothing was written" in out)
    finally:
        q.close()
    part = Ext2Image(second, where[0], where[1])
    check("and the partition still holds its account's file",
          part.read("/home/admin/old.txt") == OLD_NOTE)
    part.close()


def main():
    print()
    print("--- starting ThreadOS afresh, beside the other system ---")

    reason = no64()
    if reason:
        print("SKIPPED: " + reason)
        return summary()
    if not mtools_ok():
        print("SKIPPED: no mtools")
        return summary()
    if shutil.which("mke2fs") is None or shutil.which("debugfs") is None:
        print("SKIPPED: no mke2fs/debugfs (apt install e2fsprogs)")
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
    if shutil.which("qemu-system-x86_64") is None:
        print("SKIPPED: no qemu-system-x86_64")
        return summary()

    work = tempfile.mkdtemp()
    try:
        in_the_window(work)
        in_the_console(work)
    finally:
        shutil.rmtree(work, ignore_errors=True)
    return summary()


if __name__ == "__main__":
    sys.exit(main())
