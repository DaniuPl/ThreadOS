#ifndef THREADOS_FAT_H
#define THREADOS_FAT_H

#include <stdint.h>

/* FAT12/16/32 - somebody else's filesystem, and the only one that
 * matters here.
 *
 * ThreadOS keeps its own files in TFS4 and has no reason to want
 * anything else - except for two places. The EFI system partition is
 * FAT by decree: the firmware of every UEFI machine knows how to read
 * FAT and knows how to read nothing else, so a boot loader that is not
 * on a FAT filesystem will never be started. And a stick or a memory
 * card is FAT because it goes from machine to machine.
 *
 * The first is worked on by path, through the calls at the end: the
 * partition written into belongs to a machine that boots without us,
 * and an installer puts whole files there. The second is part of the
 * file tree (kernel/media.c), which knows directories by their first
 * cluster and files by where their entry is, and works on several
 * volumes in turn.
 *
 * Long names are read and written, as UTF-8. They are not a nicety
 * here: the loader looks for 'threados64.bin', which does not fit into
 * eight characters and a dot, and bending the name to the filesystem
 * would be letting the filesystem decide what the system's files are
 * called.
 */

#define FAT_NAME_MAX 256         /* bytes, with the NUL */

struct fat_entry {
    char name[FAT_NAME_MAX];   /* the long name when there is one */
    char alias[13];            /* and then the short one, or "" */
    uint32_t size;             /* bytes; 0 for a directory */
    uint32_t clus;             /* first cluster (0 = an empty file) */
    int is_dir;
    int read_only;
    uint16_t date, time;       /* last changed, as FAT writes it */
    uint32_t at_lba, at_off;   /* where the entry is: what a file is known
                                  by, for as long as it keeps its name */
    uint32_t pos;              /* its place in its directory */
};

/* Mounts the filesystem lying in the partition that starts at 'lba'.
   1 = mounted, 0 = there is no FAT there (and then nothing is
   touched). */
int fat_mount(uint32_t lba);

/* The same, but from a chosen disk - a stick can be read while TFS
   keeps running on the machine's own disk. Every read and write of the
   mounted filesystem points the block layer there and puts it back. */
int fat_mount_on(int disk, uint32_t lba);

/* The disk went away: drop its volumes without writing anything. */
void fat_forget(int disk);

/* The disk is about to be written over: its volumes are written back
   now, onto their own sectors, and let go of. */
void fat_put_away(int disk);

/* Points everything below at the volume in the partition at 'lba' of
   'disk' for one piece of work, and back at the mounted one. The volume
   stays held in between, with what waits to be written to it. 1 = it is
   there and still the one with this serial number. Under fat_hold. */
int fat_turn_to(int disk, uint32_t lba, uint32_t serial);
int fat_turn_to_any(int disk, uint32_t lba);     /* whichever is there */
void fat_turn_back(void);

/* There is one volume, and while it is worked on the block layer is
   pointed at its disk. A stick's answer is waited for asleep, with the
   big kernel lock given up, and anybody else's mount or pointing in
   between would move both from under the work. So whoever mounts it -
   the installer for a look or a step, an update, a program through
   SYS64_VOLUME, the shell's 'fat' commands - holds this for the whole
   of what it does; the next one waits. */
void fat_hold(void);
void fat_let_go(void);
int fat_held(void);              /* by the calling task */
int fat_busy(void);              /* by anybody */
/* Grows with every change made by path (the calls at the end): what a
   caller remembers of a file may no longer be true */
uint32_t fat_changes(void);
void fat_umount(void);
int fat_mounted(void);

/* "FAT12" / "FAT16" / "FAT32", or "-" */
const char *fat_kind(void);
/* The volume label from the boot sector, or "" */
const char *fat_label(void);
/* What the volume is called: the label in its root directory, else the
   boot sector's; "" when it was never given a name */
void fat_name(char out[12]);
/* The number its formatter gave the volume */
uint32_t fat_serial(void);
/* Whether something written before did not reach a disk - a write that
   failed, or a volume taken out with writes waiting; said once */
int fat_write_lost(void);
uint32_t fat_total_kib(void);
uint32_t fat_free_kib(void);
int fat_free_known(void);        /* counted already: the next is no work */
uint32_t fat_cluster_bytes(void);

/* Resolves a path ("/", "/EFI/BOOT") to the directory's first cluster;
   zero means the root. 1 = it is a directory. */
