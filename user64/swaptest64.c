/* swaptest64 - swapping pages out to disk as seen from a program
 *
 * It takes more memory than the machine has RAM and writes into it a
 * pattern that depends on the page number. Along the way the kernel has
 * to throw some of the pages out to disk. Then the program reads
 * everything back: every page that went out to disk comes back on the
 * first touch - and has to come back with exactly the same contents.
 *
 * The program knows nothing about swapping and that is exactly the
 * point: to it, memory is simply memory. It checks itself - if even one
 * byte came back different, it ends with an error rather than a message
 * somebody would have to read.
 *
 * Holding is the other half: the memory filled, every word of it, and
 * then left alone - its pages lie in the swap file while something
 * else happens to the machine (t_swapinstall: the disk the file is on
 * erased by the installer, or the block layer pointed at another
 * disk) - and read back only once a file of the test's choosing
 * appears. A byte per page is enough to see a page that never came
 * back; a page that came back from the wrong sectors is caught only
 * by looking at all of it.
 *
 * And forking: a child gets its parent's memory as it is at the
 * fork, the pages lying in the swap file included. Those have no
 * frame to share the way the rest is shared, and a page the copy of
 * the tables passed over came back in the child as a fresh one, full
 * of zeros. Both read all of it back - the child first, then the
 * parent, whose copy the child's reading must not have touched.
 *
 * Usage: run swaptest64 [MiB] (14 by default).
 *        runw swaptest64 <MiB> hold <file>
 *        run swaptest64 <MiB> fork
 */

#include "usys64.h"

#define PAGE_MARK 4096
#define WORDS (PAGE_MARK / 8)

static char out[160];

static void report(const char *who, const char *a, uint64_t v, const char *b)
{
    int n = 0;
    while (*who && n < 60)
        out[n++] = *who++;
    while (*a)
        out[n++] = *a++;
    char tmp[24];
    utoa(v, tmp);
    for (int i = 0; tmp[i]; i++)
        out[n++] = tmp[i];
    while (*b && n < (int)sizeof(out) - 1)
        out[n++] = *b++;
    out[n] = '\0';
    print(out);
}

static unsigned char tag(uint64_t page)
{
    return (unsigned char)(page * 7 + 13);
}

/* Every word different from every other, and none of them zero: the
   sectors a freshly made file system leaves empty read as zeros */
static uint64_t word(uint64_t page, uint64_t w)
{
    return (page * 0x9E3779B97F4A7C15ULL) ^ (w * 0xD1B54A32D192ED03ULL) ^
           0x5357415054455354ULL;
}

static int same(const char *a, const char *b)
{
    while (*a && *a == *b) {
        a++;
        b++;
    }
    return *a == *b;
}

/* Pages whose words differ from the pattern; the first in 'first' */
static uint64_t wrong(const uint64_t *p, uint64_t pages, uint64_t *first)
{
    uint64_t bad = 0;
    for (uint64_t i = 0; i < pages; i++) {
        for (uint64_t w = 0; w < WORDS; w++) {
            if (p[i * WORDS + w] != word(i, w)) {
                if (!bad)
                    *first = i;
                bad++;
                break;
            }
        }
    }
    return bad;
}

static int verdict(const char *who, const uint64_t *p, uint64_t pages)
{
    uint64_t first = 0;
    uint64_t bad = wrong(p, pages, &first);
    if (bad) {
        report(who, "WRONG: pages with the wrong content ", bad, "");
        report("", ", the first of them page ", first, "\n");
        return 1;
    }
    report(who, "all ", pages, " pages came back whole\n");
    return 0;
}

