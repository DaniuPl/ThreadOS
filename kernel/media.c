/* Sticks and memory cards in the file tree
 *
 * A stick used to be reachable by asking for it: the shell's fatls and
 * fatput, and SYS64_VOLUME for the one program that keeps backups on
 * one (Mend). A photo on a card could be copied off it by somebody who
 * knew the commands, and opened by nothing.
 *
 * Here every FAT, exFAT or NTFS volume on a disk that is not the
 * system's becomes a folder, /media/NAME, for as long as it is plugged
 * in. NTFS is only read, and for that reason one on the system's own
 * disk is here too: it is where Windows is, of somebody who has both,
 * and no slip of the mouse can do it harm. The file system's front
 * (kernel/fs.c) hands over the calls whose path leads there, or whose
 * slot came from here, and so the viewer, the editor, the terminal and a
 * program's fopen() work on a card without knowing
 * that they do.
 *
 * Which of the three a volume is, only its driver knows (medfs.h). What
 * stands in for inodes: FAT and exFAT have none, a file is known by where
 * its directory entry is (and on NTFS by its number). A slot is one of
 * the nodes below - a file held open, or a directory somebody stands in -
 * and a node is found again by its entry's place, so two programs with
 * one file open share its size and what is not written yet. A node
 * nobody holds any more stays until its place is needed, because opening
 * the same file again is what usually comes next.
 *
 * Everything is done under FAT's lock (fat_hold), the others' work as
 * well, which a call here takes and lets go of. A stick answers in
 * milliseconds and the lock sleeps, so the rest of the system runs on.
 * The order is always this lock, then the file system's, never the
 * other way: the front calls here holding nothing.
 *
 * Nobody asks before pulling a stick out. So a file's contents and its
 * entry reach the stick when it is closed, and what is written to one
 * still open within a few seconds (keeper, below). When it does go in
 * the middle, the calls on it fail from then on, the folder is gone,
 * and plugged in again it is a new volume: another machine may have
 * written it meanwhile.
 *
 * FAT and exFAT keep no owners or permissions, and those NTFS keeps are
 * of accounts on another system. What is on a stick belongs to whoever
 * has it in their hand, so the account asking owns it all; a file marked
 * read-only is one that is not written to.
 */

#include "include/media.h"
#include "include/medfs.h"
#include "include/fat.h"
#include "include/vol.h"
#include "include/format.h"
#include "include/part.h"
#include "include/blk.h"
#include "include/heap.h"
#include "include/string.h"
#include "include/printk.h"
#include "include/pit.h"
#include "include/task.h"
#include "../kernel64/task64.h"

#define VOLS 8
#define NODES 128                /* fewer than 256: a slot holds one byte */

static struct volume {
    int used;
    const struct med_fs *fs;     /* its driver; 0: a file system we only
                                    know by name */
    int disk;
    uint32_t turn;               /* the disk's (blk_turn): this medium */
    uint32_t lba, serial;
    uint32_t id;                 /* for inode numbers: never the same twice */
    int unflushed;               /* written since the device's cache was */
    uint64_t bytes, free;        /* free = ~0 while not counted; kept here
                                    only when it cannot change */
    char name[24];
    char kind[16];
} vols[VOLS];

static struct node {
    int used;
    int vol;                     /* which of the above; -1 once it is gone */
    int root;                    /* the volume's own directory */
    int removed;                 /* no longer in its directory, still open */
    uint32_t gen;                /* so that a slot kept too long is not
                                    taken for the node here now */
    uint64_t touched;
    char *path;                  /* "KINGSTON/DCIM/1.jpg" */
    struct med_entry e;
    struct med_file f;
} nodes[NODES];

static uint32_t volume_ids, node_gens;
static uint64_t touches;
static uint32_t looked;          /* blk_changes() when the disks were looked at */
static uint32_t written;         /* fat_changes(), the same */
static uint32_t scanned[BLK_MAX];    /* each disk's turn that was looked at */
static int scanned_as[BLK_MAX];      /* and whether it was the system's then */

static int fail(int e)
{
    fs_set_errno(e);
    return -1;
}

/* --- What is plugged in ------------------------------------------------ */

static int removable(int disk)
{
    return blk_is_usb(disk) || blk_is_card(disk);
}

/* The system's own disk is not a medium. Neither is the one it would
   be installed to: on a start to install, nothing is mounted, and
   nothing of that computer is to be written to by a slip of the mouse.
   (What can only be read is shown from there as well: add_volume.) */
static int systems(int disk)
{
    return disk == fs_disk() || (disk == blk_current() && !removable(disk));
}

static const struct med_entry top = { .is_dir = 1, .root = 1 };

/* Whether the volume turned to has that in its root */
static int has(const struct med_fs *fs, const char *name)
{
    struct med_entry e;
    return fs->look(&top, name, &e) == 1;
}

/* What stands in for a name on a volume that was never given one, which
   is what the disk Windows is on comes as */
static const char *plain_name(const struct volume *v)
{
    return blk_is_card(v->disk) ? "SD" : blk_is_usb(v->disk) ? "USB" :
           v->fs == &med_ntfs && has(v->fs, "Windows") ? "Windows" : "DISK";
}

static int name_taken(const char *name)
{
    for (int i = 0; i < VOLS; i++)
        if (vols[i].used && !strcmp(vols[i].name, name))
            return 1;
    return 0;
}

