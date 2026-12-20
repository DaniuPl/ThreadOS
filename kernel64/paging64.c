/* Four-level paging
 *
 * A virtual address is four nine-bit indices plus an offset within a
 * page. Every level is one 4 KiB frame with 512 entries of 64 bits.
 *
 * We describe memory with 2 MiB pages - one entry instead of 512, so a
 * whole hundred-megabyte area fits in a few tables rather than in
 * hundreds. Finer mappings are done by paging64_map(), and those are
 * exactly what processes will need.
 *
 * There is a bit that 32-bit paging did not have: no-execute. A data
 * page can now be marked so that the processor refuses to execute
 * anything lying in it - a framebuffer or a heap is no longer a
 * potential home for somebody else's code.
 */

#include <stdint.h>
#include "paging64.h"
#include "isr64.h"
#include "../kernel/include/tlb.h"
#include "../kernel/include/spinlock.h"
#include "../kernel/include/pmm.h"
#include "../kernel/include/fbcon.h"
#include "../kernel/include/string.h"
#include "../kernel/include/printk.h"
#include "../kernel/include/swap.h"
#include "../kernel/include/shm.h"
#include "../kernel/include/biglock.h"
#include "task64.h"

#define PTE_PRESENT 0x001
#define PTE_WRITE   0x002
#define PTE_HUGE    0x080
#define PTE_PWT     0x008  /* with PCD and PAT: which PAT entry */
#define PTE_ACCESSED 0x020  /* set by the processor when a page is used */
#define PTE_DIRTY    0x040  /* set by the processor on a write to a page */
#define ADDR_MASK   0x000FFFFFFFFFF000ULL

#define HUGE_SIZE   (2u * 1024 * 1024)

static uint64_t *pml4;             /* the kernel's space - the template for the rest */
static uint64_t identity_top;
static uint64_t phys_map_top;      /* where the direct map (phys_ptr) ends */
static int nx_on;
static uint32_t cow_splits;        /* how many pages copying has split */

/* The address space the processor is working on right now.
 *
 * We do not keep it in a variable: the only truth is the CR3 register,
 * and its contents are a physical address - which, under the identity
 * mapping, is also the table's virtual address. */
static uint64_t *root_now(void)
{
    uint64_t cr3;
    __asm__ volatile("movq %%cr3, %0" : "=r"(cr3));
    return (uint64_t *)(uintptr_t)(cr3 & ADDR_MASK);
}

static uint64_t *table_at(uint64_t entry)
{
    return (uint64_t *)(uintptr_t)(entry & ADDR_MASK);
}

/* A program's memory lies in two places: the gigabyte at 1 GiB - its
 * image, heap, library and stack (PAGING64_USER_PDPT of the first 512
 * GiB) - and the mapping area at 512 GiB (PAGING64_MMAP_PML4), a
 * gigabyte per page directory. The walks over a program's pages go
 * through both a directory at a time: directory 0 is the first
 * gigabyte, 1 onwards the mapping area's. NULL for one never used;
 * 'base' says where its addresses begin. */
#define USER_PDS (1 + PAGING64_MMAP_GIGS)


static uint64_t *user_pd(uint64_t *top, int k, uint64_t *base)
{
    int hi = k > 0;
    uint64_t e = top[hi ? PAGING64_MMAP_PML4 : 0];
    if (!(e & PTE_PRESENT))
        return (uint64_t *)0;
    int gig = hi ? k - 1 : PAGING64_USER_PDPT;
    e = table_at(e)[gig];
    if (!(e & PTE_PRESENT) || (e & PTE_HUGE))
        return (uint64_t *)0;
    *base = ((uint64_t)(hi ? PAGING64_MMAP_PML4 : 0) << 39) |
            ((uint64_t)gig << 30);
    return table_at(e);
}

/* --- A page that went out to disk ------------------------------------
 *
 * Its entry has no present bit, and in place of a frame's address the
 * PG_SWAPPED marker and the slot in the swap file - with the number of
 * the slot's use above it (kernel/include/swap.h): a slot goes from
 * page to page, and an entry read before its page came back and went
 * out again into the same slot must not pass for the one naming it
 * now. The processor does not look at such an entry - to it that is
 * simply a page that is not there.
 *
 * The access rights travel with it. They must not be guessed on the
 * way back: a page of program code is read-only and executable, a data
 * page the other way round. Giving everybody one and the same set of
 * rights ends with a program taking an exception at its first
 * instruction after pulling its own code back from disk - because the
 * code came back with a no-execute mark. */
#define SLOT_SHIFT 12
#define GEN_SHIFT  (SLOT_SHIFT + SWAP_SLOT_BITS)

static uint64_t swap_pte(int slot, uint32_t gen, uint64_t right)
{
    return ((uint64_t)slot << SLOT_SHIFT) |
           ((uint64_t)(gen & SWAP_GEN_MASK) << GEN_SHIFT) | PG_SWAPPED |
           (right & (PG_WRITE | PG_USER | PG_NX));
}

static int swapped_slot(uint64_t e)
{
    return (int)((e >> SLOT_SHIFT) & ((1u << SWAP_SLOT_BITS) - 1));
}

static uint32_t swapped_gen(uint64_t e)
{
    return (uint32_t)(e >> GEN_SHIFT) & SWAP_GEN_MASK;
}

static int is_swapped(uint64_t e)
{
    return !(e & PTE_PRESENT) && (e & PG_SWAPPED);
}

/* Returns the lower-level table, creating it when it does not exist yet.
 *
 * 'extra' are the permissions that have to be open along the way. The
 * processor computes access as the intersection of the entries from
 * ALL levels, so a closed intermediate entry invalidates the most
 * generous entry at the end of the path - a page marked as accessible
 * to the user was invisible to it anyway, because a table along the
 * way did not have that bit.
 *
 * We open them generously, and that is safe: access is decided by the
 * most restrictive entry anyway, and that is always the last one. */
static uint64_t *ensure(uint64_t *table, int idx, uint64_t extra)
{
    if (!(table[idx] & PTE_PRESENT)) {
        uint32_t frame = pmm_alloc_frame();
        if (!frame)
            return (uint64_t *)0;
        memset((void *)(uintptr_t)frame, 0, PAGE_SIZE);
        table[idx] = (uint64_t)frame | PTE_PRESENT | PTE_WRITE | extra;
    } else {
        table[idx] |= extra;        /* adding permissions to an existing path */
    }
    return table_at(table[idx]);
}

/* Frames for the tables a mapping may need, taken before the tables'
 * lock (below) and used under it. Taking a frame may evict a program's
 * page to the disk, and that sleeps: done under the lock, every core
 * that wanted the tables meanwhile waited with interrupts off, the one
 * the disk's interrupt comes to among them. So ensure() is for the
 * start, before there is any lock or anything to evict, and what runs
 * later takes its tables from here. */
struct spares {
    uint32_t frame[3];
    int count;
};

/* How many tables the path to 'virt' still lacks: three at most, none
 * when its 2 MiB has a table (or is one page). Read without the lock,
 * and that is enough: a live space's tables are only ever added - they
 * go only with the whole space - so by the time the lock is taken no
 * more than this can be missing. */
static int tables_missing(const uint64_t *top, uint64_t virt)
{
    uint64_t e = __atomic_load_n(&top[(virt >> 39) & 0x1FF], __ATOMIC_ACQUIRE);
    if (!(e & PTE_PRESENT))
        return 3;
    e = __atomic_load_n(&table_at(e)[(virt >> 30) & 0x1FF], __ATOMIC_ACQUIRE);
    if (!(e & PTE_PRESENT))
        return 2;
    e = __atomic_load_n(&table_at(e)[(virt >> 21) & 0x1FF], __ATOMIC_ACQUIRE);
    return !(e & PTE_PRESENT);
}

static int spares_fill(struct spares *s, int need)
{
    while (s->count < need) {
        uint32_t frame = pmm_alloc_frame();
        if (!frame)
            return -1;
        memset((void *)(uintptr_t)frame, 0, PAGE_SIZE);
        s->frame[s->count++] = frame;
    }
    return 0;
}

/* The ones another core's tables made unnecessary meanwhile */
static void spares_free(struct spares *s)
{
    while (s->count > 0)
        pmm_free_frame(s->frame[--s->count]);
}

/* ensure(), the table it makes coming from 'spares' */
static uint64_t *ensure_from(uint64_t *table, int idx, uint64_t extra,
                             struct spares *s)
{
    if (!(table[idx] & PTE_PRESENT)) {
        if (!s->count)
            return (uint64_t *)0;
        table[idx] = (uint64_t)s->frame[--s->count] | PTE_PRESENT |
                     PTE_WRITE | extra;
    } else {
        table[idx] |= extra;
    }
    return table_at(table[idx]);
}

/* --- The lock on the page tables -------------------------------------
 *
 * A page fault no longer takes the big kernel lock for the causes that
 * only need a frame and one entry, so the tables need a lock of their own.
 * One for the whole kernel; the section under it is a walk of four
 * levels and a single write.
 *
 * Waiting under it we keep answering shootdowns - a fault arrives with
 * interrupts off, and a core that goes deaf while it waits is a core
 * somebody else waits for forever. */
static struct spinlock tables = SPINLOCK_FREE;

static void tables_lock(void)
{
    while (!spin_trylock(&tables)) {
        tlb_service();
        __asm__ volatile("pause" ::: "memory");
    }
}

static void tables_unlock(void)
{
    spin_unlock(&tables);
}

/* A changed entry of the CURRENT space.
 *
 * Every caller below works on the space the core is standing in - the
 * table walk starts from CR3 - so the one to be told is whoever else is
 * standing in it. On a machine where nobody else is, this costs exactly
 * one invlpg, the same as before. */
static void invalidate(uint64_t addr)
{
    tlb_invalidate((uintptr_t)paging64_current_space(), (uintptr_t)addr);
}

