/* The file system's front
 *
 * Everything in the kernel reaches files through the fs_* calls of
 * fs.h, and they arrive here. This picks the format on the disk at
 * mount and hands each call to it (struct fs_backend): TFS4, the ext2
 * format (kernel/tfs4.c), or TFS3 (kernel/tfs3.c), the format before
 * it, which a disk is moved off at its first start (kernel/tfs3to4.c,
 * docs/tfs4-plan.md).
 *
 * What does not depend on the format lives here: whether there is a
 * file system at all, the API's own limits (a path fits FS_PATH_MAX),
 * a listing by index that does not start from the top on every call,
 * the kernel shell's conveniences in the root, and the fork in the tree
 * at /media, below which stand the sticks and memory cards that are
 * plugged in (kernel/media.c): a call whose path leads there, or whose
 * slot came from there, is handed over before this file system's lock
 * is taken, because what stands there has a lock of its own.
 *
 * And the file system's lock. Every call into a format is made under
 * it, so the formats themselves need not think about anyone else: one
 * call at a time, whichever core it comes from. It is a sleeping lock
 * (kernel/include/kmutex.h): a call that waits for it gives its core to
 * somebody else and, with it, the big kernel lock - interrupts stay on
 * throughout, where the formats used to turn them off for the length
 * of every call, disk reads included.
 *
 * A program's read and write, and a sync, go further: they give the
 * big kernel lock up for the length of their work (away(), below),
 * so a core writing a file back to the disk holds up nothing but the
 * file system - and the file system only for a batch at a time. The
 * order is always the big lock, then this one, then the block layer's;
 * work done away from the big lock never asks for it before letting go
 * of this one. The rest - opening, naming, listing - keeps the big
 * lock: a name looked up and a descriptor made for it are one step for
 * everybody else.
 */

#include "include/fs.h"
#include "include/fsbackend.h"
#include "include/tfs3.h"
#include "include/tfs4.h"
#include "include/tfs3to4.h"
#include "include/media.h"
#include "include/heap.h"
#include "include/bootsplash.h"
#include "include/part.h"
#include "include/gpt.h"
#include "include/string.h"
#include "include/printk.h"
#include "include/blk.h"
#include "include/task.h"
#include "include/kmutex.h"
#include "include/biglock.h"
#include "include/swap.h"
#include "include/io.h"
#include "../kernel64/task64.h"

static const struct fs_backend *be;

/* Why the call in progress failed: the calling task's, since two cores
   make calls at once and each reads its own reason back */
int fs_errno(void)
{
    return *task_fs_note();
}

void fs_set_errno(int e)
{
    *task_fs_note() = e;
}

static struct kmutex lock = KMUTEX_INIT("fs");

static void in(void)
{
    kmutex_lock(&lock);
}

static int out(int r)
{
    kmutex_unlock(&lock);
    return r;
}

/* A path the API takes: not empty, and short enough */
static int path_fits(const char *path)
{
    if (!path || !path[0]) {
        fs_set_errno(FS_ENOENT);
        return 0;
    }
    for (uint32_t i = 0; i < FS_PATH_MAX; i++)
        if (!path[i])
            return 1;
    fs_set_errno(FS_ENAMETOOLONG);
    return 0;
}

/* Every call starts with no reason to fail yet; one that fails without
   saying why says EIO rather than leave a stale reason behind. With no
   file system at all (a machine started from a disc, with no disk)
   nothing is there to be found: ENOENT, which is what a program looking
   for an optional file - musl's resolver and /etc/hosts - takes in its
   stride, where EIO stops it */
static int ready(void)
{
    fs_set_errno(0);
    if (!be) {
        fs_set_errno(FS_ENOENT);
        return 0;
    }
    return 1;
}

static int failed(int r)
{
    if (r < 0 && !fs_errno())
        fs_set_errno(FS_EIO);
    return r;
}

/* Whether the disk has never had anything written to it.
 *
 * "Blank" is answered conservatively, because the cost of getting it
 * wrong one way is a fresh disk the person has to format by hand, and
 * the other way is somebody's data. A partition table announces itself
 * with a signature in the last two bytes of sector zero; beyond that,
 * a disk anyone has ever used has SOMETHING in its first sixty-four
 * kilobytes - a boot sector, a superblock, a stray header. All zeros
 * there is what a new disk, and an image made by a test, looks like. */
static int disk_is_blank(void)
{
    static uint8_t probe[512];
    for (uint32_t lba = 0; lba < 128; lba++) {
        if (blk_read(lba, 1, probe) < 0)
            return 0;              /* cannot read it - certainly not ours */
        if (lba == 0 && probe[510] == 0x55 && probe[511] == 0xAA)
            return 0;              /* a partition table */
        for (int i = 0; i < 512; i++)
            if (probe[i])
                return 0;
    }
    return 1;
}

