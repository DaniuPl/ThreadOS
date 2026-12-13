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
 * And the last frame: a page whose 2 MiB has never been touched needs
 * two frames, one for itself and one for the table that describes the
 * 2 MiB. With exactly one frame free, the page fault served without
 * the big lock took that one for the page and found none for the
 * table, gave the page's back as if another core had got there first,
 * and the program touched the page again - forever, the machine at
 * full load and silent. The program makes that moment again and
 * again: where memory ends it learns from the kernel's count of used
 * frames, the most it saw before the count fell, and it touches pages
 * until one frame is left, then the first page of a 2 MiB nobody has
 * touched. A touch counts when it made the kernel evict: the frame
 * really was the last.
 *
 * And giving memory back: a heap shrunk while pages of it lay in the
 * swap file. The heap's end moved down over them and only the pages
 * in memory went: those on the disk kept their entries and their
 * slots, so the heap grown again gave back what had been written
 * there before instead of zeros, and the swap file held the pages
 * until the program ended. The program fills more than memory holds,
 * gives all of it back, waits while the test looks at the swap file,
 * then grows the heap again and reads it.
 *
 * And forking with memory full: after the fork every page of the two is
 * shared, to be copied on the first write, and such pages were passed
 * over by the eviction - with nothing else in memory, the first page
 * either of them needed came from nowhere and the program was killed.
 * The child, then the parent once the child has gone (its pages still
 * marked, though alone now), takes more frames than are free into a
 * memfd, where nothing can evict them: only the shared pages can make
 * room. Then each reads all of its memory back.
 *
 * Usage: run swaptest64 [MiB] (14 by default).
 *        runw swaptest64 <MiB> hold <file>
 *        run swaptest64 <MiB> fork
 *        run swaptest64 <MiB> cowfull
 *        run swaptest64 <MiB> edge
 *        runw swaptest64 <MiB> shrink <file>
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

#define HOARD_OVER 256          /* pages beyond the free ones */
#define HOARD_STEP 16

static uint64_t free_frames(void)
{
    struct sysinfo64 si;
    if (sys_sysinfo(&si) != 0 || si.ram_kib < si.used_kib)
        return 0;
    return (si.ram_kib - si.used_kib) / 4;
}

/* Frames held where nothing evicts them: a memfd grown a few pages at
   a time, up to HOARD_OVER pages more than are free now or until the
   kernel has no frame to give. Reports how far it got. */
static int hoard(const char *who, int *fd)
{
    uint64_t want = (free_frames() + HOARD_OVER + HOARD_STEP - 1) /
                    HOARD_STEP * HOARD_STEP;
    uint64_t got = 0;
    *fd = sys_memfd();
    while (*fd >= 0 && got < want &&
           sys_ftruncate(*fd, (got + HOARD_STEP) * PAGE_MARK) == 0)
        got += HOARD_STEP;
    report(who, "held ", got, "");
    report("", " of the ", want, "");
    report("", " pages asked for, ", HOARD_OVER, " more than were free\n");
    return got == want ? 0 : 1;
}

static int cowfull(uint64_t mib)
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

    report("[swaptest64] ", "forking with ", mib, " MiB\n");
    int64_t child = sys_fork();
    if (child < 0) {
        print("[swaptest64] fork refused\n");
        return 1;
    }
    int fd;
    if (child == 0) {
        int held = hoard("[swaptest64 child] ", &fd);
        sys_exit(verdict("[swaptest64 child] ", p, pages) || held);
    }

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
    int held = hoard("[swaptest64 parent] ", &fd);
    int bad = verdict("[swaptest64 parent] ", p, pages);
    if (fd >= 0)
        sys_close(fd);
    return bad || held || code != 0;
}

#define REGION (2u * 1024 * 1024)
#define EDGES 16
#define FALL 4

/* Frames in use on the whole machine, the kernel's own included: the
   count the kernel allocates against */
static uint64_t used_frames(void)
{
    struct sysinfo64 si;
    if (sys_sysinfo(&si) != 0)
        return 0;
    return si.used_kib / 4;
}

