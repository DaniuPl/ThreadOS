#!/usr/bin/env python3
"""ThreadOS smoke test: who is at the machine, and what that lets them do.

Everything that ran could do everything. A program in ring 3 could
overwrite the file the system reads its settings from at boot, delete
the swap file, or change the machine's name - and so could anybody who
typed a command. There was nobody to ask, because there was nobody.

There are two now: an admin, who may change the system, and a plain
user, who may do everything else. Two levels, no groups, no owners per
file - enough to say the thing worth saying, that changing the system
is a different act from using it.

What is checked here is the whole road, not the flag:

  the refusal is REAL - after it, the setting still has its old value,
  and the system file is still there
  the password is the only way up, a wrong one does not open anything,
  and three wrong ones in a row shut the door for a while
  the right lasts for ONE command: after 'sudo set ...' the next
  command is a plain user's again
  a program in ring 3 is refused by the KERNEL, not by the program:
  writing over swap.sys is 'not permitted', which is a different
  answer from 'there is no such file' - and the file is still on the
  disk afterwards, as the host reads it
  the new password survives a restart, and the public settings file
  contains no account credential

Run on its own or through scripts/run_tests.py, which starts all the
groups in parallel.
"""

import os
import re
import sys
import tempfile
import time

sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
from ptest import *          # noqa: F401,F403
from ptest import check, summary, Ext2Image

DISK_MB = 16


def new_disk():
    path = tempfile.mktemp(suffix=".img")
    with open(path, "wb") as f:
        f.truncate(DISK_MB * 1024 * 1024)
    return path


def sudo(q, command, password, wait, timeout=30):
    """'sudo <command>', then the password on the line the shell asks
    for it on. The password never appears on the screen, so we wait for
    what comes after it."""
    q.type_line("sudo " + command)
    time.sleep(1)
    return q.command(password, wait, timeout=timeout, line=True)


