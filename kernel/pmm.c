/* PMM - physical memory management
 *
 * A bitmap of 4 KiB frames: a set bit = the frame is taken. Using the
 * Multiboot memory map we mark the available areas as free, and then
 * reserve the first 1 MiB (BIOS, VGA) and the kernel image.
 *
 * Memory comes in two parts. The low gigabyte is identity-mapped -
 * a frame's address is where the kernel finds it - and everything the
 * kernel itself keeps comes from there: page tables, the heap, buffers
 * devices read and write by physical address. It cannot reach higher:
 * programs lie from 1 GiB (USER64_BASE in kernel64/elf64.h), where the
 * identity map would be. Above it, up to MANAGED_LIMIT, are frames for
 * programs' own pages only (pmm_alloc_user_frame), which a program
 * sees through its page tables and the kernel, when it must, through
 * the direct map of all memory (phys_ptr, kernel64/paging64.h). That is
 * where a web engine's hundreds of megabytes go.
 *
 * A program's frame can lie above 4 GiB - on a PC with more than three
 * or four gigabytes most of its memory does, past the hole the PCI
 * devices take below 4 GiB - so the calls that deal in programs' frames
 * speak 64-bit addresses; the kernel's own frames, low, keep 32. Frame
 * numbers stay 32 bits (16 TiB of them). MANAGED_LIMIT is 64 GiB:
 * memory above it is counted but not used. The bitmap below 4 GiB is
 * static, as it always was; the rest of it, and the owner counts, are
 * made at boot for the frames the memory map from the bootloader gives
 * (pmm_init), so a machine pays for the memory it has.
 */

#include "include/pmm.h"
#include "include/string.h"
#include "include/printk.h"
#include "include/io.h"
#include "include/spinlock.h"

#define MANAGED_LIMIT (64ULL << 30)
#define MAX_FRAMES    ((uint32_t)(MANAGED_LIMIT / PAGE_SIZE))
#define LOW_LIMIT     (1u << 30)          /* the identity-mapped part */
#define LOW_FRAMES    (LOW_LIMIT / PAGE_SIZE)
#define FOUR_GIB      (4ULL << 30)
#define LOW4_FRAMES   ((uint32_t)(FOUR_GIB / PAGE_SIZE))

/* Symbols from kernel64/linker64.ld marking out the kernel image in memory */
extern char _kernel_start[], _kernel_end[];

/* The frames below 4 GiB, and those from 4 GiB (made in make_counts:
   until then every frame there counts as taken). LOW4_FRAMES is a
   whole number of words, so a word of either is one word of frames. */
static uint32_t bitmap[LOW4_FRAMES / 32];
static uint32_t *bitmap_high;
static uint32_t high_end;       /* frames from 4 GiB that bitmap_high has */
/* A frame's owner count. An ordinary frame has 1; with copy-on-write
   (fork) the same physical frame ends up in several address spaces at
   once and is freed only when the last one gives it back.

   32 bits, which no count can fill: an owner is an entry in a page
   table (or one the kernel keeps for itself), and 2^32 entries would
   take 32 GiB of tables. 16 bits stopped at 0xFFFF, and a program that
   mapped one shared page that many times took owners that were never
   counted - as it ended it gave them all back, and the frame went to
   the pool with its region still naming it.

   Made at boot for the frames the machine has, not kept in the image
   for every frame it could have: 32 bits for 4 GiB would be 4 MiB of
   .bss, and an image 2 MiB longer than with 16-bit counts reached
   memory QEMU's UEFI firmware keeps for itself - the loader could not
   take the place the image asks for (boot/efi/efiboot.c). A machine of
   128 MiB needs 128 KiB. */
