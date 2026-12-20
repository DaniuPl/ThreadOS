/* The page allocator of the ARM64 kernel
 *
 * The x86 kernels build theirs from the Multiboot memory map; here the
 * memory comes from the device tree. One run of pages covers it from
 * its lowest address to its highest; what lies between a phone's
 * memory ranges, and the no-map regions its firmware keeps (mmu.c
 * leaves both unmapped), is a hole: taken for good, and counted
 * neither as RAM nor as used. Everything else is the same promise
 * kernel/include/pmm.h makes - which is the point: the shared
 * kernel/heap.c is built on it unchanged.
 *
 * A count of owners per 4 KiB page, 0 for a free one: a page shared
 * after fork, copied on the first write, and the pages of shared memory
 * mapped by several programs have more than one, and go back only with
 * the last (pmm_frame_ref). Taken from the start: what lies below
 * first_free, and then whatever pmm_reserve is told is in use - the
 * kernel with its .bss, the device tree, the ramdisk, wherever the
 * bootloader put each, and the regions the tree reserves. The kernel's
 * own frames are 32-bit addresses, and so are programs' here (the PC's
 * can lie above 4 GiB, so the interface takes 64): only RAM below
 * 4 GiB is handed out; on virt that is the first three gigabytes,
 * which is more than this kernel will want for a long time.
 *
 * A single page is looked for from where the last one was found, not
 * from the start: a fork takes thousands, one after another, and the
 * pages near the start are the ones least likely to be free.
 */

#include <stdint.h>
#include "arm64.h"
#include "../kernel/include/pmm.h"
#include "../kernel/include/spinlock.h"

#define MAX_FRAMES (3u << 18)            /* 3 GiB of 4 KiB pages */

/* 32 bits, which no count can fill: an owner is an entry in a page
   table, and 2^32 of them would take 32 GiB of tables. 16 bits stopped
   one short of the hole mark, and a program that mapped one shared page
   that many times took owners that were never counted - as it ended it
   gave them all back, and the frame went free with its memfd still
   naming it. */
static uint32_t refs[MAX_FRAMES];
#define HOLE 0xFFFFFFFFu                 /* refs of a page that is not RAM */
static uint64_t base;                    /* the first page's address */
static uint32_t frames, used, hint;
static uint32_t holes;                   /* pages that are not RAM */
static uint64_t span;                    /* pages from base to the top */
static uint32_t ram_kib;
static struct spinlock lock = SPINLOCK_FREE;

static int taken(uint32_t i)
{
    return refs[i] != 0;
}

static void mark(uint32_t i, int on)
{
    refs[i] = on ? 1 : 0;
}

static uint32_t index_of(uint32_t addr)
{
    if (addr < base || addr % PAGE_SIZE)
        return ~0u;
    uint32_t i = (uint32_t)((addr - base) / PAGE_SIZE);
    return i < frames ? i : ~0u;
}

void pmm_init_range(uint64_t ram_base, uint64_t ram_size, uint64_t first_free)
{
    ram_kib = (uint32_t)(ram_size / 1024);
    base = ram_base;
    span = ram_size / PAGE_SIZE;
    uint64_t top = ram_base + ram_size;
    if (top > 0x100000000ULL)
        top = 0x100000000ULL;
    uint64_t n = top > ram_base ? (top - ram_base) / PAGE_SIZE : 0;
    frames = n > MAX_FRAMES ? MAX_FRAMES : (uint32_t)n;

    uint64_t reserved = (first_free - ram_base + PAGE_SIZE - 1) / PAGE_SIZE;
    for (uint32_t i = 0; i < frames && i < reserved; i++)
        mark(i, 1);
    used = reserved < frames ? (uint32_t)reserved : frames;
    holes = 0;
}

/* Pages that are not RAM to use: taken, and out of the count. Called
   before anything is reserved there; a page reserved already moves from
   used to the hole. */
