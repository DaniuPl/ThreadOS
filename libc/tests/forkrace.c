/* forkrace: a program's other threads at work while one of them forks
 * (scripts/tests/t_forkrace.py)
 *
 * A program of several threads keeps running through a fork, on as
 * many cores as it is given, and each mode puts its threads where the
 * kernel or the C library once let them down:
 *
 *   touch  every thread reads the same fresh page at nearly the same
 *          moment. A core that lost the race to bring the page found it
 *          there by the time it looked, and the kernel killed the
 *          program for a fault it could not account for.
 *   count  threads count in slots of their own in shared pages while
 *          the main thread forks. A fork takes write permission away
 *          from every page; a core that was never told kept writing into
 *          the frame that went on to be the child's, and its thread lost
 *          its own writes.
 *   peek   after each fork the parent and the child both write the same
 *          pages while the parent's other threads read them. A page split
 *          for the parent gave its old frame up before the parent's cores
 *          had forgotten it; the child, alone with it then, wrote there,
 *          and the parent's readers saw the child's values.
 *   spawn  threads map and unmap memory and set signal handlers while
 *          the main thread forks and spawns. A lock of the C library's
 *          that one of them held at the moment of the fork stayed held
 *          in the child for good: the child hung on it, and the parent
 *          with it, waiting for the child's exec.
 *   tls    a thread starts threads eight at a time, and forks now
 *          and then, while a thread on every other core gives its
 *          turn up in a loop (sched_yield, as a Java VM's spinning
 *          threads do); each new thread and child uses its thread block
 *          (errno, a __thread variable) at once. One that such a core
 *          switched in before its creator had given it its thread
 *          pointer started without one, and died at its first errno.
 *
 * Plain portable C: the test builds it on the host against glibc too,
 * where every mode has to pass - the checks are the program's, not the
 * system's. Each mode prints what it counted and "forkrace: <mode> ok",
 * or what went wrong, and exits 0 only when nothing did.
 */

#define _GNU_SOURCE
#include <errno.h>
#include <pthread.h>
#include <sched.h>
#include <signal.h>
#include <spawn.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

extern char **environ;

static atomic_int stop;
static atomic_long wrong;

/* The cores the workers were seen on, a bit each: a race between cores
   that ran on one core only proves nothing */
static atomic_ulong cores_seen;

static void note_core(void)
{
    int c = sched_getcpu();
    if (c >= 0 && c < 64)
        atomic_fetch_or(&cores_seen, 1UL << c);
}

static void print_cores(const char *mode)
{
    unsigned long seen = atomic_load(&cores_seen);
    printf("%s: workers ran on cores", mode);
    for (int c = 0; c < 64; c++)
        if (seen & (1UL << c))
            printf(" %d", c);
    printf("\n");
}

