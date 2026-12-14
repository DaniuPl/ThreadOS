#ifndef THREADOS_TFS4_H
#define THREADOS_TFS4_H

#include <stdint.h>
#include "fsbackend.h"

/* TFS4 (kernel/tfs4.c): the ext2 format, revision 1, written from its
   specification (docs/tfs4-plan.md). */

extern const struct fs_backend tfs4_backend;

/* Finds TFS4 on the disk: a ThreadOS partition (GPT type THREADOS-TFS)
   holding ext2, or a whole disk without a table whose ext2 is labelled
   "ThreadOS". Anybody else's ext2 is left alone. 1 when mounted. */
int tfs4_mount(void);

/* A new, empty TFS4 from sector 'base', 'sectors' long: 4 KiB blocks,
   labelled ThreadOS, the root and lost+found. 1 when it worked. */
int tfs4_format(uint32_t base, uint32_t sectors);

/* Called as a format goes, 'done' of 'total' (none when 0): a large
   partition's inode tables take minutes to write, and whoever starts
   one at boot shows it (kernel/fs.c) */
extern void (*tfs4_format_progress)(uint32_t done, uint32_t total);

/* What the block cache holds onto the disk (FS_SYNC_* of fsbackend.h):
   0, or -1 when a write failed */
int tfs4_sync(int how);

#endif