static void changed(void);
static void flusher_start(void);

/* The disk it is on (blk's numbering) */
static int be_disk = -1;

/* A file system to run on from now: a listing in progress belonged to
   the one before */
static int use(const struct fs_backend *b)
{
    be = b;
    be_disk = blk_current();
    blk_rewritten(be_disk);        /* not a medium any more, if it was one */
    changed();
    if (b->sync)
        flusher_start();
    return 1;
}

/* The file system run on until now, before another takes its place:
   what it holds in memory belongs on its disk, not on the next one */
static int closing;

static void leave(void)
{
    closing = 1;
    if (be && be->sync)
        be->sync(FS_SYNC_ALL);
    be = 0;
    closing = 0;
}

/* A disk about to be written over from its first sector (the
   installer's new partition table): the file system on it, when it is
   the one in use, writes back now - onto its own blocks, before they
   are anybody else's - and is let go of. Kept, it would write the rest
   later, from the flusher or the next sync, over the new table and
   whatever follows it. */
void fs_let_go(int disk)
{
    media_let_go(disk);
    in();
    if (be && be_disk == disk)
        leave();
    out(0);
}

/* The loading screen's line under the bar while a boot-time format runs */
static void moving(uint32_t done, uint32_t total)
{
    boot_splash_progress("Moving this disk to TFS4", done, total);
}

static void formatting(uint32_t done, uint32_t total)
{
    boot_splash_progress("Formatting the empty disk", done, total);
}

/* A start from the installer's stick or disc mounts nothing. Its first
 * screen says nothing has been written to this computer, and until the
 * person installs, nothing may be. Mounting alone writes: a move from
 * TFS3 begun or picked up again, an empty disk formatted, the swap file
 * made, the block cache's write-back. A laptop switched off during such
 * a move started it again at every start from the stick, where the
 * installer should have come up. The installed system finishes a move
 * at its own first start. The installer reads the disks through the
 * block layer and their tables (part.c, fat.c), which need no file
 * system, and formats its own when it is told to write
 * (fs_format_now). */
static int left_alone;

void fs_leave_alone(void)
{
    left_alone = 1;
}

int fs_left_alone(void)
{
    return left_alone;
}

/* What the disk holds decides, in this order:
 *
 *   a move from TFS3 that a start before this one began and did not
 *   finish (kernel/tfs3to4.c) - first, because the partition may be
 *   half TFS4 by now and would mount as such;
 *   TFS4, the whole disk labelled ThreadOS or a partition of our type;
 *   TFS3, which is moved to TFS4 there and then - and kept as it was,
 *   and run on, when the move cannot even begin;
 *   a blank disk, which becomes TFS4;
 *   anything else, which is somebody's and is left alone. */
static int decide(void)
{
    be = 0;
    if (!blk_present()) {
        printk("[ !! ] FS: there is no disk\n");
        return 0;
    }
    if (left_alone) {
        printk("[ -- ] FS: started to install - the disk is not mounted, "
               "and nothing is written to it unless somebody installs\n");
        return 0;
    }
    tfs4_format_progress = moving;
    if (tfs3to4_resume() > 0 || tfs4_mount())
        return use(&tfs4_backend);

    struct tfs3_where w;
    if (tfs3_probe(&w)) {
        int r = tfs3to4_migrate(&w);
        if (r > 0)
            return use(&tfs4_backend);
        if (r == 0 && tfs3_mount_at(w.base, w.sectors)) {
            printk("[ OK ] TFS3: still on %s %u, as it was\n",
                   w.partition ? "partition" : "the whole disk",
                   (uint32_t)w.partition);
            return use(&tfs3_backend);
        }
        return 0;
    }

    /* A disk that is not ours is NOT ours to take: a laptop's disk does
       not say TFS either, and formatting whatever did not would throw
       away its partition table, its Windows and everything on it in the
       first second of the first start. Only a genuinely blank disk is
       formatted without asking; the person who wants a used one says
       so with 'format'. */
    if (disk_is_blank()) {
        tfs4_format_progress = formatting;
        if (!tfs4_format(0, blk_sectors()) || !tfs4_mount())
            return 0;
        uint64_t total = 0;
        tfs4_backend.usage(0, &total);
        printk("[ OK ] TFS4: an empty disk formatted (%u blocks of %u B)\n",
               (uint32_t)total, tfs4_backend.block_size());
        return use(&tfs4_backend);
    }
    printk("[ !! ] FS: there IS something on the disk, and it is not a TFS - "
           "I am not touching it.\n");
    printk("       If the whole disk is to be ThreadOS', type "
           "'format' (it erases everything);\n");
    printk("       to take one partition - 'format N'.\n");
    return 0;
}

/* A format at boot - a move from TFS3, or a blank disk - is shown on
   the loading screen as it goes; one asked for later (the installer,
   'format') is not the loading screen's */
