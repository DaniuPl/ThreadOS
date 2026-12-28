/* FAT12/16/32
 *
 * The filesystem here that is not ours. It came for the EFI system
 * partition: firmware reads FAT and reads nothing else, so a boot loader
 * anywhere else will never be started - and installing this system next
 * to another one means writing into a FAT partition that already exists,
 * already has somebody else's loader in it, and has to keep working
 * afterwards. It stayed for sticks and memory cards, which are FAT
 * because everything reads it: under /media (kernel/media.c) they are
 * folders like any other, so files on them are opened, written a piece
 * at a time, renamed and removed.
 *
 * Every write goes to all copies of the allocation table, because the
 * system that reads this volume tomorrow may read either one.
 *
 * The layout, in order: the boot sector, then the reserved sectors,
 * then N copies of the allocation table, then - only on FAT12 and
 * FAT16 - a root directory of a fixed size, and then the data. Which
 * of the three formats it is is decided by nothing written in the boot
 * sector: it is decided by the NUMBER OF CLUSTERS, counted from the
 * sizes. That is not an awkwardness someone chose; it is the only
 * thing actually true of a FAT volume, and reading the name out of the
 * string in the boot sector - which is where everybody's first bug
 * lives - gets it wrong on volumes that say "FAT16   " and are not.
 */

#include "include/fat.h"
#include "include/fs.h"
#include "include/blk.h"
#include "include/string.h"
#include "include/rtc.h"
#include "include/kmutex.h"

#define SECTOR   512
#define ENTRY    32
#define PER_SEC  (SECTOR / ENTRY)
#define DIR_MAX_ENTRIES 65536u

#define ATTR_RO     0x01
#define ATTR_LABEL  0x08
#define ATTR_DIR    0x10
#define ATTR_ARCH   0x20
#define ATTR_LFN    0x0F

/* --- The volumes worked on --------------------------------------------
 *
 * There used to be one, which was right while the one thing read was the
 * EFI partition. Copying photos from a card to a stick asks for a piece
 * of one and then a piece of the other, hundreds of times: with one
 * volume, every step wrote back and forgot everything held of the one
 * and read the other's boot sector and tables again.
 *
 * So a few are held at once, each with its own buffers, and 'v' is the
 * one the functions below work on. Which that is changes in two ways:
 * fat_mount_on, as ever, makes a volume THE mounted one until it is let
 * go of (the installer, SYS64_VOLUME, the shell's 'fat'); fat_turn_to
 * and fat_turn_back point at another for the length of one piece of work
 * and leave the mounted one mounted (kernel/media.c). One volume is
 * never held twice: two sets of the same table would undo each other's
 * writes.
 */
#define FAT_VOLS 3             /* the mounted one, and two copied between */
#define FAT_HELD 4             /* sectors of the table held for changing */
#define TAB_SECTORS 32         /* and read ahead of a walk along it */
#define DIR_HELD 128           /* directory sectors held */
#define RUN_SECTORS 128
#define FAT_NONE 0xFFFFFFFFu

struct volume {
    int type;                  /* 12, 16, 32; 0 = nothing mounted */
    uint32_t base;             /* the partition's first sector */
    uint32_t sec_per_clus;
    uint32_t nfats;
    uint32_t fat_start;        /* absolute LBA of the first copy */
    uint32_t fat_sectors;      /* sectors in ONE copy */
    uint32_t root_entries;     /* FAT12/16 */
    uint32_t root_start;       /* FAT12/16: absolute LBA of the root */
    uint32_t root_sectors;
    uint32_t root_clus;        /* FAT32 */
    uint32_t data_start;       /* absolute LBA of cluster two */
    uint32_t clusters;         /* how many data clusters exist */
    uint32_t total_sectors;
    uint32_t fsinfo;           /* FAT32: absolute LBA, 0 = none */
    int fsinfo_said;           /* and it says "unknown" already */
    uint32_t hint;             /* where to start looking for a free cluster */
    uint32_t free_clus;        /* counted, or FAT_NONE while it is not */
    uint32_t serial;           /* the number its formatter gave it */
    char label[12];

    /* Which disk this filesystem lies on.
     *
     * A FAT does not have to be on the disk the rest of the system is
     * using: the usual case for it is a stick in the socket while TFS
     * runs on the machine's own disk. So every read and write of this
     * filesystem goes through the two functions below, which name its
     * disk to the block layer and leave the disk in use where it is -
     * looking at a stick must not move what the filesystem is reading,
     * on this core or another.
     *
     * -1 means "whatever is in use", which is what every caller wanted
     * while there was only ever one disk in play.
     */
    int disk;
    int lost;                  /* it went away in the middle of the work */
    uint64_t turn;             /* when it was last turned to */

    struct {
        uint32_t rel;          /* which sector of the table, or FAT_NONE */
        uint64_t used;         /* when it was last touched; 0 = empty */
        int dirty;
        uint8_t buf[SECTOR];
    } held[FAT_HELD];
    uint32_t tab_rel, tab_n;   /* what 'tab' holds of the table */
    uint32_t tab_next;         /* the sector a walk along it asks for next */
    uint32_t dir_lba[DIR_HELD];    /* what each sector of 'dirs' is; 0 = none */
    uint32_t run_lba, run_n;       /* what waits in 'run' to be written */
    uint32_t seen_lba, seen_n;     /* what 'seen' holds of files' data */
};

/* Buffers that must not be one buffer. The allocation table, a
   directory sector and a file's data are in use at the same moment: a
   file being written walks the table while its directory entry is
   half-built. Directory sectors are kept, because a path is looked up
   from the root for every question asked about a file, and a stick
   takes a third of a millisecond to hand out any sector.

   A place for a volume has them from the first volume that is there
   on, for good (blk_memory). 'run' and 'seen' come first and are
   64 KiB each, so that neither crosses a 64 KiB line. */
static struct buffers {
    uint8_t run[RUN_SECTORS * SECTOR];
    uint8_t seen[RUN_SECTORS * SECTOR];
    uint8_t dirs[DIR_HELD][SECTOR];
    uint8_t tab[TAB_SECTORS * SECTOR];
} *bufs[FAT_VOLS];
static struct volume vols[FAT_VOLS] = {
    { .disk = -1 }, { .disk = -1 }, { .disk = -1 }
};
static struct volume *v = vols;
static struct volume *mounted = vols;  /* fat_mount_on's */
static uint64_t turns;

static uint8_t datbuf[SECTOR] __attribute__((aligned(16)));
static uint8_t bsbuf[SECTOR] __attribute__((aligned(16)));
static uint8_t dirread[8 * SECTOR] __attribute__((aligned(4096)));
/* the directory sector dir_load brought last */
static uint8_t *dirbuf;

/* Something a program was told is written did not reach the disk: said
   once, to whoever asks next (fat_write_lost) */
static int write_lost;

/* Changes made by path (fat_changes) */
static uint32_t path_changes;

static int volume_disk(const struct volume *x)
{
    return x->disk >= 0 ? x->disk : blk_current();
}

static int overlap(uint32_t a, uint32_t an, uint32_t b, uint32_t bn)
{
    return an && bn && a < b + bn && b < a + an;
}

static int run_flush(void);

static int fat_bread(uint32_t lba, uint32_t n, void *buf)
{
    /* what is waiting to be written there comes first */
    if (v->lost || (overlap(lba, n, v->run_lba, v->run_n) && run_flush() < 0))
        return -1;
    return blk_read_on(volume_disk(v), lba, n, buf);
}

static int fat_bwrite(uint32_t lba, uint32_t n, const void *buf)
{
    /* What is held of these sectors is not what they will say */
    if (overlap(lba, n, v->seen_lba, v->seen_n))
        v->seen_n = 0;
    for (uint32_t i = 0; i < n; i++)
        if (v->dir_lba[(lba + i) % DIR_HELD] == lba + i)
            v->dir_lba[(lba + i) % DIR_HELD] = 0;
    if (v->lost)
        return -1;
    return blk_write_on(volume_disk(v), lba, n, buf);
}

/* --- A file's sectors, gathered into runs ----------------------------
 *
 * A file used to go to the disk one sector per command. On a SATA disk
 * that is merely wasteful; on a USB stick every command is three
 * transfers - the wrapper, the data, the verdict - each waited for in
 * turn, whatever the size, and installing the system onto a stick
 * wrote its sixty megabytes as 118 000 commands.
 *
 * The clusters a new file is given mostly follow one another on the
 * disk - the free ones are handed out in order - so their sectors are
 * gathered here for as long as they do and go out as one command. The
 * largest cluster a mount accepts (128 sectors) fits whole. A program
 * writes four kilobytes at a time at most, so what it writes gathers
 * here too, and stays until the run is full, something else is written,
 * the file is closed or a moment passes (fat_file_sync).
 */
static int run_flush(void)
{
    uint32_t n = v->run_n;

    v->run_n = 0;
    if (!n || fat_bwrite(v->run_lba, n, bufs[v - vols]->run) == 0)
        return 0;
    write_lost = 1;
    return -1;
}

/* Room for 'n' sectors (at most a cluster) bound for lba onwards, at
   the end of the run - which is written out first when they would not
   continue it, or would not fit. */
static uint8_t *run_room(uint32_t lba, uint32_t n)
{
    if (v->run_n && (v->run_lba + v->run_n != lba ||
                     v->run_n + n > RUN_SECTORS) &&
        run_flush() < 0)
        return 0;
    if (!v->run_n)
        v->run_lba = lba;
    if (overlap(lba, n, v->seen_lba, v->seen_n))
        v->seen_n = 0;
    uint8_t *p = bufs[v - vols]->run + v->run_n * SECTOR;
    v->run_n += n;
    return p;
}

static uint16_t le16(const uint8_t *p)
{
    return (uint16_t)(p[0] | ((uint16_t)p[1] << 8));
}

static uint32_t le32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static void put16(uint8_t *p, uint16_t x)
{
    p[0] = (uint8_t)x;
    p[1] = (uint8_t)(x >> 8);
}

static void put32(uint8_t *p, uint32_t x)
{
    p[0] = (uint8_t)x;
    p[1] = (uint8_t)(x >> 8);
    p[2] = (uint8_t)(x >> 16);
    p[3] = (uint8_t)(x >> 24);
}

static char upcase(char c)
{
    return (c >= 'a' && c <= 'z') ? (char)(c - 'a' + 'A') : c;
}

static char downcase(char c)
{
    return (c >= 'A' && c <= 'Z') ? (char)(c - 'A' + 'a') : c;
}

static void copy_name(char *dst, const char *src, int max)
{
    int i = 0;
    while (src[i] && i < max - 1) {
        dst[i] = src[i];
        i++;
    }
    dst[i] = '\0';
}