static uint32_t *refs;
static uint32_t ref_frames;     /* the frames 'refs' counts: up to managed_top */
static uint32_t total_frames;   /* frames available to the PMM */
static uint32_t used_frames;
static uint32_t low_total, low_used;   /* the same, of the low gigabyte */
static uint32_t ram_kib;        /* all detected memory */
static uint64_t managed_top;    /* the address just past the last managed frame */
static uint64_t top4;           /* the same, of the frames below 4 GiB */

/* Which taken frames of the low gigabyte hold a program's page
   (pmm_alloc_user_frame) - the only taken frames the swapper can
   empty. A run of frames in a row is made of free frames and these, or
   it cannot be made at all (pmm_alloc_contiguous). Above the low
   gigabyte no run is ever made, so nothing there is noted. */
static uint32_t user_low[LOW_FRAMES / 32];

static uint32_t taken_all = 0xFFFFFFFFu;    /* the word of no frame */

static uint32_t *word_of(uint32_t frame)
{
    if (frame < LOW4_FRAMES)
        return &bitmap[frame / 32];
    if (frame - LOW4_FRAMES < high_end)
        return &bitmap_high[(frame - LOW4_FRAMES) / 32];
    taken_all = 0xFFFFFFFFu;
    return &taken_all;
}

static void frame_set(uint32_t frame)   { *word_of(frame) |=  (1u << (frame % 32)); }
static void frame_clear(uint32_t frame) { *word_of(frame) &= ~(1u << (frame % 32)); }
static int  frame_test(uint32_t frame)  { return *word_of(frame) & (1u << (frame % 32)); }

/* Taken for good. Each of these gets its owner when the counts exist
   (pmm_init): they are made only once everything is reserved, so that
   they cannot land on any of it. */
static void reserve_range(uint32_t start, uint32_t end)
{
    for (uint32_t f = start / PAGE_SIZE; f < (end + PAGE_SIZE - 1) / PAGE_SIZE; f++) {
        if (f >= MAX_FRAMES)
            break;
        if (!frame_test(f)) {
            frame_set(f);
            used_frames++;
            low_used += f < LOW_FRAMES;
        }
    }
}

/* The whole frames of one entry of the memory map that the PMM
   manages; 0 when it has none */
static int area_frames(const struct multiboot_mmap_entry *e,
                       uint32_t *f_start, uint32_t *f_end)
{
    if (e->type != MULTIBOOT_MEMORY_AVAILABLE || e->addr >= MANAGED_LIMIT)
        return 0;
    uint64_t end = e->addr + e->len;
    if (end > MANAGED_LIMIT)
        end = MANAGED_LIMIT;
    *f_start = (uint32_t)((e->addr + PAGE_SIZE - 1) / PAGE_SIZE);
    *f_end = (uint32_t)(end / PAGE_SIZE);
    return *f_start < *f_end;
}

/* The owner counts, and the bitmap of the frames from 4 GiB, in the
   first run of the low gigabyte long enough for them - the kernel
   reaches them at their own address, as it does its page tables. A
   frame the memory map gives and something already holds was reserved,
   and has its one owner; a frame the map does not give has none, as
   before the counts were made here. Nothing above 4 GiB is reserved:
   the kernel, its modules and the loader's tables all lie below. */
