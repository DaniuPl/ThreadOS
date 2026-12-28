#ifndef THREADOS_JOURNAL_H
#define THREADOS_JOURNAL_H

#include <stdint.h>

/* A file system's journal, in ext3's format (kernel/journal.c): the
 * blocks the cache holds for it (bc_hold, kernel/bcache.c) go into it
 * together, as one transaction, and only then to their places. A
 * machine switched off at any moment comes back to the last whole
 * transaction (jnl_replay) - or e2fsck, on another machine, brings it
 * there.
 *
 * One journal at a time, the mounted file system's. Whoever calls does
 * so under the file system's lock. */

/* The journal whose n-th block is the file system's block map[n], of
   'len' blocks; 'blocks' and 'bs' are the file system's, 'base' the
   sector it starts at. 'map' is kept until jnl_close, and is the
   caller's to free. 0, or -1 with *why when its superblock is not one
   this can work with. */
int jnl_open(uint32_t base, uint32_t bs, uint32_t blocks,
             const uint32_t *map, uint32_t len, const char **why);
void jnl_close(void);

/* What the journal holds put into its places: how many transactions,
   -1 when it could not be done. The journal is empty after. What the
   cache has of the file system may be older than the disk then:
   nothing of it is to be kept. */
int jnl_replay(uint32_t *written);
/* What it holds is of no more use: the file system was put away
   properly after it */
int jnl_wipe(void);

/* The most blocks one transaction may have */
uint32_t jnl_room(void);
/* Everything the cache holds as one transaction, in the journal when
   this returns: the files' own bytes first, to their places, and the
   transaction before this one as well. -1 when the disk refused: the
   blocks are let go to their places all the same. */
int jnl_commit(void);

/* The first block of an empty journal of 'len' blocks, for a journal
   being made: 'bs' bytes into 'out' */
void jnl_format(uint8_t *out, uint32_t bs, uint32_t len,
                const uint8_t *uuid);

/* Transactions and blocks written into the journal since the start */
void jnl_stats(uint32_t *transactions, uint32_t *logged);

#endif