int fat_dir(const char *path, uint32_t *clus);

/* The index-th entry of a directory ('clus' zero = the root).
   1 = there is one, 0 = the end. Volume labels and the '.'/'..'
   entries are skipped. */
int fat_readdir(uint32_t clus, int index, struct fat_entry *out);

/* What lies under a path. 1 = it exists. */
int fat_stat(const char *path, struct fat_entry *out);

/* Reads 'len' bytes of a file from offset 'off'. Returns how many were
   read, or -1. */
int fat_read(const char *path, uint32_t off, void *buf, uint32_t len);

/* --- One directory ('dir': its first cluster, 0 = the root) ---
 *
 * What can go wrong is said as -errno (kernel/include/fs.h).
 */

/* The entry at or after place *pos, which is moved past it: 1, or 0 at
   the end. Starting from 0 lists the directory. */
int fat_next(uint32_t dir, uint32_t *pos, struct fat_entry *out);
/* 1 = there is something of that name, in capitals or small letters */
int fat_look(uint32_t dir, const char *name, struct fat_entry *out);
/* A new empty file, or directory. The name must not be taken. */
int fat_make(uint32_t dir, const char *name, int is_dir,
             struct fat_entry *out);
/* Takes an entry out; the clusters it named are the caller's to free,
   now or when the last one reading them is done */
int fat_take(uint32_t dir, const struct fat_entry *e);
void fat_free(uint32_t clus);
int fat_empty(uint32_t dir);
/* Gives an entry another name, in directory 'to', where the name must
   not be taken - except by the entry itself, in other letters */
int fat_move(uint32_t dir, const struct fat_entry *e, uint32_t to,
             const char *name, struct fat_entry *out);

/* --- One file --- */
struct fat_file {
    uint32_t at_lba, at_off;   /* its entry; 0 once it has none */
    uint32_t clus, size;
    int dirty;                 /* the entry does not say so yet */
    uint32_t n, c;             /* its cluster number n is cluster c */
    uint32_t next;             /* where the last read ended */
};
void fat_file_of(const struct fat_entry *e, struct fat_file *f);
/* How many bytes, or a negative number */
int fat_file_read(struct fat_file *f, uint32_t off, void *buf, uint32_t len);
int fat_file_write(struct fat_file *f, uint32_t off, const void *buf,
                   uint32_t len);
/* Cut short, or grown with zeros */
int fat_file_size(struct fat_file *f, uint32_t size);
/* What was written goes to the disk, then the entry that names it */
int fat_file_sync(struct fat_file *f);
int fat_set_time(const struct fat_file *f, uint16_t date, uint16_t time);

/* --- Writing by path ---
 *
 * What putting a boot loader onto an existing EFI partition needs: a
 * directory, a file, its contents.
 */

/* Creates a directory, with every missing step of the path along the
   way ("/EFI/BOOT"). 0 = it exists afterwards, -1 = it does not. */
int fat_mkdir(const char *path);

/* Writes a whole file: creates it when it is not there, and replaces
   its contents when it is. 0 or -1. */
int fat_write_file(const char *path, const void *data, uint32_t len);

/* Replaces a file with a copy of another file on this volume, without
   buffering the file in memory. 0 or -1. */
int fat_copy_file(const char *source, const char *target);

/* Removes a file (not a directory). 0 or -1. */
int fat_unlink(const char *path);

/* --- Making one -----------------------------------------------------
 *
 * Where this system creates a FAT rather than writing into somebody's:
 * a machine on which ThreadOS is to be the only system needs an EFI
 * partition, and an EFI partition has to be FAT or the firmware will
 * not read it; and somebody wants a stick or a card emptied.
 *
 * FAT32 and only FAT32, because that is what an EFI partition is
 * everywhere, and because the count of clusters decides the format -
 * so a partition too small to hold 65525 of them cannot be one, and
 * this says so instead of making something else and calling it FAT32.
 *
 * This destroys whatever was in the partition. 0 = done, -1 = it did
 * not work. The first is for the disk in use; 'serial' is the volume's
 * number, by which others tell it from the next one.
 */
int fat_mkfs(uint32_t lba, uint32_t sectors, const char *label);
int fat_mkfs_on(int disk, uint32_t lba, uint32_t sectors, const char *label,
                uint32_t serial);

#endif
