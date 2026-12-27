/* Installing ThreadOS onto the machine's own disk
 *
 * On a UEFI machine installing is smaller than the word suggests:
 * three files written onto the EFI partition that is already there.
 * The firmware looks for a loader on that partition and starts it -
 * that is the whole mechanism. So nothing here creates a partition,
 * nothing touches the table, and nothing removes or moves a single
 * file belonging to the system that already lives on this disk.
 *
 * Where the three files come from is the part worth explaining. The
 * kernel running at this moment is loaded segments, not the file it
 * came from, and the file is what has to be written. So the loader
 * hands all three over as Multiboot 2 modules: the initrd as it always
 * did, and the kernel image and the loader itself by name. A system
 * started some other way - QEMU with -kernel, or GRUB from a disc
 * that was not made for this - has nothing to install and says so
 * rather than writing something approximate.
 *
 * Two paths are written. \EFI\ThreadOS is ours and is always written.
 * \EFI\BOOT\BOOTX64.EFI - the name firmware falls back to when nothing
 * else is arranged - is written ONLY IF IT IS NOT THERE. On a machine
 * that has one, it belongs to whoever boots that machine today, and
 * taking it would mean installing over them rather than beside them.
 * Then the firmware's own boot menu is the way in, and saying that is
 * better than a machine that quietly stops booting what it used to.
 */

#include "include/install.h"
#include "include/fat.h"
#include "include/part.h"
#include "include/blk.h"
#include "include/swap.h"
#include "include/mb2.h"
#include "include/initrd.h"
#include "include/printk.h"
#include "include/string.h"
#include "include/desktop.h"
#include "include/gpt.h"
#include "include/fs.h"
#include "include/tfs4.h"
#include "include/efirt.h"
#include "include/pmm.h"
#include "include/task.h"

#include "../kernel64/paging64.h"
#define IDENTITY_TOP() paging64_identity_top()

#define DIR_OURS     "/EFI/ThreadOS"
#define PATH_LOADER  "/EFI/ThreadOS/BOOTX64.EFI"
#define PATH_KERNEL  "/EFI/ThreadOS/threados64.bin"
#define PATH_INITRD  "/EFI/ThreadOS/initrd64.img"
#define DIR_APPS     "/EFI/ThreadOS/apps"
#define DIR_FALLBACK "/EFI/BOOT"
#define PATH_FALLBACK "/EFI/BOOT/BOOTX64.EFI"
#define DIR_UPDATE_BACKUP "/EFI/ThreadOS/previous"
#define PATH_BACKUP_KERNEL DIR_UPDATE_BACKUP "/threados64.bin"
#define PATH_BACKUP_INITRD DIR_UPDATE_BACKUP "/initrd64.img"
#define PATH_BACKUP_LOADER DIR_UPDATE_BACKUP "/BOOTX64.EFI"
#define PATH_BACKUP_FALLBACK DIR_UPDATE_BACKUP "/fallback.EFI"
#define PATH_BACKUP_READY DIR_UPDATE_BACKUP "/ready"
#define PATH_UPDATE_PENDING DIR_UPDATE_BACKUP "/pending"

static int update_allowed;
static int update_active;
static uint32_t update_written;

void install_set_booted_installed(int installed)
{
    update_allowed = !!installed;
}

int install_update_allowed(void)
{
    return update_allowed;
}

/* The EFI partition we make when the disk becomes ours. It holds the
   system - the loader, the kernel, the initrd - and, while an update is
   written, the previous one beside it for a rollback (user/update.c):
   twice the system, which with the web engine's libraries is past 60 MB
   and growing. At 128 MiB the next update could not keep its copy and
   refused; 256 has room for both and for the system to grow, and is
   still FAT32 comfortably (more than 65524 clusters). */
#define ESP_MIB 256

/* The same, when application packages (.tapp - Weft, the web engine's
   browser, is 180 MB) go onto the disk as well. They are not part of
   what an update keeps a copy of, so they need room once and room to
   grow: a FAT32 of 1 GiB holds the system twice and Weft several times
   over. A disk too small for that, and our partition's 64 MiB behind
   it, gets the smaller partition and the system without them. */
#define ESP_MIB_APPS 1024

static struct {
    int ready;
    int was;                     /* the disk in use before we looked */
    int owner;                   /* the program that looked, and may step */
    struct install_info info;
    const uint8_t *loader;
    const uint8_t *kernel;
    const uint8_t *initrd;
    uint32_t esp_mib;            /* the EFI partition to make (whole disk) */
    int entry;                   /* the boot entry made, or -1 */
} plan;

/* A module the loader named, checked against the memory this kernel
   can actually reach. A module above that line is not a module we can
   read, and reading it anyway is a page fault in the middle of writing
   to somebody's disk. */
static const uint8_t *module_at(const char *name, uint32_t *size)
{
    uint32_t start = 0, len = 0;
    if (!mb2_module(name, &start, &len) || !len)
        return 0;
    if ((uint64_t)start + len > (uint64_t)IDENTITY_TOP())
        return 0;
    *size = len;
    return (const uint8_t *)(uintptr_t)start;
}

