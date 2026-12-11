#ifndef THREADOS_ARM64_FDT_H
#define THREADOS_ARM64_FDT_H

#include <stdint.h>

/* The flattened device tree - how an ARM board describes itself.
 *
 * A PC is found out by asking it: PCI configuration space, ACPI tables,
 * the BIOS memory map. An ARM board mostly cannot be asked; instead the
 * firmware (here QEMU) hands the kernel a tree of nodes - memory, cores,
 * the interrupt controller, every device and its addresses - in a
 * compact big-endian blob. What this kernel needs from it so far: */
/* QEMU's virt machine has 32 virtio-mmio slots */
#define FDT_MAX_VIRTIO 32

/* A phone's bootloader writes its RAM as several ranges, with holes
   for what is not the kernel's at all */
#define FDT_MAX_MEM 16
/* ... and keeps more back in /reserved-memory: the modem's, the DSPs',
   TrustZone's, the screen the bootloader drew - three or four dozen on
   a Qualcomm phone */
#define FDT_MAX_RESERVED 64

struct fdt_info {
    uint64_t mem_base;       /* where the lowest memory range starts */
    uint64_t mem_top;        /* where the highest one ends */
    uint64_t mem_total;      /* every memory range, added up */
    int mem_n;               /* the ranges, as the tree lists them */
    uint64_t mem_start[FDT_MAX_MEM], mem_size[FDT_MAX_MEM];
    /* Memory that is RAM but not the kernel's to hand out: the header's
       /memreserve/ entries and the regions under /reserved-memory that
       have a fixed place. no-map ones must not even be mapped - the
       processor may read ahead into any mapped memory, and on a
       Qualcomm phone a read of the modem's or TrustZone's memory resets
       it. 'lost' counts what did not fit, so the kernel can refuse
       rather than hand out memory it was told not to. */
    int resv_n, resv_lost;
    uint64_t resv_start[FDT_MAX_RESERVED], resv_size[FDT_MAX_RESERVED];
    uint8_t resv_nomap[FDT_MAX_RESERVED];
    int cpus;                /* cores the board says it has */
    uint64_t cpu_id[8];      /* the first eight cores' MPIDRs, in order */
    int psci;                /* how to call the firmware: 1 hvc, 2 smc, 0 none */
    int gic_version;         /* the interrupt controller: 2, 3, 0 = none */
    uint64_t gic_dist;       /* its distributor */
    uint64_t gic_cpu;        /* its CPU interface (v2), or its first
                                redistributor (v3) */
    const char *bootargs;    /* /chosen/bootargs, inside the tree; or 0 */
    /* /chosen/linux,initrd-start and -end: where a bootloader that
       speaks Linux's protocol put the ramdisk (end not included); 0, 0
       when it put none */
    uint64_t initrd_start, initrd_end;
    uint64_t fwcfg;          /* QEMU's fw_cfg (qemu,fw-cfg-mmio), or 0 */
    uint64_t rtc;            /* a PL031 real-time clock (arm,pl031), or 0 */
    uint64_t uart;           /* a PL011 serial port (arm,pl011), or 0 */
    /* The generic timer's virtual timer (arm,armv8-timer): the GIC's
       ID for it, from the third of the node's interrupts - Linux's
       order is secure physical, non-secure physical, virtual,
       hypervisor. QEMU puts it at PPI 11 (27), older Qualcomm phones
       at PPI 3 (19). 0 when the tree names none. */
    uint32_t vtimer;
    /* A screen the bootloader left lit (simple-framebuffer, as a child
       of the root or of /chosen): where its memory is, how large, the
       bytes from one row to the next, and its pixels' layout - FB_*,
       0 when there is none this kernel can draw on */
    uint64_t fb_base, fb_size;
    uint32_t fb_w, fb_h, fb_stride;
    int fb_format;
    int virtio_n;            /* virtio-mmio transports (virtio,mmio) */
    uint64_t virtio_base[FDT_MAX_VIRTIO];
    uint32_t virtio_irq[FDT_MAX_VIRTIO];  /* the GIC's number for each */
};

/* The pixel layouts of simple-framebuffer's "format" this kernel draws:
   a8r8g8b8 and x8r8g8b8; a8b8g8r8 and x8b8g8r8; r8g8b8; r5g6b5 - named
   from the most significant bit down, so blue is the first byte of a
   little-endian a8r8g8b8 pixel */
#define FB_XRGB8888 1
#define FB_XBGR8888 2
#define FB_RGB888   3
#define FB_RGB565   4

/* Whether a valid tree header is at this address */
int fdt_valid(const void *blob);
/* Its total size in bytes, from the header */
uint32_t fdt_size(const void *blob);
/* Walks the tree, reading no more than 'room' bytes from its start -
   the header's own idea of the size is the tree's word and is checked
   against this, not trusted. 0 = read; -1 = it does not add up (larger
   than the room, an offset past its end, a name with no end, a
   property longer than its block). */
int fdt_scan(const void *blob, uint32_t room, struct fdt_info *out);

#endif
