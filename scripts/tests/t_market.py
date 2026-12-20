#!/usr/bin/env python3
"""ThreadOS test: Market, the store of signed application packages.

Market (user64/gmarket.c, docs/weave/canvas/Market.dc.html and
MarketApp.dc.html) reads market.txt from beside the packages
(scripts/mkmarket.py makes it): what each app is, its package's size
and SHA-256, and an ECDSA P-256 signature over all of it by the key
that signs ThreadOS. Here a server on this machine plays the Market,
with a key of the test's own that the installed system is told to trust
through update.key, as t_update does. OpenSSL verifies the catalogues
the test makes, so that what Market believes and refuses is held
against an independent implementation of the signature.

One installed system - an EFI system partition and the TFS4 file system
on one disk - signs in, under Weave, and its shell drops to an ordinary
user, so that putting an app on the system has to be asked for:

  the catalogue OpenSSL accepts is read: the app of the week, the list
  "Made for ThreadOS" and the sections, read off the screen in their
  lettering; "See all" shows the seventh app
  Strand's page; Get asks for the administrator's password: a wrong one
  is refused, the right one installs it now, and Market adds its daily
  check to ~/.schedule; Open runs the program in the package
  a package that is not the bytes the catalogue names, one not signed,
  and one of another version than the catalogue's are each refused
  a newer catalogue: 'gmarket --check' (what the schedule runs) counts
  one update and says so in a notification; Market shows it under
  Updates, and Update writes it for the next start - the daily check
  is not added twice
  Linen and Polish: Market's own colours and words
  a catalogue changed on the way is refused, on the screen and by
  'gmarket --check'; so is one signed by another key

and then, off the disk image: the ESP holds Strand's newer package byte
for byte and none of the refused ones (mtools), and ~/.schedule is the
person's line with the check after it (debugfs).

Run on its own or through scripts/run_tests.py.
"""

import hashlib
import json
import os
import re
import subprocess
import sys
import tempfile
import time

sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
from ptest import *          # noqa: F401,F403,E402
from ptest import (check, summary, LOOK, SERVED, _kernel_define,  # noqa: E402
                   start_http_server, make_gpt_disk, fat_format, fat_mkdirs,
                   fat_put, fat_get, Ext2Image)

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
SRC = "user64/gmarket.c"
L = LOOK
N = theme("night")
LIN = theme("linen")
SW, SH = 1440, 900
ESP_MIB = 64
P3 = 2048 + ESP_MIB * 2048 + 409600      # the TFS4 partition, in sectors
FS_MIB = 96
HELLO = "[hello64] hello, I am a 64-bit ELF from the initrd"
OWN = "# the person's own tasks"            # ~/.schedule, no line end

APPS = [
    dict(id="strand", name="Strand", name_pl="Strand", version=12, label="1.2",
         section="developers", dye="6A4FD6", glyph="S",
         what="History as threads", what_pl="Historia jako nici",
         summary="Version control, with your history drawn as threads",
         by="ThreadOS", works="works with git repositories",
         about="Each branch is a thread and each commit a knot on it.",
         new=["Side threads for a branch you only want to look at"],
         uses={"files": "asks once per folder", "network": "to push and pull"},
         licence="MIT", built="7c1e04a", libraries="libgit2, zlib",
         source="https://example.org/strand"),
    dict(id="purl", name="Purl", version=3, label="0.3", section="work",
         dye="1E7F86", glyph="P", what="Talk to people",
         what_pl="Rozmowy z innymi",
         licence="MIT", by="ThreadOS"),
    dict(id="loomflight", name="Loomflight", version=5, label="1.0",
         section="games", dye="3A2A8F", glyph="L",
         what="Fly through the warp",
         summary="Fly a shuttle through the warp and gather knots.",
         licence="MIT", by="ThreadOS"),
    dict(id="ledger", name="Ledger", version=2, label="2.0", section="work",
         dye="1E8A4C", glyph="$", what="Where money went",
         licence="BSD-3-Clause", by="Ledger people"),
    dict(id="spindle", name="Spindle", version=7, label="0.7",
         section="pictures", dye="B86E00", glyph="S",
         what="Podcasts and radio", licence="Apache-2.0", by="Spindle"),
    dict(id="darkroom", name="Darkroom", version=4, label="4.0",
         section="pictures", dye="4A4740", glyph="D",
         what="Camera raw files", licence="LGPL-2.1", by="Darkroom"),
    dict(id="tabby", name="Tabby", version=1, label="1.0", section="other",
         dye="C9302C", what="A cat on your windows", licence="ISC",
         by="Cats"),
]