/* --- The rights a program gave its memory (mprotect) -----------------
 *
 * A page that is there carries its rights in its entry. One that is not
 * there yet - most of a reservation, which is nothing but addresses
 * until touched (T_MMAP) - has no entry to carry them, and the fault
 * that brings it gives it the area's own: writable, and executable only
 * in the window for code. A program that asked for something else for
 * a range is remembered here, as runs of pages, so that the page a fault
 * brings gets what was asked for - or, for PROT_NONE, nothing at all.
 *
 * HotSpot lives on that. It reserves its heap and its class space
 * PROT_NONE and commits them a piece at a time, and it counts on the
 * fault a touch gives where nothing was committed: in its threads'
 * guard zones that is a StackOverflowError, in the page before its
 * heap a NullPointerException, on its polling page a safepoint. musl
 * keeps a guard page below every thread's stack the same way.
 *
 * Only what differs from the area's own rights is kept, so a program
 * that never asks has no list. A space's runs are sorted, apart, and
 * never touch with the same rights. They are read under the tables'
 * lock - a fault, on any core - and changed under it; a list's memory
 * is taken and given back outside it, under the big lock that every
 * changer holds (a system call, a fork, an exec, an exit), so no two
 * changes race for one list.
 */
#include "../kernel/include/heap.h"

struct prot_run {
    uint64_t start, end;         /* whole pages, [start, end) */
    uint32_t prot;               /* PROT64_READ | _WRITE | _EXEC */
};

struct prot_list {
    uint64_t space;              /* 0 = a free slot */
    struct prot_run *run;
    int n, cap;
};

#define PROT_SPACES   128
#define PROT_RUNS_MAX 16384
static struct prot_list prots[PROT_SPACES];
static int prots_used;           /* slots taken: none, and faults look up nothing */

static struct prot_list *prot_list_of(uint64_t space)
{
    for (int i = 0; i < PROT_SPACES; i++)
        if (prots[i].space == space)
            return &prots[i];
    return (struct prot_list *)0;
}

/* The rights recorded for the page at 'va', or -1 for the area's own.
   Under the tables' lock. */
static int prot_at(uint64_t space, uint64_t va)
{
    if (!__atomic_load_n(&prots_used, __ATOMIC_ACQUIRE))
        return -1;
    struct prot_list *l = prot_list_of(space);
    if (!l)
        return -1;
    int lo = 0, hi = l->n;
    while (lo < hi) {
        int mid = (lo + hi) / 2;
        if (va < l->run[mid].start)
            hi = mid;
        else if (va >= l->run[mid].end)
            lo = mid + 1;
        else
            return (int)l->run[mid].prot;
    }
    return -1;
}

/* Does anything recorded lie in [start, end)? Under the tables' lock. */
static int prot_overlaps(struct prot_list *l, uint64_t start, uint64_t end)
{
    for (int i = 0; l && i < l->n; i++)
        if (l->run[i].start < end && l->run[i].end > start)
            return 1;
    return 0;
}

/* [start, end) gets 'prot'; 'dflt' is the area's own, which is not
   kept. The list has room for two runs more (prot_room). */
static void prot_record(struct prot_list *l, uint64_t start, uint64_t end,
                        uint32_t prot, uint32_t dflt)
{
    struct prot_run mid[3];
    int m = 0, i = 0, j;
    while (i < l->n && l->run[i].end <= start)
        i++;
    for (j = i; j < l->n && l->run[j].start < end; j++)
        ;
    /* runs i..j-1 overlap: what sticks out of the range on either side
       keeps its rights */
    if (i < j && l->run[i].start < start)
        mid[m++] = (struct prot_run){ l->run[i].start, start, l->run[i].prot };
    if (prot != dflt)
        mid[m++] = (struct prot_run){ start, end, prot };
    if (i < j && l->run[j - 1].end > end)
        mid[m++] = (struct prot_run){ end, l->run[j - 1].end, l->run[j - 1].prot };
    /* the runs after them move to make room or to close the gap (the
       kernel has no memmove: the copy goes the safe way round) */
    int shift = m - (j - i);
    if (shift > 0)
        for (int k = l->n - 1; k >= j; k--)
            l->run[k + shift] = l->run[k];
    else if (shift < 0)
        for (int k = j; k < l->n; k++)
            l->run[k + shift] = l->run[k];
    for (int k = 0; k < m; k++)
        l->run[i + k] = mid[k];
    l->n += shift;

    /* neighbours with the same rights become one */
    int w = 0;
    for (int r = 0; r < l->n; r++) {
        if (w > 0 && l->run[w - 1].end == l->run[r].start &&
            l->run[w - 1].prot == l->run[r].prot)
            l->run[w - 1].end = l->run[r].end;
        else
            l->run[w++] = l->run[r];
    }
    l->n = w;
}

/* A list for 'space' with room for two runs more: 0, or -1 when there
   is no memory or no slot. Under the big lock, without the tables'. */
static int prot_room(uint64_t space)
{
    struct prot_list *l = prot_list_of(space);
    if (l && l->n + 2 <= l->cap)
        return 0;
    int cap = l ? l->cap * 2 : 16;
    if (cap > PROT_RUNS_MAX)
        return -1;
    struct prot_run *run = kmalloc((size_t)cap * sizeof *run);
    if (!run)
        return -1;
    if (!l)
        l = prot_list_of(0);
    if (!l) {
        kfree(run);
        return -1;
    }
    struct prot_run *old = l->run;
    tables_lock();
    if (old)
        memcpy(run, old, (size_t)l->n * sizeof *run);
    if (!l->space) {
        l->space = space;
        l->n = 0;
        __atomic_add_fetch(&prots_used, 1, __ATOMIC_RELEASE);
    }
    l->run = run;
    l->cap = cap;
    tables_unlock();
    if (old)
        kfree(old);
    return 0;
}

/* A space going away takes its list along */
static void prot_drop(uint64_t space)
{
    if (!__atomic_load_n(&prots_used, __ATOMIC_ACQUIRE))
        return;
    struct prot_list *l = prot_list_of(space);
    if (!l)
        return;
    tables_lock();
    struct prot_run *run = l->run;
    l->space = 0;
    l->run = (struct prot_run *)0;
    l->n = l->cap = 0;
    __atomic_sub_fetch(&prots_used, 1, __ATOMIC_RELEASE);
    tables_unlock();
    kfree(run);
}

/* The rights 'prot' make of an entry; 'e' is present or on the disk.
   Without write the copy-on-write mark goes too: a page that may not be
   written must not be split for a write either. With it, a frame still
   shared with another space (a fork's) gets the mark back rather than
   the write - unless sharing is the point, a file's or shared memory's
   page, where the write is everybody's. */
static uint64_t prot_entry(uint64_t e, uint32_t prot)
{
    uint64_t w = e & ~(uint64_t)(PG_USER | PG_WRITE | PG_NX | PG_COW);
    if (!(prot & PROT64_EXEC))
        w |= PG_NX;
    if (!prot)
        return w;                       /* the frame stays, ring 3 is shut out */
    w |= PG_USER;
    if (!(prot & PROT64_WRITE))
        return w;
    if (!(e & PTE_PRESENT))
        return w | PG_WRITE;            /* on the disk: the way back decides
                                           what a shared slot becomes */
    uint64_t frame = e & ADDR_MASK;
    if ((e & PG_FILE) || shm_is_shared(frame) || pmm_frame_refs(frame) <= 1)
        return w | PG_WRITE;
    return w | PG_COW;
}

/* Gives [start, start + len) of the current space the rights 'prot'
   (PROT64_*), 'dflt' being the area's own. Pages that are there change
   now; the rest get them when a fault brings them. 0, or -4 when the
   list has no room left. */
int paging64_protect(uint64_t start, uint64_t len, uint32_t prot,
                     uint32_t dflt)
{
    uint64_t space = paging64_current_space();
    uint64_t end = start + len;
    if (prot & (PROT64_WRITE | PROT64_EXEC))
        prot |= PROT64_READ;          /* a page that can be used can be read */

    /* Back to the area's own where nothing else was asked for: every
       entry there has those rights already. That is munmap's call,
       made for every range a program gives back. */
    if (prot == dflt && __atomic_load_n(&prots_used, __ATOMIC_ACQUIRE)) {
        tables_lock();
        int any = prot_overlaps(prot_list_of(space), start, end);
        tables_unlock();
        if (!any)
            return 0;
    } else if (prot == dflt) {
        return 0;
    }
    if (prot_room(space) < 0)
        return -4;

    tables_lock();
    prot_record(prot_list_of(space), start, end, prot, dflt);
    tables_unlock();

    /* The pages there already. A table at a time under the lock, and
       the tables a range never reached are stepped over whole. */
    uint64_t *top = root_now();
    int changed = 0;
    for (uint64_t va = start; va < end; ) {
        uint64_t next = (va | 0x1FFFFFULL) + 1;
        tables_lock();
        uint64_t e = top[(va >> 39) & 0x1FF];
        if (!(e & PTE_PRESENT)) {
            next = (va | ((1ULL << 39) - 1)) + 1;
            goto skip;
        }
        e = table_at(e)[(va >> 30) & 0x1FF];
        if (!(e & PTE_PRESENT) || (e & PTE_HUGE)) {
            next = (va | ((1ULL << 30) - 1)) + 1;
            goto skip;
        }
        e = table_at(e)[(va >> 21) & 0x1FF];
        if (!(e & PTE_PRESENT) || (e & PTE_HUGE))
            goto skip;
        uint64_t *pt = table_at(e);
        for (; va < next && va < end; va += 4096) {
            uint64_t *w = &pt[(va >> 12) & 0x1FF];
            /* the processor sets the accessed and dirty bits in the same
               word without asking for the lock */
            uint64_t old = __atomic_load_n(w, __ATOMIC_ACQUIRE);
            for (;;) {
                if (!(old & PTE_PRESENT) && !is_swapped(old))
                    break;
                uint64_t neu = prot_entry(old, prot);
                if (neu == old ||
                    __atomic_compare_exchange_n(w, &old, neu, 0,
                                                __ATOMIC_SEQ_CST,
                                                __ATOMIC_SEQ_CST)) {
                    changed |= neu != old && (old & PTE_PRESENT);
                    break;
                }
            }
        }
    skip:
        tables_unlock();
        va = next;
    }
    /* Every core running the space forgets what it remembered of the
       old rights before the call returns - a thread still writing to a
       page through a stale entry after mprotect said read-only would
       be a write the program was promised could not happen */
    if (changed)
        tlb_flush_space((uintptr_t)space);
    return 0;
}

/* Is the page at 'va' of the current space one its program shut
   (PROT_NONE)? A fault asks before it takes a frame for it. */
int paging64_refused(uint64_t va)
{
    if (!__atomic_load_n(&prots_used, __ATOMIC_ACQUIRE))
        return 0;
    tables_lock();
    int p = prot_at(paging64_current_space(), va & ~0xFFFULL);
    tables_unlock();
    return p == 0;
}