static void name_volume(struct volume *v, const char *label)
{
    char name[24] = "";          /* (all of it reaches ring 3) */
    uint32_t n = 0;

    if (!label[0] || !strcmp(label, ".") || !strcmp(label, ".."))
        label = plain_name(v);
    while (label[n] && n < sizeof(name) - 3) {
        name[n] = label[n];
        n++;
    }
    /* (eleven characters, which in some alphabets are more bytes than
       that: whole ones only) */
    while (label[n] && n && (label[n] & 0xC0) == 0x80)
        n--;
    name[n] = '\0';
    /* Two sticks from one packet have one name */
    for (int k = 2; name_taken(name); k++) {
        name[n] = '-';
        name[n + 1] = (char)('0' + k);
        name[n + 2] = '\0';
    }
    memcpy(v->name, name, sizeof(name));
}

/* The volume at 'lba', if there is one. With 'blank' there is none on
   the whole medium, and that is what is added: a stick that does not
   appear at all looks like a socket that does not work, and has to be
   seen to be formatted. */
static void add_volume(int disk, uint32_t lba, uint64_t sectors, int blank)
{
    int i;
    for (i = 0; i < VOLS; i++)
        if (vols[i].used && vols[i].disk == disk && vols[i].lba == lba)
            return;              /* (the disk is looked at again) */
    for (i = 0; i < VOLS && vols[i].used; i++)
        ;
    if (i == VOLS)
        return;                  /* (twice as many as disks that fit) */

    struct volume *v = &vols[i];
    char label[36] = "";
    const char *kind = blank ? "" : vol_foreign(disk, lba);
    int locked = kind && !strcmp(kind, "BitLocker");

    /* Of the system's own disk, what cannot be written to: NTFS, and
       that there is one which is encrypted, or somebody would wonder
       where their Windows is */
    if (systems(disk) && !locked && !(kind && !strcmp(kind, "NTFS")))
        return;
    memset(v, 0, sizeof(*v));
    v->disk = disk;
    v->turn = blk_turn(disk);
    v->lba = lba;
    v->free = ~0ull;
    const struct med_fs *fs = !kind ? &med_fat :
                              !strcmp(kind, "exFAT") ? &med_exfat :
                              !strcmp(kind, "NTFS") ? &med_ntfs : 0;
    if (fs && fs->turn_to(disk, lba)) {
        /* What starts Windows, on a small volume of its own next to it,
           is for nobody to look into - as with the EFI partition */
        if (!removable(disk) && fs == &med_ntfs && has(fs, "bootmgr") &&
            !has(fs, "Windows"))
            return;
        v->fs = fs;
        v->serial = fs->serial();
        v->bytes = fs->bytes();
        kind = fs->kind();
        fs->name(label);
    } else {
        /* (one that is there and cannot be read is worth saying too) */
        if (!kind || (!removable(disk) && !locked))
            return;
        v->bytes = sectors * 512;
    }
    uint32_t n = 0;
    for (; kind[n] && n + 1 < sizeof(v->kind); n++)
        v->kind[n] = kind[n];
    name_volume(v, label);
    v->id = ++volume_ids;
    v->used = 1;
    if (v->fs)
        printk("[ OK ] %s: %s, %u MB, is /media/%s%s\n", blk_name_of(disk),
               v->kind, (uint32_t)(v->bytes >> 20), v->name,
               v->fs->read_only ? ", to be read only" : "");
    else if (blank)
        printk("[ -- ] %s: %u MB, with no format known here\n",
               blk_name_of(disk), (uint32_t)(v->bytes >> 20));
    else
        printk("[ -- ] %s: %s, which cannot be read here\n",
               blk_name_of(disk), v->kind);
}

static int count_volumes(void)
{
    int n = 0;
    for (int i = 0; i < VOLS; i++)
        n += vols[i].used;
    return n;
}

static void scan(int disk)
{
    static struct partition pt[PART_MAX];

    /* A stick formatted whole has the file system in its first sector,
       where the code in it can be read as a table of nonsense: this is
       asked first */
    int before = count_volumes();
    add_volume(disk, 0, blk_sectors_of(disk), 0);
    if (count_volumes() > before)
        return;

    int n = part_read(disk, pt, PART_MAX);
    for (int i = 0; i < n; i++) {
        if (!pt[i].start || pt[i].start >= 0xFFFFFFFFull)
            continue;
        /* The partition a computer starts from is no place for
           anybody's files - on a disk of its own. A stick made to start
           computers often has no other. */
        if (!removable(disk) && (!strcmp(pt[i].kind, "EFI (ESP)") ||
                                 !strcmp(pt[i].kind, "Windows recovery")))
            continue;
        add_volume(disk, (uint32_t)pt[i].start, pt[i].sectors, 0);
    }
    if (count_volumes() == before && removable(disk))
        add_volume(disk, 0, blk_sectors_of(disk), 1);
}

/* --- Nodes ---------------------------------------------------------------- */

static int slot_of(const struct node *n)
{
    return MEDIA_SLOT | (int)((n->gen & 0xFFFFF) << 8) | (int)(n - nodes + 1);
}

static struct node *node_at(int slot)
{
    int i = (slot & 0xFF) - 1;
    if (!media_slot(slot) || i < 0 || i >= NODES || !nodes[i].used ||
        slot_of(&nodes[i]) != slot)
        return 0;
    nodes[i].touched = ++touches;
    return &nodes[i];
}

/* Whether a task has it open, or stands in it */
static int held(const struct node *n)
{
    int slot = slot_of(n);
    return task64_slot_open(slot) || task64_slot_cwd(slot);
}

static int on(int vol)
{
    const struct volume *v = &vols[vol];
    /* (not the same number: another volume in its place by now) */
    return v->fs->turn_to(v->disk, v->lba) && v->fs->serial() == v->serial
               ? 1 : (fail(FS_EIO), 0);
}