static void say(char *dst, const char *src, int max)
{
    int i = 0;
    while (src[i] && i < max - 1) {
        dst[i] = src[i];
        i++;
    }
    dst[i] = '\0';
}

/* Looking is over: the FAT the looking may have mounted is let go and
   the machine is pointed back at the disk it was using. Both matter -
   a mounted volume on a disk nobody is looking at any more is a
   driver holding a sector cache from somewhere else. */
static void done_looking(void)
{
    fat_umount();
    if (plan.was >= 0 && blk_current() != plan.was)
        blk_use(plan.was);
}

static int no(struct install_info *out, uint32_t why)
{
    plan.ready = 0;
    plan.info.problem = why;
    plan.info.ok = 0;
    done_looking();
    if (out)
        *out = plan.info;
    return 0;
}

/* Whether \EFI\BOOT\BOOTX64.EFI is threadboot - ours, from an earlier
   installation - rather than somebody else's loader. Then installing
   again replaces it like the rest of our files: a machine whose first
   ThreadOS loader could not start it (one that fell over 8 GiB of RAM)
   is fixed by installing again, not stuck with the old loader under
   the one name its firmware boots. Recognised by what it prints first,
   as UTF-16, the way UEFI programs keep their strings. */
static int fallback_is_ours(uint32_t size)
{
    static const char mark[] = "threadboot: ThreadOS";
    static uint8_t chunk[4096 + 64];
    const uint32_t n = sizeof(mark) - 1;
    uint32_t keep = 0;

    if (size > 1024 * 1024)
        return 0;                    /* far bigger than ours ever was */
    for (uint32_t off = 0; off < size; ) {
        int got = fat_read(PATH_FALLBACK, off, chunk + keep, 4096);
        if (got <= 0)
            return 0;
        uint32_t len = keep + (uint32_t)got;
        for (uint32_t i = 0; i + 2 * n <= len; i++) {
            uint32_t k = 0;
            while (k < n && chunk[i + 2 * k] == (uint8_t)mark[k] &&
                   chunk[i + 2 * k + 1] == 0)
                k++;
            if (k == n)
                return 1;
        }
        /* the mark may straddle two pieces */
        keep = len < 2 * n ? len : 2 * n;
        for (uint32_t i = 0; i < keep; i++)   /* forwards: the source lies higher */
            chunk[i] = chunk[len - keep + i];
        off += (uint32_t)got;
    }
    return 0;
}


