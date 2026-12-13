/* mapfilerace64 - memory handed out while a file is being mapped
 *
 * Mapping a file works out the disk block under each of its blocks
 * before it returns, and each of those questions goes to the file
 * system under its lock - a lock another thread's sync may be holding,
 * so the mapping thread sleeps there, and while it sleeps other threads
 * of the process run their own system calls. The kernel used to take
 * the mapping's address first and set it aside only at the end: an
 * anonymous mmap from another thread meanwhile got that same address,
 * and the file's range and the thread's pages were one range. And as
 * the file's end was then written over the counter, the next address
 * handed out could fall back inside what the other thread already had.
 *
 * Three threads. A syncer writes a block and syncs, over and over,
 * holding the file system's lock while the disk writes. A taker calls
 * sys_mmap for a page while the main thread is inside sys_mmap_file,
 * noting every address it gets and whether the mapping was still being
 * made when the call came back: the kernel writes the mapping's size
 * out last, before it lets the big lock go, so a call that came back
 * to a size still unwritten had its turn in the kernel while the
 * mapping thread slept. The main thread maps the file, three
 * times (a process has four file mappings). After each round: how many
 * of the taker's addresses lie inside the file's range (none may); how
 * many were handed out while the mapping was being made - past its
 * start, back before it returned - without which the round proves
 * nothing; whether the next address handed out lies past everything
 * given so far; and whether the mapping shows the file.
 *
 * Usage: runw mapfilerace64 <file>   (a file of mkmap64's pattern)
 */

#include "usys64.h"

#define PAGE 4096ull
#define ROUNDS 3
#define MOST 65536

static const char *name;
static volatile uint32_t phase, seen, ended, quit, syncer_up, taker_up;
static volatile uint64_t syncs;
static volatile uint64_t msize;       /* sys_mmap_file's, written last */
static uint64_t got[MOST];
static volatile uint32_t ngot;

static void say(const char *a, uint64_t v)
{
    char tmp[24];
    print(a);
    utoa(v, tmp);
    print(tmp);
}

static unsigned char rbuf[4096];

/* Holds the file system's lock while the disk writes, again and again:
   a sync keeps it to the end of the writes it sends, and the mapping's
   questions wait behind it, asleep - a read from memory would let them
   by with a spin */
static void syncer(void *arg)
{
    (void)arg;
    int64_t fd = sys_open("mfrsync.tmp", 1);
    syncer_up = 1;
    if (fd < 0)
        sys_exit(0);
    while (!quit) {
        rbuf[0] = (unsigned char)syncs;
        if (sys_write((int)fd, rbuf, sizeof rbuf) != (int64_t)sizeof rbuf)
            break;
        sys_sync();
        syncs++;
        /* a few blocks over and over, not a file that grows */
        if ((syncs & 15) == 0) {
            sys_close((int)fd);
            fd = sys_open("mfrsync.tmp", 1);
            if (fd < 0)
                break;
        }
    }
    sys_exit(0);
}

/* A page at a time while the main thread is inside sys_mmap_file;
   each address noted, none touched */
static void taker(void *arg)
{
    (void)arg;
    taker_up = 1;
    for (;;) {
        while (!phase && !quit)
            __asm__ volatile("pause");
        if (quit)
            break;
        uint32_t r = phase;
        seen = r;                    /* the main thread goes once it knows */
        while (phase == r && ngot < MOST) {
            uint64_t p = (uint64_t)(uintptr_t)sys_mmap(PAGE);
            /* bit 0, free in a page's address: the mapping had not
               been made yet */
            if (p)
                got[ngot++] = p | (msize == 0);
        }
        while (phase == r)
            __asm__ volatile("pause");
        ended = r;
    }
    sys_exit(0);
}

void _start(int argc, char **argv)
{
    name = argc > 1 ? argv[1] : "big.txt";
    if (sys_thread(syncer, 0) < 0 || sys_thread(taker, 0) < 0) {
        print("[mapfilerace64] no thread\n");
        sys_exit(1);
    }
    while (!syncer_up || !taker_up)
        sys_sleep(1);
    for (int t = 0; syncs < 4; t++) {
        if (t == 1000) {
            print("[mapfilerace64] the syncer writes nothing\n");
            quit = 1;
            sys_exit(1);
        }
        sys_sleep(1);
    }

    uint64_t inside = 0, during = 0, unlike = 0, maps = 0, size = 0;
    int fell_back = 0;
    uint64_t top = 0;                /* the end of all handed out so far */
    for (uint32_t r = 1; r <= ROUNDS; r++) {
        ngot = 0;
        msize = 0;
        uint64_t t0 = sys_ticks();
        phase = r;
        while (seen != r)
            __asm__ volatile("pause");
        const unsigned char *m = sys_mmap_file(name, (uint64_t *)&msize);
        size = msize;
        phase = 0;
        uint64_t took = sys_ticks() - t0;
        while (ended != r)
            sys_sleep(0);
        say("[mapfilerace64] round ", r);
        say(": mapped in ", took);
        say(" ticks, the taker got ", ngot);
        print("\n");
        if (!m || !size)
            break;
        maps++;
        uint64_t base = (uint64_t)(uintptr_t)m;
        uint64_t end = base + (size + PAGE - 1) / PAGE * PAGE;
        if (end > top)
            top = end;
        for (uint32_t i = 0; i < ngot; i++) {
            uint64_t p = got[i] & ~1ull;
            if (p >= base && p < end)
                inside++;
            if (p >= base && (got[i] & 1))
                during++;
            if (p + PAGE > top)
                top = p + PAGE;
        }
        /* Handed out now, after both: it may not land in either */
        uint64_t next = (uint64_t)(uintptr_t)sys_mmap(PAGE);
        if (next < top)
            fell_back++;
        if (next + PAGE > top)
            top = next + PAGE;
        /* The file's pattern, on every page: (i * 7 + 13) & 0xFF */
        for (uint64_t off = 0; off < size; off += PAGE) {
            uint64_t last = off + PAGE <= size ? off + PAGE : size;
            for (uint64_t i = off; i < last; i += 509)
                if (m[i] != (unsigned char)(i * 7 + 13)) {
                    unlike++;
                    break;
                }
        }
    }
    /* Said while the other two still run: the kernel announces a
       thread that ends, and that line would land inside this one */
    say("[mapfilerace64] mapped ", maps);
    say(" times, ", size);
    say(" B; while it mapped, the taker got ", during);
    say(" pages; inside the file's range ", inside);
    say("; the next address fell back ", (uint64_t)fell_back);
    say(" times; pages unlike the file ", unlike);
    say(" (syncs beside it ", syncs);
    print(")\n");
    quit = 1;
    sys_exit(inside || fell_back || unlike ? 2 : 0);
}