static const struct med_fs *fs_of(const struct node *n)
{
    return vols[n->vol].fs;
}

static void keeper_start(void);
static uint32_t wrote_first, wrote_last;    /* ticks */
static int writing;

/* The volume turned to was written */
static void wrote(int vol)
{
    vols[vol].unflushed = 1;
    wrote_last = pit_ticks();
    if (!writing) {
        writing = 1;
        wrote_first = wrote_last;
        keeper_start();
    }
}

/* A file's contents and entry onto its volume */
static int settle(struct node *n)
{
    if (n->vol < 0 || n->e.is_dir || !n->f.dirty)
        return 0;
    if (!on(n->vol) || fs_of(n)->sync(&n->f) < 0)
        return fail(FS_EIO);
    n->e.clus = n->f.clus;
    n->e.size = n->f.size;
    n->e.valid = n->f.valid;
    n->e.whole = n->f.whole != 0;
    wrote(n->vol);
    return 0;
}

static void discard(struct node *n)
{
    if (n->vol >= 0 && n->removed) {
        if (n->f.clus && on(n->vol)) {
            fs_of(n)->free(&n->f);
            wrote(n->vol);
        }
    } else {
        settle(n);
    }
    kfree(n->path);
    n->path = 0;
    n->used = 0;
}

/* Why this may not be written to, or 0 */
static int refused(int vol, const struct med_entry *e)
{
    return vols[vol].fs->read_only ? FS_EROFS :
           e && e->read_only ? FS_EACCES : 0;
}

/* A node for the thing at 'path' - the one it has, or a new one in the
   place of the one unused for longest. 0 = every one is held. */
static struct node *node_for(int vol, int root, const struct med_entry *e,
                             const char *path)
{
    struct node *to = 0;

    for (int i = 0; i < NODES; i++) {
        struct node *n = &nodes[i];
        if (n->used && n->vol == vol && !n->removed && n->root == root &&
            (root || (n->e.at[0] == e->at[0] && n->e.at_off == e->at_off))) {
            n->touched = ++touches;
            return n;
        }
        if (!n->used) {
            if (!to || to->used)
                to = n;
        } else if ((!to || (to->used && n->touched < to->touched)) &&
                   !held(n)) {
            to = n;
        }
    }
    uint32_t len = (uint32_t)strlen(path) + 1;
    char *copy = to ? kmalloc(len) : 0;
    if (!copy) {
        fail(FS_EIO);
        return 0;
    }
    if (to->used) {
        discard(to);
        if (!on(vol)) {
            kfree(copy);
            return 0;
        }
    }
    memcpy(copy, path, len);
    memset(to, 0, sizeof(*to));
    to->used = 1;
    to->vol = vol;
    to->root = root;
    to->gen = ++node_gens;
    to->path = copy;
    to->touched = ++touches;
    to->e = *e;
    if (!root)
        fs_of(to)->file_of(e, &to->f);
    return to;
}

/* Its volume is gone, or it is not on it any more. Whoever has it open
   keeps a number that answers with an error. */
static void bury(struct node *n)
{
    n->vol = -1;
    n->f.dirty = 0;
    if (!held(n))
        discard(n);
}

static void drop_volume(int i)
{
    for (int k = 0; k < NODES; k++)
        if (nodes[k].used && nodes[k].vol == i)
            bury(&nodes[k]);
    vols[i].used = 0;
}

/* Somebody wrote to FAT volumes by path meanwhile (the installer, Mend,
   the shell's fatput), which knows nothing of the nodes: a file whose
   entry names other clusters now is another file */
static void compare(void)
{
    struct fat_entry e;
    for (int i = 0; i < NODES; i++) {
        struct node *n = &nodes[i];
        if (!n->used || n->vol < 0 || n->root || n->removed ||
            fs_of(n) != &med_fat)
            continue;
        const char *below = n->path;
        while (*below && *below != '/')
            below++;
        if (on(n->vol) && fat_stat(below, &e) &&
            e.at_lba == n->e.at[0] && e.at_off == n->e.at_off &&
            e.clus == n->e.clus && e.is_dir == n->e.is_dir) {
            if (!n->f.dirty) {
                n->e.size = n->e.valid = e.size;
                n->e.date = e.date;
                n->e.time = e.time;
                n->e.read_only = e.read_only != 0;
                fs_of(n)->file_of(&n->e, &n->f);
            }
            continue;
        }
        bury(n);
    }
}

/* What is plugged in, looked at again when something came or went */
static void look(void)
{
    uint32_t now = blk_changes();
    if (now != looked) {
        looked = now;
        for (int i = 0; i < VOLS; i++)
            if (vols[i].used && (blk_turn(vols[i].disk) != vols[i].turn ||
                                 (systems(vols[i].disk) && vols[i].fs &&
                                  !vols[i].fs->read_only))) {
                int lost = vols[i].fs &&
                           vols[i].fs->let_go(vols[i].disk, vols[i].lba, 0);
                printk("[ -- ] /media/%s is gone%s\n", vols[i].name,
                       lost ? ", before everything was written to it" : "");
                drop_volume(i);
            }
        for (int d = 0; d < blk_count() && d < BLK_MAX; d++) {
            uint32_t turn = blk_turn(d);
            if (!turn || (turn == scanned[d] && systems(d) == scanned_as[d]))
                continue;
            scanned[d] = turn;
            scanned_as[d] = systems(d);
            scan(d);
        }
    }
    if (fat_changes() != written) {
        written = fat_changes();
        compare();
    }
}

