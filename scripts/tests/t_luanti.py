#!/usr/bin/env python3
"""ThreadOS test: Luanti, the voxel game, played on ThreadOS.

Luanti 5.18.1 (third_party/luanti, make luanti) is C++ over IrrlichtMt,
which draws with OpenGL - Mesa's llvmpipe, through OSMesa - into an SDL2
window, and SDL2 reaches the desktop through ThreadOS's video driver
(apps/sdl/SDL_threadosvideo.c). The game is Minetest Game 5.8.0. A game
played alone is a server and a client in the one program, which talk
over UDP to 127.0.0.1. Here it is started on a world of its own from the
desktop's terminal, as a person would, and:

- the world is made and the player joins it: the server hears the
  client on 127.0.0.1 and the client takes its answers, which come from
  there (it drops a datagram from any other address);
- a mod of the world's own runs in Luanti's Lua: it takes the clouds
  away and says when the land around the player has been made, so the
  picture comes to stand still (Minetest Game's weather is off) - with
  the land on it, some 1500 colours more than the empty grey world the
  game shows first;
- the picture on the screen is the one Luanti itself saves at F12: the
  screenshot, read off the disk afterwards, is found on QEMU's screen
  as it stood before the key or in a frame shown after it, up to the
  one with the game's message - new letters in its chat (it saves the
  frame it is about to show; on a busy machine a frame takes seconds
  and the player may still be settling), within a few levels of
  each colour (the sky fades a step at a time), and it is a world -
  hundreds of colours, sky above, ground below - not one colour;
  upside down or with red and blue swapped it is not found;
- a line typed into the chat (T, the words, Enter, at QEMU's speed, the
  first key with the chat just open) is what the server hears, to the
  letter: the keys reach the game as keys and as text;
- Alt+F4 closes the window, and the game ends with exit code 0, having
  saved the world - longer than the desktop waits for a program that
  does not answer: on the host, world.mt names the game, and Python's
  SQLite - another build of it than the one ThreadOS ran - reads the
  map's blocks and the player out of the databases Luanti wrote.

Run on its own or through scripts/run_tests.py.
"""

import os
import shutil
import sqlite3
import struct
import subprocess
import sys
import tempfile
import time
import zlib

sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
from ptest import *          # noqa: F401,F403
from ptest import check, summary, no64, Ext2Image, e2fsprogs_missing

BUILD = os.path.dirname(os.path.abspath(KERNEL64 or "build/x"))
SDK = os.path.join(BUILD, "luanti-sdk")
LUANTI = "/usr/bin/luanti"
SCREEN_W, SCREEN_H = 480, 320
CHAT = "hello from threados"
# Small and still: no day turning into night, no clouds drifting, the
# same world every time (the seed), a short view for llvmpipe under TCG
CONF = """video_driver = opengl3
screen_w = %d
screen_h = %d
autosave_screensize = false
viewing_range = 40
fps_max = 20
enable_minimap = false
enable_weather = false
enable_post_processing = false
time_speed = 0
fixed_map_seed = 13
mg_name = v7
screenshot_path = /w
screenshot_format = png
""" % (SCREEN_W, SCREEN_H)
RUN = ("run %s --config /w/luanti.conf --go --world /w/world "
       "--gameid minetest --name tester" % LUANTI)
# The clouds are the server's to set, not the client's (Minetest Game's
# weather sets them every 8 s, so it is off): a mod of the
# world's own takes them away, so that the picture stands still once
# the world around the player is drawn. It is Lua, run by the Lua that
# Luanti carries - its lines in the log say the mods were loaded, and
# when the land in sight of the player has been made: until then the
# player stands in grey nothing, which stands still too
STILL_MOD = {
    "mod.conf": "name = still\ndescription = No clouds, for t_luanti\n",
    "init.lua": """core.register_on_joinplayer(function(player)
	local name = player:get_player_name()
	player:set_clouds({density = 0})
	core.log("action", "still: no clouds for " .. name)
	local pos = vector.round(player:get_pos())
	local r = vector.new(48, 32, 48)
	core.emerge_area(vector.subtract(pos, r), vector.add(pos, r),
		function(_, _, left)
			if left == 0 then
				core.log("action", "still: the land around " .. name ..
					" is made")
			end
		end)
end)
""",
}