static int init(void)
{
    int r = decide();
    tfs4_format_progress = 0;
    return r;
}

int fs_init(void)
{
    in();
    return out(init());
}

int fs_ready(void)
{
    return be != 0;
}

int fs_disk(void)
{
    return be ? be_disk : -1;
}

int fs_busy(void)
{
    void *holder = __atomic_load_n(&lock.owner, __ATOMIC_RELAXED);
    return holder && !kmutex_mine(&lock);
}

/* The stretch 'partition' (0: the whole disk) covers, for a format.
   TFS4 is found by its partition's GPT type, so a partition must be in
   a GPT table, and becomes of our type before it is formatted. */
static int format_where(int partition, uint32_t *base, uint32_t *sectors)
{
    if (!blk_present())
        return 0;
    if (partition <= 0) {
        *base = 0;
        *sectors = blk_sectors();
        return 1;
    }
    struct partition pt;
    if (part_scan() < partition || !part_get(partition - 1, &pt) ||
        pt.start > 0xFFFFFFFFu || pt.sectors > 0xFFFFFFFFu)
        return 0;
    if (!part_is_gpt() || !pt.slot) {
        printk("[ !! ] TFS4 lives in a GPT partition; partition %u is in an "
               "MBR table\n", (uint32_t)partition);
        return 0;
    }
    if (memcmp(pt.type, "THREADOS-TFS", 12) &&
        gpt_set_type(pt.slot, gpt_type_threados()) < 0) {
        printk("[ !! ] TFS4: partition %u could not be made ThreadOS's\n",
               (uint32_t)partition);
        return 0;
    }
    *base = (uint32_t)pt.start;
    *sectors = (uint32_t)pt.sectors;
    return 1;
}

/* The swap file's pages travel by sector numbers (kernel/swap.c), so a
   format that lands on them is a format of programs' memory: they come
   back into memory first - or, when they do not fit, nothing is
   formatted. The new file system gets a swap file of its own after,
   unless the old one is still in use somewhere else. */
static int swap_away(uint64_t base, uint64_t sectors)
{
    if (swap_let_go(blk_current(), base, sectors) == 0)
        return 1;
    printk("[ !! ] The swap file lies there, and the pages in it do not fit "
           "in memory - nothing was formatted\n");
    return 0;
}

/* The installer's format - a 64th of the partition written, a minute
   and more on a big one - without the big kernel lock and with
   interrupts on. Held, it stopped every other program for as long:
   the compositor too, so the installer's window stood still at its
   last frame and could not show how far the format was. tfs4_format
   writes its disk by number, and the disk's own lock keeps its
   commands apart from anybody else's. Not on USB, whose host
   controller the other drivers drive under the big lock.

   The file system's lock stays ours throughout, so whoever wants a
   file meanwhile waits for the new file system rather than finding
   none; taking the big lock back while holding it cannot wait
   forever, because a holder of the big lock that wants this one
   sleeps for it (kmutex_lock), and sleeping lets the big lock go. */
static int format_away(uint32_t base, uint32_t sectors)
{
    if (blk_is_usb(blk_current()))
        return tfs4_format(base, sectors);
    irqflags_t flags = irq_save();
    int depth = biglock_release_all();
    __asm__ volatile("sti" ::: "memory");
    int ok = tfs4_format(base, sectors);
    __asm__ volatile("cli" ::: "memory");
    biglock_restore(depth);
    irq_restore(flags);
    return ok;
}

int fs_format_now(int partition)
{
    uint32_t base, sectors;
    media_let_go(blk_current());
    in();
    if (!format_where(partition, &base, &sectors) ||
        !swap_away(base, sectors))
        return out(0);
    leave();
    if (!format_away(base, sectors) || !tfs4_mount())
        return out(0);
    int ok = out(use(&tfs4_backend));
    swap_init();
    return ok;
}

int fs_format_tfs3(int partition)
{
    media_let_go(blk_current());
    in();
    /* where TFS3 puts itself is tfs3_format's own business: the whole
       disk is what may be written */
    if (!swap_away(0, blk_sectors()))
        return out(0);
    leave();
    if (!tfs3_format(partition))
        return out(0);
    int ok = out(use(&tfs3_backend));
    swap_init();
    return ok;
}

/* --- paths --- */

/* Where the last listing by index stopped. Programs and the desktop
   ask for entry 0, 1, 2 ... of one directory in turn; for each the
   cursor of the one before is enough to go on from, where starting
   from the top every time costs the square of the directory's size. */
static struct {
    int valid, dir, index;
    uint64_t cursor;
} last;


/* A change to what a directory holds: a listing in progress starts
   again from the top rather than skip or repeat an entry */
static void changed(void)
{
    last.valid = 0;
}

