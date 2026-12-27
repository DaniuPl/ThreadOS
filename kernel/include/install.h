#ifndef THREADOS_INSTALL_H
#define THREADOS_INSTALL_H

#include <stdint.h>

/* Installing ThreadOS onto the machine's own disk
 *
 * What installing amounts to on a UEFI machine is smaller than the
 * word suggests: three files - the loader, the kernel and the initrd -
 * written onto the EFI partition that is already there. No partition
 * is created, no table is touched, nothing that belongs to the system
 * already living on this disk is moved or removed. The firmware finds
 * a loader on the EFI partition and starts it; that is the whole
 * mechanism.
 *
 * The three files come from the loader that started this machine: it
 * hands them over as Multiboot 2 modules, because the kernel in memory
 * is loaded segments and not the file it came from. A system started
 * some other way says so and offers nothing.
 *
 * The application packages the loader brought (.tapp: Weft, the web
 * engine's browser) go with them, into /EFI/ThreadOS/apps where the
 * loader looks for them. The system is whole without them, so they
 * are written only where they fit - and where they do not, the plan
 * says so and the rest is installed all the same.
 *
 * Split in two on purpose. install_plan() reads and prints and changes
 * nothing; install_do() writes. Between the two sits a person saying
 * yes - which the shells ask for, because reading the keyboard is
 * theirs and this is not.
 */

/* What was found, in a shape a program in ring 3 can be handed.
 * The layout must match struct install_info in
 * user64/compat64.h - it goes through a syscall.
 */
#define INST_NAME 24

/* Why it cannot be done. Numbers rather than a sentence, because the
   sentence belongs to whoever is showing it - the shell says it one
   way and a window says it another. */
#define INST_OK        0
#define INST_NO_DISK   1
#define INST_NO_FILES  2   /* the loader handed over no kernel image */
#define INST_NO_TABLE  3
#define INST_NO_ESP    4
#define INST_NOT_FAT   5
#define INST_NO_ROOM   6
#define INST_TOO_SMALL 7   /* the disk is too small for a table of its own */
#define INST_NO_OURS   8   /* no partition of ThreadOS's to start afresh */
#define INST_CARD      9   /* an SD card: no disk the system could start from */

/* The ways to do it, and the difference between them is everything.
 *
 * ALONGSIDE writes three files into the EFI partition that is already
 * there and touches nothing else: the table stays, the other
 * partitions stay, every file that was on that EFI partition stays.
 * On a disk where ThreadOS was installed before, its partition stays
 * too - with its accounts, settings and files - so the new system
 * starts where the old one left off, at its lock screen.
 *
 * FRESH is ALONGSIDE plus one more step, in front: ThreadOS's own
 * partition (of our GPT type, which nobody else's is) is formatted, so
 * the new system starts as on the first day, with the Welcome. Nothing
 * else on the disk changes. A disk with no partition of ours has
 * nothing to start afresh, and says so (INST_NO_OURS).
 *
 * WHOLE makes the disk ours: a new partition table, a new EFI
 * partition, a partition for ThreadOS - and everything that was on
 * that disk is gone. There is no mode that resizes somebody's
 * partition to make room; moving another system's data is not a thing
 * to do on the strength of a guess about what it is.
 */
#define INST_ALONGSIDE 0
#define INST_WHOLE     1
#define INST_FRESH     2

/* Update writes are allowed only after an explicit installed-boot marker;
   a missing or Live marker leaves them disabled. */
void install_set_booted_installed(int installed);
int install_update_allowed(void);

#define INST_PARTS 8
struct install_part {
    uint32_t start_mib, size_mib;
    char kind[INST_NAME];        /* as part.c names it: "EFI (ESP)", "NTFS/exFAT" */
    char label[INST_NAME];       /* GPT's name for it, when it has one */
};

