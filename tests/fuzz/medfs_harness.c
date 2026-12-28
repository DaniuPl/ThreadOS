/* The file systems of sticks and cards - kernel/fat.c,
 * kernel/rust/exfat.rs and ntfs.rs, all behind kernel/medfs.c - against
 * damaged volumes, and against a model
 *
 * A stick or a memory card is somebody else's writing, and since such a
 * volume is opened by nothing more than being plugged in (/media,
 * kernel/media.c), whatever is on it reaches this code without anybody
 * having asked for it.
 *
 *   medfs_harness <image>
 *
 * takes the image as the case: it is mounted, everything it says is
 * there is walked - directories, long names, files at their start, in
 * their middle and at their end - and then it is written: files and
 * folders made, filled, cut, moved and removed, on tables and
 * directories that are as damaged as the rest (except NTFS, on which
 * nothing may be written: then a write is what ends it). The sanitizers
 * watch
 * every read and write of the C part, and Rust's own checks end the
 * program in the other; a mount that fails is a fine answer.
 *
 *   medfs_harness --model <seed> <operations> <image> [<image> [<image>]]
 *   medfs_harness --model-full ...      (volumes it may fill up)
 *
 * does the opposite: on sound volumes, thousands of operations in random
 * order, each done to a model in memory as well - files written a piece
 * at a time and past their ends, cut, renamed over one another, removed
 * while still being read, in folders moved into other folders, on up to
 * three volumes in turn, of either kind - and everything read back is
 * compared. At the end the model is printed, for scripts/fuzz_parsers.py
 * to compare with what other programs find in the images, and theirs
 * have to find nothing wrong with them.
 *
 *   medfs_harness --cut <seed> <write> <image>
 *
 * is the model once more, on a volume that is pulled out: the program
 * ends just before that write to the disk, whatever it was in the middle
 * of, and says which files have to be there.
 *
 *   medfs_harness --list <image>
 *   medfs_harness --rename <image>
 *   medfs_harness --remove <image>
 *
 * say what is on a volume made by somebody else - each file looked up by
 * its name and read through in pieces of any length - give every file
 * and folder on it another name, and take them all away.
 *
 *   medfs_harness --format <fat32|exfat> <name> <stick|card> <write> <image>
 *
 * makes the whole medium empty (kernel/format.c), and with a number that
 * is not 0 is pulled out just before that write.
 *
 * Built by scripts/fuzz_parsers.py with stand-ins for the block layer,
 * the clock and the lock.
 */

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

#include "include/blk.h"
#include "include/fat.h"
#include "include/format.h"
#include "include/fs.h"
#include "include/medfs.h"
#include "include/rtc.h"
#include "include/kmutex.h"

#define DISKS 3
static struct {
    unsigned char *at;
    size_t len;
    uint32_t turn;
} disks[DISKS];
static uint64_t reads, writes, cut_at;
static int is_card, formatting, only_read;
static void cut_off(void);

int blk_present(void) { return 1; }
int blk_count(void) { return DISKS; }
int blk_is_card(int d) { return d == 0 && is_card; }
int blk_flush_on(int d) { (void)d; return 0; }

uint32_t blk_sectors_of(int d)
{
    return d < 0 || d >= DISKS ? 0 : (uint32_t)(disks[d].len / 512);
}

void random_bytes(void *out, uint32_t n) { memset(out, 0x9C, n); }

int blk_current(void) { return 0; }
void blk_rewritten(int d) { (void)d; }

/* (each piece its own, so that ASan sees a step past its end) */
void *blk_memory(uint32_t bytes)
{
    void *p = aligned_alloc(65536, (bytes + 65535) & ~65535u);
    if (p)
        memset(p, 0, bytes);
    return p;
}

void blk_memory_back(void *p, uint32_t bytes) { (void)bytes; free(p); }

uint32_t blk_turn(int d)
{
    return d < 0 || d >= DISKS || !disks[d].at ? 0 : disks[d].turn;
}

int blk_read_on(int d, uint32_t lba, uint32_t n, void *buf)
{
    if (d < 0 || d >= DISKS || !disks[d].at || !n ||
        ((uint64_t)lba + n) * 512 > disks[d].len)
        return -1;
    memcpy(buf, disks[d].at + (size_t)lba * 512, (size_t)n * 512);
    reads++;
    return 0;
}