/* Whether a path leads under /media: 1 = yes, and *path is where there;
   0 = no, and *cwd and *path say where in this file system (they change
   when the way led out of /media); -1 = nowhere, fs_errno says why.
   *made is memory the caller frees once it is done with *path. */
static int led(int *cwd, const char **path, char **made)
{
    *made = 0;
    if (!*path || !(*path)[0] || !media_may(*cwd, *path))
        return 0;
    fs_set_errno(0);
    if (!path_fits(*path))
        return -1;
    char *to = kmalloc(FS_PATH_MAX);
    if (!to) {
        fs_set_errno(FS_EIO);
        return -1;
    }
    int r = media_where(*cwd, *path, to);
    if (media_slot(*cwd))
        *cwd = FS_ROOT;            /* (a path not from there is absolute) */
    if (r <= 0) {
        kfree(to);
        return r;
    }
    *path = *made = to;
    return r == 1;
}

/* With no file system of its own a machine still has a root when a
   stick is plugged in: with /media in it, and nothing else. Is 'path'
   that root? (Every other directory there is /media's own.) */
static int bare_root(const char *path)
{
    if (be || !path || !path[0])
        return 0;
    for (const char *p = path; *p; p++)
        if (*p != '/' && *p != '.')
            return 0;
    return media_there();
}

int fs_open(int cwd, const char *path, int create)
{
    char *made;
    int r = led(&cwd, &path, &made);
    if (r) {
        r = r < 0 ? r : media_open(path, create);
    } else {
        in();
        if (create)
            changed();
        r = out(ready() && path_fits(path)
                    ? failed(be->open(cwd, path, create)) : -1);
    }
    kfree(made);
    return r;
}

int fs_mkdir(int cwd, const char *path)
{
    char *made;
    int r = led(&cwd, &path, &made);
    if (r) {
        r = r < 0 ? r : media_mkdir(path);
    } else {
        in();
        changed();
        r = out(ready() && path_fits(path) ? failed(be->mkdir(cwd, path))
                                           : -1);
    }
    kfree(made);
    return r;
}

int fs_chdir(int cwd, const char *path, int *newcwd)
{
    char *made;
    int r = led(&cwd, &path, &made);
    if (r) {
        r = r < 0 ? r : media_chdir(path, newcwd);
    } else if (bare_root(path)) {
        *newcwd = FS_ROOT;
    } else {
        in();
        r = out(ready() && path_fits(path)
                    ? failed(be->chdir(cwd, path, newcwd)) : -1);
    }
    kfree(made);
    return r;
}

int fs_unlink(int cwd, const char *path)
{
    char *made;
    int r = led(&cwd, &path, &made);
    if (r) {
        r = r < 0 ? r : media_unlink(path);
    } else {
        in();
        changed();
        r = out(ready() && path_fits(path) ? failed(be->unlink(cwd, path))
                                           : -1);
    }
    kfree(made);
    return r;
}

int fs_rename(int cwd, const char *from, const char *to)
{
    char *made_from, *made_to = 0;
    int cwd_to = cwd, a = led(&cwd, &from, &made_from);
    int b = a < 0 ? a : led(&cwd_to, &to, &made_to), r = -1;
    if (a >= 0 && b >= 0 && a != b) {
        /* From one file system to another nothing can be moved, only
           copied: whoever asked does that (mv, Files) */
        fs_set_errno(FS_EXDEV);
    } else if (a > 0 && b > 0) {
        r = media_rename(from, to);
    } else if (a == 0 && b == 0) {
        in();
        changed();
        r = out(ready() && path_fits(from) && path_fits(to)
                    ? failed(be->rename(cwd, from, to)) : -1);
    }
    kfree(made_from);
    kfree(made_to);
    return r;
}

int fs_getpath(int slot, char *buf, uint32_t cap)
{
    if (!buf || cap < 2)
        return -1;
    if (media_slot(slot))
        return media_getpath(slot, buf, cap);
    in();
    if (!be || slot == FS_ROOT || slot < 0) {
        buf[0] = '/';
        buf[1] = '\0';
        return out(1);
    }
    return out(be->getpath(slot, buf, cap));
}

/* That root, which is on no disk */
static void root_stat(struct fs_stat *st)
{
    memset(st, 0, sizeof(*st));
    st->slot = FS_ROOT;
    st->ino = 2;
    st->type = FS_T_DIR;
    st->mode = 0755;
    st->nlink = 1;
}

int fs_stat_path(int cwd, const char *path, struct fs_stat *st)
{
    char *made;
    int r = led(&cwd, &path, &made);
    if (r) {
        r = r < 0 || !st ? -1 : media_stat_path(path, st);
    } else if (st && bare_root(path)) {
        root_stat(st);
    } else {
        in();
        r = out(ready() && path_fits(path) && st
                    ? failed(be->stat_path(cwd, path, st)) : -1);
    }
    kfree(made);
    return r;
}

