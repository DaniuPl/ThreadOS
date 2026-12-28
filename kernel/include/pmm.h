#ifndef THREADOS_PMM_H
#define THREADOS_PMM_H

#include <stdint.h>
#include "multiboot.h"

#define PAGE_SIZE 4096u

/* Builds the frame bitmap from the Multiboot memory map */
void pmm_init(const struct multiboot_info *mbi);

/* Returns the physical address of a free 4 KiB frame (0 = out of memory).
   It lies in the low, identity-mapped gigabyte: the kernel may use it
   at its own address, and a device may be given that address. */
uint32_t pmm_alloc_frame(void);

/* A frame for a page of a program, preferably from above the low
   gigabyte - and, on a machine with more, from above 4 GiB: a 64-bit
   address, like every call below that takes one. Its contents are
   reached at phys_ptr() (kernel64/paging64.h), not at its address, and
   it is no buffer for a device. */
uint64_t pmm_alloc_user_frame(void);

/* Whom to ask for memory when there are no free frames. The function
   must free at least one frame and return 1; 0 means "there is nothing
   left to give back". Set by the swapper (swap_init). */
void pmm_set_reclaim(int (*fn)(void));

/* Whom to ask to empty the frames [lo, hi): every program's page in
   them goes to the swap file. Returns how many frames came free. Set
   by the swapper with the other one. */
void pmm_set_reclaim_range(int (*fn)(uint32_t lo, uint32_t hi));

/* Returns the address of the first of n consecutive free frames (0 = none) */
uint32_t pmm_alloc_contiguous(uint32_t n);

/* Gives back the 'had' frames at 'old' for a run of 'n', which may lie
   over them: for a buffer that needs another size on a machine without
   room for both. What was in the old one is lost. 0 = there is no such
   run, and then the old one is the caller's as before. (PC only) */
uint32_t pmm_trade_contiguous(uint32_t old, uint32_t had, uint32_t n);

/* Releases one owner of a frame; the frame goes back to the pool only
   when it was the last one (see pmm_frame_ref - copy-on-write) */
void pmm_free_frame(uint64_t addr);

/* Adds an owner to a frame (a page shared after fork) */
void pmm_frame_ref(uint64_t addr);

/* Number of owners of a frame (0 = free) */
uint32_t pmm_frame_refs(uint64_t addr);

uint32_t pmm_total_frames(void);
uint32_t pmm_used_frames(void);
/* Frames a program's pages can still get without anything going out to
   the swap file */
uint32_t pmm_user_frames_free(void);
uint32_t pmm_ram_kib(void);    /* all detected RAM in KiB */

/* The address just past the last managed frame - how far the direct
   map of all memory has to reach */
uint64_t pmm_managed_top(void);
/* The same below 4 GiB: where RAM ends and the devices' window begins */
uint64_t pmm_ram_top4(void);

/* The end of the low, identity-mapped part (at most 1 GiB) */
uint64_t pmm_low_top(void);

#endif
