/* Swapping pages to disk - the store
 *
 * The file 'swap.sys' is created once, at startup: we ask the
 * filesystem for successive blocks and remember their numbers. From
 * then on pages go to disk directly through the block layer, by the
 * remembered block numbers - and on the disk the file was made on,
 * named by number. The block layer's "disk in use" is whatever the
 * last person to look at a disk left it at: the installer leaves it
 * on the disk it installed onto, and a page written there by the old
 * numbers lands in the new EFI partition.
 *
 * We do it this way because swapping starts at the worst moments -
 * when a frame ran out, and therefore potentially in the middle of a
 * page fault handler that itself landed in the middle of a file
 * operation. TFS has one shared block buffer; getting in its way there
 * would leave blocks on disk with a mixture of two writes. Reserving
 * space through TFS therefore happens once, at leisure, and after that
 * it is only raw sectors.
 *
 * Which is also why the file is given up before anything writes over
 * its sectors (swap_let_go): the file system on the disk is let go of,
 * or formatted, and the swap's pages would go with it - and its writes
 * after that would go into whatever is made there next.
 *
 * Several cores come here at once - a page fault inside a file
 * system call is served away from the big kernel lock - and a disk
 * write sleeps. So the slots' bookkeeping has a lock of its own, and a
 * page is known to be on the disk only once its write is done: a
 * thread reaching for it in the meantime waits.
 */

#include <stdint.h>
#include "include/swap.h"
#include "include/fs.h"
#include "include/ata.h"
#include "include/blk.h"
#include "include/pmm.h"
#include "include/task.h"
#include "include/string.h"
#include "include/printk.h"
#include "include/spinlock.h"
#include "../kernel64/paging64.h"

/* A page takes as many of the file system's blocks as fit in it: four
   of TFS3's 1 KiB, one of TFS4's 4 KiB. The table has room for the
   smallest blocks; what is kept is each block's first sector. */
#define BLOCKS_MAX    (PAGE_SIZE / 1024)
#define SLOTS_MAX     (1u << SWAP_SLOT_BITS)          /* ceiling: 16 MiB */

/* Free memory the swap file has to leave when it is emptied: whoever
   empties it (the installer, a format) goes on working afterwards */
#define SPARE_FRAMES  ((8u * 1024 * 1024) / PAGE_SIZE)

static uint32_t slot_lba[SLOTS_MAX][BLOCKS_MAX];
static uint32_t per_slot;                 /* blocks in a page */
static uint32_t sect_per_block;
static int disk = -1;                     /* blk's number of the disk */

/* A slot is free when no entry names its use and no write of it is
   under way. A write the disk refused leaves the page in its frame,
   which the slot keeps: the page is still there to come back, only
   not from the disk. */
static uint16_t slot_refs[SLOTS_MAX];     /* entries naming the use */
static uint8_t  slot_writing[SLOTS_MAX];
static uint32_t slot_gen[SLOTS_MAX];
static uint32_t slot_kept[SLOTS_MAX];     /* the frame, when the disk refused */
static uint32_t slot_count;
static uint32_t slot_busy;
static uint32_t stat_out, stat_in;
static int closing;                       /* being emptied: no new pages */
static struct spinlock lock = SPINLOCK_FREE;

void swap_init(void)
{
    if (slot_count || !fs_ready())
        return;

    /* The previous boot's swap file goes first. Left in place until
       after the measuring, it counted as used space, so the size of each
       boot's file depended on the one before it and changed at every
       start of the same disk. */
    int f = fs_open(FS_ROOT, "swap.sys", 0);
    if (f >= 0)
        fs_truncate(f);

    /* We take a quarter of the free space - enough for swapping to make
       sense, too little for the disk to stop serving anything else */
    uint32_t bs = fs_block_size();
    if (bs < 1024 || bs > PAGE_SIZE) {
        printk("[ !! ] Swap: blocks of %u B do not fit a page\n", bs);
        return;
    }
    per_slot = PAGE_SIZE / bs;
    sect_per_block = bs / ATA_SECTOR_SIZE;
    uint64_t used, total;
    fs_usage(&used, &total);
    uint64_t room = (total - used) / 4 / per_slot;
    uint32_t slots = room > SLOTS_MAX ? SLOTS_MAX : (uint32_t)room;
    if (!slots) {
        printk("[ !! ] Swap: too little room on the disk\n");
        return;
    }

    f = fs_open(FS_ROOT, "swap.sys", 1);
    if (f < 0) {
        printk("[ !! ] Swap: I cannot create the swap file\n");
        return;
    }

    for (uint32_t s = 0; s < slots; s++) {
        for (uint32_t b = 0; b < per_slot; b++) {
            uint32_t blk = fs_file_block(f, s * per_slot + b, 1);
            if (!blk) {
                slots = s;              /* the disk ran out sooner */
                goto ready;
            }
            slot_lba[s][b] = fs_block_lba(blk);
        }
    }
ready:
    if (!slots) {
        printk("[ !! ] Swap: could not allocate the blocks\n");
        return;
    }
    /* Set the file size so that 'fls' and 'df' show the space as taken
       (by its length alone: a write would go through the cache to a
       block that is swap's) */
    fs_truncate_to(f, (uint64_t)slots * PAGE_SIZE);
    disk = fs_disk();
    slot_count = slots;

    pmm_set_reclaim(task_reclaim_page);
    pmm_set_reclaim_range(task_reclaim_frames);
    printk("[ OK ] Page swapping: %u KiB on the disk (swap.sys)\n",
           slots * PAGE_SIZE / 1024);
}

