#!/usr/bin/env python3
"""ThreadOS smoke test: swapping pages out to disk in the 64-bit kernel.

The program takes more memory than the machine has free. Along the way
the kernel has to throw some of its pages out to disk and fetch them
back when the program reaches for them - and the program must not notice
it other than as a moment's delay: every byte is to come back as it was.

We check both: the program confirms that all the pages came back whole,
and the kernel shows in 'mem' how many of them really went out to disk.
Without that second assertion the test would pass even if the memory
simply fitted and swapping never started once.

The store (kernel/swap.c) has an eviction policy: a walk of four levels
of page tables with the 'accessed' bit, and an entry for a page on disk
which the processor never looks at, because it has no present bit in
it.

And the edge of memory: a page whose 2 MiB has no page table yet,
touched with exactly one frame free, needs two. The fault served
without the big lock took the one, found none for the table and could
not evict, and the program faulted on the same page forever.

And a fork with memory full: every page of both sides shared after it,
marked to be copied on the next write - pages the eviction passed over,
so that with nothing else in memory the first frame either side needed
came from nowhere and the program was killed. The child, then the
parent alone, hold more frames than are free where nothing can evict
them; only the shared pages can make the room. And the parent first,
before the child has run: the space the fork made was named the
child's only when the child first ran, so the eviction found no second
owner for any shared page, and the frames the parent asked for right
after the fork were refused.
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
from ptest import check, summary, make_iso64, no64, _kernel_define

# The initrd lies in memory beside the kernel, and it grows: at 16 MiB
# GRUB could no longer load it at all, and the machine came up with no
# programs - and again at 32, once JavaScriptCore was in it, and at 64
# once the web engine's libraries were (54 MB). So the machine is
# bigger, and what the program asks for is reckoned from what 'mem'
# says is free once the system is up.
RAM_MIB = 128
COWFIRST_MIB = 4            # shared by the parent-first fork
# How far beyond the free memory the program reaches: every page of it
# has to go out to the swap file (8 MiB) and back, with room to spare
OVER_MIB = 5
# How far beyond the free memory the program that forks reaches: that
# much of it lies in the swap file at the fork, and the child, bringing
# those pages in, pushes about as many of its own out - twice it has to
# fit the swap file
FORK_OVER_MIB = 3
# How far beyond the free memory the program that looks for the last
# frame touches its pages in order: three evictions to learn where
# memory ends, then some 30 pages for each of the EDGES times it
# comes back to it
EDGE_OVER_MIB = 4
EDGES = _kernel_define("user64/swaptest64.c", "EDGES")
# What the program that forks with memory full holds beyond the free
# frames, in the child and then in the parent
HOARD_OVER = _kernel_define("user64/swaptest64.c", "HOARD_OVER")
# What of a program that gave its heap back may still lie in the swap
# file: its code, data and stack, which the sweep can take as well
SHRINK_LEFT = 16


def swap_stat(q):
    """(evicted, fetched, pages in the swap file) from 'mem'"""
    m = re.search(r"Swap: (\d+)/\d+ pages on disk "
                  r"\(evicted (\d+), fetched (\d+)\)",
                  q.command("mem", "thread64>", timeout=20))
    return (int(m.group(2)), int(m.group(3)), int(m.group(1))) if m else None


def main():
    print("--- swapping pages to the disk (the 64-bit kernel) ---")

    reason = no64()
    if reason:
        print("SKIPPED: " + reason)
        return 0

    d = tempfile.mkdtemp()
    iso = tempfile.mktemp(suffix=".iso")
    slog = tempfile.mktemp(suffix=".log")
    disk = tempfile.mktemp(suffix=".img")
    with open(disk, "wb") as fh:
        fh.truncate(64 * 1024 * 1024)
    try:
        check("the disc with the 64-bit kernel builds", make_iso64(d, iso))
        if not os.path.exists(iso):
            return summary()

        # A disk behind an AHCI controller: the pages go to it through DMA
        q = Qemu(KERNEL, INITRD, cdrom=iso, serial=slog, disk=disk,
                 sata=True, ram_mib=RAM_MIB, qemu="qemu-system-x86_64")
        try:
            start = q.wait_serial_line("Page swapping:", timeout=90)
            check("the swap file was created on the disk",
                  re.search(r"Page swapping: \d+ KiB on the disk \(swap\.sys\)",
                            start) is not None)

            q.wait_serial("thread64>", timeout=30)
            m = re.search(r"\((\d+) KiB free\)",
                          q.command("mem", "thread64>", timeout=20))
            free_kib = int(m.group(1)) if m else RAM_MIB * 1024
            request = -(-free_kib // 1024) + OVER_MIB
            q.type_line("run swaptest64 %d" % request)
            out = q.wait_serial_line("[swaptest64] all", timeout=240)
            check("the program got more memory than the machine has free "
                  "(%d MiB, %d KiB free)" % (request, free_kib),
                  m is not None
                  and "[swaptest64] writing %d MiB" % request in out)
            check("every page came back off the disk unchanged",
                  "pages came back whole" in out)

            # Without this the test would pass even if swapping never
            # started at all
            # Only what this 'mem' says: the one above is on the port too
            # Read to the prompt after its answer: the prompt that ends
            # the program's run can still come after 'mem' is typed
            stan = q.to_prompt("mem", "Memory:", timeout=20)
            m = re.search(r"Swap: \d+/\d+ pages on disk "
                          r"\(evicted (\d+), fetched (\d+)\)", stan)
            # At least the pages beyond the free memory went out - over
            # a thousand of them - and nearly every one came back in
            least = 1000
            check("the kernel really did evict pages to the disk (%s)"
                  % (m.group(1) if m else "-"),
                  m is not None and int(m.group(1)) > least)
            check("and fetched them back (%s)" % (m.group(2) if m else "-"),
                  m is not None and int(m.group(2)) > least)

            # After the program ends its space in the swap file returns to
            # the pool: cleaning the address space up frees the pages
            # that lay on the disk at the moment of death too
            used = re.search(r"Swap: (\d+)/", stan)
            check("once the program ends the swap file is empty",
                  used is not None and int(used.group(1)) == 0)

            # A second pass on the same machine: the space reclaimed really
            # can be used once more. At the end we wait for the SECOND
            # occurrence of the text, because the first hangs on the port
            # from the previous pass.
            q.type_line("run swaptest64 %d" % request)
            end = time.time() + 240
            second = ""
            while time.time() < end:
                second = q.serial()
                if second.count("pages came back whole") >= 2:
                    break
                time.sleep(1.0)
            check("a second attempt on the same machine passes too",
                  second.count("pages came back whole") == 2)

            # A fork with pages in the swap file. The copy of the page
            # tables shares every present page with the child; one that
            # lies on the disk has no frame to share, and when the copy
            # passed over it the child found a fresh page of zeros
            # there. Both read everything back, the child first.
            # mem's answer to the prompt after it: the prompt that ends
            # the second pass can still come after 'mem' is typed
            m = re.search(r"\((\d+) KiB free\)",
                          q.to_prompt("mem", "Memory:", timeout=20))
            free_kib = int(m.group(1)) if m else RAM_MIB * 1024
            evicted = swap_stat(q)
            request = free_kib // 1024 + FORK_OVER_MIB
            out = q.command("run swaptest64 %d fork" % request,
                            "[swaptest64] done", timeout=300)
            said = dict(re.findall(r"\[swaptest64 (child|parent)\] ([^\n]*)",
                                   out))
            check("the child of a program with pages in the swap file "
                  "reads back all of its parent's memory (%s)"
                  % said.get("child", "-"),
                  said.get("child", "").startswith("all"))
            check("and the parent all of its own after the child (%s)"
                  % said.get("parent", "-"),
                  said.get("parent", "").startswith("all"))
            after = swap_stat(q)
            check("the parent's pages lay in the swap file (%s evicted)"
                  % ((after[0] - evicted[0]) if after and evicted else "-"),
                  after is not None and evicted is not None and
                  after[0] - evicted[0] >= FORK_OVER_MIB * 256)
            check("and with both gone the swap file is empty again (%s)"
                  % (after[2] if after else "-"),
                  after is not None and after[2] == 0)

            # The last frame. A page whose 2 MiB has no table yet needs a
            # frame for the table as well, and the fault served without
            # the big lock, with one frame free, took it for the page,
            # found none for the table and called that another core's
            # win: the program touched the page again and again, and
            # the machine said nothing more. The program brings that
            # moment about EDGES times; a time counts when the kernel
            # had to evict to serve it, so the frame really was the last.
            m = re.search(r"\((\d+) KiB free\)",
                          q.command("mem", "thread64>", timeout=20))
            free_kib = int(m.group(1)) if m else RAM_MIB * 1024
            request = -(-free_kib // 1024) + EDGE_OVER_MIB
            out = q.command("run swaptest64 %d edge" % request,
                            "[swaptest64] done", timeout=300, line=True)
            m = re.search(r"edge: (\d+) of (\d+) new tables with one frame "
                          r"left, all \d+ pages came back whole", out)
            check("a page that needs a new table, touched with one frame "
                  "left, comes in every time (%s of %d)"
                  % (m.group(2) if m else "-", EDGES),
                  m is not None and int(m.group(2)) == EDGES)
            check("and it was the last frame (%s of %s needed an eviction)"
                  % ((m.group(1), m.group(2)) if m else ("-", "-")),
                  m is not None and int(m.group(1)) >= EDGES // 2)
            check("the program ended well",
                  "[swaptest64] done, exit code 0" in out)

            # A heap given back with pages of it in the swap file. Its
            # end moved down over them and only the pages in memory
            # went: the ones on the disk kept their slots until the
            # program ended, and the heap grown again read what had
            # been written there before. The program fills more than
            # memory holds, gives all of it back and waits while 'mem'
            # is read; then it grows the heap again and reads it.
            m = re.search(r"\((\d+) KiB free\)",
                          q.command("mem", "thread64>", timeout=20))
            free_kib = int(m.group(1)) if m else RAM_MIB * 1024
            request = -(-free_kib // 1024) + OVER_MIB
            before = swap_stat(q)
            start = len(q.serial())
            q.type_line("runw swaptest64 %d shrink /shrunk" % request)
            end = time.time() + 240
            # Until the line has ended: the size is at its end
            while (time.time() < end and
                   q.line_end(q.serial()[start:],
                              "[swaptest64] gave back") < 0):
                time.sleep(0.5)
            given = ("[swaptest64] gave back %d MiB" % request
                     in q.serial()[start:])
            left = swap_stat(q)
            check("a heap filled past memory is given back (%d MiB, %s "
                  "pages evicted on the way)"
                  % (request, (left[0] - before[0]) if left and before
                     else "-"),
                  given and left is not None and before is not None and
                  left[0] - before[0] >= OVER_MIB * 256)
            check("and its pages leave the swap file with it (%s left)"
                  % (left[2] if left else "-"),
                  given and left is not None and left[2] <= SHRINK_LEFT)
            start = len(q.serial())
            q.type_line("write /shrunk go")
            end = time.time() + 240
            while (time.time() < end and
                   "has ended (code" not in q.serial()[start:]):
                time.sleep(0.5)
            out = q.serial()[start:]
            m = re.search(r"\[swaptest64\] ((WRONG: )?grown again[^\n]*)", out)
            check("grown again, the heap reads as zeros (%s)"
                  % (m.group(1).strip() if m else "-"),
                  m is not None and "pages read as zeros" in m.group(1))

            # A fork with memory full: the program fills what is free,
            # and after the fork every page of it is shared with the
            # child, marked to be copied on the next write. The child
            # holds more frames than are free in a memfd, where nothing
            # can evict them, and reads all of its memory; then the
            # parent, alone now with pages still marked, does the same.
            # Only the shared pages can make that room.
            mem = q.command("mem", "thread64>", timeout=20)
            m = re.search(r"\((\d+) KiB free\)", mem)
            free_kib = int(m.group(1)) if m else RAM_MIB * 1024
            m = re.search(r"shared pages to disk (\d+)", mem)
            shared0 = int(m.group(1)) if m else None
            request = free_kib // 1024
            out = q.command("run swaptest64 %d cowfull" % request,
                            "[swaptest64] done", timeout=300, line=True)
            for who in ("child", "parent"):
                held = re.search(r"\[swaptest64 %s\] held (\d+) of the "
                                 r"(\d+) pages asked for" % who, out)
                check("after a fork with memory full the %s holds %d frames "
                      "more than were free (%s)"
                      % (who, HOARD_OVER,
                         held.group(0) if held else "-"),
                      held is not None and
                      held.group(1) == held.group(2) and
                      int(held.group(2)) >= HOARD_OVER)
                said = re.search(r"\[swaptest64 %s\] ([^\n]*pages[^\n]*"
                                 r"whole|WRONG[^\n]*)" % who, out)
                check("and reads all of its memory back (%s)"
                      % (said.group(1) if said else "-"),
                      said is not None and said.group(1).startswith("all"))
            check("the child ended well and so did the parent",
                  "[swaptest64] the child ended with code 0" in out and
                  "[swaptest64] done, exit code 0" in out)
            mem = q.command("mem", "thread64>", timeout=20)
            m = re.search(r"shared pages to disk (\d+)", mem)
            shared1 = int(m.group(1)) if m else None
            check("the room was made of shared pages (%s went to disk)"
                  % ((shared1 - shared0) if shared0 is not None and
                     shared1 is not None else "-"),
                  shared0 is not None and shared1 is not None and
                  shared1 - shared0 >= HOARD_OVER)
            after = swap_stat(q)
            check("and with both gone the swap file is empty again (%s)"
                  % (after[2] if after else "-"),
                  after is not None and after[2] == 0)

            # The same with the parent first: it holds the frames as
            # soon as the fork returns, before the child has run at all.
            # The child's space exists from the fork on; a kernel that
            # named it the child's only when the child first ran found
            # one owner of two for every shared page, evicted none, and
            # refused the parent its frames. Memory is filled with a
            # memfd and only a few MiB are shared: a fork of all of
            # memory outlasts a tick, and the tick taken on its way out
            # runs the child first.
            mem = q.command("mem", "thread64>", timeout=20)
            m = re.search(r"shared pages to disk (\d+)", mem)
            shared0 = int(m.group(1)) if m else None
            out = q.command("run swaptest64 %d cowfirst" % COWFIRST_MIB,
                            "[swaptest64] done", timeout=600, line=True)
            # A try counts only if the child had not run yet when the
            # parent's memory ran out: the child empties a mark as its
            # first act, and the parent reads it before each call up to
            # the first that has to evict
            tries = out.split("[swaptest64] forking with ")
            last = tries[-1] if len(tries) > 1 else ""
            held = re.search(r"\[swaptest64 parent\] held (\d+) of the "
                             r"(\d+) pages asked for", last)
            end = re.search(r"\[swaptest64\] (the parent came first[^\n]*|"
                            r"the parent did NOT[^\n]*|the child ran first "
                            r"in all[^\n]*|try \d+ could not be made[^\n]*)",
                            out)
            check("in one of the tries the parent came first (%s)"
                  % (end.group(1) if end else "-"),
                  "the child had not run yet when memory ran out" in last)
            check("right after that fork, with memory full, the parent "
                  "holds %d frames more than were free (%s)"
                  % (HOARD_OVER, held.group(0) if held else "-"),
                  end is not None and
                  end.group(1).startswith("the parent came first") and
                  held is not None and held.group(1) == held.group(2) and
                  int(held.group(2)) >= HOARD_OVER)
            for who in ("parent", "child"):
                said = re.findall(r"\[swaptest64 %s\] ([^\n]*pages[^\n]*"
                                  r"whole|WRONG[^\n]*)" % who, out)
                check("the %s reads all of its memory back in every try (%s)"
                      % (who, "; ".join(said) if said else "-"),
                      len(said) == len(tries) - 1 and len(said) > 0 and
                      all(x.startswith("all") for x in said))
            codes = re.findall(r"\[swaptest64\] the child ended with code "
                               r"(\d+)", out)
            check("every child ended well and so did the parent (%s)"
                  % ",".join(codes),
                  len(codes) == len(tries) - 1 and len(codes) > 0 and
                  all(c == "0" for c in codes) and
                  "[swaptest64] done, exit code 0" in out)
            mem = q.command("mem", "thread64>", timeout=20)
            m = re.search(r"shared pages to disk (\d+)", mem)
            shared1 = int(m.group(1)) if m else None
            check("the room was made of shared pages again (%s went to "
                  "disk)" % ((shared1 - shared0) if shared0 is not None and
                             shared1 is not None else "-"),
                  shared0 is not None and shared1 is not None and
                  shared1 - shared0 >= HOARD_OVER)
            after = swap_stat(q)
            check("and the swap file is empty once both are gone (%s)"
                  % (after[2] if after else "-"),
                  after is not None and after[2] == 0)
        finally:
            q.close()
    finally:
        shutil.rmtree(d, ignore_errors=True)
        for f in (iso, slog, disk):
            if os.path.exists(f):
                os.unlink(f)

    return summary()


if __name__ == "__main__":
    sys.exit(main())
