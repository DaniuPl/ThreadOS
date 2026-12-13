/* The MMU: one address space, mapped onto itself
 *
 * With the MMU off, every access is to Device memory: nothing is
 * cached, an unaligned access is a fault, and the exclusive loads and
 * stores a lock is built from do not work. So the MMU goes on early,
 * with the simplest tables there are - each address mapped to itself -
 * just to give each range of the physical map the right kind:
 *
 *   the first gigabyte (flash, the GIC, the UART, other devices) as
 *   Device memory, in 2 MiB blocks, never executable;
 *   RAM, from the device tree, as Normal write-back memory: in 1 GiB
 *   blocks where a gigabyte is all RAM, in 2 MiB blocks and 4 KiB pages
 *   where it is not - around the holes between a phone's memory ranges
 *   and its no-map regions, which are not mapped at all. The processor
 *   may read ahead into anything mapped as Normal memory, and on a
 *   Qualcomm phone a read of the modem's or TrustZone's memory resets
 *   it.
 *
 * The first 2 MiB block is left out on purpose: address 0 is then not
 * the flash but a fault, and a null pointer is caught instead of read.
 *
 * 4 KiB granule, 39-bit addresses (T0SZ 25), so the walk starts at
 * level 1 where every entry is a gigabyte. Only TTBR0 is used: a
 * program's table (below) is this one with the program's pages added.
 */

#include <stdint.h>
#include "arm64.h"
#include "proc.h"
#include "../kernel/include/pmm.h"
#include "fdt.h"

extern char __kernel_start[];

#define ENTRIES 512
static uint64_t l1[ENTRIES] __attribute__((aligned(4096)));
static uint64_t l2_low[ENTRIES] __attribute__((aligned(4096)));
/* The finer tables for RAM, built before there is a page allocator to
   take them from: a gigabyte that is not all RAM takes a level 2 table,
   and a 2 MiB block that is not, a level 3 one. A phone's regions are
   mostly whole megabytes, so few blocks need pages. */
#define L2_POOL 16
#define L3_POOL 64
static uint64_t l2_pool[L2_POOL][ENTRIES] __attribute__((aligned(4096)));
static uint64_t l3_pool[L3_POOL][ENTRIES] __attribute__((aligned(4096)));
static int l2_used, l3_used;

/* MAIR_EL1 holds eight memory kinds; a descriptor names one by index */
#define ATTR_DEVICE 0               /* Device-nGnRE */
#define ATTR_NORMAL 1               /* Normal, write-back, read/write-allocate */
#define ATTR_NC     2               /* Normal, not cached: a screen's memory */
#define MAIR_VALUE  (0x04UL << (8 * ATTR_DEVICE) | 0xFFUL << (8 * ATTR_NORMAL) | \
                     0x44UL << (8 * ATTR_NC))

#define DESC_BLOCK  0x1UL
#define DESC_TABLE  0x3UL
#define DESC_PAGE   0x3UL
#define ATTRIDX(i)  ((uint64_t)(i) << 2)
#define SH_INNER    (3UL << 8)
#define AF          (1UL << 10)     /* accessed: else the first touch faults */
#define PXN         (1UL << 53)
#define UXN         (1UL << 54)

#define GIB         (1UL << 30)
#define MIB2        (1UL << 21)

#define PAGE4K      4096UL

/* How much of [a, a+len) the memory ranges cover - their union: a tree
   whose ranges overlap must not make a hole look covered */
static uint64_t ram_in(const struct fdt_info *fi, uint64_t a, uint64_t len)
{
    uint64_t at = a, end = a + len, sum = 0;
    while (at < end) {
        uint64_t next = end;
        int in = 0;
        for (int i = 0; i < fi->mem_n; i++) {
            uint64_t lo = fi->mem_start[i], hi = lo + fi->mem_size[i];
            if (lo <= at && hi > at) {
                uint64_t stop = hi < end ? hi : end;
                sum += stop - at;
                at = stop;
                in = 1;
                break;
            }
            if (lo > at && lo < next)
                next = lo;
        }
        if (!in)
            at = next;
    }
    return sum;
}

