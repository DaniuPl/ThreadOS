/* kernel/fat.c against damaged volumes, and against a model
 *
 * A stick or a memory card is somebody else's writing, and since such a
 * volume is opened by nothing more than being plugged in (/media,
 * kernel/media.c), whatever is on it reaches this code without anybody
 * having asked for it.
 *
 *   fat_harness <image>
 *
 * takes the image as the case: it is mounted, everything it says is
 * there is walked - directories, long names, files at their start, in
 * their middle and at their end - and then it is written: files and
 * folders made, filled, cut, moved and removed, on tables and
 * directories that are as damaged as the rest. The sanitizers watch
 * every read and write; a mount that fails is a fine answer.
 *
 *   fat_harness --model <seed> <operations> <image> [<image>]
 *   fat_harness --model-full ...      (volumes it may fill up)
 *
 * does the opposite: on sound volumes, thousands of operations in random
 * order, each done to a model in memory as well - files written a piece
 * at a time and past their ends, cut, renamed over one another, removed
 * while still being read, in folders moved into other folders, on two
 * volumes in turn - and everything read back is compared. At the end the
 * model is printed, for scripts/fuzz_parsers.py to compare with what
 * mtools finds in the images, and fsck.fat has to find nothing wrong.
 *
 * Built by scripts/fuzz_parsers.py with stand-ins for the block layer,
 * the clock and the lock.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

#include "include/fat.h"
#include "include/fs.h"
#include "include/rtc.h"
#include "include/kmutex.h"

#define DISKS 2
static struct {
    unsigned char *at;
    size_t len;
} disks[DISKS];
static uint64_t reads, writes;

int blk_present(void) { return 1; }
int blk_current(void) { return 0; }
void blk_rewritten(int d) { (void)d; }

int blk_read_on(int d, uint32_t lba, uint32_t n, void *buf)
{
    if (d < 0 || d >= DISKS || !disks[d].at ||
        ((uint64_t)lba + n) * 512 > disks[d].len)
        return -1;
    memcpy(buf, disks[d].at + (size_t)lba * 512, (size_t)n * 512);
    reads++;
    return 0;
}

int blk_write_on(int d, uint32_t lba, uint32_t n, const void *buf)
{
    if (d < 0 || d >= DISKS || !disks[d].at ||
        ((uint64_t)lba + n) * 512 > disks[d].len)
        return -1;
    memcpy(disks[d].at + (size_t)lba * 512, buf, (size_t)n * 512);
    writes++;
    return 0;
}

void rtc_read(struct rtc_time *t)
{
    memset(t, 0, sizeof(*t));
    t->year = 2026;
    t->month = 12;
    t->day = 27;
    t->hour = 11;
    t->min = 22;
    t->sec = 34;
}

void kmutex_lock(struct kmutex *m) { m->owner = m; }
void kmutex_unlock(struct kmutex *m) { m->owner = 0; }
int kmutex_mine(struct kmutex *m) { return m->owner == m; }

static int open_disk(int d, const char *path)
{
    struct stat st;
    int fd = open(path, O_RDWR);
    if (fd < 0 || fstat(fd, &st) < 0 || st.st_size < 512)
        return -1;
    disks[d].len = (size_t)st.st_size & ~(size_t)511;
    disks[d].at = mmap(0, disks[d].len, PROT_READ | PROT_WRITE, MAP_SHARED,
                       fd, 0);
    close(fd);
    return disks[d].at == MAP_FAILED ? -1 : 0;
}

static uint64_t state;
static uint32_t rnd(uint32_t n)
{
    state ^= state << 13;
    state ^= state >> 7;
    state ^= state << 17;
    return n ? (uint32_t)(state >> 16) % n : 0;
}

/* --- A damaged volume ---------------------------------------------------- */

static unsigned char buf[70000];
static unsigned walked;