/* --- The allocation table ------------------------------------------
 *
 * A few sectors of it are held at a time. Everything else - walking a
 * chain, allocating, freeing - goes through single bytes, and that is
 * deliberate: on FAT12 an entry is twelve bits, and the entry that
 * straddles a sector boundary is exactly where a driver written for
 * whole entries breaks. Bytes straddle nothing.
 *
 * A few rather than one, because two places in the table are in use
 * at once more often than not. Copying a file walks the source's
 * chain in one place while it gives the copy clusters in another, and
 * a file growing past the end of a table sector links its last
 * cluster in one sector and its next in the following. With a single
 * sector held, every step from one place to the other wrote the one
 * left behind back to the disk, to both copies of the table: copying
 * the 54 MB initrd aside before an update was 115 000 writes of one
 * sector each. The sector used longest ago is the one let go.
 */

/* Counts every touch, and 0 means "empty": 32 bits would come back to
   0 after a few thousand free-space counts of a large volume, and a
   sector still dirty would then look free */
static uint64_t held_clock;

/* Whether 'v' has its buffers, which it is given now if it never had */
static int have_buffers(void)
{
    struct buffers **b = &bufs[v - vols];

    if (!*b)
        *b = blk_memory(sizeof(**b));
    return *b != 0;
}

/* The volume forgotten: nothing is mounted there any more */
static void drop(struct volume *x)
{
    memset(x, 0, sizeof(*x));
    x->disk = -1;
    x->free_clus = FAT_NONE;
    x->tab_next = FAT_NONE;
    for (int i = 0; i < FAT_HELD; i++)
        x->held[i].rel = FAT_NONE;
}

/* Every copy of the table gets it, because the system that boots this
   machine tomorrow may read either one */
static int write_back(int i)
{
    uint32_t rel = v->held[i].rel;

    if (rel >= v->tab_rel && rel < v->tab_rel + v->tab_n)
        memcpy(bufs[v - vols]->tab + (rel - v->tab_rel) * SECTOR, v->held[i].buf,
               SECTOR);
    for (uint32_t k = 0; k < v->nfats; k++)
        if (fat_bwrite(v->fat_start + k * v->fat_sectors + rel, 1,
                       v->held[i].buf) < 0) {
            write_lost = 1;
            return -1;
        }
    v->held[i].dirty = 0;
    return 0;
}

static int fat_flush(void)
{
    for (int i = 0; i < FAT_HELD; i++)
        if (v->held[i].dirty && v->held[i].rel != FAT_NONE &&
            write_back(i) < 0)
            return -1;
    return 0;
}

/* Table sector 'rel' into 'buf'. Walking along the table - counting
   what is free, looking for a free cluster on a stick nearly full -
   asks for every sector of it in turn, thousands on a large card, so
   from the second one in a row they are read many at a time. */
static int tab_read(uint32_t rel, uint8_t *buf)
{
    if (rel < v->tab_rel || rel >= v->tab_rel + v->tab_n) {
        uint32_t n = rel == v->tab_next ? v->fat_sectors - rel : 1;
        if (n > TAB_SECTORS)
            n = TAB_SECTORS;
        v->tab_n = 0;
        if (fat_bread(v->fat_start + rel, n, bufs[v - vols]->tab) < 0)
            return -1;
        v->tab_rel = rel;
        v->tab_n = n;
    }
    v->tab_next = rel + 1;
    memcpy(buf, bufs[v - vols]->tab + (rel - v->tab_rel) * SECTOR, SECTOR);
    return 0;
}

/* Which of the held sectors is table sector 'rel', read in first if
   none is - in place of the one used longest ago. -1 = it cannot be. */
static int fat_load(uint32_t rel)
{
    int old = 0;

    for (int i = 0; i < FAT_HELD; i++) {
        if (v->held[i].used && v->held[i].rel == rel) {
            v->held[i].used = ++held_clock;
            return i;
        }
        if (v->held[i].used < v->held[old].used)
            old = i;
    }
    if (rel >= v->fat_sectors)
        return -1;
    if (v->held[old].dirty && write_back(old) < 0)
        return -1;
    if (tab_read(rel, v->held[old].buf) < 0) {
        v->held[old].rel = FAT_NONE;
        v->held[old].used = 0;
        return -1;
    }
    v->held[old].rel = rel;
    v->held[old].used = ++held_clock;
    return old;
}

static int tab_get(uint32_t off, uint8_t *out)
{
    int i = fat_load(off / SECTOR);
    if (i < 0)
        return -1;
    *out = v->held[i].buf[off % SECTOR];
    return 0;
}

static int tab_set(uint32_t off, uint8_t val)
{
    int i = fat_load(off / SECTOR);
    if (i < 0)
        return -1;
    v->held[i].buf[off % SECTOR] = val;
    v->held[i].dirty = 1;
    return 0;
}

static uint32_t chain_next(uint32_t clus)
{
    uint8_t a, b, c, d;
    if (clus < 2 || clus >= v->clusters + 2)
        return 0;
    if (v->type == 12) {
        uint32_t off = clus + clus / 2;
        if (tab_get(off, &a) < 0 || tab_get(off + 1, &b) < 0)
            return 0;
        uint32_t val = (uint32_t)a | ((uint32_t)b << 8);
        return (clus & 1) ? (val >> 4) : (val & 0xFFF);
    }
    if (v->type == 16) {
        if (tab_get(clus * 2, &a) < 0 || tab_get(clus * 2 + 1, &b) < 0)
            return 0;
        return (uint32_t)a | ((uint32_t)b << 8);
    }
    if (tab_get(clus * 4, &a) < 0 || tab_get(clus * 4 + 1, &b) < 0 ||
        tab_get(clus * 4 + 2, &c) < 0 || tab_get(clus * 4 + 3, &d) < 0)
        return 0;
    return ((uint32_t)a | ((uint32_t)b << 8) | ((uint32_t)c << 16) |
            ((uint32_t)d << 24)) & 0x0FFFFFFFu;
}

static int chain_put(uint32_t clus, uint32_t val)
{
    uint8_t a, b, top;
    if (clus < 2 || clus >= v->clusters + 2)
        return -1;
    if (v->type == 12) {
        uint32_t off = clus + clus / 2;
        if (tab_get(off, &a) < 0 || tab_get(off + 1, &b) < 0)
            return -1;
        if (clus & 1) {
            a = (uint8_t)((a & 0x0F) | ((val & 0x0F) << 4));
            b = (uint8_t)(val >> 4);
        } else {
            a = (uint8_t)val;
            b = (uint8_t)((b & 0xF0) | ((val >> 8) & 0x0F));
        }
        return (tab_set(off, a) < 0 || tab_set(off + 1, b) < 0) ? -1 : 0;
    }
    if (v->type == 16)
        return (tab_set(clus * 2, (uint8_t)val) < 0 ||
                tab_set(clus * 2 + 1, (uint8_t)(val >> 8)) < 0) ? -1 : 0;

    /* The top four bits of a FAT32 entry are not ours: the
       specification says to leave them exactly as they were */
    if (tab_get(clus * 4 + 3, &top) < 0)
        return -1;
    top = (uint8_t)((top & 0xF0) | ((val >> 24) & 0x0F));
    return (tab_set(clus * 4, (uint8_t)val) < 0 ||
            tab_set(clus * 4 + 1, (uint8_t)(val >> 8)) < 0 ||
            tab_set(clus * 4 + 2, (uint8_t)(val >> 16)) < 0 ||
            tab_set(clus * 4 + 3, top) < 0) ? -1 : 0;
}

static int is_eoc(uint32_t val)
{
    if (v->type == 12)
        return val >= 0xFF8;
    if (v->type == 16)
        return val >= 0xFFF8;
    return val >= 0x0FFFFFF8u;
}

static uint32_t eoc_value(void)
{
    if (v->type == 12)
        return 0xFFF;
    if (v->type == 16)
        return 0xFFFF;
    return 0x0FFFFFFFu;
}

static uint32_t clus_lba(uint32_t clus)
{
    return v->data_start + (clus - 2) * v->sec_per_clus;
}

/* --- Directory sectors, held ----------------------------------------- */

/* How many directory sectors to read from 'lba' on: the rest of its
   cluster, or of the fixed root, eight at most */
static uint32_t dir_ahead(uint32_t lba)
{
    uint32_t n = 1;
    if (lba >= v->data_start)
        n = v->sec_per_clus - (lba - v->data_start) % v->sec_per_clus;
    else if (lba >= v->root_start && lba < v->root_start + v->root_sectors)
        n = v->root_start + v->root_sectors - lba;
    return n < sizeof(dirread) / SECTOR ? n
                                        : (uint32_t)(sizeof(dirread) / SECTOR);
}

/* Directory sector 'lba' into 'dirbuf' */
static int dir_load(uint32_t lba)
{
    uint32_t at = lba % DIR_HELD;
    if (!lba)
        return -1;
    if (v->dir_lba[at] != lba) {
        uint32_t n = dir_ahead(lba);
        if (fat_bread(lba, n, dirread) < 0) {
            n = 1;                 /* one of them unreadable: only this one */
            if (fat_bread(lba, n, dirread) < 0)
                return -1;
        }
        for (uint32_t i = 0; i < n; i++) {
            uint32_t to = (lba + i) % DIR_HELD;
            memcpy(bufs[v - vols]->dirs[to], dirread + i * SECTOR, SECTOR);
            v->dir_lba[to] = lba + i;
        }
    }
    dirbuf = bufs[v - vols]->dirs[at];
    return 0;
}

/* 'dirbuf' for a sector whose contents are about to be made up whole */
static void dir_blank(uint32_t lba)
{
    v->dir_lba[lba % DIR_HELD] = 0;
    dirbuf = bufs[v - vols]->dirs[lba % DIR_HELD];
    memset(dirbuf, 0, SECTOR);
}

/* 'dirbuf', which dir_load or dir_blank gave for this sector, written */
static int dir_store(uint32_t lba)
{
    if (fat_bwrite(lba, 1, dirbuf) < 0)
        return -1;
    v->dir_lba[lba % DIR_HELD] = lba;
    return 0;
}

/* --- Writing: free clusters ---------------------------------------- */

/* FAT32 keeps a "how much is free" hint in a sector of its own. We
   change the table without recounting, so the honest thing to write
   there is "unknown" - a stale number is a number the next system to
   mount this volume will believe. Once is enough while it is ours. */
static void fsinfo_unknown(void)
{
    if (v->type != 32 || !v->fsinfo || v->fsinfo_said)
        return;
    if (fat_bread(v->fsinfo, 1, datbuf) < 0)
        return;
    if (le32(datbuf) != 0x41615252u || le32(datbuf + 484) != 0x61417272u)
        return;
    put32(datbuf + 488, 0xFFFFFFFFu);      /* free clusters: unknown */
    put32(datbuf + 492, 0xFFFFFFFFu);      /* where to look next: unknown */
    v->fsinfo_said = fat_bwrite(v->fsinfo, 1, datbuf) == 0;
}

static uint32_t alloc_cluster(void)
{
    uint32_t start = v->hint < 2 ? 2 : v->hint;
    for (uint32_t n = 0; n < v->clusters; n++) {
        uint32_t c = start + n;
        if (c >= v->clusters + 2)
            c -= v->clusters;
        if (c < 2)
            continue;
        if (chain_next(c) == 0) {
            if (chain_put(c, eoc_value()) < 0)
                return 0;
            v->hint = c + 1;
            if (v->free_clus != FAT_NONE && v->free_clus)
                v->free_clus--;
            return c;
        }
    }
    return 0;
}

