/* Reading the flattened device tree
 *
 * The blob is a header, a block of structure and a block of strings.
 * The structure is a stream of 32-bit big-endian tokens: BEGIN_NODE
 * (followed by the node's name), PROP (a length, an offset of its name
 * in the strings block, and the value), END_NODE, and END. Nothing in
 * it says where a node is - like a HID descriptor, it has to be walked.
 *
 * Every read is checked against the blocks the header declares: the
 * tree is handed over by firmware, and on a real board that firmware
 * is somebody else's.
 */

#include <stdint.h>
#include "fdt.h"
#include "../kernel/include/string.h"

#define FDT_MAGIC      0xD00DFEEDu
#define FDT_BEGIN_NODE 1
#define FDT_END_NODE   2
#define FDT_PROP       3
#define FDT_NOP        4
#define FDT_END        9

#define MAX_DEPTH 32

/* Byte by byte: the MMU is still off, all memory is Device memory, and
   there an access that is not aligned to its size is a fault */
static uint32_t be32(const uint8_t *p)
{
    return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 |
           (uint32_t)p[2] << 8 | p[3];
}

int fdt_valid(const void *blob)
{
    return be32(blob) == FDT_MAGIC;
}

uint32_t fdt_size(const void *blob)
{
    return be32((const uint8_t *)blob + 4);
}

static int starts_with(const char *s, const char *prefix)
{
    while (*prefix)
        if (*s++ != *prefix++)
            return 0;
    return 1;
}

/* A value of 'cells' 32-bit cells, as one number */
static uint64_t cells_value(const uint8_t *p, uint32_t cells)
{
    uint64_t v = 0;
    for (uint32_t i = 0; i < cells; i++)
        v = v << 32 | be32(p + 4 * i);
    return v;
}

/* Whether a string list (a 'compatible' value: strings one after
   another, each with its NUL) holds this one */
static int list_has(const uint8_t *val, uint32_t len, const char *want)
{
    uint32_t i = 0;
    while (i < len) {
        uint32_t start = i;
        while (i < len && val[i])
            i++;
        if (i == len)
            return 0;                     /* the last one has no end */
        if (strcmp((const char *)val + start, want) == 0)
            return 1;
        i++;
    }
    return 0;
}

/* The other devices this kernel looks for in the tree */
enum { DEV_OTHER, DEV_FWCFG, DEV_PL031, DEV_VIRTIO, DEV_PL011, DEV_TIMER };

/* A "status" value that leaves the node in use: "okay", or the older
   "ok"; anything else ("disabled", "fail") takes it out */
static int status_okay(const uint8_t *val, uint32_t len)
{
    return (len == 3 && memcmp(val, "ok", 3) == 0) ||
           (len >= 5 && memcmp(val, "okay", 5) == 0);
}

/* A simple-framebuffer's "format", as FB_*, and its bytes per pixel */
static int fb_format(const uint8_t *val, uint32_t len, uint32_t *bpp)
{
    static const struct { const char *name; int fmt; uint32_t bpp; } f[] = {
        { "a8r8g8b8", FB_XRGB8888, 4 }, { "x8r8g8b8", FB_XRGB8888, 4 },
        { "a8b8g8r8", FB_XBGR8888, 4 }, { "x8b8g8r8", FB_XBGR8888, 4 },
        { "r8g8b8", FB_RGB888, 3 },     { "r5g6b5", FB_RGB565, 2 },
    };
    if (!len || val[len - 1])
        return 0;
    for (unsigned i = 0; i < sizeof(f) / sizeof(f[0]); i++)
        if (strcmp((const char *)val, f[i].name) == 0) {
            *bpp = f[i].bpp;
            return f[i].fmt;
        }
    return 0;
}

