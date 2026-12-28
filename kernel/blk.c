/* The block device layer - the disks the machine has, and the one in use
 *
 * There used to be one disk here. The layer looked at NVMe, then at
 * AHCI, then at old ATA, took the first thing it found and that was
 * the disk - which is right for a machine with one, and wrong the
 * moment somebody is asked which disk to install onto.
 *
 * So now it is a list. The order is still from newer to older - NVMe
 * sits straight on PCI Express, AHCI moves data itself through DMA,
 * ATA PIO copies every word through a port and remains as the thing
 * that works everywhere - and the first one on the list is the one in
 * use, which makes a machine with one disk behave exactly as it did.
 *
 * Everything above this - the filesystem, the partition table, FAT -
 * reads and writes THE DISK IN USE. That is deliberate: threading a
 * device number through every one of them would be a change to every
 * one of them, for a question that is asked once, by a person, in an
 * installer.
 *
 * Commands go one at a time to a driver, whoever sends them: the
 * machine's own drivers keep one command in flight and a selection of
 * their own (ahci_select), the USB disk driver one set of buffers for
 * every stick, and the file system now reads and writes from any core
 * without the big kernel lock. So every command, from pointing the
 * driver at its unit to the answer, is done under a lock - a sleeping
 * one (kernel/include/kmutex.h), because a stick's answer is waited
 * for with the core given to others (wait_slot in kernel/xhci.c). A
 * spinlock held across that, with interrupts off, left the next task
 * that wanted a disk spinning on a core its holder could no longer
 * run on: with one core, the machine stood still for good. There are
 * three locks, the sticks', the SD cards' and the machine's own disks',
 * so a stick slow to answer holds up nobody reading the system disk.
 * It did not before either, when the big kernel lock alone kept the
 * order: the USB wait gives that one up too.
 *
 * The disk in use (cur) changes only under the big kernel lock. The
 * file system and FAT name their disk with every command (blk_read_on)
 * rather than move it.
 */

#include "include/bootsplash.h"
#include "include/blk.h"
#include "include/fs.h"
#include "include/nvme.h"
#include "include/ahci.h"
#include "include/ata.h"
#include "include/usbmass.h"
#include "include/sdcard.h"
#include "include/fat.h"
#include "include/string.h"
#include "include/kmutex.h"
#include "include/printk.h"
#include "include/pmm.h"
#include "../kernel64/paging64.h"

enum backend { BLK_NONE, BLK_NVME, BLK_AHCI, BLK_ATA, BLK_USB, BLK_SD };

struct dev {
    enum backend kind;
    int unit;                    /* which one, within that driver */
    uint32_t sectors;
    int gone;                    /* pulled out of the socket */
    /* Written since start, and in how many writes: every write costs
       a disk a fixed price before the first byte moves, so the two
       together say whether a filesystem talks to it sensibly */
    uint32_t written, writes;
    uint32_t flushes;            /* times its write cache was emptied */
    uint32_t turn;               /* which medium it is: see blk_turn */
};

static struct dev devs[BLK_MAX];
static int ndevs;
static int cur = -1;

/* Sectors read and written since start, whichever disk was in use:
   how busy the disk is, which Monitor draws a line of. Added to under
   either lock below, so a step at a time. */
static uint64_t sectors_read, sectors_written;

/* Disks come and gone, or written over as a whole, since start */
static uint32_t changes, turns;

static struct kmutex own_lock = KMUTEX_INIT("blk");
static struct kmutex usb_lock = KMUTEX_INIT("blk usb");
static struct kmutex sd_lock = KMUTEX_INIT("blk sd");

/* The lock a disk's commands go under. Its kind never changes once it
   is on the list. */
static struct kmutex *lock_of(int d)
{
    if (d < 0 || d >= ndevs)
        return &own_lock;
    return devs[d].kind == BLK_USB ? &usb_lock :
           devs[d].kind == BLK_SD  ? &sd_lock : &own_lock;
}

/* Points the chosen driver at the chosen unit. Called before every
   read and write rather than only when the choice changes: two
   drivers keep a selection of their own, and something else may have
   moved it in between. */
