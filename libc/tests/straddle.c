/* straddle: code rewritten where an instruction crosses a page boundary
 *
 * A JIT rewrites the operands of instructions it has already run: HotSpot
 * the address of an object a method embeds, once the GC has moved the
 * object; the target of a call, once it is resolved. QEMU's TCG (8.2.2,
 * the release ThreadOS is tested on) translates an instruction that
 * begins on one page and ends on the next, and a store that reaches only
 * the second page leaves that translation in place: the processor goes
 * on with the old operand. A store into the first page is noticed.
 * apps/java/patches/qemu-code-patching.patch has HotSpot follow every
 * store into its code with one into the byte before the page (or-ed with
 * zero, which changes nothing), and this is that, alone.
 *
 * It writes `movabs $imm, %rax; ret` so that the instruction's first byte
 * - or its first two - is the last of a page and the immediate lies on
 * the next, runs it, writes another immediate and runs it again, round
 * after round, and says how often the old immediate came back:
 *
 *   with the byte before the page touched after each store, as the patch
 *   does: never - from this thread, and from another one while this one
 *   waits, as a GC thread rewrites code while the program's are stopped
 *
 *   an instruction wholly on one page: never
 *
 *   without the touch: on QEMU's TCG nearly always, on a processor never -
 *   the machine's own, so on a line of its own starting with '~'
 */

#define _GNU_SOURCE
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>

#define ROUNDS 200
#define PAGE 4096

typedef uint64_t (*fn_t)(void);

static uint8_t *page2;            /* the second page's first byte */
static volatile uint64_t *imm;    /* where the immediate lies */

/* The store HotSpot follows its own with: an atomic or of zero, so a
   change another thread made to that byte at the same time stays */
static void touch_page_before(void)
{
    __asm__ volatile("lock; orb $0, %0"
                     : "+m"(*(volatile uint8_t *)(page2 - 1)) : : "memory");
}

/* `movabs $0, %rax; ret` with `split` of its bytes on the first page */
static fn_t place(int split)
{
    static const uint8_t movabs[2] = {0x48, 0xb8};
    uint8_t *at = page2 - split;
    memset(page2 - 64, 0x90, 128);            /* nops round it */
    memcpy(at, movabs, 2);
    memset(at + 2, 0, 8);
    at[10] = 0xc3;                             /* ret */
    imm = (volatile uint64_t *)(at + 2);
    return (fn_t)at;
}

static void store(uint64_t v, int touch)
{
    memcpy((void *)imm, &v, 8);
    if (touch)
        touch_page_before();
}

/* The other thread's half: stores what it is given, when it is given */
static volatile uint64_t want;
static volatile int turn, stop, writer_touches;

static void *writer(void *arg)
{
    (void)arg;
    for (;;) {
        while (turn != 1 && !stop)
            ;
        if (stop)
            return 0;
        store(want, writer_touches);
        __sync_synchronize();
        turn = 2;
    }
}

/* How many of ROUNDS rounds ran the immediate of the round before */
static int rounds(int split, int touch, int threaded)
{
    fn_t f = place(split);
    pthread_t t;
    if (threaded) {
        stop = 0;
        turn = 0;
        writer_touches = touch;
        pthread_create(&t, 0, writer, 0);
    }
    int old = 0;
    for (int r = 0; r < ROUNDS; r++) {
        uint64_t v = 0x5a5a000000000000ull + (uint64_t)r * 0x10001ull + 1;
        if (threaded) {
            want = v;
            __sync_synchronize();
            turn = 1;
            while (turn != 2)
                ;
            turn = 0;
        } else {
            store(v, touch);
        }
        uint64_t got = 0;
        for (int k = 0; k < 20; k++)          /* translated, and chained */
            got = f();
        if (got != v)
            old++;
    }
    if (threaded) {
        stop = 1;
        pthread_join(t, 0);
    }
    return old;
}

int main(void)
{
#if defined(__x86_64__)
    uint8_t *m = mmap(0, 2 * PAGE, PROT_READ | PROT_WRITE | PROT_EXEC,
                      MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (m == MAP_FAILED) {
        printf("straddle: no executable memory\n");
        return 1;
    }
    page2 = m + PAGE;
    setvbuf(stdout, 0, _IOLBF, 0);
    printf("straddle: first byte on the page before, touched: %d of %d old\n",
           rounds(1, 1, 0), ROUNDS);
    printf("straddle: first two bytes on the page before, touched: %d of %d old\n",
           rounds(2, 1, 0), ROUNDS);
    printf("straddle: stored and touched by another thread: %d of %d old\n",
           rounds(1, 1, 1), ROUNDS);
    printf("straddle: wholly on the second page, not touched: %d of %d old\n",
           rounds(0, 0, 0), ROUNDS);
    printf("straddle: wholly on the first page, not touched: %d of %d old\n",
           rounds(11, 0, 0), ROUNDS);
    printf("~ straddle: first byte on the page before, not touched: %d of %d old\n",
           rounds(1, 0, 0), ROUNDS);
    printf("~ straddle: stored by another thread, not touched: %d of %d old\n",
           rounds(1, 0, 1), ROUNDS);
    return 0;
#else
    printf("straddle: x86 only\n");
    return 0;
#endif
}
