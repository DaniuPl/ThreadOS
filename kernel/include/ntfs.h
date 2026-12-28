#ifndef THREADOS_NTFS_H
#define THREADOS_NTFS_H

#include <stdint.h>
#include "medfs.h"

/* NTFS, which Windows keeps itself on: kernel/rust/ntfs.rs, which reads
 * it and has no way to write. As with exfat.h, only kernel/media.c calls
 * it (through kernel/medfs.c), holding FAT's lock; a call points at one
 * volume and those after it work on that one.
 *
 * A file is known by its number in the volume's table of files: at[0] of
 * an entry, with at[1] saying which file that number belonged to.
 */

int ntfs_turn_to(int disk, uint32_t lba);    /* 1 = there is one */
void ntfs_let_go(int disk, uint32_t lba);

uint32_t ntfs_serial(void);
uint64_t ntfs_bytes(void);
uint64_t ntfs_free_bytes(void);      /* counts them, the first time */
int ntfs_free_known(void);
void ntfs_label(char out[36]);       /* UTF-8; "" when it has no name */

/* 1, 0 = the end, or -errno. The length and the time are the directory's
   copy, which may be older than the file; those ntfs_look gives are the
   file's own. */
int ntfs_next(const struct med_entry *dir, uint32_t *pos,
              struct med_entry *out);
int ntfs_look(const struct med_entry *dir, const char *name,
              struct med_entry *out);        /* 1, 0 = not there */

void ntfs_file_of(const struct med_entry *e, struct med_file *f);
/* FS_EACCES: it is encrypted. FS_ENOSYS: its contents are not in it, or
   are packed in a way that is not known here. */
int ntfs_read(struct med_file *f, uint64_t off, void *buf, uint32_t len);

#endif