/* Into a call here: FAT's lock, and the volumes that are there now */
static int enter(void)
{
    if (fat_held())
        return fail(FS_EBUSY) + 1;
    fat_hold();
    look();
    return 1;
}

static int leave(int r)
{
    if (r < 0 && !fs_errno())
        fs_set_errno(FS_EIO);
    fat_turn_back();
    fat_let_go();
    return r;
}

int media_there(void)
{
    /* Not when somebody has the volumes: the installer has them for
       minutes, and this is asked for a listing of the root */
    if (blk_changes() != looked && !fat_busy() && enter())
        leave(0);
    for (int i = 0; i < VOLS; i++)
        if (vols[i].used && vols[i].fs)
            return 1;
    return 0;
}

/* --- Paths --------------------------------------------------------------- */

int media_may(int cwd, const char *path)
{
    if (media_slot(cwd))
        return 1;
    for (const char *p = path; *p; ) {
        while (*p == '/')
            p++;
        const char *word = p;
        while (*p && *p != '/')
            p++;
        if (p - word == 5 && !memcmp(word, "media", 5))
            return 1;
    }
    return 0;
}

/* Goes along 'path' from the absolute path in 'out', by its text alone:
   there are no symbolic links on either. 0, or -1 when it does not fit. */
static int follow(char *out, const char *path)
{
    uint32_t n = (uint32_t)strlen(out);
    while (n && out[n - 1] == '/')
        n--;
    while (*path) {
        while (*path == '/')
            path++;
        const char *word = path;
        while (*path && *path != '/')
            path++;
        uint32_t len = (uint32_t)(path - word);
        if (!len || (len == 1 && word[0] == '.'))
            continue;
        if (len == 2 && word[0] == '.' && word[1] == '.') {
            while (n && out[--n] != '/')
                ;
            continue;
        }
        if (n + 1 + len >= FS_PATH_MAX)
            return -1;
        out[n++] = '/';
        memcpy(out + n, word, len);
        n += len;
    }
    out[n] = '\0';
    return 0;
}

int media_where(int cwd, const char *path, char *out)
{
    int here = media_slot(cwd);

    out[0] = '\0';
    if (path[0] != '/' && fs_getpath(cwd, out, FS_PATH_MAX) < 0)
        return fail(FS_ENOENT);
    if (follow(out, path) < 0)
        return fail(FS_ENAMETOOLONG);
    if (memcmp(out, "/media", 6) || (out[6] && out[6] != '/')) {
        if (!here || path[0] == '/')
            return 0;
        if (!out[0]) {
            out[0] = '/';
            out[1] = '\0';
        }
        return 2;
    }
    if (!media_there())
        /* the system's own tree may have a folder of that name */
        return here && path[0] != '/' ? fail(FS_ENOENT) : 0;
    uint32_t n = (uint32_t)strlen(out + 6);
    for (uint32_t i = 0; i < n; i++)
        out[i] = out[i + 7];     /* "/media/A/b" -> "A/b" */
    out[n ? n - 1 : 0] = '\0';
    return 1;
}

/* What a path leads to */
struct spot {
    int vol;                     /* -1: /media itself */
    int root;                    /* the volume's own directory */
    int within;                  /* the way there leads through 'past' */
    const char *path;
    const char *name;            /* the last word of it */
    struct med_entry dir;        /* the directory it is in, or would be */
    struct med_entry e;
};

/* 1 = there; 0 = not there, but the directory it would be in is; -1 =
   nor that (fs_errno). 'past': a directory, noticed on the way. */
static int find(const char *path, struct spot *s, const struct med_entry *past)
{
    char word[MED_NAME_MAX];
    const char *p = path;
    int i, n = 0;

    memset(s, 0, sizeof(*s));
    s->path = path;
    s->vol = -1;
    if (!path[0])
        return 1;
    while (p[n] && p[n] != '/')
        n++;
    for (i = 0; i < VOLS; i++)
        if (vols[i].used && vols[i].fs &&
            strlen(vols[i].name) == (size_t)n && !memcmp(vols[i].name, p, (size_t)n))
            break;
    if (i == VOLS)
        return fail(FS_ENOENT);
    if (!on(i))
        return -1;
    s->vol = i;
    s->root = 1;
    s->e.is_dir = s->e.root = 1;
    for (p += n; *p; ) {
        p++;                     /* the '/' */
        s->name = p;
        s->dir = s->e;
        s->root = 0;
        for (n = 0; p[n] && p[n] != '/'; n++) {
            if (n == MED_NAME_MAX - 1)
                return fail(FS_ENAMETOOLONG);
            word[n] = p[n];
        }
        word[n] = '\0';
        p += n;
        int there = vols[i].fs->look(&s->dir, word, &s->e);
        if (there < 0)
            return fail(-there);
        if (!there) {
            fail(FS_ENOENT);
            return *p ? -1 : 0;
        }
        if (*p) {
            if (!s->e.is_dir)
                return fail(FS_ENOTDIR);
            s->within |= past && s->e.at[0] == past->at[0] &&
                         s->e.at_off == past->at_off;
        }
    }
    return 1;
}

/* The node of what was found, if it has one: a file being written has a
   size its entry does not know yet */
static struct node *known(int vol, const struct med_entry *e)
{
    for (int i = 0; i < NODES; i++)
        if (nodes[i].used && nodes[i].vol == vol && !nodes[i].removed &&
            !nodes[i].root && nodes[i].e.at[0] == e->at[0] &&
            nodes[i].e.at_off == e->at_off)
            return &nodes[i];
    return 0;
}