/* Whether [a, a+len) touches a no-map region; 2 if one holds all of it */
static int nomap_in(const struct fdt_info *fi, uint64_t a, uint64_t len)
{
    int touched = 0;
    for (int i = 0; i < fi->resv_n; i++) {
        if (!fi->resv_nomap[i])
            continue;
        uint64_t lo = fi->resv_start[i], hi = lo + fi->resv_size[i];
        if (lo <= a && hi >= a + len)
            return 2;
        if (lo < a + len && hi > a)
            touched = 1;
    }
    return touched;
}

/* All of it RAM to map, none of it, or some */
enum { MAP_NONE, MAP_ALL, MAP_SOME };
static int ram_kind(const struct fdt_info *fi, uint64_t a, uint64_t len)
{
    uint64_t ram = ram_in(fi, a, len);
    int nomap = nomap_in(fi, a, len);
    if (!ram || nomap == 2)
        return MAP_NONE;
    if (ram == len && !nomap)
        return MAP_ALL;
    return MAP_SOME;
}

/* Whether all of [a, a+len) is RAM these tables map, to the page */
int mmu_ram_mapped(const struct fdt_info *fi, uint64_t a, uint64_t len)
{
    uint64_t lo = a & ~(PAGE4K - 1);
    uint64_t hi = (a + len + PAGE4K - 1) & ~(PAGE4K - 1);
    return len && hi > lo && ram_kind(fi, lo, hi - lo) == MAP_ALL;
}

/* A level 2 or 3 table under this entry, made from the pools if the
   entry is empty; 0 when the pools are spent, or the entry is a block */
static uint64_t *table_under(uint64_t *entry, int level)
{
    if ((*entry & 3) == DESC_TABLE)
        return (uint64_t *)(uintptr_t)(*entry & 0x0000FFFFFFFFF000UL);
    if (*entry)
        return 0;
    uint64_t *t;
    if (level == 2) {
        if (l2_used == L2_POOL)
            return 0;
        t = l2_pool[l2_used++];
    } else {
        if (l3_used == L3_POOL)
            return 0;
        t = l3_pool[l3_used++];
    }
    for (unsigned i = 0; i < ENTRIES; i++)
        t[i] = 0;
    *entry = (uint64_t)(uintptr_t)t | DESC_TABLE;
    return t;
}

/* The screen a bootloader left lit, mapped not cached: what is written
   reaches the memory the display reads, with no cache to clean. It
   has to be memory mmu_build left out (kmain makes it a no-map region
   first), or it would be mapped twice with two kinds - which the
   architecture leaves unpredictable. Above the first gigabyte only.
   Called once, before the MMU is on. */
int mmu_map_nc(uint64_t base, uint64_t size)
{
    uint64_t at = base & ~(PAGE4K - 1);
    uint64_t end = (base + size + PAGE4K - 1) & ~(PAGE4K - 1);
    if (!size || at < GIB || end <= at || end > (uint64_t)USER_L1_FIRST * GIB)
        return -1;
    uint64_t kind = ATTRIDX(ATTR_NC) | SH_INNER | AF | PXN | UXN;
    while (at < end) {
        uint64_t *l2 = table_under(&l1[at / GIB], 2);
        if (!l2)
            return -2;
        uint64_t *e2 = &l2[(at / MIB2) % ENTRIES];
        if (!(at & (MIB2 - 1)) && end - at >= MIB2 && !*e2) {
            *e2 = at | kind | DESC_BLOCK;
            at += MIB2;
            continue;
        }
        uint64_t *l3 = table_under(e2, 3);
        if (!l3)
            return -2;
        l3[(at / PAGE4K) % ENTRIES] = at | kind | DESC_PAGE;
        at += PAGE4K;
    }
    return 0;
}

