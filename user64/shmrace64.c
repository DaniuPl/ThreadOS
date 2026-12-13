/* shmrace64 - several callers asking for one new shared-memory key at
 * once, while memory is full and the disk is busy
 *
 * The first sys_shm of a key allocates the region's frames, and with no
 * frame free that means evicting pages to the swap file. The write there
 * waits for the disk's lock when someone else holds it, and the big
 * kernel lock goes with the sleep. A second caller with the same key got
 * in, found no region and made one of its own in the same slot of the
 * table; the first, waking, wrote its region over that one. The two went
 * on with different memory under one key.
 *
 * Each round every racer maps the round's new key, writes its mark into
 * the page and waits for the others; then it counts how many marks it
 * sees. One region per key: every racer sees every mark, and so does the
 * parent mapping the key afterwards.
 *
 * The parent fills its heap until no frame is free before each round, so
 * the region's allocation has to evict, and keeps the disk's lock busy
 * with threads that write and sync files.
 *
 * Racers are processes of their own (fork + exec, so nothing of them is
 * shared copy-on-write with the parent's heap), or, with 'threads',
 * threads of the parent. Threads of one process must also get addresses
 * of their own: sys_shm reserved the range only after the call that can
 * sleep, and two threads got one base.
 *
 * Reserved first, the range is the program's from that moment, and with
 * 'touch' another thread writes into it while sys_shm of a new key
 * sleeps: through sys_sysinfo, which brings the page in as the program's
 * own and fails, unharmed, while the range is nobody's. The region must
 * then leave that page alone. Mapped over it, the page's frame was lost
 * to everyone, and so was what the thread had written there. The address
 * is foreseen with sys_mmap, which only moves the next free address on,
 * and put at the start of 2 MiB nobody has touched: mapping the region
 * there needs a new page table as well, which can sleep too. The first
 * attempts ask for new keys, the rest map the first key again - for
 * those the page table is the only sleep. With 'mtouch' the call raced
 * maps a memfd of one page instead (IPC_MAP), which reserves its range
 * first as well and sleeps for the page table alone; each attempt has a
 * memfd of its own, so that nothing written in an earlier one can stand
 * in for the other thread's write.
 *
 * Usage: run shmrace64 [racers] [busy threads] [rounds] [MiB]
 *            [threads|touch|mtouch]
 *        (the program starts its racer processes itself: shmrace64 racer <id>)
 */

#include "usys64.h"

#define CTRL_KEY 9001
#define KEY0     700
#define PAGE     4096
#define MAXR     8
#define MAXROUND 4                   /* four regions in the kernel's table */
#define MARK     0x51A00000u
#define FALL     4
#define WAIT_TICKS (60 * 100)        /* 60 s at 100 ticks a second */
#define TKEY0    800
#define TOUCHES  12
#define TNEW     4      /* attempts with a new key: the table's regions */
#define HUGE     (2u << 20)

struct ctrl {
    volatile uint32_t ready;
    volatile uint32_t go;            /* round + 1 */
    volatile uint32_t arrived[MAXROUND];
    volatile uint32_t done[MAXROUND];
    volatile uint32_t stop;
    volatile uint32_t nracers;
    volatile uint32_t syncs;
    volatile uint32_t tgo, tback, tdone, incall, tgot, tduring;
    volatile uint64_t tpred;
    volatile uint32_t got[MAXROUND][MAXR];
    volatile uint32_t seen[MAXROUND][MAXR];
    volatile uint32_t timed_out[MAXROUND][MAXR];
    volatile uint64_t addr[MAXROUND][MAXR];
};

static struct ctrl *c;
static struct ctrl own;              /* threads share the parent's memory */

static char out[200];
static int on;

static void put(const char *s)
{
    while (*s && on < (int)sizeof(out) - 2)
        out[on++] = *s++;
}

static void num(uint64_t v)
{
    char t[24];
    utoa(v, t);
    put(t);
}