static void make_counts(const struct multiboot_info *mbi)
{
    ref_frames = (uint32_t)(managed_top / PAGE_SIZE);
    uint32_t high = ref_frames > LOW4_FRAMES ? ref_frames - LOW4_FRAMES : 0;
    uint64_t high_bytes = (uint64_t)(high + 31) / 32 * 4;
    uint64_t ref_bytes = ((uint64_t)ref_frames * sizeof(*refs) + 63) & ~63ULL;
    uint32_t need = (uint32_t)((ref_bytes + high_bytes + PAGE_SIZE - 1) /
                               PAGE_SIZE);
    uint32_t top = ref_frames < LOW_FRAMES ? ref_frames : LOW_FRAMES;
    uint32_t run = 0, f = 0;
    for (; f < top && run < need; f++)
        run = frame_test(f) ? 0 : run + 1;
    if (!need || run < need) {
        printk("PMM: no room for the frames' owner counts!\n");
        for (;;)
            __asm__ volatile("cli; hlt");
    }
    uint32_t first = f - need;
    reserve_range(first * PAGE_SIZE, f * PAGE_SIZE);
    refs = (uint32_t *)(uintptr_t)((uint64_t)first * PAGE_SIZE);
    memset(refs, 0, (size_t)ref_bytes);
    if (high) {
        bitmap_high = (uint32_t *)((char *)refs + ref_bytes);
        memset(bitmap_high, 0xFF, (size_t)high_bytes);
        high_end = high;
    }

    uint32_t at = mbi->mmap_addr, end = mbi->mmap_addr + mbi->mmap_length;
    while (at < end) {
        const struct multiboot_mmap_entry *e =
            (const struct multiboot_mmap_entry *)(uintptr_t)at;
        uint32_t f_start, f_end;
        if (area_frames(e, &f_start, &f_end))
            for (uint32_t g = f_start; g < f_end; g++) {
                if (g >= LOW4_FRAMES) {
                    frame_clear(g);     /* free: counted in pmm_init */
                    continue;
                }
                if (frame_test(g))
                    refs[g] = 1;
            }
        at += e->size + 4;
    }
}

void pmm_init(const struct multiboot_info *mbi)
{
    /* Everything taken, until the memory map says otherwise */
    memset(bitmap, 0xFF, sizeof(bitmap));

    if (!(mbi->flags & MULTIBOOT_FLAG_MMAP)) {
        printk("PMM: no memory map from the boot loader!\n");
        for (;;)
            __asm__ volatile("cli; hlt");
    }

    uint32_t entry_addr = mbi->mmap_addr;
    uint32_t mmap_end = mbi->mmap_addr + mbi->mmap_length;

    while (entry_addr < mmap_end) {
        const struct multiboot_mmap_entry *e =
            (const struct multiboot_mmap_entry *)(uintptr_t)entry_addr;

        if (e->type == MULTIBOOT_MEMORY_AVAILABLE)
            ram_kib += (uint32_t)(e->len / 1024);
        /* whole frames within the area only */
        uint32_t f_start, f_end;
        if (area_frames(e, &f_start, &f_end)) {
            for (uint32_t f = f_start; f < f_end; f++) {
                /* (those from 4 GiB are let go in make_counts, once
                   their bitmap exists) */
                if (f < LOW4_FRAMES)
                    frame_clear(f);
                total_frames++;
                low_total += f < LOW_FRAMES;
            }
            if ((uint64_t)f_end * PAGE_SIZE > managed_top)
                managed_top = (uint64_t)f_end * PAGE_SIZE;
            uint32_t end4 = f_end < LOW4_FRAMES ? f_end : LOW4_FRAMES;
            if (f_start < LOW4_FRAMES && (uint64_t)end4 * PAGE_SIZE > top4)
                top4 = (uint64_t)end4 * PAGE_SIZE;
        }
        entry_addr += e->size + 4;
    }

    used_frames = 0;
    low_used = 0;

    /* The first 1 MiB: BIOS vectors, the VGA buffer, bootloader structures */
    reserve_range(0, 1024 * 1024);
    /* The kernel image (code + data + bss) */
    reserve_range((uint32_t)(uintptr_t)_kernel_start,
                  (uint32_t)(uintptr_t)_kernel_end);

    /* Bootloader modules (the initrd) - they must not be overwritten */
    if (mbi->flags & MULTIBOOT_FLAG_MODS) {
        const struct multiboot_mod *mods =
            (const struct multiboot_mod *)(uintptr_t)mbi->mods_addr;
        reserve_range(mbi->mods_addr,
                      mbi->mods_addr + mbi->mods_count * sizeof(*mods));
        for (uint32_t i = 0; i < mbi->mods_count; i++)
            reserve_range(mods[i].start, mods[i].end);
    }

    make_counts(mbi);
}

