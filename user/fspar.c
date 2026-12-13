/* fspar - the file system on two cores at once
 *
 * Four modes, each for a part of what t_tfs4cores checks.
 *
 *   fspar race
 *       Two processes - run with 'runw', so they may land on two
 *       cores - write a file of their own each (/race/a.dat and
 *       /race/b.dat, 2 MiB in 4 KiB writes), and between the writes
 *       make, rename and remove small files in the one directory they
 *       share. Each reads its file back afterwards, and the host reads
 *       both off the disk image. With the file system's own lock and
 *       no big kernel lock around its work, this is the case where a
 *       missing lock shows: two writes allocating at once.
 *
 *   fspar stall <MiB>
 *       The parent writes <MiB> MiB and then syncs it, which takes the
 *       disk a while. Meanwhile children measure how long their own
 *       system calls wait: two ask the kernel something that has
 *       nothing to do with files (sysinfo) - they wait only if the sync
 *       holds the whole kernel; one opens and reads a small file
 *       already in memory - it waits only if the sync holds the file
 *       system for its whole length rather than a batch at a time.
 *       The longest waits, and how long the sync took, are printed in
 *       microseconds, measured with the processor's time stamp counter.
 *
 *   fspar idle
 *       Three children ask the kernel something (sysinfo) over and
 *       over for a second, on any core but the boot core - one that
 *       finds itself there sleeps past the end - while the parent
 *       sleeps. The boot core then has nothing to run, and its idle
 *       task must not keep the big kernel lock while it waits: every
 *       call elsewhere would wait for its next tick. How many calls the
 *       children made, and on which cores, is printed.
 *
 *   fspar stick
 *       Run on a machine with one core and a stick in the USB socket
 *       that holds /BIG.DAT. A child reads the file off the stick
 *       (SYS64_VOLUME) a chunk at a time, four times over, while the
 *       parent writes a file of 1 MiB on the system disk and syncs it,
 *       round after round. A stick's answer is waited for with the
 *       core given to others (kernel/xhci.c), so the parent's sync
 *       wants the disk layer while the child's read is in the middle
 *       of it. What each one read and wrote, and whether it was right,
 *       is printed.
 *
 * Every line starts with "[fspar]"; the last one of a mode says "done".
 */

#include "uapi.h"

/* uapi.h reads open flags, not usys64.h's create argument: a file
   this program writes is made new each time */
#define O_NEW (O_READ | O_WRITE | O_CREATE | O_TRUNC)

#define CHUNK     4096
#define CHUNKS    512                  /* 2 MiB a file */
#define NAMES     64                   /* small files made by each */
#define SHM_KEY   0x6673               /* "fs" */

static uint8_t buf[CHUNK], back[CHUNK];

static inline uint64_t tsc(void)
{
    uint32_t lo, hi;
    __asm__ volatile("rdtsc" : "=a"(lo), "=d"(hi));
    return ((uint64_t)hi << 32) | lo;
}

/* A line goes out in one write. The race's two processes report at
   once, and lines written a piece at a time came out woven into each
   other, past what the host could read. */
static char line[256];
static uint32_t line_len;

static void put(const char *s)
{
    while (*s) {
        if (line_len < sizeof(line) - 1)
            line[line_len++] = *s;
        if (*s++ == '\n') {
            line[line_len] = '\0';
            print(line);
            line_len = 0;
        }
    }
}

static void say(const char *a, const char *b)
{
    put("[fspar] ");
    put(a);
    if (b)
        put(b);
}

static void num(uint64_t v)
{
    char d[24], out[24];
    int m = 0, k = 0;
    do {
        d[m++] = (char)('0' + v % 10);
        v /= 10;
    } while (v);
    while (m)
        out[k++] = d[--m];
    out[k] = '\0';
    put(out);
}

static int same(const char *a, const char *b)
{
    while (*a && *a == *b) {
        a++;
        b++;
    }
    return *a == *b;
}

static uint32_t to_num(const char *s)
{
    uint32_t v = 0;
    while (*s >= '0' && *s <= '9')
        v = v * 10 + (uint32_t)(*s++ - '0');
    return v;
}

/* The byte a chunk holds at i - the host computes the same */
static uint8_t pattern(char tag, uint32_t chunk, uint32_t i)
{
    return (uint8_t)(i * 7u + chunk * 13u + (uint32_t)tag);
}

