#ifndef THREADOS_SDCARD_H
#define THREADOS_SDCARD_H

#include <stdint.h>

/* SD cards in a reader that follows the SD Host Controller standard
   (PCI class 08/05). The driver is written in Rust: kernel/rust/sdcard.rs
   (the card) and sdhci.rs (the reader).

   A 'unit' is a socket, from 0. The block layer (kernel/blk.c) is told
   when a card goes in and when it comes out - blk_sd_added and
   blk_sd_gone - and is the only one to call the three below. They sleep
   while the card works. */

/* Finds the readers and starts the thread that watches their sockets.
   Needs the scheduler. A card that is in at the start is found by the
   same thread a moment later, so it is never the disk the system
   starts from - and never one the file system would format. */
void sdcard_init(void);

/* 'count' sectors of 512 B, any number of them, to or from any memory
   the kernel can reach: 0, or -1 - also for a write to a card that is
   write-protected */
int sdcard_read(int unit, uint32_t lba, uint32_t count, void *buf);
int sdcard_write(int unit, uint32_t lba, uint32_t count, const void *buf);
/* 0 once the card has finished programming what it was given */
int sdcard_flush(int unit);

#endif
