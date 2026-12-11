/* swaprace: a program's threads at work while its pages go to disk
 * (scripts/tests/t_swaprace.py)
 *
 * The program asks for more memory than the machine has free and its
 * threads, one a core, write all of it, round after round, so the
 * kernel has to keep sending their pages to the swap file and fetching
 * them back while the other threads go on running. Every page says
 * whose it is and how many times it was written - its number and a
 * stamp at the front, both mixed into a word at its end - and every
 * read checks them against what the thread wrote last:
 *
 *   cold pages  each thread's share of the area, written once a round.
 *               The first round finds them fresh and they must be all
 *               zeros: a frame given to us while another page's thread
 *               still wrote into it is not.
 *   hot pages   a few pages each thread writes again and again between
 *               the cold ones.
 *
 * Threads that fault on pages at once, with memory short, had the
 * kernel find room for each of them at once, two sweeps over the same
 * tables side by side - the program died within a few dozen pages, on
 * a table of its pages written over as if it were a page of data.
 *
 *   swaprace hot <MiB>
 *
 * Writers that own a handful of pages and do nothing but write them,
 * while another process - this program again, as "press" - sweeps the
 * given amount of memory, more than is free. All the writers' pages are
 * always in use, so the kernel's first sweep over them only clears
 * their marks and the second takes what the first cleared; a page a
 * writer is writing at that moment, through what its core remembers,
 * gets no new mark and is taken while it is being written. A write
 * that landed after the copy went to disk was lost: the page came back
 * older.
 *
 * At the end the main thread reads every page once more. Plain portable
 * C: the test builds it on the host against glibc too, where the
 * checks have to hold - they are the program's, not the system's.
 *
 *   swaprace <MiB> [threads] [rounds]
 */

#define _GNU_SOURCE
#include <pthread.h>
#include <sched.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <spawn.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <unistd.h>

#define PAGE   4096
#define WORDS  (PAGE / 4)
#define HOT    4        /* pages a thread keeps writing all the time */
#define BURST  64       /* writes to a hot page in a row */
#define EVERY  8        /* cold pages between two visits to the hot ones */
#define MAXT   16

static unsigned char *area;
static long per;                /* pages a thread owns: cold, then hot */
static int rounds;

static atomic_long reads, lost, dirty;
static uint32_t hot_last[MAXT][HOT];   /* each thread's last hot stamps */
static atomic_ulong cores_seen;
static atomic_int told;
static const char *who = "swaprace";   /* what each line starts with */

extern char **environ;

/* The word at the end of a page: its number and stamp mixed, so a page
   that holds another's front, or a front torn from its end, shows */
static uint32_t tail_of(uint32_t no, uint32_t stamp)
{
    return no * 2654435761u ^ stamp ^ 0x5A5A5A5Au;
}

static void note_core(void)
{
    int c = sched_getcpu();
    if (c >= 0 && c < 64)
        atomic_fetch_or(&cores_seen, 1UL << c);
}

/* Only the first few are said: a broken kernel says the same thing
   thousands of times */
static void tell(const char *what, long page, uint32_t no, uint32_t stamp,
                 uint32_t tail, uint32_t want_stamp)
{
    if (atomic_fetch_add(&told, 1) < 4)
        printf("%s: %s: page %ld held no=%u stamp=%u tail %s, "
               "expected no=%ld stamp=%u\n", who, what, page, no, stamp,
               tail == tail_of(no, stamp) ? "matching" : "torn",
               page, want_stamp);
}

static volatile uint32_t *page_at(long no)
{
    return (volatile uint32_t *)(area + no * PAGE);
}

/* Reads a page's front and end: 1 when they say what was written last */
static int holds(long no, uint32_t want)
{
    volatile uint32_t *w = page_at(no);
    uint32_t n = w[0], s = w[1], t = w[WORDS - 1];
    return n == (uint32_t)no && s == want && t == tail_of(n, s);
}

static void put(long no, uint32_t stamp)
{
    volatile uint32_t *w = page_at(no);
    w[0] = (uint32_t)no;
    w[1] = stamp;
    w[WORDS - 1] = tail_of((uint32_t)no, stamp);
}

static int fresh(long no)
{
    volatile uint32_t *w = page_at(no);
    return w[0] == 0 && w[1] == 0 && w[WORDS - 1] == 0;
}

