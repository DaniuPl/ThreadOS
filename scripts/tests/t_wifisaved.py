#!/usr/bin/env python3
"""ThreadOS smoke test: the Wi-Fi networks joined before, kept on the disk.

A network joined once is kept in .wifinets (kernel/wifinets.c) - its
name and the key WPA2 makes of its password (the PMK), never the
password - and the driver joins it again by itself. QEMU has no Intel
Wireless 3160, so the joining is tests/hw/iwl_model.c's (t_iwlwifi,
'rejoin'); here is what a machine without the card can show of it:

  - the disk is made with a .wifinets this test writes itself, by the
    layout kernel/wifinets.c's comment gives, with the PMK Python's
    hashlib makes: 'wifi saved' names both networks in it (one in reach
    of 'wifi test's recorded frames, one not);
  - Settings' list marks the one in reach "Remembered", and not Guest;
  - its sheet says Join needs no password, and Enter with none typed
    goes to the driver (which has no card) - not "8 to 63 characters";
  - Forget on the sheet forgets it: the list no longer marks it, and
    'wifi saved' names only the other; 'wifi forget' forgets that one;
  - after the machine is off, the file on the disk (read with debugfs)
    keeps nothing of either network, and never had the password.

Run on its own or through scripts/run_tests.py.
"""

import hashlib
import os
import struct
import subprocess
import sys
import tempfile
import time

sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
from ptest import *          # noqa: F401,F403
from ptest import check, summary, _kernel_define

_GS = "user/gsettings.c"


def d(name):
    return _kernel_define(_GS, name)


SEC_WIFI = GSET_SECTIONS.index("Wi-Fi")
DARK = theme("dark")
SHEET_W, SHEET_H = d("WIFI_SHEET_W"), d("WIFI_SHEET_H")
SAY_Y = d("WIFI_SHEET_SAY_Y")
BTN_W, BTN_H = d("WIFI_SHEET_BTN_W"), d("WIFI_SHEET_BTN_H")
PANE_X = GSET_PANE_X
LY, RH = d("WIFI_LIST_Y"), d("WIFI_ROW_H")
RX1 = GSET_W - 10 - 8              # the rows' right end, in the window
SX, SY = (GSET_W - SHEET_W) // 2, (GSET_H - SHEET_H) // 2

PASSWORD = b"recorded passphrase"
HERE, AWAY = "ThreadOS-Test", "Faraway Cafe"


def place(ssid, pmk, order):
    """kernel/wifinets.c's place: used, secure, two spare, the order
    (LE32), the name (33), the PMK (32), 23 spare - 96 bytes"""
    return struct.pack("<BBxxI33s32s23x", 1, 1, order, ssid.encode(), pmk)


def wifinets(nets):
    body = b"".join(place(s, k, i + 1) for i, (s, k) in enumerate(nets))
    return b"WIFINET1" + body + bytes(96 * (8 - len(nets)))


