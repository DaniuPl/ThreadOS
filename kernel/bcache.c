/* The block cache - TFS4's blocks in memory, written back in order
 *
 * Until this, every change reached the disk before the call that made
 * it returned, and the order of a file system's writes was simply the
 * order of its code: an inode before the entry that names it, an entry
 * gone before its inode is freed - so that a machine switched off at
 * any moment left a disk e2fsck finds things leaked on, never one with
 * a name for nothing or a block in two files. It also made a file
 * written in small pieces cost several disk writes a piece: a
 * screenshot, 1.4 MB in 600 writes, was some four thousand.
 *
 * Here a write lands in memory and reaches the disk later - when the
 * system has been quiet for a moment, at 'sync', before the power goes,
 * or when its frame is wanted for another block. Several writes to one
 * block become one. The order a crash depends on is kept by edges the
 * file system declares, as in BSD's soft updates, much simplified: an
 * edge "P after D" holds back P's content until D's, as it was when the
 * edge was made, is on the disk. Writing P writes everything it must
 * follow first; an edge to a block written since (or dropped) has
 * nothing left to wait for. The graph never has a cycle - an edge that
 * would close one is not made, and its target is written there and
 * then instead - so writing always ends.
 *
 * A block is named by its number in the file system, and an edge by
 * the number of its target and of that target's dirty spell: a block
 * cleaned and dirtied again is a new spell, and an edge to the old one
 * is satisfied. That lets edges outlive the entries they point at
 * without a list of who points where.
 *
 * A disk with a write cache of its own may put writes on the medium in
 * any order, so a block that follows another is not written until the
 * disk has been told to empty that cache (a flush) since its
 * predecessor went - once per run of ordered writes, not per block.
 *
 * With a journal (kernel/journal.c) the order is kept another way.
 * What the journal is to carry - everything but the files' own bytes -
 * is held: changed here, and written to its place on the disk by nobody
 * until a transaction with it is in the journal (bc_hold). From then
 * on it is an ordinary dirty block, written when it suits, and it must
 * be written before the transaction after it takes the journal over;
 * so a block changed again before it went is written first, as the
 * journal has it, and only then changed. Edges have nothing left to
 * say, and none are made.
 *
 * Every block has a page frame of its own from the low, device-reach
 * memory (pmm_alloc_frame), so a frame is a buffer the disk can be
 * given as it is. How many is a thirty-second of the RAM, between 32
 * and 8192 frames.
 */

#include "include/bcache.h"
#include "include/blk.h"
#include "include/pmm.h"
#include "include/heap.h"
#include "include/pit.h"
#include "include/string.h"

#define NONE 0xFFFFFFFFu
#define CAP_MIN 32u
#define CAP_MAX 8192u
/* How far a search for a cycle goes before it takes one for granted
   (and writes the target instead of making the edge) */
#define REACH_LIMIT 256u
/* How far from the least recently used end eviction looks for a block
   it can take without writing anything */
#define CLEAN_LOOK 64u

struct ent {
    uint32_t block;
    uint8_t *data;
    uint32_t prev, next;         /* the LRU list, the newest at its head */
    uint32_t hnext;              /* the hash chain, or the free list */
    uint32_t seq;                /* the dirty spell; 0 = as on the disk */
    uint32_t edges;              /* what it must follow: an edge list */
    uint32_t mark;               /* a search's visit stamp */
    uint32_t wgen;               /* the disk flush its last write came before */
    uint8_t used;
    uint8_t ordered;             /* follows a write the disk may not have kept */
    uint8_t hold;                /* what a journal has to do with it */
};

#define HELD   1                 /* changed since the last transaction */
#define LOGGED 2                 /* in the journal, and not in its place yet */

struct edge {
    uint32_t to;                 /* the block it must follow */
    uint32_t seq;                /* that block's dirty spell */
    uint32_t next;
};

