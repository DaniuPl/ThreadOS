#!/usr/bin/env python3
"""ThreadOS test: one new shared-memory key asked for by several callers
at once, while the memory is full and the disk is busy.

The first sys_shm of a key allocates its region, and with no frame free
that means evicting pages to the swap file - a write that sleeps when
another thread holds the disk's lock, with the big kernel lock let go.
kernel/shm.c picked a free slot of its table, allocated, and only then
marked the slot taken: a second caller with the same key came in during
the sleep, found no region, made one of its own in the same slot, and
the first, waking, wrote its region over that one. The callers went on
with different memory under one key, and the frames written over were
never given back. Threads of one process fared worse still: sys_shm
reserved the range in the mapping area only after the calls that can
sleep, so two threads got one base and the later mapping replaced the
earlier. Reserved first, the range is the program's from that moment:
a third machine has another thread write into it, through the kernel,
while sys_shm sleeps - for a new key's frames, or for the page table of
2 MiB nobody has touched - and the region must leave that page alone.
Mapped over it, the page's frame and what was written there were lost.
A fourth machine does the same to the mapping of a memfd (IPC_MAP),
which reserves its range first too and sleeps for the page table: it
wrote its page over the other thread's just the same.

user64/shmrace64.c fills the memory, keeps the disk's lock busy with
threads that write and sync files, and has three racers ask for each
round's new key at once; each writes its mark into the page and counts
the marks it sees. One region per key: every racer sees all three, and
so does the parent mapping the key afterwards. The racers are processes
on one machine and threads of one process on another, whose addresses
must differ too.

That the window was really run is told by the kernel: 'mem' counts the
callers that found their key made by someone else while their own
allocation slept. A fixed kernel passes either way; without one such
caller the test would say nothing, so one is required of the processes
and of the threads alike, with up to three more machines of a kind that
never had one (on a fixed kernel 7 of 9 machines with threads had one,
6 of 7 with processes). The third machine has to see a call that found
the other thread's page in its range first.

Run on its own or through scripts/run_tests.py.
"""

import os
import re
import shutil
import sys
import tempfile

sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
from ptest import *          # noqa: F401,F403
from ptest import check, summary, make_iso64, no64, _kernel_define

PROMPT = "thread64>"
RAM_MIB = 128                # as t_swaprace: small, so it fills up
RACERS = 3
MMAP_BASE = 0x0000008000000000          # kernel64/elf64.h
MMAP_MAX = MMAP_BASE + (64 << 30)
TOUCHES = _kernel_define("user64/shmrace64.c", "TOUCHES")


def mem(q):
    """Total frames, KiB free, pages evicted so far, and callers that
    found their key made while they slept - None for what 'mem' did not
    say"""
    out = q.command("mem", "Shared memory:", timeout=30, line=True)
    total = re.search(r"frames \d+/(\d+) used", out)
    free = re.search(r"\((\d+) KiB free\)", out)
    swap = re.search(r"Swap: \d+/\d+ pages on disk \(evicted (\d+), "
                     r"fetched \d+\)", out)
    shm = re.search(r"Shared memory: \d+ regions, (\d+) callers found "
                    r"theirs made while they slept", out)
    return tuple(int(m.group(1)) if m else None
                 for m in (total, free, swap, shm))