int blk_write_on(int d, uint32_t lba, uint32_t n, const void *buf)
{
    if (only_read)
        abort();
    if (d < 0 || d >= DISKS || !disks[d].at || !n ||
        ((uint64_t)lba + n) * 512 > disks[d].len)
        return -1;
    if (cut_at && writes == cut_at) {
        if (formatting)
            _exit(0);
        cut_off();
    }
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
    t->sec = 35;
}

/* (Rust's own library is built for this machine to unwind the stack,
   which nothing here ever does) */
void rust_eh_personality(void) { abort(); }

/* What Rust says before it stops the kernel */
void printk(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    vfprintf(stderr, fmt, ap);
    va_end(ap);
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
    disks[d].turn = 1;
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

static const struct med_entry top = { .is_dir = 1, .root = 1 };

/* --- A damaged volume ---------------------------------------------------- */

static unsigned char buf[70000];
static unsigned walked;

static void walk(const struct med_fs *fs, const struct med_entry *dir,
                 int depth)
{
    struct med_entry e, again;
    uint32_t pos = 0;

    while (walked < 400 && fs->next(dir, &pos, &e) > 0) {
        walked++;
        if (strlen(e.name) >= MED_NAME_MAX || strchr(e.name, '/') ||
            !strcmp(e.name, ".") || !strcmp(e.name, ".."))
            abort();
        fs->look(dir, e.name, &again);
        if (e.is_dir) {
            fs->empty(&e);
            if (depth < 6)
                walk(fs, &e, depth + 1);
            continue;
        }
        struct med_file f;
        fs->file_of(&e, &f);
        fs->read(&f, 0, buf, 5000);
        fs->read(&f, 5000, buf, sizeof(buf));
        fs->read(&f, e.size / 2, buf, 700);
        if (e.size)
            fs->read(&f, e.size - 1, buf, 10);
    }
}

static void damaged(void)
{
    const struct med_fs *fs = &med_fat;
    struct med_entry e, d, sub, moved;
    struct med_file f;
    char name[36];

    fat_hold();
    if (fat_mount_on(0, 0)) {
        struct fat_entry t;
        fat_name(name);
        fat_free_kib();
        fat_stat("/dir/a longer name.txt", &t);
        fat_write_file("/EFI/THREADOS/boot.cfg", "one\n", 4);
        fat_copy_file("/EFI/THREADOS/boot.cfg", "/copy.cfg");
        fat_unlink("/EFI/THREADOS/boot.cfg");
        fat_umount();
    } else {
        fs = med_exfat.turn_to(0, 0) ? &med_exfat : &med_ntfs;
    }
    only_read = fs->read_only;
    if (fs->turn_to(0, 0)) {
        walk(fs, &top, 0);
        fs->name(name);
        if (strlen(name) >= sizeof(name) || strchr(name, '/'))
            abort();
        if (fs->free_bytes() > fs->bytes())
            abort();
        memset(buf, 'x', sizeof(buf));
        if (fs->make(&top, "a folder made here", 1, &d) == 0 &&
            fs->make(&d, "za\xC5\xBC\xC3\xB3\xC5\x82\xC4\x87.txt", 0,
                     &e) == 0) {
            fs->file_of(&e, &f);
            fs->write(&f, 0, buf, sizeof(buf));
            fs->write(&f, 100000, buf, 100);
            fs->size(&f, 30001);
            fs->sync(&f);
            fs->read(&f, 29000, buf, 3000);
            fs->set_time(&f, 0x5000, 0x5000, 1);
            if (fs->move(&d, &e, &top, "moved.txt", &moved) == 0)
                fs->take(&top, &moved);
            fs->free(&f);
            if (fs->make(&d, "sub", 1, &sub) == 0)
                fs->move(&d, &sub, &top, "sub, moved", &moved);
        }
        uint32_t pos = 0;
        for (int i = 0; i < 4 && fs->next(&top, &pos, &e) > 0; i++) {
            if (e.is_dir) {
                /* a file in what was there, wherever it ends */
                if (fs->make(&e, "a file put into it", 0, &sub) == 0)
                    fs->take(&e, &sub);
                fs->move(&top, &e, &top, i & 1 ? "a folder renamed" : "F",
                         &moved);
                continue;
            }
            fs->file_of(&e, &f);
            fs->write(&f, e.size, buf, 9000);
            fs->size(&f, e.size / 2);
            fs->sync(&f);
            fs->take(&top, &e);
            fs->free(&f);
        }
        fs->free_bytes();
        fs->settle();
        fat_turn_back();
    }
    fs->let_go(0, 0, 1);
    fat_let_go();
}

/* --- The model ----------------------------------------------------------- */

#define NODES 300
#define BIG 400000

static struct node {
    int used, vol, parent;     /* parent: a node, or -1 = the root */
    int dir;
    int gone;                  /* taken out of its directory, still read */
    int clean;                 /* the disk has all of it */
    char name[MED_NAME_MAX];
    struct med_entry e;
    struct med_file f;
    unsigned char *data;
    uint32_t size;
} node[NODES];
static uint32_t serials[DISKS];
static const struct med_fs *kinds[DISKS];
static const struct med_fs *fs;           /* of the volume turned to */
static int vols;
static unsigned long op;
static int moving[2];                     /* what is renamed, or removed */

#define SAY(...) do { printf("operation %lu: ", op); printf(__VA_ARGS__); \
                      printf("\n"); exit(1); } while (0)

