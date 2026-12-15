/* memrace: threads that take memory, fill it, change what may be done
 * with it and give it back, all at once - and check that every page
 * still holds what its own thread wrote there
 *
 * Java's virtual machine lives like this: a dozen threads, one
 * reserving address space and committing it piece by piece with
 * mmap(MAP_FIXED), others asking malloc for big blocks and giving them
 * back, guard pages made PROT_NONE under every new stack, the
 * collector writing into pages nobody touched before - and every one
 * of them reading what the others wrote. A page that comes to hold
 * another page's words, or loses its own, shows there as a crash far
 * from its cause. Here it shows as the words themselves: each one says
 * which thread wrote it, in which round, on which page and where.
 *
 *   churn     maps a block of 4 KiB to 3 MiB, fills it, closes its
 *             middle (PROT_NONE) and opens it again, checks it, gives
 *             it back - the big ones come back from the holes cleared
 *   reserve   reserves 32 MiB PROT_NONE, commits 64 KiB pieces of it
 *             with MAP_FIXED (zeros, or it is wrong), fills them,
 *             takes pieces back with MAP_FIXED PROT_NONE
 *   pair      two threads fill one fresh block at once, word by word
 *             in turn, so that both fault on the same pages
 *   reader    reads a file with pread into a block and compares it
 *   alloc     keeps a few dozen blocks from malloc, 16 bytes to 1.5 MiB,
 *             filled and checked, freeing and taking them in random
 *             order - musl's groups come and go by mmap and munmap, as
 *             under Java's compilers, whose arenas live so
 *   spawn     starts threads one after another, joined or detached,
 *             each filling and checking a block on its own stack and
 *             ending - their stacks go back and are mapped again
 *   poll      keeps known values in registers, SSE ones too, and
 *             reads a page another thread (arm) keeps closing and
 *             opening, as Java's safepoint poll does: the SIGSEGV
 *             handler waits for the page and returns, and every
 *             register has to come back as it was
 *
 * Every thread also keeps a block from the start and checks it each
 * round: a page of its that changed is somebody else's doing.
 *
 * Usage: memrace [seconds]. Prints one line per wrong word it finds
 * (the first few) and at the end "memrace: N rounds, M words wrong".
 * Built on Linux too, where it has to find nothing.
 */

#define _GNU_SOURCE
#include <fcntl.h>
#include <pthread.h>
#include <sched.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>

#define PAGE      4096UL
#define WORDS     (PAGE / 8)
#define KEEP      (64 * PAGE)
#define RESERVE   (32UL << 20)
#define PIECE     (64UL << 10)
#define PIECES    (RESERVE / PIECE)
#define FILE_LEN  (256UL << 10)
#define REPORTS   12

enum { CHURN, RESERVE_K, PAIR, READER, SPAWN, POLL, ARM, ALLOC, KINDS };
static const char *kind_name[KINDS] = { "churn", "reserve", "pair", "reader",
                                        "spawn", "poll", "arm", "alloc" };

static atomic_long rounds;
static atomic_long wrong;
static atomic_int stop;
static atomic_int reports;

/* The word thread 't' writes in round 'r' at word 'w' of page 'p' of
   a block: everything needed to say where a stray word came from */
static uint64_t word(int t, long r, size_t p, size_t w)
{
    return 0xA500000000000000ULL | ((uint64_t)(t & 0x3F) << 50) |
           ((uint64_t)(r & 0xFFFFF) << 30) | ((uint64_t)(p & 0xFFFFF) << 10) |
           (uint64_t)(w & 0x3FF);
}

static void say_wrong(const char *kind, int t, const char *what,
                      const volatile uint64_t *at, uint64_t want,
                      uint64_t got)
{
    atomic_fetch_add(&wrong, 1);
    if (atomic_fetch_add(&reports, 1) >= REPORTS)
        return;
    if ((got >> 56) == 0xA5)
        printf("memrace: %s %d: %s at %p: want %016llx, found thread %d "
               "round %llu page %llu word %llu\n", kind, t, what,
               (void *)at, (unsigned long long)want, (int)((got >> 50) & 0x3F),
               (unsigned long long)((got >> 30) & 0xFFFFF),
               (unsigned long long)((got >> 10) & 0xFFFFF),
               (unsigned long long)(got & 0x3FF));
    else
        printf("memrace: %s %d: %s at %p: want %016llx, found %016llx\n",
               kind, t, what, (void *)at, (unsigned long long)want,
               (unsigned long long)got);
    fflush(stdout);
}

