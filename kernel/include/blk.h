#ifndef THREADOS_BLK_H
#define THREADOS_BLK_H

#include <stdint.h>

/* The block device layer
 *
 * The filesystem and the swapper do not need to know whether the disk
 * sits behind an AHCI controller or behind old ATA in PIO mode. What
 * they do need is that there is ONE disk they are reading and writing
 * - so this layer keeps a list of the disks the machine has and one of
 * them in use, and everything above it works on that one.
 *
 * The list is in order from newer to older: NVMe, then every AHCI
 * port with a disk on it, then the two drives of the old ATA bus. The
 * first one is in use at startup, which makes a machine with one disk
 * behave exactly as it did when this layer knew of only one. Sticks
 * come after them, and SD cards only once the machine runs.
 */

#define BLK_MAX 8

/* Finds the disks and takes the first one. 1 = there is at least one. */
int blk_init(void);
int blk_present(void);

/* How many there are, which one is in use, and how to change that.
   Changing it changes what the filesystem, the partition table and
   FAT are looking at - so whoever changes it has to mean it. -1 is
   "none", which is what a machine without a disk of its own has. */
int blk_count(void);
int blk_current(void);
int blk_use(int i);                  /* 0 = done, -1 = there is no such one */

/* Name of the driver behind the disk in use, and behind any of them */
const char *blk_name(void);
const char *blk_name_of(int i);
/* The disk in use's kind in a word: "NVMe", "SATA", "ATA", "USB", "SD" */
const char *blk_short_name(void);
/* Bytes read from and written to the disks since start */
void blk_bytes(uint64_t *read, uint64_t *written);

/* Whether a disk is on the old IDE bus: that driver speaks to fixed
   ports, never to a device it found, so this is how the Device Manager
   learns the IDE controller is in use */
int blk_has_ata(void);

/* Capacity in 512 B sectors (0 = unknown) */
uint32_t blk_sectors(void);
uint32_t blk_sectors_of(int i);

/* Sectors written to a disk since start, and in how many writes -
   one per request that reached its driver */
void blk_write_stats(int i, uint32_t *sectors, uint32_t *writes);

/* A disk plugged in while the machine runs, and one pulled out. The
   numbers on the list never move: a disk that leaves keeps its place
   and is marked gone, because somebody is reading that list and about
   to type a number from it. The next one plugged in may be given that
   place (blk_usb_free: whether it may). */
int blk_usb_added(int unit);     /* its number from 0, or -1: no room */
void blk_usb_gone(int unit);
int blk_usb_free(int unit);
/* Nobody else's reads and writes on a USB disk meanwhile: for the
   driver, while it gets to know one that was just plugged in */
void blk_usb_hold(void);
void blk_usb_let_go(void);
/* The same for a card in an SD card reader (kernel/include/sdcard.h):
   its number on the list from 0, or -1 when the list is full. A socket
   is one disk, whichever card is in it. */
int blk_sd_added(int unit, uint32_t sectors);
void blk_sd_gone(int unit);

/* For whoever keeps what it read from a disk (kernel/media.c). A count
   that grows whenever a disk arrives, leaves, or is written over as a
   whole; and which medium a disk is now: a number it has never had
   before each time one of these happens to it, 0 while it is gone. */
uint32_t blk_changes(void);
uint32_t blk_turn(int i);
/* Said by whoever writes a new table or file system over a disk */
void blk_rewritten(int i);

/* Read/write 'count' consecutive sectors. The buffer must lie in
   physically contiguous memory - with AHCI the controller reaches for
   it itself. 0 = OK, -1 = error. */
int blk_read(uint32_t lba, uint32_t count, void *buf);
int blk_write(uint32_t lba, uint32_t count, const void *buf);
/* The disk's own write cache emptied onto its medium, so that what was
   written before is there when the power goes: 0, or -1 */
int blk_flush(void);

/* The same on a disk named by its number, whichever one is in use: for
   a file system's cache, which writes back at moments of its own, and
   for FAT on a stick. Neither moves the disk in use, which another
   core may be reading through at the same time. */
int blk_read_on(int disk, uint32_t lba, uint32_t count, void *buf);
int blk_write_on(int disk, uint32_t lba, uint32_t count, const void *buf);
int blk_flush_on(int disk);

/* Memory for the sectors of a volume on their way: 'bytes' of it, all
   zeros, or 0 when there is none in one piece. Asked for when a volume
   first turns up and not set aside from the start, because it adds up
   and most machines most of the time have no stick or card in them.
   From 64 KiB it is aligned to 64 KiB: an xHCI controller may not have
   one TRB cross such a line, and the driver splits a transfer there; a
   split inside such a buffer would not fall on a whole packet of a
   SuperSpeed stick, and a short packet in the middle of the data ends
   the data for the device. blk_memory_back is only for memory no disk
   was given yet: one that was given up on may still be writing there,
   so a driver keeps what it has for the next volume. */
void *blk_memory(uint32_t bytes);
void blk_memory_back(void *p, uint32_t bytes);

/* A disk on USB: its commands go through the USB host controller,
   which other drivers use as well under the big kernel lock */
int blk_is_usb(int disk);
/* An SD card: found only once the system runs, so it is no place to
   install the system to */
int blk_is_card(int disk);

#endif