uint32_t pmm_alloc_frame(void)
{
    return pmm_alloc_contiguous(1);
}

/* Allocation and freeing also run from IRQ context (exec, cleaning up
   zombie address spaces) - hence the interrupts being turned off.
   Since there is more than one core, that is no longer enough: two
   cores can really enter here at the same time and hand out the same
   frame twice. Hence the lock. The frame map is one for the whole
   machine, so the lock is one too. */
static struct spinlock lock = SPINLOCK_FREE;

/* Whom to ask for memory when it runs out (set by the swapper). The
   PMM knows nothing about processes or disks - it is only given a
   function that has to free at least one frame. */
static int (*reclaim)(void);
static int (*reclaim_range)(uint32_t lo, uint32_t hi);

void pmm_set_reclaim(int (*fn)(void))
{
    reclaim = fn;
}

void pmm_set_reclaim_range(int (*fn)(uint32_t lo, uint32_t hi))
{
    reclaim_range = fn;
}

/* Where the last search stopped.
 *
 * Without it every search starts from frame zero, so handing out N
 * frames costs N squared - and the lock is held for all of it. It is
 * not a correctness question but it is not a detail either: a program
 * touching six thousand pages spent more time walking a bitmap it had
 * already walked than doing anything else.
 *
 * A hint, not a promise: freeing does not move it back, so a search
 * that finds nothing ahead starts over from the beginning. */
static uint32_t cursor, high_cursor = LOW_FRAMES;

/* The run of frames pmm_alloc_contiguous is emptying, [hold_lo,
   hold_hi): kept for it. The swapper frees them one by one and sleeps
   on the disk between, and on a full machine they are the only free
   frames there are - any other allocation would land on them, and the
   run would not come of it after all. The others look elsewhere, or
   ask the swapper as they would have. */
static uint32_t hold_lo, hold_hi;

/* One free frame in [from, to), the search starting at '*at' and going
   round once. A word of the bitmap with all 32 taken is passed over
   whole: a full gigabyte is 8192 words, not 262144 bits. Called with
   the lock held. */
static uint64_t take_one(uint32_t from, uint32_t to, uint32_t *at)
{
    uint32_t span = to - from;
    uint32_t f = *at < from || *at >= to ? from : *at;
    for (uint32_t seen = 0; seen < span; ) {
        if (f >= hold_lo && f < hold_hi) {
            uint32_t past = hold_hi < to ? hold_hi : to;
            seen += past - f;
            f = past;
        } else if ((f & 31) == 0 && *word_of(f) == 0xFFFFFFFFu &&
                   f + 32 <= to) {
            f += 32;
            seen += 32;
        } else {
            if (!frame_test(f)) {
                frame_set(f);
                refs[f] = 1;
                used_frames++;
                low_used += f < LOW_FRAMES;
                *at = f + 1 < to ? f + 1 : from;
                return (uint64_t)f * PAGE_SIZE;
            }
            f++;
            seen++;
        }
        if (f >= to)
            f = from;
    }
    return 0;
}

static uint32_t alloc_contiguous_raw(uint32_t n)
{
    irqflags_t flags = spin_lock_irq(&lock);

    /* One frame is what almost every caller wants, and for one frame a
       run of consecutive frames is not needed - so start where the
       last one was found and go round once. */
    if (n == 1) {
        uint32_t addr = (uint32_t)take_one(0, LOW_FRAMES, &cursor);
        spin_unlock_irq(&lock, flags);
        return addr;
    }

    /* A run of several frames in a row - a device buffer, and rare
       enough that walking the whole map is not worth avoiding */
    uint32_t run = 0;
    for (uint32_t f = 0; f < LOW_FRAMES; f++) {
        if (frame_test(f) || (f >= hold_lo && f < hold_hi)) {
            run = 0;
            continue;
        }
        if (++run == n) {
            uint32_t first = f - n + 1;
            for (uint32_t i = first; i <= f; i++) {
                frame_set(i);
                refs[i] = 1;
            }
            used_frames += n;
            low_used += n;                  /* (runs are all low) */
            spin_unlock_irq(&lock, flags);
            return first * PAGE_SIZE;
        }
    }
    spin_unlock_irq(&lock, flags);
    return 0;
}

