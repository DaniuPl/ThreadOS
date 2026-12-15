/* Page protection a program sets itself
 *
 * mprotect(2) and mmap's PROT_* - what a program says about its own
 * memory: this range may not be touched at all (a thread stack's guard
 * page, a reservation not yet in use), this one only read, this one
 * run. A Java virtual machine lives on it: a guard zone at the bottom
 * of every thread's stack turns a recursion gone too deep into a
 * StackOverflowError instead of a write over the next thread's memory,
 * and compiled code stops at a safepoint by reading a page the VM
 * makes unreadable when it wants every thread to stop.
 *
 * The page tables cannot hold this alone: in the mapping area a page
 * comes into being on its first touch, so most of a range a program
 * reserves has no entry to mark - and the fault that would create one
 * has to know whether to. So the word is kept here, per address space,
 * as a sorted list of ranges, and every way a page of the area comes
 * in asks it first (kernel64/isr64.c, paging64.c); the entries already
 * there are changed to match when the word is given (paging64.c,
 * paging64_reprotect).
 *
 * Only what differs from the area's default is kept - most programs
 * never say anything, and their faults then cost one load of a
 * counter. A space is found by its root table, which is what every
 * fault knows. Changes come from system calls, under the big lock; the
 * spinlock is for the faults, which read the list on any core without
 * it.
 */

#include <stddef.h>
#include <stdint.h>
#include "vprot64.h"
#include "../kernel/include/heap.h"
#include "../kernel/include/io.h"
#include "../kernel/include/spinlock.h"
#include "../kernel/include/string.h"

/* Spaces with something on record at once, and ranges in one: a Java
   VM keeps two or three per thread (its guard zones and the C
   library's guard page), and stays far below this with hundreds of
   threads */
#define VPROT_SPACES 256
#define VPROT_MAX    16384

struct vrange {
    uint64_t start, end;
    int prot;
};

struct vspace {
    uint64_t space;              /* 0 = a free slot */
    int n, cap;
    struct vrange *r;
};

static struct vspace spaces[VPROT_SPACES];
static int used;                 /* slots in use: 0 lets a fault skip all this */
static struct spinlock lock = SPINLOCK_FREE;

static struct vspace *find(uint64_t space)
{
    for (int i = 0; i < VPROT_SPACES; i++)
        if (spaces[i].space == space)
            return &spaces[i];
    return NULL;
}

int vprot64_get(uint64_t space, uint64_t addr)
{
    if (!__atomic_load_n(&used, __ATOMIC_ACQUIRE))
        return -1;
    int prot = -1;
    irqflags_t flags = irq_save();
    spin_lock(&lock);
    struct vspace *v = find(space);
    if (v) {
        /* the last range starting at or below addr */
        int lo = 0, hi = v->n - 1, at = -1;
        while (lo <= hi) {
            int mid = (lo + hi) / 2;
            if (v->r[mid].start <= addr) {
                at = mid;
                lo = mid + 1;
            } else {
                hi = mid - 1;
            }
        }
        if (at >= 0 && addr < v->r[at].end)
            prot = v->r[at].prot;
    }
    spin_unlock(&lock);
    irq_restore(flags);
    return prot;
}

/* [s, e) given 'prot' (or forgotten, for the default) in a list with
   room for two more ranges than it has */
static void edit(struct vspace *v, uint64_t s, uint64_t e, int prot,
                 int is_default)
{
    struct vrange *r = v->r;
    int n = v->n;
    int i = 0;
    while (i < n && r[i].end <= s)
        i++;
    int j = i;
    while (j < n && r[j].start < e)
        j++;

    /* What is left of the ranges [i, j) on either side, and the new one
       between them, take their place */
    struct vrange put[3];
    int k = 0;
    if (i < j && r[i].start < s)
        put[k++] = (struct vrange){ r[i].start, s, r[i].prot };
    if (!is_default)
        put[k++] = (struct vrange){ s, e, prot };
    if (i < j && r[j - 1].end > e)
        put[k++] = (struct vrange){ e, r[j - 1].end, r[j - 1].prot };
    /* The tail moves by k - (j - i) places either way; the kernel has no
       memmove, and the direction decides which end goes first */
    int shift = k - (j - i);
    if (shift > 0)
        for (int q = n - 1; q >= j; q--)
            r[q + shift] = r[q];
    else if (shift < 0)
        for (int q = j; q < n; q++)
            r[q + shift] = r[q];
    memcpy(&r[i], put, (size_t)k * sizeof(*r));
    n += shift;

    /* Neighbours that came out the same are one range */
    int w = 0;
    for (int q = 0; q < n; q++) {
        if (w > 0 && r[w - 1].end == r[q].start && r[w - 1].prot == r[q].prot)
            r[w - 1].end = r[q].end;
        else
            r[w++] = r[q];
    }
    v->n = w;
}