static void *map_pages(int pages)
{
    void *p = mmap(0, (size_t)pages * 4096, PROT_READ | PROT_WRITE,
                   MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    return p == MAP_FAILED ? 0 : p;
}

/* --- touch: the same fresh page, from every thread at once --------- */

#define TOUCHERS    4
#define TOUCH_PAGES 4096

static volatile long *touch_area;
static atomic_int arrived[TOUCH_PAGES];

static void *toucher(void *arg)
{
    int who = (int)(long)arg;
    unsigned seed = 0x9E3779B9u * (unsigned)(who + 1);
    for (int p = 0; p < TOUCH_PAGES; p++) {
        /* All wait for the last one, then each waits a moment of its
           own: the race is lost by a thread whose fault comes just
           before another's page is in place, not by one that faults
           together with the others, so the moments are spread over
           every scale from nothing to far longer than a fault takes */
        atomic_fetch_add(&arrived[p], 1);
        int spins = 0;
        while (atomic_load(&arrived[p]) < TOUCHERS)
            if (++spins == 20000) {
                sched_yield();          /* fewer cores than threads */
                spins = 0;
            }
        seed = seed * 1103515245u + 12345u;
        unsigned wait = (seed >> 8) & ((1u << (p % 15)) - 1);
        for (volatile unsigned k = 0; k < wait; k++)
            ;
        /* A read first: the lost race of a write was always forgiven
           (taken for a page split a moment ago), a read's was not */
        if (touch_area[p * 512 + who * 8] != 0)
            atomic_fetch_add(&wrong, 1);
        touch_area[p * 512 + who * 8] = (long)p * TOUCHERS + who + 1;
        if ((p & 127) == 0)
            note_core();
    }
    return 0;
}

static int mode_touch(void)
{
    touch_area = map_pages(TOUCH_PAGES);
    if (!touch_area) {
        printf("touch: mmap failed\n");
        return 1;
    }
    pthread_t t[TOUCHERS];
    for (int i = 0; i < TOUCHERS; i++)
        pthread_create(&t[i], 0, toucher, (void *)(long)i);
    for (int i = 0; i < TOUCHERS; i++)
        pthread_join(t[i], 0);

    long good = 0;
    for (int p = 0; p < TOUCH_PAGES; p++)
        for (int w = 0; w < TOUCHERS; w++)
            good += touch_area[p * 512 + w * 8] == (long)p * TOUCHERS + w + 1;
    print_cores("touch");
    printf("touch: %ld of %d writes found, %ld fresh pages not empty\n",
           good, TOUCH_PAGES * TOUCHERS, (long)atomic_load(&wrong));
    return good == TOUCH_PAGES * TOUCHERS && !atomic_load(&wrong) ? 0 : 1;
}

/* --- count: counters of their own in pages shared with forks ------- */

#define COUNTERS    6
#define COUNT_PAGES 16

static volatile unsigned long *count_area;

static void *counter(void *arg)
{
    int who = (int)(long)arg;
    unsigned long mine[COUNT_PAGES];
    memset(mine, 0, sizeof mine);
    unsigned long n = 0;
    while (!atomic_load(&stop)) {
        int p = (int)(n++ % COUNT_PAGES);
        volatile unsigned long *slot = count_area + p * 512 + who * 8;
        unsigned long v = *slot;
        if (v != mine[p]) {
            if (atomic_fetch_add(&wrong, 1) < 4)
                printf("count: thread %d, page %d: read %lu, wrote %lu\n",
                       who, p, v, mine[p]);
            mine[p] = v;
        }
        *slot = ++mine[p];
        if ((n & 0xFFFF) == 0)
            note_core();
    }
    return 0;
}

static int mode_count(int forks)
{
    count_area = map_pages(COUNT_PAGES);
    if (!count_area) {
        printf("count: mmap failed\n");
        return 1;
    }
    pthread_t t[COUNTERS];
    for (int i = 0; i < COUNTERS; i++)
        pthread_create(&t[i], 0, counter, (void *)(long)i);

    int good = 0;
    for (int i = 0; i < forks && !atomic_load(&wrong); i++) {
        pid_t pid = fork();
        if (pid == 0) {
            /* What the parent's threads write after the fork must not
               reach the child, and what the child writes must not reach
               them */
            static unsigned long snap[COUNT_PAGES][COUNTERS];
            for (int p = 0; p < COUNT_PAGES; p++)
                for (int w = 0; w < COUNTERS; w++)
                    snap[p][w] = count_area[p * 512 + w * 8];
            for (int p = 0; p < COUNT_PAGES; p++)
                count_area[p * 512 + 400] = 0xC0DE0000UL | (unsigned)i;
            for (volatile int k = 0; k < 200000; k++)
                ;
            for (int p = 0; p < COUNT_PAGES; p++)
                for (int w = 0; w < COUNTERS; w++)
                    if (snap[p][w] != count_area[p * 512 + w * 8])
                        _exit(9);
            _exit(7);
        }
        if (pid < 0) {
            printf("count: fork %d failed\n", i);
            atomic_fetch_add(&wrong, 1);
            break;
        }
        int st = 0;
        waitpid(pid, &st, 0);
        good += WIFEXITED(st) && WEXITSTATUS(st) == 7;
        if (WIFEXITED(st) && WEXITSTATUS(st) == 9) {
            printf("count: fork %d: the parent's writes reached the child\n", i);
            atomic_fetch_add(&wrong, 1);
        }
        for (int p = 0; p < COUNT_PAGES; p++)
            if (count_area[p * 512 + 400]) {
                printf("count: fork %d: the child's write reached the "
                       "parent's page %d\n", i, p);
                atomic_fetch_add(&wrong, 1);
                count_area[p * 512 + 400] = 0;
            }
    }
    atomic_store(&stop, 1);
    for (int i = 0; i < COUNTERS; i++)
        pthread_join(t[i], 0);
    print_cores("count");
    printf("count: %d of %d children saw their own snapshot, %ld wrong\n",
           good, forks, (long)atomic_load(&wrong));
    return !atomic_load(&wrong) && good == forks ? 0 : 1;
}

/* --- peek: the parent's readers, the pages both sides write -------- */

#define READERS    6              /* at most; two cores are the writers' */
#define PEEK_PAGES 16

static volatile long *peek_area;
static atomic_long reads;

/* Where the two sides of each fork meet before they write: a page both
   really share (a memfd's, which a fork does not copy). Without it the
   child starts long after the parent has written everything, and the
   moment that matters - each side's first write to a page the other
   still shares - never comes close. */
struct meet {
    atomic_int round;                   /* the fork, counted from 1 */
    atomic_int ready, go;
    atomic_int child_core;
};
static struct meet *meet;
static atomic_int written;              /* the round the writer finished */
static atomic_int writer_core;

/* The parent only ever writes fork numbers counted from 1 there, the
   child their negatives: a reader that meets a value below zero read
   the child's memory */
static void *reader(void *arg)
{
    (void)arg;
    unsigned long n = 0;
    while (!atomic_load(&stop)) {
        for (int p = 0; p < PEEK_PAGES; p++) {
            long v = peek_area[p * 512];
            if (v < 0 && atomic_fetch_add(&wrong, 1) < 4)
                printf("peek: a reader of the parent's page %d read the "
                       "child's %ld\n", p, v);
        }
        if ((++n & 0xFFF) == 0)
            note_core();
    }
    atomic_fetch_add(&reads, (long)n);
    return 0;
}

static int spin_until(atomic_int *flag, int want)
{
    int spins = 0;
    while (atomic_load(flag) != want) {
        if (atomic_load(&stop))
            return 0;
        if (++spins == 20000) {
            sched_yield();
            spins = 0;
        }
    }
    return 1;
}

/* Each side writes every page once, each after a wait of its own; the
   waits of one fork are of one scale, and the scales go round, so that
   one side's write falls at every distance from the other's */
static void write_pages(long value, unsigned seed)
{
    unsigned scale = (1u << (value < 0 ? -value : value) % 13) - 1;
    for (int p = 0; p < PEEK_PAGES; p++) {
        seed = seed * 1103515245u + 12345u;
        for (volatile unsigned k = 0; k < ((seed >> 8) & scale); k++)
            ;
        peek_area[p * 512] = value;
    }
}

/* The parent's side is written by a thread of its own, not by the
   thread that forks: that one waits for the child, and the child is
   started where it waits - a child forked by a thread that went on
   writing waited for it on the same core, and nothing was at the same
   time. */
static void *writer(void *arg)
{
    (void)arg;
    for (int round = 1; ; round++) {
        if (!spin_until(&meet->round, round) ||
            !spin_until(&meet->ready, 1))
            return 0;
        atomic_store(&meet->go, 1);
        atomic_store(&writer_core, sched_getcpu());
        write_pages(round, 0x9E3779B9u * (unsigned)round);
        atomic_store(&written, round);
    }
}

static int mode_peek(int forks)
{
    int fd = memfd_create("forkrace", 0);
    if (fd < 0 || ftruncate(fd, 4096) < 0) {
        printf("peek: memfd failed\n");
        return 1;
    }
    meet = mmap(0, 4096, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    peek_area = map_pages(PEEK_PAGES);
    if (meet == MAP_FAILED || !peek_area) {
        printf("peek: mmap failed\n");
        return 1;
    }
    for (int p = 0; p < PEEK_PAGES; p++)
        peek_area[p * 512] = 0;
    /* A reader on every core the writers leave: each is a core the
       parent's split has to reach before the old frame may go */
    long cores = sysconf(_SC_NPROCESSORS_ONLN);
    int readers = cores - 2 < 2 ? 2 : cores - 2 > READERS ? READERS
                                                         : (int)cores - 2;
    pthread_t t[READERS], w;
    for (int i = 0; i < readers; i++)
        pthread_create(&t[i], 0, reader, 0);
    pthread_create(&w, 0, writer, 0);

    int good = 0, apart = 0, done = 0;
    for (int i = 1; i <= forks && !atomic_load(&wrong); i++) {
        atomic_store(&meet->ready, 0);
        atomic_store(&meet->go, 0);
        atomic_store(&meet->round, i);
        pid_t pid = fork();
        if (pid == 0) {
            atomic_store(&meet->ready, 1);
            spin_until(&meet->go, 1);
            atomic_store(&meet->child_core, sched_getcpu());
            write_pages(-(long)i, 0x2545F491u * (unsigned)i);
            _exit(7);
        }
        if (pid < 0) {
            printf("peek: fork %d failed\n", i);
            atomic_fetch_add(&wrong, 1);
            break;
        }
        int st = 0;
        waitpid(pid, &st, 0);
        spin_until(&written, i);
        done = i;
        good += WIFEXITED(st) && WEXITSTATUS(st) == 7;
        apart += atomic_load(&meet->child_core) != atomic_load(&writer_core);
        for (int p = 0; p < PEEK_PAGES; p++)
            if (peek_area[p * 512] != i) {
                printf("peek: fork %d: the parent's page %d holds %ld\n",
                       i, p, (long)peek_area[p * 512]);
                atomic_fetch_add(&wrong, 1);
            }
    }
    atomic_store(&stop, 1);
    for (int i = 0; i < readers; i++)
        pthread_join(t[i], 0);
    pthread_join(w, 0);
    print_cores("peek");
    printf("peek: %d of %d children ended, %ld wrong (%s)\n", good, forks,
           (long)atomic_load(&wrong),
           atomic_load(&reads) ? "the readers read" : "nothing read");
    printf("peek: the child wrote on another core than the parent in "
           "%d of %d forks\n", apart, done);
    return !atomic_load(&wrong) && good == forks && atomic_load(&reads)
           ? 0 : 1;
}

/* --- spawn: the library's locks, busy at the moment of the fork ---- */

#define CHURNERS 3

static atomic_int progress;

static void on_usr1(int sig)
{
    (void)sig;
}

static void *churner(void *arg)
{
    int who = (int)(long)arg;
    unsigned long n = 0;
    while (!atomic_load(&stop)) {
        /* mmap, munmap and sigaction are what the library's own lock
           guards; one thread or another holds it nearly all the time */
        void *p = map_pages(16);
        if (p) {
            ((volatile char *)p)[(n % 16) * 4096] = 1;
            munmap(p, 16 * 4096);
        }
        struct sigaction sa;
        memset(&sa, 0, sizeof sa);
        sa.sa_handler = (n + (unsigned long)who) & 1 ? on_usr1 : SIG_DFL;
        sigaction(SIGUSR1, &sa, 0);
        if ((++n & 0xFF) == 0)
            note_core();
    }
    return 0;
}

/* A thread that waits for the main one to move on: hung in a child that
   never came back, it says where and ends the program, which the main
   thread, waiting for that child, could not */
static void *watchdog(void *arg)
{
    int forks = (int)(long)arg;
    int last = -1, still = 0;
    while (!atomic_load(&stop)) {
        struct timespec ts = { 0, 250 * 1000 * 1000 };
        nanosleep(&ts, 0);
        int now = atomic_load(&progress);
        if (now != last) {
            last = now;
            still = 0;
        } else if (++still == 4 * 30) {
            printf("spawn: stuck at child %d of %d for 30 s\n", now, forks);
            fflush(stdout);
            _exit(3);
        }
    }
    return 0;
}

static int mode_spawn(const char *self, int forks)
{
    pthread_t t[CHURNERS], w;
    for (int i = 0; i < CHURNERS; i++)
        pthread_create(&t[i], 0, churner, (void *)(long)i);
    pthread_create(&w, 0, watchdog, (void *)(long)forks);

    int good = 0, spawned = 0;
    for (int i = 0; i < forks; i++) {
        pid_t pid = -1;
        if (i & 1) {
            char *av[] = { (char *)self, "child", 0 };
            if (posix_spawn(&pid, self, 0, 0, av, environ) != 0)
                pid = -1;
            spawned++;
        } else {
            pid = fork();
            if (pid == 0) {
                /* the child's first steps are on the same locks */
                void *p = map_pages(4);
                struct sigaction sa;
                memset(&sa, 0, sizeof sa);
                sa.sa_handler = SIG_DFL;
                sigaction(SIGUSR1, &sa, 0);
                _exit(p ? 7 : 8);
            }
        }
        if (pid < 0) {
            printf("spawn: child %d could not be started\n", i);
            atomic_fetch_add(&wrong, 1);
            break;
        }
        int st = 0;
        waitpid(pid, &st, 0);
        good += WIFEXITED(st) && WEXITSTATUS(st) == 7;
        atomic_store(&progress, i + 1);
    }
    atomic_store(&stop, 1);
    for (int i = 0; i < CHURNERS; i++)
        pthread_join(t[i], 0);
    pthread_join(w, 0);
    print_cores("spawn");
    printf("spawn: %d of %d children ended with 7 (%d spawned, %d forked)\n",
           good, forks, spawned, forks - spawned);
    return !atomic_load(&wrong) && good == forks ? 0 : 1;
}

/* --- tls: a thread block from the first instruction --------------- */

#define TLS_BATCH 8

static __thread int tls_mine;

/* A core switches a thread in only when it looks for one, and an idle
   core looks once a tick: a thread made and given its pointer in less
   than a microsecond was never seen half made. A core yielding in a
   loop looks all the time - and takes whatever turns ready first. */
static void *yielder(void *arg)
{
    (void)arg;
    while (!atomic_load(&stop))
        sched_yield();
    return 0;
}

static void *newborn(void *arg)
{
    int me = (int)(long)arg;
    /* errno and tls_mine are in the thread's own block, found through
       its thread pointer: a thread started without one dies right
       here, and one started with another thread's sees that one's */
    errno = me;
    tls_mine = me;
    note_core();
    if (errno != me || tls_mine != me)
        atomic_fetch_add(&wrong, 1);
    return (void *)(long)me;
}

struct tls_run {
    int rounds;
    int made, own, forks, good, mine;
};

/* The threads are made by a thread, not by the main one. A thread is
   free to run on any core from the moment it exists, a main thread
   started from the shell may be kept on the boot core - and its
   threads with it, until they are complete: the race below needs a
   creator whose new threads other cores may take at once, as a Java
   VM's threads make threads. */
static void *maker(void *arg)
{
    struct tls_run *run = arg;
    errno = 0;
    tls_mine = -1;
    for (int r = 0; r < run->rounds; r++) {
        pthread_t t[TLS_BATCH];
        int ids[TLS_BATCH], n = 0;
        /* Eight at once, so that the other cores take them while this
           thread is still starting the next */
        for (int i = 0; i < TLS_BATCH; i++) {
            ids[n] = r * TLS_BATCH + i + 1;
            if (pthread_create(&t[n], 0, newborn, (void *)(long)ids[n]) == 0)
                n++;
        }
        run->made += n;
        for (int i = 0; i < n; i++) {
            void *ret = 0;
            if (pthread_join(t[i], &ret) == 0 && (long)ret == ids[i])
                run->own++;
        }
        if (r % 4 == 0) {
            run->forks++;
            pid_t pid = fork();
            if (pid == 0) {
                /* the child is a copy of the forking thread, block and all */
                int had = tls_mine;
                errno = 7;
                tls_mine = 7;
                _exit(had == -1 && errno == 7 && tls_mine == 7 ? 7 : 8);
            }
            int st = 0;
            if (pid > 0 && waitpid(pid, &st, 0) == pid)
                run->good += WIFEXITED(st) && WEXITSTATUS(st) == 7;
        }
    }
    run->mine = tls_mine;
    return 0;
}

static int mode_tls(int rounds)
{
    struct tls_run run = { .rounds = rounds };
    long cores = sysconf(_SC_NPROCESSORS_ONLN);
    int nyield = cores > 8 ? 7 : cores > 1 ? (int)cores - 1 : 1;
    pthread_t y[7], m;
    int ny = 0;
    for (int i = 0; i < nyield; i++)
        if (pthread_create(&y[ny], 0, yielder, 0) == 0)
            ny++;
    int started = pthread_create(&m, 0, maker, &run) == 0;
    if (started)
        pthread_join(m, 0);
    atomic_store(&stop, 1);
    for (int i = 0; i < ny; i++)
        pthread_join(y[i], 0);
    print_cores("tls");
    printf("tls: %d threads yielded on the other cores\n", ny);
    printf("tls: %d of %d threads found their own thread block, %ld wrong\n",
           run.own, rounds * TLS_BATCH, (long)atomic_load(&wrong));
    printf("tls: %d of %d children found theirs, the forking thread's\n",
           run.good, run.forks);
    return started && run.made == rounds * TLS_BATCH && run.own == run.made &&
           run.good == run.forks && !atomic_load(&wrong) && run.mine == -1 &&
           ny == nyield ? 0 : 1;
}

int main(int argc, char **argv)
{
    const char *mode = argc > 1 ? argv[1] : "";
    int n = argc > 2 ? atoi(argv[2]) : 0;
    int rc;

    if (!strcmp(mode, "child"))
        return 7;                       /* a spawned child, and nothing more */
    if (!strcmp(mode, "touch"))
        rc = mode_touch();
    else if (!strcmp(mode, "count"))
        rc = mode_count(n > 0 ? n : 300);
    else if (!strcmp(mode, "peek"))
        rc = mode_peek(n > 0 ? n : 400);
    else if (!strcmp(mode, "spawn"))
        rc = mode_spawn(argv[0], n > 0 ? n : 200);
    else if (!strcmp(mode, "tls"))
        rc = mode_tls(n > 0 ? n : 500);
    else {
        printf("usage: forkrace touch|count|peek|spawn|tls [rounds]\n");
        return 2;
    }
    printf("forkrace: %s %s\n", mode, rc ? "FAILED" : "ok");
    return rc;
}