static void flush(void)
{
    out[on++] = '\n';
    out[on] = 0;
    print(out);
    on = 0;
}

static uint64_t used_frames(void)
{
    struct sysinfo64 si;
    if (sys_sysinfo(&si) != 0)
        return 0;
    return si.used_kib / 4;
}

static void racer(int id)
{
    if (!c)
        c = sys_shm(CTRL_KEY, PAGE);
    if (!c) {
        print("[shmrace64] racer: no control page\n");
        sys_exit(1);
    }
    /* Everything this racer touches after 'go' is touched now: a fresh
       page after it would have the kernel evict for the racer's own
       fault, and leave frames free for the region */
    volatile uint8_t stack[3 * PAGE];
    for (int i = 0; i < (int)sizeof(stack); i += 64)
        stack[i] = (uint8_t)i;
    sys_core();
    uint32_t nr = c->nracers;
    __atomic_fetch_add(&c->ready, 1, __ATOMIC_SEQ_CST);

    for (uint32_t r = 0; r < MAXROUND; r++) {
        while (c->go < r + 1 && !c->stop)
            __builtin_ia32_pause();
        if (c->stop)
            break;
        volatile uint32_t *p = sys_shm(KEY0 + (int)r, PAGE);
        if (!p) {
            c->got[r][id] = 2;
            __atomic_fetch_add(&c->arrived[r], 1, __ATOMIC_SEQ_CST);
            __atomic_fetch_add(&c->done[r], 1, __ATOMIC_SEQ_CST);
            continue;
        }
        c->got[r][id] = 1;
        c->addr[r][id] = (uint64_t)(uintptr_t)p;
        p[16 + id] = MARK + id;
        __atomic_fetch_add(&c->arrived[r], 1, __ATOMIC_SEQ_CST);
        uint64_t t0 = sys_ticks();
        while (c->arrived[r] < nr && sys_ticks() - t0 < WAIT_TICKS)
            __builtin_ia32_pause();
        c->timed_out[r][id] = c->arrived[r] < nr;
        uint32_t seen = 0;
        for (uint32_t j = 0; j < nr; j++)
            if (p[16 + j] == MARK + j)
                seen++;
        c->seen[r][id] = seen;
        __atomic_fetch_add(&c->done[r], 1, __ATOMIC_SEQ_CST);
    }
}

static void racer_thread(void *arg)
{
    racer((int)(uintptr_t)arg);
    sys_exit(0);
}

/* Writes into the foreseen address through the kernel until that
   succeeds, or the call it races has returned */
static void toucher(void *arg)
{
    (void)arg;
    volatile uint8_t stack[3 * PAGE];
    for (int i = 0; i < (int)sizeof(stack); i += 64)
        stack[i] = (uint8_t)i;
    __atomic_fetch_add(&c->ready, 1, __ATOMIC_SEQ_CST);
    uint32_t seen = 0;
    while (!c->stop) {
        uint32_t a = c->tgo;
        if (a == seen) {
            __builtin_ia32_pause();
            continue;
        }
        while (!c->tdone) {
            uint32_t before = c->incall;
            if (sys_sysinfo((struct sysinfo64 *)(uintptr_t)c->tpred) == 0) {
                c->tduring = before && c->incall;
                c->tgot = 1;
                break;
            }
        }
        seen = a;
        c->tback = a;
    }
    sys_exit(0);
}

/* Keeping the disk's lock busy: a file-system call holds it with the big
   lock let go and interrupts on, and can be preempted holding it */
static uint8_t bufs[4][32 * 1024];

/* sys_write takes at most a page at a time */
static int write_all(int fd, const void *buf, uint64_t len)
{
    const uint8_t *p = buf;
    while (len) {
        int64_t n = sys_write(fd, p, len);
        if (n <= 0)
            return 0;
        p += n;
        len -= (uint64_t)n;
    }
    return 1;
}