/* 'only_absent' = 1 means: map only if there is nothing there yet.
 *
 * That is what a page fault needs. Two cores can fault on the SAME page
 * of one address space at the same moment, both find it missing and
 * both bring a frame - and the loser has to learn that it lost, or the
 * winner's page, already written to, is replaced by an empty one. */
static int set_entry(uint64_t *top, uint64_t virt, uint64_t entry,
                     int only_absent)
{
    if (!top)
        return -1;

    /* The user bit has to run the whole path - otherwise ring 3 will
       not see the page even though its own entry allows it */
    uint64_t path = entry & PG_USER;
    int rc = -1;

    struct spares s = { { 0, 0, 0 }, 0 };
    if (spares_fill(&s, tables_missing(top, virt)) < 0) {
        spares_free(&s);
        return -1;
    }

    tables_lock();
    uint64_t *pdpt = ensure_from(top, (int)((virt >> 39) & 0x1FF), path, &s);
    if (!pdpt)
        goto out;
    uint64_t *pd = ensure_from(pdpt, (int)((virt >> 30) & 0x1FF), path, &s);
    if (!pd)
        goto out;

    int i2 = (int)((virt >> 21) & 0x1FF);
    if (pd[i2] & PTE_HUGE)
        goto out;               /* an area already described by a 2 MiB page */
    uint64_t *pt = ensure_from(pd, i2, path, &s);
    if (!pt)
        goto out;

    int i = (int)((virt >> 12) & 0x1FF);
    if (only_absent && pt[i] != 0)
        goto out;               /* somebody was here first */
    if (only_absent) {
        /* A page a fault brings gets the rights its program gave the
           range, if it gave any - and none at all where it shut it */
        int p = prot_at((uint64_t)(uintptr_t)top, virt & ~0xFFFULL);
        if (p == 0) {
            rc = -2;
            goto out;
        }
        if (p > 0)
            entry = prot_entry(entry, (uint32_t)p);
    }

    pt[i] = entry;
    rc = 0;
out:
    tables_unlock();
    spares_free(&s);
    return rc;
}

static int map_in_flags(uint64_t *top, uint64_t virt, uint64_t phys,
                        uint64_t flags, int only_absent)
{
    return set_entry(top, virt, (phys & ADDR_MASK) | PTE_PRESENT | flags,
                     only_absent);
}

static int map_in(uint64_t *top, uint64_t virt, uint64_t phys,
                  uint64_t flags)
{
    return map_in_flags(top, virt, phys, flags, 0);
}

int paging64_map(uint64_t virt, uint64_t phys, uint64_t flags)
{
    int rc = map_in(root_now(), virt, phys, flags);
    if (rc == 0)
        invalidate(virt);               /* only the current space has anything to
                                       invalidate in the translation buffer */
    return rc;
}

int paging64_map_if_absent(uint64_t virt, uint64_t phys, uint64_t flags)
{
    int rc = map_in_flags(root_now(), virt, phys, flags, 1);
    if (rc == 0)
        invalidate(virt);
    return rc == 0;
}

/* Is there nothing at all at this address?
 *
 * Stricter than 'not present': a page evicted to disk is absent too,
 * and filling it with zeros would lose what is on the disk. */
int paging64_entry_empty(uint64_t virt)
{
    uint64_t *top = root_now();
    int empty = 0;

    tables_lock();
    if (top) {
        uint64_t e = top[(virt >> 39) & 0x1FF];
        if (!(e & PTE_PRESENT))
            empty = 1;
        else {
            e = table_at(e)[(virt >> 30) & 0x1FF];
            if (!(e & PTE_PRESENT))
                empty = 1;
            else {
                e = table_at(e)[(virt >> 21) & 0x1FF];
                if (!(e & PTE_PRESENT))
                    empty = 1;
                else if (!(e & PTE_HUGE))
                    empty = table_at(e)[(virt >> 12) & 0x1FF] == 0;
            }
        }
    }
    tables_unlock();
    return empty;
}

/* One entry per two megabytes - that is how we describe memory and the
   framebuffer */
static int map_huge(uint64_t virt, uint64_t phys, uint64_t flags)
{
    uint64_t *pdpt = ensure(pml4, (int)((virt >> 39) & 0x1FF), 0);
    if (!pdpt)
        return -1;
    uint64_t *pd = ensure(pdpt, (int)((virt >> 30) & 0x1FF), 0);
    if (!pd)
        return -1;
    pd[(virt >> 21) & 0x1FF] = (phys & ~(uint64_t)(HUGE_SIZE - 1)) |
                               PTE_PRESENT | PTE_HUGE | flags;
    return 0;
}

uint64_t paging64_lookup(uint64_t virt)
{
    uint64_t *top = root_now();
    if (!top)
        return 0;
    uint64_t e = top[(virt >> 39) & 0x1FF];
    if (!(e & PTE_PRESENT))
        return 0;
    e = table_at(e)[(virt >> 30) & 0x1FF];
    if (!(e & PTE_PRESENT))
        return 0;
    e = table_at(e)[(virt >> 21) & 0x1FF];
    if (!(e & PTE_PRESENT))
        return 0;
    if (e & PTE_HUGE)
        return (e & ADDR_MASK) + (virt & (HUGE_SIZE - 1));
    e = table_at(e)[(virt >> 12) & 0x1FF];
    if (!(e & PTE_PRESENT))
        return 0;
    return (e & ADDR_MASK) + (virt & 0xFFF);
}

/* A pointer to the page table entry of a given address, or NULL. We
   return the entry rather than the frame: the caller wants the bits
   too. */
static uint64_t *page_entry(uint64_t virt)
{
    uint64_t *top = root_now();
    if (!top)
        return (uint64_t *)0;
    uint64_t e = top[(virt >> 39) & 0x1FF];
    if (!(e & PTE_PRESENT))
        return (uint64_t *)0;
    e = table_at(e)[(virt >> 30) & 0x1FF];
    if (!(e & PTE_PRESENT))
        return (uint64_t *)0;
    e = table_at(e)[(virt >> 21) & 0x1FF];
    if (!(e & PTE_PRESENT) || (e & PTE_HUGE))
        return (uint64_t *)0;
    return &table_at(e)[(virt >> 12) & 0x1FF];
}

/* Has a page of a writable mapping been touched since it was last
   written back to disk? The processor answers for us - it sets the
   "dirty" bit itself on every write, so we write back only what
   changed. */
int paging64_file_dirty(uint64_t virt)
{
    uint64_t *w = page_entry(virt);
    if (!w)
        return 0;
    return (*w & PTE_PRESENT) && (*w & PG_FILE) && (*w & PTE_DIRTY);
}

/* Takes the "dirty" bit off a page of a writable mapping, before its
   bytes are copied out: 1 when it was set. Before, not after. The bit
   is already set when the page is dirty, so a write another thread
   made after the copy changed nothing in it, and clearing the bit
   afterwards erased the only record of that write: the page looked
   clean, and the write never reached the file. Taken first and shot
   down from every core's TLB (where a copy of the entry would still
   say dirty and let a write go through without a walk), the bit is
   set again by the first write after this, and a later msync sends it.
   Atomic: another core's processor sets bits in the same word. */
int paging64_file_take_dirty(uint64_t virt)
{
    uint64_t *w = page_entry(virt);
    if (!w || !(*w & PTE_PRESENT) || !(*w & PG_FILE))
        return 0;
    uint64_t was = __atomic_fetch_and(w, ~(uint64_t)PTE_DIRTY,
                                      __ATOMIC_SEQ_CST);
    if (!(was & PTE_DIRTY))
        return 0;
    invalidate(virt);
    return 1;
}

/* Clears the "dirty" bit of a page that is not to go back to its file */
void paging64_file_clean(uint64_t virt)
{
    uint64_t *w = page_entry(virt);
    if (!w)
        return;
    __atomic_fetch_and(w, ~(uint64_t)PTE_DIRTY, __ATOMIC_SEQ_CST);
    invalidate(virt);
}

/* Removes a page's mapping and returns the frame that lay under it
   (0 = there was nothing). We do not free the intermediate tables:
   they cost one frame per two megabytes and will soon come in handy.

   A page lying in the swap file goes too, its slot with it. Passed
   over as "nothing", it stayed where it was: a heap shrunk over it
   and grown again gave the program what had been written there
   instead of zeros, and the slot stayed taken until the program
   ended (t_swap64, the shrunk heap).

   Under the tables' lock, as every change of an entry made in two
   steps: the copy-on-write split runs without the big lock, and
   between this reading an entry and clearing it, a split on another
   core could find the frame's last owner gone - and take a frame
   already back in the pool for its own, writable. */
uint64_t paging64_unmap(uint64_t virt)
{
    uint64_t phys = 0;
    int slot = -1;
    uint32_t gen = 0;

    tables_lock();
    uint64_t *pte = page_entry(virt);
    if (pte) {
        uint64_t e = *pte;
        if (e & PTE_PRESENT) {
            phys = e & ADDR_MASK;
            *pte = 0;
        } else if (is_swapped(e)) {
            slot = swapped_slot(e);
            gen = swapped_gen(e);
            *pte = 0;
        }
    }
    tables_unlock();
    if (phys)
        invalidate(virt);
    else if (slot >= 0)
        swap_free_slot(slot, gen);
    return phys;
}

/* Pages of the current space given back - madvise(MADV_DONTNEED) and
   munmap, from libc/overlay. One that is there goes back to the pool,
   one on the swap disk gives up its slot, and either way the next touch
   brings a page of zeros: what a program on Linux is promised, and what
   WebKit counts on when it decommits memory and later uses it again
   expecting it clean. A page shared with another space (shm, a forked
   copy not yet written to, a mapped file) stays as it is: it is not
   this space's alone to drop: the count of those is what comes back,
   and the caller clears them some other way. */