/* --- Time, as both write it ------------------------------------------------ */

/* Days since 1970 and back, on the calendar. The times are the clock on
   the wall where the file was written, and so is what the system's own
   files are stamped with (kernel/tfs4.c). (exFAT may say which zone that
   wall was in. A photo taken at noon says noon.) */
static int64_t days_of(int y, int m, int d)
{
    y -= m <= 2;
    int era = y / 400, yoe = y - era * 400;
    int doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    return (int64_t)era * 146097 + yoe * 365 + yoe / 4 - yoe / 100 + doy -
           719468;
}

static uint32_t when(const struct med_entry *e)
{
    uint16_t date = e->date, time = e->time;
    int m = date >> 5 & 15, d = date & 31;
    if (m < 1 || m > 12 || d < 1)
        return 0;                /* no time was ever written there */
    return (uint32_t)(days_of(1980 + (date >> 9), m, d) * 86400 +
                      (time >> 11) * 3600 + (time >> 5 & 63) * 60 +
                      (time & 31) * 2 + e->cs / 100);
}

static void stamp(int64_t t, uint16_t *date, uint16_t *time, uint8_t *cs)
{
    int64_t days = t / 86400, rest = t % 86400;
    if (t < 315532800) {         /* before 1980 there is nothing */
        days = 3652;
        rest = 0;
    }
    int64_t z = days + 719468;
    int era = (int)(z / 146097), doe = (int)(z - (int64_t)era * 146097);
    int yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    int doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    int mp = (5 * doy + 2) / 153, d = doy - (153 * mp + 2) / 5 + 1;
    int m = mp < 10 ? mp + 3 : mp - 9;
    int y = yoe + era * 400 + (m <= 2);
    if (y > 2107) {
        y = 2107;
        m = 12;
        d = 31;
    }
    *date = (uint16_t)((y - 1980) << 9 | m << 5 | d);
    *time = (uint16_t)(rest / 3600 << 11 | rest / 60 % 60 << 5 | rest % 60 / 2);
    *cs = rest % 2 ? 100 : 0;
}

/* --- What a thing is --------------------------------------------------------- */

static uint64_t ino_of(int vol, int root, const struct med_entry *e)
{
    if (vol < 0)
        return 1ull << 48;
    return (1ull << 48) + ((uint64_t)vols[vol].id << 37) +
           (root ? 0 : ((uint64_t)e->at[0] << 4 | e->at_off / 32) + 1);
}

static void describe(int vol, int root, const struct med_entry *e,
                     struct fs_stat *st)
{
    memset(st, 0, sizeof(*st));
    st->slot = -2;               /* (nobody opens a file by a stat) */
    st->ino = ino_of(vol, root, e);
    st->owner = vol < 0 ? 0 : task64_uid();
    st->gid = (uint32_t)st->owner;
    st->nlink = 1;
    if (vol < 0 || root || e->is_dir) {
        st->type = FS_T_DIR;
        st->mode = 0755;
    } else {
        st->type = FS_T_FILE;
        st->mode = e->read_only ? 0555 : 0755;
        st->size = e->size;
        st->blocks512 = (e->size + 511) / 512;
    }
    if (vol >= 0 && vols[vol].fs->read_only)
        st->mode = 0555;
    if (vol >= 0 && !root)
        st->atime = st->mtime = st->ctime = when(e);
}

int media_stat_path(const char *path, struct fs_stat *st)
{
    struct spot s;
    if (!enter())
        return -1;
    if (find(path, &s, 0) != 1)
        return leave(-1);
    struct node *n = s.vol >= 0 && !s.root ? known(s.vol, &s.e) : 0;
    if (n && !s.e.is_dir)
        s.e.size = n->f.size;
    describe(s.vol, s.root, &s.e, st);
    return leave(0);
}

int media_stat_slot(int slot, struct fs_stat *st)
{
    if (!enter())
        return -1;
    if (slot == MEDIA_SLOT) {
        describe(-1, 0, 0, st);
        return leave(0);
    }
    struct node *n = node_at(slot);
    if (!n || n->vol < 0)
        return leave(fail(FS_EIO));
    struct med_entry e = n->e;
    if (!e.is_dir)
        e.size = n->f.size;
    describe(n->vol, n->root, &e, st);
    return leave(0);
}

int64_t media_size(int slot)
{
    struct fs_stat st;
    return media_stat_slot(slot, &st) < 0 ? -1 : (int64_t)st.size;
}

int media_access(const char *path, int mode)
{
    struct spot s;
    if (!enter())
        return -1;
    if (find(path, &s, 0) != 1)
        return leave(-1);
    int why = (mode & 2) && s.vol >= 0 ? refused(s.vol, &s.e) : 0;
    return leave(why ? fail(why) : 0);
}

int media_getpath(int slot, char *buf, uint32_t cap)
{
    struct node *n = slot == MEDIA_SLOT ? 0 : node_at(slot);
    const char *path = n ? n->path : "";
    uint32_t len = (uint32_t)strlen(path);

    /* (no volume is looked at, and nothing sleeps: a node's path is only
       changed or freed under the big kernel lock, which this holds) */
    if ((slot != MEDIA_SLOT && !n) || 8 + len > cap) {
        buf[0] = '/';
        buf[1] = '\0';
        return fail(n ? FS_ENAMETOOLONG : FS_ENOENT);
    }
    memcpy(buf, "/media/", 7);
    memcpy(buf + 7, path, len + 1);
    if (!len)
        buf[6] = '\0';           /* "/media" */
    return (int)strlen(buf);
}

/* --- Names --------------------------------------------------------------- */