static int look(int mode, int disk, struct install_info *out)
{
    struct partition pt;
    struct fat_entry e;
    struct install_info *in = &plan.info;

    memset(&plan, 0, sizeof(plan));
    /* Before anything can say no: a look that ends early puts back
       what this says, and 0 would be the first disk, not the one in
       use */
    plan.was = blk_current();
    /* The plan is the looker's. Looking is anybody's, but a look by
       some other program while an installer is between two steps
       would hand that installer a plan nobody confirmed - another
       disk, or the whole of one - and the steps that follow would
       carry it out. The looker is a program, not a thread of it: the
       installer steps from a thread of its own while the window's
       thread draws. */
    plan.owner = task_current_group();
    in->problem = INST_OK;
    in->mode = (uint32_t)(mode == INST_WHOLE ? INST_WHOLE :
                          mode == INST_FRESH ? INST_FRESH : INST_ALONGSIDE);
    in->steps = in->mode == INST_WHOLE ? INST_STEPS_WHOLE :
                in->mode == INST_FRESH ? INST_STEPS_FRESH : INST_STEPS;

    if (!blk_present())
        return no(out, INST_NO_DISK);

    /* Which disk this is about. Reading another one's table means
       pointing the block layer at it, because everything below -
       part.c, fat.c - reads the disk in use. But LOOKING MUST CHANGE
       NOTHING, and leaving the machine pointed at a disk somebody
       merely asked about would leave its filesystem reading a disk it
       was never mounted from. So the disk in use is put back before
       this returns, and install_step() points at the chosen one again
       when the time comes to write. */
    if (disk >= 0 && blk_use(disk) < 0)
        return no(out, INST_NO_DISK);
    in->disk = (uint32_t)blk_current();
    in->disks = (uint32_t)blk_count();
    /* The card reader is looked into once the system runs
       (kernel/include/sdcard.h), so a system on a card would come up
       without the disk it is on */
    if (blk_is_card(blk_current())) {
        say(in->disk_name, blk_name(), INST_NAME);
        in->disk_mib = blk_sectors() / 2048;
        return no(out, INST_CARD);
    }

    /* What we would write. If the machine was not started by a loader
       that hands these over, there is nothing to install and no
       reason to look at the disk at all. */
    plan.loader = module_at("loader", &in->loader_size);
    plan.kernel = module_at("the kernel", &in->kernel_size);
    plan.initrd = initrd_image(&in->initrd_size);
    if (!plan.loader || !plan.kernel || !plan.initrd || !in->initrd_size)
        return no(out, INST_NO_FILES);
    /* The packages the loader brought are welcome but not needed:
       without them the system is whole, and the desktop's own browser
       stands in for Weft. So they never make the answer no - they are
       only left out, all of them, where they do not fit, and the plan
       says so. */
    in->apps_size = 0;
    for (int i = 0; i < package_count(); i++)
        in->apps_size += package_at(i)->size;

    say(in->disk_name, blk_name(), INST_NAME);
    in->disk_mib = blk_sectors() / 2048;
    /* Whether taking the whole disk is even possible is worth saying
       on every screen, including the ones that are about the other
       way: a person told "there is no EFI partition here" wants to
       know in the same breath whether there is another way at all. */
    in->can_wipe = in->disk_mib >= GPT_MIN_MIB;

    int np = part_scan();
    in->parts = np > 0 ? (uint32_t)np : 0;
    for (int i = 0; i < np && in->listed < INST_PARTS; i++) {
        if (!part_get(i, &pt))
            break;
        struct install_part *p = &in->part[in->listed++];
        p->start_mib = (uint32_t)(pt.start / 2048);
        p->size_mib = (uint32_t)(pt.sectors / 2048);
        say(p->kind, pt.kind, INST_NAME);
        say(p->label, pt.label, INST_NAME);
    }
    /* Ours from an earlier installation: the first partition of
       ThreadOS's GPT type - the one fs_init would mount, and so the
       one whose accounts the installed system would start with */
    for (int i = 0; i < np; i++) {
        if (!part_get(i, &pt))
            break;
        if (!strcmp(pt.kind, "ThreadOS")) {
            in->ours_index = (uint32_t)(i + 1);
            in->ours_mib = (uint32_t)(pt.sectors / 2048);
            break;
        }
    }

    if (in->mode == INST_WHOLE) {
        /* Nothing to look at on the disk: what matters is whether
           what we are about to make FITS. Everything that is there
           now is going away, so its shape is not a question. */
        if (!in->can_wipe)
            return no(out, INST_TOO_SMALL);
        in->esp_index = 1;
        in->esp_lba = 2048;
        say(in->kind, "FAT32", 8);
        say(in->label, "EFI", INST_NAME);
        in->apps = in->apps_size && in->disk_mib >= ESP_MIB_APPS + 64;
        plan.esp_mib = in->apps ? ESP_MIB_APPS : ESP_MIB;
        in->free_kib = plan.esp_mib * 1024;
        in->fallback_free = 1;         /* a fresh partition has nobody in it */
        in->need_kib = (in->loader_size + in->kernel_size + in->initrd_size
                        + in->loader_size) / 1024 + 4
                       + (in->apps ? in->apps_size / 1024 + 1 : 0);
        in->ok = 1;
        plan.ready = 1;
        done_looking();
        if (out)
            *out = *in;
        return 1;
    }

    if (np <= 0)
        return no(out, INST_NO_TABLE);

    for (int i = 0; i < np; i++) {
        if (!part_get(i, &pt))
            break;
        if (!strcmp(pt.kind, "EFI (ESP)")) {
            in->esp_index = (uint32_t)(i + 1);
            in->esp_lba = (uint32_t)pt.start;
            break;
        }
    }
    if (!in->esp_index)
        return no(out, INST_NO_ESP);
    if (!fat_mount(in->esp_lba))
        return no(out, INST_NOT_FAT);

    say(in->kind, fat_kind(), 8);
    say(in->label, fat_label(), INST_NAME);
    in->free_kib = fat_free_kib();
    in->fallback_free = !fat_stat(PATH_FALLBACK, &e) ||
                        fallback_is_ours(e.size);
    in->need_kib = (in->loader_size + in->kernel_size + in->initrd_size
                    + (in->fallback_free ? in->loader_size : 0)) / 1024 + 4;
    if (in->free_kib < in->need_kib)
        return no(out, INST_NO_ROOM);
    if (in->mode == INST_FRESH && !in->ours_index)
        return no(out, INST_NO_OURS);
    /* The image only where it leaves the partition room to breathe:
       an update writes the system a second time beside the first
       (install_update_file), and a partition the image filled to the
       brim would turn the next update away. */
    if (in->apps_size &&
        in->free_kib >= 2 * in->need_kib + in->apps_size / 1024 + 1) {
        in->apps = 1;
        in->need_kib += in->apps_size / 1024 + 1;
    }

    in->ok = 1;
    plan.ready = 1;
    done_looking();
    if (out)
        *out = *in;
    return 1;
}

/* The steps, in the order they happen. Taking the whole disk adds
   three in front - a table, a filesystem on the EFI partition and one
   on ours - and after those it is the same work. The last step is the
   only one that may decline to do anything. */