static void point(int d)
{
    if (d < 0 || d >= ndevs)
        return;
    if (devs[d].kind == BLK_AHCI)
        ahci_select(devs[d].unit);
    else if (devs[d].kind == BLK_ATA)
        ata_select(devs[d].unit);
    /* USB disks need no pointing: the unit number travels with every
       command, because the device is addressed by its slot on the bus
       rather than by a register somebody set earlier. Nor do SD cards,
       each socket having registers of its own. */
}

static void add(enum backend kind, int unit, uint32_t sectors)
{
    if (ndevs >= BLK_MAX || !sectors)
        return;
    devs[ndevs].kind = kind;
    devs[ndevs].unit = unit;
    devs[ndevs].sectors = sectors;
    devs[ndevs].gone = 0;
    devs[ndevs].written = 0;
    devs[ndevs].writes = 0;
    devs[ndevs].flushes = 0;
    devs[ndevs].turn = ++turns;
    ndevs++;
    changes++;
}

/* --- disks that arrive and leave while the machine runs -------------
 *
 * A stick pushed into a socket is a new disk, and the numbers already
 * on the list must not move: somebody is looking at 'disks' and about
 * to type 'install text whole 2'. So a disk that leaves keeps its
 * place and its number, and is marked gone; a disk that arrives is
 * added at the end.
 *
 * A stick and a card may arrive at once, each under a lock of its own:
 * what keeps the list whole is the big kernel lock, which is given up
 * only by going to sleep - and nothing sleeps from the look at the list
 * to the new entry.
 */
static int arrived(enum backend kind, struct kmutex *m, int unit,
                   uint32_t sectors)
{
    kmutex_lock(m);
    int at = -1;
    for (int i = 0; i < ndevs && at < 0; i++) {
        if (devs[i].kind == kind && devs[i].unit == unit) {
            devs[i].sectors = sectors;    /* the same one came back */
            devs[i].gone = 0;
            devs[i].turn = ++turns;
            changes++;
            at = i;
        }
    }
    if (at < 0) {
        int before = ndevs;
        add(kind, unit, sectors);
        at = ndevs > before ? before : -1;    /* -1: the list is full */
    }
    kmutex_unlock(m);
    return at;
}

static void left(enum backend kind, struct kmutex *m, int unit)
{
    for (int i = 0; i < ndevs; i++) {
        if (devs[i].kind != kind || devs[i].unit != unit)
            continue;
        kmutex_lock(m);
        devs[i].gone = 1;
        changes++;
        kmutex_unlock(m);
        /* Anything mounted from it stops being mounted, and nothing is
           written back: there is nowhere to write it to. */
        fat_forget(i);
        /* If the machine was pointed at it, point it back at the first
           disk - otherwise the next write goes to a socket with
           nothing in it. */
        if (cur == i)
            blk_use(0);
    }
}

void blk_usb_hold(void)
{
    kmutex_lock(&usb_lock);
}

void blk_usb_let_go(void)
{
    kmutex_unlock(&usb_lock);
}

/* A number whose disk is out is free for the next one - but not the
   system's own: what it has not written yet belongs to that disk, and
   goes to no other that turns up in its place */
int blk_usb_free(int unit)
{
    for (int i = 0; i < ndevs; i++)
        if (devs[i].kind == BLK_USB && devs[i].unit == unit)
            return devs[i].gone && i != fs_disk();
    return 1;
}

int blk_usb_added(int unit)
{
    return arrived(BLK_USB, &usb_lock, unit, usbmass_sectors(unit));
}

void blk_usb_gone(int unit)
{
    left(BLK_USB, &usb_lock, unit);
}

int blk_sd_added(int unit, uint32_t sectors)
{
    return arrived(BLK_SD, &sd_lock, unit, sectors);
}

void blk_sd_gone(int unit)
{
    left(BLK_SD, &sd_lock, unit);
}