/* Built once, by the first core; every core then walks the same tables */
int mmu_build(const struct fdt_info *fi)
{
    /* RAM above the first gigabyte, which is devices, and below where
       programs' addresses start */
    if (fi->mem_n == 0 || fi->mem_base < GIB ||
        fi->mem_top > (uint64_t)USER_L1_FIRST * GIB)
        return -1;

    for (unsigned i = 1; i < ENTRIES; i++)
        l2_low[i] = i * MIB2 | ATTRIDX(ATTR_DEVICE) | AF | PXN | UXN |
                    DESC_BLOCK;
    l1[0] = (uint64_t)(uintptr_t)l2_low | DESC_TABLE;
    /* No code runs from RAM but the kernel's own: none at EL0 at all
       (UXN), and at EL1 none outside the gigabyte the kernel image lies
       in (PXN) - a buffer there that held bytes from outside is not a
       place to jump into. Finer than a gigabyte would need tables of
       2 MiB entries for the kernel's own, which is for later. */
    uint64_t kernel_gb = (uint64_t)(uintptr_t)__kernel_start / GIB;
    l2_used = l3_used = 0;
    for (uint64_t gb = fi->mem_base / GIB; gb <= (fi->mem_top - 1) / GIB;
         gb++) {
        uint64_t ram = ATTRIDX(ATTR_NORMAL) | SH_INNER | AF | UXN |
                       (gb == kernel_gb ? 0 : PXN);
        int kind = ram_kind(fi, gb * GIB, GIB);
        if (kind == MAP_NONE)
            continue;
        if (kind == MAP_ALL) {
            l1[gb] = gb * GIB | ram | DESC_BLOCK;
            continue;
        }
        if (l2_used == L2_POOL)
            return -2;
        uint64_t *l2 = l2_pool[l2_used++];
        for (unsigned i = 0; i < ENTRIES; i++) {
            uint64_t at = gb * GIB + i * MIB2;
            int k2 = ram_kind(fi, at, MIB2);
            if (k2 == MAP_ALL)
                l2[i] = at | ram | DESC_BLOCK;
            if (k2 != MAP_SOME)
                continue;
            if (l3_used == L3_POOL)
                return -2;
            uint64_t *l3 = l3_pool[l3_used++];
            for (unsigned j = 0; j < ENTRIES; j++) {
                uint64_t pg = at + j * PAGE4K;
                l3[j] = ram_kind(fi, pg, PAGE4K) == MAP_ALL
                        ? pg | ram | DESC_PAGE : 0;
            }
            l2[i] = (uint64_t)(uintptr_t)l3 | DESC_TABLE;
        }
        l1[gb] = (uint64_t)(uintptr_t)l2 | DESC_TABLE;
    }
    return 0;
}

/* The first core, once, before its caches go on: everything it wrote
   with them off - the addresses boot.S moved, the .bss it cleared, the
   tables above, its stack - went straight to memory, while the caches
   may still hold the same lines as the bootloader left them, cleaned
   but valid. Read through the caches those would be the old bytes. So
   they are dropped, not written back: there is nothing newer in them.
   Only here: a later core doing this would drop what the first one
   wrote through its caches since. QEMU keeps no caches, so no test can
   tell; a phone does. */
void mmu_forget(uint64_t start, uint64_t end)
{
    uint64_t line = 4UL << ((read_sysreg(ctr_el0) >> 16) & 0xF);
    for (uint64_t a = start & ~(line - 1); a < end; a += line)
        __asm__ volatile("dc ivac, %0" :: "r"(a) : "memory");
    __asm__ volatile("dsb sy" ::: "memory");
}