int fs_stat_slot(int slot, struct fs_stat *st)
{
    if (media_slot(slot))
        return st ? media_stat_slot(slot, st) : -1;
    in();
    return out(be && st ? be->stat_slot(slot, st) : -1);
}

int fs_lstat_path(int cwd, const char *path, struct fs_stat *st)
{
    char *made;
    int r = led(&cwd, &path, &made);
    if (r) {
        r = r < 0 || !st ? -1 : media_stat_path(path, st);
    } else if (st && bare_root(path)) {
        root_stat(st);
    } else {
        in();
        r = out(ready() && path_fits(path) && st
                    ? failed(be->lstat_path(cwd, path, st)) : -1);
    }
    kfree(made);
    return r;
}

/* --- POSIX's metadata --- */

int fs_open_mode(int cwd, const char *path, int create, uint32_t mode)
{
    char *made;
    int r = led(&cwd, &path, &made);
    if (r) {
        r = r < 0 ? r : media_open(path, create);
    } else {
        in();
        if (create)
            changed();
        r = out(ready() && path_fits(path)
                    ? failed(be->open_mode(cwd, path, create, mode)) : -1);
    }
    kfree(made);
    return r;
}

int fs_mkdir_mode(int cwd, const char *path, uint32_t mode)
{
    char *made;
    int r = led(&cwd, &path, &made);
    if (r) {
        r = r < 0 ? r : media_mkdir(path);
    } else {
        in();
        changed();
        r = out(ready() && path_fits(path)
                    ? failed(be->mkdir_mode(cwd, path, mode)) : -1);
    }
    kfree(made);
    return r;
}

/* The calls on a path find the slot first; a symbolic link is
   followed, as chmod, chown and utimes do. Under the lock, which the
   caller then keeps for the change itself. */
static int slot_at(int cwd, const char *path)
{
    if (!ready() || !path_fits(path))
        return -2;
    int slot = be->resolve(cwd, path, 1);
    if (slot == -2 && !fs_errno())
        fs_set_errno(FS_ENOENT);
    return slot;
}

/* FAT keeps no owners and no permissions. Asked for on a file that is
   there they are taken and kept nowhere, as on TFS3: a copy that keeps
   both ('cp -p', tar) is not to fail for it. */
static int kept_nowhere(const char *path)
{
    struct fs_stat st;
    return media_stat_path(path, &st);
}

int fs_chmod(int cwd, const char *path, uint32_t mode)
{
    char *made;
    int r = led(&cwd, &path, &made);
    if (r) {
        r = r < 0 ? r : kept_nowhere(path);
    } else {
        in();
        int slot = slot_at(cwd, path);
        r = out(slot == -2 ? -1 : failed(be->chmod(slot, mode)));
    }
    kfree(made);
    return r;
}

int fs_fchmod(int slot, uint32_t mode)
{
    if (media_slot(slot))
        return 0;
    in();
    return out(ready() ? failed(be->chmod(slot, mode)) : -1);
}

int fs_chown(int cwd, const char *path, int uid, int gid)
{
    char *made;
    int r = led(&cwd, &path, &made);
    if (r) {
        r = r < 0 ? r : kept_nowhere(path);
    } else {
        in();
        int slot = slot_at(cwd, path);
        r = out(slot == -2 ? -1 : failed(be->chown(slot, uid, gid)));
    }
    kfree(made);
    return r;
}

int fs_utimes(int cwd, const char *path, int64_t atime, int64_t mtime)
{
    char *made;
    int r = led(&cwd, &path, &made);
    if (r) {
        r = r < 0 ? r : media_utimes(path, mtime);
    } else {
        in();
        int slot = slot_at(cwd, path);
        r = out(slot == -2 ? -1 : failed(be->utimes(slot, atime, mtime)));
    }
    kfree(made);
    return r;
}

int fs_futimes(int slot, int64_t atime, int64_t mtime)
{
    if (media_slot(slot))
        return media_futimes(slot, mtime);
    in();
    return out(ready() ? failed(be->utimes(slot, atime, mtime)) : -1);
}

int fs_link(int cwd, const char *from, const char *to)
{
    char *made_from, *made_to = 0;
    int cwd_to = cwd, a = led(&cwd, &from, &made_from);
    int b = a < 0 ? a : led(&cwd_to, &to, &made_to), r = -1;
    if (a > 0 || b > 0) {
        /* FAT has no way to give a file two names */
        fs_set_errno(a != b ? FS_EXDEV : FS_EPERM);
    } else if (a == 0 && b == 0) {
        in();
        changed();
        r = out(ready() && path_fits(from) && path_fits(to)
                    ? failed(be->link(cwd, from, to)) : -1);
    }
    kfree(made_from);
    kfree(made_to);
    return r;
}