static int zero_cluster(uint32_t clus)
{
    memset(datbuf, 0, SECTOR);
    for (uint32_t s = 0; s < v->sec_per_clus; s++)
        if (fat_bwrite(clus_lba(clus) + s, 1, datbuf) < 0)
            return -1;
    return 0;
}

static void free_chain(uint32_t clus)
{
    while (clus >= 2 && clus < v->clusters + 2) {
        uint32_t next = chain_next(clus);
        /* (a damaged chain that runs into free clusters, or back into
           itself, ends there: they are free already) */
        if (!next || chain_put(clus, 0) < 0)
            break;
        if (v->free_clus != FAT_NONE)
            v->free_clus++;
        if (v->hint > clus)
            v->hint = clus;
        if (is_eoc(next) || next < 2)
            break;
        clus = next;
    }
}

/* --- Directories as a sequence of sectors --------------------------
 *
 * A directory is either a chain of clusters or - the root of FAT12 and
 * FAT16 only - a fixed area right after the tables. The second kind
 * cannot grow, and when it fills there is nothing to be done about it.
 * Saying so is better than the alternative, which is writing past its
 * end into the first file on the volume.
 */
static uint32_t dir_sector(uint32_t clus, uint32_t n, int grow)
{
    if (clus == 0 && v->type != 32)
        return n < v->root_sectors ? v->root_start + n : 0;
    /* A directory holds at most 65536 entries (the FAT specification):
       past that the chain is not a directory's - and one that loops
       back on itself, with no end-of-directory entry in it, would have
       the scan below go round for ever, in the kernel */
    if (n >= DIR_MAX_ENTRIES / PER_SEC)
        return 0;

    uint32_t c = clus ? clus : v->root_clus;
    uint32_t steps = n / v->sec_per_clus;
    while (steps--) {
        uint32_t next = chain_next(c);
        if (next < 2 || is_eoc(next) || next >= v->clusters + 2) {
            if (!grow)
                return 0;
            uint32_t fresh = alloc_cluster();
            if (!fresh || zero_cluster(fresh) < 0 || chain_put(c, fresh) < 0)
                return 0;
            next = fresh;
        }
        c = next;
    }
    return clus_lba(c) + n % v->sec_per_clus;
}

/* --- Names ---------------------------------------------------------- */

/* The eleven bytes of a short name as text. The two bits in the byte
   at offset twelve say the base or the extension was lower case when
   the name was written - Windows put them there so that 'readme.txt'
   would not come back as 'README.TXT', and honouring them costs two
   lines. What is outside ASCII is in whatever code page the machine
   that wrote it had, which nothing on the volume says: '_' stands for
   it, and for what would be a step in a path. */
static char short_char(uint8_t c, int low)
{
    if (c < 0x20 || c >= 0x7F || c == '/' || c == '\\')
        return '_';
    return low ? downcase((char)c) : (char)c;
}

static void short_text(const uint8_t *n11, int low_base, int low_ext,
                       char *out)
{
    int n = 0, base = 8, ext = 3;
    while (base && n11[base - 1] == ' ')
        base--;
    while (ext && n11[8 + ext - 1] == ' ')
        ext--;
    for (int i = 0; i < base; i++)
        out[n++] = short_char(n11[i], low_base);
    if (ext) {
        out[n++] = '.';
        for (int i = 0; i < ext; i++)
            out[n++] = short_char(n11[8 + i], low_ext);
    }
    out[n] = '\0';
}

static void short_name(const uint8_t *e, char *out)
{
    short_text(e, (e[12] & 0x08) != 0, (e[12] & 0x10) != 0, out);
}

static uint8_t short_sum(const uint8_t *name11)
{
    uint8_t s = 0;
    for (int i = 0; i < 11; i++)
        s = (uint8_t)(((s >> 1) | (uint8_t)(s << 7)) + name11[i]);
    return s;
}

/* The thirteen characters a long-name entry carries, at three places
   inside it that are not next to each other - the layout had to fit
   around the fields of the short entry it pretends to be. */
static const int LFN_OFF[13] = {1, 3, 5, 7, 9, 14, 16, 18, 20, 22, 24, 28, 30};

/* --- Letters ---
 *
 * A long name is UTF-16 on the volume and UTF-8 everywhere in this
 * system. Two names that differ only in the case of their letters are
 * one name on FAT, in Polish and Greek as in English: a second file made
 * under such a name is one Windows cannot open.
 */

/* The next character of UTF-8 text, which *s is moved past; 0 at the
   end, FAT_NONE for bytes that are not UTF-8 */
static uint32_t utf8_next(const char **s)
{
    const uint8_t *p = (const uint8_t *)*s;
    uint32_t c = p[0], least;
    int more;

    if (!c)
        return 0;
    if (c < 0x80) {
        *s += 1;
        return c;
    }
    if (c >= 0xC2 && c < 0xE0) {
        more = 1;
        least = 0x80;
        c &= 0x1F;
    } else if (c >= 0xE0 && c < 0xF0) {
        more = 2;
        least = 0x800;
        c &= 0x0F;
    } else if (c >= 0xF0 && c < 0xF5) {
        more = 3;
        least = 0x10000;
        c &= 0x07;
    } else {
        return FAT_NONE;
    }
    for (int i = 1; i <= more; i++) {
        if ((p[i] & 0xC0) != 0x80)
            return FAT_NONE;
        c = c << 6 | (p[i] & 0x3F);
    }
    if (c < least || c > 0x10FFFF || (c >= 0xD800 && c < 0xE000))
        return FAT_NONE;
    *s += more + 1;
    return c;
}

static int utf8_put(uint32_t c, char *out)
{
    if (c < 0x80) {
        out[0] = (char)c;
        return 1;
    }
    if (c < 0x800) {
        out[0] = (char)(0xC0 | c >> 6);
        out[1] = (char)(0x80 | (c & 0x3F));
        return 2;
    }
    if (c < 0x10000) {
        out[0] = (char)(0xE0 | c >> 12);
        out[1] = (char)(0x80 | (c >> 6 & 0x3F));
        out[2] = (char)(0x80 | (c & 0x3F));
        return 3;
    }
    out[0] = (char)(0xF0 | c >> 18);
    out[1] = (char)(0x80 | (c >> 12 & 0x3F));
    out[2] = (char)(0x80 | (c >> 6 & 0x3F));
    out[3] = (char)(0x80 | (c & 0x3F));
    return 4;
}

/* A character as its capital: Latin with its accents, Greek, Cyrillic */
static uint32_t capital(uint32_t c)
{
    if (c < 0x80)
        return c >= 'a' && c <= 'z' ? c - 0x20 : c;
    if (c >= 0xE0 && c <= 0xFE && c != 0xF7)
        return c - 0x20;
    if (c == 0xFF)
        return 0x178;
    if ((c >= 0x100 && c <= 0x137 && c != 0x131) || (c >= 0x14A && c <= 0x177))
        return c & ~1u;
    if ((c >= 0x139 && c <= 0x148) || (c >= 0x179 && c <= 0x17E))
        return c - !(c & 1);
    if (c >= 0x3B1 && c <= 0x3C9 && c != 0x3C2)
        return c - 0x20;
    if (c >= 0x430 && c <= 0x44F)
        return c - 0x20;
    if (c >= 0x450 && c <= 0x45F)
        return c - 0x50;
    return c;
}

static int names_equal(const char *a, const char *b)
{
    for (;;) {
        uint32_t x = utf8_next(&a), y = utf8_next(&b);
        if (x == FAT_NONE || y == FAT_NONE || capital(x) != capital(y))
            return 0;
        if (!x)
            return 1;
    }
}

/* A long name's UTF-16 as UTF-8. 0 = it is not one to use: longer than
   'cap' takes (then the short name stands for the file), or "." or "..",
   which are not names. A '/' in it, which nothing honest writes, would
   be a step in a path, and is shown as '_'. */
static int long_text(const uint16_t *u, char *out, int cap)
{
    int n = 0;
    for (int i = 0; u[i]; i++) {
        uint32_t c = u[i];
        if (c >= 0xD800 && c < 0xDC00 && u[i + 1] >= 0xDC00 &&
            u[i + 1] < 0xE000) {
            c = 0x10000 + ((c - 0xD800) << 10) + (u[i + 1] - 0xDC00u);
            i++;
        } else if (c >= 0xD800 && c < 0xE000) {
            c = 0xFFFD;            /* half a pair is no character */
        }
        if (c < 0x20 || c == 0x7F || c == '/' || c == '\\')
            c = '_';
        char enc[4];
        int k = utf8_put(c, enc);
        if (n + k >= cap)
            return 0;
        for (int j = 0; j < k; j++)
            out[n++] = enc[j];
    }
    out[n] = '\0';
    return n && strcmp(out, ".") && strcmp(out, "..");
}

/* And back, for a name about to be written: how many units, at most
   255, or 0 when FAT has no way to write it - Windows' forbidden
   characters, and a dot or a space at its end, which Windows drops
   whenever it looks for the name and so would never find */
static int name_units(const char *name, uint16_t *u)
{
    int n = 0;
    uint32_t c, last = 0;
    while ((c = utf8_next(&name)) != 0) {
        if (c == FAT_NONE || c < 0x20 || c == 0x7F ||
            n + (c >= 0x10000 ? 2 : 1) > 255)
            return 0;
        for (const char *bad = "\"*/:<>?\\|"; *bad; bad++)
            if (c == (uint32_t)(uint8_t)*bad)
                return 0;
        if (c >= 0x10000) {
            u[n++] = (uint16_t)(0xD800 + ((c - 0x10000) >> 10));
            u[n++] = (uint16_t)(0xDC00 + ((c - 0x10000) & 0x3FF));
        } else {
            u[n++] = (uint16_t)c;
        }
        last = c;
    }
    return last == '.' || last == ' ' ? 0 : n;
}

/* --- Reading a directory -------------------------------------------
 *
 * One pass collects both names: the long one out of the entries in
 * front, the short one out of the entry itself. A long name that is
 * interrupted - a missing piece, or a checksum that does not match the
 * short entry behind it - is thrown away rather than half-believed.
 */
#define LFN_PIECES 20          /* thirteen characters each */

struct scan {
    uint32_t dir;
    uint32_t sec;              /* sector index within the directory */
    int idx;                   /* entry index within that sector */
    uint16_t lfn[LFN_PIECES * 13 + 1];
    int lfn_ok;
    int piece;                 /* the piece read last: they count down to 1 */
    uint8_t sum;
};

static void scan_start(struct scan *s, uint32_t dir)
{
    s->dir = dir;
    s->sec = 0;
    s->idx = 0;
    s->lfn[0] = 0;
    s->lfn_ok = 0;
    s->piece = 0;
    s->sum = 0;
}