/* "/race/<tag>-<k>" or with an 'r' before the number once renamed */
static void small_name(char *out, char tag, uint32_t k, int renamed)
{
    const char *p = "/race/";
    int n = 0;
    while (*p)
        out[n++] = *p++;
    out[n++] = tag;
    out[n++] = '-';
    if (renamed)
        out[n++] = 'r';
    char d[12];
    int m = 0;
    do {
        d[m++] = (char)('0' + k % 10);
        k /= 10;
    } while (k);
    while (m)
        out[n++] = d[--m];
    out[n] = '\0';
}

/* --- race ------------------------------------------------------------ */

static int race_names(char tag, uint32_t k)
{
    char name[32], other[32];
    small_name(name, tag, k, 0);
    int fd = (int)sys_open(name, O_NEW);
    if (fd < 0)
        return -1;
    int ok = sys_write(fd, name, 16) == 16;
    sys_close(fd);
    if (!ok)
        return -1;
    /* every fourth renamed, every third the one before it removed: the
       host knows which names are to be left */
    if (k % 4 == 3) {
        small_name(other, tag, k, 1);
        if (sys_rename(name, other) < 0)
            return -1;
    }
    if (k % 3 == 2) {
        small_name(other, tag, k - 1, (k - 1) % 4 == 3);
        if (sys_unlink(other) < 0)
            return -1;
    }
    return 0;
}

static int race(void)
{
    sys_mkdir("/race");
    int64_t pid = sys_fork();
    if (pid < 0) {
        say("FAIL: no fork\n", 0);
        return 1;
    }
    char tag = pid == 0 ? 'b' : 'a';
    char path[16] = "/race/x.dat";
    path[6] = tag;
    uint32_t cores = 0, bad = CHUNKS, names_bad = 0;

    int fd = (int)sys_open(path, O_NEW);
    if (fd < 0) {
        say("FAIL: cannot make ", path);
        put("\n");
        return 1;
    }
    for (uint32_t c = 0; c < CHUNKS; c++) {
        for (uint32_t i = 0; i < CHUNK; i++)
            buf[i] = pattern(tag, c, i);
        if (sys_write(fd, buf, CHUNK) != CHUNK) {
            say("FAIL: a write did not go through: ", path);
            put("\n");
            return 1;
        }
        cores |= 1u << (uint32_t)sys_core();
        if (c % (CHUNKS / NAMES) == 0 &&
            race_names(tag, c / (CHUNKS / NAMES)) < 0)
            names_bad++;
    }
    sys_close(fd);

    fd = (int)sys_open(path, O_READ);
    for (uint32_t c = 0; fd >= 0 && c < CHUNKS && bad == CHUNKS; c++) {
        if (sys_read(fd, back, CHUNK) != CHUNK) {
            bad = c;
            break;
        }
        for (uint32_t i = 0; i < CHUNK; i++)
            if (back[i] != pattern(tag, c, i)) {
                bad = c;
                break;
            }
    }
    if (fd >= 0)
        sys_close(fd);

    char who[2] = { tag, 0 };
    say(who, ": ");
    put(bad == CHUNKS ? "read back whole" : "read back WRONG at chunk ");
    if (bad != CHUNKS)
        num(bad);
    put(", names ");
    put(names_bad ? "FAILED" : "all made");
    put(", cores ");
    num(cores);
    put("\n");
    if (pid == 0)
        sys_exit(bad == CHUNKS && !names_bad ? 0 : 1);

    int code = 0;
    sys_wait(&code);
    sys_sync();
    say("race done", code == 0 && bad == CHUNKS && !names_bad
                         ? ", both whole\n" : ", NOT whole\n");
    return 0;
}

/* Time stamp counts in a millisecond: counted over 20 ticks of 10 ms */
static uint64_t counts_per_ms(void)
{
    uint32_t t = sys_getticks();
    while (sys_getticks() == t)
        ;
    uint64_t c0 = tsc();
    t = sys_getticks();
    while (sys_getticks() < t + 20)
        ;
    uint64_t per_ms = (tsc() - c0) / 200;
    return per_ms ? per_ms : 1;
}

/* --- stall ----------------------------------------------------------- */

/* What they share: whether the parent is done, and what the children
   measured - the probers' longest wait, their calls and their cores
   taken together */
struct board {
    volatile uint32_t ready, stop, syncing, go;
    volatile uint64_t kernel_max, file_max;
    volatile uint32_t kernel_calls, file_calls;
    volatile uint32_t kernel_cores, file_cores;
};

