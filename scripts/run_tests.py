#!/usr/bin/env python3
"""Runs the groups of the ThreadOS smoke test - in parallel by default.

Every group needs its own QEMU machine, and those spend most of their
time waiting anyway: for the boot, for an answer, for the screen to be
redrawn. Running them one after another took a good ten minutes, of
which the processor was busy for a fraction.

Every group's output we hold whole and print only once it has finished -
otherwise lines from several machines would mix into one unreadable
column.

  make test              all the groups
  make test T=k64core    selected groups
  make test J=1          one after another (for debugging)
"""

import os
import subprocess
import sys
import tempfile
import time

DIRECTORY = os.path.join(os.path.dirname(os.path.abspath(__file__)), "tests")

# The order matters only with J=1; in parallel the longest ones start
# first anyway, so that they are not left alone at the end
GROUPS = [
    "boot", "bootsplash", "bootstall", "shell", "process", "signals",
    "http", "mouse", "tfs", "foreigndisk", "k64core", "k64proc",
    "k64shell", "k64disk", "disksector", "usbmouse", "usbhid",
    "tls64", "net", "net64", "dhcplink", "dhcpunicast", "tcpwin", "netswitch", "e1000", "virtio", "nvme", "xhci", "ehci", "ttf", "shapes", "sem", "disk",
    "swap64", "shm64", "mmap", "mmapwrite", "mapfilerace", "dynlink", "args", "smp", "locks",
    "kthreads", "proccores", "lockless", "tlb", "faults", "config", "settings", "licences", "netbar", "winmgr", "manywin", "maxwin", "winroom", "clock", "gterm", "terminal", "gtermlive", "gtermsh", "alttab", "clip", "gtermsel", "winkeys", "snap", "desks", "gedit", "gcode", "gtasks", "sysbar", "files", "filetree", "delkey", "screenshot", "colours", "wheel", "scale", "look", "bar", "dock", "fullscreen", "winstyle", "udraw", "motion", "notify", "island", "usbmedia", "appear", "apps", "lock", "unlock", "session", "polish", "wall", "icons", "appicons", "users", "usersgui", "login", "multiuser", "gfx64", "desktop1",
    "desktop2", "desktop64", "gui64", "gterm64", "acpi64", "power", "ec", "backlight", "lid", "touchpad", "consoles64",
    "usbkbd64", "bootline", "arm64boot", "arm64image", "arm64bootimg", "arm64memmap", "arm64fbcon", "arm64timer", "arm64soc", "arm64core", "arm64threads", "arm64mobile", "arm64user", "arm64libc", "arm64net", "arm64win", "arm64rand", "arm64libs", "arm64gst", "arm64soup", "arm64apps", "arm64weft", "arm64media", "arm64nowplay", "arm64sound", "arm64tablet", "arm64gesture", "iso", "shipped", "uefi", "threadboot", "fat", "install", "ginstal", "wholedisk", "freshinstall", "swapinstall", "appsinst", "tapp", "disks", "stick", "sound", "aes", "wpa", "usbdisk", "sdcard", "media", "filesmedia", "exfat", "format", "ntfs", "bt", "bthid", "btui", "btkept", "bta2dp", "btnames", "paths", "tfs4read", "tfs4write", "tfs4perm", "tfs4sync", "tfs4crash", "tfs4cores", "tfs3migrate", "tfs3big", "handsoff", "instprogress", "tfs3disk", "highbar", "memruns", "swapruns", "protonui", "weave", "threads", "swatch", "intelusb", "iwlwifi", "wifiui", "wifisaved", "welcome", "devices", "gallery", "camera", "mic", "jsc", "bigmap", "bigram", "ipc", "glib", "gstreamer", "gl", "wininput", "glfw", "sdl", "luanti", "gamedeps", "lwjgl", "straddle", "cxxeh", "openal", "images", "xml", "fontconfig", "soup", "isa", "hostile", "netcheck", "fsbounds", "pcitree", "wpedeps", "bigprog", "webkit", "clang", "python", "java", "bigheap", "portablemc", "mcnatives", "pkg", "codepy", "codejava", "swatchbuild", "find", "notes", "mend", "skein", "filesweave", "settingsweave", "termweave", "monweave", "calweave", "galleryweave", "schedule", "market", "webmedia", "webmse", "weftstate", "screenoff", "pointer", "usbnet", "rtl8168",
    "libc", "pthread", "execthread", "forkrace", "swaprace", "shmrace", "sqlite", "socket", "random", "zlib", "mbedtls", "curl", "trust", "fonts", "browser", "web", "webform", "webtools", "webjs", "webui", "websvg", "webp", "webcompat", "webcss", "webfetch", "webfont", "isoinstall", "wc", "update"
]


def main():
    argv = sys.argv[1:]
    kernels = [a for a in argv if not a.startswith("-")]
    parallel = 4
    selected = GROUPS

    for a in argv:
        if a.startswith("-j"):
            parallel = max(1, int(a[2:] or 4))
        elif a.startswith("-t"):
            selected = [g for g in a[2:].split(",") if g]

    unknown = [g for g in selected if g not in GROUPS]
    if unknown:
        print(f"Unknown groups: {', '.join(unknown)}")
        print(f"Available: {', '.join(GROUPS)}")
        return 2

    start = time.time()
    waiting = list(selected)
    running = []          # (name, process, start time, output file)
    results = []          # (name, code, seconds, text)

    while waiting or running:
        while waiting and len(running) < parallel:
            g = waiting.pop(0)
            # Into a file, not a pipe: a pipe is read here only once the
            # group has ended, and a group printing more than the pipe
            # holds - a kernel gone wrong printing a line per frame -
            # waited on its write forever instead of failing
            out = tempfile.TemporaryFile()
            p = subprocess.Popen(
                [sys.executable, "-u", os.path.join(DIRECTORY, f"t_{g}.py")]
                + kernels,
                stdout=out, stderr=subprocess.STDOUT)
            running.append((g, p, time.time(), out))
            print(f">>> start: {g}", flush=True)

        for entry in list(running):
            g, p, t0, out = entry
            if p.poll() is None:
                continue
            running.remove(entry)
            out.seek(0)
            text = out.read().decode(errors="replace")
            out.close()
            results.append((g, p.returncode, time.time() - t0, text))
            print(f"\n=== {g} ({time.time() - t0:.0f} s) "
                  f"{'OK' if p.returncode == 0 else 'ERRORS'} ===")
            print(text.rstrip(), flush=True)
        if running:
            time.sleep(0.5)

    ok = sum(t.count("\nOK:   ") + t.startswith("OK:   ")
             for _, _, _, t in results)
    bad = sum(t.count("\nFAIL: ") + t.startswith("FAIL: ")
              for _, _, _, t in results)

    print("\n" + "=" * 60)
    for g, code, sec, _ in sorted(results, key=lambda w: -w[2]):
        print(f"  {g:12} {sec:5.0f} s   {'OK' if code == 0 else 'ERRORS'}")
    print(f"\nAssertions: {ok} passed, {bad} failed "
          f"({time.time() - start:.0f} s in all)")

    if bad or any(code for _, code, _, _ in results):
        print("FAILED")
        return 1
    print("ALL TESTS PASSED")
    return 0


if __name__ == "__main__":
    sys.exit(main())
