#ifndef THREADOS_EXFAT_H
#define THREADOS_EXFAT_H

#include <stdint.h>
#include "medfs.h"

/* exFAT, which memory cards of 64 GB and more are sold with, and most
 * large sticks: kernel/rust/exfat.rs. Only kernel/media.c calls it, and
 * only holding FAT's lock (fat_hold), which is the lock of everything
 * under /media.
 *
 * Like fat.h's fat_turn_to, a call points at one volume and those after
 * it work on that one. A directory is given as the entry it was found
 * by; one with 'root' set is the volume's own. What can go wrong is
 * said as -errno (kernel/include/fs.h).
 */

/* The volume in the partition at 'lba' of 'disk': 1 = there is one */
int exfat_turn_to(int disk, uint32_t lba);
/* The disk went away, or is about to be written over. With 'write' what
   waits in memory goes onto it first. 1 = something did not reach it. */
int exfat_let_go(int disk, uint32_t lba, int write);

uint32_t exfat_serial(void);
uint64_t exfat_bytes(void);
uint64_t exfat_free_bytes(void);     /* counts them, the first time */
int exfat_free_known(void);
void exfat_label(char out[36]);      /* UTF-8; "" when it has no name */

/* An empty volume over 'sectors' sectors at 'lba' of 'disk', whatever is
   there now (kernel/rust/mkexfat.rs): 0, or -errno. The name is UTF-8,
   eleven characters of UTF-16 at most. */
int exfat_make_volume(int disk, uint32_t lba, uint32_t sectors,
                      const char *label, uint32_t serial);

int exfat_next(const struct med_entry *dir, uint32_t *pos,
               struct med_entry *out);           /* 1, 0 = the end */
int exfat_look(const struct med_entry *dir, const char *name,
               struct med_entry *out);           /* 1, 0 = not there */
int exfat_empty(const struct med_entry *dir);
int exfat_make(const struct med_entry *dir, const char *name, int is_dir,
               struct med_entry *out);
int exfat_take(const struct med_entry *e);
int exfat_move(const struct med_entry *e, const struct med_entry *to,
               const char *name, struct med_entry *out);

void exfat_file_of(const struct med_entry *e, struct med_file *f);
int exfat_read(struct med_file *f, uint64_t off, void *buf, uint32_t len);
int exfat_write(struct med_file *f, uint64_t off, const void *buf,
                uint32_t len);
int exfat_size(struct med_file *f, uint64_t size);
int exfat_sync(struct med_file *f);
int exfat_set_time(const struct med_file *f, uint16_t date, uint16_t time,
                   uint8_t cs);
void exfat_free(struct med_file *f);

/* Everything written so far is on the disk, and the volume says so of
   itself: until then it says it was being written to, and the next
   system it is plugged into offers to look it over */
int exfat_settle(void);

#endif