/* The next entry that names something. Writes where it was found into
   *at_lba / *at_off, so that a caller which means to change it can. */
static int scan_next(struct scan *s, struct fat_entry *out,
                     uint32_t *at_lba, uint32_t *at_off)
{
    for (;;) {
        uint32_t lba = dir_sector(s->dir, s->sec, 0);
        if (!lba || dir_load(lba) < 0)
            return 0;

        while (s->idx < PER_SEC) {
            uint8_t *e = dirbuf + s->idx * ENTRY;
            uint32_t off = (uint32_t)s->idx * ENTRY;
            s->idx++;

            if (e[0] == 0x00)
                return 0;                    /* the end of the directory */
            if (e[0] == 0xE5) {
                s->lfn_ok = 0;
                continue;
            }
            if ((e[11] & ATTR_LFN) == ATTR_LFN) {
                int seq = e[0] & 0x3F;
                if (seq < 1 || seq > LFN_PIECES) {
                    s->lfn_ok = 0;
                    continue;
                }
                if (e[0] & 0x40) {           /* the last piece comes first */
                    s->lfn[seq * 13] = 0;
                    s->lfn_ok = 1;
                    s->sum = e[13];
                } else if (!s->lfn_ok || s->sum != e[13] ||
                           seq != s->piece - 1) {
                    s->lfn_ok = 0;
                    continue;
                }
                s->piece = seq;
                for (int i = 0; i < 13; i++) {
                    uint16_t c = le16(e + LFN_OFF[i]);
                    s->lfn[(seq - 1) * 13 + i] = c;
                    if (!c)
                        break;
                }
                continue;
            }
            if (e[11] & ATTR_LABEL) {        /* the volume's own name */
                s->lfn_ok = 0;
                continue;
            }
            if (e[0] == '.') {               /* '.' and '..' */
                s->lfn_ok = 0;
                continue;
            }

            char sname[16];
            short_name(e, sname);
            out->alias[0] = '\0';
            if (s->lfn_ok && s->piece == 1 && s->sum == short_sum(e) &&
                long_text(s->lfn, out->name, FAT_NAME_MAX))
                copy_name(out->alias, sname, sizeof(out->alias));
            else
                copy_name(out->name, sname, FAT_NAME_MAX);
            out->size = le32(e + 28);
            out->clus = (uint32_t)le16(e + 26);
            if (v->type == 32)
                out->clus |= (uint32_t)le16(e + 20) << 16;
            out->is_dir = (e[11] & ATTR_DIR) != 0;
            out->read_only = (e[11] & ATTR_RO) != 0;
            out->time = le16(e + 22);
            out->date = le16(e + 24);
            out->at_lba = lba;
            out->at_off = off;
            out->pos = s->sec * PER_SEC + (uint32_t)s->idx - 1;
            s->lfn_ok = 0;
            if (at_lba)
                *at_lba = lba;
            if (at_off)
                *at_off = off;
            return 1;
        }
        s->idx = 0;
        s->sec++;
    }
}

int fat_readdir(uint32_t clus, int index, struct fat_entry *out)
{
    struct scan s;
    struct fat_entry e;
    if (!v->type || index < 0 || !out)
        return 0;
    scan_start(&s, clus);
    for (int i = 0; scan_next(&s, &e, 0, 0); i++)
        if (i == index) {
            *out = e;
            return 1;
        }
    return 0;
}

int fat_next(uint32_t dir, uint32_t *pos, struct fat_entry *out)
{
    struct scan s;
    if (!v->type)
        return 0;
    scan_start(&s, dir);
    s.sec = *pos / PER_SEC;
    s.idx = (int)(*pos % PER_SEC);
    if (!scan_next(&s, out, 0, 0))
        return 0;
    *pos = out->pos + 1;
    return 1;
}

/* Looks for one name in one directory, by its long name or the short
   one that stands for it. */
static int lookup(uint32_t dir, const char *name, struct fat_entry *out,
                  uint32_t *at_lba, uint32_t *at_off)
{
    struct scan s;
    struct fat_entry e;
    scan_start(&s, dir);
    while (scan_next(&s, &e, at_lba, at_off))
        if (names_equal(e.name, name) ||
            (e.alias[0] && names_equal(e.alias, name))) {
            if (out)
                *out = e;
            return 1;
        }
    return 0;
}

int fat_look(uint32_t dir, const char *name, struct fat_entry *out)
{
    return v->type && lookup(dir, name, out, 0, 0);
}

/* Cuts the next component out of a path. Returns where the rest
   begins, or 0 when there is nothing left. */
static const char *path_step(const char *p, char *comp)
{
    int n = 0;
    while (*p == '/' || *p == '\\')
        p++;
    if (!*p)
        return 0;
    while (*p && *p != '/' && *p != '\\') {
        if (n < FAT_NAME_MAX - 1)
            comp[n++] = *p;
        p++;
    }
    comp[n] = '\0';
    return p;
}

/* Walks a path down to its last component, which is handed back
   separately. 1 = the parent directory exists. */
static int walk_parent(const char *path, uint32_t *dir, char *last)
{
    char comp[FAT_NAME_MAX], dummy[FAT_NAME_MAX];
    struct fat_entry e;
    uint32_t cur = 0;
    const char *p = path;

    last[0] = '\0';
    for (;;) {
        const char *rest = path_step(p, comp);
        if (!rest)
            break;
        if (!path_step(rest, dummy)) {       /* this one was the last */
            copy_name(last, comp, FAT_NAME_MAX);
            *dir = cur;
            return 1;
        }
        if (!lookup(cur, comp, &e, 0, 0) || !e.is_dir)
            return 0;
        cur = e.clus;
        p = rest;
    }
    *dir = cur;
    return 1;                                /* the path was the root */
}

int fat_stat(const char *path, struct fat_entry *out)
{
    char last[FAT_NAME_MAX];
    uint32_t dir;
    if (!v->type || !path)
        return 0;
    if (!walk_parent(path, &dir, last))
        return 0;
    if (!last[0]) {                          /* the root */
        if (out) {
            memset(out, 0, sizeof(*out));
            copy_name(out->name, "/", FAT_NAME_MAX);
            out->is_dir = 1;
        }
        return 1;
    }
    return lookup(dir, last, out, 0, 0);
}

int fat_dir(const char *path, uint32_t *clus)
{
    struct fat_entry e;
    if (!fat_stat(path, &e) || !e.is_dir)
        return 0;
    if (clus)
        *clus = e.clus;
    return 1;
}

/* --- An open file ----------------------------------------------------
 *
 * What is known of a file while it is worked on: where its entry is,
 * its first cluster and its size, and the cluster reached last. Without
 * the last, every four kilobytes of a file read or written would walk
 * its chain from the beginning, and a film's chain is a hundred
 * thousand steps.
 */

void fat_file_of(const struct fat_entry *e, struct fat_file *f)
{
    memset(f, 0, sizeof(*f));
    f->at_lba = e->at_lba;
    f->at_off = e->at_off;
    f->clus = e->clus;
    f->size = e->size;
}

/* The file's cluster number 'want', from 0; with 'grow' the chain is
   made that long. 0 = there is none. */
static uint32_t file_cluster(struct fat_file *f, uint32_t want, int grow)
{
    uint32_t n = 0, c = f->clus;

    if (c < 2) {
        if (!grow || !(c = alloc_cluster()))
            return 0;
        f->clus = c;
        f->dirty = 1;
        f->c = 0;
    }
    if (f->c && f->n <= want) {
        n = f->n;
        c = f->c;
    }
    while (n < want) {
        uint32_t next = chain_next(c);
        if (is_eoc(next) && grow) {
            next = alloc_cluster();
            if (!next)
                return 0;
            if (chain_put(c, next) < 0) {
                free_chain(next);
                return 0;
            }
        }
        /* (a chain that ends too early, or runs out of the volume, or
           into a free cluster, is a damaged one: neither read nor
           made longer) */
        if (next < 2 || next >= v->clusters + 2)
            return 0;
        c = next;
        n++;
    }
    f->n = n;
    f->c = c;
    return c < v->clusters + 2 ? c : 0;
}

/* Sector 'lba' of cluster 'c', and as many of the ones after it as the
   caller asks for and the file has in one piece, into 'seen' */
static int see(uint32_t lba, uint32_t c, uint32_t want)
{
    uint32_t n = clus_lba(c) + v->sec_per_clus - lba;

    if (lba >= v->seen_lba && lba < v->seen_lba + v->seen_n)
        return 0;
    if (want > RUN_SECTORS)
        want = RUN_SECTORS;
    while (n < want && chain_next(c) == c + 1) {
        n += v->sec_per_clus;
        c++;
    }
    if (n > want)
        n = want;
    v->seen_n = 0;
    if (fat_bread(lba, n, bufs[v - vols]->seen) < 0) {
        /* A bad sector further on is no reason to refuse this one */
        if (n == 1 || v->lost || fat_bread(lba, 1, bufs[v - vols]->seen) < 0)
            return -1;
        n = 1;
    }
    v->seen_lba = lba;
    v->seen_n = n;
    return 0;
}

int fat_file_read(struct fat_file *f, uint32_t off, void *buf, uint32_t len)
{
    uint32_t cbytes = v->sec_per_clus * SECTOR, got = 0;
    /* A file read from its start or from where the last read ended is
       being read through: 64 KiB of it at once costs a stick little
       more than the four the program asked for */
    int on = off == f->next;

    if (!v->type)
        return -1;
    if (off >= f->size)
        return 0;
    if (len > f->size - off)
        len = f->size - off;
    while (got < len) {
        uint32_t at = off + got, inside = at % SECTOR;
        uint32_t c = file_cluster(f, at / cbytes, 0);
        if (!c)
            break;
        uint32_t lba = clus_lba(c) + at % cbytes / SECTOR;
        uint32_t want = (inside + (len - got) + SECTOR - 1) / SECTOR;
        if (see(lba, c, on ? RUN_SECTORS : want) < 0)
            break;
        /* Out of 'seen', but not past this cluster: what follows it
           there need not be what follows it in the file */
        uint32_t take = (v->seen_lba + v->seen_n - lba) * SECTOR - inside;
        if (take > cbytes - at % cbytes)
            take = cbytes - at % cbytes;
        if (take > len - got)
            take = len - got;
        memcpy((uint8_t *)buf + got,
               bufs[v - vols]->seen + (lba - v->seen_lba) * SECTOR + inside, take);
        got += take;
    }
    f->next = off + got;
    return got || !len ? (int)got : -1;
}

int fat_read(const char *path, uint32_t off, void *buf, uint32_t len)
{
    struct fat_entry e;
    struct fat_file f;

    if (!v->type || !fat_stat(path, &e) || e.is_dir)
        return -1;
    fat_file_of(&e, &f);
    f.next = off;                /* (whoever asks this way reads it through) */
    return fat_file_read(&f, off, buf, len);
}

/* --- Mounting ------------------------------------------------------- */

const char *fat_kind(void)
{
    if (v->type == 12) return "FAT12";
    if (v->type == 16) return "FAT16";
    if (v->type == 32) return "FAT32";
    return "-";
}

