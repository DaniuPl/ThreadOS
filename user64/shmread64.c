/* shmread64 - the shared memory reader
 *
 * It maps the same region (key 42) as shmwrite64 and prints the value
 * ANOTHER process wrote there, and the word the writer writes after its
 * fork. Then it writes back into the same place, so that it can be seen
 * the road goes both ways.
 *
 * 'shmread64 sizes' asks for regions by sizes they do not have: more
 * pages of key 42 than its one, and four gigabytes and a page, a size
 * whose bytes do not fit 32 bits. Each call must be refused - a mapping
 * longer than its region goes on into frames that are someone else's -
 * and a region asked for properly afterwards must be whole.
 *
 * 'shmread64 owners' maps a one-page region more times than a frame's
 * count of owners once held, writes a mark into it and ends; every
 * mapping gives its owner back as the program ends, and the region's
 * own must stay. 'shmread64 owners check', after other programs have
 * taken every free frame, looks for the mark.
 */

#include "usys64.h"

#define KEY  42
#define PATTERN 12345

static char out[192];

static void report(const char *a, uint64_t v)
{
    int n = 0;
    while (*a)
        out[n++] = *a++;
    char tmp[24];
    utoa(v, tmp);
    for (int i = 0; tmp[i]; i++)
        out[n++] = tmp[i];
    out[n++] = '\n';
    out[n] = '\0';
    print(out);
}

static int same(const char *a, const char *b)
{
    while (*a && *a == *b)
        a++, b++;
    return *a == *b;
}

#define PAGE 4096
#define SIZED_KEY 4242
#define SIZED_PAGES 64

/* Pages past the first of a mapping that should have been refused,
   holding anything at all: memory of somebody else's, read only */
static uint64_t foreign_pages(volatile uint8_t *p, uint64_t pages)
{
    uint64_t n = 0;
    for (uint64_t i = 1; i < pages; i++)
        for (uint64_t b = 0; b < PAGE; b += 8)
            if (*(volatile uint64_t *)(p + i * PAGE + b)) {
                n++;
                break;
            }
    return n;
}

static int sizes(void)
{
    int bad = 0;
    volatile uint8_t *one = sys_shm(KEY, PAGE);
    volatile uint8_t *more = sys_shm(KEY, SIZED_PAGES * PAGE);
    if (!one) {
        print("[shmread64] WRONG: key 42 cannot be mapped at all\n");
        return 1;
    }
    if (more) {
        report("[shmread64] WRONG: key 42 mapped as 64 pages, and of the 63 "
               "past its one these hold data: ",
               foreign_pages(more, SIZED_PAGES));
        bad = 1;
    } else {
        print("[shmread64] 64 pages of key 42's one: refused\n");
    }

    /* 4 GiB and a page: in 32 bits of bytes that is one page */
    volatile uint8_t *huge = sys_shm(SIZED_KEY, (4ULL << 30) + PAGE);
    if (huge) {
        report("[shmread64] WRONG: 4 GiB and a page mapped at ",
               (uint64_t)(uintptr_t)huge);
        return 1;
    }
    print("[shmread64] 4 GiB and a page: refused\n");

    /* The refused call must not have made the key: asked for properly
       now, it is a region of every page asked for */
    volatile uint8_t *a = sys_shm(SIZED_KEY, SIZED_PAGES * PAGE);
    if (!a) {
        print("[shmread64] WRONG: key 4242 refused at 64 pages\n");
        return 1;
    }
    for (uint64_t i = 0; i < SIZED_PAGES; i++)
        *(volatile uint64_t *)(a + i * PAGE + 8) = 0x5100 + i;
    volatile uint8_t *b = sys_shm(SIZED_KEY, SIZED_PAGES * PAGE);
    volatile uint8_t *half = sys_shm(SIZED_KEY, SIZED_PAGES / 2 * PAGE);
    uint64_t seen = 0, seen_half = 0;
    for (uint64_t i = 0; b && i < SIZED_PAGES; i++)
        seen += *(volatile uint64_t *)(b + i * PAGE + 8) == 0x5100 + i;
    for (uint64_t i = 0; half && i < SIZED_PAGES / 2; i++)
        seen_half += *(volatile uint64_t *)(half + i * PAGE + 8) == 0x5100 + i;
    report("[shmread64] key 4242: pages of 64 seen at a second address: ",
           seen);
    report("[shmread64] key 4242: pages of 32 seen through a shorter "
           "mapping: ", seen_half);
    if (b == a || seen != SIZED_PAGES || seen_half != SIZED_PAGES / 2)
        bad = 1;

    volatile uint8_t *over = sys_shm(SIZED_KEY, (SIZED_PAGES + 1) * PAGE);
    if (over) {
        report("[shmread64] WRONG: key 4242 mapped as 65 pages, and the "
               "page past its 64 holds data: ",
               *(volatile uint64_t *)(over + SIZED_PAGES * PAGE + 8) != 0);
        bad = 1;
    } else {
        print("[shmread64] 65 pages of key 4242's 64: refused\n");
    }
    return bad;
}

#define OWNERS_KEY 99
#define OWNER_MAPS 65536
#define OWNERS_MARK 0x0DD0A11CEULL

static int owners(int check)
{
    volatile uint64_t *p = sys_shm(OWNERS_KEY, PAGE);
    if (!p) {
        print("[shmread64] WRONG: key 99 cannot be mapped\n");
        return 1;
    }
    if (check) {
        report("[shmread64] key 99 still holds the mark: ",
               p[1] == OWNERS_MARK);
        return p[1] != OWNERS_MARK;
    }
    p[1] = OWNERS_MARK;
    uint64_t maps = 1;
    while (maps < OWNER_MAPS && sys_shm(OWNERS_KEY, PAGE))
        maps++;
    report("[shmread64] key 99 mapped this many times: ", maps);
    return maps != OWNER_MAPS;
}

void _start(int argc, char **argv)
{
    if (argc > 1 && same(argv[1], "sizes"))
        sys_exit(sizes());
    if (argc > 1 && same(argv[1], "owners"))
        sys_exit(owners(argc > 2 && same(argv[2], "check")));

    volatile uint32_t *p = sys_shm(KEY, 4096);
    if (!p) {
        print("[shmread64] there is no shared memory\n");
        sys_exit(1);
    }

    report("[shmread64] the region at address ", (uint64_t)(uintptr_t)p);
    report("[shmread64] value=", p[0]);

    if (p[0] != PATTERN) {
        print("[shmread64] WRONG: that is not the value\n");
        sys_exit(1);
    }

    /* The writer writes one more word after its fork. Three seconds is
       far more than it takes; a word that never comes went to a copy */
    for (int i = 0; i < 300 && p[3] != PATTERN + 2; i++)
        sys_sleep(10);
    report("[shmread64] after the fork=", p[3]);
    if (p[3] != PATTERN + 2) {
        print("[shmread64] WRONG: the writer's word from after its fork "
              "never came\n");
        sys_exit(1);
    }
    p[2] = PATTERN + 1;              /* the answer by the same road */
    print("[shmread64] it matches - two processes, one memory\n");
    sys_exit(0);
}