int paging64_discard(uint64_t virt, uint64_t len)
{
    int kept = 0;
    uint64_t end = virt + len;
    if (end < virt)
        return 0;
    for (uint64_t va = virt & ~0xFFFULL; va < end; va += 4096) {
        uint64_t frame = 0;
        int slot = -1;
        uint32_t gen = 0;
        tables_lock();
        uint64_t *pte = page_entry(va);
        if (pte) {
            uint64_t e = *pte;
            /* (a page its program shut, PROT_NONE, is its own all the
               same: ring 3 is kept out of it, not the kernel) */
            if ((e & PTE_PRESENT) &&
                ((e & PG_USER) || prot_at(paging64_current_space(), va) == 0) &&
                !(e & (PG_COW | PG_FILE))) {
                uint64_t f = e & ADDR_MASK;
                if (!shm_is_shared(f) && pmm_frame_refs(f) == 1) {
                    *pte = 0;
                    frame = f;
                } else {
                    kept++;
                }
            } else if ((e & PTE_PRESENT) && !(e & PG_FILE)) {
                /* (a page of shared memory or of a file keeps its
                   contents: dropping a mapping of it is not clearing
                   it, on Linux either) */
                kept++;
            } else if (is_swapped(e)) {
                slot = swapped_slot(e);
                gen = swapped_gen(e);
                *pte = 0;
            }
        }
        tables_unlock();
        if (frame) {
            /* every core forgets it before the frame goes to anyone */
            invalidate(va);
            pmm_free_frame(frame);
        } else if (slot >= 0) {
            swap_free_slot(slot, gen);
        }
    }
    return kept;
}

/* The entry that gives ring 3 this page, or 0 when ring 3 cannot reach
   it. Access rights are the intersection over all four levels, so the
   USER bit has to be on each of them - exactly as the processor checks
   it. The ban on running code works the other way round, one level is
   enough for it, so the entry handed back carries PG_NX when any of the
   four does. */
static uint64_t user_entry(uint64_t *top, uint64_t va)
{
    uint64_t e = top[(va >> 39) & 0x1FF];
    if (!(e & PTE_PRESENT) || !(e & PG_USER))
        return 0;
    uint64_t nx = e & PG_NX;
    e = table_at(e)[(va >> 30) & 0x1FF];
    if (!(e & PTE_PRESENT) || !(e & PG_USER))
        return 0;
    nx |= e & PG_NX;
    e = table_at(e)[(va >> 21) & 0x1FF];
    if (!(e & PTE_PRESENT) || !(e & PG_USER))
        return 0;
    if (e & PTE_HUGE)
        return e | nx;
    nx |= e & PG_NX;
    e = table_at(e)[(va >> 12) & 0x1FF];
    if (!(e & PTE_PRESENT) || !(e & PG_USER))
        return 0;
    return e | nx;
}

/* Is the whole range the program's own?
 *
 * The kernel has no right to believe a pointer supplied by a program:
 * a process could slip in the address of its own page tables or of
 * kernel memory and have them printed out for it.
 *
 * A page that is not there yet may still be the program's. Its heap,
 * its stack and its mapping area cost nothing until they are touched,
 * and a buffer handed to read() is very often memory nobody has touched
 * yet - a fresh megabyte from malloc gets its pages one at a time. So
 * such a page is brought in now, exactly as the program's own first
 * touch would bring it; what the fault handler would refuse stays
 * refused, and the USER bit is checked afterwards all the same. The
 * kernel's own space has no program in it, and nothing is brought in
 * there.
 *
 * 'write' is for a buffer the kernel is about to write into. Write
 * protection holds for the kernel too, so a read-only page (the
 * program's code, its constants) would stop the whole system with a
 * fault in the middle of a system call. A page shared after a fork is
 * split here, before the write: a split that finds no free frame is
 * then the call's failure, not a fault the kernel cannot get out of. */
static int user_access(uint64_t virt, uint64_t len, int write)
{
    uint64_t *top = root_now();
    if (!top || len == 0)
        return len == 0;
    if (virt + len < virt)                   /* the counter wrapped around */
        return 0;
    int program = (uint64_t)(uintptr_t)top != (uint64_t)(uintptr_t)pml4;

    for (uint64_t va = virt & ~0xFFFULL; va < virt + len; va += 4096) {
        /* Looked at again after a split: the split's frame may have
           been made by evicting this very page, shared and all, and a
           page answered for must be there for the write that follows */
        for (int tries = 0;; tries++) {
            uint64_t e = user_entry(top, va);
            if (!e && program && isr64_page_in(va))
                e = user_entry(top, va);
            if (!e)
                return 0;
            if (!write || (e & PG_WRITE))
                break;
            if (!(e & PG_COW) || tries == 4 || !paging64_handle_cow(va, 1))
                return 0;
        }
    }
    return 1;
}

int paging64_user_range(uint64_t virt, uint64_t len)
{
    return user_access(virt, len, 0);
}

int paging64_user_writable(uint64_t virt, uint64_t len)
{
    return user_access(virt, len, 1);
}

/* The page is looked up like any other pointer first: code can be in
   the swap file like the rest of a program, and has to come back. That
   also gives an untouched heap or stack address its page - and that
   page, like every page of data, may not be run, which is the answer. */
int paging64_user_code(uint64_t virt)
{
    if (!user_access(virt, 1, 0))
        return 0;
    uint64_t e = user_entry(root_now(), virt);
    return e && !(e & PG_NX);
}

/* --- Process address spaces --------------------------------------
 *
 * Every process gets its own table root, but kernel memory has to be
 * visible from each of them - otherwise the first interrupt after a
 * CR3 switch would execute in a void.
 *
 * The division falls out of the address layout itself. The top level
 * splits the space into chunks of 512 GiB, the second into gigabytes.
 * All physical memory, the kernel and the framebuffer fit into chunks
 * other than that second gigabyte where the programs live. So it is
 * enough to give a process its own second-level table and clear that
 * one entry in it: the rest stays SHARED, because it points at the
 * same frames as the kernel's. A mapping added by the kernel after
 * startup is visible at once in all the spaces at the same time.
 */

uint64_t paging64_kernel_space(void)
{
    return (uint64_t)(uintptr_t)pml4;
}

uint64_t paging64_new_space(void)
{
    if (!pml4)
        return 0;

    uint32_t root = pmm_alloc_frame();
    if (!root)
        return 0;
    uint32_t mid = pmm_alloc_frame();
    if (!mid) {
        pmm_free_frame(root);
        return 0;
    }

    uint64_t *top = (uint64_t *)(uintptr_t)root;
    uint64_t *pdpt = (uint64_t *)(uintptr_t)mid;

    memcpy(top, pml4, PAGE_SIZE);                 /* everything from the kernel */
    memcpy(pdpt, table_at(pml4[0]), PAGE_SIZE);   /* the first 512 GiB */
    pdpt[PAGING64_USER_PDPT] = 0;                 /* the program's gigabyte - empty */

    /* The mapping area's entry is the program's own as well. The
       kernel may have a table there: a device's registers above 512
       GiB, reached at their own address - OVMF puts qemu-xhci's at 768
       GiB. Copied with the rest, that table was every program's: their
       mappings all went into it, two programs asking for memory were
       handed each other's pages, and the first to end gave the table's
       frame back to the pool while the kernel still read the
       controller through it (t_highbar). The program gets a table of
       its own instead - the kernel's gigabytes past the area in it, as
       the first entry's are, and nothing of the area's. A gigabyte the
       kernel opens there later reaches the spaces made after it, as in
       the first entry. */
    top[PAGING64_MMAP_PML4] = 0;
    if (pml4[PAGING64_MMAP_PML4] & PTE_PRESENT) {
        uint32_t hi = pmm_alloc_frame();
        if (!hi) {
            pmm_free_frame(mid);
            pmm_free_frame(root);
            return 0;
        }
        uint64_t *own = (uint64_t *)(uintptr_t)hi;
        tables_lock();
        memcpy(own, table_at(pml4[PAGING64_MMAP_PML4]), PAGE_SIZE);
        tables_unlock();
        memset(own, 0, PAGING64_MMAP_GIGS * sizeof(uint64_t));
        top[PAGING64_MMAP_PML4] = (uint64_t)hi | PTE_PRESENT | PTE_WRITE |
                                  PG_USER;
    }

    /* The user bit on this path opens it only from above: access is
       decided by the most restrictive entry anyway, and that lies at
       the end - in the page table */
    top[0] = (uint64_t)mid | PTE_PRESENT | PTE_WRITE | PG_USER;
    return (uint64_t)root;
}

/* Duplicates a process's address space - without copying memory.
 *
 * The parent and the child get the same frames. A page that was
 * writable loses its write permission in BOTH and gets the COW marker:
 * on the first attempt to write, the processor reports a page fault,
 * and only then does the kernel make a copy - and only of that one
 * page.
 *
 * Read-only pages (code, constants) do not even need that: since
 * nobody will change them, they can stay shared forever. The owner
 * counter in the PMM sees to that - a frame goes back to the pool only
 * when the last one releases it.
 *
 * The gain is directly proportional to the program's size: fork stops
 * costing as much as the process occupies in memory and starts costing
 * as much as it has page tables.
 *
 * A page lying in the swap file has no frame to share, and passing it
 * over left the child a hole where the parent had memory: its first
 * touch brought a page of zeros. The child's entry names the same slot
 * instead - the slot counts its entries - and whichever of the two
 * touches the page first reads it back into a frame of its own, the
 * other still finding it on the disk.
 *
 * Returns the root of the new space or 0. */
static int clone_swapped(uint64_t *dtop, uint64_t va, uint64_t e)
{
    if (swap_share_slot(swapped_slot(e), swapped_gen(e)) < 0)
        return 1;          /* it came back in meanwhile: read it again */
    if (set_entry(dtop, va, e, 0) < 0) {
        swap_free_slot(swapped_slot(e), swapped_gen(e));
        return -1;
    }
    return 0;
}

/* A fork's child has its parent's rights where its parent had them */
static int prot_copy(uint64_t src, uint64_t dst)
{
    if (!__atomic_load_n(&prots_used, __ATOMIC_ACQUIRE))
        return 0;
    struct prot_list *from = prot_list_of(src);
    if (!from || !from->n)
        return 0;
    struct prot_run *run = kmalloc((size_t)from->cap * sizeof *run);
    struct prot_list *to = prot_list_of(0);
    if (!run || !to) {
        if (run)
            kfree(run);
        return -1;
    }
    tables_lock();
    memcpy(run, from->run, (size_t)from->n * sizeof *run);
    to->run = run;
    to->n = from->n;
    to->cap = from->cap;
    to->space = dst;
    __atomic_add_fetch(&prots_used, 1, __ATOMIC_RELEASE);
    tables_unlock();
    return 0;
}