static void walk(uint32_t dir, int depth)
{
    struct fat_entry e, again;
    uint32_t pos = 0;

    while (walked < 400 && fat_next(dir, &pos, &e)) {
        walked++;
        if (strlen(e.name) >= FAT_NAME_MAX || strchr(e.name, '/') ||
            strlen(e.alias) >= sizeof(e.alias))
            abort();
        fat_look(dir, e.name, &again);
        if (e.is_dir) {
            fat_empty(e.clus);
            if (depth < 6)
                walk(e.clus, depth + 1);
            continue;
        }
        struct fat_file f;
        fat_file_of(&e, &f);
        fat_file_read(&f, 0, buf, 5000);
        fat_file_read(&f, 5000, buf, sizeof(buf));
        fat_file_read(&f, e.size / 2, buf, 700);
        if (e.size)
            fat_file_read(&f, e.size - 1, buf, 10);
    }
}

static void damaged(void)
{
    struct fat_entry e, d, sub, moved;
    struct fat_file f;
    char name[12];

    fat_hold();
    if (fat_mount_on(0, 0)) {
        walk(0, 0);
        fat_name(name);
        fat_free_kib();
        fat_stat("/dir/a longer name.txt", &e);
        fat_write_file("/EFI/THREADOS/boot.cfg", "one\n", 4);
        fat_copy_file("/EFI/THREADOS/boot.cfg", "/copy.cfg");
        fat_unlink("/EFI/THREADOS/boot.cfg");
    }
    uint32_t serial = fat_serial();
    fat_umount();
    if (fat_turn_to(0, 0, serial)) {
        memset(buf, 'x', sizeof(buf));
        if (fat_make(0, "a folder made here", 1, &d) == 0 &&
            fat_make(d.clus, "za\xC5\xBC\xC3\xB3\xC5\x82\xC4\x87.txt", 0,
                     &e) == 0) {
            fat_file_of(&e, &f);
            fat_file_write(&f, 0, buf, sizeof(buf));
            fat_file_write(&f, 100000, buf, 100);
            fat_file_size(&f, 30001);
            fat_file_sync(&f);
            fat_file_read(&f, 29000, buf, 3000);
            if (fat_move(d.clus, &e, 0, "moved.txt", &moved) == 0)
                fat_take(0, &moved);
            fat_free(f.clus);
            if (fat_make(d.clus, "sub", 1, &sub) == 0)
                fat_move(d.clus, &sub, 0, "sub, moved", &moved);
        }
        uint32_t pos = 0;
        for (int i = 0; i < 4 && fat_next(0, &pos, &e); i++) {
            if (e.is_dir) {
                fat_move(0, &e, 0, i & 1 ? "a folder renamed" : "F", &moved);
                continue;
            }
            fat_file_of(&e, &f);
            fat_file_write(&f, e.size, buf, 9000);
            fat_file_size(&f, e.size / 2);
            fat_file_sync(&f);
            fat_take(0, &e);
            fat_free(f.clus);
        }
        fat_free_kib();
        fat_turn_back();
    }
    fat_put_away(0);
    fat_let_go();
}

/* --- The model ----------------------------------------------------------- */

#define NODES 300
#define BIG 400000

static struct node {
    int used, vol, parent;     /* parent: a node, or -1 = the root */
    int dir;
    int gone;                  /* taken out of its directory, still read */
    char name[FAT_NAME_MAX];
    struct fat_entry e;
    struct fat_file f;
    unsigned char *data;
    uint32_t size;
} node[NODES];
static uint32_t serials[DISKS];
static int vols;
static unsigned long op;

#define SAY(...) do { printf("operation %lu: ", op); printf(__VA_ARGS__); \
                      printf("\n"); exit(1); } while (0)

static void on(int vol)
{
    if (!fat_turn_to(vol, 0, serials[vol]))
        SAY("volume %d cannot be turned to", vol);
}

static uint32_t clus_of(int n)
{
    return n < 0 ? 0 : node[n].e.clus;
}

/* Whatever a folding of letters or a short name may confuse: accents,
   Greek, Cyrillic, a character of two units (which mtools shows as "__",
   so there is no other '_' here), spaces, several dots */
static const char *const bits[] = {
    "a", "B", "raport", "ZDJ", "7", "=", "-", " ", ".", "x.y", "Photo",
    "\xC4\x99", "\xC4\x98", "\xC5\xBC\xC3\xB3\xC5\x82\xC4\x87", "\xC5\x81",
    "\xCE\xB1\xCE\x92", "\xD0\x96\xD0\xB6", "\xF0\x9F\x93\xB7", "(1)", "+",
    "[", "longer piece of a name ", ".TXT", ".jpeg", ".c",
};

