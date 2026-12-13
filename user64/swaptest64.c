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
 * room. Then each reads all of its memory back. And the parent first,
 * before the child has run at all: the fork made the child's space, but
 * the kernel named it the child's only when the child first ran, so the
 * eviction found one owner of two for every page left shared and took
 * none - the parent's first frames after the fork could come only from
 * free memory, and here its memfd was refused.
 *
 * Usage: run swaptest64 [MiB] (14 by default).
 *        runw swaptest64 <MiB> hold <file>
 *        run swaptest64 <MiB> fork
 *        run swaptest64 <MiB> cowfull
 *        run swaptest64 <MiB> cowfirst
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

/* HOARD_OVER pages more than are free now, in whole steps */
static uint64_t hoard_want(void)
{
    return (free_frames() + HOARD_OVER + HOARD_STEP - 1) / HOARD_STEP *
           HOARD_STEP;
}

/* "<who>held <got> of the <want> pages asked for, ..." in one write:
   the other side of a fork may be printing too, and a line written in
   pieces comes out with its lines in between */
static void say_held(const char *who, uint64_t got, uint64_t want)
{
    char line[160];
    int n = 0;
    const char *parts[3] = { "held ", " of the ", " pages asked for, " };
    uint64_t nums[3] = { got, want, HOARD_OVER };
    while (*who && n < 60)
        line[n++] = *who++;
    for (int k = 0; k < 3; k++) {
        for (const char *t = parts[k]; *t; t++)
            line[n++] = *t;
        char tmp[24];
        utoa(nums[k], tmp);
        for (int i = 0; tmp[i]; i++)
            line[n++] = tmp[i];
    }
    for (const char *t = " more than were free\n"; *t; t++)
        line[n++] = *t;
    line[n] = '\0';
    print(line);
}

/* Frames held where nothing evicts them: a memfd grown a few pages at
   a time, up to 'want' or until the kernel has no frame to give.
   Reports how far it got. */
static int hoard_into(const char *who, int fd, uint64_t want)
{
    uint64_t got = 0;
    while (fd >= 0 && got < want &&
           sys_ftruncate(fd, (got + HOARD_STEP) * PAGE_MARK) == 0)
        got += HOARD_STEP;
    say_held(who, got, want);
    return got == want ? 0 : 1;
}