int swap_alloc_slot(uint32_t *gen)
{
    int got = -1;
    irqflags_t flags = spin_lock_irq(&lock);
    for (uint32_t s = 0; !closing && s < slot_count; s++) {
        if (!slot_refs[s] && !slot_writing[s]) {
            slot_refs[s] = 1;
            slot_writing[s] = 1;
            slot_gen[s] = (slot_gen[s] + 1) & SWAP_GEN_MASK;
            *gen = slot_gen[s];
            slot_busy++;
            got = (int)s;
            break;
        }
    }
    spin_unlock_irq(&lock, flags);
    return got;
}

/* The use 'gen' of the slot, still named by some entry; under the lock */
static int live(int slot, uint32_t gen)
{
    return slot >= 0 && (uint32_t)slot < slot_count &&
           slot_gen[slot] == gen && slot_refs[slot];
}

/* Its page on the disk (or kept): 1, the lock held, once nobody is
   writing it any more; 0, the lock let go of, when the use is over.
   Sleeping, not yielding: the writer needs the big kernel lock to come
   back from its disk, and a thread yielding in a loop on another core
   takes it again before the writer gets a look in. */
static int written(int slot, uint32_t gen, irqflags_t *flags)
{
    for (;;) {
        *flags = spin_lock_irq(&lock);
        if (!live(slot, gen)) {
            spin_unlock_irq(&lock, *flags);
            return 0;
        }
        if (!slot_writing[slot])
            return 1;
        spin_unlock_irq(&lock, *flags);
        task_sleep(1);
    }
}

int swap_share_slot(int slot, uint32_t gen)
{
    irqflags_t flags;
    if (!written(slot, gen, &flags))
        return -1;
    int ok = slot_refs[slot] < 0xFFFF;
    if (ok)
        slot_refs[slot]++;
    spin_unlock_irq(&lock, flags);
    return ok ? 0 : -1;
}

int swap_more_refs(int slot, uint32_t gen, uint32_t more)
{
    irqflags_t flags = spin_lock_irq(&lock);
    int ok = live(slot, gen) && slot_refs[slot] + more <= 0xFFFF;
    if (ok)
        slot_refs[slot] += (uint16_t)more;
    spin_unlock_irq(&lock, flags);
    return ok ? 0 : -1;
}

uint32_t swap_slot_refs(int slot, uint32_t gen)
{
    irqflags_t flags = spin_lock_irq(&lock);
    uint32_t n = live(slot, gen) ? slot_refs[slot] : 0;
    spin_unlock_irq(&lock, flags);
    return n;
}

/* The slot is free now: what it kept goes back to the pool. Under the
   lock; the frame is freed by the caller, after it. */
static uint32_t emptied(int slot)
{
    uint32_t kept = slot_kept[slot];
    slot_kept[slot] = 0;
    slot_busy--;
    return kept;
}

void swap_free_slot(int slot, uint32_t gen)
{
    uint32_t kept = 0;
    irqflags_t flags = spin_lock_irq(&lock);
    if (live(slot, gen) && !--slot_refs[slot] && !slot_writing[slot])
        kept = emptied(slot);
    spin_unlock_irq(&lock, flags);
    if (kept)
        pmm_free_frame(kept);
}

void swap_cancel_slot(int slot, uint32_t gen)
{
    irqflags_t flags = spin_lock_irq(&lock);
    if (live(slot, gen) && slot_writing[slot]) {
        slot_refs[slot] = 0;
        slot_writing[slot] = 0;
        emptied(slot);
    }
    spin_unlock_irq(&lock, flags);
}

