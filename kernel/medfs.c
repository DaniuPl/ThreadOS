/* The two file systems of sticks and cards, behind one table of calls
 * (kernel/include/medfs.h). exFAT's driver was written to it; FAT's is
 * older, works for the installer as well, and is given and asked for
 * its own structures here.
 */

#include "include/medfs.h"
#include "include/exfat.h"
#include "include/fat.h"
#include "include/fs.h"
#include "include/string.h"

/* --- FAT ------------------------------------------------------------------- */

static void from_fat(const struct fat_entry *e, struct med_entry *out)
{
    memset(out, 0, sizeof(*out));
    memcpy(out->name, e->name, sizeof(out->name));
    out->size = out->valid = e->size;
    out->clus = e->clus;
    out->at[0] = e->at_lba;
    out->at_off = e->at_off;
    out->pos = e->pos;
    out->date = e->date;
    out->time = e->time;
    out->is_dir = e->is_dir != 0;
    out->read_only = e->read_only != 0;
}

/* What fat_take and fat_move want to know of an entry */
static void to_fat(const struct med_entry *e, struct fat_entry *out)
{
    memset(out, 0, sizeof(*out));
    out->clus = e->clus;
    out->at_lba = e->at[0];
    out->at_off = e->at_off;
    out->pos = e->pos;
    out->is_dir = e->is_dir;
}

static uint32_t dir_of(const struct med_entry *dir)
{
    return dir->root ? 0 : dir->clus;
}

static int fat_lets_go(int disk, uint32_t lba, int write)
{
    (void)lba;
    if (write)
        fat_put_away(disk);
    /* (one that went away was forgotten there and then, by the block
       layer) */
    return fat_write_lost();
}

static int fat_settles(void)
{
    return 0;                    /* fat_file_sync left nothing behind */
}

static void fat_names(char out[36])
{
    char name[12];
    fat_name(name);
    memset(out, 0, 36);
    memcpy(out, name, strlen(name));
}

static uint64_t fat_bytes(void)
{
    return (uint64_t)fat_total_kib() * 1024;
}

static uint64_t fat_free_bytes(void)
{
    return (uint64_t)fat_free_kib() * 1024;
}

static int fat_nexts(const struct med_entry *dir, uint32_t *pos,
                     struct med_entry *out)
{
    struct fat_entry e;
    if (!fat_next(dir_of(dir), pos, &e))
        return 0;
    from_fat(&e, out);
    return 1;
}

static int fat_looks(const struct med_entry *dir, const char *name,
                     struct med_entry *out)
{
    struct fat_entry e;
    if (!fat_look(dir_of(dir), name, &e))
        return 0;
    from_fat(&e, out);
    return 1;
}

static int fat_empties(const struct med_entry *dir)
{
    return fat_empty(dir_of(dir));
}

static int fat_makes(const struct med_entry *dir, const char *name,
                     int is_dir, struct med_entry *out)
{
    struct fat_entry e;
    int r = fat_make(dir_of(dir), name, is_dir, &e);
    if (r >= 0)
        from_fat(&e, out);
    return r;
}

static int fat_takes(const struct med_entry *dir, const struct med_entry *e)
{
    struct fat_entry old;
    to_fat(e, &old);
    return fat_take(dir_of(dir), &old);
}

static void fat_frees(struct med_file *f)
{
    fat_free(f->clus);
    memset(f, 0, sizeof(*f));
}

static int fat_moves(const struct med_entry *dir, const struct med_entry *e,
                     const struct med_entry *to, const char *name,
                     struct med_entry *out)
{
    struct fat_entry old, now;
    to_fat(e, &old);
    int r = fat_move(dir_of(dir), &old, dir_of(to), name, &now);
    if (r >= 0)
        from_fat(&now, out);
    return r;
}

static void fat_files_of(const struct med_entry *e, struct med_file *f)
{
    memset(f, 0, sizeof(*f));
    f->at[0] = e->at[0];
    f->at_off = e->at_off;
    f->clus = e->clus;
    f->size = f->valid = e->size;
}