const char *fat_label(void)
{
    return v->label;
}

int fat_mounted(void)
{
    return v->type != 0;
}

uint32_t fat_cluster_bytes(void)
{
    return v->type ? v->sec_per_clus * SECTOR : 0;
}

uint32_t fat_total_kib(void)
{
    return v->type ? (uint32_t)((uint64_t)v->clusters * v->sec_per_clus / 2) : 0;
}

uint32_t fat_free_kib(void)
{
    if (!v->type)
        return 0;
    if (v->free_clus == FAT_NONE) {
        uint32_t n = 0;
        for (uint32_t c = 2; c < v->clusters + 2; c++)
            if (chain_next(c) == 0)
                n++;
        v->free_clus = n;
    }
    return (uint32_t)((uint64_t)v->free_clus * v->sec_per_clus / 2);
}

int fat_free_known(void)
{
    return v->type && v->free_clus != FAT_NONE;
}

uint32_t fat_serial(void)
{
    return v->serial;
}

/* What the volume is called. Its name is in two places, and Windows
   changes only the one in the root directory; the boot sector's is what
   it was formatted with. */
void fat_name(char out[12])
{
    int n = 0;

    out[0] = '\0';
    if (!v->type)
        return;
    for (uint32_t sec = 0; ; sec++) {
        uint32_t lba = dir_sector(0, sec, 0);
        if (!lba || dir_load(lba) < 0)
            break;
        for (int i = 0; i < PER_SEC; i++) {
            const uint8_t *e = dirbuf + i * ENTRY;
            if (!e[0])
                goto end;
            if (e[0] == 0xE5 || (e[11] & ATTR_LFN) == ATTR_LFN ||
                !(e[11] & ATTR_LABEL))
                continue;
            for (n = 11; n && e[n - 1] == ' '; n--)
                ;
            for (int k = 0; k < n; k++)
                out[k] = short_char(e[k], 0);
            out[n] = '\0';
            if (!strcmp(out, "NO NAME"))
                out[0] = '\0';      /* some formatters write even that */
            return;
        }
    }
end:
    if (strcmp(v->label, "NO NAME"))
        for (; v->label[n]; n++)
            out[n] = short_char((uint8_t)v->label[n], 0);
    out[n] = '\0';
}

static struct kmutex volume_lock = KMUTEX_INIT("fat volume");

/* The disk this volume was on has gone. Nothing may be written -
   there is nowhere to write it to - so the cached table is dropped
   rather than flushed, and the volume simply stops being mounted. A
   filesystem that answers from memory after its disk has left the
   building is how a directory gets written over somebody else's
   data.
 *
 * While somebody works on the volumes the work is only told that every
 * sector fails from now on: it sleeps in the middle of a read when this
 * comes, and the sizes it goes on dividing by have to stay. The rest is
 * done when it lets go. */
void fat_forget(int disk)
{
    for (int i = 0; i < FAT_VOLS; i++) {
        struct volume *x = &vols[i];
        if (!x->type || (x->disk >= 0 && x->disk != disk))
            continue;
        for (int k = 0; k < FAT_HELD; k++)
            write_lost |= x->held[k].dirty;
        write_lost |= x->run_n != 0;
        if (volume_lock.owner)
            x->lost = 1;
        else
            drop(x);
    }
}

void fat_hold(void)
{
    kmutex_lock(&volume_lock);
}

void fat_let_go(void)
{
    for (int i = 0; i < FAT_VOLS; i++)
        if (vols[i].lost)
            drop(&vols[i]);
    kmutex_unlock(&volume_lock);
}

int fat_busy(void)
{
    return volume_lock.owner != 0;
}

int fat_held(void)
{
    return kmutex_mine(&volume_lock);
}

uint32_t fat_changes(void)
{
    return path_changes;
}

int fat_write_lost(void)
{
    int was = write_lost;
    write_lost = 0;
    return was;
}

/* Everything of one volume that waits in memory, onto its disk */
static void put_away(struct volume *x)
{
    struct volume *was = v;

    v = x;
    if (v->type) {
        run_flush();
        fat_flush();
        fsinfo_unknown();
    }
    drop(v);
    v = was;
}

void fat_umount(void)
{
    v = mounted;
    put_away(v);
}

void fat_put_away(int disk)
{
    for (int i = 0; i < FAT_VOLS; i++)
        if (vols[i].type && volume_disk(&vols[i]) == disk)
            put_away(&vols[i]);
}

static int mount(int disk, uint32_t lba);

int fat_mount_on(int disk, uint32_t lba)
{
    int d = disk >= 0 ? disk : blk_current();

    fat_umount();
    /* Held for somebody else as well: the volume is read afresh here,
       and two sets of its table would undo each other's writes */
    for (int i = 0; i < FAT_VOLS; i++)
        if (vols[i].type && vols[i].base == lba && volume_disk(&vols[i]) == d)
            put_away(&vols[i]);
    return mount(disk, lba);
}

int fat_turn_to_any(int disk, uint32_t lba)
{
    struct volume *to = 0;

    for (int i = 0; i < FAT_VOLS; i++) {
        struct volume *x = &vols[i];
        if (x->type && !x->lost && x->base == lba && volume_disk(x) == disk) {
            x->turn = ++turns;
            v = x;
            return 1;
        }
        if (x != mounted && !x->lost &&
            (!to || !x->type || (to->type && x->turn < to->turn)))
            to = x;
    }
    if (!to)
        return 0;
    put_away(to);
    v = to;
    if (!mount(disk, lba))
        return 0;
    v->turn = ++turns;
    return 1;
}

int fat_turn_to(int disk, uint32_t lba, uint32_t serial)
{
    /* (not the same number: another volume in its place by now) */
    return fat_turn_to_any(disk, lba) && v->serial == serial;
}

void fat_turn_back(void)
{
    v = mounted;
}

/* Reads what stands at 'lba' into 'v'. Nothing is mounted there yet. */
static int mount(int disk, uint32_t lba)
{
    v->disk = disk;
    /* (a stick or a card is there on a machine without a disk of its
       own as well: only "whatever is in use" needs one in use) */
    if ((disk < 0 && !blk_present()) || fat_bread(lba, 1, bsbuf) < 0)
        return 0;

    /* Four things have to be true before any of the numbers are worth
       reading. A partition that is not FAT will fail one of them, and
       that matters more here than anywhere else in this system: on the
       other side of a wrong guess is somebody's disk. */
    if (bsbuf[510] != 0x55 || bsbuf[511] != 0xAA)
        return 0;
    if (bsbuf[0] != 0xEB && bsbuf[0] != 0xE9)
        return 0;
    if (le16(bsbuf + 11) != SECTOR)
        return 0;                       /* we speak 512-byte sectors only */
    uint32_t spc = bsbuf[13];
    if (!spc || (spc & (spc - 1)) || spc > 128)
        return 0;

    uint32_t reserved = le16(bsbuf + 14);
    uint32_t nfats = bsbuf[16];
    uint32_t root_entries = le16(bsbuf + 17);
    uint32_t total = le16(bsbuf + 19);
    uint32_t fat_secs = le16(bsbuf + 22);
    if (!reserved || !nfats || nfats > 4)
        return 0;
    if (!total)
        total = le32(bsbuf + 32);
    if (!fat_secs)
        fat_secs = le32(bsbuf + 36);
    if (!total || !fat_secs)
        return 0;

    uint32_t root_secs = (root_entries * ENTRY + SECTOR - 1) / SECTOR;
    uint32_t first_data = reserved + nfats * fat_secs + root_secs;
    if (first_data >= total)
        return 0;
    uint32_t clusters = (total - first_data) / spc;
    if (!clusters || !have_buffers())
        return 0;

    v->base = lba;
    v->sec_per_clus = spc;
    v->nfats = nfats;
    v->fat_start = lba + reserved;
    v->fat_sectors = fat_secs;
    v->root_entries = root_entries;
    v->root_start = v->fat_start + nfats * fat_secs;
    v->root_sectors = root_secs;
    v->data_start = lba + first_data;
    v->clusters = clusters;
    v->total_sectors = total;
    v->hint = 2;

    /* The count of clusters says which of the three this is, and the
       thresholds are the specification's, off-by-one included: they
       are what every other driver uses, so a volume sitting on the
       boundary is read the same way by everyone.
     *
     * With one exception, and it is not academic: a formatter TOLD to
     * make FAT32 makes it, even on a volume too small to need it - a
     * small stick formatted by hand, a card out of a camera. Such a
     * volume says so in a way that leaves no doubt: the sixteen-bit
     * "sectors per FAT" is zero, the thirty-two-bit one is not, and
     * there is no root directory of fixed size. Going by the cluster
     * count alone reads it as FAT16 and everything after that is
     * garbage - an empty directory on a stick full of files, which is
     * exactly how this was found. */
    int says32 = !le16(bsbuf + 22) && le32(bsbuf + 36) && !root_entries;

    if (says32)
        v->type = 32;
    else if (clusters < 4085)
        v->type = 12;
    else if (clusters < 65525)
        v->type = 16;
    else
        v->type = 32;

    if (v->type == 32) {
        if (root_entries || le16(bsbuf + 22)) {
            v->type = 0;
            return 0;
        }
        v->root_clus = le32(bsbuf + 44);
        if (v->root_clus < 2 || v->root_clus >= clusters + 2) {
            v->type = 0;
            return 0;
        }
        uint32_t fsi = le16(bsbuf + 48);
        v->fsinfo = fsi ? lba + fsi : 0;
        v->serial = le32(bsbuf + 67);
        memcpy(v->label, bsbuf + 71, 11);
    } else {
        v->serial = le32(bsbuf + 39);
        memcpy(v->label, bsbuf + 43, 11);
    }
    v->label[11] = '\0';
    for (int i = 10; i >= 0 && v->label[i] == ' '; i--)
        v->label[i] = '\0';

    /* One reading of the table settles whether these numbers describe
       a filesystem at all: the first entry holds the media byte, and
       it has to be the one the boot sector gave. */
    uint8_t m;
    if (tab_get(0, &m) < 0 || m != bsbuf[21]) {
        v->type = 0;
        return 0;
    }
    return 1;
}

/* --- Writing -------------------------------------------------------- */

/* The characters a short name may have. Everything else - spaces,
   anything above ASCII, the punctuation the specification reserves -
   forces a long name. */
static int short_ok(char c)
{
    if (c >= 'A' && c <= 'Z') return 1;
    if (c >= '0' && c <= '9') return 1;
    return c == '$' || c == '%' || c == '\'' || c == '-' || c == '_' ||
           c == '@' || c == '~' || c == '`' || c == '!' || c == '(' ||
           c == ')' || c == '{' || c == '}' || c == '^' || c == '#' ||
           c == '&';
}

/* Does this name fit into eight characters, a dot and three - so that
   a single entry says all of it? Reports as well whether the base and
   the extension were lower case, which the entry can record. */