static void fill(volatile uint64_t *b, size_t pages, int t, long r)
{
    for (size_t p = 0; p < pages; p++)
        for (size_t w = 0; w < WORDS; w++)
            b[p * WORDS + w] = word(t, r, p, w);
}

/* 1 when every word is what fill() wrote */
static int check(const char *kind, int t, const char *what,
                 const volatile uint64_t *b, size_t pages, long r)
{
    int ok = 1;
    for (size_t p = 0; p < pages; p++)
        for (size_t w = 0; w < WORDS; w++) {
            uint64_t want = word(t, r, p, w), got = b[p * WORDS + w];
            if (got != want) {
                say_wrong(kind, t, what, &b[p * WORDS + w], want, got);
                ok = 0;
                break;                  /* one report a page */
            }
        }
    return ok;
}

static int zeros(const char *kind, int t, const char *what,
                 const volatile uint64_t *b, size_t pages)
{
    for (size_t i = 0; i < pages * WORDS; i++)
        if (b[i]) {
            say_wrong(kind, t, what, &b[i], 0, b[i]);
            return 0;
        }
    return 1;
}

struct worker {
    int id, kind;
    pthread_t th;
    uint64_t *keep;
    unsigned seed;
    long seen_gen;                   /* pair: the last block taken */
};

static struct worker workers[20];
static int nworkers;
static uint8_t file_bytes[FILE_LEN];
static char file_name[64];

static unsigned rnd(struct worker *me)
{
    me->seed = me->seed * 1103515245u + 12345u;
    return me->seed >> 8;
}