const char *install_step_name(int n)
{
    if (plan.info.mode == INST_WHOLE) {
        switch (n) {
        case 0: return "partition table (GPT)";
        case 1: return "EFI partition (FAT32)";
        case 2: return "ThreadOS partition (TFS4)";
        default: n -= 3; break;
        }
    }
    if (plan.info.mode == INST_FRESH) {
        if (n == 0)
            return "ThreadOS partition (TFS4), emptied";
        n -= 1;
    }
    switch (n) {
    case 0: return DIR_OURS;
    case 1: return PATH_LOADER;
    case 2: return PATH_KERNEL;
    case 3: return PATH_INITRD;
    case 4: return DIR_APPS;
    case 5: return PATH_FALLBACK;
    case 6: return "boot menu entry (UEFI)";
    default: return "?";
    }
}

/* How far the format of ThreadOS's partition is, for the window that
   runs the step (install_progress): on a laptop's disk it is minutes
   of the one step, and 'writing' alone does not say whether anything
   is moving. Set from the format, read from another of the installer's
   threads; a pair read half old shows a moment's wrong number, not a
   wrong disk. */
static volatile uint32_t part_done, part_total;

static void formatting(uint32_t done, uint32_t total)
{
    part_total = total;
    part_done = done;
}

int install_progress(void)
{
    uint32_t total = part_total, done = part_done;
    if (!total)
        return -1;
    return (int)((uint64_t)(done < total ? done : total) * 1000 / total);
}

/* The three that only the whole-disk way takes. Each of them is
   final, and each of them has to leave the disk in a state the next
   one can read - so the table is re-read after it is written rather
   than assumed. */
static int step_wipe(int n)
{
    struct partition pt;

    switch (n) {
    case 0:
        /* the live system may be running on this very disk (a blank
           one it formatted when it started): its swap file's pages
           come back into memory - or, when they do not fit, nothing is
           written at all - and the file system writes back what it has
           now, and nothing after, or the table goes under it */
        if (swap_let_go(blk_current(), 0, blk_sectors()) < 0)
            return INST_SWAP_FULL;
        fs_let_go(blk_current());
        return gpt_make(plan.esp_mib) < 0 ? -1 : 0;
    case 1: {
        int np = part_scan();
        if (np < 2 || !part_get(0, &pt))
            return -1;
        if (fat_mkfs((uint32_t)pt.start, (uint32_t)pt.sectors, "EFI") < 0)
            return -1;
        plan.info.esp_lba = (uint32_t)pt.start;
        return fat_mount((uint32_t)pt.start) ? 0 : -1;
    }
    case 2: {
        /* The system's own partition. Not needed to boot - the loader
           reads everything it needs off the EFI partition - but a
           machine that installs itself and then has nowhere to keep a
           file is only half installed. */
        part_done = 0;
        part_total = 0;
        tfs4_format_progress = formatting;
        int ok = fs_format_now(2);
        tfs4_format_progress = 0;
        part_total = 0;
        return ok ? 0 : -1;
    }
    default:
        return -1;
    }
}

/* Starting afresh: ThreadOS's own partition formatted where it lies -
   the same format as the whole disk's, on the partition the look found,
   and nothing around it. In front of the files, as the whole disk's
   steps are: a machine stopped between the two has an empty partition
   and the system that was there, which starts at the Welcome as well. */
static int step_empty(void)
{
    part_done = 0;
    part_total = 0;
    tfs4_format_progress = formatting;
    int ok = fs_format_now((int)plan.info.ours_index);
    tfs4_format_progress = 0;
    part_total = 0;
    return ok ? 0 : -1;
}

/* The firmware's boot menu: an entry "ThreadOS" for our loader,
   through the UEFI runtime services (kernel64/efirt.c). Taking the
   whole disk puts it first - nothing else is left to boot; installing
   beside another system puts it last, so the machine goes on starting
   what it did and ThreadOS is one choice in its menu (F12, mostly).
   1 = nothing could be done here: a start through a BIOS, or firmware
   that refused - the files are written all the same, and the disc's
   menu can still add the entry. */
static int step_boot_entry(void)
{
    plan.entry = -1;
    struct partition pt;
    int idx = plan.info.mode == INST_WHOLE ? 0 : (int)plan.info.esp_index - 1;
    if (!efirt_available()) {
        printk("install: no UEFI runtime services to add a boot entry with\n");
        return 1;
    }
    if (part_scan() <= idx || !part_get(idx, &pt) || !pt.slot) {
        printk("install: the EFI partition is not in a GPT table\n");
        return 1;
    }
    struct efirt_partition ep;
    ep.number = pt.slot;
    ep.start = pt.start;
    ep.sectors = pt.sectors;
    memcpy(ep.guid, pt.guid, 16);
    unsigned num;
    if (efirt_add_boot_entry("ThreadOS", &ep, PATH_LOADER,
                             plan.info.mode == INST_WHOLE, &num) < 0) {
        printk("install: the firmware did not take the boot entry\n");
        return 1;
    }
    plan.entry = (int)num;
    return 0;
}