int media_open(const char *path, int create)
{
    struct spot s;
    if (!enter())
        return -1;
    int r = find(path, &s, 0);
    if (r == 1 && s.e.is_dir)
        return leave(fail(FS_EISDIR));
    if (r == 1 && s.vol < 0)
        return leave(fail(FS_EISDIR));
    if (r == 0 && create) {
        if (refused(s.vol, 0))
            return leave(fail(refused(s.vol, 0)));
        fs_set_errno(0);
        r = vols[s.vol].fs->make(&s.dir, s.name, 0, &s.e);
        if (r < 0)
            return leave(fail(-r));
        wrote(s.vol);
        r = 1;
    }
    struct node *n = r == 1 ? node_for(s.vol, 0, &s.e, path) : 0;
    return leave(n ? slot_of(n) : -1);
}

int media_mkdir(const char *path)
{
    struct spot s;
    if (!enter())
        return -1;
    int r = find(path, &s, 0);
    if (r == 1)
        return leave(fail(FS_EEXIST));
    if (r == 0) {
        if (refused(s.vol, 0))
            return leave(fail(refused(s.vol, 0)));
        fs_set_errno(0);
        r = vols[s.vol].fs->make(&s.dir, s.name, 1, &s.e);
        if (r < 0)
            return leave(fail(-r));
        wrote(s.vol);
    }
    return leave(r);
}

int media_chdir(const char *path, int *slot)
{
    struct spot s;
    if (!enter())
        return -1;
    if (find(path, &s, 0) != 1)
        return leave(-1);
    if (s.vol < 0) {
        *slot = MEDIA_SLOT;
        return leave(0);
    }
    if (!s.e.is_dir)
        return leave(fail(FS_ENOTDIR));
    struct node *n = node_for(s.vol, s.root, &s.e, path);
    if (!n)
        return leave(-1);
    *slot = slot_of(n);
    return leave(0);
}

/* What was found leaves its directory. The clusters of a file somebody
   has open go when it is closed. */
static int take(struct spot *s)
{
    const struct med_fs *fs = vols[s->vol].fs;
    struct node *n = known(s->vol, &s->e);
    struct med_file f;

    if (n && !n->e.is_dir && settle(n) < 0)
        return -1;
    if (!on(s->vol))
        return -1;
    fs->file_of(&s->e, &f);
    int r = fs->take(&s->dir, &s->e);
    if (r < 0)
        return fail(-r);
    wrote(s->vol);
    if (n && n->e.is_dir) {
        bury(n);                 /* somebody may be standing in it */
        n = 0;
    }
    if (n) {
        n->removed = 1;
        n->f.at[0] = 0;
        if (!held(n))
            discard(n);
        return 0;
    }
    fs->free(&f);
    return 0;
}

int media_unlink(const char *path)
{
    struct spot s;
    if (!enter())
        return -1;
    if (find(path, &s, 0) != 1)
        return leave(-1);
    if (s.vol < 0 || s.root)
        return leave(fail(FS_EPERM));    /* it goes when it is pulled out */
    if (refused(s.vol, 0))
        return leave(fail(refused(s.vol, 0)));
    if (s.e.is_dir && !vols[s.vol].fs->empty(&s.e))
        return leave(fail(FS_ENOTEMPTY));
    return leave(take(&s));
}

/* The paths of a directory that was renamed, and of everything open
   below it */
static void repath(int vol, const char *from, const char *to)
{
    uint32_t fl = (uint32_t)strlen(from), tl = (uint32_t)strlen(to);
    for (int i = 0; i < NODES; i++) {
        struct node *n = &nodes[i];
        if (!n->used || n->vol != vol || strlen(n->path) < fl ||
            memcmp(n->path, from, fl) || (n->path[fl] && n->path[fl] != '/'))
            continue;
        uint32_t rest = (uint32_t)strlen(n->path + fl) + 1;
        char *fresh = kmalloc(tl + rest);
        if (!fresh)
            continue;            /* (it goes on answering to the old one) */
        memcpy(fresh, to, tl);
        memcpy(fresh + tl, n->path + fl, rest);
        kfree(n->path);
        n->path = fresh;
    }
}

int media_rename(const char *from, const char *to)
{
    struct spot a, b;
    struct med_entry moved;

    if (!enter())
        return -1;
    if (find(from, &a, 0) != 1)
        return leave(-1);
    if (a.vol < 0 || a.root)
        return leave(fail(FS_EPERM));
    int r = find(to, &b, a.e.is_dir ? &a.e : 0);
    if (r < 0)
        return leave(-1);
    if (b.vol != a.vol)
        return leave(fail(FS_EXDEV));
    if (refused(a.vol, 0))
        return leave(fail(refused(a.vol, 0)));
    if (b.within)
        return leave(fail(FS_EINVAL));   /* into itself */
    int same = r == 1 && a.e.at[0] == b.e.at[0] && a.e.at_off == b.e.at_off;
    if (r == 1 && b.root)
        return leave(fail(FS_EEXIST));
    if (same && !strcmp(b.name, a.e.name))
        return leave(0);                 /* nothing to write twice */
    if (r == 1 && !same) {
        if (b.e.is_dir != a.e.is_dir)
            return leave(fail(b.e.is_dir ? FS_EISDIR : FS_ENOTDIR));
        if (b.e.is_dir && !vols[b.vol].fs->empty(&b.e))
            return leave(fail(FS_ENOTEMPTY));
        if (take(&b) < 0)
            return leave(-1);
    }
    if (!on(a.vol))
        return leave(-1);
    fs_set_errno(0);
    struct node *n = known(a.vol, &a.e);
    r = vols[a.vol].fs->move(&a.dir, &a.e, &b.dir, b.name, &moved);
    if (r < 0)
        return leave(fail(-r));
    wrote(a.vol);
    if (n) {
        n->e = moved;
        memcpy(n->f.at, moved.at, sizeof(moved.at));
        n->f.at_off = moved.at_off;
    }
    repath(a.vol, from, to);
    return leave(0);
}