static void on(int vol)
{
    fs = kinds[vol];
    if (!fs->turn_to(vol, 0) || fs->serial() != serials[vol])
        SAY("volume %d cannot be turned to", vol);
}

static const struct med_entry *entry_of(int n)
{
    return n < 0 ? &top : &node[n].e;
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

/* One of them all, or often the one of the last time: what a driver
   remembers of a file is wrong only until it is asked for another */
static int pick(int want_dir, int also_gone)
{
    static int last[2];
    int seen = 0, got = -1;
    if (rnd(3)) {
        struct node *t = &node[last[want_dir]];
        if (t->used && t->dir == want_dir && (also_gone || !t->gone))
            return last[want_dir];
    }
    for (int i = 0; i < NODES; i++)
        if (node[i].used && node[i].dir == want_dir &&
            (also_gone || !node[i].gone) && !rnd(++seen))
            got = i;
    if (got >= 0)
        last[want_dir] = got;
    return got;
}

static int in_dir(int vol, int parent, const char *name)
{
    struct med_entry e;
    int r = fs->look(entry_of(parent), name, &e);
    if (r < 0)
        SAY("'%s' cannot be looked for: %d", name, r);
    if (!r)
        return -1;
    for (int i = 0; i < NODES; i++)
        if (node[i].used && !node[i].gone && node[i].vol == vol &&
            node[i].parent == parent && node[i].e.at[0] == e.at[0] &&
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
        int k = fs->read(&t->f, at, got, len);
        if (k <= 0 || (uint32_t)k > len ||
            memcmp(got, t->data + at, (size_t)k))
            SAY("'%s' differs after %u of %u (read %d)", t->name, at,
                t->size, k);
        at += (uint32_t)k;
    }
    if (fs->read(&t->f, at, got, 10))
        SAY("'%s' does not end", t->name);
}

static void check_dir(int vol, int parent)
{
    struct med_entry e;
    uint32_t pos = 0;
    int found = 0, have = 0, r;
    while ((r = fs->next(entry_of(parent), &pos, &e)) > 0) {
        int hit = -1;
        for (int i = 0; i < NODES; i++)
            if (node[i].used && !node[i].gone && node[i].vol == vol &&
                node[i].parent == parent && !strcmp(node[i].name, e.name))
                hit = i;
        if (hit < 0)
            SAY("'%s' in a listing, which nobody made", e.name);
        struct node *t = &node[hit];
        if (t->dir != e.is_dir || (e.is_dir && e.clus != t->e.clus) ||
            t->e.pos != e.pos || memcmp(t->e.at, e.at, sizeof(e.at)) ||
            t->e.at_off != e.at_off)
            SAY("'%s' is listed as something else", e.name);
        if (!t->dir && !t->f.dirty && e.size != t->size)
            SAY("'%s' is listed with %llu bytes, not %u", e.name,
                (unsigned long long)e.size, t->size);
        found++;
    }
    for (int i = 0; i < NODES; i++)
        have += node[i].used && !node[i].gone && node[i].vol == vol &&
                node[i].parent == parent;
    if (r < 0 || found != have)
        SAY("%d entries listed of %d (%d)", found, have, r);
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
    struct node *t = &node[n];
    if (t->dir)                        /* (one may have grown) */
        if (fs->look(entry_of(t->parent), t->name, &t->e) != 1)
            SAY("'%s' is not there", t->name);
    if (fs->take(entry_of(t->parent), &t->e) < 0)
        SAY("'%s' cannot be taken out", t->name);
    if (t->dir || cut_at) {
        if (t->dir)
            fs->file_of(&t->e, &t->f);
        fs->free(&t->f);
        forget(n);
        return;
    }
    t->f.at[0] = 0;
    t->gone = 1;
}

static void one(int full)
{
    struct node *t;
    char name[MED_NAME_MAX];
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
        int r = fs->make(entry_of(parent), name, dir, &t->e);
        if (r == -FS_ENOSPC && full)
            return;
        if (r < 0)
            SAY("'%s' cannot be made: %d", name, r);
        if (strcmp(t->e.name, name))
            SAY("'%s' is made as '%s'", name, t->e.name);
        t->used = 1;
        t->gone = 0;
        t->vol = vol;
        t->parent = parent;
        t->dir = dir;
        t->size = 0;
        t->clean = 1;
        t->data = dir ? 0 : calloc(1, BIG);
        strcpy(t->name, name);
        fs->file_of(&t->e, &t->f);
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
        t->clean = 0;
        int k = fs->write(&t->f, at, buf, len);
        if (k != (int)len && (!full || fs->free_bytes()))
            SAY("'%s': %d of %u written at %u with %llu bytes free", t->name,
                k, len, at, (unsigned long long)fs->free_bytes());
        /* (what a full volume took is what the file says it has) */
        if (k > 0) {
            memcpy(t->data + at, buf, (size_t)k);
            if (at + (uint32_t)k > t->size)
                t->size = at + (uint32_t)k;
        } else if (t->f.size > t->size) {
            t->size = (uint32_t)t->f.size;
        }
        if (t->f.size != t->size)
            SAY("'%s' has %llu bytes, not %u", t->name,
                (unsigned long long)t->f.size, t->size);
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
        t->clean = 0;
        int r = fs->size(&t->f, to);
        if (r < 0 && !full)
            SAY("'%s' cannot be made %u bytes: %d", t->name, to, r);
        if (r < 0)
            to = (uint32_t)t->f.size;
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
        if (to == t->parent && !strcmp(name, t->name))
            return;                    /* (kernel/media.c asks for none) */
        over = in_dir(t->vol, to, name);
        moving[0] = n;
        moving[1] = over;
        if (over >= 0 && over != n) {
            if (node[over].dir || t->dir)
                return;
            take(over);
        }
        struct med_entry now;
        int r = fs->move(entry_of(t->parent), &t->e, entry_of(to), name,
                         &now);
        if (r == -FS_ENOSPC && full)
            return;
        if (r < 0)
            SAY("'%s' cannot be renamed '%s': %d", t->name, name, r);
        t->e = now;
        memcpy(t->f.at, now.at, sizeof(now.at));
        t->f.at_off = now.at_off;
        t->parent = to;
        strcpy(t->name, name);
    } else if (what < 86) {                        /* remove */
        if ((n = pick(!rnd(3), 0)) < 0)
            return;
        on(node[n].vol);
        if (node[n].dir && has_children(n)) {
            if (fs->empty(&node[n].e))
                SAY("'%s' is not empty", node[n].name);
            return;
        }
        if (node[n].dir && !fs->empty(&node[n].e))
            SAY("'%s' is empty", node[n].name);
        moving[0] = n;
        take(n);
    } else if (what < 91) {                        /* the last reader leaves */
        if ((n = pick(0, 1)) < 0 || !node[n].gone)
            return;
        on(node[n].vol);
        check_file(n);
        fs->free(&node[n].f);
        forget(n);
    } else if (what < 95) {
        int parent = rnd(3) ? pick(1, 0) : -1;
        if (parent >= 0)
            vol = node[parent].vol;
        on(vol);
        check_dir(vol, parent);
    } else if (what < 96) {                        /* a time of its own */
        if ((n = pick(0, 0)) < 0)
            return;
        t = &node[n];
        on(t->vol);
        uint16_t date = (uint16_t)((1 + rnd(100)) << 9 | (1 + rnd(12)) << 5 |
                                   (1 + rnd(28)));
        uint16_t time = (uint16_t)(rnd(24) << 11 | rnd(60) << 5 | rnd(30));
        uint8_t cs = rnd(2) ? 100 : 0;
        struct med_entry e;
        if (fs->sync(&t->f) < 0 || fs->set_time(&t->f, date, time, cs) < 0 ||
            fs->look(entry_of(t->parent), t->name, &e) != 1)
            SAY("'%s' does not take a time", t->name);
        if (e.date != date || e.time != time ||
            (fs == &med_exfat && e.cs != cs) || e.size != t->size)
            SAY("'%s' is of another time than it was given", t->name);
    } else if (what < 99) {
        if ((n = pick(0, 1)) < 0)
            return;
        on(node[n].vol);
        if (fs->sync(&node[n].f) < 0)
            SAY("'%s' does not reach the disk", node[n].name);
        node[n].clean = 1;
    } else {                           /* everything forgotten in between */
        /* (kernel/media.c finishes the files before it lets go) */
        for (n = 0; (cut_at || rnd(2)) && n < NODES; n++)
            if (node[n].used && !node[n].dir && node[n].vol == vol) {
                on(vol);
                if (fs->sync(&node[n].f) < 0)
                    SAY("'%s' does not reach the disk", node[n].name);
                node[n].clean = 1;
            }
        if (kinds[vol]->let_go(vol, 0, 1))
            SAY("something did not reach volume %d", vol);
        disks[vol].turn++;
    }
}