#define STALL_PROBERS 2     /* with the reader and the parent, one for
                               each of t_tfs4cores's four cores */

static void prober(struct board *b)
{
    struct sysinfo64 si;
    uint64_t worst = 0;
    uint32_t n = 0, cores = 0;
    __atomic_fetch_add(&b->ready, 1, __ATOMIC_SEQ_CST);
    while (!b->stop) {
        uint64_t t0 = tsc();
        sys_sysinfo(&si);
        uint64_t d = tsc() - t0;
        if (d > worst)
            worst = d;
        n++;
        /* the cores it ran on while the sync did: programs move between
           cores, so where it ran before tells nothing */
        if (b->syncing)
            cores |= 1u << (uint32_t)sys_core();
    }
    uint64_t seen = b->kernel_max;
    while (worst > seen &&
           !__atomic_compare_exchange_n(&b->kernel_max, &seen, worst, 0,
                                        __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST))
        ;
    __atomic_fetch_add(&b->kernel_calls, n, __ATOMIC_SEQ_CST);
    __atomic_fetch_or(&b->kernel_cores, cores, __ATOMIC_SEQ_CST);
    sys_exit(0);
}

static void reader(struct board *b)
{
    uint64_t worst = 0;
    uint32_t n = 0, cores = 0;
    __atomic_fetch_add(&b->ready, 1, __ATOMIC_SEQ_CST);
    while (!b->stop) {
        uint64_t t0 = tsc();
        int fd = (int)sys_open("/stall.small", O_READ);
        if (fd >= 0) {
            sys_read(fd, back, CHUNK);
            sys_close(fd);
        }
        uint64_t d = tsc() - t0;
        if (d > worst)
            worst = d;
        n++;
        /* the cores it ran on while the sync did: programs move between
           cores, so where it ran before tells nothing */
        if (b->syncing)
            cores |= 1u << (uint32_t)sys_core();
    }
    b->file_max = worst;
    b->file_calls = n;
    b->file_cores = cores;
    sys_exit(0);
}

static int stall(uint32_t mib)
{
    struct board *b = sys_shm(SHM_KEY, 4096);
    if (!b) {
        say("FAIL: no shared page\n", 0);
        return 1;
    }
    b->ready = b->stop = b->syncing = 0;
    b->kernel_max = 0;
    b->kernel_calls = b->kernel_cores = 0;
    uint64_t per_ms = counts_per_ms();

    /* the small file, in memory and on the disk before anyone waits */
    int fd = (int)sys_open("/stall.small", O_NEW);
    for (uint32_t i = 0; i < CHUNK; i++)
        buf[i] = (uint8_t)i;
    if (fd < 0 || sys_write(fd, buf, CHUNK) != CHUNK) {
        say("FAIL: no /stall.small\n", 0);
        return 1;
    }
    sys_close(fd);
    sys_sync();

    /* A lone spinner stays on the core it is on, and a single prober
       could sit on the very core the parent comes back to from the sync
       - a task woken from a sleep is taken by the core whose tick woke
       it, the boot core's as a rule - so that the two cores the parent
       was seen on covered all it saw, which says nothing about a call
       on another core. Two probers, the reader and the parent are one
       task for each core: as the sync starts the probers are on two
       cores that are not the parent's, and it comes back to one core,
       so one of them was elsewhere. (A spinner more would take turns
       with the parent each time the disk woke it, and stretch the sync
       out several times over.) */
    int kids = 0;
    for (int k = 0; k <= STALL_PROBERS; k++) {
        int64_t p = sys_fork();
        if (p == 0) {
            if (k < STALL_PROBERS)
                prober(b);
            reader(b);
        }
        if (p < 0)
            break;
        kids++;
    }
    if (kids <= STALL_PROBERS) {
        say("FAIL: no fork\n", 0);
        b->stop = 1;
        return 1;
    }
    while (b->ready < (uint32_t)kids)
        sys_sleep(1);
    sys_sleep(50);

    uint32_t mine = 0;
    fd = (int)sys_open("/stall.dat", O_NEW);
    if (fd < 0) {
        say("FAIL: no /stall.dat\n", 0);
        b->stop = 1;
        return 1;
    }
    uint64_t w0 = tsc();
    for (uint32_t c = 0; c < mib * 256; c++) {
        for (uint32_t i = 0; i < CHUNK; i += 512)
            buf[i] = (uint8_t)(c + i);
        if (sys_write(fd, buf, CHUNK) != CHUNK)
            break;
    }
    sys_close(fd);
    mine |= 1u << (uint32_t)sys_core();
    b->syncing = 1;
    uint64_t s0 = tsc();
    int r = sys_sync();
    uint64_t s1 = tsc();
    b->syncing = 0;
    mine |= 1u << (uint32_t)sys_core();

    sys_sleep(50);
    b->stop = 1;
    int code;
    for (int k = 0; k < kids; k++)
        sys_wait(&code);

    say("written in ", 0);
    num((s0 - w0) / per_ms);
    put(" ms, synced in ");
    num((s1 - s0) * 1000 / per_ms);
    put(" us (sync says ");
    put(r == 0 ? "0" : "an error");
    put("), cores ");
    num(mine);
    put("\n");
    say("kernel call: longest ", 0);
    num(b->kernel_max * 1000 / per_ms);
    put(" us of ");
    num(b->kernel_calls);
    put(" calls, cores ");
    num(b->kernel_cores);
    put("\n");
    say("file read: longest ", 0);
    num(b->file_max * 1000 / per_ms);
    put(" us of ");
    num(b->file_calls);
    put(" calls, cores ");
    num(b->file_cores);
    put("\n");
    say("stall done\n", 0);
    return 0;
}

