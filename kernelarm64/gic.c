/* The Generic Interrupt Controller, versions 2 and 3
 *
 * What the 8259 and the APIC are on a PC. It has a distributor, which
 * knows every interrupt - whether it is enabled, how urgent it is,
 * which core it goes to - and a CPU interface for each core, which hands
 * the core the most urgent pending interrupt (taking it acknowledges it)
 * and is told when it has been dealt with.
 *
 * Interrupt IDs 0-15 are software-generated, 16-31 are private to each
 * core (its timers among them), 32 and up are shared devices.
 *
 * The two versions differ in where those halves are. A v2 (QEMU's virt
 * by default) has its CPU interface in memory, at one address that
 * reaches a different one on every core. A v3 - what every phone since
 * about 2016 has, Qualcomm's included - has it in system registers
 * (ICC_*), and puts what is private to a core (its own interrupts'
 * enable bits and priorities) in a "redistributor" of its own: one
 * after another in memory, each saying whose it is. A v3 also routes a
 * device's interrupt to a core by that core's affinity (its MPIDR)
 * rather than by a bit per core, which is why it can have more than
 * eight.
 *
 * The addresses come from the device tree: the distributor, and the v2's
 * CPU interface or the v3's first redistributor.
 */

#include "../kernel/include/random.h"
#include <stdint.h>
#include "arm64.h"
#include "uart.h"

#define GICD_CTLR       0x000
#define GICD_ISENABLER  0x100
#define GICD_ISPENDR    0x200
#define GICD_IPRIORITYR 0x400
#define GICD_ITARGETSR  0x800

#define GICC_CTLR       0x000
#define GICC_PMR        0x004
#define GICC_IAR        0x00C
#define GICC_EOIR       0x010

/* Version 3: the distributor's other registers */
#define GICD_TYPER      0x004
#define GICD_IGROUPR    0x080
#define GICD_IROUTER    0x6000          /* 64 bits for each shared ID */
#define GICD_CTLR_RWP   (1u << 31)      /* a write still taking effect */
/* ARE (affinity routing), group 1's enable under either view of the
   register - a kernel at non-secure EL1, or one with the GIC to itself
   as on QEMU's virt - the way Linux writes it */
#define GICD_CTLR_V3    0x13

/* ... and a redistributor's: its first 64 KiB, then its SGIs' and
   PPIs' 64 KiB */
#define GICR_TYPER      0x008           /* 64 bits */
#define GICR_WAKER      0x014
#define GICR_SGI        0x10000
#define GICR_IGROUPR0   0x080
#define GICR_ISENABLER0 0x100
#define GICR_ISPENDR0   0x200
#define GICR_IPRIORITYR 0x400
#define TYPER_LAST      (1u << 4)       /* the last redistributor */
#define TYPER_VLPIS     (1u << 1)       /* two more frames: 256 KiB each */
#define WAKER_ASLEEP    (1u << 1)       /* ProcessorSleep */
#define WAKER_CHILDREN  (1u << 2)       /* ChildrenAsleep */

/* The CPU interface of a v3, as system registers. Spelled by number,
   which every assembler takes. */
#define ICC_PMR_EL1     "S3_0_C4_C6_0"
#define ICC_IAR1_EL1    "S3_0_C12_C12_0"
#define ICC_EOIR1_EL1   "S3_0_C12_C12_1"
#define ICC_BPR1_EL1    "S3_0_C12_C12_3"
#define ICC_CTLR_EL1    "S3_0_C12_C12_4"
#define ICC_SRE_EL1     "S3_0_C12_C12_5"
#define ICC_IGRPEN1_EL1 "S3_0_C12_C12_7"

#define SPURIOUS        1023
#define HANDLED_IDS     64

static int version;
static uintptr_t gicd, gicc, gicr;
static uint64_t first_core;             /* v3: where devices' IDs go */
static void (*handlers[HANDLED_IDS])(void);

static inline void w32(uintptr_t base, unsigned off, uint32_t v)
{
    *(volatile uint32_t *)(base + off) = v;
}

static inline uint32_t r32(uintptr_t base, unsigned off)
{
    return *(volatile uint32_t *)(base + off);
}

static inline uint64_t r64(uintptr_t base, unsigned off)
{
    return *(volatile uint64_t *)(base + off);
}

static inline void w64(uintptr_t base, unsigned off, uint64_t v)
{
    *(volatile uint64_t *)(base + off) = v;
}