static void churn(struct worker *me, long r)
{
    size_t pages = 1 + rnd(me) % 768;           /* up to 3 MiB */
    uint64_t *b = mmap(NULL, pages * PAGE, PROT_READ | PROT_WRITE,
                       MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (b == MAP_FAILED)
        return;
    if (!zeros("churn", me->id, "fresh block", b, pages))
        goto out;
    fill(b, pages, me->id, r);
    if (pages >= 3) {
        size_t mid = pages / 3, n = pages / 3;
        mprotect(b + mid * WORDS, n * PAGE, PROT_NONE);
        mprotect(b + mid * WORDS, n * PAGE, PROT_READ | PROT_WRITE);
    }
    check("churn", me->id, "block", b, pages, r);
out:
    munmap(b, pages * PAGE);
}

/* The reservation and which of its pieces are committed, by round */
struct reservation {
    uint64_t *base;
    long round[PIECES];                         /* -1 = not committed */
};

static void reserve_round(struct worker *me, struct reservation *rv, long r)
{
    size_t i = rnd(me) % PIECES;
    uint64_t *piece = rv->base + i * (PIECE / 8);
    size_t pages = PIECE / PAGE;
    if (rv->round[i] < 0) {
        if (mmap(piece, PIECE, PROT_READ | PROT_WRITE,
                 MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0) != piece) {
            printf("memrace: reserve %d: MAP_FIXED commit refused\n", me->id);
            atomic_fetch_add(&wrong, 1);
            atomic_store(&stop, 1);
            return;
        }
        if (zeros("reserve", me->id, "committed piece", piece, pages)) {
            fill(piece, pages, me->id, r);
            rv->round[i] = r;
        }
    } else {
        check("reserve", me->id, "piece", piece, pages, rv->round[i]);
        if (rnd(me) % 2) {
            mmap(piece, PIECE, PROT_NONE,
                 MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED | MAP_NORESERVE, -1, 0);
            rv->round[i] = -1;
        }
    }
    /* now and then all of what is committed */
    if (r % 16 == 0)
        for (size_t k = 0; k < PIECES; k++)
            if (rv->round[k] >= 0)
                check("reserve", me->id, "piece (sweep)",
                      rv->base + k * (PIECE / 8), pages, rv->round[k]);
}

/* A pair: the even one writes the even words of each page, the odd one
   the odd words, both going through the block page by page at once.
   The lead publishes a block by moving 'gen' on; the other takes each
   generation once. */
struct pair_block {
    uint64_t *block;
    size_t pages;
    long round;
    atomic_long gen;
    atomic_int done;
};
static struct pair_block pairs[8];

static void pair_round(struct worker *me, long r)
{
    struct pair_block *pb = &pairs[me->id / 2 % 8];
    int lead = me->id % 2 == 0;
    size_t pages;
    uint64_t *b;
    if (lead) {
        pages = 64 + rnd(me) % 448;
        b = mmap(NULL, pages * PAGE, PROT_READ | PROT_WRITE,
                 MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        if (b == MAP_FAILED)
            return;
        pb->block = b;
        pb->pages = pages;
        pb->round = r;
        atomic_store(&pb->done, 0);
        atomic_fetch_add(&pb->gen, 1);
    } else {
        long g;
        while ((g = atomic_load(&pb->gen)) == me->seen_gen)
            if (atomic_load(&stop))
                return;
        me->seen_gen = g;
        b = pb->block;
        pages = pb->pages;
        r = pb->round;
    }
    for (size_t p = 0; p < pages; p++)
        for (size_t w = lead ? 0 : 1; w < WORDS; w += 2)
            b[p * WORDS + w] = word(me->id & ~1, r, p, w);
    /* after this the other one never touches the block again */
    atomic_fetch_add(&pb->done, 1);
    if (!lead)
        return;
    while (atomic_load(&pb->done) < 2)
        if (atomic_load(&stop))
            return;              /* (left mapped: the other may still write) */
    check("pair", me->id, "shared block", b, pages, r);
    munmap(b, pages * PAGE);
}

static void reader_round(struct worker *me, long r)
{
    (void)r;
    size_t off = (rnd(me) % (FILE_LEN / PAGE)) * PAGE;
    size_t len = FILE_LEN - off;
    if (len > 96 * PAGE)
        len = 96 * PAGE;
    uint8_t *b = malloc(len);
    if (!b)
        return;
    int fd = open(file_name, O_RDONLY);
    if (fd < 0) {
        free(b);
        return;
    }
    ssize_t n = pread(fd, b, len, (off_t)off);
    close(fd);
    if (n != (ssize_t)len) {
        printf("memrace: reader %d: pread gave %ld of %lu\n", me->id,
               (long)n, (unsigned long)len);
        atomic_fetch_add(&wrong, 1);
    } else if (memcmp(b, file_bytes + off, len)) {
        size_t i = 0;
        while (b[i] == file_bytes[off + i])
            i++;
        atomic_fetch_add(&wrong, 1);
        if (atomic_fetch_add(&reports, 1) < REPORTS)
            printf("memrace: reader %d: file byte %lu read as %02x, not %02x\n",
                   me->id, (unsigned long)(off + i), b[i], file_bytes[off + i]);
    }
    free(b);
}

/* --- alloc ------------------------------------------------------------ */

#define LIVE 48

struct alloc_pool {
    uint64_t *p[LIVE];
    size_t words[LIVE];
    long round[LIVE];
};

static size_t alloc_size(struct worker *me)
{
    unsigned k = rnd(me) % 16;
    if (k < 6)
        return 16 + rnd(me) % 4096;                 /* small */
    if (k < 12)
        return 32768;                               /* an arena chunk */
    if (k < 15)
        return 65536 + rnd(me) % (512 << 10);       /* a big one */
    return (1 << 20) + rnd(me) % (512 << 10);       /* over a MiB */
}

static void alloc_round(struct worker *me, struct alloc_pool *ap, long r)
{
    int i = (int)(rnd(me) % LIVE);
    if (ap->p[i]) {
        uint64_t *b = ap->p[i];
        for (size_t w = 0; w < ap->words[i]; w++) {
            uint64_t want = word(me->id, ap->round[i], w / WORDS, w % WORDS);
            if (b[w] != want) {
                say_wrong("alloc", me->id, "malloc block", &b[w], want, b[w]);
                break;
            }
        }
        free(b);
        ap->p[i] = NULL;
    }
    size_t bytes = alloc_size(me);
    uint64_t *b = malloc(bytes);
    if (!b)
        return;
    size_t words = bytes / 8;
    for (size_t w = 0; w < words; w++)
        b[w] = word(me->id, r, w / WORDS, w % WORDS);
    ap->p[i] = b;
    ap->words[i] = words;
    ap->round[i] = r;
}

/* --- spawn ----------------------------------------------------------- */

#define STACK_WORDS 2048                 /* 16 KiB of the thread's stack */

struct child {
    int id;
    long round;
};

static void *child_main(void *arg)
{
    struct child c = *(struct child *)arg;
    free(arg);
    volatile uint64_t local[STACK_WORDS];
    for (size_t i = 0; i < STACK_WORDS; i++)
        local[i] = word(c.id, c.round, i / WORDS, i % WORDS);
    sched_yield();
    for (size_t i = 0; i < STACK_WORDS; i++)
        if (local[i] != word(c.id, c.round, i / WORDS, i % WORDS)) {
            say_wrong("spawn", c.id, "own stack", &local[i],
                      word(c.id, c.round, i / WORDS, i % WORDS), local[i]);
            break;
        }
    uint64_t *b = mmap(NULL, 4 * PAGE, PROT_READ | PROT_WRITE,
                       MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (b != MAP_FAILED) {
        if (zeros("spawn", c.id, "fresh block", b, 4)) {
            fill(b, 4, c.id, c.round);
            sched_yield();
            check("spawn", c.id, "block", b, 4, c.round);
        }
        munmap(b, 4 * PAGE);
    }
    return NULL;
}

static void spawn_round(struct worker *me, long r)
{
    struct child *c = malloc(sizeof *c);
    if (!c)
        return;
    c->id = 32 + (me->id & 31);
    c->round = r;
    pthread_attr_t a;
    pthread_attr_init(&a);
    int detached = r % 2;
    if (detached)
        pthread_attr_setdetachstate(&a, PTHREAD_CREATE_DETACHED);
    pthread_t th;
    if (pthread_create(&th, &a, child_main, c)) {
        free(c);
        pthread_attr_destroy(&a);
        return;
    }
    pthread_attr_destroy(&a);
    if (!detached)
        pthread_join(th, NULL);
    /* A block now, likely where an ended thread's stack was */
    size_t pages = 16 + rnd(me) % 64;
    uint64_t *b = mmap(NULL, pages * PAGE, PROT_READ | PROT_WRITE,
                       MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (b == MAP_FAILED)
        return;
    if (zeros("spawn", me->id, "fresh block", b, pages)) {
        fill(b, pages, me->id, r);
        sched_yield();
        check("spawn", me->id, "block after a thread", b, pages, r);
    }
    munmap(b, pages * PAGE);
}

/* --- poll ------------------------------------------------------------ */

static volatile char *poll_page;
static atomic_int armed;
static atomic_long polls_caught;

static void on_segv(int sig, siginfo_t *si, void *uc)
{
    (void)sig; (void)uc;
    if ((char *)si->si_addr < (char *)poll_page ||
        (char *)si->si_addr >= (char *)poll_page + PAGE) {
        static const char msg[] = "memrace: SIGSEGV away from the poll page\n";
        ssize_t n = write(1, msg, sizeof msg - 1);
        _exit(n > 0 ? 2 : 3);
    }
    atomic_fetch_add(&polls_caught, 1);
    /* The handler's own use of the SSE registers: the kernel has to
       give the interrupted code its own back */
    volatile double d = 1.0;
    for (int i = 0; i < 64; i++)
        d = d * 1.0000001 + (double)i;
    char junk[256];
    memset(junk, 0x5A, sizeof junk);
    __asm__ volatile("" : : "r"(junk) : "memory");
    while (atomic_load(&armed))
        sched_yield();
}

#if defined(__x86_64__)
/* Puts 'in' into xmm0-xmm15, rbx, rbp and r12-r15, reads the page and
   takes them all out again into 'out' */
static void poll_regs(const volatile char *page, const uint64_t in[38],
                      uint64_t out[38])
{
    __asm__ volatile(
        "movdqu   0(%0), %%xmm0\n\t"  "movdqu  16(%0), %%xmm1\n\t"
        "movdqu  32(%0), %%xmm2\n\t"  "movdqu  48(%0), %%xmm3\n\t"
        "movdqu  64(%0), %%xmm4\n\t"  "movdqu  80(%0), %%xmm5\n\t"
        "movdqu  96(%0), %%xmm6\n\t"  "movdqu 112(%0), %%xmm7\n\t"
        "movdqu 128(%0), %%xmm8\n\t"  "movdqu 144(%0), %%xmm9\n\t"
        "movdqu 160(%0), %%xmm10\n\t" "movdqu 176(%0), %%xmm11\n\t"
        "movdqu 192(%0), %%xmm12\n\t" "movdqu 208(%0), %%xmm13\n\t"
        "movdqu 224(%0), %%xmm14\n\t" "movdqu 240(%0), %%xmm15\n\t"
        "pushq %%rbp\n\t"
        "pushq %1\n\t"
        "pushq %2\n\t"
        "movq 256(%0), %%rbx\n\t" "movq 264(%0), %%r12\n\t"
        "movq 272(%0), %%r13\n\t" "movq 280(%0), %%r14\n\t"
        "movq 288(%0), %%r15\n\t" "movq 296(%0), %%rbp\n\t"
        "movq 0(%%rsp), %%rax\n\t"          /* the page */
        "movzbl (%%rax), %%eax\n\t"         /* the poll */
        "movq 8(%%rsp), %%rax\n\t"          /* out */
        "movdqu %%xmm0,    0(%%rax)\n\t"  "movdqu %%xmm1,   16(%%rax)\n\t"
        "movdqu %%xmm2,   32(%%rax)\n\t"  "movdqu %%xmm3,   48(%%rax)\n\t"
        "movdqu %%xmm4,   64(%%rax)\n\t"  "movdqu %%xmm5,   80(%%rax)\n\t"
        "movdqu %%xmm6,   96(%%rax)\n\t"  "movdqu %%xmm7,  112(%%rax)\n\t"
        "movdqu %%xmm8,  128(%%rax)\n\t"  "movdqu %%xmm9,  144(%%rax)\n\t"
        "movdqu %%xmm10, 160(%%rax)\n\t"  "movdqu %%xmm11, 176(%%rax)\n\t"
        "movdqu %%xmm12, 192(%%rax)\n\t"  "movdqu %%xmm13, 208(%%rax)\n\t"
        "movdqu %%xmm14, 224(%%rax)\n\t"  "movdqu %%xmm15, 240(%%rax)\n\t"
        "movq %%rbx, 256(%%rax)\n\t" "movq %%r12, 264(%%rax)\n\t"
        "movq %%r13, 272(%%rax)\n\t" "movq %%r14, 280(%%rax)\n\t"
        "movq %%r15, 288(%%rax)\n\t" "movq %%rbp, 296(%%rax)\n\t"
        "addq $16, %%rsp\n\t"
        "popq %%rbp\n\t"
        :
        : "r"(in), "r"(out), "r"(page)
        : "rax", "rbx", "r12", "r13", "r14", "r15", "memory",
          "xmm0", "xmm1", "xmm2", "xmm3", "xmm4", "xmm5", "xmm6", "xmm7",
          "xmm8", "xmm9", "xmm10", "xmm11", "xmm12", "xmm13", "xmm14",
          "xmm15");
}
#define POLL_WORDS 38
#else
static void poll_regs(const volatile char *page, const uint64_t in[38],
                      uint64_t out[38])
{
    (void)*page;
    memcpy(out, in, 38 * 8);
}
#define POLL_WORDS 38
#endif

static void poll_round(struct worker *me, long r)
{
    uint64_t in[POLL_WORDS], out[POLL_WORDS];
    for (int k = 0; k < 64; k++) {
        for (int i = 0; i < POLL_WORDS; i++)
            in[i] = word(me->id, r, (size_t)k, (size_t)i);
        memset(out, 0, sizeof out);
        poll_regs(poll_page, in, out);
        for (int i = 0; i < POLL_WORDS; i++)
            if (out[i] != in[i]) {
                char what[48];
                snprintf(what, sizeof what, "register %s%d after the poll",
                         i < 32 ? "xmm" : "gpr", i < 32 ? i / 2 : i - 32);
                say_wrong("poll", me->id, what, &out[i], in[i], out[i]);
                break;
            }
    }
}

static void arm_round(struct worker *me, long r)
{
    (void)r;
    atomic_store(&armed, 1);
    mprotect((void *)poll_page, PAGE, PROT_NONE);
    usleep(200 + rnd(me) % 1000);
    mprotect((void *)poll_page, PAGE, PROT_READ);
    atomic_store(&armed, 0);
    usleep(200 + rnd(me) % 1000);
}

static void *run(void *arg)
{
    struct worker *me = arg;
    struct reservation *rv = NULL;
    struct alloc_pool *ap = NULL;
    me->keep = mmap(NULL, KEEP, PROT_READ | PROT_WRITE,
                    MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (me->keep == MAP_FAILED)
        return NULL;
    fill(me->keep, KEEP / PAGE, me->id, 0);
    if (me->kind == ALLOC)
        ap = calloc(1, sizeof(*ap));
    if (me->kind == RESERVE_K) {
        rv = calloc(1, sizeof(*rv));
        rv->base = mmap(NULL, RESERVE, PROT_NONE,
                        MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
        for (size_t k = 0; k < PIECES; k++)
            rv->round[k] = -1;
    }
    for (long r = 1; !atomic_load(&stop); r++) {
        switch (me->kind) {
        case CHURN:     churn(me, r); break;
        case RESERVE_K: reserve_round(me, rv, r); break;
        case PAIR:      pair_round(me, r); break;
        case READER:    reader_round(me, r); break;
        case SPAWN:     spawn_round(me, r); break;
        case POLL:      poll_round(me, r); break;
        case ARM:       arm_round(me, r); break;
        case ALLOC:     alloc_round(me, ap, r); break;
        }
        check(kind_name[me->kind], me->id, "kept block", me->keep,
              KEEP / PAGE, 0);
        atomic_fetch_add(&rounds, 1);
    }
    return NULL;
}

int main(int argc, char **argv)
{
    int seconds = argc > 1 ? atoi(argv[1]) : 20;
    setvbuf(stdout, NULL, _IOLBF, 0);

    /* The file the readers compare with */
    snprintf(file_name, sizeof file_name, "/tmp/memrace.%d", (int)getpid());
    for (size_t i = 0; i < FILE_LEN; i++)
        file_bytes[i] = (uint8_t)(i * 131 + (i >> 12) * 7 + 1);
    int fd = open(file_name, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd < 0 || write(fd, file_bytes, FILE_LEN) != (ssize_t)FILE_LEN) {
        printf("memrace: cannot write %s\n", file_name);
        return 1;
    }
    close(fd);

    /* The page the poll threads read and the arm thread closes */
    poll_page = mmap(NULL, PAGE, PROT_READ | PROT_WRITE,
                     MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (poll_page == MAP_FAILED) {
        printf("memrace: no poll page\n");
        return 1;
    }
    struct sigaction sa;
    memset(&sa, 0, sizeof sa);
    sa.sa_sigaction = on_segv;
    sa.sa_flags = SA_SIGINFO;
    sigaction(SIGSEGV, &sa, NULL);

    static const int plan[] = { CHURN, CHURN, CHURN, RESERVE_K, RESERVE_K,
                                PAIR, PAIR, PAIR, PAIR, READER,
                                SPAWN, SPAWN, POLL, POLL, ARM,
                                ALLOC, ALLOC, ALLOC };
    nworkers = (int)(sizeof plan / sizeof plan[0]);
    for (int i = 0; i < nworkers; i++) {
        /* pairs go by id, 6 with 7 and 8 with 9: from the sixth on,
           one more than the index */
        workers[i].id = i < 5 ? i : i + 1;
        workers[i].kind = plan[i];
        workers[i].seed = 7919u * (unsigned)(i + 1);
    }
    for (int i = 0; i < nworkers; i++)
        pthread_create(&workers[i].th, NULL, run, &workers[i]);

    struct timespec t0, t;
    clock_gettime(CLOCK_MONOTONIC, &t0);
    do {
        usleep(100000);
        clock_gettime(CLOCK_MONOTONIC, &t);
    } while (t.tv_sec - t0.tv_sec < seconds && !atomic_load(&stop));
    atomic_store(&stop, 1);
    for (int i = 0; i < nworkers; i++)
        pthread_join(workers[i].th, NULL);
    unlink(file_name);
    printf("memrace: %ld rounds, %ld polls caught, %ld words wrong\n",
           atomic_load(&rounds), atomic_load(&polls_caught),
           atomic_load(&wrong));
    return atomic_load(&wrong) ? 1 : 0;
}