static struct ent *ents;
static uint32_t cap, nents, limit;
static uint32_t *hash, hmask;
static struct edge *edges;
static uint32_t ecap, efree;
static uint32_t *stack;
static uint32_t lru_head = NONE, lru_tail = NONE, free_ents = NONE;
static uint32_t spell, ndirty, stamp;
static uint32_t last_write, first_dirty;
static int ready, disk = -1;
static int holding;              /* a journal keeps the order */
static uint32_t nheld;
static int lost;                 /* a write failed that nobody was told of */
static uint32_t base, spb, bs, nblocks;
static uint32_t n_written, n_hits, n_misses, n_errors, n_barriers;
/* Disk flushes so far, and whether anything was written since the last */
static uint32_t gen = 1;
static int unflushed;

/* --- the disk, the cache's own whichever one is in use ---------------- */

/* The cache's own disk by its number, not the disk in use: the FAT
   code points the block layer at a stick for the length of one of its
   reads, and the cache writes back at moments of its own choosing -
   from another core, too - and must not write a file system's block
   onto somebody's stick */
static int which(void)
{
    return disk >= 0 ? disk : blk_current();
}

static int on_disk(int write, uint32_t lba, uint32_t n, void *buf)
{
    return write ? blk_write_on(which(), lba, n, buf)
                 : blk_read_on(which(), lba, n, buf);
}

int bc_raw_read(uint32_t lba, uint32_t count, void *buf)
{
    return on_disk(0, lba, count, buf);
}

int bc_raw_write(uint32_t lba, uint32_t count, const void *buf)
{
    unflushed = 1;               /* a block that follows it waits too */
    return on_disk(1, lba, count, (void *)buf);
}

int bc_disk_flush(void)
{
    int r = blk_flush_on(which());
    gen++;
    unflushed = 0;
    return r;
}

static int io(int write, uint32_t i)
{
    if (write && ents[i].ordered && unflushed) {
        bc_disk_flush();
        n_barriers++;
    }
    int r = on_disk(write, base + ents[i].block * spb, spb, ents[i].data);
    if (write) {
        ents[i].ordered = 0;
        ents[i].wgen = gen;
        unflushed = 1;
    }
    return r;
}

/* --- finding a block -------------------------------------------------- */

static uint32_t slot_of(uint32_t b)
{
    return (b * 2654435761u) & hmask;
}

static uint32_t lookup(uint32_t b)
{
    for (uint32_t i = hash[slot_of(b)]; i != NONE; i = ents[i].hnext)
        if (ents[i].block == b)
            return i;
    return NONE;
}

static void hash_add(uint32_t i)
{
    uint32_t h = slot_of(ents[i].block);
    ents[i].hnext = hash[h];
    hash[h] = i;
}

static void hash_remove(uint32_t i)
{
    uint32_t *at = &hash[slot_of(ents[i].block)];
    while (*at != NONE && *at != i)
        at = &ents[*at].hnext;
    if (*at == i)
        *at = ents[i].hnext;
}

static void lru_unlink(uint32_t i)
{
    if (ents[i].prev != NONE)
        ents[ents[i].prev].next = ents[i].next;
    else
        lru_head = ents[i].next;
    if (ents[i].next != NONE)
        ents[ents[i].next].prev = ents[i].prev;
    else
        lru_tail = ents[i].prev;
    ents[i].prev = ents[i].next = NONE;
}

static void lru_front(uint32_t i)
{
    ents[i].prev = NONE;
    ents[i].next = lru_head;
    if (lru_head != NONE)
        ents[lru_head].prev = i;
    lru_head = i;
    if (lru_tail == NONE)
        lru_tail = i;
}

/* --- edges ------------------------------------------------------------- */

static void edge_free(uint32_t e)
{
    edges[e].next = efree;
    efree = e;
}

static void edges_drop(uint32_t i)
{
    uint32_t e = ents[i].edges;
    while (e != NONE) {
        uint32_t n = edges[e].next;
        edge_free(e);
        e = n;
    }
    ents[i].edges = NONE;
}

/* The entry an edge still waits for, or NONE when it waits for nothing:
   its target was written since, or dropped */
static uint32_t edge_target(const struct edge *e)
{
    uint32_t t = lookup(e->to);
    return t != NONE && ents[t].seq == e->seq ? t : NONE;
}

static void edges_prune(uint32_t i)
{
    uint32_t *at = &ents[i].edges;
    while (*at != NONE) {
        uint32_t e = *at;
        if (edge_target(&edges[e]) == NONE) {
            *at = edges[e].next;
            edge_free(e);
        } else {
            at = &edges[e].next;
        }
    }
}