uint32_t pmm_trade_contiguous(uint32_t old, uint32_t had, uint32_t n)
{
    uint32_t from = old / PAGE_SIZE, to = from + had, run = 0;

    if (!old || !had || !n || to > LOW_FRAMES)
        return 0;
    /* All of it under one lock: freed first and asked for after, the
       old one could be somebody else's by the time there is no other */
    irqflags_t flags = spin_lock_irq(&lock);
    for (uint32_t f = from; f < to; f++)
        if (!frame_test(f) || refs[f] != 1) {
            spin_unlock_irq(&lock, flags);
            return 0;                      /* not the caller's alone */
        }
    for (uint32_t f = 0; f < LOW_FRAMES; f++) {
        if ((frame_test(f) && (f < from || f >= to)) ||
            (f >= hold_lo && f < hold_hi)) {
            run = 0;
            continue;
        }
        if (++run < n)
            continue;
        uint32_t first = f - n + 1;
        for (uint32_t i = from; i < to; i++) {
            frame_clear(i);
            refs[i] = 0;
        }
        for (uint32_t i = first; i <= f; i++) {
            frame_set(i);
            refs[i] = 1;
        }
        used_frames += n - had;
        low_used += n - had;
        spin_unlock_irq(&lock, flags);
        return first * PAGE_SIZE;
    }
    spin_unlock_irq(&lock, flags);
    return 0;
}

/* The run [first, first + n) if every frame of it is free, taken */
static uint32_t take_run(uint32_t first, uint32_t n)
{
    irqflags_t flags = spin_lock_irq(&lock);
    for (uint32_t f = first; f < first + n; f++)
        if (frame_test(f)) {
            spin_unlock_irq(&lock, flags);
            return 0;
        }
    for (uint32_t f = first; f < first + n; f++) {
        frame_set(f);
        refs[f] = 1;
    }
    used_frames += n;
    low_used += n;
    spin_unlock_irq(&lock, flags);
    return first * PAGE_SIZE;
}

/* The run of n low frames that the swapper could empty with the
   fewest pages written out: each frame free or a program's page, and
   none in the 'tried' runs of n before it (a page there would not go).
   Returns its first frame and the pages in it in *pages; -1 when no
   such run is free of the kernel's own frames, so that nothing the
   swapper can do would make one. The run is held (hold_lo) when no
   other is; *held says whether this one is. */
static int64_t emptiable_run(uint32_t n, uint32_t *pages,
                             const int64_t *tried, int ntried, int *held)
{
    uint32_t top = (uint32_t)(managed_top / PAGE_SIZE);
    if (top > LOW_FRAMES)
        top = LOW_FRAMES;
    int64_t best = -1;
    uint32_t fewest = 0, run = 0, in = 0;
    irqflags_t flags = spin_lock_irq(&lock);
    for (uint32_t f = 0; f < top; f++) {
        int taken = frame_test(f) != 0;
        int users = (user_low[f / 32] >> (f % 32)) & 1;
        for (int k = 0; k < ntried; k++)
            if (f >= tried[k] && f < tried[k] + n)
                users = 0;
        if (f >= hold_lo && f < hold_hi) {
            taken = 1;                  /* another call's run */
            users = 0;
        }
        if (taken && !users) {
            run = in = 0;               /* the kernel's: no run across it */
            continue;
        }
        run++;
        in += taken;
        if (run > n) {                  /* the frame that left the window */
            uint32_t out = f - n;
            in -= frame_test(out) != 0;
        }
        if (run >= n && (best < 0 || in < fewest)) {
            best = (int64_t)(f + 1 - n);
            fewest = in;
        }
    }
    *held = best >= 0 && !hold_hi;
    if (*held) {
        hold_lo = (uint32_t)best;
        hold_hi = (uint32_t)best + n;
    }
    spin_unlock_irq(&lock, flags);
    *pages = fewest;
    return best;
}