static int fits_short(const char *name, uint8_t *out11, int *low_base,
                      int *low_ext)
{
    int i, len, dot = -1;
    int lb = 0, le = 0, ub = 0, ue = 0;

    for (i = 0; name[i]; i++)
        if (name[i] == '.')
            dot = i;
    len = i;
    if (!len || len > 12)
        return 0;
    if (dot == 0 || (dot >= 0 && len - dot - 1 > 3) || (dot < 0 && len > 8))
        return 0;
    if (dot > 8)
        return 0;

    memset(out11, ' ', 11);
    for (i = 0; i < len; i++) {
        char c = name[i];
        if (i == dot)
            continue;
        int ext = (dot >= 0 && i > dot);
        if (c >= 'a' && c <= 'z') {
            if (ext) le = 1; else lb = 1;
        } else if (c >= 'A' && c <= 'Z') {
            if (ext) ue = 1; else ub = 1;
        }
        if (!short_ok(upcase(c)))
            return 0;
        out11[ext ? 8 + (i - dot - 1) : i] = (uint8_t)upcase(c);
    }
    /* A name mixing cases inside one part cannot be recorded with two
       bits, so it needs a long entry after all */
    if ((lb && ub) || (le && ue))
        return 0;
    *low_base = lb;
    *low_ext = le;
    return 1;
}

/* A short name for something whose real name does not fit: six
   characters, a tilde and a number, plus the first three of the
   extension. The number is bumped until nothing in the directory
   answers to it. 0, or -1 when everything does. */
static int make_short(uint32_t dir, const char *name, uint8_t *out11)
{
    int dot = -1;
    uint32_t mix = 2166136261u;

    for (int i = 0; name[i]; i++) {
        if (name[i] == '.')
            dot = i;
        mix = (mix ^ (uint8_t)name[i]) * 16777619u;
    }

    /* After the first four, two characters and four digits made of the
       whole name, as Windows does it: a folder of screenshots has
       hundreds of names that begin alike, and trying every number in
       turn, each through the whole folder, would take longer with each */
    for (int num = 1; num < 1000; num++) {
        char text[16];
        int n = 0, limit = num < 5 ? 6 : 2;
        memset(out11, ' ', 11);
        for (int i = 0; name[i] && n < limit; i++) {
            if (i == dot)
                break;
            char c = upcase(name[i]);
            if (short_ok(c))
                out11[n++] = (uint8_t)c;
        }
        if (!n)
            out11[n++] = 'X';
        if (num >= 5) {
            uint32_t h = mix + (uint32_t)num * 2654435761u;
            for (int i = 0; i < 4; i++, h >>= 4)
                out11[n++] = (uint8_t)"0123456789ABCDEF"[(h >> 12) & 15];
        }
        out11[n++] = '~';
        out11[n] = (uint8_t)('0' + (num < 5 ? num : 1));
        if (dot >= 0) {
            int e = 0;
            for (int i = dot + 1; name[i] && e < 3; i++) {
                char c = upcase(name[i]);
                if (short_ok(c))
                    out11[8 + e++] = (uint8_t)c;
            }
        }
        short_text(out11, 0, 0, text);
        if (!lookup(dir, text, 0, 0, 0))
            return 0;
    }
    return -1;
}

/* Finds 'need' free entries next to each other, growing the directory
   when there are none. Hands back the sector index and the entry index
   inside it. */
static int find_slots(uint32_t dir, int need, uint32_t *sec_out, int *idx_out)
{
    uint32_t sec = 0, run_sec = 0;
    int run = 0, run_idx = 0, grow = 0;

    for (;;) {
        uint32_t lba = dir_sector(dir, sec, grow);
        if (!lba) {
            if (grow)
                return -1;               /* the volume is full */
            /* The directory ended. A fixed root cannot be made longer,
               and there is no honest way around that. */
            if (dir == 0 && v->type != 32)
                return -1;
            grow = 1;
            continue;
        }
        if (dir_load(lba) < 0)
            return -1;
        for (int i = 0; i < PER_SEC; i++) {
            uint8_t first = dirbuf[i * ENTRY];
            if (first == 0x00 || first == 0xE5) {
                if (!run) {
                    run_sec = sec;
                    run_idx = i;
                }
                if (++run == need) {
                    *sec_out = run_sec;
                    *idx_out = run_idx;
                    return 0;
                }
            } else {
                run = 0;
            }
        }
        sec++;
    }
}

/* Writes one entry into a directory at (sector index, entry index). */
static int put_entry(uint32_t dir, uint32_t sec, int idx, const uint8_t *ent)
{
    uint32_t lba = dir_sector(dir, sec, 1);
    if (!lba || dir_load(lba) < 0)
        return -1;
    memcpy(dirbuf + idx * ENTRY, ent, ENTRY);
    return dir_store(lba);
}

static void now_stamp(uint16_t *date, uint16_t *time)
{
    struct rtc_time t;
    rtc_read(&t);
    if (t.year < 1980)
        t.year = 1980;
    if (!t.month) t.month = 1;
    if (!t.day) t.day = 1;
    *date = (uint16_t)((((uint32_t)t.year - 1980) << 9) |
                       ((uint32_t)t.month << 5) | t.day);
    *time = (uint16_t)(((uint32_t)t.hour << 11) | ((uint32_t)t.min << 5) |
                       (t.sec / 2));
}

/* Creates an entry: the long-name pieces when the name needs them, and
   then the entry itself, which 'out' describes afterwards. 'old' is the
   entry being moved, whose attributes and times stay with it. 0 or
   -errno. */
static int create_entry(uint32_t dir, const char *name, int is_dir,
                        uint32_t clus, uint32_t size, const uint8_t *old,
                        struct fat_entry *out)
{
    uint8_t name11[11], e[ENTRY];
    uint16_t units[256], date, time;
    int low_base = 0, low_ext = 0;
    int chars = name_units(name, units);
    uint32_t sec;
    int idx;

    if (!chars)
        return -FS_EINVAL;
    int lfn = !fits_short(name, name11, &low_base, &low_ext);
    int pieces = lfn ? (chars + 12) / 13 : 0;
    if (lfn && make_short(dir, name, name11) < 0)
        return -FS_EEXIST;
    if (find_slots(dir, pieces + 1, &sec, &idx) < 0)
        return v->lost ? -FS_EIO : -FS_ENOSPC;

    uint8_t sum = short_sum(name11);
    for (int p = pieces; p >= 1; p--) {
        memset(e, 0, ENTRY);
        e[0] = (uint8_t)(p | (p == pieces ? 0x40 : 0));
        e[11] = ATTR_LFN;
        e[13] = sum;
        for (int i = 0; i < 13; i++) {
            int at = (p - 1) * 13 + i;
            uint16_t c;
            if (at < chars)
                c = units[at];
            else if (at == chars)
                c = 0;
            else
                c = 0xFFFF;
            put16(e + LFN_OFF[i], c);
        }
        if (put_entry(dir, sec, idx, e) < 0)
            return -FS_EIO;
        if (++idx == PER_SEC) {
            idx = 0;
            sec++;
        }
    }

    if (old) {
        memcpy(e, old, ENTRY);
    } else {
        memset(e, 0, ENTRY);
        e[11] = (uint8_t)(is_dir ? ATTR_DIR : ATTR_ARCH);
        now_stamp(&date, &time);
        put16(e + 14, time);
        put16(e + 16, date);
        put16(e + 18, date);
        put16(e + 22, time);
        put16(e + 24, date);
    }
    memcpy(e, name11, 11);
    e[12] = (uint8_t)((low_base ? 0x08 : 0) | (low_ext ? 0x10 : 0));
    put16(e + 26, (uint16_t)clus);
    put16(e + 20, (uint16_t)(clus >> 16));
    put32(e + 28, size);
    if (put_entry(dir, sec, idx, e) < 0)
        return -FS_EIO;
    if (out) {
        uint32_t pos = sec * PER_SEC + (uint32_t)idx, lba = 0;
        memset(out, 0, sizeof(*out));
        lba = dir_sector(dir, sec, 0);
        copy_name(out->name, name, FAT_NAME_MAX);
        if (lfn)
            short_name(e, out->alias);
        out->size = size;
        out->clus = clus;
        out->is_dir = (e[11] & ATTR_DIR) != 0;
        out->read_only = (e[11] & ATTR_RO) != 0;
        out->time = le16(e + 22);
        out->date = le16(e + 24);
        out->at_lba = lba;
        out->at_off = (uint32_t)idx * ENTRY;
        out->pos = pos;
    }
    return 0;
}

/* Takes the entry at 'pos' of a directory out, and the pieces of its
   long name in front of it: a piece left behind with nothing to belong
   to is exactly what makes another driver show a file that is not
   there. They may begin in the sector before. */
static int take_entry(uint32_t dir, uint32_t pos)
{
    uint32_t lba = dir_sector(dir, pos / PER_SEC, 0);
    if (!lba || dir_load(lba) < 0)
        return -1;
    uint8_t sum = short_sum(dirbuf + pos % PER_SEC * ENTRY);
    dirbuf[pos % PER_SEC * ENTRY] = 0xE5;
    for (int n = 0; n < LFN_PIECES && pos; n++) {
        pos--;
        if (pos % PER_SEC == PER_SEC - 1) {
            if (dir_store(lba) < 0)
                return -1;
            lba = dir_sector(dir, pos / PER_SEC, 0);
            if (!lba || dir_load(lba) < 0)
                return -1;
        }
        uint8_t *p = dirbuf + pos % PER_SEC * ENTRY;
        if (p[0] == 0xE5 || (p[11] & ATTR_LFN) != ATTR_LFN || p[13] != sum)
            break;
        int first = p[0] & 0x40;
        p[0] = 0xE5;
        if (first)
            break;
    }
    return dir_store(lba);
}

/* Changes the first cluster and the size of an entry already on the
   disk, which was changed just now. */
static int touch_entry(uint32_t lba, uint32_t off, uint32_t clus,
                       uint32_t size)
{
    uint16_t date, time;

    if (dir_load(lba) < 0)
        return -1;
    now_stamp(&date, &time);
    dirbuf[off + 11] |= ATTR_ARCH;
    put16(dirbuf + off + 18, date);
    put16(dirbuf + off + 22, time);
    put16(dirbuf + off + 24, date);
    put16(dirbuf + off + 26, (uint16_t)clus);
    put16(dirbuf + off + 20, (uint16_t)(clus >> 16));
    put32(dirbuf + off + 28, size);
    return dir_store(lba);
}

int fat_set_time(const struct fat_file *f, uint16_t date, uint16_t time)
{
    if (!v->type || !f->at_lba || dir_load(f->at_lba) < 0)
        return -1;
    put16(dirbuf + f->at_off + 22, time);
    put16(dirbuf + f->at_off + 24, date);
    return dir_store(f->at_lba);
}

/* --- Names in a directory ---------------------------------------------- */

int fat_make(uint32_t dir, const char *name, int is_dir,
             struct fat_entry *out)
{
    uint32_t fresh = 0;
    uint8_t d[ENTRY];
    uint16_t date, time;

