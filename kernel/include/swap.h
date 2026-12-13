#ifndef THREADOS_SWAP_H
#define THREADOS_SWAP_H

#include <stdint.h>

/* Swapping pages to disk
 *
 * A store for pages evicted from memory. We reserve the space through
 * the filesystem (a file 'swap.sys') so that 'df' and 'fls' tell the
 * truth and so that nobody writes over it - but the pages themselves
 * travel back and forth directly through the block layer, by sector
 * numbers on the disk the file was made on, bypassing the TFS code.
 * TFS has one shared block buffer, and swapping can start in the
 * middle of any file operation; getting in its way there would end in
 * a broken disk.
 *
 * A slot holds one page, and one use of it at a time. Each use has a
 * number of its own (its generation), and the page table entry of a
 * page on the disk carries both: an entry read before the page came
 * back and went out again - into the same slot - is not mistaken for
 * the one that names it now.
 */

/* How many bits of an entry name the slot, and how many the use */
#define SWAP_SLOT_BITS 12               /* 4096 slots: 16 MiB */
#define SWAP_GEN_BITS  28
#define SWAP_GEN_MASK  ((1u << SWAP_GEN_BITS) - 1)

/* Creates the swap file on the file system in use (after fs_init, in a
   thread context), unless one is in use already. */
void swap_init(void);

/* A free slot for a page about to be written out: its number, and in
   'gen' the use it starts; -1 when there is none, or while the swap
   file is being emptied. Its page is on its way to the disk until
   swap_write is done with it. */
int swap_alloc_slot(uint32_t *gen);
/* One more page table entry naming the use (a fork gives the child the
   parent's): 0, or -1 when the use is over - the page has come back in
   meanwhile, and the entry is to be read again. Waits for the page to
   reach the disk first. */
int swap_share_slot(int slot, uint32_t gen);
/* An entry that named the use no longer does */
void swap_free_slot(int slot, uint32_t gen);
/* 'more' entries naming a use whose page is still on its way out: a
   page several spaces map goes to the disk once, for all of them
   (kernel64/paging64.c). 0, or -1 when the use is over. */
int swap_more_refs(int slot, uint32_t gen, uint32_t more);
/* How many entries name the use: 0 when it is over */
uint32_t swap_slot_refs(int slot, uint32_t gen);

/* Moves 4 KiB between a frame and the disk. swap_write: 1 = the frame
   is the caller's to free (the page is on the disk, or nobody names it
   any more); 0 = the disk refused it, and the slot keeps the frame,
   page and all, as its own - the page comes back from there.
   swap_read: 0 = the page is in 'frame'; -1 = the use is over, or the
   disk failed. */
int swap_write(int slot, uint32_t gen, uint32_t frame);
int swap_read(int slot, uint32_t gen, void *frame);
/* A slot swap_alloc_slot gave that no entry came to name after all:
   it is free again, unwritten */
void swap_cancel_slot(int slot, uint32_t gen);

/* The swap file lies on 'disk' (blk's numbering) between sectors 'lba'
   and 'lba' + 'count' - which are about to be written over: every
   page in it is brought back into memory, and swapping stops until
   swap_init. 0 = nothing of it is there any more; -1 = the pages did
   not fit into memory, and everything stays as it was. */
int swap_let_go(int disk, uint64_t lba, uint64_t count);

/* 1 when any of the swap file's sectors lies on 'disk' between 'lba'
   and 'lba' + 'count': its pages go to and from the disk by sector
   number, past the file system's lock */
int swap_covers(int disk, uint64_t lba, uint64_t count);

/* Statistics for the 'mem' command */
void swap_stats(uint32_t *used, uint32_t *total,
                uint32_t *out, uint32_t *in);

#endif