int blk_init(void)
{
    ndevs = 0;
    cur = -1;

    boot_splash_note("NVMe disks");
    if (nvme_init())
        add(BLK_NVME, 0, nvme_sectors());

    boot_splash_note("SATA disks (AHCI)");
    int sata = ahci_init();
    for (int i = 0; i < sata; i++) {
        ahci_select(i);
        add(BLK_AHCI, i, ahci_sectors());
    }

    /* The old bus, and only drives that answer IDENTIFY with a size.
       An empty bus reads back as ones, and a bus that is there with
       nothing on it answers zero - either way there is no disk, and
       listing one would be listing something nobody can read. */
    boot_splash_note("IDE disks (ATA)");
    if (ata_present()) {
        for (int u = 0; u < 2; u++) {
            ata_select(u);
            add(BLK_ATA, u, ata_sectors());
        }
        ata_select(0);
    }

    /* And the disk somebody plugged in. Last on the list on purpose:
       a machine that has a disk of its own is to keep booting from it,
       whatever is in the socket. */
    boot_splash_note("USB disks");
    if (usbmass_init()) {
        for (int i = 0; i < usbmass_count(); i++)
            add(BLK_USB, i, usbmass_sectors(i));
    }

    if (ndevs) {
        cur = 0;
        point(cur);
    }
    return ndevs > 0;
}

int blk_present(void)
{
    return cur >= 0;
}

int blk_count(void)
{
    return ndevs;
}

int blk_has_ata(void)
{
    for (int i = 0; i < ndevs; i++)
        if (devs[i].kind == BLK_ATA)
            return 1;
    return 0;
}

int blk_current(void)
{
    return cur;
}

static const char *kind_name(enum backend k)
{
    switch (k) {
    case BLK_NVME: return "NVMe (PCIe, queues)";
    case BLK_AHCI: return "AHCI (SATA, DMA)";
    case BLK_ATA:  return "ATA PIO";
    case BLK_USB:  return "USB (mass storage)";
    case BLK_SD:   return "SD card";
    default:       return "none";
    }
}

const char *blk_name_of(int i)
{
    if (i < 0 || i >= ndevs)
        return "none";
    if (devs[i].gone)
        return devs[i].kind == BLK_SD ? "SD card (taken out)"
                                      : "USB (pulled out of the socket)";
    return kind_name(devs[i].kind);
}

int blk_is_usb(int i)
{
    return i >= 0 && i < ndevs && devs[i].kind == BLK_USB;
}

int blk_is_card(int i)
{
    return i >= 0 && i < ndevs && devs[i].kind == BLK_SD;
}

uint32_t blk_changes(void)
{
    return changes;
}

uint32_t blk_turn(int i)
{
    return i < 0 || i >= ndevs || devs[i].gone ? 0 : devs[i].turn;
}

void blk_rewritten(int i)
{
    if (i < 0 || i >= ndevs)
        return;
    devs[i].turn = ++turns;
    changes++;
}

uint32_t blk_sectors_of(int i)
{
    return (i < 0 || i >= ndevs) ? 0 : devs[i].sectors;
}

void blk_write_stats(int i, uint32_t *sectors, uint32_t *writes)
{
    *sectors = (i < 0 || i >= ndevs) ? 0 : devs[i].written;
    *writes = (i < 0 || i >= ndevs) ? 0 : devs[i].writes;
}

const char *blk_name(void)
{
    return blk_name_of(cur);
}

/* The kind in a word, for a line under a figure */
const char *blk_short_name(void)
{
    if (cur < 0 || cur >= ndevs)
        return "no disk";
    switch (devs[cur].kind) {
    case BLK_NVME: return "NVMe";
    case BLK_AHCI: return "SATA";
    case BLK_ATA:  return "ATA";
    case BLK_USB:  return "USB";
    case BLK_SD:   return "SD";
    default:       return "no disk";
    }
}

void blk_bytes(uint64_t *read, uint64_t *written)
{
    *read = sectors_read * ATA_SECTOR_SIZE;
    *written = sectors_written * ATA_SECTOR_SIZE;
}

uint32_t blk_sectors(void)
{
    return blk_sectors_of(cur);
}

int blk_use(int i)
{
    /* Whoever looks at a disk puts back what blk_current() said before.
       On a machine without a disk of its own that is -1, and refusing
       it left the last disk looked at in use - a stick or a card, which
       'format' would then have taken for the system's. */
    if (i == -1) {
        cur = -1;
        return 0;
    }
    if (i < 0 || i >= ndevs)
        return -1;
    kmutex_lock(lock_of(i));
    cur = i;
    point(cur);
    kmutex_unlock(lock_of(i));
    return 0;
}