/* --- idle ------------------------------------------------------------ */

#define IDLE_KIDS 3

/* A child: spins until the parent says go, so that the cores share the
   spinners out - a task woken from a sleep is taken by the core whose
   tick woke it, the boot core's as a rule, and a lone one stays where
   it is. Then it asks the kernel something over and over, counting the
   calls that began and ended off the boot core; finding itself on that
   core, it sleeps past the end and leaves it with nothing to run. */
static void off_boot_core(struct board *b)
{
    struct sysinfo64 si;
    uint32_t n = 0, cores = 0, seen_off = 0;
    while (!b->go) {
        if (!seen_off && sys_core() != 0) {
            seen_off = 1;
            __atomic_fetch_add(&b->ready, 1, __ATOMIC_SEQ_CST);
        }
        __asm__ volatile("pause");
    }
    while (!b->stop) {
        uint32_t at = (uint32_t)sys_core();
        if (at == 0) {
            sys_sleep(2000);
            continue;
        }
        sys_sysinfo(&si);
        if (sys_core() == 0)
            continue;
        n++;
        cores |= 1u << at;
    }
    __atomic_fetch_add(&b->kernel_calls, n, __ATOMIC_SEQ_CST);
    __atomic_fetch_or(&b->kernel_cores, cores, __ATOMIC_SEQ_CST);
    sys_exit(0);
}

static int idle(void)
{
    struct board *b = sys_shm(SHM_KEY, 4096);
    if (!b) {
        say("FAIL: no shared page\n", 0);
        return 1;
    }
    b->ready = b->stop = b->go = 0;
    b->kernel_calls = b->kernel_cores = 0;
    uint64_t per_ms = counts_per_ms();

    int kids = 0;
    for (int k = 0; k < IDLE_KIDS; k++) {
        int64_t p = sys_fork();
        if (p == 0)
            off_boot_core(b);
        if (p > 0)
            kids++;
    }
    if (!kids) {
        say("FAIL: no fork\n", 0);
        return 1;
    }
    /* a fifth of a second spinning with them, and one of them seen off
       the boot core */
    uint64_t settled = tsc() + 200 * per_ms, give_up = tsc() + 5000 * per_ms;
    while ((!b->ready || tsc() < settled) && tsc() < give_up)
        __asm__ volatile("pause");
    b->go = 1;
    uint64_t t0 = tsc();
    sys_sleep(1000);
    b->stop = 1;
    uint64_t t1 = tsc();
    int code;
    for (int k = 0; k < kids; k++)
        sys_wait(&code);

    say("off the boot core: ", 0);
    num(b->kernel_calls);
    put(" kernel calls in ");
    num((t1 - t0) / per_ms);
    put(" ms, cores ");
    num(b->kernel_cores);
    put("\n");
    say("idle done\n", 0);
    return 0;
}

/* --- stick ----------------------------------------------------------- */

#define STICK_FILE   "/BIG.DAT"
#define STICK_PASSES 4
#define DISK_CHUNKS  256               /* 1 MiB a round */