uint64_t paging64_clone_space(uint64_t src)
{
    uint64_t dst = paging64_new_space();
    if (!dst)
        return 0;
    if (prot_copy(src, dst) < 0) {
        paging64_free_space(dst);
        return 0;
    }

    uint64_t *stop = (uint64_t *)(uintptr_t)src;
    uint64_t *dtop = (uint64_t *)(uintptr_t)dst;

    for (int k = 0; k < USER_PDS; k++) {
    uint64_t base;
    uint64_t *pd = user_pd(stop, k, &base);
    if (!pd)
        continue;                       /* nothing in that gigabyte */
    for (int i = 0; i < 512; i++) {
        if (!(pd[i] & PTE_PRESENT) || (pd[i] & PTE_HUGE))
            continue;
        uint64_t *pt = table_at(pd[i]);
        for (int j = 0; j < 512; j++) {
            uint64_t va = base | ((uint64_t)i << 21) | ((uint64_t)j << 12);
            /* Sharing a slot waits for its page to reach the disk, and
               the page may come back in while it does */
            uint64_t e = 0;
            int again = 1;
            for (int tries = 0; again > 0 && tries < 8; tries++) {
                e = __atomic_load_n(&pt[j], __ATOMIC_ACQUIRE);
                again = is_swapped(e) ? clone_swapped(dtop, va, e) : 0;
            }
            if (again) {
                paging64_free_space(dst);
                return 0;
            }
            if (!(e & PTE_PRESENT))
                continue;            /* nothing, or the child's on the disk too */

            uint64_t frame = e & ADDR_MASK;
            uint64_t flags = e & (PG_WRITE | PG_USER | PG_NX | PG_COW | PG_FILE);

            /* A writable page goes to both as read-only with the
               marker - otherwise the parent would write over the
               child's memory without knowing it. The exception is a
               writable file mapping: there the parent and the child
               ARE to write over the same thing, because they write to
               one file. */
            if ((flags & PG_WRITE) && !(flags & PG_FILE)) {
                flags = (flags & ~(uint64_t)PG_WRITE) | PG_COW;
                pt[j] = frame | PTE_PRESENT | flags;
                invalidate(va);
            }

            pmm_frame_ref(frame);
            if (map_in(dtop, va, frame, flags) < 0) {
                pmm_free_frame(frame);
                paging64_free_space(dst);
                return 0;
            }
        }
    }
    }
    return dst;
}

/* A write to a page shared after a fork.
 *
 * If the frame has only one owner left, there is nothing to split -
 * handing back write permission is enough. That is a common case: the
 * other side of the fork has already finished or wrote that page
 * itself earlier.
 *
 * Returns 1 when the page was split and the program can retry the
 * write; 0 means this was not a fault of that kind. */
int paging64_handle_cow(uint64_t virt, int present)
{
    uint64_t *top = root_now();
    if (!top)
        return 0;

    /* One core at a time from here to the end of the split: two of them
       faulting on the same shared page would otherwise both make a copy,
       and the frame they replaced would lose an owner twice.

       The copy's frame is taken with the lock let go of: taking one
       may evict a page to the disk and sleep (see struct spares). The
       entry is read again once it is in hand - meanwhile the other
       side may have split the page itself, or ended. */
    uint64_t fresh = 0;
    uint64_t *pt, old, flags;
    int i;
    for (;;) {
        tables_lock();
        uint64_t e = top[(virt >> 39) & 0x1FF];
        if (!(e & PTE_PRESENT))
            goto not_ours;
        e = table_at(e)[(virt >> 30) & 0x1FF];
        if (!(e & PTE_PRESENT))
            goto not_ours;
        e = table_at(e)[(virt >> 21) & 0x1FF];
        if (!(e & PTE_PRESENT) || (e & PTE_HUGE))
            goto not_ours;

        pt = table_at(e);
        i = (int)((virt >> 12) & 0x1FF);
        if (!(pt[i] & PTE_PRESENT) || !(pt[i] & PG_COW)) {
            /* Somebody split it a moment ago - which is an answer too:
               the instruction may be repeated and will go through. So
               is a page found there by the write that went to the swap
               file since (shared pages go too, take_shared): repeated,
               the access faults on its absence, and that brings it
               back - taken for a refusal, it killed a program that had
               only written to its own memory. A write that found it
               absent already is not told so: told to repeat, it would
               fault on it here for ever. */
            int done = ((pt[i] & PTE_PRESENT) && (pt[i] & PG_WRITE) &&
                        !(pt[i] & PG_COW)) ||
                       (present && is_swapped(pt[i]));
            tables_unlock();
            if (fresh)
                pmm_free_frame(fresh);
            return done;
        }

        old = pt[i] & ADDR_MASK;
        flags = (pt[i] & (PG_USER | PG_NX)) | PG_WRITE;

        if (pmm_frame_refs(old) <= 1) {
            pt[i] = old | PTE_PRESENT | flags;      /* we are alone */
            tables_unlock();
            invalidate(virt);
            if (fresh)
                pmm_free_frame(fresh);
            return 1;
        }
        if (fresh)
            break;
        tables_unlock();
        fresh = pmm_alloc_user_frame();
        if (!fresh)
            return 0;
    }
    cow_splits++;
    memcpy(phys_ptr(fresh), phys_ptr(old), PAGE_SIZE);

    pt[i] = fresh | PTE_PRESENT | flags;
    tables_unlock();
    invalidate(virt);
    /* One owner fewer - only now that no core of ours reads the old frame
       any longer. Given up before the shootdown, the other side of the
       fork found itself alone, took the frame back writable and wrote to
       it, while our other threads still read it through what their
       translation buffers remembered: the parent read the child's memory
       (t_forkrace, peek). */
    pmm_free_frame(old);
    return 1;

not_ours:
    tables_unlock();
    if (fresh)
        pmm_free_frame(fresh);
    return 0;
}

uint32_t paging64_cow_splits(void)
{
    return cow_splits;
}

uint64_t paging64_current_space(void)
{
    uint64_t cr3;
    __asm__ volatile("movq %%cr3, %0" : "=r"(cr3));
    return cr3 & ADDR_MASK;
}

void paging64_switch(uint64_t space)
{
    tlb_switch((uintptr_t)space);
}

/* Releases a process's address space: the program's pages, its tables
   and the root. It does not touch the kernel tables - those are shared
   and live on. */
void paging64_free_space(uint64_t space)
{
    if (!space || space == (uint64_t)(uintptr_t)pml4)
        return;

    uint64_t *top = (uint64_t *)(uintptr_t)space;
    uint64_t *pdpt = table_at(top[0]);
    prot_drop(space);

    for (int k = 0; k < USER_PDS; k++) {
        uint64_t base;
        uint64_t *pd = user_pd(top, k, &base);
        if (!pd)
            continue;
        for (int i = 0; i < 512; i++) {
            if (!(pd[i] & PTE_PRESENT) || (pd[i] & PTE_HUGE))
                continue;
            uint64_t *pt = table_at(pd[i]);
            for (int j = 0; j < 512; j++) {
                if (pt[j] & PTE_PRESENT)
                    pmm_free_frame(pt[j] & ADDR_MASK);
                else if (pt[j] & PG_SWAPPED)
                    swap_free_slot(swapped_slot(pt[j]), swapped_gen(pt[j]));
            }
            pmm_free_frame(pd[i] & ADDR_MASK);
        }
        pmm_free_frame((uint64_t)(uintptr_t)pd & ADDR_MASK);
    }
    /* the mapping area's own directory table, if it ever had one */
    if (top[PAGING64_MMAP_PML4] & PTE_PRESENT)
        pmm_free_frame(top[PAGING64_MMAP_PML4] & ADDR_MASK);
    pmm_free_frame((uint64_t)(uintptr_t)pdpt & ADDR_MASK);
    pmm_free_frame(space);
}

/* How much memory a program holds: the pages present in its space -
   its own, the ones it shares with a parent until either writes, and
   those of files it has mapped, as a resident size counts them. The
   ones swapped out to disk are not in memory and are not counted. */
uint64_t paging64_space_bytes(uint64_t space)
{
    if (!space || space == (uint64_t)(uintptr_t)pml4)
        return 0;
    uint64_t *top = (uint64_t *)(uintptr_t)space;
    uint64_t pages = 0;
    for (int k = 0; k < USER_PDS; k++) {
        uint64_t base;
        uint64_t *pd = user_pd(top, k, &base);
        if (!pd)
            continue;
        for (int i = 0; i < 512; i++) {
            if (!(pd[i] & PTE_PRESENT))
                continue;
            if (pd[i] & PTE_HUGE) {
                pages += 512;
                continue;
            }
            uint64_t *pt = table_at(pd[i]);
            for (int j = 0; j < 512; j++)
                if ((pt[j] & PTE_PRESENT) && (pt[j] & PG_USER))
                    pages++;
        }
    }
    return pages * 4096;
}

/* --- Swapping pages to disk ----------------------------------------- */

/* The clock hand: where the last search for a victim stopped. Without
   it every search would start from the beginning and evict the same
   lowest-lying pages over and over. */
static int clock_pd, clock_pt;

/* Evicts at most 'want' pages of the given space to disk.
 *
 * The second-chance algorithm: the processor marks the "accessed" bit
 * in every entry it uses. A page with that bit is spared, we only
 * clear it - if nobody touches it before the next sweep, it goes. So
 * we take the ones that really lay fallow.
 *
 * We leave alone shared memory (shm), mapped files and pages that more
 * than one space maps read-only. A page marked to be copied on its next
 * write, the other side of a fork still mapping it or not, goes for
 * every space at once (take_shared).
 *
 * We walk only the program's gigabyte (PAGING64_USER_PDPT). Kernel
 * memory does not go to disk - and even if it did, there would be
 * nobody to bring it back, because it is brought back by the page
 * fault handler.
 *
 * The program's other threads go on running meanwhile, on other cores,
 * writing through what their translation buffers remember of the
 * pages. So a page is taken in three steps, and a batch at a time:
 * its entry becomes the swapped one, every core running the space
 * forgets the batch, and only then are the frames written out and
 * freed. Copied while still reachable, a page went on being written
 * after the copy - the thread found its own writes gone when the page
 * came back - and freed before the cores forgot it, it was written
 * into as somebody else's new page (t_swaprace, hot). The writing
 * sleeps - the block layer's lock is a sleeping one, and the big kernel
 * lock goes with the sleep - so a thread touching a page of the batch
 * meanwhile finds its slot still being written, and waits for the
 * write before it reads the page back (kernel/swap.c).
 *
 * The frames freed; -1 when pages were taken and none of their frames
 * could be freed (the disk refused them all) - either way, once
 * anything was taken, the call has slept, and the space may be gone by
 * the time it returns. */
/* The entry for 'virt' in a space's tables; NULL when a table on the
   way is missing or the address lies under a 2 MiB page */