/* A buffer a device cannot be given: memory the kernel reaches through
   the direct map rather than at its own address (kernel64/paging64.h) -
   a program's page on its way to or from the swap file. A controller
   that moves data itself (AHCI, USB) is told an address, and that
   address would be wrong; so such a buffer goes through one of ours,
   a page at a time. One for each lock: whoever holds it is the only
   one sending commands that way. (An SD card's driver copies through a
   buffer of its own, so any address will do for it.) */
static uint8_t bounces[2][4096] __attribute__((aligned(4096)));

static uint8_t *bounce_of(int d)
{
    return bounces[lock_of(d) == &usb_lock];
}

static int far(int d, const void *buf, uint32_t count)
{
    return !blk_is_card(d) &&
           (uint64_t)(uintptr_t)buf + (uint64_t)count * ATA_SECTOR_SIZE >
           paging64_identity_top();
}

#define BOUNCE_SECTORS (sizeof(bounces[0]) / ATA_SECTOR_SIZE)

static int read_near(int d, uint32_t lba, uint32_t count, void *buf);
static int write_near(int d, uint32_t lba, uint32_t count, const void *buf);

int blk_read_on(int d, uint32_t lba, uint32_t count, void *buf)
{
    struct kmutex *m = lock_of(d);
    uint8_t *bounce = bounce_of(d);
    kmutex_lock(m);
    int r = 0;
    if (!far(d, buf, count)) {
        r = read_near(d, lba, count, buf);
    } else {
        uint8_t *p = buf;
        for (uint32_t done = 0; done < count && r == 0; ) {
            uint32_t n = count - done < BOUNCE_SECTORS
                             ? count - done : (uint32_t)BOUNCE_SECTORS;
            r = read_near(d, lba + done, n, bounce);
            if (r == 0)
                memcpy(p + done * ATA_SECTOR_SIZE, bounce,
                       n * ATA_SECTOR_SIZE);
            done += n;
        }
    }
    kmutex_unlock(m);
    return r < 0 ? -1 : 0;
}

int blk_write_on(int d, uint32_t lba, uint32_t count, const void *buf)
{
    struct kmutex *m = lock_of(d);
    uint8_t *bounce = bounce_of(d);
    kmutex_lock(m);
    int r = 0;
    if (!far(d, buf, count)) {
        r = write_near(d, lba, count, buf);
    } else {
        const uint8_t *p = buf;
        for (uint32_t done = 0; done < count && r == 0; ) {
            uint32_t n = count - done < BOUNCE_SECTORS
                             ? count - done : (uint32_t)BOUNCE_SECTORS;
            memcpy(bounce, p + done * ATA_SECTOR_SIZE, n * ATA_SECTOR_SIZE);
            r = write_near(d, lba + done, n, bounce);
            done += n;
        }
    }
    kmutex_unlock(m);
    return r < 0 ? -1 : 0;
}

int blk_read(uint32_t lba, uint32_t count, void *buf)
{
    return blk_read_on(cur, lba, count, buf);
}

int blk_write(uint32_t lba, uint32_t count, const void *buf)
{
    return blk_write_on(cur, lba, count, buf);
}

/* A disk's own write cache onto its medium. ATA PIO flushes after
   every sector already; the others are asked now. */
int blk_flush_on(int d)
{
    struct kmutex *m = lock_of(d);
    kmutex_lock(m);
    int r;
    if (d < 0 || d >= ndevs || devs[d].gone) {
        r = -1;
    } else {
        point(d);
        devs[d].flushes++;
        if (devs[d].kind == BLK_NVME)
            r = nvme_flush();
        else if (devs[d].kind == BLK_AHCI)
            r = ahci_flush();
        else if (devs[d].kind == BLK_USB)
            r = usbmass_flush(devs[d].unit);
        else if (devs[d].kind == BLK_SD)
            r = sdcard_flush(devs[d].unit);
        else
            r = ata_flush();
    }
    kmutex_unlock(m);
    return r;
}

int blk_flush(void)
{
    return blk_flush_on(cur);
}

/* Nothing past the device's end, whoever asks: what lies past it is
   not this disk's, and a controller that does not check (an old ATA
   one, a cheap USB bridge) would wrap or write somewhere else */
static int in_device(int d, uint32_t lba, uint32_t count)
{
    uint32_t n = devs[d].sectors;
    return n && lba < n && count <= n - lba;
}

/* An ATA sector that failed is asked for twice more: a drive still
   busy with the last flush, or a bus that hiccupped, answers the second
   time - and a sector written again is the same sector */