def d(name):
    return _kernel_define(SRC, name)


def bl(top, h, px):
    """ud_baseline(): where text centred in a band stands"""
    return top + (h + (px * 73 + 50) // 100) // 2


# --- the server's side ---------------------------------------------------

def make_key(work, name):
    k = os.path.join(work, name + ".pem")
    subprocess.run(["openssl", "ecparam", "-name", "prime256v1", "-genkey",
                    "-noout", "-out", k], check=True, capture_output=True)
    pem = os.path.join(work, name + ".pub.pem")
    subprocess.run(["openssl", "ec", "-in", k, "-pubout", "-out", pem],
                   check=True, capture_output=True)
    der = subprocess.run(["openssl", "ec", "-in", k, "-pubout", "-outform",
                          "DER"], check=True, capture_output=True).stdout
    return k, pem, der[-65:].hex()


def package(work, key, id, name, version, extra=""):
    """A package whose program is hello64, which says so on the port"""
    out = os.path.join(work, "%s-%d%s.tapp" % (id, version, extra))
    exe = "mk" + id[:10]
    args = [sys.executable, os.path.join(ROOT, "scripts", "mktapp.py"), out,
            "--id", id, "--name", name, "--version", str(version),
            "--arch", "x86_64", "--exec", exe]
    if key:
        args += ["--key", key]
    args.append("%s=%s" % (exe, os.path.join(os.path.dirname(KERNEL),
                                            "user64", "hello64.elf")))
    subprocess.run(args, check=True, capture_output=True)
    return out


def catalogue(work, key, apps, name):
    desc = {"featured": "loomflight", "apps": apps}
    src = os.path.join(work, name + ".json")
    with open(src, "w") as f:
        json.dump(desc, f)
    out = os.path.join(work, name + ".txt")
    subprocess.run([sys.executable, os.path.join(ROOT, "scripts",
                                                 "mkmarket.py"),
                    out, key, src], check=True, capture_output=True)
    return open(out, "rb").read()


def release_catalogue(work, key, pem):
    """The release's catalogue (scripts/market.json, made into
    market.txt by .github/workflows/release.yml) gives no version: each
    app takes its package's, which is the release's number"""
    bare = dict(APPS[2], package=package(work, key, "loomflight",
                                         "Loomflight", 5))
    del bare["version"]
    text = catalogue(work, key, [bare], "bare").decode()
    check("an app the description gives no version is named with its "
          "package's own (version 5)", "\nversion 5\n" in text)

    desc = json.load(open(os.path.join(ROOT, "scripts", "market.json")))
    for a in desc["apps"]:
        a["package"] = package(work, key, a["id"], a["name"], 97)
    text = catalogue(work, key, desc["apps"], "release")
    # Market keeps each field in a buffer of user/umarket.h's size (struct
    # mk_app), the string's end included: a longer one would be cut short
    header = open(os.path.join(ROOT, "user", "umarket.h")).read()
    struct = header[header.index("struct mk_app {"):]
    struct = struct[:struct.index("};")]
    sizes = {}
    for decl in re.findall(r"^\s*char ([^;]+);", struct, re.M):
        for name, size in re.findall(r"(\w+)(?:\[\w+\])?\[(\d+)\]", decl):
            sizes[name] = int(size)
    field = {"name.pl": "name_pl", "what.pl": "what_pl", "new": "news",
             "uses": "use_note"}
    over, seen = [], set()
    for line in text.decode().split("\n"):
        k, _, v = line.partition(" ")
        if k == "uses":
            v = v.partition(" ")[2]
        k = field.get(k, k)
        if k in sizes and k not in ("id", "file"):
            seen.add(k)
            if len(v.encode()) >= sizes[k]:
                over.append(k)
    check(f"the release's catalogue: Weft at the package's version 97, "
          f"signed, every field within Market's ({len(seen)} fields, "
          f"{over or 'none longer'})",
          b"\napp weft\n" in text and b"\nversion 97\n" in text and
          b"\nfile weft-97.tapp " in text and not over and
          {"name_pl", "what_pl", "about", "use_note"} <= seen and
          openssl_accepts(work, text, pem))


def der_sig(rs):
    def num(b):
        b = b.lstrip(b"\0") or b"\0"
        if b[0] & 0x80:
            b = b"\0" + b
        return b"\x02" + bytes([len(b)]) + b
    body = num(rs[:32]) + num(rs[32:])
    return b"\x30" + bytes([len(body)]) + body


def openssl_accepts(work, text, pem):
    """Whether OpenSSL takes the catalogue's signature for the key's:
    the SHA-256 of everything before the signature line"""
    at = text.rindex(b"signature ")
    body, sig = text[:at], bytes.fromhex(text[at + 10:].split()[0].decode())
    open(os.path.join(work, "body"), "wb").write(body)
    open(os.path.join(work, "sig"), "wb").write(der_sig(sig))
    r = subprocess.run(["openssl", "dgst", "-sha256", "-verify", pem,
                        "-signature", os.path.join(work, "sig"),
                        os.path.join(work, "body")], capture_output=True)
    return r.returncode == 0 and b"Verified OK" in r.stdout


def make_disk(work, pub, port):
    tree = os.path.join(work, "tree")
    home = os.path.join(tree, "home/admin")
    os.makedirs(home)
    os.makedirs(os.path.join(tree, "tmp"))
    open(os.path.join(tree, "update.key"), "w").write(pub + "\n")
    open(os.path.join(tree, "market.url"), "w").write(
        "http://10.0.2.2:%d/\n" % port)
    open(os.path.join(home, ".schedule"), "w").write(OWN)
    img = os.path.join(work, "disk.img")
    make_gpt_disk(img, 400, esp_mib=ESP_MIB,
                  third_type=b"THREADOS-TFS4\x00\x00\x01")
    subprocess.run(["mke2fs", "-q", "-F", "-t", "ext2", "-b", "4096",
                    "-L", "ThreadOS", "-E", "offset=%d" % (P3 * 512),
                    "-d", tree, img, "%dM" % FS_MIB], check=True)
    fat_format(img, 2048, ESP_MIB * 2048, fat32=True, label="ESP")
    fat_mkdirs(img, 2048, ["EFI", "EFI/ThreadOS"])
    fat_put(img, 2048, open(KERNEL, "rb").read(), "EFI/ThreadOS/threados64.bin")
    return img


# --- the machine ---------------------------------------------------------

class Market:
    def __init__(self, q):
        self.q = q
        self.ox = self.oy = 0
        self.cw, self.ch = d("W1"), d("H1")

    def wait(self, seen, text, timeout=30):
        # To the end of the line: what Market says after the words - a
        # size, a reason - is on it
        return self.q.wait_after(seen, text, timeout, line=True)

    def front(self, acc, timeout=30):
        """The window that has the focus: Weave's accent along its top"""
        q, R = self.q, L["WEAVE_WIN_R"]
        last = None
        end = time.time() + timeout
        while time.time() < end:
            q.mouse_goto(SW - 4, SH // 2)
            _, _, at = q.screen_raw()
            got = None
            for y in range(0, SH - 200):
                for x in range(0, SW - 100, 2):
                    if at(x, y) == acc and at(x + 99, y) == acc and \
                            at(x, y + 2) == acc and at(x, y + 3) != acc:
                        got = (x - R, y)
                        break
                if got:
                    break
            if got and got == last:
                self.ox, self.oy = got[0] + 1, got[1] + L["WEAVE_TITLE_H"] + 1
                return got
            last = got
            time.sleep(0.5)
        return None

    def start(self, acc, done="[market] updates"):
        """Market from the shell, which has the keys: what it said"""
        q = self.q
        q.click_desktop()
        seen = len(q.serial())
        q.type_line("runw gmarket")
        out = self.wait(seen, "[market] drawn", 60)
        m = re.search(r"\[market\] drawn (\d+) (\d+)", out)
        if m:
            self.cw, self.ch = int(m.group(1)), int(m.group(2))
        # To the end of the line: the counts, or why the catalogue was
        # refused, follow the words
        out = q.wait_after(seen, [done, "catalogue refused"], 60, line=True)
        self.front(acc)
        time.sleep(0.5)
        return out

    def close(self):
        """alt-f4 to Market's window, which a click gives the keys"""
        self.click(100, self.ch - 20)
        self.q.sendkey("alt-f4")
        time.sleep(1.5)

    def click(self, x, y):
        """A click, and the pointer then off the window, so that it
        stands over nothing read off the screen"""
        self.q.click(self.ox + x, self.oy + y)
        self.q.mouse_goto(SW - 4, SH // 2)
        time.sleep(0.4)

    def ground(self, scr):
        """Market's own ground and its side's, well inside the window's
        rounded corners, below everything drawn"""
        at = scr[2]
        return (at(self.ox + self.cw - 40, self.oy + self.ch - 40),
                at(self.ox + 40, self.oy + self.ch - 40))

    def read(self, x, baseline, px, bold=False, width=400, scr=None):
        return self.q.read_ui(self.ox + x, self.oy + baseline, width, px=px,
                              face="interb" if bold else "inter", screen=scr)

    def find(self, x0, x1, baseline, px, bold=False, scr=None):
        return self.q.find_ui(self.ox + x0, self.ox + x1, self.oy + baseline,
                              px=px, face="interb" if bold else "inter",
                              screen=scr)

    # where Market draws things (user64/gmarket.c)
    def nav_y(self, i):
        return d("SIDE_TOP") + d("FIND_H") + d("FIND_GAP") + \
            i * (d("NAV_H") + d("NAV_GAP")) + (d("UPDATES_GAP") if i >= 5 else 0)

    def nav_base(self, i):
        return bl(self.nav_y(i), d("NAV_H"), d("NAV_PX"))

    def card(self, j, hero=True):
        """Card j's corner and width in the grid under the heading"""
        mw = self.cw - d("SIDE_W") - 2 * d("MAIN_X")
        x0 = d("SIDE_W") + d("MAIN_X")
        y = d("MAIN_Y") + (d("HERO_H") + d("BLOCK_GAP") if hero else 0)
        y += d("H2_H") + d("H2_GAP")
        cardw = (mw - (d("GRID_COLS") - 1) * d("GRID_GAP")) // d("GRID_COLS")
        cols = d("GRID_COLS")
        return (x0 + (j % cols) * (cardw + d("GRID_GAP")),
                y + (j // cols) * (d("CARD_H") + d("GRID_GAP")), cardw)

    def card_text(self, j, hero=True, scr=None):
        cx, cy, cw = self.card(j, hero)
        tx = cx + d("CARD_PAD") + d("TILE") + 14
        top = cy + (d("CARD_H") - (18 + 2 + 15 + 6 + d("PILL_H"))) // 2
        name = self.read(tx, bl(top, 18, d("CARD_NAME_PX")),
                         d("CARD_NAME_PX"), True, 200, scr)
        what = self.read(tx, bl(top + 20, 15, d("CARD_WHAT_PX")),
                         d("CARD_WHAT_PX"), False, 260, scr)
        return name, what

    def card_button(self, j, hero=True):
        cx, cy, cw = self.card(j, hero)
        self.click(cx + cw - d("CARD_PAD") - 8, cy + d("CARD_H") // 2)

    def card_open(self, j, hero=True):
        cx, cy, _ = self.card(j, hero)
        self.click(cx + d("CARD_PAD") + d("TILE") // 2, cy + d("CARD_H") // 2)

    def heading(self, hero=True, scr=None):
        y = d("MAIN_Y") + (d("HERO_H") + d("BLOCK_GAP") if hero else 0)
        return self.read(d("SIDE_W") + d("MAIN_X"),
                         bl(y, d("H2_H"), d("H2_PX")), d("H2_PX"), True, 400,
                         scr)


def installed(m, seen, what, version):
    """Get or Update pressed: the password when asked for, and what
    Market and the kernel then said"""
    q, done = m.q, "[market] installed %s %d" % (what, version)
    out = q.wait_after(seen, [done, "needs the administrator"], 30,
                       line=True)
    if done not in out and "needs the administrator" in out:
        time.sleep(0.5)
        q.type_line("thread")
        out = m.wait(seen, done, 30)
    return out


def run(q, m, pkgs, cats, work, pems):
    check("the installed system reaches its desktop", q.wait_desktop())
    q.click_desktop()
    check("'layout weave'", "saved" in q.sudo("set layout weave", "saved"))
    m.wait(0, "the Weave style", 10)
    out = q.command("logout", "ordinary user again", timeout=20)
    check("and the shell behind it drops to an ordinary user",
          "ordinary user again" in out)
    m.wait(0, "[net] DHCP", 60)
    q.type_line("cd /home/admin")

    # --- the catalogue ------------------------------------------------
    out = m.start(N["accent"])
    check(f"Market's window ({m.cw}x{m.ch}, at {m.ox},{m.oy})",
          (m.cw, m.ch) == (d("W1"), d("H1")) and m.ox > 0)
    check("the catalogue OpenSSL accepts is read, signed by the key in "
          "update.key",
          re.search(r"\[market\] catalogue 7 apps from http://10\.0\.2\.2:"
                    r"\d+/market\.txt, signed \(by the key in update\.key\)",
                    out) is not None)
    check("nothing is installed and there is nothing to update",
          "[market] updates 0 installed 0" in out)

    scr = q.screen_raw()
    x0 = d("SIDE_W") + d("MAIN_X")
    hx, hy = x0 + d("HERO_PAD_X"), d("MAIN_Y") + d("HERO_PAD_Y")
    kicker = m.read(hx, bl(hy, 14, d("KICKER_PX")), d("KICKER_PX"), True,
                    300, scr)
    hero = m.read(hx, bl(hy + 22, 44, d("HERO_NAME_PX")), d("HERO_NAME_PX"),
                  True, 400, scr)
    check(f"the app of the week is the featured game ({kicker!r}, {hero!r})",
          kicker == "GAME OF THE WEEK" and hero == "Loomflight")
    head = m.heading(True, scr)
    cards = [m.card_text(j, True, scr) for j in range(d("DISCOVER_N"))]
    want = [(a["name"], a["what"]) for a in APPS[:d("DISCOVER_N")]]
    check(f"under it, {head!r}: the catalogue's first six apps, each with "
          f"its name and what it is ({cards})",
          head == "Made for ThreadOS" and cards == want)
    navs = [m.read(d("SIDE_PAD") + d("NAV_TEXT_X"), m.nav_base(i),
                   d("NAV_PX"), i == 0, 200, scr) for i in range(7)]
    check(f"the sections, Discover chosen ({navs})",
          navs == ["Discover", "Games", "Work", "Pictures and sound",
                   "For developers", "Updates", "Installed"])
    bg, side = m.ground(scr)
    check(f"in Night, Market's own ground and side ({bg}, {side})",
          bg == rgb(0x1A1C23) and side == rgb(0x16181E))

    # See all: the seventh
    mw = m.cw - d("SIDE_W") - 2 * d("MAIN_X")
    m.click(x0 + mw - 20, d("MAIN_Y") + d("HERO_H") + d("BLOCK_GAP") +
            d("H2_H") // 2)
    time.sleep(0.5)
    scr = q.screen_raw()
    seventh = m.card_text(6, False, scr)
    check(f"'See all' shows the seventh app as well ({seventh})",
          seventh == ("Tabby", "A cat on your windows"))
    m.click(d("SIDE_PAD") + 40, m.nav_y(0) + d("NAV_H") // 2)

    # --- Strand: its page, Get, the password, Open ----------------------
    seen = len(q.serial())
    m.card_open(0)
    out = m.wait(seen, "[market] page strand", 10)
    check("a click on Strand's card opens its page",
          "[market] page strand" in out)
    time.sleep(0.5)
    scr = q.screen_raw()
    tx = d("PAGE_X") + d("BIG_TILE") + 22
    head_y = d("PAGE_Y") + d("BACK_H") + 10
    ty = head_y + (d("BIG_TILE") - 93) // 2
    title = m.read(tx, bl(ty, 44, d("TITLE_PX")), d("TITLE_PX"), True, 300,
                   scr)
    summ = m.read(tx, bl(ty + 50, 20, d("SUMMARY_PX")), d("SUMMARY_PX"),
                  False, 500, scr)
    check(f"the page: its name and summary ({title!r}, {summ!r})",
          title == "Strand" and summ == APPS[0]["summary"])

    asw = d("ASIDE_W") if m.cw >= 1100 else 300
    lw = m.cw - 2 * d("PAGE_X") - d("ASIDE_GAP") - asw
    by = head_y + (d("BIG_TILE") - (d("GET_H") + 6 + 15)) // 2
    get = (d("PAGE_X") + lw - 12, by + d("GET_H") // 2)
    seen = len(q.serial())
    m.click(*get)
    out = m.wait(seen, "needs the administrator", 30)
    size = len(pkgs["strand12"])
    check(f"Get fetches the package, {size} bytes",
          "[market] got strand: %d bytes" % size in out)
    check("an ordinary user's Market asks for the administrator",
          "[market] strand needs the administrator" in out)
    time.sleep(0.5)
    px_, py_ = (m.cw - d("PASS_W")) // 2, (m.ch - d("PASS_H")) // 2
    asks = m.read(px_ + 22, py_ + 22 + 15, 15, True, 300)
    check(f"in a dialog over the window ({asks!r})",
          asks == "The administrator's password")
    q.type_line("wrong")
    out = m.wait(seen, "the password is wrong", 15)
    check("a wrong password is refused, and nothing is installed",
          "[market] the password is wrong" in out and
          "[market] installed" not in out)
    q.type_line("thread")
    out = m.wait(seen, "[market] each day", 30)
    check("the right one installs it, at once",
          "[market] installed strand 12: now" in out and
          "[ OK ] Package strand 12 installed: Strand" in out)
    check("and Market adds its daily check to the schedule",
          "[market] each day: daily 03:00 gmarket --check" in out)

    seen = len(q.serial())
    m.click(*get)
    out = m.wait(seen, HELLO, 20)
    check("Open runs the program the package brought",
          "[market] open strand as mkstrand" in out and HELLO in out)

    # --- packages that are not what the catalogue says ------------------
    m.click(d("PAGE_X") + 20, d("PAGE_Y") + d("BACK_H") // 2)
    for j, id, why in ((1, "purl", "not the bytes the catalogue names"),
                       (3, "ledger", "the package is not signed by the "
                                     "right key"),
                       (4, "spindle", "another app or version than the "
                                      "catalogue names")):
        seen = len(q.serial())
        m.card_button(j)
        out = m.wait(seen, "[market] refused %s" % id, 30)
        check(f"{id}: refused - {why}",
              "[market] refused %s: %s" % (id, why) in out and
              "[market] installed" not in out and
              "[ OK ] Package %s" % id not in out)
        time.sleep(0.5)
    scr = q.screen_raw()
    count = m.find(150, d("SIDE_W") - d("SIDE_PAD") - 4, m.nav_base(6),
                   d("COUNT_PX"), True, scr)
    check(f"Installed counts one ({count!r})", count == "1")

    # --- a newer Strand: the check, then Update -------------------------
    SERVED["/market.txt"] = cats["newer"]
    q.click_desktop()
    seen = len(q.serial())
    q.type_line("run gmarket --check")
    out = m.wait(seen, "[market] notified", 30)
    check("'gmarket --check' finds the one update and says so in a "
          "notification",
          "[market] check: 1 updates" in out and
          "[market] notified: 1 update: Strand" in out)

    m.close()
    out = m.start(N["accent"])
    check("restarted, Market sees Strand 13 for the 12 running",
          "[market] updates 1 installed 1" in out)
    scr = q.screen_raw()
    ups = m.find(150, d("SIDE_W") - d("SIDE_PAD") - 4, m.nav_base(5),
                 d("COUNT_PX"), True, scr)
    check(f"Updates counts one ({ups!r})", ups == "1")
    m.click(d("SIDE_PAD") + 40, m.nav_y(5) + d("NAV_H") // 2)
    time.sleep(0.5)
    scr = q.screen_raw()
    head = m.heading(False, scr)
    first = m.card_text(0, False, scr)
    check(f"Updates: Strand ({head!r}, {first})",
          head == "Updates" and first[0] == "Strand")
    seen = len(q.serial())
    m.card_button(0, False)
    out = installed(m, seen, "strand", 13)
    check("Update writes Strand 13 for the next start, since 12 is "
          "running", "[market] installed strand 13: from the next start"
          in out and "[ OK ] Package strand 13" not in out)
    time.sleep(0.5)
    y = d("MAIN_Y") + d("H2_H") + d("H2_GAP")
    none = m.read(d("SIDE_W") + d("MAIN_X"), y + d("NOTE_PX") + 4,
                  d("NOTE_PX"), False, 400)
    check(f"Updates is empty then ({none!r})",
          none == "Everything is up to date.")
    # Read once the empty list is drawn: Market adds the daily check,
    # when it does, before it draws again, and a read straight after
    # "installed" could come before the line
    check("and the daily check is not added again",
          "[market] each day" not in q.serial()[seen:])

    # --- Linen, in Polish ----------------------------------------------
    q.click_desktop()
    check("'theme light'", "saved" in q.sudo("set theme light", "saved"))
    check("'language pl'", "saved" in q.sudo("set language pl", "saved"))
    # a click on Discover: the window has the keys again, and draws
    # itself in the look and the language it now reads
    m.click(d("SIDE_PAD") + 40, m.nav_y(0) + d("NAV_H") // 2)
    time.sleep(0.8)
    scr = q.screen_raw()
    navs = [m.read(d("SIDE_PAD") + d("NAV_TEXT_X"), m.nav_base(i),
                   d("NAV_PX"), i == 0, 200, scr) for i in (0, 1, 2, 5, 6)]
    head = m.heading(True, scr)
    purl = m.card_text(1, True, scr)
    check(f"in Polish: the sections ({navs}), the list ({head!r}) and what "
          f"Purl is ({purl[1]!r})",
          navs == ["Odkrywaj", "Gry", "Praca", "Aktualizacje",
                   "Zainstalowane"] and head == "Stworzone dla ThreadOS" and
          purl[1] == "Rozmowy z innymi")
    bg, side = m.ground(scr)
    check(f"in Linen, Market's own ground and side ({bg}, {side})",
          bg == rgb(0xFAF8F4) and side == rgb(0xF6F3EC))

    # --- catalogues not to be believed ---------------------------------
    SERVED["/market.txt"] = cats["changed"]
    m.close()
    out = m.start(LIN["accent"])
    check("a catalogue changed on the way is refused",
          "[market] catalogue refused: not signed by the right key" in out and
          "[market] catalogue 7" not in out)
    head = m.find(d("SIDE_W") + d("MAIN_X"), m.cw - d("MAIN_X"),
                  m.ch // 2 - 60 + d("H2_PX"), d("H2_PX"), True)
    check(f"and says so ({head!r})",
          head == "Lista Marketu nie jest podpisana przez ThreadOS")
    SERVED["/market.txt"] = cats["other"]
    q.click_desktop()
    seen = len(q.serial())
    q.type_line("run gmarket --check")
    # To the program's end, which the shell reports: a "check:" line
    # would come before it, and a second's wait may not see it
    out = m.wait(seen, "[gmarket] done, exit code", 30)
    check("one signed by another key is refused by 'gmarket --check', "
          "which then says nothing of updates",
          "[market] catalogue refused: not signed by the right key" in out and
          "[market] check:" not in out)


def main():
    print("--- Market ---")
    work = tempfile.mkdtemp()
    stop = None
    try:
        key, pem, pub = make_key(work, "key")
        other, other_pem, _ = make_key(work, "other")
        pkgs, apps = {}, []
        for a in APPS:
            a = dict(a)
            if a["id"] == "ledger":           # not signed
                p = package(work, None, a["id"], a["name"], a["version"])
            elif a["id"] == "spindle":        # not the catalogue's version
                p = package(work, key, a["id"], a["name"], a["version"] - 1)
            else:
                p = package(work, key, a["id"], a["name"], a["version"])
            a["package"] = p
            apps.append(a)
            data = open(p, "rb").read()
            pkgs[a["id"] + str(a["version"])] = data
            if a["id"] == "purl":             # not the bytes it names
                data = data[:-1] + bytes([data[-1] ^ 1])
            SERVED["/" + os.path.basename(p)] = data
        newer = [dict(a) for a in apps]
        newer[0]["version"] = 13
        newer[0]["package"] = package(work, key, "strand", "Strand", 13)
        pkgs["strand13"] = open(newer[0]["package"], "rb").read()
        SERVED["/strand-13.tapp"] = pkgs["strand13"]
        cats = {"first": catalogue(work, key, apps, "first"),
                "newer": catalogue(work, key, newer, "newer"),
                "other": catalogue(work, other, newer, "other")}
        cats["changed"] = cats["newer"].replace(b"name Strand\n",
                                                b"name Strond\n", 1)
        check("OpenSSL accepts the catalogues signed by the test's key",
              openssl_accepts(work, cats["first"], pem) and
              openssl_accepts(work, cats["newer"], pem))
        check("and not the one changed after it was signed, nor the one "
              "another key signed",
              cats["changed"] != cats["newer"] and
              not openssl_accepts(work, cats["changed"], pem) and
              not openssl_accepts(work, cats["other"], pem) and
              openssl_accepts(work, cats["other"], other_pem))
        release_catalogue(work, key, pem)
        SERVED["/market.txt"] = cats["first"]
        port, stop = start_http_server()
        img = make_disk(work, pub, port)

        q = Qemu(KERNEL, INITRD, img, sata=True, ram_mib=1024,
                 edid=(SW, SH), append="installed",
                 serial=os.path.join(work, "s.log"))
        try:
            run(q, Market(q), pkgs, cats, work, pem)
        finally:
            q.close()

        # --- off the disk -----------------------------------------------
        apps_dir = "EFI/ThreadOS/apps/"
        got = fat_get(img, 2048, apps_dir + "strand.tapp")
        check(f"the ESP holds Strand 13 byte for byte "
              f"({len(got) if got else None} bytes, SHA-256 "
              f"{hashlib.sha256(got or b'').hexdigest()[:16]})",
              got == pkgs["strand13"])
        refused = [i for i in ("purl", "ledger", "spindle")
                   if fat_get(img, 2048, apps_dir + i + ".tapp")]
        check(f"and none of the refused packages ({refused})", not refused)
        e = Ext2Image(img, base=P3, sectors=FS_MIB * 2048)
        text = (e.read("/home/admin/.schedule") or b"").decode()
        check(f"~/.schedule: the person's own line, then the daily check, "
              f"once ({text!r})",
              text == OWN + "\ndaily 03:00 gmarket --check\n")
    finally:
        if callable(stop):
            stop()
        SERVED.clear()
        subprocess.run(["rm", "-rf", work])
    return summary()


if __name__ == "__main__":
    sys.exit(main())