/* The run taken if it is all free now, and let go of either way */
static uint32_t take_held(uint32_t first, uint32_t n, int held)
{
    uint32_t addr = take_run(first, n);
    if (held) {
        irqflags_t flags = spin_lock_irq(&lock);
        hold_lo = hold_hi = 0;
        spin_unlock_irq(&lock, flags);
    }
    return addr;
}

uint32_t pmm_alloc_contiguous(uint32_t n)
{
    /* Read once: the swapper's sleeps on the disk let swap_let_go run,
       and it sets both to nothing - the functions themselves only find
       no slot to write to then, and give nothing back */
    int (*one)(void) = reclaim;
    int (*range)(uint32_t lo, uint32_t hi) = reclaim_range;
    uint32_t addr = alloc_contiguous_raw(n);
    if (addr || !one || !n)
        return addr;

    /* One frame: any program's page sent to disk may free one, and a
       few of reclaim()'s small batches are enough to find out */
    if (n == 1 || !range) {
        for (uint32_t tries = 0; tries < 5; tries++) {
            if (!one())
                break;
            addr = alloc_contiguous_raw(n);
            if (addr)
                return addr;
        }
        return 0;
    }

    /* A run. Programs' pages sent to disk wherever the swapper's hand
       happens to be free frames scattered over all of memory - above
       the low gigabyte as often as not, where no run is made - and a
       run needs every frame of one stretch. That used to be tried with
       n + 4 batches of 32 pages: a maximised window's buffer, two
       thousand frames, could write 256 MiB of programs out and fill
       the swap file without making a run. So the stretch is chosen
       first: the one with the fewest programs' pages, and only those
       go out. Where the kernel's own frames break every stretch of n,
       nothing goes out at all. A page that will not go (a mapped
       file's, one on its way in, or any when the swap file is full)
       keeps its stretch from being a run, and the next try leaves that
       stretch out - three tries, so no more than 3n pages are ever
       written for one call. The stretch is held while it empties
       (hold_lo). */
    int64_t tried[3];
    for (int tries = 0; tries < 3; tries++) {
        uint32_t pages;
        int held;
        int64_t first = emptiable_run(n, &pages, tried, tries, &held);
        if (first < 0)
            return 0;
        tried[tries] = first;
        if (pages)
            range((uint32_t)first * PAGE_SIZE,
                  ((uint32_t)first + n) * PAGE_SIZE);
        addr = take_held((uint32_t)first, n, held);
        if (!addr)
            addr = alloc_contiguous_raw(n);
        if (addr)
            return addr;
    }
    return 0;
}

/* What of the low gigabyte programs leave to the kernel on a machine
   with memory above it. There, evicting a program's page to disk may
   well free a high frame, which is no use to a page table - so the
   kernel's own allocations keep this much that programs never take.
   (With all memory low, a program's evicted page frees a low frame,
   and no reserve is needed: the machine behaves as it always did.) */
#define LOW_RESERVE ((16u * 1024 * 1024) / PAGE_SIZE)

static uint64_t user_raw(void)
{
    uint32_t top = (uint32_t)(managed_top / PAGE_SIZE);
    uint64_t addr = 0;
    irqflags_t flags = spin_lock_irq(&lock);
    if (top > LOW_FRAMES)
        addr = take_one(LOW_FRAMES, top, &high_cursor);
    if (!addr && (top <= LOW_FRAMES || low_total - low_used > LOW_RESERVE)) {
        addr = take_one(0, LOW_FRAMES, &cursor);
        if (addr)
            user_low[addr / PAGE_SIZE / 32] |= 1u << (addr / PAGE_SIZE % 32);
    }
    spin_unlock_irq(&lock, flags);
    return addr;
}