static void new_name(char *out)
{
    int n;
    do {
        n = 0;
        out[0] = '\0';
        for (int k = 1 + (int)rnd(rnd(8) ? 4 : 14); k > 0; k--) {
            const char *b = bits[rnd(sizeof(bits) / sizeof(bits[0]))];
            if (n + strlen(b) < 250) {
                strcpy(out + n, b);
                n += (int)strlen(b);
            }
        }
        /* mtools cannot make these on the host, or reads them as
           something else */
    } while (!n || out[n - 1] == '.' || out[n - 1] == ' ' || out[0] == ' ' ||
             out[0] == '.');
}

static int pick(int want_dir, int also_gone)
{
    int seen = 0, got = -1;
    for (int i = 0; i < NODES; i++)
        if (node[i].used && node[i].dir == want_dir &&
            (also_gone || !node[i].gone) && !rnd(++seen))
            got = i;
    return got;
}

static int in_dir(int vol, int parent, const char *name)
{
    struct fat_entry e;
    if (!fat_look(clus_of(parent), name, &e))
        return -1;
    for (int i = 0; i < NODES; i++)
        if (node[i].used && !node[i].gone && node[i].vol == vol &&
            node[i].parent == parent && node[i].e.at_lba == e.at_lba &&
            node[i].e.at_off == e.at_off)
            return i;
    SAY("'%s' found, which nobody made", name);
}

static int has_children(int n)
{
    for (int i = 0; i < NODES; i++)
        if (node[i].used && !node[i].gone && node[i].parent == n &&
            node[i].vol == node[n].vol)
            return 1;
    return 0;
}

static void check_file(int n)
{
    struct node *t = &node[n];
    static unsigned char got[BIG + 1];
    uint32_t at = 0;
    while (at < t->size) {
        uint32_t len = 1 + rnd(rnd(3) ? 4096 : 70000);
        int k = fat_file_read(&t->f, at, got, len);
        if (k <= 0 || (uint32_t)k > len ||
            memcmp(got, t->data + at, (size_t)k))
            SAY("'%s' differs after %u of %u (read %d)", t->name, at,
                t->size, k);
        at += (uint32_t)k;
    }
    if (fat_file_read(&t->f, at, got, 10))
        SAY("'%s' does not end", t->name);
}

static void check_dir(int vol, int parent)
{
    struct fat_entry e;
    uint32_t pos = 0;
    int found = 0, have = 0;
    while (fat_next(clus_of(parent), &pos, &e)) {
        int hit = -1;
        for (int i = 0; i < NODES; i++)
            if (node[i].used && !node[i].gone && node[i].vol == vol &&
                node[i].parent == parent && !strcmp(node[i].name, e.name))
                hit = i;
        if (hit < 0)
            SAY("'%s' in a listing, which nobody made", e.name);
        if (node[hit].dir != e.is_dir || (e.is_dir && e.clus != node[hit].e.clus)
            || node[hit].e.pos != e.pos || node[hit].e.at_lba != e.at_lba)
            SAY("'%s' is listed as something else", e.name);
        found++;
    }
    for (int i = 0; i < NODES; i++)
        have += node[i].used && !node[i].gone && node[i].vol == vol &&
                node[i].parent == parent;
    if (found != have)
        SAY("%d entries listed of %d", found, have);
}

static void forget(int n)
{
    free(node[n].data);
    node[n].data = 0;
    node[n].used = 0;
}

/* Takes a file out of its directory; its clusters go with the last
   reader of it, which here is a later operation */
static void take(int n)
{
    if (fat_take(clus_of(node[n].parent), &node[n].e) < 0)
        SAY("'%s' cannot be taken out", node[n].name);
    if (node[n].dir) {
        fat_free(node[n].e.clus);
        forget(n);
        return;
    }
    node[n].f.at_lba = 0;
    node[n].gone = 1;
}