/* Each core has its own MMU registers, so each core does this */
void mmu_switch_on(void)
{
    /* The physical address size the core supports goes into TCR as is */
    uint64_t parange = read_sysreg(id_aa64mmfr0_el1) & 0xF;
    uint64_t tcr = 25                   /* T0SZ: 39-bit addresses */
                 | 1UL << 8             /* IRGN0: walks cached, write-back */
                 | 1UL << 10            /* ORGN0: the same, outer */
                 | 3UL << 12            /* SH0: inner shareable */
                 | 0UL << 14            /* TG0: 4 KiB granule */
                 | 1UL << 23            /* EPD1: no walks through TTBR1 */
                 | parange << 32;       /* IPS */

    write_sysreg(mair_el1, MAIR_VALUE);
    write_sysreg(tcr_el1, tcr);
    write_sysreg(ttbr0_el1, (uint64_t)(uintptr_t)l1);
    /* The tables were written with the MMU off, straight to memory; the
       barriers make sure the walker sees them, and nothing stale is left
       in the TLB from before */
    __asm__ volatile("dsb ish; tlbi vmalle1; dsb ish; isb" ::: "memory");

    uint64_t sctlr = read_sysreg(sctlr_el1);
    sctlr |= 1UL << 0                   /* M: the MMU */
           | 1UL << 2                   /* C: data cache */
           | 1UL << 12                  /* I: instruction cache */
           /* A program that writes code - a JIT - makes the instruction
              cache see it itself, as on Linux: it reads the line sizes
              (UCT: CTR_EL0 at EL0) and cleans and invalidates by
              address (UCI: DC CVAU, IC IVAU at EL0). Without them its
              first such instruction ends it. */
           | 1UL << 15                  /* UCT */
           | 1UL << 26;                 /* UCI */
    write_sysreg(sctlr_el1, sctlr);
    __asm__ volatile("isb" ::: "memory");
}

/* --- the tables of a program ------------------------------------------
 *
 * A program has a table of its own for TTBR0: the kernel's entries (the
 * devices and RAM, each address on itself, reachable only at EL1 - their
 * AP bits give EL0 nothing) copied in, and its own pages above
 * USER_BASE, which no entry of the kernel's reaches. The kernel's half
 * being the same in every table is what lets the kernel run, take an
 * interrupt or switch threads in whichever table is loaded, and read a
 * program's memory where it is, through the pointer the program gave.
 *
 * A program's pages are 4 KiB, in level 2 and level 3 tables made as
 * they are needed. Every one is non-global (nG), never executable at
 * EL1 (PXN), and executable at EL0 only where the program's file said
 * so; writable ones are not executable - but for the memory a program
 * asked for to write code into and run it (UMAP_CODE, a JIT's).
 */


#define AP_EL0_RW   (1UL << 6)
#define AP_EL0_RO   (3UL << 6)
#define NG          (1UL << 11)
#define AP_MASK     (3UL << 6)
#define ADDR_MASK   0x0000FFFFFFFFF000UL
/* Bits the hardware leaves to software (55-58): a page of shared memory,
   which fork shares rather than copies, and a page shared after fork
   until the first write, read-only until then */
#define SW_SHARED   (1UL << 55)
#define SW_COW      (1UL << 56)

uint64_t mmu_kernel_ttbr0(void)
{
    return (uint64_t)(uintptr_t)l1;
}

static uint64_t *zeroed_frame(void)
{
    uint32_t pa = pmm_alloc_frame();
    if (!pa)
        return 0;
    uint64_t *p = (uint64_t *)(uintptr_t)pa;
    for (int i = 0; i < ENTRIES; i++)
        p[i] = 0;
    return p;
}

uint64_t *uspace_new(void)
{
    uint64_t *t = zeroed_frame();
    if (!t)
        return 0;
    for (int i = 0; i < ENTRIES; i++)
        t[i] = i < USER_L1_FIRST ? l1[i] : 0;
    return t;
}

/* The level 3 entry for va, its tables made on the way when 'make' */
static uint64_t *pte_of(uint64_t *t, uint64_t va, int make)
{
    unsigned i1 = (va >> 30) & 511, i2 = (va >> 21) & 511,
             i3 = (va >> 12) & 511;
    if (i1 < USER_L1_FIRST)
        return 0;
    uint64_t *tables[2] = { t, 0 };
    unsigned idx[2] = { i1, i2 };
    for (int lv = 0; lv < 2; lv++) {
        uint64_t e = tables[lv][idx[lv]];
        if (!(e & 1)) {
            if (!make)
                return 0;
            uint64_t *n = zeroed_frame();
            if (!n)
                return 0;
            tables[lv][idx[lv]] = (uint64_t)(uintptr_t)n | DESC_TABLE;
            e = tables[lv][idx[lv]];
        }
        if (lv == 0)
            tables[1] = (uint64_t *)(uintptr_t)(e & ADDR_MASK);
        else
            return (uint64_t *)(uintptr_t)(e & ADDR_MASK) + i3;
    }
    return 0;
}