def main():
    disk = new_disk()
    slog = tempfile.mktemp(suffix=".log")

    print("--- an ordinary user ---")
    try:
        q = Qemu(KERNEL, INITRD, disk, append=TEXT_MODE, serial=slog)
        try:
            boot = q.wait_serial("thread64>", timeout=60)
            m = re.search(r"Page swapping: (\d+) KiB on the disk", boot)
            swap_bytes = int(m.group(1)) * 1024 if m else None

            out = q.command("whoami", "(user)", timeout=30)
            check("the machine comes up as an ordinary user",
                  "guest (user)" in out)

            refused = q.command("set name machine", "set:", timeout=30,
                                line=True)
            check("changing a setting is refused",
                  "needs admin" in refused)
            # A refusal that changed the setting anyway would be worse
            # than no refusal at all
            listing = q.command("set", "usage:", timeout=30)
            check("and the setting REALLY did not change",
                  re.search(r"name = thread\b", listing) is not None)

            # The console must not be the way round the rule the rest of
            # the machine keeps
            wr = q.command("write system.cfg whatever", "permission",
                           timeout=30)
            check("writing to a system file from the console is refused",
                  "no permission" in wr)

            # ...and neither must a program in ring 3: this refusal
            # comes from the kernel, through the syscall. An ordinary
            # file next to it is written by the same program, so what
            # is refused is the system file and not the user.
            ok = q.command("run js -e writeFile('mine.txt','x')",
                           "done, exit code", timeout=60, line=True)
            check("a ring 3 program may write an ordinary file",
                  "done, exit code 0" in ok)
            wr = q.command("run js -e writeFile('swap.sys','x')",
                           "done, exit code", timeout=60, line=True)
            check("a ring 3 program is refused writing over a system file",
                  "writeFile 'swap.sys': Permission denied" in wr)
            check("and it is a refusal, not 'there is no file'",
                  "No such file" not in wr)

            # --- the password ---------------------------------------
            q.type_line("sudo set name machine")
            time.sleep(1)
            bad = q.command("invalid", "sudo:", timeout=30, line=True)
            check("a wrong password opens nothing", "wrong password" in bad)
            listing = q.command("set", "usage:", timeout=30)
            check("and after a wrong password the setting is still the old one",
                  re.search(r"name = thread\b", listing) is not None)

            out = sudo(q, "set name machine", "thread", "saved")
            check("the right password runs the command as admin",
                  "name = machine (saved)" in out)

            # One command, not a session
            out = q.command("whoami", "(user)", timeout=30)
            check("after the command we are an ordinary user again",
                  "guest (user)" in out)

            # --- an admin session, and the way out of it -------------
            q.command("sudo", "password:", timeout=20)
            out = q.command("thread", "admin", timeout=30, line=True)
            check("'sudo' with no command gives an admin session",
                  "you are admin" in out)
            out = q.command("whoami", "admin", timeout=30, line=True)
            check("and 'whoami' confirms the admin role", "(admin)" in out)
            out = q.command("set color 14", "saved", timeout=30, line=True)
            check("in an admin session the settings change with no question",
                  "color = 14 (saved)" in out)
            out = q.command("logout", "user", timeout=30)
            check("'logout' ends the session", "an ordinary user" in out)
            out = q.command("set color 9", "set:", timeout=30, line=True)
            check("and after the logout it is forbidden again",
                  "needs admin" in out)

            # --- three wrong answers in a row ------------------------
            # A six-character password is an afternoon's work for a
            # program that may ask as fast as it likes
            for _ in range(3):
                q.type_line("sudo set color 9")
                time.sleep(0.8)
                q.command("wrongpassword", "sudo:", timeout=30)
            q.type_line("sudo set color 9")
            time.sleep(0.8)
            out = q.command("thread", "sudo:", timeout=30, line=True)
            check("after three wrong attempts even the right password does not work",
                  "wrong password" in out)
            time.sleep(7)               # the lock is about five seconds
            out = sudo(q, "set color 9", "thread", "saved", timeout=40)
            check("after a moment the right password works again",
                  "color = 9 (saved)" in out)

            # --- changing the password -------------------------------
            q.type_line("sudo passwd")
            q.command("thread", "current password:", timeout=30)
            q.command("thread", "new password:", timeout=30)
            q.command("newpassword", "again:", timeout=30)
            # 'passwd' starts only its refusals: waiting for it ran to
            # the timeout whenever the password did change
            out = q.command("newpassword", ["password changed", "passwd:"],
                            timeout=30)
            check("password changed", "password changed" in out)

            # The credential is stored only in the protected account DB.
            # To the prompt: a credential could be anywhere in the file
            f = q.to_prompt("cat system.cfg", "background=", timeout=30)
            check("the public settings file contains no account credential",
                  "password=" not in f and "newpassword" not in f)
        finally:
            q.close()

        # swap.sys is private even to read, so the guest cannot list
        # it - the host reads the disk instead, before the next boot
        # sizes the file anew
        swap = Ext2Image(disk).stat("/swap.sys")
        check("the system file is still on the disk, whole (%s B, the "
              "boot reserved %s B)" % (swap["size"] if swap else "none",
                                      swap_bytes),
              swap is not None and swap["type"] == "regular" and
              swap_bytes and swap["size"] == swap_bytes)

        print("--- after a restart on the same disk ---")
        slog2 = tempfile.mktemp(suffix=".log")
        q2 = Qemu(KERNEL, INITRD, disk, append=TEXT_MODE, serial=slog2)
        try:
            # The prompt carries the machine's name, which was changed
            # through sudo before the restart
            boot = q2.wait_serial("64> ", timeout=60)
            check("the name set as admin survived the restart",
                  "machine64> " in boot)
            q2.type_line("sudo set color 12")
            time.sleep(1)
            out = q2.command("thread", "sudo:", timeout=30, line=True)
            check("the old password no longer works after the restart",
                  "wrong password" in out)
            time.sleep(1)
            out = sudo(q2, "set color 12", "newpassword", "saved",
                       timeout=40)
            check("the new password survived the restart",
                  "color = 12 (saved)" in out)
        finally:
            q2.close()
            if os.path.exists(slog2):
                os.unlink(slog2)
    finally:
        for f in (disk, slog):
            if os.path.exists(f):
                os.unlink(f)

    return summary()


sys.exit(main())