static void busy(void *arg)
{
    int k = (int)(uintptr_t)arg;
    char name[8] = {'b', 'u', 's', 'y', (char)('0' + k), 0};
    uint8_t *b = bufs[k];
    while (!c->stop) {
        int fd = (int)sys_open(name, 1);
        int whole = 0;
        if (fd >= 0) {
            whole = write_all(fd, b, sizeof(bufs[0]));
            sys_close(fd);
        }
        /* counted only when the whole file went out and was synced */
        if (whole && sys_sync() >= 0)
            __atomic_fetch_add(&c->syncs, 1, __ATOMIC_SEQ_CST);
        sys_unlink(name);
        b[0]++;
    }
    sys_exit(0);
}

/* The heap the parent fills, and the highest count of used frames seen:
   "no frame free" */
static uint8_t *heap;
static uint64_t heap_pages, heap_next, top;

/* Touched until no frame is free: a region has to evict */
static void refill(void)
{
    while (heap_next < heap_pages) {
        uint64_t u = used_frames();
        if (u > top) top = u;
        if (u >= top) break;
        heap[heap_next * PAGE] = (uint8_t)(heap_next | 1);
        heap_next++;
    }
}

/* The call an attempt races: a key's region, or a memfd's page */
static uint64_t raced(int key, int mfd)
{
    if (mfd < 0)
        return (uint64_t)(uintptr_t)sys_shm(key, PAGE);
    int64_t r = syscall64_4(SYS64_IPC, 7 /* IPC_MAP */, mfd, 0, PAGE);
    return r > 0 ? (uint64_t)r : 0;
}

/* Each attempt asks for a key (or with 'mem' maps a memfd) at an address
   foreseen at the start of untouched 2 MiB while the toucher writes
   there. 1 when an attempt went wrong. */
static int touches(uint32_t *first, int mem)
{
    int wrong = 0;
    *first = 0;
    for (uint32_t a = 1; a <= TOUCHES; a++) {
        int key = TKEY0 + (a <= TNEW ? (int)a - 1 : 0);
        int mfd = -1;
        if (mem) {
            mfd = sys_memfd();
            if (mfd < 0 || sys_ftruncate(mfd, PAGE) != 0) {
                print("[shmrace64] touch: no memfd of a page\n");
                return 1;
            }
        }
        /* After the memfd's page: the eviction that made room for it
           freed a whole batch, and with frames free the page table the
           call needs would come without a wait - and the race with it */
        refill();
        uint64_t next = (uint64_t)(uintptr_t)sys_mmap(PAGE);
        if (!next) {
            print("[shmrace64] touch: sys_mmap refused\n");
            return 1;
        }
        next += PAGE;
        uint64_t at = (next + HUGE - 1) & ~(uint64_t)(HUGE - 1);
        if (at != next && (uint64_t)(uintptr_t)sys_mmap(at - next) != next) {
            print("[shmrace64] touch: the address could not be foreseen\n");
            return 1;
        }
        c->tpred = at;
        c->tgot = 0;
        c->tduring = 0;
        c->tdone = 0;
        c->tgo = a;
        c->incall = 1;
        uint64_t r = raced(key, mfd);
        c->incall = 0;
        c->tdone = 1;
        uint64_t t0 = sys_ticks();
        while (c->tback != a && sys_ticks() - t0 < WAIT_TICKS)
            sys_sleep(1);
        if (c->tback != a) {
            print("[shmrace64] touch: the toucher never came back\n");
            return 1;
        }

        /* What the toucher wrote, wherever it landed, reads as the
           machine's RAM - never 0 - at the foreseen address */
        int there = c->tgot &&
            ((volatile struct sysinfo64 *)(uintptr_t)at)->ram_kib != 0;
        put("[shmrace64] touch "); num(a);
        put(mem ? " (a memfd): " :
            a <= TNEW ? " (a new key): " : " (the first key): ");
        if (r && r != at) {
            put("the call gave "); num(r); put(", not the foreseen ");
            num(at); put(" - WRONG"); flush();
            wrong = 1;
            if (mfd >= 0)
                sys_close(mfd);
            continue;
        }
        if (!r) {
            /* Refused because the toucher's page was there: the region
               is there all the same, and maps at the next address */
            uint64_t again = raced(key, mfd);
            if (mfd >= 0)
                sys_close(mfd);
            put("the call gave nothing, ");
            put(c->tgot ? (c->tduring ? "the other thread's page came in "
                                        "during it, "
                                      : "the other thread's page came in, ")
                        : "the other thread had no page there, ");
            put(there ? "its write is there" : "its write is LOST");
            put(mem ? (again ? ", the memfd mapped at the next address"
                             : ", NO mapping made")
                    : (again ? ", the key's region was made"
                             : ", NO region made"));
            flush();
            if (!c->tgot || !there || !again)
                wrong = 1;
            else
                (*first)++;
            continue;
        }
        if (mfd >= 0)
            sys_close(mfd);
        put("the call gave the foreseen address, ");
        if (!c->tgot) {
            put("the other thread came after it");
        } else {
            put(c->tduring ? "the other thread's page came in during it, "
                           : "the other thread wrote there, ");
            put(there ? "its write is there" : "its write is LOST");
            if (!there)
                wrong = 1;
        }
        flush();
    }
    return wrong;
}

