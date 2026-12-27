#ifndef STUB_PMM_H
#define STUB_PMM_H
#include <stdint.h>
#define PAGE_SIZE 4096u
/* Page frames, from kernel_harness.c: each one with nothing mapped behind
   it, and gone when it is given back */
uint32_t pmm_alloc_frame(void);
void pmm_free_frame(uint64_t addr);
uint32_t pmm_total_frames(void);
uint32_t pmm_used_frames(void);
#endif
