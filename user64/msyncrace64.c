/* msyncrace64 - a write that lands while msync is writing the page back
 *
 * msync used to copy a dirty page out to the file and only then clear
 * the page's dirty bit. The bit was already set - by the write that made
 * the page dirty in the first place - so a write another thread made
 * after the copy changed nothing in it, and the clear then erased the
 * only record of that write: the page looked clean, and the write never
 * reached the file - not at the next msync, not when the process ended.
 *
 * Round r: the main thread writes A|r into the first word of a
 * writable file mapping and calls sys_msync. A second thread, on
 * another core, waits for the round to start, spins a while and writes
 * B|r into the same word once. When both are done the file is read with
 * sys_read: if it still holds A|r while the mapping holds B|r, the write
 * came after msync had copied the page - a late write, the one that
 * used to be lost. A second msync then runs, and the file must hold B|r.
 *
 * One msync is quick, so the writer's delay is measured first (how
 * many of its loop turns one msync lasts) and then spread over 0 to
 * 1.5 times that. A thread that kept writing would hide the loss -
 * its next write marks the page dirty again - so the writer writes
 * exactly once a round. The program stops at the first lost write, or
 * once 20 late writes have come from another core. Threads move between
 * cores on a busy machine, so a round whose writer was found on msync's
 * own core does not count.
 *
 * Usage: runw msyncrace64 <file>    (runw: the threads may use any core)
 */

#include "usys64.h"

#define TAG_A 0xA000000000000000ull
#define TAG_B 0xB000000000000000ull

#define ENOUGH_LATE 20
#define MOST_ROUNDS 20000

static volatile uint64_t *word;
static volatile uint32_t go, done, returned, quit, calibrating, up;
static volatile uint32_t delay;
static volatile uint64_t spun;       /* calibration: turns until msync returned */
static volatile uint32_t during;     /* the write came before msync returned */
static volatile int64_t wcore;
static volatile int64_t live_core = -1;

static void say(const char *a, uint64_t v)
{
    char tmp[24];
    print(a);
    utoa(v, tmp);
    print(tmp);
}

static void say_hex(const char *a, uint64_t v)
{
    char tmp[19];
    tmp[0] = '0';
    tmp[1] = 'x';
    for (int i = 0; i < 16; i++)
        tmp[2 + i] = "0123456789abcdef"[(v >> (60 - 4 * i)) & 15];
    tmp[18] = '\0';
    print(a);
    print(tmp);
}

static void writer(void *arg)
{
    (void)arg;
    uint32_t seen = 0;
    up = 1;
    for (;;) {
        uint32_t k = 0;
        while (go == seen && !quit) {
            __asm__ volatile("pause");
            /* where it stands, for the main thread to stand elsewhere;
               SYS64_CORE takes no lock */
            if (++k == 4096) {
                live_core = sys_core();
                k = 0;
            }
        }
        if (quit)
            break;
        seen = go;
        if (calibrating) {
            uint64_t n = 0;
            while (returned != seen)
                n++;
            spun = n;
        } else {
            for (volatile uint32_t i = 0; i < delay; i++)
                ;
            *word = TAG_B | seen;
            __sync_synchronize();
            during = returned != seen;
            wcore = sys_core();
        }
        done = seen;
    }
    sys_exit(0);
}

static uint64_t read_word(const char *name)
{
    uint64_t v = 0;
    int64_t fd = sys_open(name, 0);
    if (fd < 0)
        return 0;
    if (sys_read((int)fd, (void *)&v, 8) != 8)
        v = 0;
    sys_close((int)fd);
    return v;
}

/* Two threads on one core never race: wait until the writer has been
   seen on a core other than this one */
static void stand_apart(void)
{
    for (int i = 0; i < 2000; i++) {
        live_core = -1;
        while (live_core < 0)
            __asm__ volatile("pause");
        if (live_core != sys_core())
            return;
        sys_sleep(1);
    }
}

static void wait_done(uint32_t r)
{
    uint32_t spins = 0;
    while (done != r)
        if (++spins > 100000) {
            sys_sleep(1);
            spins = 0;
        }
}

void _start(int argc, char **argv)
{
    const char *name = argc > 1 ? argv[1] : "race.txt";

    uint64_t size = 0;
    word = (volatile uint64_t *)sys_mmap_file_w(name, &size);
    if (!word || size < 8) {
        print("[msyncrace64] the file cannot be mapped for writing\n");
        sys_exit(1);
    }
    if (sys_thread(writer, 0) < 0) {
        print("[msyncrace64] no thread\n");
        sys_exit(1);
    }
    while (!up)
        sys_sleep(1);

    uint32_t r = 0;
    uint64_t cal[8];
    calibrating = 1;
    for (int i = 0; i < 8; i++) {
        r++;
        *word = TAG_A | r;
        stand_apart();
        go = r;
        sys_msync();
        returned = r;
        wait_done(r);
        cal[i] = spun;
    }
    calibrating = 0;
    /* The median of the last seven: the first msync also brings the
       block into the cache and lasts many times longer */
    for (int a = 1; a < 8; a++)
        for (int b = a + 1; b < 8; b++)
            if (cal[b] < cal[a]) {
                uint64_t t = cal[a];
                cal[a] = cal[b];
                cal[b] = t;
            }
    uint64_t per = cal[4] ? cal[4] : 1;
    say("[msyncrace64] one msync lasts ", per);
    print(" writer turns\n");

    uint32_t rounds = 0, in_msync = 0, late = 0, apart = 0, lost = 0;
    uint32_t seed = 12345;
    uint64_t until = sys_ticks() + 150 * 100;      /* 100 ticks a second */
    while (rounds < MOST_ROUNDS && apart < ENOUGH_LATE && !lost &&
           sys_ticks() < until) {
        r++;
        rounds++;
        *word = TAG_A | r;
        /* spread, not swept: a busy host stretches some msyncs tenfold */
        seed = seed * 1103515245u + 12345u;
        delay = (uint32_t)(((uint64_t)(seed >> 8) % 1024) * (per * 3 / 2) / 1024);
        during = 0;
        stand_apart();
        int64_t mcore = sys_core();
        go = r;
        sys_msync();
        returned = r;
        wait_done(r);
        uint64_t first = read_word(name);
        sys_msync();
        if (during) {
            in_msync++;
            if (first == (TAG_A | r) && *word == (TAG_B | r)) {
                late++;
                if (wcore != mcore && sys_core() == mcore)
                    apart++;
            }
        }
        if (read_word(name) != (TAG_B | r))
            lost++;
    }

    /* Said while the writer still waits: the kernel announces a thread
       that ends, and that line would land inside these */
    say("[msyncrace64] rounds ", rounds);
    say(", written during msync ", in_msync);
    say(", after its copy ", late);
    say(" (from another core ", apart);
    print(")");
    say(", lost ", lost);
    print("\n");
    /* For the host to compare with the file on the disk, once the
       process has ended and the kernel has sent back what is left */
    say_hex("[msyncrace64] the mapping holds ", *word);
    print("\n");
    quit = 1;
    sys_exit(lost ? 2 : 0);
}
