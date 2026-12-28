/* Making a stick or a card empty
 *
 * What a computer, a camera and a television all find is a medium with
 * a table of the old kind, one partition in it, and FAT32 or exFAT in
 * that. This makes such a one of whatever was there before: several
 * partitions, a system's installer, a file system nobody here reads.
 *
 * The order is what a stick pulled out in the middle is left with. The
 * beginning goes first, and with it the old table, so from then on
 * nothing on the medium claims to be anything; the table is written
 * last, once there is a volume to name in it. In between it is a medium
 * with no format, which can be formatted.
 */

#include "include/format.h"
#include "include/blk.h"
#include "include/exfat.h"
#include "include/fat.h"
#include "include/fs.h"
#include "include/random.h"
#include "include/string.h"

#define SECTOR 512
#define MIB 2048                 /* sectors */
#define PIECE 128                /* sectors */
#define GPT_COPY 34              /* a GPT keeps a second one at the end */

/* What is written next, from the first time a medium is made empty on
   (blk_memory) */
static uint8_t *piece;

static void put32(uint8_t *p, uint32_t v)
{
    for (int i = 0; i < 4; i++)
        p[i] = (uint8_t)(v >> (8 * i));
}

/* Where the partition starts. On a card that is where the SD
   Association's own formatter puts it: the flash behind it is erased in
   pieces of 4 MB, and the volume's first cluster lies where one begins. */
static uint32_t start_on(int disk)
{
    return blk_is_card(disk) ? 4 * MIB : MIB;
}

static int fits(int disk, int kind)
{
    uint32_t all = blk_sectors_of(disk), start = start_on(disk);

    if (all < start + 4 * MIB)
        return 0;
    /* FAT32 is a count of clusters, no fewer than 65525, and the
       smallest of them is a sector: with their table and what makes the
       first of them start on a round number, 34 MB */
    return kind == FORMAT_EXFAT || all - start >= 34 * MIB;
}

static int may_be_called(int kind, const char *name)
{
    int units = 0;               /* of UTF-16 */

    for (const uint8_t *p = (const uint8_t *)name; *p; p++) {
        if (*p < 0x20 || *p == 0x7F)
            return 0;
        for (const char *no = "\"*+,./:;<=>?[\\]|"; *no; no++)
            if (*p == (uint8_t)*no)
                return 0;
        /* FAT writes a name in the code page of whoever made it, and
           what is not in ASCII reads differently on the next computer */
        if (*p >= 0x80 && kind == FORMAT_FAT32)
            return 0;
        if ((*p & 0xC0) != 0x80)
            units += *p >= 0xF0 ? 2 : 1;
    }
    return units <= 11 && name[0] != ' ';
}

int format_may(int disk, int kind, const char *name)
{
    if ((kind != FORMAT_FAT32 && kind != FORMAT_EXFAT) ||
        !may_be_called(kind, name))
        return FS_EINVAL;
    if (!fits(disk, kind))
        return FS_ENOSPC;
    if (!piece && !(piece = blk_memory(PIECE * SECTOR)))
        return FS_EIO;
    /* A card with its switch at LOCK says so to whoever writes. What is
       there already is written, so this may still be a no. */
    if (blk_read_on(disk, 0, 1, piece) < 0)
        return FS_EIO;
    return blk_write_on(disk, 0, 1, piece) < 0 ? FS_EROFS : 0;
}

static int clear(int disk, uint32_t lba, uint32_t sectors)
{
    memset(piece, 0, PIECE * SECTOR);
    while (sectors) {
        uint32_t n = sectors < PIECE ? sectors : PIECE;
        if (blk_write_on(disk, lba, n, piece) < 0)
            return -1;
        lba += n;
        sectors -= n;
    }
    return 0;
}

static int write_table(int disk, int kind, uint32_t start, uint32_t sectors)
{
    uint8_t *e = piece + 446;

    memset(piece, 0, SECTOR);
    /* Windows tells disks apart by this number */
    random_bytes(piece + 440, 4);
    piece[440] |= 1;
    /* Cylinders and heads say "past what can be said here": everything
       reads the two numbers after them */
    memcpy(e + 1, "\xFE\xFF\xFF", 3);
    memcpy(e + 5, "\xFE\xFF\xFF", 3);
    e[4] = kind == FORMAT_EXFAT ? 0x07 : 0x0C;
    put32(e + 8, start);
    put32(e + 12, sectors);
    piece[510] = 0x55;
    piece[511] = 0xAA;
    return blk_write_on(disk, 0, 1, piece);
}

int format_medium(int disk, int kind, const char *name)
{
    uint32_t all = blk_sectors_of(disk), start = start_on(disk);
    uint32_t sectors = all - start, serial;
    int r = -1;

    if (!piece)
        return FS_EIO;             /* nobody asked format_may */
    /* Two sticks with one number would be one stick to Windows */
    random_bytes(&serial, sizeof(serial));
    if (clear(disk, 0, MIB) == 0 &&
        clear(disk, all - GPT_COPY, GPT_COPY) == 0 &&
        (kind == FORMAT_EXFAT
             ? exfat_make_volume(disk, start, sectors, name, serial)
             : fat_mkfs_on(disk, start, sectors, name, serial)) == 0) {
        blk_flush_on(disk);
        r = write_table(disk, kind, start, sectors);
        blk_flush_on(disk);
    }
    blk_rewritten(disk);
    return r < 0 ? FS_EIO : 0;
}