def open_settings(q):
    W, H = q.size()
    q.launch_dock("gsettings")
    end = time.time() + 15
    while time.time() < end:
        for slot in range(8):
            x, y = cascade(slot, GSET_W + 2, GSET_H + TITLE_H + 2, w=W, h=H)
            if q.window_title(x, y, GSET_W + 2) == "Settings":
                cx, cy = x + 1, y + CONTENT_DY
                q.click(cx + GSET_SIDE_W // 2,
                        cy + GSET_SIDE_Y0 + SEC_WIFI * GSET_SIDE_H +
                        GSET_SIDE_H // 2)
                q.mouse_goto(W - 20, H // 2)
                time.sleep(1.5)
                return cx, cy
        time.sleep(0.3)
    return None


def tag(q, o, i, sec):
    """What row i says between its name and its protection: Settings
    puts it 16 pixels left of the protection, which ends the row"""
    w = ui_text_width("Remembered", UD_PX, "sans")
    x = RX1 - ui_text_width(sec, UD_PX, "sans") - 16 - w
    base = ui_font_baseline_in(UD_PX, LY + i * RH, RH)
    return q.read_ui(o[0] + x, o[1] + base, w + 4, px=UD_PX, face="sans",
                     fg=DARK["app_dim"])


def name(q, o, i):
    base = ui_font_baseline_in(UD_PX, LY + i * RH, RH)
    return q.read_ui(o[0] + PANE_X + 28, o[1] + base, 150, px=UD_PX,
                     face="sans", fg=DARK["app_text"])


def wait_for(read, want, timeout=10):
    end = time.time() + timeout
    got = read()
    while got != want and time.time() < end:
        time.sleep(0.4)
        got = read()
    return got


def sheet_say(q, o):
    return q.read_ui(o[0] + SX + 20, o[1] + SY + SAY_Y, SHEET_W - 40, px=12,
                     face="sans", fg=DARK["app_dim"])


def main():
    work = tempfile.mkdtemp()
    slog = os.path.join(work, "serial.log")
    tree = os.path.join(work, "tree")
    os.makedirs(os.path.join(tree, "tmp"))
    os.makedirs(os.path.join(tree, "home/admin"))
    pmk_here = hashlib.pbkdf2_hmac("sha1", PASSWORD, HERE.encode(), 4096, 32)
    pmk_away = hashlib.pbkdf2_hmac("sha1", PASSWORD, AWAY.encode(), 4096, 32)
    kept = os.path.join(tree, ".wifinets")
    with open(kept, "wb") as f:
        f.write(wifinets([(HERE, pmk_here), (AWAY, pmk_away)]))
    os.chmod(kept, 0o600)
    img = os.path.join(work, "disk.img")
    subprocess.run(["truncate", "-s", "64M", img], check=True)
    subprocess.run(["mke2fs", "-q", "-F", "-t", "ext2", "-b", "4096",
                    "-L", "ThreadOS", "-d", tree, img], check=True)
    q = Qemu(KERNEL, INITRD, img, sata=True, ram_mib=1024, serial=slog)
    try:
        check("the desktop came up", q.wait_desktop())
        q.click_desktop()
        # the names follow the count, in the file's order: the last one's
        # line ends what the command prints
        out = q.command("wifi saved", "  " + AWAY, timeout=20, line=True)
        check("'wifi saved' reads the file this test wrote: both networks "
              "(%r)" % out.strip()[-160:],
              "2 network(s) saved" in out and ("  " + HERE) in out and
              ("  " + AWAY) in out)
        out = q.command("wifi test", "networks read", timeout=20, line=True)
        check("'wifi test' records its networks", "networks read: 3" in out)

        o = open_settings(q)
        check("Settings opens on Wi-Fi", o is not None)
        if o is None:
            return summary()
        W, H = q.size()
        got = wait_for(lambda: name(q, o, 0), HERE)
        check("the list: %s first (%r)" % (HERE, got), got == HERE)
        got = wait_for(lambda: tag(q, o, 0, "WPA2"), "Remembered")
        check("%s, joined before, is marked Remembered (%r)" % (HERE, got),
              got == "Remembered")
        got = tag(q, o, 1, "open")
        check("Guest, never joined, is not (%r)" % got, got == "")

        q.click(o[0] + PANE_X + 60, o[1] + LY + RH // 2)
        q.mouse_goto(W - 20, H // 2)
        got = wait_for(lambda: sheet_say(q, o),
                       "Remembered: Join needs no password.")
        check("its sheet says Join needs no password (%r)" % got,
              got == "Remembered: Join needs no password.")
        seen = len(q.serial())
        q.sendkey("ret")
        said = q.wait_after(seen, "[settings] wifi not joined:", 15,
                            line=True)
        check("Enter with no password typed asks the driver - which has no "
              "card - rather than refusing a short password (%r)"
              % said.strip()[-80:],
              "there is no Wi-Fi card in this machine" in said)

        seen = len(q.serial())
        by = SY + SHEET_H - 16 - BTN_H
        q.click(o[0] + SX + 20 + BTN_W // 2, o[1] + by + BTN_H // 2)
        q.mouse_goto(W - 20, H // 2)
        said = q.wait_after(seen, "[settings] wifi forgot", 10, line=True)
        check("Forget, at the sheet's left end, forgets it (%r)"
              % said.strip()[-60:], ("wifi forgot " + HERE) in said)
        got = wait_for(lambda: tag(q, o, 0, "WPA2"), "")
        check("the list no longer marks it (%r)" % got, got == "" and
              name(q, o, 0) == HERE)

        q.click_desktop()
        out = q.command("wifi saved", "  " + AWAY, timeout=20, line=True)
        check("'wifi saved' names only %s now (%r)" % (AWAY, out.strip()),
              "1 network(s) saved" in out and ("  " + HERE) not in out)
        out = q.command("wifi forget \"%s\"" % AWAY, "wifi: ", timeout=20,
                        line=True)
        check("'wifi forget \"%s\"' forgets it" % AWAY,
              ("wifi: forgot " + AWAY) in out)
        out = q.command("wifi saved", "wifi: ", timeout=20, line=True)
        check("and then none is saved", "wifi: no networks saved" in out)
    finally:
        q.close()

    got = subprocess.run(["debugfs", "-R", "cat /.wifinets", img],
                         capture_output=True).stdout
    used = [got[8 + 96 * i] for i in range(8)] if len(got) == 776 else None
    check("on the disk: the file kept its layout (%d bytes, %r) and no "
          "network is left in it" % (len(got), got[:8]),
          got[:8] == b"WIFINET1" and used == [0] * 8)
    check("...and nothing of either key or of the password",
          pmk_here not in got and pmk_away not in got and
          HERE.encode() not in got and PASSWORD not in got)
    subprocess.run(["rm", "-rf", work])
    return summary()


sys.exit(main())