static uint64_t *entry_in(uint64_t space, uint64_t virt)
{
    uint64_t *top = (uint64_t *)(uintptr_t)space;
    uint64_t e = top[(virt >> 39) & 0x1FF];
    if (!(e & PTE_PRESENT))
        return (uint64_t *)0;
    e = table_at(e)[(virt >> 30) & 0x1FF];
    if (!(e & PTE_PRESENT) || (e & PTE_HUGE))
        return (uint64_t *)0;
    e = table_at(e)[(virt >> 21) & 0x1FF];
    if (!(e & PTE_PRESENT) || (e & PTE_HUGE))
        return (uint64_t *)0;
    return &table_at(e)[(virt >> 12) & 0x1FF];
}

#define RECLAIM_BATCH 32

/* A page marked to be copied on its next write: shared since a fork,
 * or alone since the other side of it has gone.
 *
 * Passed over, such pages were the whole of memory once a big program
 * forked with memory full: every page of both sides was shared, none
 * could go to disk, and the first of the two to need a page back from
 * the swap file found no frame for it and was killed (t_swap64,
 * cowfull). Pages that were never writable stay shared in memory, as a
 * library's do: the system keeps those anyway (kernel64/elf64.c), and
 * looking for their owners on every sweep would cost a walk of every
 * space for nothing.
 *
 * A fork keeps the addresses, so the other owners are looked for at the
 * same address in the other spaces, and the page goes only when the
 * entries found there are every owner the frame counts; an owner found
 * nowhere keeps the page in memory. All the
 * entries become one slot's under the tables' lock, because the split
 * of a page written to (paging64_handle_cow) changes its entry under
 * it with a plain store. The slot keeps the page's rights before the
 * fork, writable, and the page comes back for every side at once, to
 * be copied on the next write again (paging64_swap_settle).
 *
 * 1 and the slot when the entries were taken, 0 to pass the page over,
 * -1 when the swap file is full. Under the big lock, which keeps the
 * other spaces and their tables from going away meanwhile. */
#define SHARERS 16
#define SWEEP_SPACES 64

static uint32_t shared_out;

/* Not inlined: its arrays would stay on the sweep's stack through the
   disk writes that follow, a stack already deep when a frame runs out */
__attribute__((noinline))
static int take_shared(uint64_t space, uint64_t *own, uint64_t va,
                       uint64_t w, uint32_t refs, const uint64_t *spaces,
                       int nspaces, uint64_t *touched, int *slot_out,
                       uint32_t *gen_out, int ranged)
{
    uint64_t frame = w & ADDR_MASK;
    uint64_t *at[SHARERS], was[SHARERS];
    int of[SHARERS];
    int n = 0;
    if (refs == 0 || refs > SHARERS)
        return 0;
    at[0] = own;
    was[0] = w;
    of[0] = -1;
    n = 1;
    for (int s = 0; s < nspaces; s++) {
        if (spaces[s] == space)
            continue;
        uint64_t *e = entry_in(spaces[s], va);
        uint64_t v = e ? __atomic_load_n(e, __ATOMIC_ACQUIRE) : 0;
        if (!(v & PTE_PRESENT) || (v & ADDR_MASK) != frame)
            continue;
        if ((v & PG_FILE) || !(v & PG_USER) || n == (int)refs)
            return 0;
        at[n] = e;
        was[n] = v;
        of[n] = s;
        n++;
    }
    if (n != (int)refs)
        return 0;

    /* The second chance is the page's, not an entry's: a touch by
       either side is use. None for a frame a run needs (the ranged
       sweep makes one pass, and a page let off would stay in the run) */
    int used = 0;
    for (int k = 0; k < n; k++)
        used |= (was[k] & PTE_ACCESSED) != 0;
    if (used && !ranged) {
        for (int k = 0; k < n; k++)
            __atomic_fetch_and(at[k], ~(uint64_t)PTE_ACCESSED,
                               __ATOMIC_RELAXED);
        return 0;
    }

    uint32_t gen;
    int slot = swap_alloc_slot(&gen);
    if (slot < 0)
        return -1;
    if (n > 1 && swap_more_refs(slot, gen, (uint32_t)(n - 1)) < 0) {
        swap_cancel_slot(slot, gen);
        return 0;
    }

    /* Every entry as it was read, or none: the processor sets the
       accessed bit without the lock, and a write fault on another core
       may have split the page since */
    int k = 0;
    tables_lock();
    if (pmm_frame_refs(frame) == refs) {
        for (; k < n; k++) {
            uint64_t expect = was[k];
            uint64_t right = (was[k] & PG_COW)
                                 ? (was[k] & (PG_USER | PG_NX)) | PG_WRITE
                                 : was[k];
            if (!__atomic_compare_exchange_n(at[k], &expect,
                                             swap_pte(slot, gen, right), 0,
                                             __ATOMIC_SEQ_CST,
                                             __ATOMIC_SEQ_CST))
                break;
        }
    }
    if (k < n) {
        /* An entry naming a slot is not present: nothing but this lock's
           holders changes it, so the old one goes back as it was */
        while (k-- > 0)
            __atomic_store_n(at[k], was[k], __ATOMIC_SEQ_CST);
        tables_unlock();
        swap_cancel_slot(slot, gen);
        return 0;
    }
    tables_unlock();
    for (k = 1; k < n; k++)
        *touched |= 1ull << of[k];
    *slot_out = slot;
    *gen_out = gen;
    return 1;
}

uint32_t paging64_shared_out(void)
{
    return shared_out;
}

/* Frames in [lo, hi) only, when lo < hi: a run of them is wanted
   (pmm_alloc_contiguous). Every page there goes, used lately or not,
   and the hand stays where the ordinary sweep left it. */
static int reclaim_sweep(uint64_t space, int want, uint32_t lo, uint32_t hi)
{
    if (!space || space == (uint64_t)(uintptr_t)pml4)
        return 0;
    if (want > RECLAIM_BATCH)
        want = RECLAIM_BATCH;
    int ranged = lo < hi;

    uint64_t *top = (uint64_t *)(uintptr_t)space;
    struct {
        uint64_t was;
        int slot;
        uint32_t gen;
    } taken[RECLAIM_BATCH];
    uint8_t owners[RECLAIM_BATCH];  /* entries that named the frame */
    int count = 0;

    /* The spaces a shared page is looked for in, listed at the first
       such page. Not on the stack - deep enough already when a frame
       runs out - and safe in one place: only the big lock's holder
       sweeps, and the list is done with before the first sleep. */
    static uint64_t spaces[SWEEP_SPACES];
    int nspaces = -1;
    uint64_t touched = 0;

    /* Two sweeps: the first clears the "accessed" bits, the second
       takes. The hand goes round every directory of the program's,
       the mapping area's too (user_pd). */
    for (int pass = 0; pass < (ranged ? 1 : 2) && count < want; pass++) {
        for (int n = 0; n < USER_PDS * 512 && count < want; n++) {
            int at = ranged ? n : (clock_pd + n) % (USER_PDS * 512);
            uint64_t base;
            uint64_t *pd = user_pd(top, at / 512, &base);
            if (!pd) {
                n += 511 - at % 512;       /* on to the next directory */
                continue;
            }
            int i = at % 512;
            if (!(pd[i] & PTE_PRESENT) || (pd[i] & PTE_HUGE))
                continue;
            uint64_t *pt = table_at(pd[i]);
            /* Inside a table we also start where we stopped - otherwise
               every search would sweep again over pages that went to
               disk long ago */
            int start = (n == 0 && !ranged) ? clock_pt : 0;
            for (int k = 0; k < 512 && count < want; k++) {
                int j = (start + k) % 512;
                uint64_t w = pt[j];
                if (!(w & PTE_PRESENT) || !(w & PG_USER))
                    continue;
                /* There is no point evicting a page of a writable mapping
                   to the swap file - its place on disk is the mapped
                   file itself */
                if (w & PG_FILE)
                    continue;
                uint64_t frame = w & ADDR_MASK;
                if (ranged && (frame < lo || frame >= hi))
                    continue;
                if (shm_is_shared(frame))
                    continue;
                uint32_t refs = pmm_frame_refs(frame);
                if (w & PG_COW) {
                    if (nspaces < 0)
                        nspaces = task64_spaces(spaces, SWEEP_SPACES);
                    uint64_t va = base | ((uint64_t)i << 21) |
                                  ((uint64_t)j << 12);
                    int slot;
                    uint32_t gen;
                    int r = take_shared(space, &pt[j], va, w, refs, spaces,
                                        nspaces, &touched, &slot, &gen,
                                        ranged);
                    if (r < 0)
                        goto out;          /* the swap file is full */
                    if (r == 0)
                        continue;
                    taken[count].was = w;
                    taken[count].slot = slot;
                    taken[count].gen = gen;
                    owners[count] = (uint8_t)refs;
                    count++;
                    shared_out++;
                    if (!ranged) {
                        clock_pd = at;
                        clock_pt = j + 1;
                    }
                    continue;
                }
                if (refs != 1)
                    continue;
                /* In one locked instruction, both: a processor of the
                   program's sets the dirty bit in the same word as it
                   writes, and a plain store would undo that */
                if ((w & PTE_ACCESSED) && !ranged) {
                    __atomic_fetch_and(&pt[j], ~(uint64_t)PTE_ACCESSED,
                                       __ATOMIC_RELAXED);  /* second chance */
                    continue;
                }

                uint32_t gen;
                int slot = swap_alloc_slot(&gen);
                if (slot < 0)
                    goto out;              /* the swap file is full */
                if (!__atomic_compare_exchange_n(&pt[j], &w,
                                                 swap_pte(slot, gen, w), 0,
                                                 __ATOMIC_SEQ_CST,
                                                 __ATOMIC_SEQ_CST)) {
                    swap_cancel_slot(slot, gen);  /* touched since it was read */
                    continue;
                }
                taken[count].was = w;
                taken[count].slot = slot;
                taken[count].gen = gen;
                owners[count] = 1;
                count++;
                if (!ranged) {
                    clock_pd = at;
                    clock_pt = j + 1;
                }
            }
        }
        /* After the first sweep all the bits are cleared - the second
           sweep will find victims, if there is anything to take at
           all */
    }
out:
    if (!count)
        return 0;
    /* Many entries changed at once - throwing the whole cache away is
       cheaper than naming them one by one, and it has to reach every
       core running this space. Once it returns, nobody writes to these
       frames any more and their contents are final. */
    tlb_flush_space((uintptr_t)space);
    for (int s = 0; s < nspaces; s++)
        if (touched & (1ull << s))
            tlb_flush_space((uintptr_t)spaces[s]);

    /* The entries are not touched again: the writes sleep, and by the
       time one is done the page may have come back in, been unmapped,
       or gone with its program. A page the disk refused stays in its
       frame, which its slot keeps (kernel/swap.c). */
    int freed = 0;
    for (int v = 0; v < count; v++) {
        uint64_t frame = taken[v].was & ADDR_MASK;
        /* Each entry held the frame once; a page the disk refused stays
           in it, and its slot holds one of them */
        uint32_t kept = !swap_write(taken[v].slot, taken[v].gen, frame);
        for (uint32_t k = kept; k < owners[v]; k++)
            pmm_free_frame(frame);
        freed += !kept;
    }
    return freed ? freed : -1;
}