/* Which GIC a 'compatible' names: 2, 3, or 0 for something else */
static int gic_kind(const uint8_t *val, uint32_t len)
{
    if (list_has(val, len, "arm,cortex-a15-gic") ||
        list_has(val, len, "arm,gic-400"))
        return 2;
    if (list_has(val, len, "arm,gic-v3"))
        return 3;
    return 0;
}

/* One more range kept back; past the room it is counted as lost. One
   that runs past the end of the address space is kept to its end: cut
   short at the wrap, it would end below its start and keep nothing. */
static void add_reserved(struct fdt_info *out, uint64_t start, uint64_t size,
                         int nomap)
{
    if (!size)
        return;
    if (start + size < start)
        size = 0 - start;
    if (out->resv_n == FDT_MAX_RESERVED) {
        out->resv_lost++;
        return;
    }
    out->resv_start[out->resv_n] = start;
    out->resv_size[out->resv_n] = size;
    out->resv_nomap[out->resv_n] = (uint8_t)(nomap != 0);
    out->resv_n++;
}

/* What a node says of its children's addresses: how many cells they
   take, and the windows ('ranges') through which they are addresses of
   its own; and whether its own addresses can be had as the CPU's */
struct level {
    const uint8_t *ranges;
    uint32_t ranges_len, ac, sc;
    int has_ranges, reach;
};

/* The node that may be a device: open, and a child of the root or of a
   node whose children's addresses reach the CPU's. The format puts a
   node's properties before its children, so by the time its first
   child begins, or it ends, all of them have been read - and it is
   judged then, once. A child of its own (the v2m frame in QEMU's GIC)
   would otherwise take its place before it was judged. */
struct devnode {
    int depth;                    /* 0 while none is held */
    int kind, gic, off;
    const uint8_t *reg, *irq;
    uint32_t reg_len, irq_len, icells;
};

/* What is kept of the devices judged until the walk is over */
struct found {
    const uint8_t *tmr_irq;
    uint32_t tmr_irq_len, gic_icells;
};

static int cells_ok(uint32_t n)
{
    return n >= 1 && n <= 2;
}

/* An address in the space of the children of the node at 'level', as
   the CPU sees it: through each ancestor's windows down to the root's,
   as Linux translates them (of_translate_address). An empty 'ranges'
   is the same addresses; an address in none of a node's windows
   cannot be reached at all. */
static int to_cpu(const struct level *lv, int level, uint64_t *a)
{
    for (; level >= 2; level--) {
        const struct level *l = &lv[level];
        if (!l->ranges_len)
            continue;
        uint32_t ca = l->ac, pa = lv[level - 1].ac, sc = l->sc;
        uint32_t entry = 4 * (ca + pa + sc);
        int hit = 0;
        for (uint32_t i = 0; i + entry <= l->ranges_len; i += entry) {
            uint64_t child = cells_value(l->ranges + i, ca);
            uint64_t parent = cells_value(l->ranges + i + 4 * ca, pa);
            uint64_t size = cells_value(l->ranges + i + 4 * (ca + pa), sc);
            if (*a >= child && *a - child < size) {
                if (parent + (*a - child) < parent)
                    return 0;
                *a = parent + (*a - child);
                hit = 1;
                break;
            }
        }
        if (!hit)
            return 0;
    }
    return 1;
}