static int one_step(int n)
{
    if (plan.info.mode == INST_WHOLE) {
        if (n < 3)
            return step_wipe(n);
        n -= 3;
    }
    if (plan.info.mode == INST_FRESH) {
        if (n == 0)
            return step_empty();
        n -= 1;
    }
    /* The EFI partition, mounted again: each step lets it go, as
       looking does, so that nothing is left holding a volume on a disk
       the machine does not run from. Mounted whatever is mounted now:
       a volume there is somebody else's, mounted between two steps
       (Mend's stick, the running system's own EFI partition for a
       package), and the files are not for it. */
    if (!fat_mount(plan.info.esp_lba))
        return -1;
    switch (n) {
    case 0:
        return fat_mkdir(DIR_OURS) < 0 ? -1 : 0;
    case 1:
        return fat_write_file(PATH_LOADER, plan.loader,
                              plan.info.loader_size) < 0 ? -1 : 0;
    case 2:
        return fat_write_file(PATH_KERNEL, plan.kernel,
                              plan.info.kernel_size) < 0 ? -1 : 0;
    case 3:
        return fat_write_file(PATH_INITRD, plan.initrd,
                              plan.info.initrd_size) < 0 ? -1 : 0;
    case 4: {
        /* 1, "nothing to do", when no package was brought or they do
           not fit: the system is whole without them. Each goes in as
           <id>.tapp, where the loader looks for packages. */
        if (!plan.info.apps)
            return 1;
        if (fat_mkdir(DIR_APPS) < 0)
            return -1;
        for (int i = 0; i < package_count(); i++) {
            const struct package *p = package_at(i);
            char path[sizeof(DIR_APPS) + sizeof(p->id) + 8];
            int at = 0;
            for (const char *c = DIR_APPS "/"; *c; c++)
                path[at++] = *c;
            for (const char *c = p->id; *c; c++)
                path[at++] = *c;
            for (const char *c = ".tapp"; *c; c++)
                path[at++] = *c;
            path[at] = 0;
            if (fat_write_file(path, p->base, p->size) < 0)
                return -1;
        }
        return 0;
    }
    case 5:
        /* The name the firmware falls back to. On a machine that has
           one already it belongs to whoever boots that machine today,
           and 1 means "there was nothing here for us to do" - which is
           not a failure and must not be reported as one. */
        if (!plan.info.fallback_free)
            return 1;
        if (fat_mkdir(DIR_FALLBACK) < 0)
            return -1;
        return fat_write_file(PATH_FALLBACK, plan.loader,
                              plan.info.loader_size) < 0 ? -1 : 0;
    case 6:
        return step_boot_entry();
    default:
        return -1;
    }
}

/* A look makes a new plan, and a step works on the one there is: each
   holds the volume for the whole of it (fat_hold), so a look by some
   other program while a step waits for a stick comes after the step,
   not in the middle of it - the plan, the volume and the disk pointed
   at are not changed from under the step. */
int install_look(int mode, int disk, struct install_info *out)
{
    fat_hold();
    int can = look(mode, disk, out);
    fat_let_go();
    return can;
}

static int step(int n)
{
    if (!plan.ready || task_current_group() != plan.owner)
        return -1;
    /* Back onto the disk the plan is about. Looking put the machine
       back where it was; writing is the moment that is undone. */
    if (blk_current() != (int)plan.info.disk &&
        blk_use((int)plan.info.disk) < 0)
        return -1;
    int rc = one_step(n);
    /* Taking the whole disk, or ThreadOS's partition afresh, moves the
       system's own files onto it, and from then on that disk is the
       one the machine runs from */
    if (rc == 0 && ((plan.info.mode == INST_WHOLE && n == 2) ||
                    (plan.info.mode == INST_FRESH && n == 0)))
        plan.was = (int)plan.info.disk;
    /* And back again, after every step, whatever came of it. Left
       pointed at the disk just installed onto, the machine would have
       'format' and every other command that means "the disk in use"
       take somebody else's disk - a Windows one, beside which ThreadOS
       was put - for its own. */
    done_looking();
    return rc;
}

int install_step(int n)
{
    fat_hold();
    int rc = step(n);
    fat_let_go();
    return rc;
}

/* --- and the same thing said out loud, for the shells -------------- */

static void complain(uint32_t why, const struct install_info *in)
{
    switch (why) {
    case INST_NO_DISK:
        printk("install: there is no disk\n");
        break;
    case INST_CARD:
        printk("install: this is an SD card, and ThreadOS does not start "
               "from one.\n");
        break;
    case INST_NO_FILES:
        printk("install: this system has nothing to install itself from.\n");
        printk("         The boot loader has to hand over the kernel image and "
               "itself\n");
        printk("         as modules - threadboot does that (booting through "
               "UEFI off a stick).\n");
        break;
    case INST_NO_TABLE:
        printk("install: the disk has no partition table, so it has no "
               "EFI partition either.\n");
        break;
    case INST_NO_ESP:
        printk("install: I found no EFI partition (%u partitions on the "
               "disk).\n", in->parts);
        break;
    case INST_NOT_FAT:
        printk("install: partition %u is not a FAT - and an EFI partition "
               "has to be one.\n", in->esp_index);
        break;
    case INST_NO_ROOM:
        printk("install: the EFI partition has %u KiB free, and it needs "
               "about %u KiB.\n", in->free_kib, in->need_kib);
        break;
    case INST_TOO_SMALL:
        printk("install: this disk has %u MiB - too little for a partition "
               "table of our own.\n", in->disk_mib);
        break;
    case INST_NO_OURS:
        printk("install: there is no ThreadOS partition on this disk to "
               "start afresh.\n");
        printk("         'install text' puts ThreadOS beside what is "
               "there; 'install text whole'\n");
        printk("         gives it the whole disk.\n");
        break;
    default:
        printk("install: I do not know what is wrong\n");
        break;
    }
}