int fs_symlink(int cwd, const char *target, const char *path)
{
    char *made;
    int r = led(&cwd, &path, &made);
    if (r) {
        if (r > 0)
            fs_set_errno(FS_EPERM);        /* nor to point at another */
        r = -1;
    } else {
        in();
        changed();
        r = out(ready() && path_fits(target) && path_fits(path)
                    ? failed(be->symlink(cwd, target, path)) : -1);
    }
    kfree(made);
    return r;
}

int fs_readlink(int cwd, const char *path, char *buf, uint32_t cap)
{
    char *made;
    int r = led(&cwd, &path, &made);
    if (r) {
        if (r > 0 && kept_nowhere(path) == 0)
            fs_set_errno(FS_EINVAL);       /* there, and not a link */
        r = -1;
    } else {
        in();
        r = out(ready() && path_fits(path) && buf && cap
                    ? failed(be->readlink(cwd, path, buf, cap)) : -1);
    }
    kfree(made);
    return r;
}

int fs_access(int cwd, const char *path, int mode)
{
    char *made;
    int r = led(&cwd, &path, &made);
    if (r) {
        r = r < 0 ? r : media_access(path, mode);
    } else {
        in();
        r = out(ready() && path_fits(path)
                    ? failed(be->access(cwd, path, mode)) : -1);
    }
    kfree(made);
    return r;
}

/* --- listings --- */

/* The cursor that says /media was given, after everything the format
   has in the root: a number no format hands out */
#define PAST_MEDIA (1ull << 63)

/* The next entry of one of this file system's directories, under its
   lock. 'media': whether the root is to show a folder of that name - it
   stands on no disk, and is there as long as a stick is. */
static int next_entry(int dir, uint64_t *cursor, struct fs_dirent *e,
                      int media)
{
    if (dir == FS_ROOT && *cursor == PAST_MEDIA)
        return 0;
    int r = be ? be->readdir_at(dir, cursor, e) : -1;
    if (dir != FS_ROOT || !media || r > 0 || (be && r < 0))
        return r;
    struct fs_stat st;
    if (be && be->stat_path(FS_ROOT, "/media", &st) == 0)
        return 0;                          /* (listed already) */
    fs_set_errno(0);
    memset(e, 0, sizeof(*e));
    memcpy(e->name, "media", 6);
    e->is_dir = 1;
    e->slot = MEDIA_SLOT;
    e->ino = 1ull << 48;
    *cursor = PAST_MEDIA;
    return 1;
}

int fs_readdir_at(int dir, uint64_t *cursor, struct fs_dirent *e)
{
    if (!cursor || !e)
        return -1;
    if (media_slot(dir))
        return media_readdir_at(dir, cursor, e);
    int media = dir == FS_ROOT && media_there();
    in();
    return out(next_entry(dir, cursor, e, media));
}

static int readdir_index(int dir, int index, char *name, uint64_t *size,
                         int *is_d, int media)
{
    if (index < 0)
        return 0;
    static struct fs_dirent e;
    uint64_t cursor = 0;
    int at = 0;
    if (last.valid && last.dir == dir && last.index <= index) {
        cursor = last.cursor;
        at = last.index;
    }
    for (;;) {
        int r = media_slot(dir) ? media_readdir_at(dir, &cursor, &e)
                                : next_entry(dir, &cursor, &e, media);
        if (r != 1) {
            last.valid = 0;
            return 0;
        }
        if (at == index)
            break;
        at++;
    }
    last.valid = 1;
    last.dir = dir;
    last.index = index + 1;
    last.cursor = cursor;
    if (name)
        memcpy(name, e.name, strlen(e.name) + 1);
    if (size)
        *size = e.size;
    if (is_d)
        *is_d = e.is_dir;
    return 1;
}

int fs_readdir(int dir, int index, char *name, uint64_t *size, int *is_d)
{
    if (media_slot(dir))
        return readdir_index(dir, index, name, size, is_d, 0);
    int media = dir == FS_ROOT && media_there();
    in();
    return out(readdir_index(dir, index, name, size, is_d, media));
}

/* --- by slot --- */

int64_t fs_size(int slot)
{
    if (media_slot(slot))
        return media_size(slot);
    in();
    int64_t r = be ? be->size(slot) : -1;
    out(0);
    return r;
}

int fs_owner(int slot)
{
    if (media_slot(slot))
        return task64_uid();       /* whoever has the stick in their hand */
    in();
    return out(be ? be->owner(slot) : -1);
}

int fs_can_write(int slot)
{
    if (media_slot(slot))
        return media_can_write(slot);
    in();
    return out(be ? be->can_write(slot) : 0);
}

int fs_set_owner(int slot, int uid)
{
    if (media_slot(slot))
        return 0;
    in();
    return out(be ? be->set_owner(slot, uid) : -1);
}