int swap_write(int slot, uint32_t gen, uint32_t frame)
{
    if (slot < 0 || (uint32_t)slot >= slot_count)
        return 1;
    const uint8_t *p = phys_ptr(frame);
    int r = 0;
    for (uint32_t b = 0; b < per_slot && r == 0; b++)
        r = blk_write_on(disk, slot_lba[slot][b], sect_per_block,
                         p + b * (PAGE_SIZE / per_slot));

    static int told;
    int keep = 0;
    irqflags_t flags = spin_lock_irq(&lock);
    if (slot_gen[slot] == gen && slot_writing[slot]) {
        slot_writing[slot] = 0;
        if (r < 0 && slot_refs[slot]) {
            slot_kept[slot] = frame;
            keep = 1;
        }
        if (!slot_refs[slot])
            emptied(slot);              /* nobody wants the page any more */
        if (r == 0)
            stat_out++;
    }
    spin_unlock_irq(&lock, flags);
    if (keep && !told++)
        printk("[ !! ] Swap: the disk refused a page; it stays in memory\n");
    return !keep;
}

int swap_read(int slot, uint32_t gen, void *frame)
{
    irqflags_t flags;
    if (!written(slot, gen, &flags))
        return -1;
    uint32_t kept = slot_kept[slot];
    spin_unlock_irq(&lock, flags);

    /* The use may end while this reads (the page comes back in on
       another core, and the slot goes out again): what is read then is
       somebody else's, and the entry it was read for has changed - the
       caller finds that out before it uses a byte of it */
    uint8_t *p = frame;
    if (kept) {
        memcpy(p, phys_ptr(kept), PAGE_SIZE);
    } else {
        for (uint32_t b = 0; b < per_slot; b++)
            if (blk_read_on(disk, slot_lba[slot][b], sect_per_block,
                            p + b * (PAGE_SIZE / per_slot)) < 0)
                return -1;
    }
    flags = spin_lock_irq(&lock);
    stat_in++;
    spin_unlock_irq(&lock, flags);
    return 0;
}

/* Does any of the swap file's sectors lie between lba and lba + count? */
static int lies_in(uint64_t lba, uint64_t count)
{
    for (uint32_t s = 0; s < slot_count; s++)
        for (uint32_t b = 0; b < per_slot; b++)
            if (slot_lba[s][b] + (uint64_t)sect_per_block > lba &&
                slot_lba[s][b] < lba + count)
                return 1;
    return 0;
}

static void reopen(void)
{
    irqflags_t flags = spin_lock_irq(&lock);
    closing = 0;
    spin_unlock_irq(&lock, flags);
}

int swap_covers(int d, uint64_t lba, uint64_t count)
{
    return slot_count && d == disk && lies_in(lba, count);
}

int swap_let_go(int d, uint64_t lba, uint64_t count)
{
    if (!slot_count || d != disk || !lies_in(lba, count))
        return 0;

    /* No page goes out from here on; the ones out already come back -
       and they have to fit, with room left for whoever is about to
       write over the disk. Without room this is a no, not an attempt:
       half of them back and the other half lost with the disk is worse
       than the disk left alone. An empty file is given up however full
       memory is: there is nothing in it to lose, and nothing to take
       back. */
    irqflags_t flags = spin_lock_irq(&lock);
    closing = 1;
    uint32_t out = slot_busy;
    spin_unlock_irq(&lock, flags);
    uint32_t room = pmm_user_frames_free();
    if (out && (uint64_t)out + SPARE_FRAMES > room) {
        reopen();
        printk("[ !! ] Page swapping: %u KiB of programs' memory lies in the "
               "swap file; %u KiB is free, and taking it back needs %u KiB\n",
               out * PAGE_SIZE / 1024, room * PAGE_SIZE / 1024,
               (out + SPARE_FRAMES) * PAGE_SIZE / 1024);
        return -1;
    }

    int back = task_swap_in_all();
    flags = spin_lock_irq(&lock);
    uint32_t left = slot_busy;
    spin_unlock_irq(&lock, flags);
    if (back < 0 || left) {
        reopen();
        printk("[ !! ] Page swapping: %u pages could not come back from the "
               "swap file\n", left);
        return -1;
    }

    pmm_set_reclaim(0);
    pmm_set_reclaim_range(0);
    flags = spin_lock_irq(&lock);
    slot_count = 0;
    disk = -1;
    closing = 0;
    spin_unlock_irq(&lock, flags);
    printk("[ OK ] Page swapping: off, %d pages back in memory - the disk "
           "is about to be written over\n", back);
    return 0;
}

void swap_stats(uint32_t *used, uint32_t *total, uint32_t *out, uint32_t *in)
{
    *used = slot_busy;
    *total = slot_count;
    *out = stat_out;
    *in = stat_in;
}