int vprot64_set(uint64_t space, uint64_t start, uint64_t end, int prot,
                int is_default)
{
    if (start >= end)
        return 0;
    struct vrange *spare = NULL;
    int spare_cap = 0;
    for (;;) {
        irqflags_t flags = irq_save();
        spin_lock(&lock);
        struct vspace *v = find(space);
        if (!v && is_default) {
            spin_unlock(&lock);
            irq_restore(flags);
            if (spare)
                kfree(spare);
            return 0;                /* nothing on record to forget */
        }
        if (!v) {
            v = find(0);
            if (!v) {
                spin_unlock(&lock);
                irq_restore(flags);
                if (spare)
                    kfree(spare);
                return -1;
            }
            v->space = space;
            v->n = 0;
            v->cap = 0;
            v->r = NULL;
            __atomic_fetch_add(&used, 1, __ATOMIC_RELEASE);
        }
        struct vrange *old = NULL;
        if (v->cap < v->n + 2 && spare && spare_cap >= v->n + 2) {
            /* the bigger list, taken while the lock was let go */
            if (v->n)
                memcpy(spare, v->r, (size_t)v->n * sizeof(*spare));
            old = v->r;
            v->r = spare;
            v->cap = spare_cap;
            spare = NULL;
        }
        if (v->cap >= v->n + 2) {
            edit(v, start, end, prot, is_default);
            if (!v->n) {
                /* nothing left to say: the slot is free again */
                if (!old)
                    old = v->r;
                else if (v->r)
                    kfree(v->r);
                v->r = NULL;
                v->cap = 0;
                v->space = 0;
                __atomic_fetch_sub(&used, 1, __ATOMIC_RELEASE);
            }
            spin_unlock(&lock);
            irq_restore(flags);
            if (old)
                kfree(old);
            if (spare)
                kfree(spare);
            return 0;
        }
        int want = v->cap ? v->cap * 2 : 16;
        if (want < v->n + 2)
            want = v->n + 2;
        int empty = v->n == 0;
        if (empty) {
            /* a slot just taken, which nothing can be put in: let go */
            v->space = 0;
            __atomic_fetch_sub(&used, 1, __ATOMIC_RELEASE);
        }
        spin_unlock(&lock);
        irq_restore(flags);
        if (spare)
            kfree(spare);
        spare = NULL;
        if (want > VPROT_MAX)
            return -1;
        spare = kmalloc((size_t)want * sizeof(*spare));
        if (!spare)
            return -1;
        spare_cap = want;
    }
}

int vprot64_copy(uint64_t from, uint64_t to)
{
    /* Changes come under the big lock, as fork does: the count read
       here is still the count after the allocation */
    irqflags_t flags = irq_save();
    spin_lock(&lock);
    struct vspace *v = find(from);
    int n = v ? v->n : 0;
    spin_unlock(&lock);
    irq_restore(flags);
    if (!n)
        return 0;

    int cap = n + 16;
    struct vrange *r = kmalloc((size_t)cap * sizeof(*r));
    if (!r)
        return -1;
    flags = irq_save();
    spin_lock(&lock);
    v = find(from);
    struct vspace *d = find(0);
    if (!v || v->n > cap || !d) {
        spin_unlock(&lock);
        irq_restore(flags);
        kfree(r);
        return v ? -1 : 0;           /* no slot for the child, or no room */
    }
    memcpy(r, v->r, (size_t)v->n * sizeof(*r));
    d->space = to;
    d->n = v->n;
    d->cap = cap;
    d->r = r;
    __atomic_fetch_add(&used, 1, __ATOMIC_RELEASE);
    spin_unlock(&lock);
    irq_restore(flags);
    return 0;
}

void vprot64_drop(uint64_t space)
{
    irqflags_t flags = irq_save();
    spin_lock(&lock);
    struct vspace *v = find(space);
    struct vrange *r = NULL;
    if (v) {
        r = v->r;
        v->r = NULL;
        v->n = v->cap = 0;
        v->space = 0;
        __atomic_fetch_sub(&used, 1, __ATOMIC_RELEASE);
    }
    spin_unlock(&lock);
    irq_restore(flags);
    if (r)
        kfree(r);
}

int vprot64_count(uint64_t space)
{
    irqflags_t flags = irq_save();
    spin_lock(&lock);
    struct vspace *v = find(space);
    int n = v ? v->n : 0;
    spin_unlock(&lock);
    irq_restore(flags);
    return n;
}
