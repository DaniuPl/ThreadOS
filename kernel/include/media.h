#ifndef THREADOS_MEDIA_H
#define THREADOS_MEDIA_H

#include <stdint.h>
#include "fs.h"

/* Sticks and memory cards in the file tree: /media/NAME
 * (kernel/media.c), behind the file system's front (kernel/fs.c), which
 * asks here whether a path leads there and hands such calls over. Each
 * call has the meaning of the fs_* call of fs.h with the same name; a
 * path here is what media_where made of it, "" for /media itself and
 * "NAME/dir/file" below. Their slots are numbers no other file system
 * gives. */

#define MEDIA_SLOT 0x40000000

static inline int media_slot(int slot)
{
    return slot >= MEDIA_SLOT;
}

/* Whether there is anything under /media now */
int media_there(void);

/* Whether a path could lead to, or out of, /media: a quick look that
   costs the paths that do not nothing */
int media_may(int cwd, const char *path);

/* Where it does lead: 1 = here, 'out' (FS_PATH_MAX bytes) says where;
   2 = into the system's own file tree, 'out' is the whole path; 0 =
   there too, by the path as it was; -1 = nowhere (fs_errno) */
int media_where(int cwd, const char *path, char *out);

int media_open(const char *path, int create);
int media_mkdir(const char *path);
int media_chdir(const char *path, int *slot);
int media_unlink(const char *path);
int media_rename(const char *from, const char *to);
int media_getpath(int slot, char *buf, uint32_t cap);
int media_stat_path(const char *path, struct fs_stat *st);
int media_stat_slot(int slot, struct fs_stat *st);
int media_utimes(const char *path, int64_t mtime);
int media_futimes(int slot, int64_t mtime);
int media_access(const char *path, int mode);
int media_readdir_at(int slot, uint64_t *cursor, struct fs_dirent *e);
int64_t media_size(int slot);
int media_can_write(int slot);
int media_truncate_to(int slot, uint64_t size);
int media_read_at(int slot, uint64_t off, void *buf, uint32_t len);
int media_write_at(int slot, uint64_t off, const void *buf, uint32_t len);
void media_slot_closed(int slot);

/* What programs wrote and is still in memory, onto the sticks and
   cards, and out of their own caches. 0, or -1 when some of it could
   not be written. */
int media_sync(void);

/* A disk is about to be written over: what waits for its volumes is
   written now, and they are let go of */
void media_let_go(int disk);

/* One volume, for SYS64_VOLUME: a program that shows places to keep
   files. The structure travels to ring 3 as it is (user64/usys64.h has
   the same one). */
struct media_info {
    char path[48];             /* "/media/KINGSTON"; "" = not readable here */
    char name[24];
    char where[24];            /* the driver behind it: "SD card", ... */
    char kind[16];             /* "FAT32", ..., "exFAT", "NTFS",
                                  "BitLocker"; "" = a medium nothing was
                                  recognized on */
    uint64_t total, free;      /* bytes; free = ~0 while not counted */
    uint64_t medium_bytes;     /* the stick or card it is on */
    uint32_t medium;           /* and its number, the same for each volume
                                  on it and never given again: what to say
                                  to have it formatted. 0 = not that kind
                                  of disk */
    uint32_t is_card;
    uint32_t read_only;        /* nothing on it can be changed (NTFS) */
    uint32_t zero;
};
/* The index-th: 1, or 0 when there are no more. With 'count' its free
   space is counted, which on a large card is a look through megabytes
   of its table the first time. */
int media_info(int index, struct media_info *out, int count);

/* Everything on a stick or a card erased, all the volumes on it, and one
   empty one made (kernel/format.h): 0, or -errno - FS_ENOENT when that
   medium is not plugged in any more, or is the system's own. It takes
   as long as writing the volume's table does, seconds on a slow stick. */
int media_format(uint32_t medium, int kind, const char *name);

#endif