static void one(int full)
{
    struct node *t;
    char name[FAT_NAME_MAX];
    int n, vol = (int)rnd((uint32_t)vols), what = (int)rnd(100);

    if (what < 14) {                               /* make */
        int parent = rnd(4) ? pick(1, 0) : -1, dir = !rnd(3);
        if (parent >= 0)
            vol = node[parent].vol;
        for (n = 0; n < NODES && node[n].used; n++)
            ;
        if (n == NODES)
            return;
        on(vol);
        new_name(name);
        if (in_dir(vol, parent, name) >= 0)
            return;
        t = &node[n];
        int r = fat_make(clus_of(parent), name, dir, &t->e);
        if (r == -FS_ENOSPC && full)
            return;
        if (r < 0)
            SAY("'%s' cannot be made: %d", name, r);
        t->used = 1;
        t->gone = 0;
        t->vol = vol;
        t->parent = parent;
        t->dir = dir;
        t->size = 0;
        t->data = dir ? 0 : calloc(1, BIG);
        strcpy(t->name, name);
        fat_file_of(&t->e, &t->f);
    } else if (what < 50) {                        /* write */
        if ((n = pick(0, 1)) < 0)
            return;
        t = &node[n];
        on(t->vol);
        uint32_t len = 1 + rnd(rnd(3) ? 4096 : 60000);
        uint32_t at = rnd(3) ? t->size : rnd(t->size + (rnd(5) ? 1 : 50000));
        if (at + len > BIG)
            return;
        for (uint32_t i = 0; i < len; i++)
            buf[i] = (unsigned char)rnd(256);
        int k = fat_file_write(&t->f, at, buf, len);
        if (k != (int)len && (!full || fat_free_kib()))
            SAY("'%s': %d of %u written at %u with %u KiB free", t->name, k,
                len, at, fat_free_kib());
        /* (what a full volume took is what the file says it has) */
        if (k > 0) {
            memcpy(t->data + at, buf, (size_t)k);
            if (at + (uint32_t)k > t->size)
                t->size = at + (uint32_t)k;
        } else if (t->f.size > t->size) {
            t->size = t->f.size;
        }
        if (t->f.size != t->size)
            SAY("'%s' has %u bytes, not %u", t->name, t->f.size, t->size);
    } else if (what < 62) {                        /* read */
        if ((n = pick(0, 1)) < 0)
            return;
        on(node[n].vol);
        check_file(n);
    } else if (what < 67) {                        /* cut, or grow */
        if ((n = pick(0, 1)) < 0)
            return;
        t = &node[n];
        on(t->vol);
        uint32_t to = !rnd(3) ? 0 : rnd(rnd(4) ? t->size + 1 : 90000);
        int r = fat_file_size(&t->f, to);
        if (r < 0 && !full)
            SAY("'%s' cannot be made %u bytes: %d", t->name, to, r);
        if (r < 0)
            to = t->f.size;
        if (to < t->size)
            memset(t->data + to, 0, t->size - to);
        t->size = to;
    } else if (what < 79) {                        /* rename */
        int dir = !rnd(3), to = rnd(3) ? pick(1, 0) : -1, over;
        if ((n = pick(dir, 0)) < 0)
            return;
        t = &node[n];
        if (to >= 0 && node[to].vol != t->vol)
            to = -1;
        for (int up = to; up >= 0; up = node[up].parent)
            if (up == n)
                return;                /* into itself */
        on(t->vol);
        if (rnd(4)) {
            new_name(name);
        } else {                       /* the same name in other letters */
            strcpy(name, t->name);
            for (char *p = name; *p; p++)
                if (*p >= 'a' && *p <= 'z')
                    *p -= 32;
        }
        over = in_dir(t->vol, to, name);
        if (over >= 0 && over != n) {
            if (node[over].dir || t->dir)
                return;
            take(over);
        }
        struct fat_entry now;
        int r = fat_move(clus_of(t->parent), &t->e, clus_of(to), name, &now);
        if (r == -FS_ENOSPC && full)
            return;
        if (r < 0)
            SAY("'%s' cannot be renamed '%s': %d", t->name, name, r);
        t->e = now;
        t->f.at_lba = now.at_lba;
        t->f.at_off = now.at_off;
        t->parent = to;
        strcpy(t->name, name);
    } else if (what < 86) {                        /* remove */
        if ((n = pick(!rnd(3), 0)) < 0)
            return;
        on(node[n].vol);
        if (node[n].dir && has_children(n)) {
            if (fat_empty(node[n].e.clus))
                SAY("'%s' is not empty", node[n].name);
            return;
        }
        if (node[n].dir && !fat_empty(node[n].e.clus))
            SAY("'%s' is empty", node[n].name);
        take(n);
    } else if (what < 92) {                        /* the last reader leaves */
        if ((n = pick(0, 1)) < 0 || !node[n].gone)
            return;
        on(node[n].vol);
        check_file(n);
        fat_free(node[n].f.clus);
        forget(n);
    } else if (what < 96) {
        int parent = rnd(3) ? pick(1, 0) : -1;
        if (parent >= 0)
            vol = node[parent].vol;
        on(vol);
        check_dir(vol, parent);
    } else if (what < 99) {
        if ((n = pick(0, 1)) < 0)
            return;
        on(node[n].vol);
        if (fat_file_sync(&node[n].f) < 0)
            SAY("'%s' does not reach the disk", node[n].name);
    } else {                           /* everything forgotten in between */
        fat_put_away(vol);
    }
}