int paging64_reclaim_pages(uint64_t space, int want)
{
    return reclaim_sweep(space, want, 0, 0);
}

int paging64_reclaim_frames(uint64_t space, uint32_t lo, uint32_t hi)
{
    return lo < hi ? reclaim_sweep(space, RECLAIM_BATCH, lo, hi) : 0;
}

/* Bringing a page back is two steps with a sleep between them. Two
 * threads of a program may want the same page at once, one of them
 * from inside a file system call that runs without the big kernel
 * lock; the page may be unmapped, or its program end, while the disk
 * reads. So the page is read into a frame of its own first, and the
 * entry gets the frame only if it still says what it said when the
 * reading began - slot and use alike (swap_pte) - in one exchange.
 * Whoever loses frees the frame and finds the page there. */
int paging64_swap_fetch(uint64_t space, uint64_t virt, uint64_t *was,
                        uint64_t *frame)
{
    uint64_t *pte = entry_in(space, virt);
    uint64_t e = pte ? __atomic_load_n(pte, __ATOMIC_ACQUIRE) : 0;
    *was = e;
    if (!is_swapped(e))
        return 0;
    uint64_t f = pmm_alloc_user_frame();
    if (!f)
        return -1;                      /* not even enough memory to bring it back */
    if (swap_read(swapped_slot(e), swapped_gen(e), phys_ptr(f)) < 0) {
        pmm_free_frame(f);
        return -2;
    }
    *frame = f;
    return 1;
}

/* A page that more than one space's entry names comes back for all of
 * them at once, as it went out (take_shared): one frame, to be copied
 * on the next write if it was writable, as a fork leaves a page.
 * Brought back for one side alone, each side got a copy of its own,
 * and a child reading the memory it shares with its parent doubled it
 * page by page, until neither memory nor the swap file had room and
 * the child was killed (t_swap64, the fork case).
 *
 * The other entries are looked for at the same address, where a fork
 * leaves them, and only under the big lock, which keeps the other
 * spaces from going away meanwhile; without it, or for an entry found
 * nowhere, the slot stays named, and that side brings the page back
 * for itself later. 'at' and 'seen' get the entries and what they
 * said; the count is returned. */
static int sharers_of(uint64_t space, uint64_t virt, uint64_t was,
                      uint64_t **at, uint64_t *seen)
{
    static uint64_t spaces[SWEEP_SPACES];   /* the big lock's holder's */
    int slot = swapped_slot(was);
    uint32_t gen = swapped_gen(was);
    if (!biglock_held() || swap_slot_refs(slot, gen) < 2)
        return 0;
    int nspaces = task64_spaces(spaces, SWEEP_SPACES);
    int n = 0;
    for (int s = 0; s < nspaces && n < SHARERS - 1; s++) {
        if (spaces[s] == space)
            continue;
        uint64_t *e = entry_in(spaces[s], virt);
        uint64_t v = e ? __atomic_load_n(e, __ATOMIC_ACQUIRE) : 0;
        if (!is_swapped(v) || swapped_slot(v) != slot ||
            swapped_gen(v) != gen)
            continue;
        at[n] = e;
        seen[n] = v;
        n++;
    }
    return n;
}

/* The entry of a frame that several entries map: read-only, and to be
   copied on the next write where the page was writable */
static uint64_t shared_page(uint64_t frame, uint64_t right)
{
    uint64_t page = frame | PTE_PRESENT |
                    (right & (PG_USER | PG_NX));
    return (right & PG_WRITE) ? page | PG_COW : page;
}

int paging64_swap_settle(uint64_t space, uint64_t virt, uint64_t was,
                         uint64_t frame)
{
    uint64_t *at[SHARERS - 1], seen[SHARERS - 1];
    int got[SHARERS - 1];
    /* From the look at the other spaces to the last exchange, nobody
       else may run: a kernel thread holds the big lock with interrupts
       on, and preempted in between it gave the lock up - a space found
       could end, its tables freed with the entry still in them, and the
       exchange would succeed in a freed frame, taking the slot's owner
       from a side that still needs it */
    irqflags_t flags = irq_save();
    int n = sharers_of(space, virt, was, at, seen);
    uint64_t page = n ? shared_page(frame, was)
                      : frame | PTE_PRESENT |
                            (was & (PG_WRITE | PG_USER | PG_NX));
    /* Each entry that may get the frame owns it before anyone can see
       it there; nobody but this call knows the frame yet */
    for (int k = 0; k < n; k++)
        pmm_frame_ref(frame);

    /* Under the tables' lock: an unmap reads an entry and clears it in
       two steps under it, and a page put in between would be cleared
       with its frame left to nobody */
    int more = 0;
    tables_lock();
    uint64_t *pte = entry_in(space, virt);
    int won = pte && __atomic_compare_exchange_n(pte, &was, page, 0,
                                                 __ATOMIC_SEQ_CST,
                                                 __ATOMIC_SEQ_CST);
    for (int k = 0; won && k < n; k++) {
        uint64_t expect = seen[k];
        got[k] = __atomic_compare_exchange_n(at[k], &expect,
                                             shared_page(frame, seen[k]), 0,
                                             __ATOMIC_SEQ_CST,
                                             __ATOMIC_SEQ_CST);
        more += got[k];
    }
    tables_unlock();
    irq_restore(flags);
    if (!won) {
        for (int k = 0; k <= n; k++)
            pmm_free_frame(frame);
        return 0;
    }
    for (int k = 0; k < n; k++)
        if (!got[k])
            pmm_free_frame(frame);
    for (int k = 0; k <= more; k++)
        swap_free_slot(swapped_slot(was), swapped_gen(was));
    /* An entry with no present bit is never in a translation buffer;
       the paging-structure caches of the core standing in the space
       are told anyway, as for any entry changed here */
    if (space == paging64_current_space())
        invalidate(virt);
    return 1;
}

/* Pulls back from disk a page the program has just tried to touch.
   Returns 1 when the page is there and the instruction can be resumed
   - brought back by this call, or by another thread while this one
   read it. */
int paging64_swap_in(uint64_t space, uint64_t virt)
{
    if (!space)
        return 0;
    int seen = 0;
    for (int tries = 0; tries < 16; tries++) {
        uint64_t was;
        uint64_t frame;
        int r = paging64_swap_fetch(space, virt, &was, &frame);
        if (r == 1) {
            if (paging64_swap_settle(space, virt, was, frame))
                return 1;
        } else if (r == 0) {
            /* not on the disk: never was, or somebody brought it back */
            return seen && (was & PTE_PRESENT);
        } else if (r == -1) {
            return 0;
        }
        seen = 1;          /* it was there; what the entry says now? */
    }
    return 0;
}

/* The first page at or above *virt of a space's that lies on the disk:
   1, and its address in *virt; 0 when there is none. */
int paging64_next_swapped(uint64_t space, uint64_t *virt)
{
    uint64_t *top = (uint64_t *)(uintptr_t)space;
    for (int k = 0; k < USER_PDS; k++) {
        uint64_t base;
        uint64_t *pd = user_pd(top, k, &base);
        if (!pd || base + (1ULL << 30) <= *virt)
            continue;
        for (int i = 0; i < 512; i++) {
            uint64_t at = base | ((uint64_t)i << 21);
            uint64_t e = pd[i];
            if (at + HUGE_SIZE <= *virt || !(e & PTE_PRESENT) ||
                (e & PTE_HUGE))
                continue;
            uint64_t *pt = table_at(e);
            for (int j = 0; j < 512; j++) {
                uint64_t va = at | ((uint64_t)j << 12);
                if (va >= *virt &&
                    is_swapped(__atomic_load_n(&pt[j], __ATOMIC_RELAXED))) {
                    *virt = va;
                    return 1;
                }
            }
        }
    }
    return 0;
}

/* Gluing onto the mapping an area lying outside memory.
 *
 * Device registers lie high - well above what the mapping built at
 * startup describes, because that one reaches only the top of the
 * memory the PMM manages. Without this the first read from a BAR ends
 * in a page fault.
 *
 * Writing yes, executing no: there is no code in a device's
 * registers. */
/* --- The screen's memory: write-combining ----------------------------
 *
 * A framebuffer is memory on the graphics card, and the firmware's
 * MTRRs mark it uncached: every store is a bus transaction of its own.
 * Under QEMU that costs nothing - the "card" is RAM - and on a real
 * laptop a frame of 1366x768 took tens of milliseconds, which is a
 * desktop that animates in jerks. Write-combining lets the processor
 * gather stores into whole lines and send those; it is what every
 * system maps a framebuffer as.
 *
 * The page attribute table (the PAT MSR) says what each combination
 * of a page entry's PWT, PCD and PAT bits means. Entry 1 - PWT alone -
 * is write-through by default, and nothing in this kernel asks for it;
 * it becomes write-combining. A PAT entry of WC beats an MTRR of UC.
 * Every core has its own copy of the MSR and all of them have to say
 * the same, so the secondary cores do this too (kernel/smp.c). */
#define MSR_PAT 0x277
#define PAT_WC_AT_1 0x0007040600070106ULL  /* WB WC UC- UC WB WT UC- UC */

static int pat_wc;