int install_plan(int mode, int disk)
{
    struct install_info in;

    if (!install_look(mode, disk, &in)) {
        complain(in.problem, &in);
        return 0;
    }

    printk("Disk %u of %u: %s, %u MiB\n", in.disk + 1, in.disks,
           in.disk_name, in.disk_mib);
    if (in.mode == INST_WHOLE) {
        printk("\nTHIS WHOLE DISK WILL BE ThreadOS. It will lose "
               "EVERYTHING:\n");
        printk("  partition table, %u partitions and everything that is on "
               "them.\n", in.parts);
        printk("I will make: a GPT, an EFI partition of %u MiB (FAT32) and "
               "a ThreadOS\n        partition (TFS4) on the rest of the disk.\n",
               in.free_kib / 1024);
    }
    else
        printk("EFI partition: number %u, sector %u, %s%s%s, free %u KiB\n",
               in.esp_index, in.esp_lba, in.kind, in.label[0] ? ", " : "",
               in.label, in.free_kib);
    if (in.mode == INST_FRESH)
        printk("\nTHE ThreadOS PARTITION (number %u, %u MiB) WILL BE "
               "EMPTIED:\n  its accounts, its settings and every file on "
               "it are erased,\n  and ThreadOS starts at its Welcome again.\n",
               in.ours_index, in.ours_mib);
    printk("\nI will write:\n");
    printk("  %s  %u B\n", PATH_LOADER, in.loader_size);
    printk("  %s  %u B\n", PATH_KERNEL, in.kernel_size);
    printk("  %s  %u B\n", PATH_INITRD, in.initrd_size);
    for (int i = 0; i < package_count(); i++)
        printk("  %s/%s.tapp  %u B%s\n", DIR_APPS, package_at(i)->id,
               package_at(i)->size, in.apps ? "" : "  DOES NOT FIT");
    if (in.apps_size && !in.apps)
        printk("      %s; the system goes on without its packages\n",
               in.mode == INST_WHOLE
                   ? "the disk is too small for an EFI partition to hold them"
                   : "the EFI partition has too little room for them");
    if (in.fallback_free)
        printk("  %s  %u B  (not there - the machine will boot on its own)\n",
               PATH_FALLBACK, in.loader_size);
    else
        printk("  %s IS TAKEN ALREADY - I am not touching it.\n", PATH_FALLBACK);

    if (in.mode != INST_WHOLE)
        printk("\nI do NOT touch: the partition table, %spartitions or "
               "any file\nthat is on the EFI partition already.\n",
               in.mode == INST_FRESH ? "the other " : "other ");
    if (!in.fallback_free)
        printk("To start ThreadOS you will have to add an entry to the "
               "firmware's boot menu\nand point it at %s -\n"
               "or start this disc again and choose \"Add the installed "
               "ThreadOS\nto this computer's boot menu\".\n", PATH_LOADER);
    return 1;
}

int install_do(void)
{
    for (int n = 0; n < (int)plan.info.steps; n++) {
        int rc = install_step(n);
        if (rc == INST_SWAP_FULL) {
            printk("install: programs' memory lies in the swap file on this "
                   "disk, and it does not\n         fit back into RAM - "
                   "close a program or two and try again.\n"
                   "         The disk is as it was: nothing was written.\n");
            return -1;
        }
        if (rc < 0) {
            printk("install: I cannot write %s\n", install_step_name(n));
            return -1;
        }
        if (rc == 0)
            printk("  %s - done\n", install_step_name(n));
    }
    if (plan.entry >= 0) {
        static const char hex[] = "0123456789ABCDEF";
        char num[5];
        for (int i = 0; i < 4; i++)
            num[i] = hex[(plan.entry >> (12 - 4 * i)) & 0xF];
        num[4] = '\0';
        printk("\nDone. ThreadOS is in this machine's boot menu as Boot%s%s.\n",
               num, plan.info.mode == INST_WHOLE ? ", first"
                   : " (last - choose it from the firmware's boot menu)");
    }
    else if (plan.info.fallback_free)
        printk("\nDone. This machine will boot ThreadOS off the disk.\n");
    else
        printk("\nDone. The files are on the EFI partition; %s stayed somebody else's,\n"
               "so add an entry in the firmware pointing at %s -\n"
               "or start the ThreadOS disc again and choose \"Add the installed "
               "ThreadOS\nto this computer's boot menu\".\n",
               PATH_FALLBACK, PATH_LOADER);
    return 0;
}

