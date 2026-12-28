/* The journal - what a crash is not to cut in half, written twice
 *
 * TFS4 kept a crash harmless by the order of its writes: what could be
 * found on the disk afterwards was space nobody owned, or a file with
 * one name too many - never damage, but an e2fsck to run, and a count
 * of every bitmap at the next start. With a journal nothing is left
 * over. All the blocks a call changed - an inode, its directory, two
 * bitmaps, the counts - reach the disk together or not at all: first
 * into the journal, a stretch of the disk of its own, with a block at
 * the end that says the transaction is whole; and only then, one by
 * one, to their places. A start after a crash copies what is whole
 * from the journal to where it belongs, and is done.
 *
 * The format is ext3's (JBD, written here from its description in the
 * kernel.org "ext4 Data Structures and Algorithms" pages, not from
 * Linux's code), so that e2fsck knows what to do with a disk that never
 * came back to ThreadOS. Everything in it is big-endian. The first
 * block is the journal's superblock: where the oldest transaction still
 * needed begins, and its number. A transaction is descriptor blocks,
 * each followed by the blocks it lists, and a commit block; every block
 * of the journal's own begins with a magic number and the transaction's
 * number, and a file system's block that happens to begin with that
 * number has it taken out and its descriptor told so.
 *
 * Files' own bytes do not go through it (ext3's "ordered" mode): they
 * are written to their places before the transaction that makes them
 * part of a file.
 *
 * Kept simple in one respect: the journal has one transaction in it
 * that matters, the last. The next one is written after it, not over
 * it, and takes its place once everything the last one has is where it
 * belongs. A block freed and given to a file can then never be
 * overwritten by a replay of what it was before, so this writes none of
 * the "revoke" records Linux needs for that - only reads them, in a
 * journal Linux left.
 */

#include "include/journal.h"
#include "include/bcache.h"
#include "include/heap.h"
#include "include/string.h"
#include "include/printk.h"

#define MAGIC          0xC03B3998u
#define T_DESCRIPTOR   1
#define T_COMMIT       2
#define T_SUPER_1      3
#define T_SUPER_2      4
#define T_REVOKE       5

/* of a block in a descriptor's list */
#define TAG_ESCAPED    1             /* it began with the magic number */
#define TAG_SAME_UUID  2             /* no UUID follows this one */
#define TAG_LAST       8

#define INCOMPAT_REVOKE 1u
#define MIN_LEN        1024u         /* the format's own least */
#define ALL            0xFFFFFFFFu

/* Blocks gathered into one write, on their way into the journal */
#define RUN            32u

static struct {
    int open;
    uint32_t base, bs, spb, blocks;
    const uint32_t *map;
    uint32_t len, first;
    uint32_t at;                     /* where the next transaction goes */
    uint32_t tid;                    /* and its number */
    int empty;                       /* the superblock says: nothing here */
    uint8_t *raw, *stage;            /* RUN blocks, page-aligned */
    uint32_t staged, stage_at;       /* ... and the disk block they go to */
    uint32_t n_trans, n_logged;
} j;

static uint8_t sb[4096];             /* the journal's superblock */
static uint8_t blk[4096], tags[4096];

static uint32_t be32(const uint8_t *p)
{
    return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 |
           (uint32_t)p[2] << 8 | p[3];
}

static void put32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v >> 24);
    p[1] = (uint8_t)(v >> 16);
    p[2] = (uint8_t)(v >> 8);
    p[3] = (uint8_t)v;
}

static void put_head(uint8_t *p, uint32_t type, uint32_t tid)
{
    put32(p, MAGIC);
    put32(p + 4, type);
    put32(p + 8, tid);
}

/* Block numbers of the file system, past the cache */
static int fs_read(uint32_t b, void *buf)
{
    return bc_raw_read(j.base + b * j.spb, j.spb, buf);
}

