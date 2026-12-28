/* kernel/tfs4.c against damaged disks
 *
 * A disk is input like any other: somebody else's machine wrote it, or
 * nobody did and it is just broken. The whole image is the case: it is
 * the disk behind blk_read, TFS4 mounts it as the system does, and
 * everything it says is there is walked - every directory listed and
 * each one's path asked, every name looked up again by its path and
 * through ".." and its symbolic links, every file read at its start, in
 * its middle and at its end, its blocks asked the way a mapping asks.
 * Then it is written: a file made, filled past its direct blocks,
 * cut back, moved into a new directory, the first file found renamed
 * and removed, a directory moved, a swap file reserved - on a damaged
 * disk the bitmaps, counts and directories the writing trusts are
 * damaged too. The sanitizers watch every read and write; a mount that
 * fails is a fine answer.
 *
 * The block cache (kernel/bcache.c) runs with eight blocks, so that it
 * writes back - in the order it keeps - all the time. With TFS4_CRASH
 * set, every write and disk flush after the mount is logged to
 * $TFS4_CRASH.log over the image as it was then ($TFS4_CRASH.base):
 * scripts/fuzz_parsers.py replays them, stopping after each, and asks
 * e2fsck what a machine switched off there would find.
 *
 * Built by scripts/fuzz_parsers.py with stand-ins for the block layer,
 * page frames, the clock, the partition table and the task's rights
 * (none of which the image can reach). Usage: tfs4_harness <image>
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>

#include "include/tfs4.h"
#include "include/bcache.h"
#include "include/rtc.h"

static unsigned char *disk;
static size_t disk_len;
static FILE *crash_log;

int blk_present(void) { return 1; }
uint32_t blk_sectors(void) { return (uint32_t)(disk_len / 512); }
int blk_current(void) { return 0; }
int blk_use(int i) { return i == 0 ? 0 : -1; }

int blk_flush(void)
{
    if (crash_log)
        fputc('F', crash_log);
    return 0;
}

/* The cache's frames, below 4 GiB as the kernel's are: it keeps their
   addresses in 32 bits */
static unsigned char *arena;
static uint32_t arena_used;
#define ARENA_FRAMES 1024

uint32_t pmm_alloc_frame(void)
{
    if (!arena) {
        arena = mmap(0, ARENA_FRAMES * 4096, PROT_READ | PROT_WRITE,
                     MAP_PRIVATE | MAP_ANONYMOUS | MAP_32BIT, -1, 0);
        if (arena == MAP_FAILED) {
            arena = 0;
            return 0;
        }
    }
    if (arena_used >= ARENA_FRAMES)
        return 0;
    return (uint32_t)(uintptr_t)(arena + 4096 * arena_used++);
}

uint32_t pmm_ram_kib(void) { return 65536; }
static uint32_t clock_ticks;
uint32_t pit_ticks(void) { return clock_ticks; }

int blk_read(uint32_t lba, uint32_t count, void *buf)
{
    if ((uint64_t)(lba + (uint64_t)count) * 512 > disk_len)
        return -1;
    memcpy(buf, disk + (size_t)lba * 512, (size_t)count * 512);
    return 0;
}

int blk_write(uint32_t lba, uint32_t count, const void *buf)
{
    if ((uint64_t)(lba + (uint64_t)count) * 512 > disk_len)
        return -1;
    memcpy(disk + (size_t)lba * 512, buf, (size_t)count * 512);
    if (crash_log) {
        fputc('W', crash_log);
        fwrite(&lba, 4, 1, crash_log);
        fwrite(&count, 4, 1, crash_log);
        fwrite(buf, 512, count, crash_log);
    }
    return 0;
}

/* kernel/fs.c's side of a format's work: what is open is what the
   harness opened, and nobody waits for the file system here */
int fs_slot_busy(int slot) { return task64_slot_open(slot); }
void fs_let_others_in(void) {}

/* The block cache names its disk (kernel/bcache.c); here there is one */
int blk_read_on(int d, uint32_t lba, uint32_t count, void *buf)
{
    return d == 0 ? blk_read(lba, count, buf) : -1;
}

int blk_write_on(int d, uint32_t lba, uint32_t count, const void *buf)
{
    return d == 0 ? blk_write(lba, count, buf) : -1;
}

int blk_flush_on(int d)
{
    return d == 0 ? blk_flush() : -1;
}

/* From here on every write is one a crash may stop after */
static void crash_start(void)
{
    const char *at = getenv("TFS4_CRASH");
    if (!at)
        return;
    static char name[4096];
    snprintf(name, sizeof(name), "%s.base", at);
    FILE *f = fopen(name, "wb");
    if (!f)
        return;
    fwrite(disk, 1, disk_len, f);
    fclose(f);
    snprintf(name, sizeof(name), "%s.log", at);
    crash_log = fopen(name, "wb");
}