/* A device node, once its properties are all read */
static void judge(struct fdt_info *out, const struct devnode *d,
                  const struct level *lv, struct found *f)
{
    int bus = d->depth - 1;
    uint32_t ac = lv[bus].ac, pair = 4 * (lv[bus].ac + lv[bus].sc);
    /* The first interrupt controller: its distributor, then a v2's
       CPU interface or a v3's first redistributor - both are the
       second range. Only if the CPU can reach both. */
    if (d->gic && d->reg && !out->gic_version && pair &&
        d->reg_len >= pair) {
        uint64_t dist = cells_value(d->reg, ac), cpu = 0;
        int ok = to_cpu(lv, bus, &dist);
        if (d->reg_len >= 2 * pair) {
            cpu = cells_value(d->reg + pair, ac);
            ok = ok && to_cpu(lv, bus, &cpu);
        }
        if (ok) {
            out->gic_version = d->gic;
            out->gic_dist = dist;
            out->gic_cpu = cpu;
            f->gic_icells = d->icells;
        }
    }
    if (d->off)
        return;
    if (d->kind == DEV_TIMER && d->irq && !f->tmr_irq) {
        f->tmr_irq = d->irq;
        f->tmr_irq_len = d->irq_len;
    }
    /* The devices this kernel has drivers for, by their first range -
       and a virtio transport's interrupt: a shared peripheral one
       (type 0) is the GIC's number plus 32 */
    if (d->kind == DEV_OTHER || d->kind == DEV_TIMER || !d->reg ||
        d->reg_len < 4 * ac)
        return;
    uint64_t at = cells_value(d->reg, ac);
    if (!to_cpu(lv, bus, &at))
        return;
    if (d->kind == DEV_FWCFG && !out->fwcfg)
        out->fwcfg = at;
    else if (d->kind == DEV_PL031 && !out->rtc)
        out->rtc = at;
    else if (d->kind == DEV_PL011 && !out->uart)
        out->uart = at;
    else if (d->kind == DEV_VIRTIO && out->virtio_n < FDT_MAX_VIRTIO &&
             d->irq && d->irq_len >= 12) {
        out->virtio_base[out->virtio_n] = at;
        out->virtio_irq[out->virtio_n] =
            be32(d->irq + 4) + (be32(d->irq) == 0 ? 32 : 16);
        out->virtio_n++;
    }
}