def machine(work, iso, n, tag):
    """One boot, one run of shmrace64 with racers of the kind 'tag'
    (processes, threads, or a toucher); how many callers found their key
    made meanwhile, or with the toucher how many calls found its page
    there first (None if that was not said)"""
    threads = tag != "processes"
    rounds = 4 if threads else 3
    disk = os.path.join(work, f"disk{n}.img")
    with open(disk, "wb") as fh:
        fh.truncate(64 * 1024 * 1024)
    q = Qemu(KERNEL, INITRD, cdrom=iso, serial=os.path.join(work, f"s{n}.log"),
             disk=disk, sata=True, ram_mib=RAM_MIB, cpus=4,
             qemu="qemu-system-x86_64")
    try:
        start = q.wait_serial_line("Page swapping:", timeout=90)
        check(f"{tag}: the swap file was created on the disk",
              re.search(r"Page swapping: \d+ KiB on the disk", start)
              is not None)
        q.wait_serial(PROMPT, timeout=30)
        total, free, evicted0, meanwhile0 = mem(q)
        # More than is free, so the kernel has to evict before the
        # program has filled its heap
        mib = (free or RAM_MIB * 1024) // 1024 + 8

        # 'run', not 'runw': on the boot core a busy thread is preempted
        # holding the disk's lock, and the region's allocation sleeps
        seen = len(q.serial())
        q.type_line(f"run shmrace64 {RACERS} 3 {rounds} {mib}"
                    + ("" if tag == "processes" else " " + tag))
        out = q.wait_after(seen, "[shmrace64] done, exit code", 600,
                           line=True).replace("\r", "")
        print(out)
        _, _, evicted1, meanwhile1 = mem(q)
    finally:
        q.close()

    if tag in ("touch", "mtouch"):
        check(f"{tag}: the toucher stood ready",
              "[shmrace64] toucher ready" in out)
    else:
        check(f"{tag}: {RACERS} racers stood ready",
              f"[shmrace64] racers ready: {RACERS} {tag}" in out)
    full = re.search(r"memory full at (\d+) frames", out)
    check(f"{tag}: the memory was full before the rounds "
          f"({full.group(1) if full else None} of {total} frames)",
          full is not None and total is not None
          and int(full.group(1)) == total)
    syncs = re.search(r"the busy threads synced (\d+) times", out)
    check(f"{tag}: the disk was kept busy meanwhile "
          f"({syncs.group(1) if syncs else None} syncs)",
          syncs is not None and int(syncs.group(1)) > 0)
    check(f"{tag}: pages went to the swap file meanwhile "
          f"(evicted {evicted0} -> {evicted1})",
          evicted0 is not None and evicted1 is not None
          and evicted1 > evicted0)
    check(f"{tag}: no racer waited in vain for the others",
          "TIMED OUT" not in out)

    if tag in ("touch", "mtouch"):
        rows = re.findall(r"\[shmrace64\] touch \d+ \(([^)]*)\): ([^\n]*)",
                          out)
        kind = "a memfd" if tag == "mtouch" else None
        check(f"{tag}: every call left the other thread's page and its "
              f"write alone ({rows})",
              len(rows) == TOUCHES and not any(
                  "WRONG" in r or "LOST" in r or "NO region" in r
                  or "NO mapping" in r for _, r in rows)
              and all((what == kind) == (kind is not None)
                      for what, _ in rows))
        check(f"{tag}: shmrace64 mapped over no page of the program's and "
              f"ended with 0",
              "[shmrace64] no page of the program's was mapped over" in out
              and "[shmrace64] done, exit code 0" in out)
        first = re.search(r"touch: (\d+) of %d calls found the other "
                          r"thread's page there first" % TOUCHES, out)
        return int(first.group(1)) if first else None

    for r in range(rounds):
        rows = re.findall(r"\[shmrace64\] round %d racer (\d+) (mapped|got "
                          r"NOTHING)[^,]*, saw (\d+) of (\d+) marks at (\d+)"
                          % r, out)
        check(f"{tag}: round {r}: every racer mapped the key and saw every "
              f"racer's mark in it ({rows})",
              len(rows) == RACERS and all(
                  row[1] == "mapped" and row[2] == str(RACERS)
                  and row[3] == str(RACERS) for row in rows))
        check(f"{tag}: round {r}: the key's region holds all the marks",
              f"[shmrace64] round {r}: the key's region now holds "
              f"{RACERS} of {RACERS} marks" in out)
        if threads:
            # One process: one region at three addresses of its own
            at = [int(row[4]) for row in rows]
            check(f"{tag}: round {r}: each thread got an address of its "
                  f"own in the mapping area ({at})",
                  len(at) == RACERS and len(set(at)) == RACERS
                  and all(MMAP_BASE <= a < MMAP_MAX for a in at))

    check(f"{tag}: shmrace64 found one region per key and ended with 0",
          "[shmrace64] every racer saw one region per key" in out
          and "[shmrace64] done, exit code 0" in out)
    if meanwhile0 is None or meanwhile1 is None:
        return None
    return meanwhile1 - meanwhile0


def main():
    print("--- one shared-memory key, several callers at once ---")

    reason = no64()
    if reason:
        print("SKIPPED: " + reason)
        return 0

    work = tempfile.mkdtemp()
    try:
        iso = os.path.join(work, "t.iso")
        check("the disc with the 64-bit kernel builds",
              make_iso64(os.path.join(work, "iso"), iso))
        if not os.path.exists(iso):
            return summary()

        # The window opens only when the allocation sleeps: up to three
        # more machines of a kind that did not hit it
        n = 1
        for tag in ("processes", "threads", "touch", "mtouch"):
            hits = []
            while len(hits) < 4 and sum(h or 0 for h in hits) == 0:
                hits.append(machine(work, iso, n, tag))
                n += 1
            if tag in ("touch", "mtouch"):
                what = ("a memfd's mapping" if tag == "mtouch"
                        else "a call")
                check(f"{tag}: {what} found the other thread's page in its "
                      f"range while it slept, and left it - the window was "
                      f"run (per machine: {hits})",
                      None not in hits and sum(hits) >= 1)
                continue
            check(f"{tag}: a caller found its key made by another while "
                  f"its own allocation slept - the race was run (per "
                  f"machine: {hits})",
                  None not in hits and sum(hits) >= 1)
    finally:
        shutil.rmtree(work, ignore_errors=True)
    return summary()


if __name__ == "__main__":
    sys.exit(main())