int uspace_map(uint64_t *t, uint64_t va, uint64_t pa, int flags)
{
    uint64_t *pte = pte_of(t, va, 1);
    if (!pte || (*pte & 1))
        return -1;                       /* outside, no memory, or taken */
    uint64_t d = (pa & ADDR_MASK) | DESC_PAGE | ATTRIDX(ATTR_NORMAL) |
                 SH_INNER | AF | NG | PXN |
                 ((flags & UMAP_WRITE) ? AP_EL0_RW : AP_EL0_RO) |
                 ((flags & UMAP_CODE) ||
                  ((flags & UMAP_EXEC) && !(flags & UMAP_WRITE)) ? 0 : UXN) |
                 ((flags & UMAP_SHARED) ? SW_SHARED : 0);
    *pte = d;
    /* Out to where the table walk reads it - on every core: a page made
       for one thread of a program is there for all of them. A missing
       entry is never kept in a TLB, so nothing has to be forgotten. */
    __asm__ volatile("dsb ishst; isb" ::: "memory");
    return 0;
}

/* Every core forgets every program's pages: a fork turned thousands of
   one program's pages read-only, and its other threads may hold them
   writable in any core's TLB */
static void tlb_forget_all(void)
{
    __asm__ volatile("dsb ishst; tlbi vmalle1is; dsb ish; isb" ::: "memory");
}

static void tlb_forget(uint64_t va)
{
    __asm__ volatile("dsb ishst; tlbi vaae1is, %0; dsb ish; isb"
                     :: "r"((va >> 12) & 0xFFFFFFFFFFFUL) : "memory");
}

uint64_t uspace_unmap(uint64_t *t, uint64_t va)
{
    uint64_t *pte = pte_of(t, va, 0);
    if (!pte || !(*pte & 1))
        return 0;
    uint64_t pa = *pte & ADDR_MASK;
    *pte = 0;
    /* Every core forgets it - the program's other threads may be on any
       of them - before the frame can be anybody else's. No address-space
       numbers yet, so by address alone, for every program: another one's
       entry for the same address is only fetched again. */
    tlb_forget(va);
    return pa;
}

uint64_t uspace_lookup(uint64_t *t, uint64_t va, int *flags)
{
    uint64_t *pte = pte_of(t, va, 0);
    if (!pte || !(*pte & 1))
        return 0;
    if (flags)
        *flags = ((*pte & AP_MASK) == AP_EL0_RW ? UMAP_WRITE : 0) |
                 (*pte & UXN ? 0 : UMAP_EXEC) |
                 (*pte & SW_SHARED ? UMAP_SHARED : 0) |
                 (*pte & SW_COW ? UMAP_COW : 0);
    return (*pte & ADDR_MASK) | (va & 0xFFF);
}

int uspace_fork(uint64_t *from, uint64_t *to)
{
    int rc = 0;
    for (unsigned i1 = USER_L1_FIRST; i1 < ENTRIES && !rc; i1++) {
        if (!(from[i1] & 1))
            continue;
        uint64_t *l2 = (uint64_t *)(uintptr_t)(from[i1] & ADDR_MASK);
        for (unsigned i2 = 0; i2 < ENTRIES && !rc; i2++) {
            if (!(l2[i2] & 1))
                continue;
            uint64_t *l3 = (uint64_t *)(uintptr_t)(l2[i2] & ADDR_MASK);
            for (unsigned i3 = 0; i3 < ENTRIES; i3++) {
                uint64_t e = l3[i3];
                if (!(e & 1))
                    continue;
                uint64_t va = ((uint64_t)i1 << 30) | ((uint64_t)i2 << 21) |
                              ((uint64_t)i3 << 12);
                uint64_t *pte = pte_of(to, va, 1);
                if (!pte) {
                    rc = -1;
                    break;
                }
                /* Writable and not shared: from now on neither may
                   write it until it has a copy of its own */
                if (!(e & SW_SHARED) &&
                    ((e & AP_MASK) == AP_EL0_RW || (e & SW_COW))) {
                    e = (e & ~AP_MASK) | AP_EL0_RO | SW_COW;
                    l3[i3] = e;
                }
                pmm_frame_ref((uint32_t)(e & ADDR_MASK));
                *pte = e;
            }
        }
    }
    tlb_forget_all();
    return rc;
}