static int hoard(const char *who, int *fd)
{
    uint64_t want = hoard_want();
    *fd = sys_memfd();
    return hoard_into(who, *fd, want);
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

/* Frames the fork itself takes before the parent asks for any: the
   child's page tables, its kernel stack, the rest of a new task */
#define FORK_ROOM 64
#define COWFIRST_TRIES 5

/* Whether the child has run: its first act is to empty a memfd of one
   page that both of them hold */
static int child_ran(int mark)
{
    struct fdinfo64 fi;
    return sys_fdinfo(mark, &fi) != 0 || fi.size == 0;
}

/* One fork with the parent first. Returns 0 when the parent came first
   and held all it asked for, 1 when the try went wrong, 2 when the
   child ran before the parent's first call that had to evict and the
   try shows nothing. */
static int cowfirst_try(uint64_t *p, uint64_t pages, uint64_t mib, int n)
{
    /* The rest of memory where nothing evicts it, short of the room
       the fork needs: only the shared pages can make more */
    int full = sys_memfd();
    uint64_t free = free_frames();
    if (full < 0 || free <= FORK_ROOM ||
        sys_ftruncate(full, (free - FORK_ROOM) * PAGE_MARK) != 0) {
        report("[swaptest64] ", "try ", (uint64_t)n,
               " could not be made: memory could not be filled\n");
        return 1;
    }
    int mark = sys_memfd();
    int fd = sys_memfd();
    if (mark < 0 || fd < 0 || sys_ftruncate(mark, PAGE_MARK) != 0) {
        report("[swaptest64] ", "try ", (uint64_t)n,
               " could not be made: no memfd\n");
        return 1;
    }
    uint64_t want = hoard_want();

    report("[swaptest64] ", "forking with ", mib, " MiB shared, try ");
    report("", "", (uint64_t)n, "\n");
    uint64_t tick = sys_ticks();
    while (sys_ticks() == tick)
        ;
    int64_t child = sys_fork();
    if (child < 0) {
        report("[swaptest64] ", "try ", (uint64_t)n,
               " could not be made: fork refused\n");
        return 1;
    }
    if (child == 0) {
        sys_ftruncate(mark, 0);
        sys_exit(verdict("[swaptest64 child] ", p, pages));
    }

    /* The mark is read before every call up to the first one that
       starts with fewer frames free than it takes, or is refused: what
       counts is whether the child had run before the parent needed an
       eviction. A call runs with interrupts off and the eviction polls
       the disk, so the child can run only at a call's return, on a
       tick that came during it - as it does after the long calls that
       evict, which is no longer the case being tested. A call that
       evicted with a few frames still free (the kernel's own heap
       took one) is read past: the next reading then finds the child
       run, and the try counts for nothing rather than for a pass. */
    uint64_t got = 0;
    int early = 1, refused = 0;
    while (got < want) {
        int last = free_frames() < HOARD_STEP;
        early = child_ran(mark);
        if (sys_ftruncate(fd, (got + HOARD_STEP) * PAGE_MARK) != 0) {
            refused = 1;
            break;
        }
        got += HOARD_STEP;
        if (last)
            break;
    }
    /* Not after a refusal: the child may have run at its return, and
       the next call would find both owners even on the old kernel */
    while (!refused && got < want &&
           sys_ftruncate(fd, (got + HOARD_STEP) * PAGE_MARK) == 0)
        got += HOARD_STEP;
    say_held("[swaptest64 parent] ", got, want);
    print(early ? "[swaptest64 parent] the child had run before memory "
                  "ran out\n"
                : "[swaptest64 parent] the child had not run yet when "
                  "memory ran out\n");
    int bad = verdict("[swaptest64 parent] ", p, pages);
    sys_close(fd);
    sys_close(full);
    int code = -1;
    if (sys_wait(&code) != child) {
        print("[swaptest64] the child was not waited for\n");
        return 1;
    }
    sys_close(mark);
    if (code < 0)
        print("[swaptest64] the child was killed\n");
    else
        report("[swaptest64] ", "the child ended with code ", (uint64_t)code,
               "\n");
    /* Short with the child run first is wrong as well: then the old
       kernel too finds both owners of every shared page */
    if (got != want) {
        report("[swaptest64] ", "the parent did NOT hold all it asked for "
               "in try ", (uint64_t)n,
               early ? ", the child having run first\n"
                     : ", before the child had run\n");
        return 1;
    }
    if (bad || code != 0)
        return 1;
    if (early) {
        report("[swaptest64] ", "the child ran first in try ", (uint64_t)n,
               ", which shows nothing\n");
        return 2;
    }
    report("[swaptest64] ", "the parent came first in try ", (uint64_t)n,
           " and held all it asked for\n");
    return 0;
}

/* The parent first, before the child has run at all. That needs a fork
   that does not outlast a tick: a system call runs with interrupts off,
   a tick that came during it is taken on the way out, and the scheduler
   then gives the processor to the next task in line - the child, just
   put there. A fork of all of memory takes longer than a tick, so the
   child ran first, every time, and the shared pages had both owners
   named before the parent wanted a frame. So memory is filled by a
   memfd the fork does not copy, what the fork leaves shared is 'mib'
   MiB, the fork comes right after a tick, and the parent's first calls
   after it ask for more frames than are free. A try the child got into
   first anyway shows nothing, and another one is made. */
static int cowfirst(uint64_t mib)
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

    for (int n = 1; n <= COWFIRST_TRIES; n++) {
        int r = cowfirst_try(p, pages, mib, n);
        if (r != 2)
            return r;
    }
    report("[swaptest64] ", "the child ran first in all ", COWFIRST_TRIES,
           " tries\n");
    return 1;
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
    if (argc > 2 && same(argv[2], "cowfirst"))
        sys_exit(cowfirst(mib));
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