static void *worker(void *arg)
{
    long first = (long)arg * per;
    long cold = per - HOT;
    uint32_t hot[HOT];
    long my_reads = 0, my_lost = 0, my_dirty = 0;

    for (int h = 0; h < HOT; h++) {
        long no = first + cold + h;
        if (!fresh(no))
            my_dirty++;
        put(no, hot[h] = 1);
    }
    for (int r = 0; r < rounds; r++) {
        for (long i = 0; i < cold; i++) {
            long no = first + i;
            if (r == 0) {
                if (!fresh(no)) {
                    my_dirty++;
                    volatile uint32_t *w = page_at(no);
                    tell("a fresh page not empty", no, w[0], w[1],
                         w[WORDS - 1], 0);
                }
            } else {
                my_reads++;
                if (!holds(no, (uint32_t)r)) {
                    my_lost++;
                    volatile uint32_t *w = page_at(no);
                    tell("a cold page lost its write", no, w[0], w[1],
                         w[WORDS - 1], (uint32_t)r);
                }
            }
            put(no, (uint32_t)r + 1);

            if (i % EVERY)
                continue;
            for (int h = 0; h < HOT; h++) {
                long no = first + cold + h;
                for (int b = 0; b < BURST; b++) {
                    my_reads++;
                    if (!holds(no, hot[h])) {
                        my_lost++;
                        volatile uint32_t *w = page_at(no);
                        tell("a hot page lost its write", no, w[0], w[1],
                             w[WORDS - 1], hot[h]);
                    }
                    put(no, ++hot[h]);
                }
            }
            if ((i & 255) == 0)
                note_core();
        }
    }
    /* What the main thread's last look expects of the hot pages */
    memcpy(hot_last[(long)arg], hot, sizeof hot);
    atomic_fetch_add(&reads, my_reads);
    atomic_fetch_add(&lost, my_lost);
    atomic_fetch_add(&dirty, my_dirty);
    return 0;
}

static void print_cores(const char *what)
{
    unsigned long seen = atomic_load(&cores_seen);
    printf("%s: %s ran on cores", who, what);
    for (int c = 0; c < 64; c++)
        if (seen & (1UL << c))
            printf(" %d", c);
    printf("\n");
}