int uspace_cow(uint64_t *t, uint64_t va)
{
    uint64_t *pte = pte_of(t, va, 0);
    if (!pte || !(*pte & 1))
        return 0;
    /* Writable already: another thread of the program wrote to the same
       shared page on another core and split it while this one waited
       for the lock (proc_cow). The write is to be repeated, not judged -
       taken for a fault, it ended the program, whose threads had only
       written to one page at once (t_forkrace, count). */
    if (!(*pte & SW_COW))
        return (*pte & AP_MASK) == AP_EL0_RW;
    uint64_t e = *pte;
    uint32_t old = (uint32_t)(e & ADDR_MASK);
    if (pmm_frame_refs(old) == 1) {
        /* The other side has let go of it already: it is ours */
        *pte = (e & ~(AP_MASK | SW_COW)) | AP_EL0_RW;
    } else {
        uint32_t fresh = pmm_alloc_frame();
        if (!fresh)
            return -1;
        uint64_t *src = (uint64_t *)(uintptr_t)old;
        uint64_t *dst = (uint64_t *)(uintptr_t)fresh;
        for (int i = 0; i < 512; i++)
            dst[i] = src[i];
        *pte = (e & ~(AP_MASK | SW_COW | ADDR_MASK)) | fresh | AP_EL0_RW;
        /* The old frame goes only once no core holds it in its TLB: the
           other side of the fork, found alone with it, takes it back
           writable, while this program's other threads would still be
           reading it - the child's memory (t_forkrace, peek) */
        tlb_forget(va);
        pmm_free_frame(old);
        return 1;
    }
    tlb_forget(va);
    return 1;
}

/* Every page of the program, every table, then the table itself. Only
   once no core has it loaded: its thread is gone (proc.c). */
void uspace_free(uint64_t *t)
{
    for (unsigned i1 = USER_L1_FIRST; i1 < ENTRIES; i1++) {
        if (!(t[i1] & 1))
            continue;
        uint64_t *l2 = (uint64_t *)(uintptr_t)(t[i1] & ADDR_MASK);
        for (unsigned i2 = 0; i2 < ENTRIES; i2++) {
            if (!(l2[i2] & 1))
                continue;
            uint64_t *l3 = (uint64_t *)(uintptr_t)(l2[i2] & ADDR_MASK);
            for (unsigned i3 = 0; i3 < ENTRIES; i3++)
                if (l3[i3] & 1)
                    pmm_free_frame((uint32_t)(l3[i3] & ADDR_MASK));
            pmm_free_frame((uint32_t)(uintptr_t)l3);
        }
        pmm_free_frame((uint32_t)(uintptr_t)l2);
    }
    pmm_free_frame((uint32_t)(uintptr_t)t);
}

/* Code written through the data side is not yet what the instruction
   side fetches: the lines go out to where both meet, and the
   instruction cache forgets what it had */
void cache_sync_code(uint64_t start, uint64_t len)
{
    uint64_t ctr = read_sysreg(ctr_el0);
    uint64_t dline = 4UL << ((ctr >> 16) & 0xF);
    uint64_t iline = 4UL << (ctr & 0xF);
    uint64_t end = start + len;
    for (uint64_t a = start & ~(dline - 1); a < end; a += dline)
        __asm__ volatile("dc cvau, %0" :: "r"(a) : "memory");
    __asm__ volatile("dsb ish" ::: "memory");
    for (uint64_t a = start & ~(iline - 1); a < end; a += iline)
        __asm__ volatile("ic ivau, %0" :: "r"(a) : "memory");
    __asm__ volatile("dsb ish; isb" ::: "memory");
}