static int fs_write(uint32_t b, const void *buf)
{
    return bc_raw_write(j.base + b * j.spb, j.spb, buf);
}

static uint32_t after(uint32_t p)
{
    return p + 1 >= j.len ? j.first : p + 1;
}

/* --- the superblock --------------------------------------------------- */

void jnl_format(uint8_t *out, uint32_t bs, uint32_t len, const uint8_t *uuid)
{
    memset(out, 0, bs);
    put_head(out, T_SUPER_2, 0);
    put32(out + 12, bs);
    put32(out + 16, len);
    put32(out + 20, 1);              /* the first block of the log */
    put32(out + 24, 1);              /* the first transaction's number */
    memcpy(out + 48, uuid, 16);
    put32(out + 64, 1);              /* file systems that use it */
}

/* Where the oldest transaction still needed is (0: there is none), and
   the number it has - or the next one will have */
static int put_super(uint32_t start, uint32_t tid)
{
    put32(sb + 24, tid);
    put32(sb + 28, start);
    return fs_write(j.map[0], sb);
}

void jnl_close(void)
{
    kfree(j.raw);
    j.raw = 0;
    j.open = 0;
}

int jnl_open(uint32_t base, uint32_t bs, uint32_t blocks,
             const uint32_t *map, uint32_t len, const char **why)
{
    jnl_close();
    j.base = base;
    j.bs = bs;
    j.spb = bs / 512;
    j.blocks = blocks;
    j.map = map;
    j.len = len;
    *why = "cannot be read";
    if (fs_read(map[0], sb) < 0)
        return -1;
    uint32_t type = be32(sb + 4);
    *why = "has no superblock of its own";
    if (be32(sb) != MAGIC || (type != T_SUPER_1 && type != T_SUPER_2) ||
        be32(sb + 12) != bs)
        return -1;
    /* a first version's has no feature words, whatever is there */
    *why = "uses a feature this does not know";
    if (type == T_SUPER_2 &&
        ((be32(sb + 40) & ~INCOMPAT_REVOKE) || be32(sb + 44)))
        return -1;
    *why = "does not hold together";
    uint32_t said = be32(sb + 16);
    j.first = be32(sb + 20);
    if (said < MIN_LEN || said > len || !j.first || j.first >= said / 2 ||
        be32(sb + 28) >= said)
        return -1;
    j.len = said;
    j.at = j.first;
    j.tid = be32(sb + 24);
    j.empty = !be32(sb + 28);
    *why = "has no memory to work in";
    j.raw = kmalloc((RUN + 1) * bs);
    if (!j.raw)
        return -1;
    /* aligned as the disks want a buffer (kernel/xhci.c cuts at 64 KiB) */
    j.stage = (uint8_t *)(((uintptr_t)j.raw + bs - 1) & ~(uintptr_t)(bs - 1));
    j.staged = 0;
    j.open = 1;
    *why = "";
    return 0;
}

int jnl_wipe(void)
{
    if (j.empty)
        return 0;
    /* past anything a transaction not finished may have left */
    j.tid += 2;
    if (put_super(0, j.tid) < 0)
        return -1;
    j.empty = 1;
    j.at = j.first;
    return 0;
}

/* --- reading it back ---------------------------------------------------- */

/* Blocks a later transaction gave away: not to be written by those up
   to and including it. An open hash, sized when they are counted. */
static struct { uint32_t block, tid; } *revoked;
static uint32_t rmask;

static uint32_t rslot(uint32_t b)
{
    uint32_t i = (b * 2654435761u) & rmask;
    while (revoked[i].tid != 0 && revoked[i].block != b)
        i = (i + 1) & rmask;
    return i;
}

/* Transaction numbers go round */
static int not_before(uint32_t a, uint32_t b)
{
    return (int32_t)(a - b) >= 0;
}

/* The list in descriptor 'd', one block after another: *off from 0; 1
   and the block's number and flags, 0 at its end */