/* --- Updating an installed system ------------------------------------
 *
 * A new kernel, initrd or loader, already downloaded and checked by
 * the 'update' program (user/update.c - the signature is its business,
 * and the kernel only lets an admin call this), written over the
 * installed ones on the EFI partition of the disk the system runs
 * from. The loader reads them from there at the next start; nothing
 * else changes. Before the first write, a previous copy is kept so an
 * interrupted update can be rolled back. When
 * \EFI\BOOT\BOOTX64.EFI is ours too, that loader is backed up and
 * updated as well.
 *
 * The write returns -3 when this disk has no installed ThreadOS,
 * -4 when booted from another system, -5 when no backup could be made,
 * and -6 when an earlier update still needs rollback. */
static int update_mount_esp(void)
{
    struct partition pt;
    int np = part_scan();
    for (int i = 0; i < np; i++)
        if (part_get(i, &pt) && !strcmp(pt.kind, "EFI (ESP)"))
            return fat_mount((uint32_t)pt.start);
    return 0;
}

static int update_backup_marker(void)
{
    struct fat_entry e;
    char marker[40];
    static const char no_fallback[] = "TOSROLL1\nfallback=0\n";
    static const char with_fallback[] = "TOSROLL1\nfallback=1\n";

    if (!fat_stat(PATH_BACKUP_READY, &e) || e.is_dir ||
        e.size >= sizeof(marker))
        return -1;
    int n = fat_read(PATH_BACKUP_READY, 0, marker, e.size);
    if (n != (int)e.size)
        return -1;
    marker[n] = '\0';
    if (!strcmp(marker, no_fallback))
        return 0;
    if (!strcmp(marker, with_fallback))
        return 1;
    return -1;
}

static int save_previous_system(void)
{
    static const char pending[] = "TOSUPDATE1\n";
    static const char no_fallback[] = "TOSROLL1\nfallback=0\n";
    static const char with_fallback[] = "TOSROLL1\nfallback=1\n";
    struct fat_entry e;
    int fallback = 0;

    if (fat_stat(PATH_UPDATE_PENDING, &e))
        return -2;
    if (fat_mkdir(DIR_UPDATE_BACKUP) < 0)
        return -1;
    if (fat_stat(PATH_BACKUP_READY, &e) &&
        fat_unlink(PATH_BACKUP_READY) < 0)
        return -1;

    if (!fat_stat(PATH_KERNEL, &e) || e.is_dir ||
        !fat_stat(PATH_INITRD, &e) || e.is_dir ||
        !fat_stat(PATH_LOADER, &e) || e.is_dir)
        return -1;

    if (fat_copy_file(PATH_KERNEL, PATH_BACKUP_KERNEL) < 0 ||
        fat_copy_file(PATH_INITRD, PATH_BACKUP_INITRD) < 0 ||
        fat_copy_file(PATH_LOADER, PATH_BACKUP_LOADER) < 0)
        return -1;

    if (fat_stat(PATH_FALLBACK, &e) && !e.is_dir &&
        fallback_is_ours(e.size)) {
        if (fat_copy_file(PATH_FALLBACK, PATH_BACKUP_FALLBACK) < 0)
            return -1;
        fallback = 1;
    }

    const char *marker = fallback ? with_fallback : no_fallback;
    uint32_t marker_len = fallback ? sizeof(with_fallback) - 1
                                  : sizeof(no_fallback) - 1;
    if (fat_write_file(PATH_BACKUP_READY, marker, marker_len) < 0 ||
        fat_write_file(PATH_UPDATE_PENDING, pending, sizeof(pending) - 1) < 0)
        return -1;

    update_written = 0;
    update_active = 1;
    return 0;
}

static int update_file(int which, const void *data, uint32_t len)
{
    static const char *paths[3] = { PATH_KERNEL, PATH_INITRD, PATH_LOADER };
    struct fat_entry e;

    if (!update_allowed)
        return -4;
    if (which < 0 || which > 2 || !data || !len)
        return -1;
    if (!update_mount_esp())
        return -3;
    if (!fat_stat(PATH_KERNEL, &e) || e.is_dir)
        return -3;

    if (!update_active) {
        int rc = save_previous_system();
        if (rc == -2)
            return -6;
        if (rc < 0)
            return -5;
    } else if (which == 1 && update_written) {
        return -6;
    }

    if (fat_write_file(paths[which], data, len) < 0)
        return -1;
    if (which == 2 && fat_stat(PATH_FALLBACK, &e) && !e.is_dir &&
        fallback_is_ours(e.size) &&
        fat_write_file(PATH_FALLBACK, data, len) < 0)
        return -1;

    update_written |= 1u << which;
    if (update_written == 7u) {
        if (!fat_stat(PATH_UPDATE_PENDING, &e) ||
            fat_unlink(PATH_UPDATE_PENDING) < 0)
            return -1;
        update_active = 0;
    }
    return 0;
}