static int has_edges(uint32_t i)
{
    edges_prune(i);
    return ents[i].edges != NONE;
}

static uint32_t edge_new(void)
{
    if (efree == NONE)
        for (uint32_t i = 0; i < nents; i++)
            if (ents[i].used)
                edges_prune(i);
    if (efree == NONE)
        return NONE;
    uint32_t e = efree;
    efree = edges[e].next;
    return e;
}

/* --- writing back -------------------------------------------------------- */

static void make_clean(uint32_t i)
{
    if (ents[i].hold == HELD)
        nheld--;
    ents[i].hold = 0;
    if (ents[i].seq) {
        ents[i].seq = 0;
        ndirty--;
    }
}

static void make_dirty(uint32_t i)
{
    if (!ents[i].seq) {
        if (!++spell)
            spell = 1;
        ents[i].seq = spell;
        if (!ndirty++)
            first_dirty = pit_ticks();
    }
    last_write = pit_ticks();
}

/* Entry 'top' onto the disk, after everything it must follow - a walk
   down the edges with the path on a stack of our own: the graph has no
   cycle, so a block is never on the path twice and the path is never
   longer than the cache. A block that cannot be written is let go all
   the same: keeping it would keep everything after it, for ever.
 *
 * At most '*budget' writes, and what is left of it goes back. One
 * inode can wait for every block of a large file, so its walk alone
 * would be the whole sync; stopped short, the blocks still to go stay
 * dirty with their edges, and the next walk starts where this left
 * off. */
static int flush_some(uint32_t top, uint32_t *budget)
{
    int r = 0;
    uint32_t sp = 0;
    stack[sp++] = top;
    while (sp) {
        uint32_t i = stack[sp - 1], next = NONE;
        uint32_t *at = &ents[i].edges;
        while (*at != NONE) {
            uint32_t e = *at;
            next = edge_target(&edges[e]);
            if (next != NONE)
                break;
            *at = edges[e].next;
            edge_free(e);
        }
        if (next != NONE && sp < cap) {
            stack[sp++] = next;
            continue;
        }
        if (ents[i].seq) {
            if (!*budget)
                break;
            --*budget;
            if (io(1, i) < 0) {
                r = -1;
                n_errors++;
            } else {
                n_written++;
            }
            make_clean(i);
        }
        edges_drop(i);
        sp--;
    }
    return r;
}

static int flush(uint32_t top)
{
    uint32_t all = 0xFFFFFFFFu;
    return flush_some(top, &all);
}

/* Whether 'to' can be reached from 'from' along edges that still wait:
   an edge from 'to' to 'from' would then close a cycle. Past
   REACH_LIMIT entries the answer is yes, which costs a write and
   never an error. */
static int reaches(uint32_t from, uint32_t to)
{
    uint32_t sp = 0, seen = 0;
    if (!++stamp)
        stamp = 1;
    stack[sp++] = from;
    ents[from].mark = stamp;
    while (sp) {
        uint32_t i = stack[--sp];
        if (i == to || ++seen > REACH_LIMIT)
            return 1;
        for (uint32_t e = ents[i].edges; e != NONE; e = edges[e].next) {
            uint32_t t = edge_target(&edges[e]);
            if (t != NONE && ents[t].mark != stamp && sp < cap) {
                ents[t].mark = stamp;
                stack[sp++] = t;
            }
        }
    }
    return 0;
}

/* --- room ------------------------------------------------------------- */

static void retire(uint32_t i)
{
    hash_remove(i);
    lru_unlink(i);
    make_clean(i);
    edges_drop(i);
    ents[i].used = 0;
    ents[i].ordered = 0;
}

/* An entry to hold a block that is not cached: a fresh frame while the
   cache may grow, otherwise the least recently used block - one that
   is as on the disk and waits for nothing if one is near the end,
   else the last one, written back first. A clean block that waits for
   something holds the order for its next change, so what it waits for
   is written before it goes. */