#define icc_read(r) ({                                      \
    uint64_t __v;                                           \
    __asm__ volatile("mrs %0, " r : "=r"(__v));             \
    __v;                                                    \
})
#define icc_write(r, v)                                     \
    __asm__ volatile("msr " r ", %0" : : "r"((uint64_t)(v)))

/* A core's affinity as a redistributor gives it (GICR_TYPER's top half):
   Aff3.Aff2.Aff1.Aff0, where MPIDR keeps Aff3 apart from the rest */
static uint32_t affinity(uint64_t mpidr)
{
    return (uint32_t)(mpidr & 0xFFFFFF) | (uint32_t)((mpidr >> 32) & 0xFF) << 24;
}

/* This core's redistributor: they lie one after another, each saying
   whose it is and whether it is the last. A core that finds none of
   its own gets 0. */
static uintptr_t my_redistributor(void)
{
    uint32_t want = affinity(read_sysreg(mpidr_el1));
    uintptr_t rd = gicr;
    for (int i = 0; rd && i < 256; i++) {
        uint64_t typer = r64(rd, GICR_TYPER);
        if ((uint32_t)(typer >> 32) == want)
            return rd;
        if (typer & TYPER_LAST)
            break;
        rd += (typer & TYPER_VLPIS) ? 0x40000 : 0x20000;
    }
    return 0;
}

/* A write to the distributor's control register takes effect a while
   after it is made, and nothing else may be changed until it has */
static void dist_settle(void)
{
    for (int i = 0; i < 1000000 && (r32(gicd, GICD_CTLR) & GICD_CTLR_RWP);
         i++)
        ;
}

int gic_init(int v, uint64_t dist, uint64_t cpu)
{
    if ((v != 2 && v != 3) || !dist || !cpu)
        return -1;
    version = v;
    gicd = (uintptr_t)dist;
    if (v == 2) {
        gicc = (uintptr_t)cpu;
        w32(gicd, GICD_CTLR, 0);
        w32(gicc, GICC_CTLR, 0);
        w32(gicd, GICD_CTLR, 1);
        gic_init_cpu();
        return 0;
    }

    gicr = (uintptr_t)cpu;
    if (!my_redistributor())
        return -2;
    first_core = read_sysreg(mpidr_el1) & 0xFF00FFFFFFull;
    w32(gicd, GICD_CTLR, 0);
    dist_settle();
    /* Every device's interrupt in group 1, the one that comes as an
       IRQ. Group 0 comes as an FIQ, which this kernel does not take,
       and is where every interrupt starts on a GIC that is the
       kernel's alone. (Under a secure monitor the monitor sets these,
       and a write from here changes nothing.) */
    uint32_t lines = 32 * ((r32(gicd, GICD_TYPER) & 0x1F) + 1);
    for (uint32_t id = 32; id < lines; id += 32)
        w32(gicd, GICD_IGROUPR + id / 8, ~0u);
    w32(gicd, GICD_CTLR, GICD_CTLR_V3);
    dist_settle();
    gic_init_cpu();
    return 0;
}

/* Every core sets up its own interface: on a v2 the banked one in
   memory, on a v3 its redistributor and its system registers */
void gic_init_cpu(void)
{
    if (version == 2 && gicc) {
        /* Let every priority through; urgency is sorted out per
           interrupt */
        w32(gicc, GICC_PMR, 0xFF);
        w32(gicc, GICC_CTLR, 1);
        return;
    }
    if (version != 3)
        return;
    uintptr_t rd = my_redistributor();
    if (!rd) {
        printk("GICv3: core %lx has no redistributor of its own\n",
               (unsigned long)(read_sysreg(mpidr_el1) & 0xFF00FFFFFFull));
        return;
    }
    /* A redistributor starts asleep and passes nothing on until it is
       woken - and says when it is */
    w32(rd, GICR_WAKER, r32(rd, GICR_WAKER) & ~WAKER_ASLEEP);
    for (int i = 0; i < 1000000 && (r32(rd, GICR_WAKER) & WAKER_CHILDREN);
         i++)
        ;
    w32(rd + GICR_SGI, GICR_IGROUPR0, ~0u);
    /* The system registers, not the memory-mapped interface: boot.S
       has let EL1 use them where it came from EL2 */
    icc_write(ICC_SRE_EL1, icc_read(ICC_SRE_EL1) | 1);
    __asm__ volatile("isb");
    icc_write(ICC_PMR_EL1, 0xFF);
    icc_write(ICC_BPR1_EL1, 0);
    icc_write(ICC_CTLR_EL1, 0);         /* EOI both drops and finishes */
    icc_write(ICC_IGRPEN1_EL1, 1);
    __asm__ volatile("isb");
}