void pmm_hole(uint64_t start, uint64_t size)
{
    if (!size || start + size <= base)
        return;
    uint64_t first = start > base ? (start - base) / PAGE_SIZE : 0;
    uint64_t end = (start + size - base + PAGE_SIZE - 1) / PAGE_SIZE;
    uint64_t kib = 0;
    for (uint64_t i = first; i < end && i < frames; i++) {
        if (refs[i] == HOLE)
            continue;
        if (taken((uint32_t)i))
            used--;
        refs[i] = HOLE;
        holes++;
        kib += PAGE_SIZE / 1024;
    }
    /* Above the pages counted here (4 GiB) but below the top, by its
       size; a region outside the memory entirely takes nothing from it */
    uint64_t lo = first > frames ? first : frames, hi = end < span ? end : span;
    if (hi > lo)
        kib += (hi - lo) * (PAGE_SIZE / 1024);
    ram_kib = kib < ram_kib ? ram_kib - (uint32_t)kib : 0;
}

/* Pages something else is in, wherever they are: the device tree a
   bootloader put above the kernel, which the kernel goes on reading */
void pmm_reserve(uint64_t start, uint64_t size)
{
    if (!size || start + size <= base)
        return;
    uint64_t first = start > base ? (start - base) / PAGE_SIZE : 0;
    uint64_t end = (start + size - base + PAGE_SIZE - 1) / PAGE_SIZE;
    for (uint64_t i = first; i < end && i < frames; i++)
        if (!taken((uint32_t)i)) {
            mark((uint32_t)i, 1);
            used++;
        }
}

uint32_t pmm_alloc_contiguous(uint32_t n)
{
    if (!n)
        return 0;
    irqflags_t f = spin_lock_irq(&lock);
    uint32_t run = 0;
    for (uint32_t i = 0; i < frames; i++) {
        run = taken(i) ? 0 : run + 1;
        if (run == n) {
            uint32_t first = i + 1 - n;
            for (uint32_t k = first; k <= i; k++)
                mark(k, 1);
            used += n;
            spin_unlock_irq(&lock, f);
            return (uint32_t)(base + (uint64_t)first * PAGE_SIZE);
        }
    }
    spin_unlock_irq(&lock, f);
    return 0;
}

uint32_t pmm_alloc_frame(void)
{
    irqflags_t f = spin_lock_irq(&lock);
    for (uint32_t k = 0; k < frames; k++) {
        uint32_t i = hint + k < frames ? hint + k : hint + k - frames;
        if (!taken(i)) {
            mark(i, 1);
            used++;
            hint = i + 1 < frames ? i + 1 : 0;
            spin_unlock_irq(&lock, f);
            return (uint32_t)(base + (uint64_t)i * PAGE_SIZE);
        }
    }
    spin_unlock_irq(&lock, f);
    return 0;
}

/* RAM is RAM here: no zone below a gigabyte to keep for devices */
uint64_t pmm_alloc_user_frame(void)
{
    return pmm_alloc_frame();
}

void pmm_free_frame(uint64_t addr)
{
    uint32_t i = addr >> 32 ? ~0u : index_of((uint32_t)addr);
    if (i == ~0u)
        return;
    irqflags_t f = spin_lock_irq(&lock);
    if (taken(i) && refs[i] != HOLE && --refs[i] == 0)
        used--;
    spin_unlock_irq(&lock, f);
}

void pmm_frame_ref(uint64_t addr)
{
    uint32_t i = addr >> 32 ? ~0u : index_of((uint32_t)addr);
    if (i == ~0u)
        return;
    irqflags_t f = spin_lock_irq(&lock);
    if (taken(i) && refs[i] != HOLE)
        refs[i]++;
    spin_unlock_irq(&lock, f);
}

uint32_t pmm_frame_refs(uint64_t addr)
{
    uint32_t i = addr >> 32 ? ~0u : index_of((uint32_t)addr);
    return i == ~0u ? 0 : refs[i];
}

uint32_t pmm_total_frames(void) { return frames - holes; }
uint32_t pmm_used_frames(void)  { return used; }
uint32_t pmm_ram_kib(void)      { return ram_kib; }