static uint32_t room(void)
{
    if (free_ents != NONE) {
        uint32_t i = free_ents;
        free_ents = ents[i].hnext;
        return i;
    }
    if (nents < cap) {
        uint32_t f = pmm_alloc_frame();
        if (f) {
            uint32_t i = nents++;
            memset(&ents[i], 0, sizeof(ents[i]));
            ents[i].data = (uint8_t *)(uintptr_t)f;
            ents[i].prev = ents[i].next = ents[i].hnext = NONE;
            ents[i].edges = NONE;
            return i;
        }
    }
    uint32_t v = NONE, look = 0;
    for (uint32_t i = lru_tail, n = nents, before; i != NONE && n &&
         look < CLEAN_LOOK; i = before, n--) {
        before = ents[i].prev;
        if (ents[i].hold == HELD) {
            /* not to be taken; to the front, so the next look for room
               does not walk past it again */
            lru_unlink(i);
            lru_front(i);
            continue;
        }
        if (v == NONE)
            v = i;                       /* the oldest that may go */
        if (!ents[i].seq && !has_edges(i)) {
            v = i;
            break;
        }
        look++;
    }
    if (v == NONE)
        return NONE;
    flush(v);
    retire(v);
    return v;
}

static uint32_t get(uint32_t b, int fill)
{
    uint32_t i = lookup(b);
    if (i != NONE) {
        if (lru_head != i) {
            lru_unlink(i);
            lru_front(i);
        }
        n_hits++;
        return i;
    }
    i = room();
    if (i == NONE)
        return NONE;
    ents[i].block = b;
    if (fill) {
        n_misses++;
        if (io(0, i) < 0) {
            ents[i].hnext = free_ents;
            free_ents = i;
            return NONE;
        }
    }
    ents[i].used = 1;
    ents[i].seq = 0;
    ents[i].hold = 0;
    ents[i].ordered = 0;
    ents[i].wgen = 0;
    ents[i].edges = NONE;
    hash_add(i);
    lru_front(i);
    return i;
}

/* --- the calls ------------------------------------------------------------ */

void bc_limit(uint32_t n)
{
    limit = n < 8 ? 8 : n;
}

static int setup(void)
{
    if (ents)
        return 0;
    uint32_t want = (uint32_t)(((uint64_t)pmm_ram_kib() * 1024 / 32) /
                               PAGE_SIZE);
    if (want < CAP_MIN)
        want = CAP_MIN;
    if (want > CAP_MAX)
        want = CAP_MAX;
    if (limit)
        want = limit;
    uint32_t hsize = 1;
    while (hsize < want * 2)
        hsize <<= 1;
    ecap = want * 4 + 64;
    ents = kmalloc(want * sizeof(*ents));
    hash = kmalloc(hsize * sizeof(*hash));
    edges = kmalloc(ecap * sizeof(*edges));
    stack = kmalloc(want * sizeof(*stack));
    if (!ents || !hash || !edges || !stack) {
        kfree(ents);
        kfree(hash);
        kfree(edges);
        kfree(stack);
        ents = 0;
        return -1;
    }
    cap = want;
    hmask = hsize - 1;
    return 0;
}

void bc_drop(void)
{
    if (!ents)
        return;
    for (uint32_t h = 0; h <= hmask; h++)
        hash[h] = NONE;
    lru_head = lru_tail = free_ents = NONE;
    for (uint32_t i = 0; i < nents; i++) {
        ents[i].used = 0;
        ents[i].seq = 0;
        ents[i].hold = 0;
        ents[i].edges = NONE;
        ents[i].prev = ents[i].next = NONE;
        ents[i].hnext = free_ents;
        free_ents = i;
    }
    efree = NONE;
    for (uint32_t e = ecap; e-- > 0;)
        edge_free(e);
    ndirty = nheld = 0;
    holding = 0;
}

int bc_start(int on, uint32_t from, uint32_t sectors_per_block,
             uint32_t block_size, uint32_t blocks)
{
    disk = on;
    base = from;
    spb = sectors_per_block;
    bs = block_size;
    nblocks = blocks;
    ready = 0;
    if (bs > PAGE_SIZE || setup() < 0)
        return -1;
    bc_drop();
    ready = 1;
    return 0;
}

/* Without a single frame to cache in (no memory left for even one),
   reads and writes go straight to the disk in the order they are made,
   which is the order the edges stand for - as before the cache */