    if (!v->type || run_flush() < 0)
        return -FS_EIO;
    if (is_dir) {
        fresh = alloc_cluster();
        if (!fresh)
            return v->lost ? -FS_EIO : -FS_ENOSPC;
        if (zero_cluster(fresh) < 0) {
            free_chain(fresh);
            return -FS_EIO;
        }

        /* Every directory but the root opens with itself and its
           parent. A parent that is the root is written as cluster
           zero even on FAT32, where the root has a real number -
           that is what the specification asks for and what every
           other driver expects to find. */
        now_stamp(&date, &time);
        dir_blank(clus_lba(fresh));
        memset(d, 0, ENTRY);
        memset(d, ' ', 11);
        d[0] = '.';
        d[11] = ATTR_DIR;
        put16(d + 22, time);
        put16(d + 24, date);
        put16(d + 26, (uint16_t)fresh);
        put16(d + 20, (uint16_t)(fresh >> 16));
        memcpy(dirbuf, d, ENTRY);
        d[1] = '.';
        put16(d + 26, (uint16_t)dir);
        put16(d + 20, (uint16_t)(dir >> 16));
        memcpy(dirbuf + ENTRY, d, ENTRY);
        if (dir_store(clus_lba(fresh)) < 0) {
            free_chain(fresh);
            return -FS_EIO;
        }
    }
    int r = create_entry(dir, name, is_dir, fresh, 0, 0, out);
    if (r < 0 && fresh)
        free_chain(fresh);
    if (fat_flush() < 0 && !r)
        r = -FS_EIO;
    fsinfo_unknown();
    return r;
}

int fat_take(uint32_t dir, const struct fat_entry *e)
{
    return v->type && take_entry(dir, e->pos) == 0 ? 0 : -FS_EIO;
}

int fat_empty(uint32_t dir)
{
    struct fat_entry e;
    uint32_t pos = 0;
    return !fat_next(dir, &pos, &e);
}

void fat_free(uint32_t clus)
{
    if (!v->type || clus < 2)
        return;
    run_flush();                 /* some of it may be bound for there */
    free_chain(clus);
    fat_flush();
    fsinfo_unknown();
}

int fat_move(uint32_t dir, const struct fat_entry *e, uint32_t to,
             const char *name, struct fat_entry *out)
{
    uint8_t old[ENTRY];

    if (!v->type || dir_load(e->at_lba) < 0)
        return -FS_EIO;
    memcpy(old, dirbuf + e->at_off, ENTRY);
    int r = create_entry(to, name, e->is_dir,
                         le16(old + 26) |
                             (v->type == 32 ? (uint32_t)le16(old + 20) << 16
                                            : 0),
                         le32(old + 28), old, out);
    if (r < 0)
        return r;
    if (take_entry(dir, e->pos) < 0)
        return -FS_EIO;
    if (e->is_dir && dir != to && e->clus >= 2) {
        /* its '..' */
        uint32_t lba = clus_lba(e->clus);
        if (dir_load(lba) < 0)
            return -FS_EIO;
        if (dirbuf[ENTRY] == '.' && dirbuf[ENTRY + 1] == '.') {
            put16(dirbuf + ENTRY + 26, (uint16_t)to);
            put16(dirbuf + ENTRY + 20, (uint16_t)(to >> 16));
            if (dir_store(lba) < 0)
                return -FS_EIO;
        }
    }
    if (fat_flush() < 0)
        return -FS_EIO;
    fsinfo_unknown();
    return 0;
}

/* --- Writing an open file ---------------------------------------------- */

/* The place in the run for sector 'lba' of a file, with what the file
   holds there when 'keep' says it matters. 0 = it cannot be read, or
   what was in the way could not be written. */
static uint8_t *run_sector(uint32_t lba, int keep)
{
    uint8_t *run = bufs[v - vols]->run;

    if (v->run_n && lba >= v->run_lba && lba < v->run_lba + v->run_n)
        return run + (lba - v->run_lba) * SECTOR;
    if (v->run_n && (lba != v->run_lba + v->run_n || v->run_n == RUN_SECTORS) &&
        run_flush() < 0)
        return 0;
    uint8_t *p = run + v->run_n * SECTOR;
    if (!keep)
        memset(p, 0, SECTOR);
    else if (lba >= v->seen_lba && lba < v->seen_lba + v->seen_n)
        memcpy(p, bufs[v - vols]->seen + (lba - v->seen_lba) * SECTOR, SECTOR);
    else if (fat_bread(lba, 1, p) < 0)
        return 0;
    return run_room(lba, 1);
}

/* 'len' bytes at 'off', from 'src' or zeros. How many were written. */
static uint32_t put_bytes(struct fat_file *f, uint32_t off,
                          const uint8_t *src, uint32_t len)
{
    uint32_t cbytes = v->sec_per_clus * SECTOR, done = 0;

    while (done < len) {
        uint32_t at = off + done, inside = at % SECTOR;
        uint32_t take = SECTOR - inside;
        if (take > len - done)
            take = len - done;
        uint32_t c = file_cluster(f, at / cbytes, 1);
        if (!c)
            break;
        uint8_t *p = run_sector(clus_lba(c) + at % cbytes / SECTOR,
                                take < SECTOR && at - inside < f->size);
        if (!p)
            break;
        if (src)
            memcpy(p + inside, src + done, take);
        else
            memset(p + inside, 0, take);
        done += take;
        if (at + take > f->size)
            f->size = at + take;
        f->dirty = 1;
    }
    return done;
}

int fat_file_write(struct fat_file *f, uint32_t off, const void *buf,
                   uint32_t len)
{
    if (!v->type)
        return -FS_EIO;
    if (len > 0xFFFFFFFFu - off)
        return -FS_EFBIG;        /* four gigabytes is all FAT can say */
    uint32_t gap = off > f->size ? off - f->size : 0;
    if (gap && put_bytes(f, f->size, 0, gap) != gap)
        return v->lost ? -FS_EIO : -FS_ENOSPC;
    uint32_t n = put_bytes(f, off, buf, len);
    if (n || !len)
        return (int)n;
    return v->lost || write_lost ? -FS_EIO : -FS_ENOSPC;
}

int fat_file_size(struct fat_file *f, uint32_t size)
{
    uint32_t cbytes = v->sec_per_clus * SECTOR;

    if (!v->type || run_flush() < 0)
        return -FS_EIO;
    if (size > f->size) {
        uint32_t gap = size - f->size;
        if (put_bytes(f, f->size, 0, gap) == gap)
            return 0;
        return v->lost ? -FS_EIO : -FS_ENOSPC;
    }
    if (size == f->size)
        return 0;
    if (!size) {
        /* The entry lets go of the clusters before they are anybody
           else's */
        uint32_t first = f->clus;
        f->clus = f->size = f->n = f->c = 0;
        if (f->at_lba && touch_entry(f->at_lba, f->at_off, 0, 0) < 0)
            return -FS_EIO;
        f->dirty = 0;
        if (first >= 2)
            free_chain(first);
        return 0;
    }
    uint32_t last = file_cluster(f, (size - 1) / cbytes, 0);
    if (!last)
        return -FS_EIO;
    uint32_t rest = chain_next(last);
    f->size = size;
    f->dirty = 1;
    if (rest >= 2 && !is_eoc(rest)) {
        if (chain_put(last, eoc_value()) < 0)
            return -FS_EIO;
        free_chain(rest);
    }
    return 0;
}

int fat_file_sync(struct fat_file *f)
{
    if (!v->type)
        return -FS_EIO;
    /* The contents, the table, and then the entry: a file whose entry
       says "these clusters" before the clusters hold anything is a
       file that reads as rubbish if the stick is pulled in between. */
    if (run_flush() < 0 || fat_flush() < 0)
        return -FS_EIO;
    if (f->dirty && f->at_lba &&
        touch_entry(f->at_lba, f->at_off, f->clus, f->size) < 0) {
        write_lost = 1;
        return -FS_EIO;
    }
    f->dirty = 0;
    fsinfo_unknown();
    return v->lost ? -FS_EIO : 0;
}

/* --- By path, for the installer and the shell ---------------------------
 *
 * Whoever writes this way and whoever has a file open (above) do not
 * know of each other: 'path_changes' is how the second learns that what
 * it knows about its file may no longer be so.
 */

int fat_mkdir(const char *path)
{
    char comp[FAT_NAME_MAX];
    struct fat_entry e;
    uint32_t cur = 0;
    const char *p = path;

    if (!v->type || !path)
        return -1;
    for (;;) {
        const char *rest = path_step(p, comp);
        if (!rest)
            break;
        if (lookup(cur, comp, &e, 0, 0)) {
            if (!e.is_dir)
                return -1;
            cur = e.clus;
            p = rest;
            continue;
        }

        if (fat_make(cur, comp, 1, &e) < 0)
            return -1;
        cur = e.clus;
        p = rest;
    }
    return 0;
}

int fat_write_file(const char *path, const void *data, uint32_t len)
{
    char last[FAT_NAME_MAX];
    uint32_t dir, at_lba = 0, at_off = 0;
    struct fat_entry e;
    const uint8_t *src = (const uint8_t *)data;

    if (!v->type || !path || run_flush() < 0)
        return -1;
    if (!walk_parent(path, &dir, last) || !last[0])
        return -1;
    path_changes++;

    int existed = lookup(dir, last, &e, &at_lba, &at_off);
    if (existed && e.is_dir)
        return -1;
    if (existed && e.clus >= 2)
        free_chain(e.clus);

    /* The contents first, the entry afterwards: a file whose entry
       says "these clusters" before the clusters hold anything is a
       file that reads as rubbish if the power goes out in between. */
    uint32_t first = 0, prev = 0, done = 0;
    while (done < len) {
        uint32_t c = alloc_cluster();
        if (!c)
            return -1;
        if (prev && chain_put(prev, c) < 0)
            return -1;
        if (!first)
            first = c;
        /* The cluster's sectors that hold data; the last one's tail is
           zeros rather than whatever the buffer held before */
        uint32_t take = len - done;
        if (take > v->sec_per_clus * SECTOR)
            take = v->sec_per_clus * SECTOR;
        uint32_t n = (take + SECTOR - 1) / SECTOR;
        uint8_t *p = run_room(clus_lba(c), n);
        if (!p)
            return -1;
        memcpy(p, src + done, take);
        memset(p + take, 0, n * SECTOR - take);
        done += take;
        prev = c;
    }
    if (run_flush() < 0 || fat_flush() < 0)
        return -1;

    if (existed) {
        if (touch_entry(at_lba, at_off, first, len) < 0)
            return -1;
    } else if (create_entry(dir, last, 0, first, len, 0, 0) < 0) {
        return -1;
    }
    if (fat_flush() < 0)
        return -1;
    fsinfo_unknown();
    return 0;
}

