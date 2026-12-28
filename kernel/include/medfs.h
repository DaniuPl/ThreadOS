#ifndef THREADOS_MEDFS_H
#define THREADOS_MEDFS_H

#include <stdint.h>

/* What kernel/media.c knows of a file system on a stick, a card or
 * somebody else's disk, whichever of the three it is: FAT (kernel/fat.c),
 * exFAT (kernel/rust/exfat.rs) or NTFS (kernel/rust/ntfs.rs). The two in
 * Rust have the structures written out in kernel/rust/medfs.rs, and
 * kernel/rustabi.c keeps them the same.
 */

#define MED_NAME_MAX 256         /* bytes, with the NUL */

struct med_entry {
    char name[MED_NAME_MAX];
    uint64_t size;               /* bytes; of a directory only exFAT says */
    uint64_t valid;              /* how many of them were ever written: the
                                    rest reads as zeros (exFAT) */
    uint32_t clus;               /* first cluster; 0 = an empty file */
    uint32_t at[3];              /* the sectors its entry lies in, which on
                                    exFAT is up to nineteen long and may go
                                    on in another cluster */
    uint32_t at_off;             /* and where in the first of them. This is
                                    what a file is known by, for as long as
                                    it keeps its name. */
    uint32_t pos;                /* its place in its directory */
    uint16_t date, time;         /* last changed, as FAT writes it */
    uint8_t cs;                  /* and hundredths of a second, to 199 */
    uint8_t is_dir, read_only;
    uint8_t whole;               /* its clusters follow one another, and the
                                    table says nothing of them (exFAT) */
    uint8_t root;                /* the volume's own directory */
};

struct med_file {
    uint64_t size, valid;
    uint64_t next;               /* where the last read ended */
    uint32_t at[3], at_off;      /* its entry; at[0] = 0 once it has none */
    uint32_t clus;
    uint32_t have;               /* clusters it has (exFAT) */
    uint32_t n, c;               /* its cluster number n is cluster c */
    int32_t dirty;               /* the entry does not say so yet */
    uint32_t whole;
};

/* The driver of one kind of volume. A call points at one volume and
 * those after it work on that one; all of them are made holding FAT's
 * lock (fat_hold). A directory is given as the entry it was found by,
 * with 'root' set for the volume's own. What can go wrong is said as
 * -errno (kernel/include/fs.h).
 */
struct med_fs {
    /* Nothing on it can be changed: kernel/media.c refuses to before it
       gets to the driver, which has no way to */
    int read_only;

    /* 1 = in the partition at 'lba' of 'disk' there is one of its kind */
    int (*turn_to)(int disk, uint32_t lba);
    /* The disk went away, or with 'write' it is about to be written over
       and gets what waits first. 1 = something did not reach it. */
    int (*let_go)(int disk, uint32_t lba, int write);
    /* What was written so far is whole on the disk */
    int (*settle)(void);

    const char *(*kind)(void);               /* "FAT32", "exFAT", "NTFS" */
    void (*name)(char out[36]);              /* UTF-8, or "" */
    uint32_t (*serial)(void);
    uint64_t (*bytes)(void);
    uint64_t (*free_bytes)(void);            /* counts them once */
    int (*free_known)(void);                 /* and has */

    /* The entry at or after place *pos, which is moved past it: 1, or 0
       at the end. Its length may be older than the file's (NTFS); the
       one 'look' gives is not. */
    int (*next)(const struct med_entry *dir, uint32_t *pos,
                struct med_entry *out);
    /* 1 = there is one of that name, in capitals or small letters */
    int (*look)(const struct med_entry *dir, const char *name,
                struct med_entry *out);
    int (*empty)(const struct med_entry *dir);
    /* A new empty file, or directory. The name must not be taken. */
    int (*make)(const struct med_entry *dir, const char *name, int is_dir,
                struct med_entry *out);
    /* Takes an entry out; what it named is the caller's to free, now or
       when the last one reading it is done */
    int (*take)(const struct med_entry *dir, const struct med_entry *e);
    void (*free)(struct med_file *f);
    /* Another name, in directory 'to', where it must not be taken -
       except by the entry itself, in other letters */
    int (*move)(const struct med_entry *dir, const struct med_entry *e,
                const struct med_entry *to, const char *name,
                struct med_entry *out);

    void (*file_of)(const struct med_entry *e, struct med_file *f);
    int (*read)(struct med_file *f, uint64_t off, void *buf, uint32_t len);
    int (*write)(struct med_file *f, uint64_t off, const void *buf,
                 uint32_t len);
    /* Cut short, or grown with zeros */
    int (*size)(struct med_file *f, uint64_t size);
    /* What was written goes to the disk, then the entry that names it */
    int (*sync)(struct med_file *f);
    int (*set_time)(const struct med_file *f, uint16_t date, uint16_t time,
                    uint8_t cs);
};

extern const struct med_fs med_fat, med_exfat, med_ntfs;

#endif