/* (what comes after bytes whose sum is 'c', which for none is 0) */
static uint32_t crc_on(uint32_t c, const unsigned char *p, uint32_t n)
{
    c = ~c;
    while (n--) {
        c ^= *p++;
        for (int i = 0; i < 8; i++)
            c = c >> 1 ^ (c & 1 ? 0xEDB88320u : 0);
    }
    return ~c;
}

static uint32_t crc(const unsigned char *p, uint32_t n)
{
    return crc_on(0, p, n);
}

static void say_path(int n)
{
    if (node[n].parent >= 0)
        say_path(node[n].parent);
    printf("/%s", node[n].name);
}

/* The volume is out. Something being renamed is there under one of its
   names or both, something being removed or not, with all that is in it;
   everything else has to be there, and with its contents what had
   reached the disk. */
static void cut_off(void)
{
    for (int i = 0; i < NODES; i++) {
        int up = i;
        if (!node[i].used || node[i].gone)
            continue;
        while (up >= 0 && up != moving[0] && up != moving[1])
            up = node[up].parent;
        if (up >= 0)
            continue;
        printf("%s %d %u %08x ", node[i].dir ? "dir" :
               node[i].clean ? "file" : "part", node[i].vol, node[i].size,
               crc(node[i].data, node[i].size));
        say_path(i);
        printf("\n");
    }
    printf("cut %lu %s\n", op, moving[0] >= 0 ? "moving" : "");
    fflush(stdout);
    _exit(0);
}