/* An open file goes to the driver and back in the driver's own shape:
   eight numbers each way */
static struct fat_file into_fat(const struct med_file *f)
{
    struct fat_file t = {
        .at_lba = f->at[0], .at_off = f->at_off, .clus = f->clus,
        .size = (uint32_t)f->size, .dirty = f->dirty, .n = f->n, .c = f->c,
        .next = (uint32_t)f->next
    };
    return t;
}

static int back(const struct fat_file *t, struct med_file *f, int r)
{
    f->clus = t->clus;
    f->size = f->valid = t->size;
    f->dirty = t->dirty;
    f->n = t->n;
    f->c = t->c;
    f->next = t->next;
    return r;
}

static int fat_reads(struct med_file *f, uint64_t off, void *buf,
                     uint32_t len)
{
    struct fat_file t = into_fat(f);
    if (off >= f->size)
        return 0;
    int r = fat_file_read(&t, (uint32_t)off, buf, len);
    return back(&t, f, r < 0 ? -FS_EIO : r);
}

static int fat_writes(struct med_file *f, uint64_t off, const void *buf,
                      uint32_t len)
{
    struct fat_file t = into_fat(f);
    if (off > 0xFFFFFFFFull)
        return -FS_EFBIG;
    int r = fat_file_write(&t, (uint32_t)off, buf, len);
    return back(&t, f, r);
}

static int fat_sizes(struct med_file *f, uint64_t size)
{
    struct fat_file t = into_fat(f);
    if (size > 0xFFFFFFFFull)
        return -FS_EFBIG;
    int r = fat_file_size(&t, (uint32_t)size);
    return back(&t, f, r);
}

static int fat_syncs(struct med_file *f)
{
    struct fat_file t = into_fat(f);
    int r = fat_file_sync(&t);
    return back(&t, f, r);
}

static int fat_times(const struct med_file *f, uint16_t date, uint16_t time,
                     uint8_t cs)
{
    struct fat_file t = into_fat(f);
    (void)cs;                    /* it knows even seconds only */
    return fat_set_time(&t, date, time) < 0 ? -FS_EIO : 0;
}

const struct med_fs med_fat = {
    .turn_to = fat_turn_to_any, .let_go = fat_lets_go, .settle = fat_settles,
    .kind = fat_kind, .name = fat_names, .serial = fat_serial,
    .bytes = fat_bytes, .free_bytes = fat_free_bytes,
    .free_known = fat_free_known, .next = fat_nexts, .look = fat_looks,
    .empty = fat_empties, .make = fat_makes, .take = fat_takes,
    .free = fat_frees, .move = fat_moves, .file_of = fat_files_of,
    .read = fat_reads, .write = fat_writes, .size = fat_sizes,
    .sync = fat_syncs, .set_time = fat_times,
};

/* --- exFAT ----------------------------------------------------------------- */

static const char *exfat_kind(void)
{
    return "exFAT";
}

/* (its entries say where they are themselves) */
static int exfat_takes(const struct med_entry *dir, const struct med_entry *e)
{
    (void)dir;
    return exfat_take(e);
}

static int exfat_moves(const struct med_entry *dir, const struct med_entry *e,
                       const struct med_entry *to, const char *name,
                       struct med_entry *out)
{
    (void)dir;
    return exfat_move(e, to, name, out);
}

const struct med_fs med_exfat = {
    .turn_to = exfat_turn_to, .let_go = exfat_let_go, .settle = exfat_settle,
    .kind = exfat_kind, .name = exfat_label, .serial = exfat_serial,
    .bytes = exfat_bytes, .free_bytes = exfat_free_bytes,
    .free_known = exfat_free_known, .next = exfat_next, .look = exfat_look,
    .empty = exfat_empty, .make = exfat_make, .take = exfat_takes,
    .free = exfat_free, .move = exfat_moves, .file_of = exfat_file_of,
    .read = exfat_read, .write = exfat_write, .size = exfat_size,
    .sync = exfat_sync, .set_time = exfat_set_time,
};