static int next_tag(const uint8_t *d, uint32_t *off, uint32_t *b,
                    uint32_t *flags)
{
    if (!*off)
        *off = 12;
    else if (*flags & TAG_LAST)
        return 0;
    if (*off + 8 > j.bs)
        return 0;
    *b = be32(d + *off);
    *flags = be32(d + *off + 4) & 0xFFFF;
    *off += 8;
    if (!(*flags & TAG_SAME_UUID))
        *off += 16;
    return 1;
}

/* One walk over the transactions from the superblock's start on, up to
   number 'end' (exclusive; with 'find', until one is not whole, whose
   number comes back in *end). do_what 0: only walk, counting revoke
   records; 1: note them; 2: put the blocks into their places. */
static int walk(int do_what, int find, uint32_t *end, uint32_t *count)
{
    uint32_t p = be32(sb + 28), tid = be32(sb + 24);
    uint32_t whole = tid, seen = 0;
    if (p < j.first)
        return -1;
    while (seen < j.len && (find || tid != *end)) {
        if (fs_read(j.map[p], blk) < 0)
            return -1;
        if (be32(blk) != MAGIC || be32(blk + 8) != tid)
            break;
        uint32_t type = be32(blk + 4);
        p = after(p);
        seen++;
        if (type == T_COMMIT) {
            whole = ++tid;
        } else if (type == T_REVOKE) {
            uint32_t n = be32(blk + 12);
            for (uint32_t o = 16; o + 4 <= n && o + 4 <= j.bs; o += 4) {
                uint32_t b = be32(blk + o);
                if (do_what == 0) {
                    ++*count;
                } else if (do_what == 1) {
                    uint32_t s = rslot(b);
                    if (!revoked[s].tid || not_before(tid, revoked[s].tid)) {
                        revoked[s].block = b;
                        revoked[s].tid = tid ? tid : 1;
                    }
                }
            }
        } else if (type == T_DESCRIPTOR) {
            memcpy(tags, blk, j.bs);
            uint32_t off = 0, b = 0, flags = 0;
            while (seen < j.len && next_tag(tags, &off, &b, &flags)) {
                uint32_t from = j.map[p];
                p = after(p);
                seen++;
                if (do_what != 2)
                    continue;
                uint32_t s = rslot(b);
                if (revoked[s].tid && not_before(revoked[s].tid, tid))
                    continue;
                /* a journal is input like the rest of a disk: nothing
                   it says is written outside the file system, nor over
                   the journal's own superblock */
                if (b >= j.blocks || b == j.map[0])
                    continue;
                if (fs_read(from, blk) < 0)
                    return -1;
                if (flags & TAG_ESCAPED)
                    put32(blk, MAGIC);
                if (fs_write(b, blk) < 0)
                    return -1;
                ++*count;
            }
        } else {
            break;
        }
    }
    if (find)
        *end = whole;
    return 0;
}

int jnl_replay(uint32_t *written)
{
    *written = 0;
    if (!j.open)
        return -1;
    if (j.empty)
        return 0;
    uint32_t begin = be32(sb + 24), end = begin, records = 0;
    if (walk(0, 1, &end, &records) < 0)
        return -1;
    int r = 0;
    if (end != begin) {
        uint32_t size = 16;
        while (size < records * 2)
            size <<= 1;
        revoked = kmalloc(size * sizeof(*revoked));
        if (!revoked)
            return -1;
        memset(revoked, 0, size * sizeof(*revoked));
        rmask = size - 1;
        uint32_t none = 0;
        r = walk(1, 0, &end, &none);
        if (r == 0)
            r = walk(2, 0, &end, written);
        kfree(revoked);
        revoked = 0;
    }
    /* in their places, on the medium, before the journal forgets them;
       and the numbers go on past the one that may have been begun */
    if (r < 0 || bc_disk_flush() < 0)
        return -1;
    j.tid = end + 1;
    if (put_super(0, j.tid) < 0 || bc_disk_flush() < 0)
        return -1;
    j.empty = 1;
    j.at = j.first;
    return (int)(end - begin);
}

