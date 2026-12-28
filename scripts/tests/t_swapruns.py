#!/usr/bin/env python3
"""ThreadOS smoke test: frames in a row, with swap, cost only their own.

What needs frames in a row - a window's buffer, glass, a device's
ring, a package kept in memory - is given them from the low gigabyte.
When no run was free, the kernel sent programs' pages to the swap file
in batches of 32 wherever the swapper's hand stood, n + 4 batches for a
run of n, and looked again after each. Those pages free frames all
over memory - on a machine with more than a gigabyte, above it as a
rule, where no run is ever made - so a run that could not be made
still wrote out thirty-odd times its own length of other programs'
memory: a maximised window's buffer could fill the swap file and get
nothing for it.

Now the kernel looks for the stretch it could make a run of first:
frames that are free or hold a program's page, none of them the
kernel's own. Where there is none, nothing goes out. Where there is,
only the pages in it go.

Two boots, each with a disk the kernel puts a swap file on, and the
shell's 'lowmem' (kernel64/shell64.c) to put memory in pieces:

- 1.5 GiB: a program's pages lie above the low gigabyte, and the shell
  holds every run of 256 frames below it. A run of 512 cannot be made
  - and the swap file must not have taken a page from the program
  while the shell held its runs and asked for one.
- 256 MiB: every frame is low. The shell holds every run of 256,
  gives eight back, and a program fills them (and the swap file with
  what does not fit). A run of 256 is then made out of one of them:
  found, and with no more of the program's pages written out than
  that run holds - and one batch for each of them that the program
  was just using and asked for back, as for any page it asks for with
  memory full.

Run on its own or through scripts/run_tests.py.
"""

import os
import re
import subprocess
import sys
import tempfile

sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
from ptest import *          # noqa: F401,F403
from ptest import check, summary, no64, TEXT_MODE

PROMPT = "thread64>"
RUN = 256                    # frames in each run the shell holds
BATCH = 32                   # pages task64_reclaim_page sends out at a time
HOT = 2                      # pages 'hog' uses all the time: code and stack


def swap(q):
    """(pages in the swap file, its size, pages ever evicted, pages ever
    fetched back), or None"""
    out = q.command("mem", "Shared memory:", timeout=20, line=True)
    m = re.search(r"Swap: (\d+)/(\d+) pages on disk \(evicted (\d+), "
                  r"fetched (\d+)\)", out)
    return tuple(int(g) for g in m.groups()) if m else None


def boot(work, name, mib):
    img = os.path.join(work, name + ".img")
    subprocess.run(["truncate", "-s", "64M", img], check=True)
    q = Qemu(KERNEL, INITRD, disk=img, append=TEXT_MODE, ram_mib=mib,
             serial=os.path.join(work, name + ".log"),
             qemu="qemu-system-x86_64")
    q.wait_serial(PROMPT, timeout=180)
    log = q.serial()
    check("%d MiB: the blank disk gets a swap file" % mib,
          "Page swapping:" in log)
    q.command("login admin", "password:", timeout=20)
    q.command("thread", "logged in as", timeout=30)
    return q


def hog(q, mib):
    out = q.command("runw hog %d" % mib, "[hog] ", timeout=240, line=True)
    check("a program touches %d MiB and keeps it (%s)"
          % (mib, out.strip().split("\n")[-1][:80]),
          "[hog] holding %d MiB" % mib in out)


def hold(q):
    out = q.command("lowmem hold %d" % RUN, "lowmem: holding", timeout=600,
                    line=True)
    m = re.search(r"holding (\d+) runs of %d pages, no more to be had" % RUN,
                  out)
    check("the shell holds every run of %d frames there is (%s)"
          % (RUN, m.group(0) if m else out[-200:]),
          m is not None and int(m.group(1)) >= 3)
    return m is not None


def above(work):
    """Programs' pages above the low gigabyte: no run to be made"""
    q = boot(work, "above", 1536)
    try:
        hog(q, 64)
        before = swap(q)
        if not hold(q):
            return
        out = q.command("lowmem try %d" % (2 * RUN), "lowmem: ", timeout=600,
                        line=True)
        check("a run of %d frames cannot be made while the shell holds "
              "every run of %d" % (2 * RUN, RUN),
              "no run of %d pages" % (2 * RUN) in out)
        after = swap(q)
        check("and nothing of the program's went to the swap file for it: "
              "%s before, %s after (in it, its size, evicted so far)"
              % (before, after),
              before is not None and after is not None and
              after[2] == before[2])
    finally:
        q.close()


def low(work):
    """Every frame low: a run made of one stretch of a program's pages"""
    q = boot(work, "low", 256)
    try:
        if not hold(q):
            return
        gave = 0
        for _ in range(8):
            out = q.command("lowmem give", "lowmem: ", timeout=20, line=True)
            gave += "gave back one run of %d pages, between two held" % RUN \
                in out
        check("and gives eight of them back, each between two it holds "
              "(%d)" % gave, gave == 8)
        hog(q, 12)
        before = swap(q)
        check("the program fills them, and the swap file with the rest "
              "(%s)" % (before,), before is not None and before[0] > 0)
        out = q.command("lowmem try %d" % RUN, "lowmem: ", timeout=600,
                        line=True)
        after = swap(q)
        took = None if not (before and after) else after[2] - before[2]
        said = next((l.strip() for l in out.splitlines() if "lowmem:" in l),
                    out[-80:])
        check("a run of %d frames is made out of the program's pages "
              "(%s)" % (RUN, said),
              "found a run of %d pages" % RUN in out)
        back = None if not (before and after) else after[3] - before[3]
        check("writing out no more of them than one run holds, and a batch "
              "for each it had in use: %s pages, %s asked for back "
              "(%s before, %s after)" % (took, back, before, after),
              took is not None and back <= HOT and
              0 < took <= RUN + BATCH * back)
        out = q.command("lowmem free", "lowmem: gave back", timeout=60,
                        line=True)
        listed = q.ps()
        killed = [l for l in q.serial().splitlines()
                  if "killed" in l and "hog" in l]
        check("and the program is still there, nothing killed%s"
              % (" ('%s')" % killed[0].strip() if killed else ""),
              "hog" in listed and not killed)
    finally:
        q.close()


def main():
    print()
    print("--- frames in a row, with swap, cost only their own ---")
    reason = no64()
    if reason:
        print("SKIPPED: " + reason)
        return summary()
    work = tempfile.mkdtemp()
    try:
        above(work)
        low(work)
    finally:
        subprocess.run(["rm", "-rf", work])
    return summary()


sys.exit(main())