int media_readdir_at(int slot, uint64_t *cursor, struct fs_dirent *e)
{
    /* Filled at the end, when nothing sleeps any more: the caller's is
       often one that every task's listing goes through */
    struct med_entry got;
    int vol = -1;

    if (!enter())
        return -1;
    if (slot == MEDIA_SLOT) {
        int i = (int)*cursor;
        while (i >= 0 && i < VOLS && !(vols[i].used && vols[i].fs))
            i++;
        if (i < 0 || i >= VOLS)
            return leave(0);
        memset(e, 0, sizeof(*e));
        memcpy(e->name, vols[i].name, strlen(vols[i].name) + 1);
        e->ino = ino_of(i, 1, 0);
        e->is_dir = 1;
        e->slot = -2;
        *cursor = (uint64_t)i + 1;
        return leave(1);
    }
    struct node *n = node_at(slot);
    uint32_t pos = (uint32_t)*cursor;
    if (!n || n->vol < 0)
        return leave(fail(FS_EIO));
    if (!n->root && !n->e.is_dir)
        return leave(fail(FS_ENOTDIR));
    vol = n->vol;
    if (!on(vol))
        return leave(-1);
    int more = fs_of(n)->next(&n->e, &pos, &got);
    if (more < 0)
        return leave(fail(-more));
    if (!more)
        /* The end, or a stick just pulled out: the next call knows */
        return leave(blk_turn(vols[vol].disk) == vols[vol].turn
                         ? 0 : fail(FS_EIO));
    n = known(vol, &got);
    leave(0);
    memset(e, 0, sizeof(*e));
    memcpy(e->name, got.name, strlen(got.name) + 1);
    e->size = got.is_dir ? 0 : n ? n->f.size : got.size;
    e->ino = ino_of(vol, 0, &got);
    e->is_dir = got.is_dir;
    e->slot = -2;
    *cursor = pos;
    return 1;
}

/* --- Contents -------------------------------------------------------------- */

/* The file behind a slot, its volume turned to. 0 = it has gone, or is
   none (fs_errno). */
static struct node *file_at(int slot)
{
    struct node *n = node_at(slot);
    if (!n || n->vol < 0) {
        fail(FS_EIO);
        return 0;
    }
    if (n->root || n->e.is_dir) {
        fail(FS_EISDIR);
        return 0;
    }
    return on(n->vol) ? n : 0;
}

int media_can_write(int slot)
{
    if (!enter())
        return 0;
    struct node *n = file_at(slot);
    if (n && refused(n->vol, &n->e))
        fail(refused(n->vol, &n->e));
    return leave(n && !refused(n->vol, &n->e));
}

int media_read_at(int slot, uint64_t off, void *buf, uint32_t len)
{
    if (!enter())
        return -1;
    struct node *n = file_at(slot);
    if (!n)
        return leave(-1);
    if (off >= n->f.size)
        return leave(0);
    int r = fs_of(n)->read(&n->f, off, buf, len);
    return leave(r < 0 ? fail(-r) : r);
}

int media_write_at(int slot, uint64_t off, const void *buf, uint32_t len)
{
    if (!enter())
        return -1;
    struct node *n = file_at(slot);
    if (!n)
        return leave(-1);
    if (refused(n->vol, &n->e))
        return leave(fail(refused(n->vol, &n->e)));
    int r = fs_of(n)->write(&n->f, off, buf, len);
    wrote(n->vol);
    return leave(r < 0 ? fail(-r) : r);
}

int media_truncate_to(int slot, uint64_t size)
{
    if (!enter())
        return -1;
    struct node *n = file_at(slot);
    if (!n)
        return leave(-1);
    if (refused(n->vol, &n->e))
        return leave(fail(refused(n->vol, &n->e)));
    int r = fs_of(n)->size(&n->f, size);
    n->e.clus = n->f.clus;       /* (its entry was changed there and then) */
    wrote(n->vol);
    return leave(r < 0 ? fail(-r) : 0);
}

static int set_time(struct node *n, int64_t mtime)
{
    uint16_t date, time;
    uint8_t cs;
    if (mtime == FS_TIME_OMIT)
        return 0;
    if (refused(n->vol, 0))
        return fail(refused(n->vol, 0));
    if (settle(n) < 0)           /* writing its entry later would stamp it */
        return -1;
    if (mtime == FS_TIME_NOW) {
        n->f.dirty = 1;
        return settle(n);
    }
    stamp(mtime, &date, &time, &cs);
    if (!on(n->vol) || fs_of(n)->set_time(&n->f, date, time, cs) < 0)
        return fail(FS_EIO);
    n->e.date = date;
    n->e.time = time;
    n->e.cs = cs;
    wrote(n->vol);
    return 0;
}

int media_futimes(int slot, int64_t mtime)
{
    if (!enter())
        return -1;
    struct node *n = file_at(slot);
    return leave(!n ? -1 : n->removed ? 0 : set_time(n, mtime));
}