static int edge(uint64_t mib)
{
    /* 'mib' of pages touched in order, then EDGES 2 MiB of which only
       the first page is touched, each one alone in its table */
    uint64_t dense = mib * 1024u * 1024u / PAGE_MARK;
    uint64_t bytes = mib * 1024u * 1024u + (uint64_t)(EDGES + 2) * REGION;
    unsigned char *base = sys_sbrk((int64_t)bytes);
    if (!base) {
        print("[swaptest64] sbrk refused\n");
        return 1;
    }
    unsigned char *p = (unsigned char *)(((uintptr_t)base + PAGE_MARK - 1) &
                                         ~(uintptr_t)(PAGE_MARK - 1));
    unsigned char *far = (unsigned char *)
        (((uintptr_t)(p + dense * PAGE_MARK) + REGION - 1) &
         ~(uintptr_t)(REGION - 1));

    /* Where memory ends: the count rises a frame a touch until the
       kernel has none left, and falls when it evicts - by a batch of
       pages, not the odd frame the kernel lets go of on its own. The
       most seen before three falls is all there is. */
    uint64_t top = 0, next = 0, falls = 0, last = used_frames();
    while (falls < 3 && next < dense) {
        p[next * PAGE_MARK] = tag(next);
        next++;
        uint64_t u = used_frames();
        if (u > top)
            top = u;
        if (u + FALL <= last)
            falls++;
        last = u;
    }
    if (falls < 3) {
        report("", "[swaptest64] the kernel never evicted in ", mib,
               " MiB\n");
        return 1;
    }

    uint64_t tried = 0, edges = 0;
    while (tried < EDGES && next < dense) {
        uint64_t u = used_frames();
        if (u > top)
            top = u;
        if (top - u != 1) {
            /* Not there yet - or past it, and this page brings the
               eviction */
            p[next * PAGE_MARK] = tag(next);
            next++;
            continue;
        }
        far[tried * REGION] = tag(dense + tried);
        tried++;
        if (used_frames() + FALL <= u)
            edges++;
    }

    print("[swaptest64] reading it back\n");
    uint64_t bad = 0;
    for (uint64_t i = 0; i < next; i++)
        if (p[i * PAGE_MARK] != tag(i))
            bad++;
    for (uint64_t r = 0; r < tried; r++)
        if (far[r * REGION] != tag(dense + r))
            bad++;
    if (bad) {
        report("", "[swaptest64] WRONG: pages with the wrong content ", bad,
               "\n");
        return 1;
    }
    report("", "[swaptest64] edge: ", edges, "");
    report("", " of ", tried, " new tables with one frame left, ");
    report("", "all ", next + tried, " pages came back whole\n");
    return 0;
}

static int shrink(uint64_t mib, const char *file)
{
    uint64_t pages = mib * 1024u * 1024u / PAGE_MARK;
    int64_t bytes = (int64_t)((pages + 1) * PAGE_MARK);
    unsigned char *base = sys_sbrk(bytes);
    if (!base) {
        print("[swaptest64] sbrk refused\n");
        return 1;
    }
    unsigned char *p = (unsigned char *)(((uintptr_t)base + PAGE_MARK - 1) &
                                         ~(uintptr_t)(PAGE_MARK - 1));
    /* Never zero, so a page that comes back with it is told from a
       fresh one */
    for (uint64_t i = 0; i < pages; i++)
        p[i * PAGE_MARK] = tag(i) | 1;
    if (!sys_sbrk(-bytes)) {
        print("[swaptest64] the heap would not shrink\n");
        return 1;
    }
    report("", "[swaptest64] gave back ", mib, " MiB\n");

    struct stat64k st;
    while (sys_stat(file, &st) != 0)
        sys_sleep(200);

    if (sys_sbrk(bytes) != base) {
        print("[swaptest64] the heap grew somewhere else\n");
        return 1;
    }
    uint64_t stale = 0;
    for (uint64_t i = 0; i < pages; i++)
        if (p[i * PAGE_MARK] != 0)
            stale++;
    if (stale) {
        report("", "[swaptest64] WRONG: grown again, ", stale,
               " pages read what was written there before\n");
        return 1;
    }
    report("", "[swaptest64] grown again, all ", pages,
           " pages read as zeros\n");
    return 0;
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
    if (argc > 2 && same(argv[2], "cowfull"))
        sys_exit(cowfull(mib));
    if (argc > 2 && same(argv[2], "edge"))
        sys_exit(edge(mib));
    if (argc > 3 && same(argv[2], "shrink"))
        sys_exit(shrink(mib, argv[3]));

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