static int hold(uint64_t mib, const char *file)
{
    /* "[swaptest64 <file>] ": the test holds two at once */
    char who[48];
    int n = 0;
    for (const char *s = "[swaptest64 "; *s; s++)
        who[n++] = *s;
    for (const char *s = file; *s && n < (int)sizeof(who) - 3; s++)
        who[n++] = *s;
    who[n++] = ']';
    who[n++] = ' ';
    who[n] = '\0';

    uint64_t pages = mib * 1024u * 1024u / PAGE_MARK;
    uint64_t *p = sys_sbrk((int64_t)((pages + 1) * PAGE_MARK));
    if (!p) {
        report(who, "sbrk refused ", mib, " MiB\n");
        return 1;
    }
    p = (uint64_t *)(((uintptr_t)p + PAGE_MARK - 1) &
                     ~(uintptr_t)(PAGE_MARK - 1));

    for (uint64_t i = 0; i < pages; i++)
        for (uint64_t w = 0; w < WORDS; w++)
            p[i * WORDS + w] = word(i, w);
    report(who, "holding ", mib, " MiB\n");

    /* Not one of the pages is touched while waiting: the kernel takes
       the ones nobody uses, and these are to be on the disk when the
       file comes */
    struct stat64k st;
    while (sys_stat(file, &st) != 0)
        sys_sleep(200);

    print(who);
    print("reading it back\n");
    return verdict(who, p, pages);
}

static int forked(uint64_t mib)
{
    uint64_t pages = mib * 1024u * 1024u / PAGE_MARK;
    uint64_t *p = sys_sbrk((int64_t)((pages + 1) * PAGE_MARK));
    if (!p) {
        report("[swaptest64] ", "sbrk refused ", mib, " MiB\n");
        return 1;
    }
    p = (uint64_t *)(((uintptr_t)p + PAGE_MARK - 1) &
                     ~(uintptr_t)(PAGE_MARK - 1));
    for (uint64_t i = 0; i < pages; i++)
        for (uint64_t w = 0; w < WORDS; w++)
            p[i * WORDS + w] = word(i, w);

    /* The first pages written went out to make room for the last: they
       lie in the swap file now, and nothing touches them before the
       fork */
    report("[swaptest64] ", "forking with ", mib, " MiB\n");
    int64_t child = sys_fork();
    if (child < 0) {
        print("[swaptest64] fork refused\n");
        return 1;
    }
    if (child == 0)
        sys_exit(verdict("[swaptest64 child] ", p, pages));

    int code = -1;
    if (sys_wait(&code) != child) {
        print("[swaptest64] the child was not waited for\n");
        return 1;
    }
    if (code < 0)
        print("[swaptest64] the child was killed\n");
    else
        report("[swaptest64] ", "the child ended with code ", (uint64_t)code,
               "\n");
    return verdict("[swaptest64 parent] ", p, pages) || code != 0;
}

void _start(int argc, char **argv)
{
    uint64_t mib = 14;
    if (argc > 1) {
        int64_t v = uatoi(argv[1]);
        if (v > 0)
            mib = (uint64_t)v;
    }
    if (argc > 3 && same(argv[2], "hold"))
        sys_exit(hold(mib, argv[3]));
    if (argc > 2 && same(argv[2], "fork"))
        sys_exit(forked(mib));

    uint64_t nbytes = mib * 1024u * 1024u;
    uint64_t pages = nbytes / PAGE_MARK;

    unsigned char *p = sys_sbrk((int64_t)nbytes);
    if (!p) {
        print("[swaptest64] sbrk refused\n");
        sys_exit(1);
    }
    p = (unsigned char *)(((uintptr_t)p + PAGE_MARK - 1) & ~(uintptr_t)(PAGE_MARK - 1));

    report("", "[swaptest64] writing ", mib, " MiB\n");
    for (uint64_t i = 0; i < pages; i++)
        p[i * PAGE_MARK] = tag(i);

    print("[swaptest64] reading it back\n");
    uint64_t bad = 0;
    for (uint64_t i = 0; i < pages; i++)
        if (p[i * PAGE_MARK] != tag(i))
            bad++;

    if (bad) {
        report("", "[swaptest64] WRONG: pages with the wrong content ", bad, "\n");
        sys_exit(1);
    }
    report("", "[swaptest64] all ", pages, " pages came back whole\n");
    sys_exit(0);
}