static void model(unsigned long ops, int full)
{
    fat_hold();
    for (int i = 0; i < vols; i++) {
        kinds[i] = med_fat.turn_to(i, 0) ? &med_fat : &med_exfat;
        if (!kinds[i]->turn_to(i, 0)) {
            printf("volume %d does not mount\n", i);
            exit(1);
        }
        serials[i] = kinds[i]->serial();
    }
    for (op = 1; op <= ops; op++) {
        moving[0] = moving[1] = -1;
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
            fs->free(&node[i].f);
            forget(i);
        } else if (fs->sync(&node[i].f) < 0) {
            SAY("'%s' does not reach the disk", node[i].name);
        }
    }
    for (int i = 0; i < vols; i++) {
        on(i);
        uint64_t held = fs->free_bytes();
        fat_turn_back();
        if (fs->let_go(i, 0, 1) && !full)
            SAY("something did not reach volume %d", i);
        disks[i].turn++;
        on(i);
        if (fs->free_bytes() != held)
            SAY("%llu bytes free by the running count, %llu counted anew",
                (unsigned long long)held,
                (unsigned long long)fs->free_bytes());
        printf("free %d %llu\n", i, (unsigned long long)held);
        fat_turn_back();
        fs->let_go(i, 0, 1);
    }
    fat_let_go();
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

/* --- Somebody else's volume, and sound ----------------------------------- */