void rtc_read(struct rtc_time *t)
{
    t->year = 2026;
    t->month = 11;
    t->day = 19;
    t->hour = t->min = t->sec = 0;
}

void random_bytes(void *out, uint32_t n) { memset(out, 0x5A, n); }
static int held = 12;                      /* a file "still open" */
int task64_slot_open(int slot) { return slot == held; }
int task64_umask(void) { return 022; }
static int last_err;                       /* kernel/fs.c's, for tfs4.c */
void fs_set_errno(int e) { last_err = e; }
int fs_errno(void) { return last_err; }
int user_is_system_file(const char *n) { return !strcmp(n, "system.cfg"); }

int part_scan(void) { return 0; }
int part_get(int i, struct partition *p) { (void)i; (void)p; return 0; }
int task64_level(void) { return 2; }      /* the administrator: sees all */
int task64_uid(void) { return 0; }
int printk(const char *fmt, ...) { (void)fmt; return 0; }

static const struct fs_backend *b = &tfs4_backend;
static long budget = 4000;                /* entries walked, at most */
static long files_read;
static char path[FS_PATH_MAX];
static char first_file[FS_PATH_MAX];

static void walk(int dir, int depth)
{
    if (depth > 24 || budget <= 0)
        return;
    static struct fs_dirent e;
    char *mine = malloc(FS_PATH_MAX);
    b->getpath(dir, mine, FS_PATH_MAX);
    uint64_t cursor = 0;
    int r;
    while (budget-- > 0 && (r = b->readdir_at(dir, &cursor, &e)) == 1) {
        size_t n = strlen(mine);
        if (n + 1 + strlen(e.name) + 1 > FS_PATH_MAX)
            continue;
        snprintf(path, sizeof(path), "%s/%s", n > 1 ? mine : "", e.name);
        struct fs_stat st;
        if (b->stat_path(FS_ROOT, path, &st) == 0 && st.type == FS_T_DIR) {
            int sub;
            if (b->chdir(FS_ROOT, path, &sub) == 0 && sub != dir) {
                int back;
                b->chdir(sub, "..", &back);
                walk(sub, depth + 1);
            }
            continue;
        }
        int f = b->open(FS_ROOT, path, 0);
        if (f < 0)
            continue;
        if (!first_file[0])
            memcpy(first_file, path, strlen(path) + 1);
        files_read++;
        int64_t size = b->size(f);
        static unsigned char buf[8192];
        b->read_at(f, 0, buf, sizeof(buf));
        if (size > 0) {
            b->read_at(f, (uint64_t)size / 2, buf, 4096);
            b->read_at(f, (uint64_t)size - 1, buf, 1);
            b->file_block(f, (uint32_t)(((uint64_t)size - 1) /
                                        b->block_size()), 0);
        }
        b->read_at(f, (uint64_t)1 << 40, buf, 16);
    }
    free(mine);
}

/* --format <MiB>: the kernel's mkfs on a blank disk of that size, then
   the same writing as for a case, the disk left in TFS4_OUT for e2fsck */
static int format_case(long mib)
{
    disk_len = (size_t)mib << 20;
    disk = calloc(1, disk_len);
    if (!disk || !tfs4_format(0, (uint32_t)(disk_len / 512)) ||
        !tfs4_mount())
        return 1;
    return 0;
}

/* --mount <image>: only mounted, and put away properly - what a start
   after a crash does before anything else */
static int only_mount;