int fs_truncate(int slot)
{
    return fs_truncate_to(slot, 0);
}

int fs_truncate_to(int slot, uint64_t size)
{
    if (media_slot(slot))
        return media_truncate_to(slot, size);
    in();
    return out(be ? be->truncate_to(slot, size) : -1);
}

void fs_slot_closed(int slot)
{
    if (media_slot(slot)) {
        media_slot_closed(slot);
        return;
    }
    in();
    if (be)
        be->slot_closed(slot);
    out(0);
}

int fs_read_at(int slot, uint64_t off, void *buf, uint32_t len)
{
    if (media_slot(slot))
        return media_read_at(slot, off, buf, len);
    in();
    return out(be ? be->read_at(slot, off, buf, len) : -1);
}

int fs_write_at(int slot, uint64_t off, const void *buf, uint32_t len)
{
    if (media_slot(slot))
        return media_write_at(slot, off, buf, len);
    in();
    return out(be ? be->write_at(slot, off, buf, len) : -1);
}

/* --- away from the big kernel lock --- */

/* The slots in the middle of a read or a write that gave the big lock
   up. While a slot is here, a close on another thread (the descriptor
   gone, but not the call using it) does not free an unlinked file's
   blocks under that call's feet: the format asks fs_slot_busy, and the
   release it was refused is made when the last such call is done.
   Under the big lock. */
#define PINS 32
static struct {
    int slot, users, asked;
} pins[PINS];

static int pin(int slot)
{
    int free = -1;
    for (int i = 0; i < PINS; i++) {
        if (pins[i].users && pins[i].slot == slot) {
            pins[i].users++;
            return i;
        }
        if (!pins[i].users && free < 0)
            free = i;
    }
    if (free >= 0) {
        pins[free].slot = slot;
        pins[free].users = 1;
        pins[free].asked = 0;
    }
    return free;
}

static void unpin(int i)
{
    if (--pins[i].users > 0 || !pins[i].asked)
        return;
    pins[i].asked = 0;
    fs_slot_closed(pins[i].slot);
}

int fs_slot_busy(int slot)
{
    int busy = task64_slot_open(slot);
    for (int i = 0; i < PINS; i++)
        if (pins[i].users && pins[i].slot == slot) {
            pins[i].asked = 1;
            busy = 1;
        }
    return busy;
}

/* Not while a file system is being left: a write let in then would go
   into a cache about to be dropped */
void fs_let_others_in(void)
{
    if (!closing)
        kmutex_yield(&lock);
}

/* Whether the format in use may be worked on without the big lock: it
   has to reach its disk by number, and the disk must not be on USB,
   whose host controller other drivers drive under the big lock */
static int may_go(void)
{
    return be && be->own_disk && !blk_is_usb(be_disk);
}

struct away {
    int depth;                   /* the big lock's, to take back */
    irqflags_t flags;
    int gone;                    /* whether it was given up at all */
};

/* Into the file system's lock - without the big lock and with
   interrupts on, when the format allows it, else with both as they
   were. The format may change while the call waits (a format, a
   disk let go of): asked again once the lock is ours. */
static void go(struct away *a)
{
    a->gone = 0;
    if (!may_go()) {
        in();
        return;
    }
    a->flags = irq_save();
    a->depth = biglock_release_all();
    __asm__ volatile("sti" ::: "memory");
    in();
    a->gone = 1;
    if (may_go())
        return;
    kmutex_unlock(&lock);
    __asm__ volatile("cli" ::: "memory");
    biglock_restore(a->depth);
    irq_restore(a->flags);
    a->gone = 0;
    in();
}

/* And back: this lock let go of before the big one is taken again */
static void back(struct away *a)
{
    kmutex_unlock(&lock);
    if (!a->gone)
        return;
    __asm__ volatile("cli" ::: "memory");
    biglock_restore(a->depth);
    irq_restore(a->flags);
}

static int rw_away(int slot, uint64_t *pos, void *buf, uint32_t len,
                   int write)
{
    if (media_slot(slot)) {
        /* With the big lock, which the USB host controller is driven
           under; waiting for a stick lets go of it by itself */
        int n = write ? media_write_at(slot, *pos, buf, len)
                      : media_read_at(slot, *pos, buf, len);
        if (n > 0)
            *pos += (uint64_t)n;
        return n;
    }
    int p = pin(slot);
    struct away a;
    if (p >= 0)
        go(&a);
    else
        in();                    /* no room to note it: the old way */
    int n = -1;
    if (be) {
        uint64_t at = *pos;
        n = write ? be->write_at(slot, at, buf, len)
                  : be->read_at(slot, at, buf, len);
        if (n > 0)
            *pos = at + (uint64_t)n;
    }
    if (p >= 0) {
        back(&a);
        unpin(p);
    } else {
        out(0);
    }
    return n;
}