static int uncached(void)
{
    return !ready || !nents;
}

int bc_read(uint32_t b, void *buf)
{
    uint32_t i = ready ? get(b, 1) : NONE;
    if (i == NONE)
        return uncached() ? on_disk(0, base + b * spb, spb, buf) : -1;
    memcpy(buf, ents[i].data, bs);
    return 0;
}

int bc_write(uint32_t b, const void *buf)
{
    uint32_t i = ready ? get(b, 0) : NONE;
    if (i == NONE)
        return uncached() ? on_disk(1, base + b * spb, spb, (void *)buf)
                          : -1;
    memcpy(ents[i].data, buf, bs);
    make_dirty(i);
    return 0;
}

int bc_zero(uint32_t b)
{
    static uint8_t zeros[4096];
    uint32_t i = ready ? get(b, 0) : NONE;
    if (i == NONE)
        return uncached() ? on_disk(1, base + b * spb, spb, zeros) : -1;
    memset(ents[i].data, 0, bs);
    make_dirty(i);
    return 0;
}

/* --- held for a journal --------------------------------------------------- */

uint32_t bc_hold_start(uint32_t want)
{
    if (!ready || ndirty)
        return 0;
    if (want > cap)
        want = cap;
    /* the frames now, while there is memory: a cache that could not grow
       with all it has held would have no room to read a block into */
    while (nents < want) {
        uint32_t f = pmm_alloc_frame();
        if (!f)
            break;
        uint32_t i = nents++;
        memset(&ents[i], 0, sizeof(ents[i]));
        ents[i].data = (uint8_t *)(uintptr_t)f;
        ents[i].prev = ents[i].next = NONE;
        ents[i].edges = NONE;
        ents[i].hnext = free_ents;
        free_ents = i;
    }
    holding = 1;
    return nents;
}

void bc_hold_stop(void)
{
    holding = 0;
}

int bc_hold(uint32_t b, const void *buf)
{
    if (!holding)
        return buf ? bc_write(b, buf) : bc_zero(b);
    uint32_t i = get(b, 0);
    if (i == NONE)
        return -1;
    /* the last transaction's block is still to reach its place, and
       after this only the journal would have it. Whether that went well
       is not this caller's business: the next sync says it */
    if (ents[i].hold == LOGGED && ents[i].seq && flush(i) < 0)
        lost = 1;
    if (buf)
        memcpy(ents[i].data, buf, bs);
    else
        memset(ents[i].data, 0, bs);
    make_dirty(i);
    if (ents[i].hold != HELD) {
        ents[i].hold = HELD;
        nheld++;
    }
    return 0;
}

uint32_t bc_held(void)
{
    return nheld;
}

uint32_t bc_frames(void)
{
    return nents;
}

const void *bc_held_next(uint32_t *at, uint32_t *b)
{
    while (*at < nents) {
        uint32_t i = (*at)++;
        if (ents[i].used && ents[i].hold == HELD) {
            *b = ents[i].block;
            return ents[i].data;
        }
    }
    return 0;
}

void bc_held_done(void)
{
    for (uint32_t i = 0; i < nents && nheld; i++)
        if (ents[i].used && ents[i].hold == HELD) {
            ents[i].hold = LOGGED;
            nheld--;
        }
}

int bc_unflushed(void)
{
    return unflushed;
}

/* 'first' is written, but perhaps only into the disk's cache: whatever
   follows it waits for the disk to be flushed. Not knowing when a block
   no longer cached was written, any write since the last flush counts.
   The mark lives with 'later', which is brought in to carry it (the
   caller is about to change it, so it is wanted anyway). */
static void follows_write(uint32_t first, uint32_t later)
{
    if (!unflushed)
        return;
    uint32_t d = lookup(first);
    if (d != NONE && ents[d].wgen != gen)
        return;
    uint32_t p = get(later, 1);
    if (p != NONE)
        ents[p].ordered = 1;
    else
        bc_disk_flush();                 /* nowhere to keep the mark */
}

