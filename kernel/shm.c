/* Memory shared between processes (regions by key)
 *
 * A region is a contiguous block of physical frames from the PMM,
 * allocated on the first use of a given key. Every process can map it
 * into its own space (proc64_shm in kernel64/proc64.c), so different
 * processes see the same memory. Regions live until the system stops:
 * every mapping holds an owner of each frame of its own and gives it
 * back as the process ends, and the owner the allocation made is never
 * given back.
 *
 * The allocation can sleep. With no frame free, pmm_alloc_contiguous
 * evicts pages to the swap file, and a write there waits for the disk's
 * lock - and the big kernel lock goes with the sleep. Another caller
 * with the same key could then come in, find no region, take the same
 * free slot and make one of its own; the first caller, waking, wrote
 * its region over that one. Each process went on with memory of its
 * own under one key, and the frames written over were lost. So nothing
 * is claimed while the allocation runs: the table is looked at again
 * afterwards, under its lock, and a caller that finds the key made
 * meanwhile takes that region and gives its own frames back.
 */

#include <stdint.h>
#include "include/shm.h"
#include "include/pmm.h"
#include "include/string.h"
#include "include/spinlock.h"

#define MAX_SHM 4

struct region {
    int used;
    int key;
    uint32_t phys;
    uint32_t pages;
};

static struct region regions[MAX_SHM];
static struct spinlock lock = SPINLOCK_FREE;
static uint32_t made_meanwhile;    /* callers that found theirs made while they slept */

/* Under the lock */
static int find(int key)
{
    for (int i = 0; i < MAX_SHM; i++)
        if (regions[i].used && regions[i].key == key)
            return i;
    return -1;
}

static int free_slot(void)
{
    for (int i = 0; i < MAX_SHM; i++)
        if (!regions[i].used)
            return i;
    return -1;
}

uint32_t shm_get(int key, uint32_t pages, uint32_t *have)
{
    irqflags_t flags = spin_lock_irq(&lock);
    int i = find(key);
    uint32_t p = i >= 0 ? regions[i].phys : 0;
    *have = i >= 0 ? regions[i].pages : 0;
    int room = free_slot() >= 0;
    spin_unlock_irq(&lock, flags);
    if (p)
        return p;                      /* an existing region */
    /* No need to evict for nothing, nor for a run longer than the low
       memory, the only place pmm_alloc_contiguous looks */
    if (!room || !pages || pages > pmm_low_top() / 4096)
        return 0;

    /* May evict and sleep: no lock held, nothing claimed */
    uint32_t phys = pmm_alloc_contiguous(pages);
    /* The region lies in the identity mapping, so the physical address
       is also the virtual one here */
    if (phys)
        memset((void *)(uintptr_t)phys, 0, pages * 4096);

    flags = spin_lock_irq(&lock);
    i = find(key);
    if (i >= 0) {
        p = regions[i].phys;
        *have = regions[i].pages;
        made_meanwhile++;
    } else if (phys && (i = free_slot()) >= 0) {
        regions[i].key = key;
        regions[i].phys = phys;
        regions[i].pages = pages;
        /* Last: shm_is_shared reads the table without the lock */
        __atomic_store_n(&regions[i].used, 1, __ATOMIC_RELEASE);
        p = phys;
        *have = pages;
    }
    spin_unlock_irq(&lock, flags);

    if (phys && p != phys)
        for (uint32_t k = 0; k < pages; k++)
            pmm_free_frame(phys + k * 4096);
    return p;
}

void shm_stats(uint32_t *regions_used, uint32_t *meanwhile)
{
    uint32_t n = 0;
    for (int i = 0; i < MAX_SHM; i++)
        n += __atomic_load_n(&regions[i].used, __ATOMIC_ACQUIRE) != 0;
    *regions_used = n;
    *meanwhile = made_meanwhile;
}

/* Without the lock: called with the page tables' lock held. A region,
   once in the table, never leaves it or changes */
int shm_is_shared(uint64_t frame)
{
    for (int i = 0; i < MAX_SHM; i++) {
        if (!__atomic_load_n(&regions[i].used, __ATOMIC_ACQUIRE))
            continue;
        if (frame >= regions[i].phys &&
            frame < regions[i].phys + regions[i].pages * 4096)
            return 1;
    }
    return 0;
}