struct stick_board {
    volatile uint32_t ready, done;
    volatile uint32_t chunks, wrong;
};

/* The child: every chunk of the stick's file against what the host
   wrote into it (pattern 's') */
static void stick_reader(struct stick_board *b, uint32_t chunks)
{
    uint32_t read = 0, wrong = 0;
    __atomic_fetch_add(&b->ready, 1, __ATOMIC_SEQ_CST);
    for (uint32_t pass = 0; pass < STICK_PASSES; pass++)
        for (uint32_t c = 0; c < chunks; c++) {
            if (vol_read(STICK_FILE, c * CHUNK, back, CHUNK) != CHUNK) {
                wrong++;
                continue;
            }
            for (uint32_t i = 0; i < CHUNK; i++)
                if (back[i] != pattern('s', c, i)) {
                    wrong++;
                    break;
                }
            read++;
        }
    b->chunks = read;
    b->wrong = wrong;
    b->done = 1;
    sys_exit(0);
}

/* One round on the system disk: /stick.dat made anew, then synced.
   Each round's bytes differ (pattern 'd', moved on by the round), so
   the host can tell the last one from an earlier. */
static int disk_round(uint32_t round)
{
    int fd = (int)sys_open("/stick.dat", O_NEW);
    if (fd < 0)
        return -1;
    for (uint32_t c = 0; c < DISK_CHUNKS; c++) {
        for (uint32_t i = 0; i < CHUNK; i++)
            buf[i] = pattern('d', c + round, i);
        if (sys_write(fd, buf, CHUNK) != CHUNK) {
            sys_close(fd);
            return -1;
        }
    }
    sys_close(fd);
    return sys_sync() == 0 ? 0 : -1;
}

static int disk_whole(uint32_t round)
{
    int fd = (int)sys_open("/stick.dat", O_READ);
    if (fd < 0)
        return 0;
    int ok = 1;
    for (uint32_t c = 0; ok && c < DISK_CHUNKS; c++) {
        if (sys_read(fd, back, CHUNK) != CHUNK) {
            ok = 0;
            break;
        }
        for (uint32_t i = 0; i < CHUNK; i++)
            if (back[i] != pattern('d', c + round, i)) {
                ok = 0;
                break;
            }
    }
    sys_close(fd);
    return ok;
}

static int stick(void)
{
    struct vol_info v[4];
    struct vol_entry st;
    if (vol_list(v, 4) < 1 || vol_mount(v[0].disk, v[0].lba) != 0 ||
        vol_stat(STICK_FILE, &st) != 1 || st.size < CHUNK) {
        say("FAIL: no stick with " STICK_FILE "\n", 0);
        return 1;
    }
    struct stick_board *b = sys_shm(SHM_KEY + 1, 4096);
    if (!b) {
        say("FAIL: no shared page\n", 0);
        return 1;
    }
    b->ready = b->done = b->chunks = b->wrong = 0;

    int64_t p = sys_fork();
    if (p == 0)
        stick_reader(b, st.size / CHUNK);
    if (p < 0) {
        say("FAIL: no fork\n", 0);
        return 1;
    }
    while (b->ready < 1)
        sys_sleep(1);
    /* at least two rounds, and as many as the child's reading lasts */
    uint32_t rounds = 0, failed = 0;
    while (!b->done || rounds < 2) {
        if (disk_round(rounds) < 0)
            failed++;
        rounds++;
    }
    int code;
    sys_wait(&code);
    int whole = disk_whole(rounds - 1);

    say("stick: ", 0);
    num(b->chunks);
    put(" chunks read, ");
    num(b->wrong);
    put(" wrong; disk: ");
    num(rounds);
    put(" rounds written and synced, ");
    num(failed);
    put(" failed, read back ");
    put(whole ? "whole" : "WRONG");
    put("\n");
    say("stick done\n", 0);
    return 0;
}

void _start(int argc, char **argv)
{
    if (argc >= 2 && same(argv[1], "race"))
        sys_exit(race());
    if (argc >= 3 && same(argv[1], "stall"))
        sys_exit(stall(to_num(argv[2])));
    if (argc >= 2 && same(argv[1], "idle"))
        sys_exit(idle());
    if (argc >= 2 && same(argv[1], "stick"))
        sys_exit(stick());
    say("usage: fspar race | fspar stall <MiB> | fspar idle | "
        "fspar stick\n", 0);
    sys_exit(2);
}