/* This core's own interrupts (IDs 0 to 31) that are pending, a bit
   each - asserted ones too that are not enabled, which is what tells a
   timer raising another number than the one the tree gave */
uint32_t gic_private_pending(void)
{
    if (!gicd)
        return 0;
    if (version == 3) {
        uintptr_t rd = my_redistributor();
        return rd ? r32(rd + GICR_SGI, GICR_ISPENDR0) : 0;
    }
    return r32(gicd, GICD_ISPENDR);   /* the first word is banked per core */
}

void gic_enable(unsigned intid, void (*handler)(void))
{
    if (intid >= HANDLED_IDS || !gicd)
        return;
    handlers[intid] = handler;
    if (version == 3) {
        if (intid < 32) {
            /* A core's own interrupts are its redistributor's */
            uintptr_t rd = my_redistributor();
            if (!rd)
                return;
            *(volatile uint8_t *)(rd + GICR_SGI + GICR_IPRIORITYR + intid) =
                0xA0;
            w32(rd + GICR_SGI, GICR_ISENABLER0, 1u << intid);
            return;
        }
        *(volatile uint8_t *)(gicd + GICD_IPRIORITYR + intid) = 0xA0;
        /* To the first core, by its affinity, as v2's target bits do */
        w64(gicd, GICD_IROUTER + 8 * intid, first_core);
        w32(gicd, GICD_ISENABLER + 4 * (intid / 32), 1u << (intid % 32));
        return;
    }
    /* Priority registers take a byte per interrupt; lower is more
       urgent, and anything under the mask in PMR gets through. For the
       first 32 IDs both these and the enable bits are banked per core,
       like the CPU interface: each core enables its own timer. */
    *(volatile uint8_t *)(gicd + GICD_IPRIORITYR + intid) = 0xA0;
    /* A device's interrupt (32 and on) goes to the first core: nobody
       is its target until told, and then it is never raised */
    if (intid >= 32)
        *(volatile uint8_t *)(gicd + GICD_ITARGETSR + intid) = 1;
    w32(gicd, GICD_ISENABLER + 4 * (intid / 32), 1u << (intid % 32));
}

void gic_irq(void)
{
    uint32_t iar, id;
    if (version == 3) {
        iar = (uint32_t)icc_read(ICC_IAR1_EL1);
        id = iar & 0xFFFFFF;
        if (id >= 1020 && id <= 1023)
            return;          /* gone, or not for this kernel's group */
    } else if (gicc) {
        iar = r32(gicc, GICC_IAR);
        id = iar & 0x3FF;
        if (id == SPURIOUS)
            return;          /* gone by the time it was asked for */
    } else {
        return;
    }
    /* When it came is the pool's (kernel/random.c), as on the PC */
    random_add_interrupt((int)id);
    if (id < HANDLED_IDS && handlers[id])
        handlers[id]();
    else
        printk("An interrupt nobody asked for: %u\n", id);
    if (version == 3)
        icc_write(ICC_EOIR1_EL1, iar);
    else
        w32(gicc, GICC_EOIR, iar);
}

/* selftest=spi: a device's interrupt without the device. ID 47 (SPI 15,
   which none of virt's devices has) is made pending by hand - the
   distributor's ISPENDR, the same on both versions - and has to reach
   the first core through everything a device's goes through: its
   group, its route (v2's target bits, v3's affinity), its priority and
   its enable bit. The timer alone proves only a core's own interrupts,
   and the drivers that use device interrupts also poll, so a lost one
   would only make them slow. */
#define TEST_SPI 47
static volatile int test_seen = -1, test_count;

static void test_spi(void)
{
    test_seen = (int)cpu_this()->id;
    test_count++;
}

void gic_selftest_spi(void)
{
    if (!gicd)
        return;
    gic_enable(TEST_SPI, test_spi);
    w32(gicd, GICD_ISPENDR + 4 * (TEST_SPI / 32), 1u << (TEST_SPI % 32));
    uint64_t until = counter_now() + timer_freq() / 5;
    while (!test_count && counter_now() < until)
        __asm__ volatile("wfi");
    if (test_count)
        printk("Interrupt controller: ID %u, made pending by hand, reached "
               "core %d %s\n", TEST_SPI, test_seen,
               test_count == 1 ? "once" : "more than once");
    else
        printk("Interrupt controller: ID %u, made pending by hand, never "
               "came\n", TEST_SPI);
}