static int ata_sector(uint32_t lba, void *buf, int write)
{
    for (int tries = 0; tries < 3; tries++)
        if ((write ? ata_write_sector(lba, buf) : ata_read_sector(lba, buf))
            == 0)
            return 0;
    return -1;
}

/* A USB disk is given 64 KiB a command at most - what the FAT writer's
   runs have always sent it (kernel/fat.c). The protocol allows more,
   but not every stick takes it: Linux's usb-storage stops at 120 KiB
   for the same reason. */
#define USB_PIECE 128

static int usb_pieces(int unit, uint32_t lba, uint32_t count, uint8_t *p,
                      int write)
{
    while (count) {
        uint32_t n = count < USB_PIECE ? count : USB_PIECE;
        if ((write ? usbmass_write(unit, lba, n, p)
                   : usbmass_read(unit, lba, n, p)) < 0)
            return -1;
        lba += n;
        count -= n;
        p += n * ATA_SECTOR_SIZE;
    }
    return 0;
}

/* Under the disk's lock (lock_of), both */
static int read_near(int d, uint32_t lba, uint32_t count, void *buf)
{
    if (d < 0 || d >= ndevs || devs[d].gone || !in_device(d, lba, count))
        return -1;
    point(d);
    __atomic_fetch_add(&sectors_read, count, __ATOMIC_RELAXED);
    if (devs[d].kind == BLK_NVME)
        return nvme_read(lba, count, buf);
    if (devs[d].kind == BLK_AHCI)
        return ahci_read(lba, count, buf);
    if (devs[d].kind == BLK_USB)
        return usb_pieces(devs[d].unit, lba, count, buf, 0);
    if (devs[d].kind == BLK_SD)
        return sdcard_read(devs[d].unit, lba, count, buf);
    uint8_t *p = buf;
    for (uint32_t i = 0; i < count; i++)
        if (ata_sector(lba + i, p + i * ATA_SECTOR_SIZE, 0) < 0)
            return -1;
    return 0;
}

static int write_near(int d, uint32_t lba, uint32_t count, const void *buf)
{
    if (d < 0 || d >= ndevs || devs[d].gone || !in_device(d, lba, count))
        return -1;
    point(d);
    devs[d].written += count;
    devs[d].writes++;
    __atomic_fetch_add(&sectors_written, count, __ATOMIC_RELAXED);
    if (devs[d].kind == BLK_NVME)
        return nvme_write(lba, count, buf);
    if (devs[d].kind == BLK_AHCI)
        return ahci_write(lba, count, buf);
    if (devs[d].kind == BLK_USB)
        return usb_pieces(devs[d].unit, lba, count, (uint8_t *)buf, 1);
    if (devs[d].kind == BLK_SD)
        return sdcard_write(devs[d].unit, lba, count, buf);
    const uint8_t *p = buf;
    for (uint32_t i = 0; i < count; i++)
        if (ata_sector(lba + i, (void *)(p + i * ATA_SECTOR_SIZE), 1) < 0)
            return -1;
    return 0;
}

/* --- Memory for sectors ------------------------------------------------ */

#define FRAME 4096u
#define LINE  65536u               /* what a transfer may not cross */

void *blk_memory(uint32_t bytes)
{
    uint32_t len = (bytes + FRAME - 1) & ~(FRAME - 1);
    uint32_t align = len < LINE ? FRAME : LINE;
    /* Somewhere in this much there is an aligned piece */
    uint32_t whole = len + align - FRAME;
    uint32_t at = pmm_alloc_contiguous(whole / FRAME);

    if (!at) {
        printk("[blk] no %u KiB of memory in one piece for a volume\n",
               whole / 1024);
        return 0;
    }
    uint32_t from = (at + align - 1) & ~(align - 1);
    for (uint32_t f = at; f < at + whole; f += FRAME)
        if (f < from || f >= from + len)
            pmm_free_frame(f);
    memset((void *)(uintptr_t)from, 0, len);
    return (void *)(uintptr_t)from;
}

void blk_memory_back(void *p, uint32_t bytes)
{
    uint32_t from = (uint32_t)(uintptr_t)p;

    for (uint32_t f = from; f < from + bytes; f += FRAME)
        pmm_free_frame(f);
}