def read_png(data):
    """(width, height, rows of RGB bytes) of an 8-bit truecolour PNG,
    the kind Luanti writes; None for any other"""
    if data[:8] != b"\x89PNG\r\n\x1a\n":
        return None
    pos, idat, head = 8, b"", None
    while pos + 8 <= len(data):
        n, kind = struct.unpack(">I4s", data[pos:pos + 8])
        body = data[pos + 8:pos + 8 + n]
        if kind == b"IHDR":
            head = struct.unpack(">IIBBBBB", body)
        elif kind == b"IDAT":
            idat += body
        pos += 12 + n
    if head is None or head[2:5] != (8, 2, 0) or head[6] != 0:
        return None
    w, h = head[0], head[1]
    raw = zlib.decompress(idat)
    stride, rows, prev, i = w * 3, [], bytearray(w * 3), 0
    for _ in range(h):
        f, line = raw[i], bytearray(raw[i + 1:i + 1 + stride])
        i += 1 + stride
        for x in range(stride):
            a = line[x - 3] if x >= 3 else 0
            b = prev[x]
            c = prev[x - 3] if x >= 3 else 0
            if f == 1:
                line[x] = (line[x] + a) & 255
            elif f == 2:
                line[x] = (line[x] + b) & 255
            elif f == 3:
                line[x] = (line[x] + (a + b) // 2) & 255
            elif f == 4:
                p = a + b - c
                pa, pb, pc = abs(p - a), abs(p - b), abs(p - c)
                pred = a if pa <= pb and pa <= pc else (b if pb <= pc else c)
                line[x] = (line[x] + pred) & 255
        rows.append(bytes(line))
        prev = line
    return w, h, rows


def screen(q):
    """The whole screen: (width, height, its RGB bytes)"""
    w, h, _ = q.screen_raw()
    return w, h, bytes(q._last_pixels)


def differing(a, b):
    """How many pixels of two screens of one size differ"""
    if a[:2] != b[:2]:
        return -1
    pa, pb = a[2], b[2]
    return sum(1 for o in range(0, len(pa), 3) if pa[o:o + 3] != pb[o:o + 3])


def still(q, timeout, times=3):
    """A screen once 'times' taken a second apart are the same but for
    a few pixels (the desktop's clock may turn over between them)"""
    end = time.time() + timeout
    last, same = screen(q), 0
    while time.time() < end:
        time.sleep(1)
        now = screen(q)
        same = same + 1 if differing(last, now) <= 200 else 0
        if same >= times - 1:
            return now
        last = now
    return None


def new_colours(base, scr):
    """How many colours the pixels that changed since 'base' have now"""
    pa, pb = base[2], scr[2]
    return len({pb[o:o + 3] for o in range(0, len(pa), 3)
                if pa[o:o + 3] != pb[o:o + 3]})


# At the greeting the game shows an empty grey world; the chat, the
# hearts and the hotbar come over it with some 600 colours of their own,
# the land with about 3900
LAND_COLOURS = 1500


def land_still(q, empty, timeout):
    """A screen that stands still with the land drawn on it. On a busy
    machine the client stands still on the empty world, for longer than
    still() waits, while it makes the land's meshes"""
    end = time.time() + timeout
    while time.time() < end:
        seen = still(q, max(1, end - time.time()), times=5)
        if seen is not None and new_colours(empty, seen) >= LAND_COLOURS:
            return seen
    return None


def changed(q, since, timeout):
    """Polls until the screen is no longer 'since'; whether it changed"""
    end = time.time() + timeout
    while time.time() < end:
        if differing(since, screen(q)) > 200:
            return True
        time.sleep(1)
    return False


def game_at(q):
    """Where the game's picture starts on the screen: the window whose
    title says Luanti, among the places a new window opens"""
    sw, sh, _ = q.screen_raw()
    fw, fh = SCREEN_W + 2, SCREEN_H + TITLE_H + 2
    for k in range(2, 2 + 12):
        wx, wy = cascade(k, fw, fh, w=sw, h=sh)
        if q.window_title(wx, wy, fw).startswith("Luanti"):
            return wx + 1, wy + CONTENT_DY
    return None


def inside(scr, at, rows=None):
    """The game's picture out of a screen, as rows of RGB bytes - its
    top 'rows' only, if given"""
    sw, _, px = scr
    x0, y0 = at
    return [px[((y0 + r) * sw + x0) * 3:((y0 + r) * sw + x0 + SCREEN_W) * 3]
            for r in range(rows or SCREEN_H)]


def letters(rows):
    """Where the picture is white: its chat's letters (the sky and the
    land in this world are never that light)"""
    return {(r, o) for r, row in enumerate(rows)
            for o in range(0, len(row), 3)
            if row[o] >= 230 and row[o + 1] >= 230 and row[o + 2] >= 230}


# The chat's lines are at the top of the picture, over the sky
CHAT_ROWS = 120


def shown_after(q, before, at, timeout):
    """The screens shown after F12, each once, up to the one on which
    the game's message is - new letters in its chat; None if no message
    came. Luanti saves its screenshot just before it shows that frame,
    and on a busy machine a frame takes seconds and the player may
    still be settling: the frame saved is one of these, or the screen
    before the key"""
    end = time.time() + timeout
    said = letters(inside(before, at, CHAT_ROWS))
    shown, last = [], inside(before, at)
    while time.time() < end:
        now = screen(q)
        pic = inside(now, at)
        if pic != last:
            if len(shown) < 40:
                shown.append(now)
            last = pic
            # (a line of it is some 800 pixels of letters; the edges of
            # those already there come and go by a few dozen as the sky
            # behind them fades)
            if len(letters(pic[:CHAT_ROWS]) - said) > 200:
                return shown
        time.sleep(0.3)
    return None


# Luanti fades its sky towards the colour of the hour a step at a time:
# the screen a moment before F12 may be a step from the picture saved
TOLERANCE = 4


def _near(a, ao, b, bo):
    return (abs(a[ao] - b[bo]) <= TOLERANCE and
            abs(a[ao + 1] - b[bo + 1]) <= TOLERANCE and
            abs(a[ao + 2] - b[bo + 2]) <= TOLERANCE)


def closest(screens, png):
    """find_picture on each screen -> the best answer, with the index of
    its screen as a fourth member; None if none has it"""
    best = None
    for i, scr in enumerate(screens):
        at = find_picture(scr, png)
        if at is not None and (best is None or at[2] < best[2]):
            best = at[:3] + (i,)
    return best


def find_picture(scr, png):
    """Where the picture is on the screen -> (x, y, how many of its
    pixels are further than TOLERANCE from the screen's, counted up to
    a tenth of them), or None. The places tried are those where sixteen
    points of its middle row are on the screen; the first that is the
    picture but for a 200th of it, or else the closest, is the answer"""
    sw, sh, px = scr
    w, h, rows = png
    mid = h // 2
    probe = [c * 3 for c in range(0, w, w // 16)]
    cap = w * h // 10
    best = None
    for y in range(mid, sh - (h - mid) + 1):
        for x0 in range(sw - w + 1):
            o = (y * sw + x0) * 3
            if not all(_near(px, o + p, rows[mid], p) for p in probe):
                continue
            y0, bad = y - mid, 0
            for r in range(h):
                base = ((y0 + r) * sw + x0) * 3
                row = rows[r]
                if px[base:base + w * 3] == row:
                    continue
                bad += sum(1 for c in range(0, w * 3, 3)
                           if not _near(px, base + c, row, c))
                if bad > cap:
                    break
            if best is None or bad < best[2]:
                best = (x0, y0, bad)
            if bad <= w * h // 200:
                return best
    return best


def make_disk(work):
    tree = os.path.join(work, "tree")
    os.mkdir(tree)
    # cp -a keeps the symbolic link /usr/bin/minetest
    subprocess.run(["cp", "-a", os.path.join(SDK, "usr"), tree], check=True)
    for d in ("tmp", "w"):
        os.mkdir(os.path.join(tree, d))
        os.chmod(os.path.join(tree, d), 0o1777)
    with open(os.path.join(tree, "w", "luanti.conf"), "w") as f:
        f.write(CONF)
    mod = os.path.join(tree, "w", "world", "worldmods", "still")
    os.makedirs(mod)
    for name, text in STILL_MOD.items():
        with open(os.path.join(mod, name), "w") as f:
            f.write(text)
    subprocess.run(["chmod", "-R", "a+rwX", os.path.join(tree, "w", "world")],
                   check=True)
    du = subprocess.run(["du", "-sm", tree], check=True,
                        capture_output=True, text=True)
    size = int(du.stdout.split()[0])
    img = os.path.join(work, "disk.img")
    subprocess.run(["truncate", "-s", "%dM" % (size + 256), img], check=True)
    subprocess.run(["mke2fs", "-q", "-F", "-t", "ext2", "-b", "4096",
                    "-L", "ThreadOS", "-d", tree, img], check=True)
    shutil.rmtree(tree)
    return img


def query(db, sql):
    con = sqlite3.connect("file:%s?mode=ro" % db, uri=True)
    try:
        return con.execute(sql).fetchall()
    finally:
        con.close()


def main():
    print("--- Luanti on ThreadOS ---")
    reason = no64()
    if reason:
        print("SKIPPED: " + reason)
        return summary()
    if not os.path.exists(os.path.join(SDK, "done.stamp")):
        print("SKIPPED: no %s - make luanti" % SDK)
        return summary()
    missing = e2fsprogs_missing()
    if missing:
        print("SKIPPED: no %s (e2fsprogs)" % missing)
        return summary()

    work = tempfile.mkdtemp()
    try:
        img = make_disk(work)
        q = Qemu(KERNEL, INITRD, img, sata=True, cpu_model="max", cpus=4,
                 ram_mib=3072, serial=os.path.join(work, "s.log"))
        shot = None
        try:
            check("the desktop came up", q.wait_desktop())
            W, H = q.size()
            q.mouse_home()
            q.mouse_goto(W - 60, H // 2)
            q.click_desktop()
            q.shells_up()
            start = len(q.serial())
            q.type_line(RUN)
            out = q.wait_after(start, ["joins game",
                                       "[%s] done, exit code" % LUANTI],
                               timeout=900, line=True).replace("\r", "")
            joined = [l for l in out.split("\n") if "joins game" in l]
            check("the world is made and tester joins it, from 127.0.0.1 "
                  "(%s)" % (joined[0].split("]: ", 1)[-1] if joined
                            else out[-600:]),
                  len(joined) == 1 and "tester [127.0.0.1] joins game" in
                  joined[0])
            if not joined:
                return summary()

            out = q.wait_after(start, "still: no clouds for tester",
                               timeout=60, line=True)
            check("the world's own mod ran, in Luanti's Lua",
                  "still: no clouds for tester" in out)
            # The client's own line of the server's greeting: it is
            # written by the game's loop, so the loading screen is gone
            out = q.wait_after(start, "[Main]: CHAT: *** tester joined",
                               timeout=600, line=True)
            check("the game is on: the client shows the greeting in its chat",
                  "[Main]: CHAT: *** tester joined" in out)
            empty = screen(q)
            out = q.wait_after(start, "still: the land around tester is made",
                               timeout=900, line=True)
            check("the land in sight of the player is made (mapgen v7)",
                  "still: the land around tester is made" in out)

            # The world is drawn once the screen stands still with the
            # land on it - the map around the player has come and been
            # made into meshes; that picture is the one F12 saves
            seen = land_still(q, empty, 900)
            check("the game's picture stands still, the land drawn (no day "
                  "turning, no clouds; %s colours new since the greeting)"
                  % (new_colours(empty, seen) if seen else None),
                  seen is not None)
            if seen is None:
                return summary()
            at = game_at(q)
            check("the game's window is found by its title (its picture "
                  "at %s)" % (at,), at is not None)
            if at is None:
                return summary()
            q.sendkey("f12")
            # The game says it saved it in its chat, over the picture
            shown = shown_after(q, seen, at, 120)
            check("F12: the game says something over the picture - new "
                  "letters in its chat (%s screens after the key)"
                  % (len(shown) if shown else None), shown is not None)
            screens = [seen] + (shown or [])

            # T opens the chat; the words go in once it is open - it
            # slides down, and stands still again when it is there
            before = still(q, 120) or screen(q)
            q.sendkey("t")
            opened = changed(q, before, 120) and still(q, 120) is not None
            check("T opens the chat", opened)
            mark = len(q.serial())
            q.type_line(CHAT)
            said = q.wait_after(mark, "[Server]: CHAT: ", timeout=180,
                                line=True).replace("\r", "")
            chat = [l.split("CHAT: ", 1)[1] for l in said.split("\n")
                    if "[Server]: CHAT: " in l]
            check("what is typed into the chat is what the server hears: "
                  "%r (%s)" % ("<tester> " + CHAT, chat),
                  chat[:1] == ["<tester> " + CHAT])

            mark = len(q.serial())
            q.sendkey("alt-f4")
            end_out = q.wait_after(mark, "[%s] done, exit code" % LUANTI,
                                   timeout=300, line=True).replace("\r", "")
            check("Alt+F4 ends the game, which saves its world and goes "
                  "with exit code 0 (%s)" %
                  [l.strip() for l in end_out.split("\n")
                   if "done, exit code" in l],
                  "[%s] done, exit code 0 " % LUANTI in end_out)
            crashes = [l for l in q.serial()[start:].split("\n")
                       if "[crash]" in l or "killed" in l]
            check("nothing crashed on the way (%s)" % crashes, not crashes)
        finally:
            q.close()

        disk = Ext2Image(img)
        try:
            names = disk.names("/w") or []
            pngs = sorted(n for n in names if n.startswith("screenshot_")
                          and n.endswith(".png"))
            check("F12 saved one screenshot in /w (%s)" % pngs,
                  len(pngs) == 1)
            if pngs:
                shot = read_png(disk.read("/w/" + pngs[0]) or b"")
            conf = (disk.read("/w/world/world.mt") or b"").decode(
                "utf-8", "replace")
            for name in ("map.sqlite", "players.sqlite", "auth.sqlite"):
                data = disk.read("/w/world/" + name)
                if data is not None:
                    with open(os.path.join(work, name), "wb") as f:
                        f.write(data)
        finally:
            disk.close()

        check("it is %dx%d, as the window (%s)" %
              (SCREEN_W, SCREEN_H, shot[:2] if shot else None),
              shot is not None and shot[:2] == (SCREEN_W, SCREEN_H))
        if shot:
            colours = set()
            for row in shot[2]:
                for o in range(0, len(row), 3):
                    colours.add(row[o:o + 3])
            top = shot[2][4][SCREEN_W // 2 * 3:SCREEN_W // 2 * 3 + 3]
            low = shot[2][SCREEN_H - 40][SCREEN_W // 2 * 3:
                                         SCREEN_W // 2 * 3 + 3]
            check("and it is a world: %d colours, the sky (%s) not the "
                  "ground (%s)" % (len(colours), top.hex(), low.hex()),
                  len(colours) >= 200 and top != low and
                  top[2] > top[0])
            at = closest(screens, shot)
            check("the screen showed that picture: found at %s, %s of "
                  "its %d pixels different (on screen %s of %d, the "
                  "first the one before F12)" %
                  (at[:2] if at else None, at[2] if at else None,
                   SCREEN_W * SCREEN_H, at[3] if at else None,
                   len(screens)),
                  at is not None and at[2] <= SCREEN_W * SCREEN_H // 200)
            # The controls: the search is not so loose that what a
            # broken screenshot would be passes - the picture upside
            # down, as OpenGL's rows come, or with red and blue swapped
            if at:
                flipped = (shot[0], shot[1], shot[2][::-1])
                swapped = (shot[0], shot[1],
                           [bytes(r[o + 2 - 2 * (o % 3)]
                                  for o in range(len(r)))
                            for r in shot[2]])
                for name, bad_shot in (("upside down", flipped),
                                       ("with red and blue swapped",
                                        swapped)):
                    off = closest(screens, bad_shot)
                    check("... and not %s (%s)" %
                          (name, off if off else None),
                          off is None or
                          off[2] > SCREEN_W * SCREEN_H // 200)

        check("world.mt names the game: %r" % [l for l in conf.split("\n")
                                               if l.startswith("gameid")],
              "gameid = minetest" in conf.split("\n"))
        db = os.path.join(work, "map.sqlite")
        blocks = query(db, "SELECT COUNT(*) FROM blocks")[0][0] \
            if os.path.exists(db) else 0
        check("the map was saved: %d blocks in map.sqlite" % blocks,
              blocks >= 8)
        db = os.path.join(work, "players.sqlite")
        players = [r[0] for r in query(db, "SELECT name FROM player")] \
            if os.path.exists(db) else []
        check("and the player: %s in players.sqlite" % players,
              players == ["tester"])
        db = os.path.join(work, "auth.sqlite")
        auth = [r[0] for r in query(db, "SELECT name FROM auth")] \
            if os.path.exists(db) else []
        check("and the account: %s in auth.sqlite" % auth,
              auth == ["tester"])
    finally:
        shutil.rmtree(work, ignore_errors=True)
    return summary()


if __name__ == "__main__":
    sys.exit(main())