static int same(const char *a, const char *b)
{
    while (*a && *a == *b) {
        a++;
        b++;
    }
    return *a == *b;
}

void _start(int argc, char **argv)
{
    if (argc > 2 && same(argv[1], "racer")) {
        racer((int)uatoi(argv[2]));
        sys_exit(0);
    }

    uint32_t nr = 3, nbusy = 3, rounds = 3, mib = 48;
    if (argc > 1) nr = (uint32_t)uatoi(argv[1]);
    if (argc > 2) nbusy = (uint32_t)uatoi(argv[2]);
    if (argc > 3) rounds = (uint32_t)uatoi(argv[3]);
    if (argc > 4) mib = (uint32_t)uatoi(argv[4]);
    int mtouch = argc > 5 && same(argv[5], "mtouch");
    int touch = mtouch || (argc > 5 && same(argv[5], "touch"));
    int threads = touch || (argc > 5 && same(argv[5], "threads"));
    if (nr < 2 || nr > MAXR) nr = 3;
    if (nbusy > 4) nbusy = 4;
    /* Processes share their control page through a region of its own,
       which leaves three of the table's four for the rounds */
    uint32_t most = threads ? MAXROUND : MAXROUND - 1;
    if (rounds < 1 || rounds > most) rounds = most;

    c = threads ? &own : sys_shm(CTRL_KEY, PAGE);
    if (!c) {
        print("[shmrace64] no control page\n");
        sys_exit(1);
    }
    c->nracers = nr;

    if (touch)
        nr = 1;                     /* the toucher stands in the racers' place */
    if (touch)
        sys_thread(toucher, 0);
    for (uint32_t i = 0; threads && !touch && i < nr; i++)
        sys_thread(racer_thread, (void *)(uintptr_t)i);
    for (uint32_t i = 0; !threads && i < nr; i++) {
        int64_t pid = sys_fork();
        if (pid == 0) {
            char idt[4] = {(char)('0' + i), 0};
            char *av[4] = {"shmrace64", "racer", idt, 0};
            sys_exec("shmrace64", av);
            sys_exit(1);
        }
    }
    uint64_t t0 = sys_ticks();
    while (c->ready < nr && sys_ticks() - t0 < WAIT_TICKS)
        sys_sleep(5);
    if (c->ready < nr) {
        print("[shmrace64] the racers never stood ready\n");
        c->stop = 1;
        sys_exit(1);
    }
    if (touch) {
        print("[shmrace64] toucher ready\n");
    } else {
        put("[shmrace64] racers ready: "); num(nr);
        put(threads ? " threads" : " processes"); flush();
    }

    for (uint32_t k = 0; k < nbusy; k++)
        for (uint32_t i = 0; i < sizeof(bufs[0]); i++)
            bufs[k][i] = (uint8_t)(i * 7 + k);
    for (uint32_t k = 0; k < nbusy; k++)
        sys_thread(busy, (void *)(uintptr_t)k);

    heap_pages = (uint64_t)mib * 256;
    uint8_t *base = sys_sbrk((int64_t)((heap_pages + 1) * PAGE));
    if (!base) {
        print("[shmrace64] sbrk refused\n");
        c->stop = 1;
        sys_exit(1);
    }
    heap = (uint8_t *)(((uintptr_t)base + PAGE - 1) & ~(uintptr_t)(PAGE - 1));

    /* Touched until the kernel has evicted three times: the highest
       count of used frames seen by then is "no frame free" */
    uint64_t falls = 0, last = used_frames();
    while (falls < 3 && heap_next < heap_pages) {
        heap[heap_next * PAGE] = (uint8_t)(heap_next | 1);
        heap_next++;
        uint64_t u = used_frames();
        if (u > top) top = u;
        if (u + FALL <= last) falls++;
        last = u;
    }
    if (falls < 3) {
        print("[shmrace64] the kernel never evicted\n");
        c->stop = 1;
        sys_exit(1);
    }
    put("[shmrace64] memory full at "); num(top); put(" frames"); flush();

    if (touch) {
        uint32_t first = 0;
        int wrong = touches(&first, mtouch);
        c->stop = 1;
        for (uint32_t i = 0; i < 1 + nbusy; i++) {
            int code;
            sys_wait(&code);
        }
        put("[shmrace64] the busy threads synced "); num(c->syncs);
        put(" times"); flush();
        put("[shmrace64] touch: "); num(first); put(" of "); num(TOUCHES);
        put(" calls found the other thread's page there first"); flush();
        print(wrong ? "[shmrace64] WRONG: a region was mapped over a page "
                      "of the program's\n"
                    : "[shmrace64] no page of the program's was mapped over\n");
        sys_exit(wrong);
    }

    for (uint32_t r = 0; r < rounds; r++) {
        refill();
        c->go = r + 1;
        t0 = sys_ticks();
        while (c->done[r] < nr && sys_ticks() - t0 < 2 * WAIT_TICKS)
            sys_sleep(2);
        if (c->done[r] < nr) {
            put("[shmrace64] round "); num(r);
            put(": TIMED OUT waiting for the racers"); flush();
            c->stop = 1;
            sys_exit(1);
        }
        for (uint32_t i = 0; i < nr; i++) {
            put("[shmrace64] round "); num(r); put(" racer "); num(i);
            put(c->got[r][i] == 1 ? " mapped" : " got NOTHING");
            if (c->timed_out[r][i])
                put(", TIMED OUT waiting for the others");
            put(", saw "); num(c->seen[r][i]); put(" of "); num(nr);
            put(" marks at "); num(c->addr[r][i]);
            flush();
        }
        volatile uint32_t *q = sys_shm(KEY0 + (int)r, PAGE);
        uint32_t inq = 0;
        for (uint32_t j = 0; j < nr; j++)
            if (q && q[16 + j] == MARK + j)
                inq++;
        put("[shmrace64] round "); num(r); put(": the key's region now holds ");
        num(inq); put(" of "); num(nr); put(" marks"); flush();
    }
    c->stop = 1;
    int split = 0;
    for (uint32_t r = 0; r < rounds; r++)
        for (uint32_t i = 0; i < nr; i++)
            if (c->got[r][i] != 1 || c->seen[r][i] != nr || c->timed_out[r][i])
                split = 1;
    /* threads are children to sys_wait as well */
    for (uint32_t i = 0; i < nr + nbusy; i++) {
        int code;
        sys_wait(&code);
    }
    put("[shmrace64] the busy threads synced "); num(c->syncs); put(" times");
    flush();
    print(split ? "[shmrace64] WRONG: racers for one key saw different memory\n"
                : "[shmrace64] every racer saw one region per key\n");
    sys_exit(split);
}