static uint32_t crc(const unsigned char *p, uint32_t n)
{
    uint32_t c = 0xFFFFFFFFu;
    while (n--) {
        c ^= *p++;
        for (int i = 0; i < 8; i++)
            c = c >> 1 ^ (c & 1 ? 0xEDB88320u : 0);
    }
    return ~c;
}

static void say_path(int n)
{
    if (node[n].parent >= 0)
        say_path(node[n].parent);
    printf("/%s", node[n].name);
}

static void model(unsigned long ops, int full)
{
    fat_hold();
    for (int i = 0; i < vols; i++) {
        if (!fat_mount_on(i, 0)) {
            printf("volume %d does not mount\n", i);
            exit(1);
        }
        serials[i] = fat_serial();
        fat_umount();
    }
    for (op = 1; op <= ops; op++) {
        one(full);
        fat_turn_back();
        if (!rnd(50)) {
            fat_let_go();
            fat_hold();
        }
    }
    for (int i = 0; i < NODES; i++) {
        if (!node[i].used || node[i].dir)
            continue;
        on(node[i].vol);
        check_file(i);
        if (node[i].gone) {
            fat_free(node[i].f.clus);
            forget(i);
        } else if (fat_file_sync(&node[i].f) < 0) {
            SAY("'%s' does not reach the disk", node[i].name);
        }
    }
    for (int i = 0; i < vols; i++) {
        on(i);
        uint32_t held = fat_free_kib();
        fat_turn_back();
        fat_put_away(i);
        on(i);
        if (fat_free_kib() != held)
            SAY("%u KiB free by the running count, %u counted anew", held,
                fat_free_kib());
        printf("free %d %u\n", i, held);
        fat_turn_back();
        fat_put_away(i);
    }
    fat_let_go();
    if (fat_write_lost() && !full)
        SAY("a write was lost");
    for (int i = 0; i < NODES; i++) {
        if (!node[i].used)
            continue;
        printf("%s %d %u %08x ", node[i].dir ? "dir" : "file", node[i].vol,
               node[i].size, crc(node[i].data, node[i].size));
        say_path(i);
        printf("\n");
    }
    fprintf(stderr, "%llu reads, %llu writes\n", (unsigned long long)reads,
            (unsigned long long)writes);
}

int main(int argc, char **argv)
{
    if (argc >= 5 && !strncmp(argv[1], "--model", 7)) {
        state = strtoull(argv[2], 0, 10) * 0x9E3779B97F4A7C15ull + 88172645463325252ull;
        for (int i = 4; i < argc && vols < DISKS; i++, vols++)
            if (open_disk(vols, argv[i]) < 0)
                return 2;
        model(strtoul(argv[3], 0, 10), !strcmp(argv[1], "--model-full"));
        return 0;
    }
    if (argc < 2 || open_disk(0, argv[1]) < 0)
        return 0;
    damaged();
    return 0;
}