int media_utimes(const char *path, int64_t mtime)
{
    struct spot s;
    if (!enter())
        return -1;
    if (find(path, &s, 0) != 1)
        return leave(-1);
    if (s.vol >= 0 && refused(s.vol, 0))
        return leave(fail(refused(s.vol, 0)));
    if (s.vol < 0 || s.e.is_dir)
        return leave(0);         /* taken, and kept nowhere */
    struct node *n = node_for(s.vol, 0, &s.e, path);
    return leave(n ? set_time(n, mtime) : -1);
}

void media_slot_closed(int slot)
{
    if (!enter())
        return;
    struct node *n = node_at(slot);
    if (n && !task64_slot_open(slot)) {
        settle(n);
        if (n->removed || (n->vol < 0 && !held(n)))
            discard(n);
    }
    leave(0);
}

/* --- Reaching the stick ---------------------------------------------------- */

static int put_down(void)
{
    int r = 0;
    for (int i = 0; i < NODES; i++)
        if (nodes[i].used && settle(&nodes[i]) < 0)
            r = -1;
    for (int i = 0; i < VOLS; i++)
        if (vols[i].used && vols[i].unflushed) {
            if (!on(i) || vols[i].fs->settle() < 0)
                r = -1;
            /* (some sticks refuse the command: they keep no cache) */
            blk_flush_on(vols[i].disk);
            vols[i].unflushed = 0;
        }
    writing = 0;
    return r;
}

int media_sync(void)
{
    if (!writing || fat_held())
        return 0;
    if (!enter())
        return -1;
    return leave(put_down());
}

/* A second after the last write, and at least every three seconds of a
   long one, what was written goes onto the medium: whoever sees that a
   copy is done pulls the stick out */
static void keeper(void *arg)
{
    (void)arg;
    for (;;) {
        task_sleep(500);
        uint32_t now = pit_ticks();
        if (writing && (now - wrote_last >= 100 || now - wrote_first >= 300))
            media_sync();
    }
}

static void keeper_start(void)
{
    static int started;
    if (!started && task_create("media", keeper, 0))
        started = 1;
}

void media_let_go(int disk)
{
    int mine = fat_held();
    if (!mine)
        fat_hold();
    for (int i = 0; i < VOLS; i++) {
        if (!vols[i].used || vols[i].disk != disk)
            continue;
        for (int k = 0; k < NODES; k++)
            if (nodes[k].used && nodes[k].vol == i)
                settle(&nodes[k]);
        if (vols[i].fs)
            vols[i].fs->let_go(disk, vols[i].lba, 1);
        drop_volume(i);
    }
    fat_turn_back();
    fat_put_away(disk);
    if (!mine)
        fat_let_go();
}

/* --- Made empty --------------------------------------------------------------- */

int media_format(uint32_t medium, int kind, const char *name)
{
    int disk = -1, r;

    if (!enter())
        return -FS_EBUSY;
    /* A number that belongs to one medium only: the stick somebody
       looked at when they said yes, not the one in its place by now */
    for (int d = 0; d < blk_count() && d < BLK_MAX; d++)
        if (medium && blk_turn(d) == medium && removable(d) && !systems(d))
            disk = d;
    r = disk < 0 ? FS_ENOENT : format_may(disk, kind, name);
    if (!r) {
        /* (whoever has a file open there finds it gone) */
        media_let_go(disk);
        printk("[ .. ] %s: erased, to be %s\n", blk_name_of(disk),
               kind == FORMAT_EXFAT ? "exFAT" : "FAT32");
        r = format_medium(disk, kind, name);
        if (r)
            printk("[ !! ] %s: it could not be written\n", blk_name_of(disk));
        /* and what it is now, before anybody asks */
        look();
    }
    leave(0);
    return -r;
}

/* --- For programs that show places ------------------------------------------ */

int media_info(int index, struct media_info *out, int count)
{
    static struct media_info said[VOLS];    /* as it was last */
    static int nsaid;
    int n = 0;

    /* The installer holds the volumes for minutes, and Files asks twice
       a second: what is known already will do */
    if (fat_busy()) {
        if (index < 0 || index >= nsaid)
            return 0;
        *out = said[index];
        return 1;
    }
    if (index < 0 || !enter())
        return 0;
    struct media_info now;
    memset(&now, 0, sizeof(now));
    for (int i = 0; i < VOLS; i++) {
        struct volume *v = &vols[i];
        if (!v->used || n++ != index)
            continue;
        if (v->fs) {
            memcpy(now.path, "/media/", 7);
            memcpy(now.path + 7, v->name, strlen(v->name) + 1);
        }
        memcpy(now.name, v->name, sizeof(v->name));
        memcpy(now.kind, v->kind, sizeof(v->kind));
        const char *where = blk_name_of(v->disk);
        for (uint32_t k = 0; where[k] && k + 1 < sizeof(now.where); k++)
            now.where[k] = where[k];
        now.total = v->bytes;
        now.free = ~0ull;
        now.medium_bytes = blk_sectors_of(v->disk) * 512ull;
        now.medium = removable(v->disk) ? v->turn : 0;
        now.is_card = blk_is_card(v->disk) != 0;
        now.read_only = v->fs && v->fs->read_only;
        if (now.read_only) {
            /* Files asks twice a second about each, and the NTFS driver
               knows one at a time: it is asked once */
            if (count && v->free == ~0ull && on(i))
                v->free = v->fs->free_bytes();
            now.free = v->free;
        } else if (v->fs && on(i) && (count || v->fs->free_known())) {
            now.free = v->fs->free_bytes();
        }
        said[index] = now;
        nsaid = index + 1 > nsaid ? index + 1 : nsaid;
        leave(0);
        *out = now;
        return 1;
    }
    if (index < nsaid)
        nsaid = index;
    leave(0);
    return 0;
}