int fdt_scan(const void *blob, uint32_t room, struct fdt_info *out)
{
    const uint8_t *b = blob;
    out->mem_base = 0;
    out->mem_total = 0;
    out->mem_top = 0;
    out->mem_n = 0;
    out->resv_n = out->resv_lost = 0;
    out->cpus = 0;
    out->gic_version = 0;
    out->gic_dist = 0;
    out->gic_cpu = 0;
    out->bootargs = 0;
    out->initrd_start = out->initrd_end = 0;
    out->psci = 0;
    out->fwcfg = 0;
    out->rtc = 0;
    out->uart = 0;
    out->vtimer = 0;
    out->fb_base = out->fb_size = 0;
    out->fb_w = out->fb_h = out->fb_stride = 0;
    out->fb_format = 0;
    out->virtio_n = 0;
    for (int i = 0; i < 8; i++)
        out->cpu_id[i] = 0;
    if (room < 40 || !fdt_valid(blob))
        return -1;

    /* A damaged header could claim gigabytes, and every check below
       would then pass against a size that is not there */
    uint32_t total = be32(b + 4);
    if (total < 40 || total > room)
        return -1;
    uint32_t off_struct = be32(b + 8), off_strings = be32(b + 12);
    uint32_t size_strings = be32(b + 32), size_struct = be32(b + 36);
    if (off_struct > total || size_struct > total - off_struct ||
        off_strings > total || size_strings > total - off_strings)
        return -1;
    const uint8_t *st = b + off_struct, *strs = b + off_strings;

    /* The header's own list of memory to keep back (/memreserve/):
       pairs of 64-bit numbers, address and size, ended by a pair of
       zeros - which has to come before the tree ends */
    uint32_t off_rsv = be32(b + 16);
    for (;;) {
        if (off_rsv > total || total - off_rsv < 16)
            return -1;
        uint64_t at = cells_value(b + off_rsv, 2);
        uint64_t size = cells_value(b + off_rsv + 8, 2);
        off_rsv += 16;
        if (!at && !size)
            break;
        add_reserved(out, at, size, 0);
    }

    /* The root says how many cells an address and a size take in its
       children's 'reg'. These are the specification's defaults. */
    uint32_t addr_cells = 2, size_cells = 1;
    int depth = 0;
    /* The node at depth 2 (a child of the root) now open */
    int in_memory = 0, in_cpus = 0, in_chosen = 0, in_psci = 0;
    /* /reserved-memory, its children's cells, and the child now open:
       its range, whether it may be mapped, whether it is switched off */
    int in_resmem = 0, rm_nomap = 0, rm_off = 0;
    uint32_t rm_acells = 2, rm_scells = 1;
    const uint8_t *rm_reg = 0;
    uint32_t rm_reg_len = 0;
    /* Every open node's cells and windows, the root's at 1; and the
       one that may be a device */
    struct level lv[MAX_DEPTH + 1];
    struct devnode dn = { 0 };
    struct found f = { 0 };
    lv[1].ac = 2;
    lv[1].sc = 1;
    lv[1].ranges = 0;
    lv[1].ranges_len = 0;
    lv[1].has_ranges = 0;
    lv[1].reach = 1;
    /* A screen the bootloader left lit: a simple-framebuffer node at
       depth 2, or under /chosen at depth 3, read in /chosen's cells */
    uint32_t chosen_acells = 2, chosen_scells = 1;
    const uint8_t *fbn_reg = 0;
    uint32_t fbn_reg_len = 0, fbn_w = 0, fbn_h = 0, fbn_stride = 0;
    uint32_t fbn_bpp = 0;
    int fbn_simple = 0, fbn_off = 0, fbn_fmt = 0;
    /* A memory node's ranges */
    const uint8_t *reg = 0;
    uint32_t reg_len = 0;
    int found_memory = 0;
    /* /cpus says how many cells a core's 'reg' - its MPIDR - takes; and
       the core whose node is open, by its place in the list */
    uint32_t cpu_cells = 1;
    int this_cpu = -1;

    for (uint32_t p = 0; p + 4 <= size_struct;) {
        uint32_t tok = be32(st + p);
        p += 4;
        if (tok == FDT_BEGIN_NODE) {
            const char *name = (const char *)st + p;
            uint32_t n = 0;
            while (p + n < size_struct && st[p + n])
                n++;
            if (p + n >= size_struct)
                return -1;                 /* a name with no end */
            p += (n + 1 + 3) & ~3u;
            if (++depth > MAX_DEPTH)
                return -1;
            /* A child begins: its parent's properties are all read */
            if (dn.depth) {
                judge(out, &dn, lv, &f);
                dn.depth = 0;
            }
            if (depth >= 2) {
                /* Cells not given are the parent's, as Linux looks up
                   the tree for them (of_n_addr_cells). A node's
                   address reaches the CPU's if its parent is the root,
                   or reaches it itself and has windows this kernel can
                   read: no 'ranges' and its children's addresses are
                   its own business (/cpus: the cores' MPIDRs) */
                struct level *up = &lv[depth - 1], *l = &lv[depth];
                l->ac = up->ac;
                l->sc = up->sc;
                l->ranges = 0;
                l->ranges_len = 0;
                l->has_ranges = 0;
                l->reach = depth == 2 ||
                           (up->reach && up->has_ranges &&
                            cells_ok(up->ac) && cells_ok(up->sc) &&
                            cells_ok(lv[depth - 2].ac));
                if (l->reach) {
                    dn.depth = depth;
                    dn.kind = DEV_OTHER;
                    dn.gic = dn.off = 0;
                    dn.reg = dn.irq = 0;
                    dn.reg_len = dn.irq_len = dn.icells = 0;
                }
            }
            if (depth == 2) {
                in_memory = starts_with(name, "memory");
                in_cpus = n == 4 && starts_with(name, "cpus");
                in_chosen = n == 6 && starts_with(name, "chosen");
                in_psci = n == 4 && starts_with(name, "psci");
                in_resmem = n == 15 && starts_with(name, "reserved-memory");
                rm_acells = addr_cells;
                rm_scells = size_cells;
                chosen_acells = addr_cells;
                chosen_scells = size_cells;
                reg = 0;
                reg_len = 0;
            } else if (depth == 3 && in_cpus && starts_with(name, "cpu@")) {
                this_cpu = out->cpus++;
            } else if (depth == 3 && in_resmem) {
                rm_reg = 0;
                rm_reg_len = 0;
                rm_nomap = rm_off = 0;
            }
            if (depth == 2 || (depth == 3 && in_chosen)) {
                fbn_reg = 0;
                fbn_reg_len = fbn_w = fbn_h = fbn_stride = fbn_bpp = 0;
                fbn_simple = fbn_off = fbn_fmt = 0;
            }
        } else if (tok == FDT_END_NODE) {
            if (depth == 2 && in_memory && reg) {
                /* Every (address, size) pair is a range of memory */
                uint32_t pair = 4 * (addr_cells + size_cells);
                for (uint32_t i = 0; pair && i + pair <= reg_len; i += pair) {
                    uint64_t base = cells_value(reg + i, addr_cells);
                    uint64_t size = cells_value(reg + i + 4 * addr_cells,
                                                size_cells);
                    /* More ranges than there is room for are left out:
                       memory not used, which is safe, unlike memory
                       used that is not there */
                    if (!size || out->mem_n == FDT_MAX_MEM ||
                        base + size < base)
                        continue;
                    out->mem_start[out->mem_n] = base;
                    out->mem_size[out->mem_n] = size;
                    out->mem_n++;
                    if (!found_memory || base < out->mem_base)
                        out->mem_base = base;
                    if (base + size > out->mem_top)
                        out->mem_top = base + size;
                    found_memory = 1;
                    out->mem_total += size;
                }
            }
            /* A region of /reserved-memory with a place of its own -
               every range of it. One with only a size is the kernel's
               to place, and this kernel places none. */
            if (depth == 3 && in_resmem && rm_reg && !rm_off) {
                uint32_t pair = 4 * (rm_acells + rm_scells);
                for (uint32_t i = 0; pair && i + pair <= rm_reg_len;
                     i += pair)
                    add_reserved(out, cells_value(rm_reg + i, rm_acells),
                                 cells_value(rm_reg + i + 4 * rm_acells,
                                             rm_scells), rm_nomap);
            }
            /* The first screen the bootloader left lit that this kernel
               can draw on: its memory must hold every row */
            if ((depth == 2 || (depth == 3 && in_chosen)) && fbn_simple &&
                !fbn_off && fbn_fmt && fbn_reg && !out->fb_format) {
                uint32_t ac = depth == 2 ? addr_cells : chosen_acells;
                uint32_t sc = depth == 2 ? size_cells : chosen_scells;
                if (ac >= 1 && ac <= 2 && sc <= 2 &&
                    fbn_reg_len >= 4 * (ac + sc)) {
                    uint64_t at = cells_value(fbn_reg, ac);
                    uint64_t size = cells_value(fbn_reg + 4 * ac, sc);
                    if (fbn_w && fbn_h &&
                        fbn_stride >= (uint64_t)fbn_w * fbn_bpp &&
                        (uint64_t)fbn_stride * fbn_h <= size &&
                        at + size > at) {
                        out->fb_base = at;
                        out->fb_size = size;
                        out->fb_w = fbn_w;
                        out->fb_h = fbn_h;
                        out->fb_stride = fbn_stride;
                        out->fb_format = fbn_fmt;
                    }
                }
            }
            /* Judged once, at its own end: a screen under /chosen that
               does not fit /chosen's cells must not be taken again at
               /chosen's end, read in the root's */
            if (depth == 2 || (depth == 3 && in_chosen))
                fbn_simple = 0;
            if (dn.depth && dn.depth == depth) {
                judge(out, &dn, lv, &f);
                dn.depth = 0;
            }
            if (depth == 2)
                in_memory = in_cpus = in_chosen = in_psci = in_resmem = 0;
            if (depth == 3)
                rm_reg = 0;
            if (depth == 3)
                this_cpu = -1;
            if (depth > 0)
                depth--;
        } else if (tok == FDT_PROP) {
            if (p + 8 > size_struct)
                return -1;
            uint32_t len = be32(st + p), nameoff = be32(st + p + 4);
            p += 8;
            if (len > size_struct - p || nameoff >= size_strings)
                return -1;
            const uint8_t *val = st + p;
            const char *pname = (const char *)strs + nameoff;
            /* The name must end inside the strings block */
            uint32_t k = nameoff;
            while (k < size_strings && strs[k])
                k++;
            if (k == size_strings)
                return -1;
            /* What makes a screen of a node, taken whatever else the
               node turns out to be: the chain below keeps a value for
               one purpose each */
            if (depth == 2 || (depth == 3 && in_chosen)) {
                if (strcmp(pname, "compatible") == 0)
                    fbn_simple = list_has(val, len, "simple-framebuffer");
                else if (strcmp(pname, "reg") == 0) {
                    fbn_reg = val;
                    fbn_reg_len = len;
                } else if (strcmp(pname, "status") == 0)
                    fbn_off = !status_okay(val, len);
                else if (len == 4 && strcmp(pname, "width") == 0)
                    fbn_w = be32(val);
                else if (len == 4 && strcmp(pname, "height") == 0)
                    fbn_h = be32(val);
                else if (len == 4 && strcmp(pname, "stride") == 0)
                    fbn_stride = be32(val);
                else if (strcmp(pname, "format") == 0)
                    fbn_fmt = fb_format(val, len, &fbn_bpp);
            }
            /* What any node says of its children's addresses */
            if (depth >= 1 && len == 4 &&
                strcmp(pname, "#address-cells") == 0)
                lv[depth].ac = be32(val);
            else if (depth >= 1 && len == 4 &&
                     strcmp(pname, "#size-cells") == 0)
                lv[depth].sc = be32(val);
            else if (depth >= 1 && strcmp(pname, "ranges") == 0) {
                lv[depth].ranges = val;
                lv[depth].ranges_len = len;
                lv[depth].has_ranges = 1;
            }
            /* ... and what makes a device of the one that may be */
            if (dn.depth && depth == dn.depth) {
                if (strcmp(pname, "compatible") == 0) {
                    dn.gic = gic_kind(val, len);
                    dn.kind =
                        list_has(val, len, "qemu,fw-cfg-mmio") ? DEV_FWCFG
                        : list_has(val, len, "arm,pl031")      ? DEV_PL031
                        : list_has(val, len, "virtio,mmio")    ? DEV_VIRTIO
                        : list_has(val, len, "arm,pl011")      ? DEV_PL011
                        : list_has(val, len, "arm,armv8-timer") ||
                          list_has(val, len, "arm,armv7-timer") ? DEV_TIMER
                                                               : DEV_OTHER;
                } else if (strcmp(pname, "reg") == 0) {
                    dn.reg = val;
                    dn.reg_len = len;
                } else if (strcmp(pname, "interrupts") == 0) {
                    dn.irq = val;
                    dn.irq_len = len;
                } else if (len == 4 &&
                           strcmp(pname, "#interrupt-cells") == 0)
                    dn.icells = be32(val);
                /* Linux passes over a device whose status is not
                   "okay" */
                else if (strcmp(pname, "status") == 0)
                    dn.off = !status_okay(val, len);
            }
            if (depth == 1 && len == 4 && strcmp(pname, "#address-cells") == 0)
                addr_cells = be32(val);
            else if (depth == 1 && len == 4 &&
                     strcmp(pname, "#size-cells") == 0)
                size_cells = be32(val);
            else if (depth == 2 && strcmp(pname, "device_type") == 0 &&
                     len >= 7 && memcmp(val, "memory", 7) == 0)
                in_memory = 1;
            else if (depth == 2 && strcmp(pname, "reg") == 0) {
                reg = val;
                reg_len = len;
            } else if (depth == 2 && in_resmem && len == 4 &&
                     strcmp(pname, "#address-cells") == 0)
                rm_acells = be32(val);
            else if (depth == 2 && in_resmem && len == 4 &&
                     strcmp(pname, "#size-cells") == 0)
                rm_scells = be32(val);
            else if (depth == 3 && in_resmem && strcmp(pname, "reg") == 0) {
                rm_reg = val;
                rm_reg_len = len;
            } else if (depth == 3 && in_resmem &&
                       strcmp(pname, "no-map") == 0)
                rm_nomap = 1;
            /* Linux passes over a region whose status is not "okay" */
            else if (depth == 3 && in_resmem &&
                     strcmp(pname, "status") == 0)
                rm_off = !status_okay(val, len);
            else if (depth == 2 && in_chosen && len == 4 &&
                     strcmp(pname, "#address-cells") == 0)
                chosen_acells = be32(val);
            else if (depth == 2 && in_chosen && len == 4 &&
                     strcmp(pname, "#size-cells") == 0)
                chosen_scells = be32(val);
            else if (depth == 2 && in_chosen &&
                     strcmp(pname, "bootargs") == 0 && len > 0 &&
                     val[len - 1] == 0)
                out->bootargs = (const char *)val;
            /* One cell or two, whichever the bootloader wrote: Linux
               takes both, and QEMU writes one where U-Boot writes two */
            else if (depth == 2 && in_chosen && (len == 4 || len == 8) &&
                     strcmp(pname, "linux,initrd-start") == 0)
                out->initrd_start = cells_value(val, len / 4);
            else if (depth == 2 && in_chosen && (len == 4 || len == 8) &&
                     strcmp(pname, "linux,initrd-end") == 0)
                out->initrd_end = cells_value(val, len / 4);
            else if (depth == 2 && in_psci && strcmp(pname, "method") == 0 &&
                     len == 4 && val[3] == 0)
                out->psci = memcmp(val, "hvc", 3) == 0   ? 1
                            : memcmp(val, "smc", 3) == 0 ? 2 : 0;
            else if (depth == 2 && in_cpus && len == 4 &&
                     strcmp(pname, "#address-cells") == 0)
                cpu_cells = be32(val);
            else if (depth == 3 && this_cpu >= 0 && this_cpu < 8 &&
                     strcmp(pname, "reg") == 0 && cpu_cells >= 1 &&
                     cpu_cells <= 2 && len >= 4 * cpu_cells)
                out->cpu_id[this_cpu] = cells_value(val, cpu_cells);
            p += (len + 3) & ~3u;
        } else if (tok == FDT_NOP) {
            continue;
        } else if (tok == FDT_END) {
            break;
        } else {
            return -1;
        }
        /* A number of cells this kernel cannot hold in 64 bits would
           read as nonsense; better to say the tree does not add up */
        if (addr_cells > 2 || size_cells > 2 || rm_acells > 2 ||
            rm_scells > 2)
            return -1;
    }
    /* The virtual timer, the third of the timer's interrupts: <type
       number flags> as the GIC's binding writes them, with a fourth
       cell where a GICv3 splits its PPIs between clusters. Only a
       private one (type 1) can be a core's timer. */
    uint32_t ic = f.gic_icells ? f.gic_icells : 3;
    if (f.tmr_irq && (ic == 3 || ic == 4) && f.tmr_irq_len >= 3 * 4 * ic) {
        const uint8_t *v = f.tmr_irq + 2 * 4 * ic;
        if (be32(v) == 1 && be32(v + 4) < 16)
            out->vtimer = be32(v + 4) + 16;
    }
    return 0;
}