struct install_info {
    uint32_t ok;                 /* 1 = it can be done */
    uint32_t problem;            /* one of INST_* above */
    uint32_t mode;               /* which of the two was asked about */
    uint32_t steps;              /* how many steps it takes */
    uint32_t can_wipe;           /* 1 = the whole-disk way is possible at all */
    uint32_t disk;               /* which disk this is about, counted from 0 */
    uint32_t disks;              /* how many the machine has */
    uint32_t esp_index;          /* the partition, counted from one */
    uint32_t esp_lba;
    uint32_t free_kib;
    uint32_t need_kib;
    uint32_t loader_size;
    uint32_t kernel_size;
    uint32_t initrd_size;
    uint32_t fallback_free;      /* 1 = \EFI\BOOT\BOOTX64.EFI is nobody's */
    uint32_t disk_mib;
    uint32_t parts;              /* how many partitions the disk has */
    char disk_name[INST_NAME];   /* the driver behind it */
    char kind[8];                /* FAT16 / FAT32 */
    char label[INST_NAME];       /* what the partition calls itself */
    uint32_t apps_size;          /* the packages brought, all together, or 0 */
    uint32_t apps;               /* 1 = they fit and will be written */
    /* The disk as it is, for a picture of it: its first INST_PARTS
       partitions in the table's order, each where it starts and how
       big it is - what a person needs to see which part of the disk
       is somebody else's before anything is written next to it */
    uint32_t listed;             /* how many of part[] are filled */
    struct install_part part[INST_PARTS];
    /* ThreadOS's own partition on this disk, counted from one, or 0 -
       whichever way was asked about, so that a picture of the disk can
       say which part of it is ours from an earlier installation */
    uint32_t ours_index;
    uint32_t ours_mib;
};

/* Reads a disk and fills the shape above for the way of installing
   being asked about. 'disk' is one of the machine's disks counted from
   zero, or -1 for the one the system is using. Changes nothing beyond
   which disk the block layer is pointed at. 1 = it can be done. */
int install_look(int mode, int disk, struct install_info *out);

/* How many steps each way takes, and what each of them is called. A
   person watching a bar move wants to know what is moving. */
#define INST_STEPS       7   /* alongside */
#define INST_STEPS_WHOLE 10  /* the whole disk */
#define INST_STEPS_FRESH 8   /* alongside, ThreadOS's partition emptied first */
const char *install_step_name(int n);

/* One step (0 .. steps-1) of the way install_look() was last asked
   about. 0 = done, 1 = there was nothing to do (the fallback name
   belongs to somebody), -1 = it did not work, INST_SWAP_FULL = the
   disk holds the running system's swap file, and the pages in it do
   not fit back into memory: nothing was written. */
#define INST_SWAP_FULL (-3)
int install_step(int n);
/* How far the step under way is, in thousandths - for the one that
   takes minutes, the format of ThreadOS's partition - or -1 */
int install_progress(void);

/* Writes a new kernel (0), initrd (1) or loader (2) over the installed
   one on this disk's EFI partition. The previous system is backed up
   before the first file is replaced. 0 = done, -1 = writing failed,
   -3 = nothing installed here, -4 = not booted from the installed
   system, -5 = backup failed, -6 = an earlier update is incomplete. */
int install_update_file(int which, const void *data, uint32_t len);

/* An application package (.tapp) written into /EFI/ThreadOS/apps of the
   installed system it is running on, and taken at once where it can be.
   The data is the whole package; its signature is the caller's to check. */
#define INSTPKG_NOW           0   /* written, and its programs run now */
#define INSTPKG_NEXT_START    1   /* written; taken from the next start */
#define INSTPKG_FAILED      (-1)  /* writing it failed */
#define INSTPKG_NOT_INSTALLED (-3) /* not started from an installed system */
#define INSTPKG_NOT_PACKAGE (-4)  /* not a package, or not for this machine */
#define INSTPKG_NO_ROOM     (-5)  /* no room on the EFI partition */
#define INSTPKG_HAVE_IT     (-6)  /* that version or a newer one runs */
int install_package(const void *data, uint32_t len);

/* Restores the previous kernel, initrd and loader saved by an update.
   0 = done, -1 = writing failed, -3 = no installed system,
   -4 = not booted from the installed system, -5 = no valid backup. */
int install_update_rollback(void);

/* The two the text version uses: printing what would happen, and doing
   all the steps one after another. */
int install_plan(int mode, int disk);
int install_do(void);

/* Installing the way it is meant to be done: the whole screen, one
   program on it and nothing else within reach. Returns 1 when the
   screen was taken, 0 when it could not be (the desktop is already
   running - and a desktop with windows open cannot become a kiosk). */
int install_graphical(void);

#endif