void bc_order(uint32_t later, uint32_t first)
{
    if (!ready || !nents || holding || later == first)
        return;
    uint32_t d = lookup(first);
    if (d == NONE || !ents[d].seq) {
        follows_write(first, later);
        return;                          /* on the disk already */
    }
    /* the edge lives with 'later', which therefore has to be cached -
       and bringing it in may have written 'first' to make room */
    uint32_t p = get(later, 1);
    d = lookup(first);
    if (d == NONE || !ents[d].seq) {
        follows_write(first, later);
        return;
    }
    if (p == NONE) {
        flush(d);
        bc_disk_flush();
        return;
    }
    ents[p].ordered = 1;
    edges_prune(p);
    for (uint32_t e = ents[p].edges; e != NONE; e = edges[e].next)
        if (edges[e].to == first && edges[e].seq == ents[d].seq)
            return;
    uint32_t e;
    if (reaches(d, p) || (e = edge_new()) == NONE) {
        /* p's change is still to come, and follows this write - marked
           again after it, since the walk may have written p on its way
           (its content then, from before the change, may go first) */
        flush(d);
        ents[p].ordered = 1;
        return;
    }
    edges[e].to = first;
    edges[e].seq = ents[d].seq;
    edges[e].next = ents[p].edges;
    ents[p].edges = e;
}

void bc_unorder(uint32_t later, uint32_t first)
{
    if (!ready)
        return;
    uint32_t p = lookup(later);
    if (p == NONE)
        return;
    uint32_t *at = &ents[p].edges;
    while (*at != NONE) {
        uint32_t e = *at;
        if (edges[e].to == first) {
            *at = edges[e].next;
            edge_free(e);
        } else {
            at = &edges[e].next;
        }
    }
}

int bc_flush(uint32_t b)
{
    if (!ready)
        return 0;
    uint32_t i = lookup(b);
    if (i == NONE || ents[i].hold == HELD ||
        (!ents[i].seq && !has_edges(i)))
        return 0;
    return flush(i);
}

void bc_forget(uint32_t b)
{
    if (!ready)
        return;
    uint32_t i = lookup(b);
    if (i == NONE)
        return;
    /* one the journal still answers for goes to its place all the same:
       until the next transaction is whole, the last one is what a crash
       comes back to, and there this block is somebody's */
    if (ents[i].hold == LOGGED && ents[i].seq && flush(i) < 0)
        lost = 1;
    retire(i);
    ents[i].hnext = free_ents;
    free_ents = i;
}

uint32_t bc_sync_some(uint32_t max, uint32_t upto, int *err)
{
    uint32_t before = n_written;
    if (!ready)
        return 0;
    if (lost && err)
        *err = -1;
    if (err)
        lost = 0;
    uint32_t budget = max;
    for (uint32_t i = 0; i < nents && budget; i++) {
        if (!ents[i].used || !ents[i].seq || ents[i].hold == HELD ||
            (upto && ents[i].seq > upto))
            continue;
        if (flush_some(i, &budget) < 0 && err)
            *err = -1;
    }
    return n_written - before;
}

uint32_t bc_now(void)
{
    return spell;
}

uint32_t bc_dirty(void)
{
    return ready ? ndirty : 0;
}

uint32_t bc_idle_ticks(void)
{
    return pit_ticks() - last_write;
}

uint32_t bc_age_ticks(void)
{
    return ndirty ? pit_ticks() - first_dirty : 0;
}

int bc_peek(uint32_t b, void *dst)
{
    if (!ready || !ents)
        return -1;
    uint32_t i = lookup(b);
    if (i == NONE)
        return -1;
    memcpy(dst, ents[i].data, bs);
    return 0;
}

int bc_store(uint32_t b, const void *src)
{
    uint32_t i = ready ? lookup(b) : NONE;
    if (i == NONE)
        return on_disk(1, base + b * spb, spb, (void *)src);
    memcpy(ents[i].data, src, bs);
    make_dirty(i);
    return ents[i].hold == HELD ? 0 : flush(i);
}

void bc_stats(uint32_t *written, uint32_t *hits, uint32_t *misses,
              uint32_t *cached, uint32_t *capacity, uint32_t *barriers)
{
    if (barriers)
        *barriers = n_barriers;
    if (written)
        *written = n_written;
    if (hits)
        *hits = n_hits;
    if (misses)
        *misses = n_misses;
    if (cached)
        *cached = nents;
    if (capacity)
        *capacity = cap;
}