/* --- writing it ------------------------------------------------------------ */

/* Blocks one descriptor lists: a header, eight bytes each, a UUID after
   the first */
static uint32_t per_descriptor(void)
{
    return (j.bs - 12 - 16) / 8;
}

uint32_t jnl_room(void)
{
    /* half of the log at most, so that a transaction never reaches the
       one before it, which is still the one a crash comes back to */
    uint32_t half = (j.len - j.first) / 2 - 1;     /* less its commit block */
    return half - (half + per_descriptor()) / (per_descriptor() + 1);
}

static int stage_out(void)
{
    uint32_t n = j.staged;
    j.staged = 0;
    return n ? bc_raw_write(j.base + j.stage_at * j.spb, n * j.spb, j.stage)
             : 0;
}

/* The next block of the log: where to put what goes there. Blocks that
   follow each other on the disk are written together. */
static uint8_t *log_next(int *err)
{
    uint32_t b = j.map[j.at];
    if (j.staged == RUN || (j.staged && b != j.stage_at + j.staged))
        *err |= stage_out() < 0;
    if (!j.staged)
        j.stage_at = b;
    j.at = after(j.at);
    j.n_logged++;
    return j.stage + j.staged++ * j.bs;
}

int jnl_commit(void)
{
    uint32_t left = bc_held(), start = j.at, at = 0;
    if (!j.open || !left)
        return 0;
    int err = 0, bad = 0;
    /* The files' bytes this transaction speaks of, and what the last
       one has and its places do not: on the medium, both, before the
       superblock lets go of the last one */
    bc_sync_some(ALL, 0, &err);
    if (bc_unflushed() && bc_disk_flush() < 0)
        err = -1;
    bad |= put_super(start, j.tid) < 0;
    j.empty = 0;
    while (left) {
        uint32_t n = left < per_descriptor() ? left : per_descriptor();
        /* the descriptor is made aside: its blocks follow it into the
           same buffer, which may be written out under it */
        memset(tags, 0, j.bs);
        put_head(tags, T_DESCRIPTOR, j.tid);
        uint32_t off = 12, look = at, b;
        for (uint32_t k = 0; k < n; k++) {
            const uint8_t *data = bc_held_next(&look, &b);
            put32(tags + off, b);
            put32(tags + off + 4, (be32(data) == MAGIC ? TAG_ESCAPED : 0) |
                                  (k ? TAG_SAME_UUID : 0) |
                                  (k == n - 1 ? TAG_LAST : 0));
            off += k ? 8 : 24;
            if (!k)
                memcpy(tags + off - 16, sb + 48, 16);
        }
        memcpy(log_next(&bad), tags, j.bs);
        for (uint32_t k = 0; k < n; k++) {
            uint8_t *to = log_next(&bad);
            memcpy(to, bc_held_next(&at, &b), j.bs);
            if (be32(to) == MAGIC)
                put32(to, 0);
        }
        left -= n;
    }
    bad |= stage_out() < 0;
    bad |= bc_disk_flush() < 0;
    /* whole, once this is there: and it is not to be there before the
       rest is, which is what the flush before it is for */
    if (!bad) {
        uint8_t *c = log_next(&bad);
        memset(c, 0, j.bs);
        put_head(c, T_COMMIT, j.tid);
        bad |= stage_out() < 0;
        bad |= bc_disk_flush() < 0;
    }
    bc_held_done();
    j.tid++;
    j.n_trans++;
    if (bad)
        printk("[ !! ] TFS4: the disk refused a transaction of the journal\n");
    return bad || err ? -1 : 0;
}

void jnl_stats(uint32_t *transactions, uint32_t *logged)
{
    *transactions = j.n_trans;
    *logged = j.n_logged;
}