/* A package written onto the installed system while it runs (tapp
   install): where the loader will find it from the next start on, and -
   when there is room in memory for a copy and no older version of it is
   running - taken at once. Whether it is signed is the caller's
   business (user/tapp.c checks, then asks); this is where it goes. */
static int package(const void *data, uint32_t len)
{
    struct package p;
    struct fat_entry e;

    if (!update_allowed)
        return INSTPKG_NOT_INSTALLED;
    if (!data || !len || package_check(data, len, &p) < 0)
        return INSTPKG_NOT_PACKAGE;
    const struct package *running = package_find(p.id);
    if (running && running->version >= p.version)
        return INSTPKG_HAVE_IT;
    if (!update_mount_esp() || !fat_stat(PATH_KERNEL, &e) || e.is_dir)
        return INSTPKG_NOT_INSTALLED;

    char path[sizeof(DIR_APPS) + sizeof(p.id) + 8];
    int at = 0;
    for (const char *c = DIR_APPS "/"; *c; c++)
        path[at++] = *c;
    for (const char *c = p.id; *c; c++)
        path[at++] = *c;
    for (const char *c = ".tapp"; *c; c++)
        path[at++] = *c;
    path[at] = 0;
    /* Room for it, less what it replaces */
    uint32_t had = fat_stat(path, &e) && !e.is_dir ? e.size : 0;
    if (fat_free_kib() + had / 1024 < len / 1024 + 64)
        return INSTPKG_NO_ROOM;
    if (fat_mkdir(DIR_APPS) < 0 || fat_write_file(path, data, len) < 0)
        return INSTPKG_FAILED;

    /* A newer version of one that is running starts next time: its
       programs may be running now, out of the old one's memory */
    if (running)
        return INSTPKG_NEXT_START;
    uint32_t pages = (len + 4095) / 4096;
    uint32_t where = pmm_alloc_contiguous(pages);
    if (!where)
        return INSTPKG_NEXT_START;
    memcpy((void *)(uintptr_t)where, data, len);
    if (package_use((const void *)(uintptr_t)where, len) < 0) {
        for (uint32_t i = 0; i < pages; i++)
            pmm_free_frame(where + i * 4096);
        return INSTPKG_NEXT_START;
    }
    printk("[ OK ] Package %s %u installed: %s, %u KiB\n", p.id, p.version,
           p.name, len / 1024);
    return INSTPKG_NOW;
}

static int rollback(void)
{
    static const char pending[] = "TOSUPDATE1\n";
    struct fat_entry e;
    int fallback;

    if (!update_allowed)
        return -4;
    if (!update_mount_esp() ||
        !fat_stat(DIR_OURS, &e) || !e.is_dir)
        return -3;

    fallback = update_backup_marker();
    if (fallback < 0 ||
        !fat_stat(PATH_BACKUP_KERNEL, &e) || e.is_dir ||
        !fat_stat(PATH_BACKUP_INITRD, &e) || e.is_dir ||
        !fat_stat(PATH_BACKUP_LOADER, &e) || e.is_dir ||
        (fallback && (!fat_stat(PATH_BACKUP_FALLBACK, &e) || e.is_dir)))
        return -5;

    if (!fat_stat(PATH_UPDATE_PENDING, &e) &&
        fat_write_file(PATH_UPDATE_PENDING, pending, sizeof(pending) - 1) < 0)
        return -1;

    if (fat_copy_file(PATH_BACKUP_INITRD, PATH_INITRD) < 0 ||
        fat_copy_file(PATH_BACKUP_KERNEL, PATH_KERNEL) < 0 ||
        fat_copy_file(PATH_BACKUP_LOADER, PATH_LOADER) < 0 ||
        (fallback &&
         fat_copy_file(PATH_BACKUP_FALLBACK, PATH_FALLBACK) < 0))
        return -1;

    if (!fat_stat(PATH_UPDATE_PENDING, &e) ||
        fat_unlink(PATH_UPDATE_PENDING) < 0)
        return -1;
    update_active = 0;
    update_written = 0;
    return 0;
}

/* Each mounts the EFI partition of "the disk in use": with a step of
   an install waiting for a stick, that would be the stick's. They
   wait for the volume like a step does (fat_hold). */
int install_update_file(int which, const void *data, uint32_t len)
{
    fat_hold();
    int rc = update_file(which, data, len);
    fat_let_go();
    return rc;
}

int install_package(const void *data, uint32_t len)
{
    fat_hold();
    int rc = package(data, len);
    fat_let_go();
    return rc;
}

int install_update_rollback(void)
{
    fat_hold();
    int rc = rollback();
    fat_let_go();
    return rc;
}

/* --- and the way it is meant to be done ------------------------------
 *
 * A window, on a screen with nothing else on it. Installing is not one
 * task among others: while a disk is being written to, a taskbar and
 * somebody's other windows within reach are not a convenience, they
 * are a way to click something else by mistake. So the compositor is
 * started in the mode that has none of it, with the installer as the
 * only program - and the only thing the environment offers besides the
 * installer is restarting the machine.
 */
int install_graphical(void)
{
    return desktop_start_kiosk("ginstal");
}