int fat_copy_file(const char *source, const char *target)
{
    struct fat_entry src, old;
    char last[FAT_NAME_MAX];
    uint32_t dir, at_lba = 0, at_off = 0;

    if (!v->type || !source || !target || !strcmp(source, target) ||
        run_flush() < 0 ||
        !fat_stat(source, &src) || src.is_dir ||
        !walk_parent(target, &dir, last) || !last[0])
        return -1;
    path_changes++;

    int existed = lookup(dir, last, &old, &at_lba, &at_off);
    if (existed && old.is_dir)
        return -1;

    if (existed) {
        if (touch_entry(at_lba, at_off, 0, 0) < 0)
            return -1;
        if (old.clus >= 2) {
            free_chain(old.clus);
            if (fat_flush() < 0)
                return -1;
            fsinfo_unknown();
        }
    }

    uint32_t first = 0, prev = 0;
    uint32_t source_clus = src.clus;
    uint32_t remaining = src.size;
    while (remaining) {
        if (source_clus < 2 || source_clus >= v->clusters + 2 ||
            is_eoc(source_clus))
            goto failed;

        uint32_t fresh = alloc_cluster();
        if (!fresh)
            goto failed;
        if (prev && chain_put(prev, fresh) < 0) {
            free_chain(fresh);
            goto failed;
        }
        if (!first)
            first = fresh;
        prev = fresh;

        /* The source cluster is read with one command straight into
           its place in the run, and goes out with its neighbours */
        uint32_t take = remaining;
        if (take > v->sec_per_clus * SECTOR)
            take = v->sec_per_clus * SECTOR;
        uint32_t n = (take + SECTOR - 1) / SECTOR;
        uint8_t *p = run_room(clus_lba(fresh), n);
        if (!p || fat_bread(clus_lba(source_clus), n, p) < 0)
            goto failed;
        memset(p + take, 0, n * SECTOR - take);
        remaining -= take;

        if (remaining)
            source_clus = chain_next(source_clus);
    }

    if (run_flush() < 0 || fat_flush() < 0)
        goto failed;
    if (existed) {
        if (touch_entry(at_lba, at_off, first, src.size) < 0)
            return -1;
    } else if (create_entry(dir, last, 0, first, src.size, 0, 0) < 0) {
        return -1;
    }
    if (fat_flush() < 0)
        return -1;
    fsinfo_unknown();
    return 0;

failed:
    v->run_n = 0;                /* what was gathered belongs to nobody now */
    if (first)
        free_chain(first);
    fat_flush();
    fsinfo_unknown();
    return -1;
}

int fat_unlink(const char *path)
{
    char last[FAT_NAME_MAX];
    uint32_t dir;
    struct fat_entry e;

    if (!v->type || !path)
        return -1;
    if (!walk_parent(path, &dir, last) || !last[0])
        return -1;
    if (!lookup(dir, last, &e, 0, 0) || e.is_dir || fat_take(dir, &e) < 0)
        return -1;
    path_changes++;
    fat_free(e.clus);
    if (fat_flush() < 0)
        return -1;
    return 0;
}

/* --- Making a filesystem ---------------------------------------------
 *
 * Everything above writes into a FAT that somebody else made. This
 * makes one, for two: a machine on which ThreadOS is to be the only
 * system needs an EFI partition, and an EFI partition has to be FAT or
 * the firmware will not read it; and a stick or a card that somebody
 * wants empty (kernel/format.c).
 *
 * FAT32, because that is what both are everywhere. And
 * FAT32 is not a flag one sets - it is a count of clusters above
 * 65524, exactly the rule mounting uses. So the size of a cluster is
 * chosen to put the count where it belongs, and a partition too small
 * for that is refused rather than formatted into something else and
 * called FAT32.
 */

/* How many sectors one copy of the table needs to describe the
   clusters that fit once the tables themselves are taken out. Each
   answer changes the question, so it is asked until it stops
   changing - three passes, always. */
static uint32_t fat32_table_size(uint32_t sectors, uint32_t reserved,
                                 uint32_t nfats, uint32_t spc)
{
    uint32_t fatsz = 1;
    for (int pass = 0; pass < 8; pass++) {
        uint32_t data = sectors - reserved - nfats * fatsz;
        uint32_t clusters = data / spc;
        uint32_t need = ((clusters + 2) * 4 + SECTOR - 1) / SECTOR;
        if (need <= fatsz)
            break;
        fatsz = need;
    }
    return fatsz;
}

static int make_fat32(uint32_t lba, uint32_t sectors, const char *label,
                      uint32_t serial)
{
    uint32_t reserved = 32;                /* what FAT32 uses everywhere */
    const uint32_t nfats = 2;
    uint32_t spc = 0, fatsz = 0, clusters = 0;

    /* The largest cluster that still leaves more than 65524 of them:
       fewer, bigger clusters mean a smaller table and less to zero,
       and the count is what makes this FAT32 at all. */
    for (uint32_t try = 64; try >= 1; try /= 2) {
        uint32_t f = fat32_table_size(sectors, 32, nfats, try);
        /* and the clusters begin on a multiple of their size: flash is
           written in pieces of its own, and a cluster across two of them
           costs both */
        uint32_t pad = (try - (lba + 32 + nfats * f) % try) % try;
        if (32 + pad + nfats * f >= sectors)
            continue;
        uint32_t c = (sectors - 32 - pad - nfats * f) / try;
        if (c >= 65525 + 16 && c < 0x0FFFFFF0u) {
            spc = try;
            reserved = 32 + pad;
            fatsz = f;
            clusters = c;
            break;
        }
    }
    if (!spc)
        return -1;                         /* too small to be a FAT32 */

    uint32_t fat_lba = lba + reserved;
    uint32_t data_lba = fat_lba + nfats * fatsz;

    /* The boot sector. Every field of it is read by somebody: the
       firmware, Windows, mtools - so the ones nobody here needs are
       filled with what everybody expects rather than with zeros. */
    memset(bsbuf, 0, SECTOR);
    bsbuf[0] = 0xEB;                       /* a jump, because a boot sector */
    bsbuf[1] = 0x58;
    bsbuf[2] = 0x90;
    memcpy(bsbuf + 3, "THREADOS", 8);
    put16(bsbuf + 11, SECTOR);
    bsbuf[13] = (uint8_t)spc;
    put16(bsbuf + 14, (uint16_t)reserved);
    bsbuf[16] = (uint8_t)nfats;
    put16(bsbuf + 17, 0);                  /* no fixed root - this is FAT32 */
    put16(bsbuf + 19, 0);
    bsbuf[21] = 0xF8;                      /* a fixed disk */
    put16(bsbuf + 22, 0);                  /* likewise: FAT32 says it below */
    put16(bsbuf + 24, 63);                 /* geometry nobody uses any more */
    put16(bsbuf + 26, 255);
    put32(bsbuf + 28, lba);                /* sectors before this partition */
    put32(bsbuf + 32, sectors);
    put32(bsbuf + 36, fatsz);
    put16(bsbuf + 40, 0);                  /* both copies in use, mirrored */
    put16(bsbuf + 42, 0);                  /* version 0.0 */
    put32(bsbuf + 44, 2);                  /* the root starts at cluster two */
    put16(bsbuf + 48, 1);                  /* FSInfo in the sector after this */
    put16(bsbuf + 50, 6);                  /* and a copy of all this at six */
    bsbuf[64] = 0x80;
    bsbuf[66] = 0x29;                      /* what follows is an id and a name */
    put32(bsbuf + 67, serial);
    uint8_t called[11];
    memset(called, ' ', 11);
    for (int i = 0; label[i] && i < 11; i++)
        called[i] = (uint8_t)upcase(label[i]);
    memcpy(bsbuf + 71, label[0] ? called : (const uint8_t *)"NO NAME    ", 11);
    memcpy(bsbuf + 82, "FAT32   ", 8);
    put16(bsbuf + 510, 0xAA55);
    if (fat_bwrite(lba, 1, bsbuf) < 0)
        return -1;
    if (fat_bwrite(lba + 6, 1, bsbuf) < 0)  /* the copy the format asks for */
        return -1;

    /* FSInfo. We know exactly how much is free at this moment, so we
       say it - the point of writing "unknown" elsewhere is that we had
       not counted, and here we have. */
    memset(datbuf, 0, SECTOR);
    put32(datbuf, 0x41615252u);
    put32(datbuf + 484, 0x61417272u);
    put32(datbuf + 488, clusters - 1);     /* the root took one */
    put32(datbuf + 492, 3);                /* look for the next one there */
    put32(datbuf + 508, 0xAA550000u);
    if (fat_bwrite(lba + 1, 1, datbuf) < 0)
        return -1;
    if (fat_bwrite(lba + 7, 1, datbuf) < 0)
        return -1;

    /* The tables, zeroed, then their first three entries: the media
       byte, the end-of-chain mark, and the root directory's single
       cluster. */
    uint8_t *zeros = bufs[v - vols]->run;
    memset(zeros, 0, sizeof(bufs[0]->run));
    for (uint32_t i = 0; i < nfats * fatsz; i += RUN_SECTORS) {
        uint32_t n = nfats * fatsz - i;
        if (n > RUN_SECTORS)
            n = RUN_SECTORS;
        if (fat_bwrite(fat_lba + i, n, zeros) < 0)
            return -1;
    }
    memset(datbuf, 0, SECTOR);
    put32(datbuf, 0x0FFFFFF8u);
    put32(datbuf + 4, 0x0FFFFFFFu);
    put32(datbuf + 8, 0x0FFFFFFFu);        /* cluster two: the root, and done */
    for (uint32_t f = 0; f < nfats; f++)
        if (fat_bwrite(fat_lba + f * fatsz, 1, datbuf) < 0)
            return -1;

    /* And the root directory itself, empty. A directory that has never
       been written is a directory full of whatever was on the disk
       before, and the first entry of that is read as a file. */
    if (fat_bwrite(data_lba, spc, zeros) < 0)
        return -1;
    if (label[0]) {
        /* and the name, whose first place this is: the boot sector's is
           a copy that Windows does not look at */
        memset(datbuf, 0, SECTOR);
        memcpy(datbuf, called, 11);
        datbuf[11] = 0x08;
        if (fat_bwrite(data_lba, 1, datbuf) < 0)
            return -1;
    }
    return 0;
}

int fat_mkfs_on(int disk, uint32_t lba, uint32_t sectors, const char *label,
                uint32_t serial)
{
    fat_umount();
    fat_put_away(disk);
    if (disk < 0 || disk >= blk_count() || !sectors || !have_buffers())
        return -1;
    /* Whoever knows the disk by what was on it: that is gone */
    blk_rewritten(disk);
    v->disk = disk;
    int r = make_fat32(lba, sectors, label ? label : "", serial);
    v->disk = -1;
    blk_rewritten(disk);
    return r;
}

int fat_mkfs(uint32_t lba, uint32_t sectors, const char *label)
{
    if (!blk_present())
        return -1;
    return fat_mkfs_on(blk_current(), lba, sectors, label,
                       lba ^ sectors ^ 0x50524F54u);
}

/* The old spelling: mount from the disk in use. Everything that knew of
   one disk keeps working, and nothing had to learn a new word. */
int fat_mount(uint32_t lba)
{
    return fat_mount_on(blk_current(), lba);
}
