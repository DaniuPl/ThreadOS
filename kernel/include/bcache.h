#ifndef THREADOS_BCACHE_H
#define THREADOS_BCACHE_H

#include <stdint.h>

/* The block cache (kernel/bcache.c): a file system's blocks in memory,
 * written back to the disk later and in an order the file system
 * declares.
 *
 * One file system at a time - the one being mounted - on one disk,
 * which every read and write names to the block layer, whatever disk
 * that is pointed at meanwhile. Blocks are named by their number in the
 * file system; the caller keeps them inside it. Whoever calls these does
 * so as the file system does: one call at a time, under its lock
 * (kernel/fs.c). */

/* The file system from sector 'base', blocks of 'bs' bytes ('spb'
   sectors), 'blocks' of them, on disk number 'disk'. Whatever was
   cached is dropped unwritten - write it first (bc_sync_some) when it
   matters. 0, or -1 when there is no memory for a cache at all (then
   every call goes straight to the disk, as before the cache). */
int bc_start(int disk, uint32_t base, uint32_t spb, uint32_t bs,
             uint32_t blocks);
/* Nothing cached any more, nothing written: the disk is about to be
   formatted from under it */
void bc_drop(void);
/* At most n blocks (n >= 8): the fuzz harness, to make eviction - and
   the order it writes in - happen all the time. 0 sizes it from RAM. */
void bc_limit(uint32_t n);

int bc_read(uint32_t b, void *buf);
/* The whole block replaced; on the disk later */
int bc_write(uint32_t b, const void *buf);
/* A new block, zeros, without reading what was on the disk there */
int bc_zero(uint32_t b);

/* 'later' is not to reach the disk before what 'first' holds now does.
   Called after first's change and before later's - the change in
   'later' that depends on it may also still be in the caller's hands.
   Never a cycle: where one would be, 'first' is written there and
   then instead. */
void bc_order(uint32_t later, uint32_t first);
/* The order 'later' after 'first' is not needed after all: later no
   longer points at first */
void bc_unorder(uint32_t later, uint32_t first);
/* This block on the disk now - and before it, whatever it must follow */
int bc_flush(uint32_t b);
/* A block given back: what the cache holds of it is never written */
void bc_forget(uint32_t b);

/* Writes back up to 'max' dirty blocks, those dirty since change
   number 'upto' or earlier (bc_now()) and whatever they must follow;
   the number written, and -1 in *err on a disk error. Never more than
   'max', so a sync made of these waits for nobody long. */
uint32_t bc_sync_some(uint32_t max, uint32_t upto, int *err);
uint32_t bc_now(void);
uint32_t bc_dirty(void);
/* Ticks (pit_ticks) since the last write into the cache, and since
   the oldest block still dirty became so */
uint32_t bc_idle_ticks(void);
uint32_t bc_age_ticks(void);

/* Straight to the cache's disk, past the cache: the superblock, and
   blocks the cache must never hold (the swap file's) */
int bc_raw_read(uint32_t lba, uint32_t count, void *buf);
int bc_raw_write(uint32_t lba, uint32_t count, const void *buf);
/* The disk's own write cache emptied onto the platter or flash. The
   cache does this itself between a write and one that must follow it;
   'sync' does it at the end. */
int bc_disk_flush(void);

/* For mappings, which reach file blocks from a page fault: a block's
   bytes as the cache has them - 0, or -1 when it holds none and the
   disk has them. Changes nothing, so it is safe in the middle of any
   other call. */
int bc_peek(uint32_t b, void *dst);
/* A mapping's page written back: the block's bytes replaced, on the
   disk now */
int bc_store(uint32_t b, const void *src);

/* What the cache has done, for 'sync' and the tests: blocks written
   back, reads it answered, reads it had to make, frames it holds and
   may hold, and disk flushes made to keep an order */
void bc_stats(uint32_t *written, uint32_t *hits, uint32_t *misses,
              uint32_t *cached, uint32_t *capacity, uint32_t *barriers);

#endif
