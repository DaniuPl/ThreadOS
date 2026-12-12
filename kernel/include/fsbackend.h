#ifndef THREADOS_FSBACKEND_H
#define THREADOS_FSBACKEND_H

#include <stdint.h>
#include "fs.h"

/* A format behind the file system's front (kernel/fs.c). Each call has
   the meaning of the fs_* call of fs.h with the same name, for that
   format alone; the front has already checked that the file system is
   ready and that a path fits FS_PATH_MAX. */
struct fs_backend {
    const char *name;
    int (*open)(int cwd, const char *path, int create);
    int (*mkdir)(int cwd, const char *path);
    int (*chdir)(int cwd, const char *path, int *newcwd);
    int (*unlink)(int cwd, const char *path);
    int (*rename)(int cwd, const char *from, const char *to);
    int (*getpath)(int slot, char *buf, uint32_t cap);
    int (*stat_path)(int cwd, const char *path, struct fs_stat *st);
    int (*stat_slot)(int slot, struct fs_stat *st);
    int (*lstat_path)(int cwd, const char *path, struct fs_stat *st);
    int (*open_mode)(int cwd, const char *path, int create, uint32_t mode);
    int (*mkdir_mode)(int cwd, const char *path, uint32_t mode);
    int (*chmod)(int slot, uint32_t mode);
    int (*chown)(int slot, int uid, int gid);
    int (*utimes)(int slot, int64_t atime, int64_t mtime);
    int (*link)(int cwd, const char *from, const char *to);
    int (*symlink)(int cwd, const char *target, const char *path);
    int (*readlink)(int cwd, const char *path, char *buf, uint32_t cap);
    int (*access)(int cwd, const char *path, int mode);
    /* the slot a path names, the last symbolic link not followed (for
       the calls on a path above); -1 */
    int (*resolve)(int cwd, const char *path, int follow);
    int (*readdir_at)(int dir, uint64_t *cursor, struct fs_dirent *e);
    int64_t (*size)(int slot);
    int (*owner)(int slot);
    int (*can_write)(int slot);
    int (*set_owner)(int slot, int uid);
    int (*truncate_to)(int slot, uint64_t size);
    void (*slot_closed)(int slot);
    int (*read_at)(int slot, uint64_t off, void *buf, uint32_t len);
    int (*write_at)(int slot, uint64_t off, const void *buf, uint32_t len);
    uint32_t (*file_block)(int slot, uint32_t index, int alloc);
    uint32_t (*block_lba)(uint32_t block);
    uint32_t (*block_size)(void);
    void (*usage)(uint64_t *used, uint64_t *total);
    /* What is only in memory onto the disk (FS_SYNC_*); a format that
       writes everything at once has none */
    int (*sync)(int how);
    /* A file block for a mapping, as the format holds it - from a page
       fault, so without stepping into its state (0, or -1 to read the
       disk) - and a mapping's page written back */
    int (*block_fill)(uint32_t block, void *dst);
    int (*block_store)(uint32_t block, const void *src);
    /* Reaches its disk by number (blk_read_on and the rest), never
       through the disk in use, which code under the big kernel lock
       moves for a moment to look at a stick: its reads, writes and
       syncs may then run without that lock (kernel/fs.c) */
    int own_disk;
};

/* For the formats, about the files their callers hold: whether a slot
   is still in use - open in some task, or in the middle of a read or
   a write that gave the big kernel lock up - so that a file unlinked
   keeps its blocks. A slot found in the middle of a read or write is
   closed again (slot_closed) once that is done. Under the big kernel
   lock and the file system's own. */
int fs_slot_busy(int slot);

/* A format in the middle of long work (a sync) lets whoever waits for
   the file system go first, between two of its steps */
void fs_let_others_in(void);

/* sync's 'how' */
#define FS_SYNC_IDLE 0   /* the flusher's look: only when it is time */
#define FS_SYNC_ALL  1   /* everything, and the disk's own cache emptied */
#define FS_SYNC_DOWN 2   /* the same, the file system then marked clean */

#endif