/* Every thread writes its share, cold and hot, round after round */
static int sweep(int mib, int threads)
{
    long pages = (long)mib * (1024 * 1024 / PAGE);
    per = pages / threads;
    if (per < HOT + EVERY) {
        printf("%s: too little memory for %d threads\n", who, threads);
        return 2;
    }
    area = mmap(0, (size_t)per * threads * PAGE, PROT_READ | PROT_WRITE,
                MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (area == MAP_FAILED) {
        printf("%s: mmap of %d MiB failed\n", who, mib);
        return 1;
    }
    printf("%s: %ld pages (%d MiB) written by %d threads, %d rounds\n",
           who, per * threads, mib, threads, rounds);

    pthread_t t[MAXT];
    for (long i = 0; i < threads; i++)
        if (pthread_create(&t[i], 0, worker, (void *)i)) {
            printf("%s: no thread %ld\n", who, i);
            return 1;
        }
    for (int i = 0; i < threads; i++)
        pthread_join(t[i], 0);

    /* The last look, every page from one thread: what the last round
       wrote has to be there too */
    long last = 0, last_lost = 0;
    for (long k = 0; k < threads; k++) {
        long first = k * per, cold = per - HOT;
        for (long i = 0; i < per; i++) {
            long no = first + i;
            uint32_t want = i < cold ? (uint32_t)rounds
                                     : hot_last[k][i - cold];
            last++;
            if (!holds(no, want)) {
                last_lost++;
                volatile uint32_t *w = page_at(no);
                tell("the last look found an older write", no, w[0], w[1],
                     w[WORDS - 1], want);
            }
        }
    }

    print_cores("workers");
    long r = atomic_load(&reads), l = atomic_load(&lost);
    long d = atomic_load(&dirty);
    printf("%s: %ld of %ld reads found what was written, %ld lost, "
           "%ld fresh pages not empty\n", who, r - l, r, l, d);
    printf("%s: the last look found %ld of %ld pages as written\n",
           who, last - last_lost, last);
    return l || d || last_lost;
}

/* --- hot: a program that does nothing but write, while another one
 * pushes memory through ------------------------------------------------
 *
 * A page that keeps being written is marked used again whenever the
 * kernel's sweeps make its core forget it, which in the mode above is
 * all the time, and so it is never taken. Here every page of the
 * program's is being written, the kernel finds nothing idle in it, and
 * the sweep that clears the marks is followed at once by the one that
 * takes. */

#define WRITERS   4
#define WRITER_PAGES 8

static atomic_int writers_stop;
static uint32_t writer_last[WRITERS][WRITER_PAGES];

static void *writer(void *arg)
{
    long first = (long)arg * WRITER_PAGES;
    uint32_t stamp[WRITER_PAGES];
    long my_reads = 0, my_lost = 0, my_dirty = 0, loops = 0;

    for (int i = 0; i < WRITER_PAGES; i++) {
        if (!fresh(first + i))
            my_dirty++;
        put(first + i, stamp[i] = 1);
    }
    while (!atomic_load(&writers_stop)) {
        for (int i = 0; i < WRITER_PAGES; i++) {
            long no = first + i;
            for (int b = 0; b < BURST; b++) {
                my_reads++;
                if (!holds(no, stamp[i])) {
                    my_lost++;
                    volatile uint32_t *w = page_at(no);
                    tell("a page lost a write", no, w[0], w[1],
                         w[WORDS - 1], stamp[i]);
                    stamp[i] = w[1];    /* go on from what is there */
                }
                put(no, ++stamp[i]);
            }
        }
        if ((++loops & 63) == 0)
            note_core();
    }
    memcpy(writer_last[(long)arg], stamp, sizeof stamp);
    atomic_fetch_add(&reads, my_reads);
    atomic_fetch_add(&lost, my_lost);
    atomic_fetch_add(&dirty, my_dirty);
    return 0;
}

static int hot(const char *self, int mib)
{
    area = mmap(0, (size_t)WRITERS * WRITER_PAGES * PAGE,
                PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (area == MAP_FAILED) {
        printf("%s: mmap failed\n", who);
        return 1;
    }
    pthread_t t[WRITERS];
    for (long i = 0; i < WRITERS; i++)
        if (pthread_create(&t[i], 0, writer, (void *)i)) {
            printf("%s: no thread %ld\n", who, i);
            return 1;
        }

    char arg[16];
    snprintf(arg, sizeof arg, "%d", mib);
    char *argv[] = {(char *)self, "press", arg, 0};
    pid_t pid;
    int status = -1;
    if (posix_spawn(&pid, self, 0, 0, argv, environ) ||
        waitpid(pid, &status, 0) != pid)
        printf("%s: the other process did not run\n", who);

    atomic_store(&writers_stop, 1);
    for (int i = 0; i < WRITERS; i++)
        pthread_join(t[i], 0);

    long last = 0, last_lost = 0;
    for (int k = 0; k < WRITERS; k++)
        for (int i = 0; i < WRITER_PAGES; i++) {
            long no = (long)k * WRITER_PAGES + i;
            last++;
            if (!holds(no, writer_last[k][i])) {
                last_lost++;
                volatile uint32_t *w = page_at(no);
                tell("the last look found an older write", no, w[0], w[1],
                     w[WORDS - 1], writer_last[k][i]);
            }
        }

    int code = WIFEXITED(status) ? WEXITSTATUS(status) : -1;
    print_cores("writers");
    printf("%s: the other process pushed %d MiB through and ended with %d\n",
           who, mib, code);
    long r = atomic_load(&reads), l = atomic_load(&lost);
    long d = atomic_load(&dirty);
    printf("%s: %ld of %ld reads found what was written, %ld lost, "
           "%ld fresh pages not empty\n", who, r - l, r, l, d);
    printf("%s: the last look found %ld of %ld pages as written\n",
           who, last - last_lost, last);
    return l || d || last_lost || code != 0;
}

int main(int argc, char **argv)
{
    int rc;
    if (argc > 2 && !strcmp(argv[1], "hot")) {
        who = "hot";
        rc = hot(argv[0], atoi(argv[2]));
    } else if (argc > 2 && !strcmp(argv[1], "press")) {
        who = "press";              /* the other process of hot */
        rounds = 2;
        rc = sweep(atoi(argv[2]), 1);
    } else {
        int mib = argc > 1 ? atoi(argv[1]) : 0;
        int threads = argc > 2 ? atoi(argv[2]) : 4;
        rounds = argc > 3 ? atoi(argv[3]) : 3;
        if (mib <= 0 || threads < 1 || threads > MAXT || rounds < 1) {
            printf("usage: swaprace <MiB> [threads] [rounds] | "
                   "hot <MiB>\n");
            return 2;
        }
        rc = sweep(mib, threads);
    }
    printf("%s: %s\n", who, rc ? "FAILED" : "ok");
    return rc ? 1 : 0;
}