static int each(const struct med_fs *fs, const struct med_entry *dir,
                const char *above, char how)
{
    struct med_entry e, now;
    struct med_file f;
    char path[2000];
    uint32_t pos = 0;
    int r, k, n = 0;
    while ((r = fs->next(dir, &pos, &e)) > 0) {
        snprintf(path, sizeof(path), "%s/%s", above, e.name);
        if (e.is_dir && each(fs, &e, path, how) < 0)
            return -1;
        fs->file_of(&e, &f);
        if (how == 'l') {
            /* (its name finds it, and nothing else) */
            if (fs->look(dir, e.name, &now) != 1 || now.at[0] != e.at[0] ||
                now.at_off != e.at_off || now.is_dir != e.is_dir)
                return -1;
            fs->file_of(&now, &f);
            uint64_t at = 0;
            uint32_t sum = 0;
            for (k = 0; !e.is_dir; at += (uint32_t)k) {
                k = fs->read(&f, at, buf, 1 + rnd(rnd(3) ? 5000 : 70000));
                if (k <= 0)
                    break;
                sum = crc_on(sum, buf, (uint32_t)k);
            }
            if (k == -FS_EACCES || k == -FS_ENOSYS)
                printf("no %d %llu 0 %s\n", -k,
                       (unsigned long long)now.size, path);
            else if (k < 0 || (!e.is_dir && at != now.size))
                return -1;
            else
                printf("%s 0 %llu %08x %s\n", e.is_dir ? "dir" : "file",
                       (unsigned long long)at, sum, path);
        } else if (how == 'd') {
            if ((e.is_dir && !fs->empty(&e)) || fs->take(dir, &e) < 0)
                return -1;
            fs->free(&f);
        } else if (strncmp(e.name, "renamed ", 8)) {
            /* (a longer name, which does not fit where the old one was) */
            snprintf(path, sizeof(path), "renamed as something quite long %d"
                     " %.150s", n++, e.name);
            if (fs->move(dir, &e, dir, path, &now) < 0)
                return -1;
        }
    }
    return r;
}

static int sound(char how)
{
    const struct med_fs *fs = &med_fat;
    fat_hold();
    if (!fs->turn_to(0, 0))
        fs = med_exfat.turn_to(0, 0) ? &med_exfat : &med_ntfs;
    only_read = fs->read_only;
    state = 88172645463325252ull;
    int r = fs->turn_to(0, 0) ? each(fs, &top, "", how) : -1;
    if (fs->let_go(0, 0, 1))
        r = -1;
    fat_let_go();
    return r < 0;
}

int main(int argc, char **argv)
{
    if (argc == 5 && !strcmp(argv[1], "--cut")) {
        cut_at = strtoull(argv[3], 0, 10);
        return main(5, (char *[]) { argv[0], "--model", argv[2], "100000",
                                    argv[4], 0 });
    }
    if (argc == 7 && !strcmp(argv[1], "--format")) {
        int kind = !strcmp(argv[2], "exfat") ? FORMAT_EXFAT : FORMAT_FAT32;
        is_card = !strcmp(argv[4], "card");
        formatting = 1;
        cut_at = strtoull(argv[5], 0, 10);
        if (open_disk(0, argv[6]) < 0)
            return 2;
        int r = format_may(0, kind, argv[3]);
        if (!r)
            r = format_medium(0, kind, argv[3]);
        printf("%d after %lu writes\n", r, writes);
        return 0;
    }
    if (argc >= 5 && !strncmp(argv[1], "--model", 7)) {
        state = strtoull(argv[2], 0, 10) * 0x9E3779B97F4A7C15ull + 88172645463325252ull;
        for (int i = 4; i < argc && vols < DISKS; i++, vols++)
            if (open_disk(vols, argv[i]) < 0)
                return 2;
        model(strtoul(argv[3], 0, 10), !strcmp(argv[1], "--model-full"));
        return 0;
    }
    if (argc == 3 && !strncmp(argv[1], "--", 2))
        return open_disk(0, argv[2]) < 0 ? 2 :
               sound(!strcmp(argv[1], "--list") ? 'l' :
                     !strcmp(argv[1], "--remove") ? 'd' : 'r');
    if (argc < 2 || open_disk(0, argv[1]) < 0)
        return 0;
    damaged();
    return 0;
}