int main(int argc, char **argv)
{
    if (argc < 2)
        return 2;
    bc_limit(getenv("TFS4_CACHE") ? atoi(getenv("TFS4_CACHE")) : 8);
    if (!strcmp(argv[1], "--mount") && argc > 2) {
        only_mount = 1;
        argv++;
    }
    if (!strcmp(argv[1], "--format") && argc > 2) {
        if (format_case(atol(argv[2])))
            return 1;
        goto mounted;
    }
    FILE *fh = fopen(argv[1], "rb");
    if (!fh)
        return 2;
    fseek(fh, 0, SEEK_END);
    long n = ftell(fh);
    fseek(fh, 0, SEEK_SET);
    if (n <= 0 || n > (64 << 20)) {
        fclose(fh);
        return 0;
    }
    /* exactly its length: a read past the image is a read past an
       allocation, which the sanitizer sees */
    disk = malloc((size_t)n);
    disk_len = fread(disk, 1, (size_t)n, fh);
    fclose(fh);
    if (getenv("TFS4_CRASH_MOUNT"))
        crash_start();
    int up = tfs4_mount();
    if (up && only_mount) {
        tfs4_sync(FS_SYNC_DOWN);
        if (crash_log) {
            fclose(crash_log);
            crash_log = 0;
        }
    } else if (up) {
mounted:
        if (!crash_log)
            crash_start();
        walk(FS_ROOT, 0);
        /* for whoever wants to see that the cases reach the files */
        if (getenv("TFS4_SAY"))
            printf("mounted, %ld files read\n", files_read);
        uint64_t used, total;
        b->usage(&used, &total);
        struct fs_stat st;
        b->stat_path(FS_ROOT, "/../../.", &st);
        b->stat_path(FS_ROOT, "link/link/link/link/link/link/link/link/x",
                     &st);

        static unsigned char data[20000];
        for (size_t i = 0; i < sizeof(data); i++)
            data[i] = (unsigned char)(i * 7);
        int f = b->open(FS_ROOT, "/fuzz-new", 1);
        if (f >= 0) {
            b->write_at(f, 0, data, sizeof(data));
            b->write_at(f, 5u << 20, data, 4096);
            b->truncate_to(f, 3000);
            b->read_at(f, 0, data, 4096);
        }
        /* a quiet second: the flusher's look writes back */
        clock_ticks += 600;
        tfs4_sync(FS_SYNC_IDLE);
        if (f >= 0) {
            b->chmod(f, 0640);
            b->utimes(f, 1000000000, FS_TIME_NOW);
            b->chown(f, 1000, 100);
        }
        b->link(FS_ROOT, "/fuzz-new", "/fuzz-second");
        b->symlink(FS_ROOT, "fuzz-new", "/fuzz-short");
        b->symlink(FS_ROOT, "/a/target/long/enough/to/need/a/block/of/its/"
                   "own/past/sixty/bytes/x", "/fuzz-long");
        static char target[FS_PATH_MAX];
        b->readlink(FS_ROOT, "/fuzz-short", target, sizeof(target));
        b->readlink(FS_ROOT, "/fuzz-long", target, sizeof(target));
        b->lstat_path(FS_ROOT, "/fuzz-long", &st);
        b->access(FS_ROOT, "/fuzz-short", 4);
        b->unlink(FS_ROOT, "/fuzz-short");
        b->unlink(FS_ROOT, "/fuzz-second");
        b->mkdir(FS_ROOT, "/fuzz-dir");
        b->rename(FS_ROOT, "/fuzz-new", "/fuzz-dir/moved");
        b->unlink(FS_ROOT, "/fuzz-dir/moved");
        b->unlink(FS_ROOT, "/fuzz-dir");
        if (first_file[0]) {
            b->rename(FS_ROOT, first_file, "/renamed-first");
            b->unlink(FS_ROOT, "/renamed-first");
        }
        /* and at once a file that would have the blocks of those just
           gone, whose going is not on the disk yet - other bytes than
           theirs */
        int fc = b->open(FS_ROOT, "/fuzz-c", 1);
        if (fc >= 0)
            b->write_at(fc, 0, data + 11, sizeof(data) - 11);
        b->unlink(FS_ROOT, "/lost+found");

        /* a directory moved between directories and within one; a file
           renamed over another, then into a directory */
        b->mkdir(FS_ROOT, "/fuzz-d1");
        b->mkdir(FS_ROOT, "/fuzz-d1/sub");
        b->mkdir(FS_ROOT, "/fuzz-d2");
        b->rename(FS_ROOT, "/fuzz-d1/sub", "/fuzz-d2/sub");
        b->rename(FS_ROOT, "/fuzz-d2/sub", "/fuzz-d2/sub2");
        int fa = b->open(FS_ROOT, "/fuzz-a", 1);
        int fb = b->open(FS_ROOT, "/fuzz-b", 1);
        if (fa >= 0 && fb >= 0) {
            b->write_at(fa, 0, data, 5000);
            b->write_at(fb, 0, data + 7, 3000);
        }
        b->rename(FS_ROOT, "/fuzz-a", "/fuzz-b");
        b->rename(FS_ROOT, "/fuzz-b", "/fuzz-d2/b");

        /* swap's file: its blocks reserved, then neither read, cut nor
           removed through the file system */
        int sw = b->open(FS_ROOT, "/swap.sys", 1);
        if (sw >= 0) {
            for (uint32_t i = 0; i < 6; i++)
                b->file_block(sw, i, 1);
            b->truncate_to(sw, 6 * (uint64_t)b->block_size());
            b->read_at(sw, 0, data, 16);
            b->truncate_to(sw, 0);
            b->unlink(FS_ROOT, "/swap.sys");
            b->rename(FS_ROOT, "/swap.sys", "/fuzz-d2/swap");
        }
        held = 0;                          /* and now closed */
        b->slot_closed(12);
        /* switched off as the system does it: everything written, the
           file system marked clean */
        tfs4_sync(FS_SYNC_DOWN);
        if (crash_log) {
            fclose(crash_log);
            crash_log = 0;
        }
    }
    /* the disk as the writing left it, for e2fsck to judge (a clean
       image in must come out clean) */
    const char *out = getenv("TFS4_OUT");
    if (out) {
        FILE *o = fopen(out, "wb");
        if (o) {
            fwrite(disk, 1, disk_len, o);
            fclose(o);
        }
    }
    free(disk);
    return 0;
}