void paging64_pat_init(void)
{
    uint32_t a, b, c, d;
    __asm__ volatile("cpuid" : "=a"(a), "=b"(b), "=c"(c), "=d"(d) : "a"(1));
    if (!(d & (1u << 16)))
        return;                      /* no PAT: the screen stays uncached */
    /* The caches must not hold lines under an old meaning */
    __asm__ volatile("wbinvd" ::: "memory");
    __asm__ volatile("wrmsr" : : "c"(MSR_PAT), "a"((uint32_t)PAT_WC_AT_1),
                     "d"((uint32_t)(PAT_WC_AT_1 >> 32)));
    __asm__ volatile("wbinvd" ::: "memory");
    uint64_t cr3;
    __asm__ volatile("movq %%cr3, %0; movq %0, %%cr3" : "=r"(cr3) :: "memory");
    pat_wc = 1;
}

int paging64_fb_wc(void)
{
    return pat_wc;
}

/* SMEP: the processor refuses to run a user page in ring 0. The kernel
   never means to - its code and the firmware's runtime code lie in its
   own pages, without PG_USER - so the one way it could is a bug that
   sent it to an address a program chose, and SMEP turns that from the
   program's code running with the kernel's rights into a page fault.
   On every core: CR4 is the core's own. Processors before Ivy Bridge do
   not have it, and run without. */
static int smep_on;

int paging64_smep_init(void)
{
    uint32_t a, b, c, d;
    __asm__ volatile("cpuid" : "=a"(a), "=b"(b), "=c"(c), "=d"(d) : "a"(0));
    if (a < 7)
        return 0;
    __asm__ volatile("cpuid" : "=a"(a), "=b"(b), "=c"(c), "=d"(d)
                     : "a"(7), "c"(0));
    if (!(b & (1u << 7)))
        return 0;
    uint64_t cr4;
    __asm__ volatile("movq %%cr4, %0" : "=r"(cr4));
    cr4 |= 1ull << 20;
    __asm__ volatile("movq %0, %%cr4" : : "r"(cr4) : "memory");
    smep_on = 1;
    return 1;
}

int paging64_smep(void)
{
    return smep_on;
}

/* Whether [start, end) touches the programs' mapping area (512 to 576
 * GiB). Every program has pages of its own at those addresses, and
 * the kernel, working in a program's space, sees that program's - so
 * a device the firmware put there cannot be reached at its own
 * address, the one way the kernel reaches device registers. It is
 * refused and said so: the device stays unused, and no program's
 * memory turns into its registers. OVMF puts its 64-bit window there
 * when the window is made 512 GiB large (t_highbar). */
static int over_mmap_area(uint64_t start, uint64_t end)
{
    uint64_t lo = (uint64_t)PAGING64_MMAP_PML4 << 39;
    uint64_t hi = lo + ((uint64_t)PAGING64_MMAP_GIGS << 30);
    if (start >= hi || end <= lo)
        return 0;
    printk("paging: the registers at %p lie where programs map their "
           "memory (512 to 576 GiB) - not mapped, the device stays "
           "unused\n", (void *)(uintptr_t)start);
    return 1;
}

/* The same as below, for a framebuffer: write-combining where the
   processor has a PAT */
int paging64_map_phys_wc(uint64_t phys, uint64_t len)
{
    uint64_t start = phys & ~0xFFFULL;
    uint64_t end = (phys + len + PAGE_SIZE - 1) & ~0xFFFULL;

    if (over_mmap_area(start, end))
        return -1;
    for (uint64_t a = start; a < end; a += PAGE_SIZE) {
        if (paging64_lookup(a) == a)
            continue;
        if (paging64_map(a, a, PG_WRITE | PG_NX |
                               (pat_wc ? PTE_PWT : 0)) < 0)
            return -1;
        tlb_flush_kernel((uintptr_t)a);
    }
    return 0;
}

int paging64_map_phys(uint64_t phys, uint64_t len)
{
    uint64_t start = phys & ~0xFFFULL;
    uint64_t end = (phys + len + PAGE_SIZE - 1) & ~0xFFFULL;

    if (over_mmap_area(start, end))
        return -1;
    for (uint64_t a = start; a < end; a += PAGE_SIZE) {
        if (paging64_lookup(a) == a)
            continue;
        if (paging64_map(a, a, PG_WRITE | PG_NX) < 0)
            return -1;
        /* A kernel table - every space has it, so every core does */
        tlb_flush_kernel((uintptr_t)a);
    }
    return 0;
}

/* Where the kernel can read physical memory above the low gigabyte:
 * at its own address, mapped there now - unless that address is a
 * program's (the gigabyte at 1 GiB, PAGING64_USER_PDPT), where the
 * kernel would read the program instead. That gigabyte is RAM on a
 * machine with more than one, and the firmware puts its ACPI tables at
 * the top of RAM; those are read through the direct map. NULL when it
 * cannot be reached. */
void *paging64_phys_view(uint64_t phys, uint64_t len)
{
    uint64_t lo = (uint64_t)PAGING64_USER_PDPT << 30, hi = lo + (1ULL << 30);
    if (phys + len <= identity_top)
        return (void *)(uintptr_t)phys;
    if (phys < hi && phys + len > lo)
        return phys + len <= phys_map_top ? phys_ptr(phys) : (void *)0;
    if (paging64_map_phys(phys, len) < 0)
        return (void *)0;
    return (void *)(uintptr_t)phys;
}

/* Identity-mapping firmware memory into the KERNEL's own space - for
 * calling UEFI runtime services (kernel64/efirt.c), which run where the
 * firmware put them, at their physical addresses. 'exec' for the
 * firmware's code; 'uncached' for the device registers it drives.
 *
 * Into the kernel's own tables, not the current ones: a process's
 * space copies the kernel's top-level tables when it is made, so a
 * gigabyte the kernel opens later would be missing from it. The call
 * itself runs on the kernel's space (efirt.c switches to it). Where the
 * identity map already covers an address with a 2 MiB page and the
 * firmware's code lies there, the page simply loses its no-execute
 * mark. */
int paging64_firmware_map(uint64_t phys, uint64_t len, int exec,
                          int uncached)
{
    uint64_t start = phys & ~0xFFFULL;
    uint64_t end = (phys + len + PAGE_SIZE - 1) & ~0xFFFULL;
    uint64_t flags = PTE_WRITE | (exec ? 0 : PG_NX) |
                     (uncached ? 0x018 : 0);       /* PCD | PWT */

    for (uint64_t a = start; a < end; a += PAGE_SIZE) {
        /* Looked for, not made: a missing table means no 2 MiB page
           either, and map_in() makes the tables it needs */
        tables_lock();
        uint64_t *pd = (uint64_t *)0;
        uint64_t e = pml4[(a >> 39) & 0x1FF];
        if (e & PTE_PRESENT) {
            e = table_at(e)[(a >> 30) & 0x1FF];
            if (e & PTE_PRESENT)
                pd = table_at(e);
        }
        int i2 = (int)((a >> 21) & 0x1FF);
        if (pd && (pd[i2] & PTE_HUGE)) {
            if (exec)
                pd[i2] &= ~PG_NX;
            tables_unlock();
            continue;
        }
        tables_unlock();
        if (map_in(pml4, a, a, flags) < 0)
            return -1;
    }
    tlb_flush_space((uintptr_t)pml4);
    return 0;
}

uint64_t paging64_identity_top(void)
{
    return identity_top;
}

int paging64_nx_enabled(void)
{
    return nx_on;
}

int paging64_init(void)
{
    /* No-execute has to be enabled in EFER first - otherwise bit 63 of
       an entry is reserved and setting it ends in a fault */
    uint32_t low, high;
    __asm__ volatile("rdmsr" : "=a"(low), "=d"(high) : "c"(0xC0000080));
    low |= (1u << 11);                       /* NXE */
    __asm__ volatile("wrmsr" : : "a"(low), "d"(high), "c"(0xC0000080));
    nx_on = 1;
    paging64_pat_init();

    uint32_t root = pmm_alloc_frame();
    if (!root)
        return -1;
    memset((void *)(uintptr_t)root, 0, PAGE_SIZE);
    pml4 = (uint64_t *)(uintptr_t)root;

    /* The low part of memory - identity-mapped. The kernel, its stack
       and all the page tables lie in that area, so nothing vanishes
       from under our feet after a CR3 switch. */
    uint64_t top = (pmm_low_top() + HUGE_SIZE - 1) & ~(uint64_t)(HUGE_SIZE - 1);
    for (uint64_t a = 0; a < top; a += HUGE_SIZE)
        if (map_huge(a, a, PTE_WRITE | PG_NX) < 0)
            return -1;
    identity_top = top;

    /* And everything below 4 GiB once more, in the top half (phys_ptr),
       then the RAM above it. Made now, before the first process: a
       process's space copies the kernel's top-level entries when it is
       made. Below 4 GiB, past the end of RAM, uncached (PCD | PWT), so
       this view of a device's registers is never cached even where
       nothing else says so. */
    uint64_t ram4 = (pmm_ram_top4() + HUGE_SIZE - 1) & ~(uint64_t)(HUGE_SIZE - 1);
    for (uint64_t a = 0; a < PHYS_MAP_SIZE; a += HUGE_SIZE)
        if (map_huge(PHYS_MAP_BASE + a, a,
                     PTE_WRITE | PG_NX | (a < ram4 ? 0 : 0x018)) < 0)
            return -1;
    uint64_t ram = (pmm_managed_top() + HUGE_SIZE - 1) & ~(uint64_t)(HUGE_SIZE - 1);
    for (uint64_t a = PHYS_MAP_SIZE; a < ram; a += HUGE_SIZE)
        if (map_huge(PHYS_MAP_BASE + a, a, PTE_WRITE | PG_NX) < 0)
            return -1;
    phys_map_top = ram > PHYS_MAP_SIZE ? ram : PHYS_MAP_SIZE;

    /* The kernel code has to stay executable - the first two
       megabytes above one megabyte are the kernel image, so we lift
       the no-execute mark from that one entry */
    if (map_huge(0, 0, PTE_WRITE) < 0 ||
        map_huge(HUGE_SIZE, HUGE_SIZE, PTE_WRITE) < 0)
        return -1;

    /* The framebuffer lies high, outside memory - and it certainly has
       no code in it to execute. Write-combining, see above. */
    if (fbcon_have()) {
        uint64_t fb = fbcon_addr();
        uint64_t end = fb + fbcon_bytes();
        for (uint64_t a = fb & ~(uint64_t)(HUGE_SIZE - 1); a < end;
             a += HUGE_SIZE)
            if (map_huge(a, a, PTE_WRITE | PG_NX |
                               (pat_wc ? PTE_PWT : 0)) < 0)
                return -1;
    }

    __asm__ volatile("movq %0, %%cr3" : : "r"((uint64_t)root) : "memory");
    return 0;
}