int fs_read_away(int slot, uint64_t *pos, void *buf, uint32_t len)
{
    return rw_away(slot, pos, buf, len, 0);
}

int fs_write_away(int slot, uint64_t *pos, const void *buf, uint32_t len)
{
    return rw_away(slot, pos, (void *)buf, len, 1);
}

/* --- raw blocks --- */

/* The format's constant, asked from page faults that take no lock:
   it steps into no state */
uint32_t fs_block_size(void)
{
    const struct fs_backend *b = be;
    return b ? b->block_size() : 0;
}

uint32_t fs_file_block(int slot, uint32_t index, int alloc)
{
    if (media_slot(slot))
        return 0;                  /* no block of this file system's: such a
                                      file is read, not mapped */
    in();
    uint32_t r = be ? be->file_block(slot, index, alloc) : 0;
    out(0);
    return r;
}

uint32_t fs_block_lba(uint32_t block)
{
    in();
    uint32_t r = be ? be->block_lba(block) : 0;
    out(0);
    return r;
}

int fs_block_fill(uint32_t block, void *dst)
{
    in();
    if (!be)
        return out(-1);
    if (be->block_fill)
        return out(be->block_fill(block, dst));
    return out(blk_read_on(be_disk, be->block_lba(block),
                           be->block_size() / 512, dst));
}

int fs_block_store(uint32_t block, const void *src)
{
    in();
    if (!be)
        return out(-1);
    if (be->block_store)
        return out(be->block_store(block, src));
    return out(blk_write_on(be_disk, be->block_lba(block),
                            be->block_size() / 512, src));
}

/* All of it under the file system's lock: the cache writes blocks back
   from another core whenever it likes, and one it wrote between the
   saving and the putting back would be undone by the putting back.
   Held to the end, the sector is as it was before anyone can look, so
   a copy of it the cache keeps is still true and needs no forgetting. */
int fs_lend_sector(int d, uint32_t lba, const void *pattern, void *back)
{
    static uint8_t kept[512];
    in();
    if (blk_read_on(d, lba, 1, kept) < 0)
        return out(-1);
    int r = blk_write_on(d, lba, 1, pattern) < 0 ||
            blk_read_on(d, lba, 1, back) < 0 ? -2 : 0;
    if (blk_write_on(d, lba, 1, kept) < 0)
        r = -3;
    /* Some USB bridges refuse a flush; the device has taken the writes
       either way, and a failed flush is no reason to call them undone */
    blk_flush_on(d);
    return out(r);
}

/* --- writing back --- */

static int sync_away(int how)
{
    struct away a;
    go(&a);
    int r = be && be->sync ? be->sync(how) : 0;
    back(&a);
    return r;
}

int fs_sync(void)
{
    int media = media_sync(), r = sync_away(FS_SYNC_ALL);
    return media < 0 ? media : r;
}

/* The last one keeps the big lock: nothing else is to run after it */
int fs_shutdown(void)
{
    media_sync();
    in();
    return out(be && be->sync ? be->sync(FS_SYNC_DOWN) : 0);
}

/* Twice a second a look at whether the file system has changes to
   write back: it decides whether it is time */
static void flusher(void *arg)
{
    (void)arg;
    for (;;) {
        task_sleep(500);
        sync_away(FS_SYNC_IDLE);
    }
}

static void flusher_start(void)
{
    static int started;
    if (!started && task_create("fsflush", flusher, 0))
        started = 1;
}

void fs_usage(uint64_t *used, uint64_t *total)
{
    if (used)
        *used = 0;
    if (total)
        *total = 0;
    in();
    if (be)
        be->usage(used, total);
    out(0);
}

/* --- the kernel shell's conveniences, in the root --- */

int fs_write(const char *name, const void *data, uint32_t len)
{
    int idx = fs_open(FS_ROOT, name, 1);
    if (idx < 0)
        return -1;
    fs_truncate(idx);
    return fs_write_at(idx, 0, data, len) < 0 ? -1 : 0;
}

int fs_read(const char *name, void *buf, uint32_t max)
{
    int idx = fs_open(FS_ROOT, name, 0);
    if (idx < 0)
        return -1;
    return fs_read_at(idx, 0, buf, max);
}

void fs_list(void)
{
    if (!be) {
        printk("FS: there is no disk\n");
        return;
    }
    static char name[FS_NAME_LEN + 1];
    uint64_t size;
    int is_d;
    int n = 0;
    printk("Root directory:\n");
    for (int i = 0; fs_readdir(FS_ROOT, i, name, &size, &is_d); i++) {
        if (is_d)
            printk("  %s/\n", name);
        else
            printk("  %s  (%u B)\n", name, (uint32_t)size);
        n++;
    }
    if (!n)
        printk("  (empty)\n");
}