/* A frame for a page of a program: from above the low gigabyte while
   there is any, so the low one stays for what only it can hold. When
   there is none, pages go to the swap file as for any frame. */
uint64_t pmm_alloc_user_frame(void)
{
    int (*one)(void) = reclaim;       /* read once: pmm_alloc_contiguous */
    uint64_t addr = user_raw();
    for (uint32_t tries = 0; !addr && one && tries < 4; tries++) {
        if (!one())
            break;
        addr = user_raw();
    }
    return addr;
}

void pmm_free_frame(uint64_t addr)
{
    irqflags_t flags = spin_lock_irq(&lock);
    uint64_t frame = addr / PAGE_SIZE;
    /* A safety catch: the kernel image never goes back into the pool.
       If some page table pointed at the kernel's own code or data, the
       frame would end up in the first process to come along - better
       to protest loudly than to quietly hand the system over to be
       rewritten. */
    if (addr >= (uint64_t)(uintptr_t)_kernel_start &&
        addr < (uint64_t)(uintptr_t)_kernel_end) {
        spin_unlock_irq(&lock, flags);
        printk("[PMM] an attempt to free a frame of the kernel image (%x) - refused\n",
               (uint32_t)addr);
        return;
    }
    /* Past the counts lies no frame the pool ever gave */
    if (frame < ref_frames && frame_test((uint32_t)frame)) {
        if (refs[frame] > 1) {
            refs[frame]--;              /* the frame still has owners */
        } else {
            refs[frame] = 0;
            frame_clear((uint32_t)frame);
            used_frames--;
            low_used -= frame < LOW_FRAMES;
            if (frame < LOW_FRAMES)
                user_low[frame / 32] &= ~(1u << (frame % 32));
        }
    }
    spin_unlock_irq(&lock, flags);
}

/* Adds an owner to a frame (fork: the child inherits the parent's pages) */
void pmm_frame_ref(uint64_t addr)
{
    irqflags_t flags = spin_lock_irq(&lock);
    uint64_t frame = addr / PAGE_SIZE;
    if (frame < ref_frames && frame_test((uint32_t)frame))
        refs[frame]++;
    spin_unlock_irq(&lock, flags);
}

/* How many owners a frame has (0 = free) */
uint32_t pmm_frame_refs(uint64_t addr)
{
    uint64_t frame = addr / PAGE_SIZE;
    return frame < ref_frames ? refs[frame] : 0;
}

uint32_t pmm_total_frames(void) { return total_frames; }

/* What user_raw would hand out before it runs dry: everything above
   the low gigabyte, and of the low one what the kernel's reserve
   leaves */
uint32_t pmm_user_frames_free(void)
{
    irqflags_t flags = spin_lock_irq(&lock);
    uint32_t top = (uint32_t)(managed_top / PAGE_SIZE);
    uint32_t low_free = low_total - low_used;
    uint32_t n = low_free;
    if (top > LOW_FRAMES)
        n = (total_frames - low_total) - (used_frames - low_used) +
            (low_free > LOW_RESERVE ? low_free - LOW_RESERVE : 0);
    spin_unlock_irq(&lock, flags);
    return n;
}
uint32_t pmm_used_frames(void)  { return used_frames; }
uint32_t pmm_ram_kib(void)      { return ram_kib; }
uint64_t pmm_managed_top(void)  { return managed_top; }
uint64_t pmm_ram_top4(void)     { return top4; }
uint64_t pmm_low_top(void)
{
    return managed_top < LOW_LIMIT ? managed_top : LOW_LIMIT;
}
