/* Driver for the Realtek RTL8111/8168 gigabit card (PCIe)
 *
 * The registers are reachable two ways, through I/O ports (BAR0) and
 * through memory (BAR2); the ports need no mapping, so we take them, as
 * for the RTL8139.
 *
 * Traffic goes through two rings of sixteen-byte descriptors. Unlike
 * the e1000's, a descriptor says itself who holds it: the OWN bit, set
 * by us to hand it to the card and cleared by the card when it is done.
 * The ring has no length register either - the last descriptor carries
 * EOR, "end of ring", and the card goes back to the first after it.
 * Sending is a write to TPPoll: "look at the ring again".
 *
 * The family is large - a chip version in TxConfig tells its members
 * apart, and Linux keeps pages of per-version fixes. Those that matter
 * to a card that is merely to send and receive are taken from it
 * (r8169_main.c): from the 8168G on, receiving is gated (RXDV_GATED_EN
 * in MISC) until the driver opens it; the PHY may have been left
 * powered down by whoever had the card before - firmware, or another
 * system shutting down; and the 8168G and later may be handed over
 * "out of band", their own controller holding the MAC for wake-on-LAN,
 * and want the FIFO their receiver and transmitter share laid out
 * again. A laptop's 8168GU without that last step received a few
 * frames and had no answer to anything it sent.
 *
 * What the card says it did - its own counts of frames sent, received,
 * missed and failed - goes to the log each time DHCP gets no answer
 * (rtl8168_report), so that a laptop without a network can be read
 * from its own screen.
 *
 * Receiving is polled, by a thread of the driver's: the interrupt of a
 * PCIe card reaches the 8259 only if the machine's firmware routed it
 * there, and on a UEFI laptop nothing promises that.
 */

#include <stdint.h>
#include "include/rtl8168.h"
#include "include/pci.h"
#include "include/devices.h"
#include "include/io.h"
#include "include/printk.h"
#include "include/string.h"
#include "include/net.h"
#include "include/task.h"

#define RTL_VENDOR      0x10EC

/* Registers (offsets from the I/O base) */
#define REG_IDR0        0x00       /* the MAC address, six bytes */
#define REG_MAR0        0x08       /* the multicast filter, eight bytes */
#define REG_DTCCR       0x10       /* where the card is to put its counts (64 bits) */
#define REG_TNPDS       0x20       /* where the transmit ring lies (64 bits) */
#define REG_CMD         0x37
#define REG_TPPOLL      0x38
#define REG_IMR         0x3C
#define REG_ISR         0x3E
#define REG_TCR         0x40       /* TxConfig; its top bits: the chip version */
#define REG_RCR         0x44       /* RxConfig */
#define REG_9346CR      0x50       /* unlocks the configuration registers */
#define REG_CONFIG2     0x53
#define REG_CONFIG3     0x54
#define REG_CONFIG5     0x56
#define REG_PHYAR       0x60       /* the PHY's registers, before the 8168G */
#define REG_PHYSTATUS   0x6C
#define REG_PMCH        0x6F       /* power of the PLL, from the 8168G on */
#define REG_ERIDR       0x70       /* the extended registers (ERI): data */
#define REG_ERIAR       0x74       /* and address */
#define REG_EPHYAR      0x80       /* the PCIe PHY's registers */
#define REG_OCPDR       0xB0       /* the MAC's OCP registers, from the 8168G on */
#define REG_GPHY_OCP    0xB8       /* the PHY's registers, from the 8168G on */
#define REG_MCU         0xD3       /* the chip's own controller */
#define REG_RMS         0xDA       /* the largest frame it is to take in */
#define REG_CPCR        0xE0       /* C+ command */
#define REG_INTRMIT     0xE2       /* interrupt coalescing */
#define REG_RDSAR       0xE4       /* where the receive ring lies (64 bits) */
#define REG_MTPS        0xEC       /* the largest frame to send, in 128 B */
#define REG_MISC        0xF0

#define CMD_RESET       0x10
#define CMD_RX_ENABLE   0x08
#define CMD_TX_ENABLE   0x04
#define TPPOLL_NPQ      0x40       /* the normal priority ring has work */

#define RCR_AAP         0x01       /* every frame (we do not want that) */
#define RCR_APM         0x02       /* frames to our address */
#define RCR_AM          0x04       /* multicast */
#define RCR_AB          0x08       /* broadcast */
/* How it is to take frames in, by generation (Linux's rtl_init_rxcfg):
   no early threshold and unlimited DMA bursts on the older chips; on
   the 8168G and later, 128-byte interrupts, several frames per DMA,
   unlimited bursts and early receive off */
#define RCR_OLD         ((7u << 13) | (7u << 8))
#define RCR_G           ((1u << 15) | (1u << 14) | (1u << 11) | (7u << 8))
/* The gap between frames the standard asks for (96 bit times), and
   unlimited DMA bursts; from the 8168G on, the FIFO sized by the chip */
#define TCR_IFG_DMA     ((3u << 24) | (7u << 8))
#define TCR_AUTO_FIFO   (1u << 7)

#define TCR_EMPTY       (1u << 11) /* (read) the transmit FIFO is empty */

#define MISC_RXDV_GATED (1u << 19)
#define MCU_NOW_IS_OOB  0x80       /* the chip's controller has the MAC */
#define MCU_RXTX_EMPTY  0x30       /* both FIFOs empty */
#define MCU_LL_READY    0x02       /* the FIFO's list is laid out */
#define CONFIG2_CLKREQ  0x80
#define CONFIG3_L23     0x02       /* "ready to enter L2/L3" */
#define CONFIG5_ASPM    0x01
/* Of the C+ command the firmware left, what Linux keeps (CPCMD_MASK):
   the interrupt timer, checksum and VLAN offload as they are; debug
   output, ASF management and forced flow control cleared */
#define CPCR_KEEP       ((1u << 13) | (1u << 6) | (1u << 5) | 3u)
#define DTCCR_DUMP      0x08
/* What ISR latches, interrupts on or not */
#define ISR_TOK         0x0004
#define ISR_TER         0x0008
#define ISR_TDU         0x0080     /* the card found no descriptor of its own */
#define PHYSTATUS_LINK  0x02
#define PHYSTATUS_1000  0x10
#define PHYSTATUS_100   0x08
#define PHYSTATUS_10    0x04
#define PHYSTATUS_FULL  0x01

/* The first word of a descriptor */
#define DESC_OWN        (1u << 31) /* the card's */
#define DESC_EOR        (1u << 30) /* the last in the ring */
#define DESC_FS         (1u << 29) /* the first piece of a frame */
#define DESC_LS         (1u << 28) /* the last piece */
#define RX_RES          (1u << 21) /* something was wrong with the frame */
#define DESC_LEN        0x3FFF

#define RX_DESC         64
#define TX_DESC         32
#define BUF_SIZE        2048
#define MIN_FRAME       60         /* without the CRC, which the card adds */

struct desc {
    uint32_t opts1;
    uint32_t opts2;
    uint64_t addr;
} __attribute__((packed));

/* The card wants each ring on a 256-byte boundary. The kernel sits in
   the identity mapping, so an address in .bss is also the physical one
   the card is given. */
static struct desc rx_ring[RX_DESC] __attribute__((aligned(256)));
static struct desc tx_ring[TX_DESC] __attribute__((aligned(256)));
static uint8_t rx_bufs[RX_DESC][BUF_SIZE] __attribute__((aligned(16)));
static uint8_t tx_bufs[TX_DESC][BUF_SIZE] __attribute__((aligned(16)));

/* Where the card writes its counts when asked: 64 bytes on a 64-byte
   boundary, little-endian (Linux's struct rtl8169_counters) */
static uint8_t tally[64] __attribute__((aligned(64)));

static uint16_t io;
static int present;
static uint8_t mac[6];
static uint32_t rx_packets, tx_packets;
static uint32_t tx_done;           /* of those, handed back by the card */
static uint32_t rx_current, tx_next;
static uint32_t xid;               /* the chip version, from TxConfig */
static uint16_t cp_cmd;

int rtl8168_present(void)          { return present; }
int rtl8168_link(void)             { return (inb(io + REG_PHYSTATUS) & PHYSTATUS_LINK) != 0; }
const uint8_t *rtl8168_mac(void)   { return mac; }
uint32_t rtl8168_rx_packets(void)  { return rx_packets; }
uint32_t rtl8168_tx_packets(void)  { return tx_packets; }

/* The 8168G and everything after it (8168EP, 8168H): versions whose
   PHY sits behind OCP and whose receiving starts out gated. The same
   list as Linux's RTL_GIGA_MAC_VER_40 and up. */
static int is_8168g_or_later(void)
{
    static const uint16_t later[] = { 0x4c0, 0x4c1, 0x509, 0x5c8, 0x500,
                                      0x501, 0x502, 0x541, 0x6c0 };
    for (unsigned i = 0; i < sizeof(later) / sizeof(later[0]); i++)
        if ((xid & 0x7cf) == later[i])
            return 1;
    return (xid & 0x7c8) == 0x540;     /* the rest of the 8168H's */
}

/* The PHY's registers: through PHYAR, or from the 8168G on through OCP,
   where its standard registers lie at 0xA400, two bytes apart (the
   address goes in halved). Bit 31 is the handshake: set by whoever
   starts a write, set by the card when a read is done. */
static uint16_t phy_read(int reg)
{
    uint16_t port = is_8168g_or_later() ? REG_GPHY_OCP : REG_PHYAR;
    uint32_t at = is_8168g_or_later() ? (0xA400 + (uint32_t)reg * 2) >> 1
                                      : (uint32_t)(reg & 0x1F);
    outl(io + port, at << 16);
    for (int i = 0; i < 10000; i++) {
        uint32_t v = inl(io + port);
        if (v & (1u << 31))
            return (uint16_t)v;
        io_wait();
    }
    return 0xFFFF;
}

static void phy_write(int reg, uint16_t value)
{
    if (is_8168g_or_later()) {
        uint32_t at = 0xA400 + (uint32_t)reg * 2;
        outl(io + REG_GPHY_OCP, (1u << 31) | ((at >> 1) << 16) | value);
        for (int i = 0; i < 10000 && (inl(io + REG_GPHY_OCP) & (1u << 31)); i++)
            io_wait();
    } else {
        outl(io + REG_PHYAR, (1u << 31) | ((uint32_t)(reg & 0x1F) << 16) | value);
        for (int i = 0; i < 10000 && (inl(io + REG_PHYAR) & (1u << 31)); i++)
            io_wait();
    }
}

/* A write to port 0x80, io_wait, takes about a microsecond on a PC:
   the waits Linux gives the chip, in those */
static void delay_us(unsigned us)
{
    while (us--)
        io_wait();
}

/* The extended registers, from the 8168E on: the address and which
   bytes of the word to write go to ERIAR, the handshake in bit 31 as
   for the PHY */
static void eri_write(uint32_t addr, uint32_t bytes, uint32_t value)
{
    outl(io + REG_ERIDR, value);
    outl(io + REG_ERIAR, (1u << 31) | (bytes << 12) | addr);
    for (int i = 0; i < 10000 && (inl(io + REG_ERIAR) & (1u << 31)); i++)
        io_wait();
}

static uint32_t eri_read(uint32_t addr)
{
    outl(io + REG_ERIAR, (0xFu << 12) | addr);
    for (int i = 0; i < 10000; i++) {
        if (inl(io + REG_ERIAR) & (1u << 31))
            return inl(io + REG_ERIDR);
        io_wait();
    }
    return 0xFFFFFFFF;
}

static void eri_modify(uint32_t addr, uint32_t clear, uint32_t set)
{
    eri_write(addr, 0xF, (eri_read(addr) & ~clear) | set);
}

/* The MAC's own registers behind OCP, from the 8168G on: no handshake,
   the address (halved) above the data in one word */
static uint16_t mac_ocp_read(uint32_t reg)
{
    outl(io + REG_OCPDR, reg << 15);
    return (uint16_t)inl(io + REG_OCPDR);
}

static void mac_ocp_modify(uint32_t reg, uint16_t clear, uint16_t set)
{
    uint16_t v = (uint16_t)((mac_ocp_read(reg) & ~clear) | set);
    outl(io + REG_OCPDR, (1u << 31) | (reg << 15) | v);
}

/* The PHY of the PCIe link (not the Ethernet one) */
static uint16_t ephy_read(int reg)
{
    outl(io + REG_EPHYAR, (uint32_t)(reg & 0x1F) << 16);
    for (int i = 0; i < 1000; i++) {
        uint32_t v = inl(io + REG_EPHYAR);
        if (v & (1u << 31))
            return (uint16_t)v;
        io_wait();
    }
    return 0xFFFF;
}

static void ephy_write(int reg, uint16_t value)
{
    outl(io + REG_EPHYAR, (1u << 31) | ((uint32_t)(reg & 0x1F) << 16) | value);
    for (int i = 0; i < 1000 && (inl(io + REG_EPHYAR) & (1u << 31)); i++)
        io_wait();
    delay_us(10);
}

/* Linux's tables for the 8168G's PCIe PHY: register, bits to clear,
   bits to set */
struct ephy_fix { uint8_t reg; uint16_t clear, set; };
static const struct ephy_fix ephy_8168g_1[] = {
    { 0x00, 0x0008, 0x0000 }, { 0x0C, 0x3FF0, 0x0820 },
    { 0x1E, 0x0000, 0x0001 }, { 0x19, 0x8000, 0x0000 },
};
static const struct ephy_fix ephy_8168g_2[] = {
    { 0x00, 0x0008, 0x0000 }, { 0x0C, 0x3FF0, 0x0820 },
    { 0x19, 0xFFFF, 0x7C00 }, { 0x1E, 0xFFFF, 0x20EB },
    { 0x0D, 0xFFFF, 0x1666 }, { 0x00, 0xFFFF, 0x10A3 },
    { 0x06, 0xFFFF, 0xF050 }, { 0x04, 0x0000, 0x0010 },
    { 0x1D, 0x4000, 0x0000 },
};

static void ephy_fixes(const struct ephy_fix *f, int n)
{
    for (int i = 0; i < n; i++)
        ephy_write(f[i].reg,
                   (uint16_t)((ephy_read(f[i].reg) & ~f[i].clear) | f[i].set));
}

/* Waits for MCU bits to be set, as Linux does: 42 looks, 100 us apart */
static int wait_mcu(uint8_t bits)
{
    for (int i = 0; i < 42; i++) {
        if ((inb(io + REG_MCU) & bits) == bits)
            return 1;
        delay_us(100);
    }
    return 0;
}

/* The 8168G and later, before the reset (Linux's rtl_hw_init_8168g):
   receiving gated and both directions stopped, the MAC taken back from
   the chip's own controller, and the list that lays out the FIFO the
   receiver and the transmitter share built again - in two steps,
   each waited for */
static int hw_init_8168g(void)
{
    outl(io + REG_MISC, inl(io + REG_MISC) | MISC_RXDV_GATED);
    delay_us(2000);
    for (int i = 0; i < 42 && !(inl(io + REG_TCR) & TCR_EMPTY); i++)
        delay_us(100);
    wait_mcu(MCU_RXTX_EMPTY);
    outb(io + REG_CMD, inb(io + REG_CMD) & ~(CMD_RX_ENABLE | CMD_TX_ENABLE));
    delay_us(1000);
    outb(io + REG_MCU, inb(io + REG_MCU) & ~MCU_NOW_IS_OOB);
    mac_ocp_modify(0xE8DE, 1u << 14, 0);
    int ready = wait_mcu(MCU_LL_READY);
    mac_ocp_modify(0xE8DE, 0, 1u << 15);
    return wait_mcu(MCU_LL_READY) && ready;
}

/* The 8168G's own start (Linux's rtl_hw_start_8168g and the PCIe PHY
   table of its version), with the configuration registers unlocked.
   The ASPM entry latency it sets too is left out: ASPM stays off. */
static void start_8168g(void)
{
    eri_write(0xC8, 0xF, (0x08u << 16) | 0x02);  /* FIFO sizes: receive */
    eri_write(0xE8, 0xF, (0x10u << 16) | 0x06);  /* and transmit */
    eri_write(0xCC, 0x1, 0x38);                  /* pause frames below */
    eri_write(0xD0, 0x1, 0x48);                  /* and above */
    eri_modify(0xDC, 1, 0);                      /* the packet filter, reset */
    eri_modify(0xDC, 0, 1);
    eri_write(0x2F8, 0x3, 0x1D8F);
    outl(io + REG_MISC, inl(io + REG_MISC) & ~MISC_RXDV_GATED);
    eri_write(0xC0, 0x3, 0);
    eri_write(0xB8, 0x3, 0);
    eri_modify(0x2FC, 0x06, 0x01);
    eri_modify(0x1B0, 1u << 12, 0);
    /* (a PCI reset in L2/L3 otherwise leaves the chip unusable) */
    outb(io + REG_CONFIG3, inb(io + REG_CONFIG3) & ~CONFIG3_L23);
    if (xid == 0x509)
        ephy_fixes(ephy_8168g_2, sizeof(ephy_8168g_2) / sizeof(ephy_8168g_2[0]));
    else
        ephy_fixes(ephy_8168g_1, sizeof(ephy_8168g_1) / sizeof(ephy_8168g_1[0]));
}

/* ASPM L1 off on the PCIe link, at the card's end, as Linux's probe
   does ("random device stop working problems as well as full system
   hangs"). Returns what was enabled: bit 0 L0s, bit 1 L1. */
static int link_l1_off(const struct pci_dev *dev)
{
    if (!((pci_config_read(dev->bus, dev->slot, dev->func, 0x04) >> 16) & 0x10))
        return 0;                      /* no capability list */
    int at = (int)(pci_config_read(dev->bus, dev->slot, dev->func, 0x34) & 0xFC);
    for (int n = 0; at >= 0x40 && n < 48; n++) {
        uint32_t h = pci_config_read(dev->bus, dev->slot, dev->func, at);
        if ((h & 0xFF) == 0x10) {      /* PCI Express */
            uint32_t lc = pci_config_read(dev->bus, dev->slot, dev->func,
                                          at + 0x10);
            /* Link Control only: the status above it has bits that a
               one written clears, and a zero leaves */
            if (lc & 0x2)
                pci_config_write(dev->bus, dev->slot, dev->func, at + 0x10,
                                 lc & 0xFFFD);
            return (int)(lc & 3);
        }
        at = (int)((h >> 8) & 0xFC);
    }
    return 0;
}

/* Counts the frames the card has handed back, in the order given */
static void reap_tx(void)
{
    while (tx_done != tx_packets &&
           !(tx_ring[tx_done % TX_DESC].opts1 & DESC_OWN))
        tx_done++;
}

static uint32_t tally32(int at)
{
    const volatile uint8_t *t = tally + at;
    return t[0] | t[1] << 8 | t[2] << 16 | (uint32_t)t[3] << 24;
}

static uint32_t tally16(int at)
{
    const volatile uint8_t *t = tally + at;
    return t[0] | t[1] << 8;
}

void rtl8168_report(void)
{
    if (!present)
        return;
    irqflags_t flags = irq_save();
    reap_tx();
    uint16_t isr = inw(io + REG_ISR);
    outw(io + REG_ISR, isr);           /* each report: since the last */
    uint8_t st = inb(io + REG_PHYSTATUS);
    memset(tally, 0, sizeof(tally));
    uint64_t at = (uint64_t)(uintptr_t)tally;
    outl(io + REG_DTCCR + 4, (uint32_t)(at >> 32));
    outl(io + REG_DTCCR, (uint32_t)at);
    outl(io + REG_DTCCR, (uint32_t)at | DTCCR_DUMP);
    int counted = 0;
    for (int i = 0; i < 10000; i++) {
        if (!(inl(io + REG_DTCCR) & DTCCR_DUMP)) {
            counted = 1;
            break;
        }
        io_wait();
    }
    irq_restore(flags);
    printk("[rtl8168] %u of %u frames handed back by the card; status %x "
           "(%s%s%s), PHY %x\n", tx_done, tx_packets, isr,
           isr & ISR_TOK ? "sent" : "nothing sent",
           isr & ISR_TER ? ", send errors" : "",
           isr & ISR_TDU ? ", ring empty" : "", st);
    if (!counted) {
        printk("[rtl8168] the card did not give its counts\n");
        return;
    }
    /* (the low half of each 64-bit count is plenty here) */
    printk("[rtl8168] the card counts %u sent (%u errors, %u aborted, "
           "%u underrun, %u+%u collisions), %u received (%u errors, "
           "%u missed; %u to us, %u broadcast, %u multicast)\n",
           tally32(0), tally32(16), tally16(60), tally16(62), tally32(32),
           tally32(36), tally32(8), tally32(24), tally16(28), tally32(40),
           tally32(48), tally32(56));
}

/* Takes in what the card has put in the receive ring; how many frames */
int rtl8168_poll(void)
{
    if (!present)
        return 0;
    int n = 0;
    /* (one turn of the ring at most: a card that hands nothing back
       must not keep the thread here) */
    for (int k = 0; k < RX_DESC && !(rx_ring[rx_current].opts1 & DESC_OWN); k++) {
        struct desc *d = &rx_ring[rx_current];
        uint32_t s = d->opts1;
        /* (the length includes the CRC; a frame in pieces would have
           to have outgrown a buffer, and RMS keeps that from happening) */
        uint32_t len = s & DESC_LEN;
        if ((s & DESC_FS) && (s & DESC_LS) && !(s & RX_RES) &&
            len > 4 && len <= BUF_SIZE) {
            rx_packets++;
            net_rx_from(NET_CARD_RTL8168, rx_bufs[rx_current],
                        (uint16_t)(len - 4));
            n++;
        }
        /* Back to the card, as it was given at the start */
        d->opts2 = 0;
        d->opts1 = DESC_OWN | (rx_current == RX_DESC - 1 ? DESC_EOR : 0) |
                   BUF_SIZE;
        rx_current = (rx_current + 1) % RX_DESC;
    }
    return n;
}

int rtl8168_send(const void *frame, uint16_t len)
{
    if (!present || len > BUF_SIZE)
        return -1;
    irqflags_t flags = irq_save();
    uint32_t i = tx_next;
    /* Still the card's: it has not got through the ring yet */
    for (int spin = 0; (tx_ring[i].opts1 & DESC_OWN) && spin < 200000; spin++)
        io_wait();
    if (tx_ring[i].opts1 & DESC_OWN) {
        irq_restore(flags);
        return -1;
    }
    reap_tx();
    memcpy(tx_bufs[i], frame, len);
    /* Short frames padded here: some of the family send them short */
    if (len < MIN_FRAME) {
        memset(tx_bufs[i] + len, 0, MIN_FRAME - len);
        len = MIN_FRAME;
    }
    tx_ring[i].addr = (uint64_t)(uintptr_t)tx_bufs[i];
    tx_ring[i].opts2 = 0;
    tx_ring[i].opts1 = DESC_OWN | DESC_FS | DESC_LS |
                       (i == TX_DESC - 1 ? DESC_EOR : 0) | len;
    tx_next = (i + 1) % TX_DESC;
    outb(io + REG_TPPOLL, TPPOLL_NPQ);
    tx_packets++;
    irq_restore(flags);
    return 0;
}

static void rx_thread(void *arg)
{
    (void)arg;
    for (;;) {
        if (!rtl8168_poll())
            task_sleep(2);         /* nothing came - do not spin */
    }
}

static int find_card(struct pci_dev *dev)
{
    /* 8168 is the PCIe chip; 8161 the same one under another number */
    return pci_find_device(RTL_VENDOR, 0x8168, dev) ||
           pci_find_device(RTL_VENDOR, 0x8161, dev);
}

int rtl8168_init(void)
{
    struct pci_dev dev;
    if (!find_card(&dev))
        return 0;
    device_claim(&dev, "rtl8168");
    if (!(dev.bar[0] & 1))
        return 0;
    io = (uint16_t)(dev.bar[0] & ~3u);
    pci_enable_bus_master(&dev);

    xid = (inl(io + REG_TCR) >> 20) & 0x7cf;
    int g = is_8168g_or_later();
    if (g)
        outb(io + REG_PMCH, inb(io + REG_PMCH) | 0xC0);   /* the PLL up */

    /* What the firmware left, for the log: whether the steps below had
       anything to undo is what tells a card they fixed from one they
       did not */
    uint8_t mcu = g ? inb(io + REG_MCU) : 0;
    uint16_t cp_found = inw(io + REG_CPCR);
    cp_cmd = cp_found & CPCR_KEEP;
    int aspm = link_l1_off(&dev);
    /* Nothing taken in until the rings are ours: the receive settings
       without a kind of frame to accept (Linux's rtl_init_rxcfg) */
    outl(io + REG_RCR, g ? RCR_G : RCR_OLD);
    outw(io + REG_IMR, 0);
    outw(io + REG_ISR, 0xFFFF);
    int fifo_ready = g ? hw_init_8168g() : 1;

    outb(io + REG_CMD, CMD_RESET);
    for (int i = 0; i < 100000 && (inb(io + REG_CMD) & CMD_RESET); i++)
        io_wait();
    if (inb(io + REG_CMD) & CMD_RESET)
        return 0;                      /* the card did not come back */
    outw(io + REG_IMR, 0);             /* polled: no interrupts */
    outw(io + REG_ISR, 0xFFFF);

    for (int i = 0; i < 6; i++)
        mac[i] = inb(io + REG_IDR0 + i);

    /* A PHY left powered down (BMCR bit 11) is powered up and asked to
       find the best the other end can do - auto-negotiation, restarted.
       One that is up is left alone: a restart would cost the link for
       seconds. */
    uint16_t bmcr = phy_read(0);
    if (bmcr != 0xFFFF && (bmcr & 0x0800))
        phy_write(0, (uint16_t)((bmcr & ~0x0800) | 0x1200));

    if (is_8168g_or_later())
        outl(io + REG_MISC, inl(io + REG_MISC) & ~MISC_RXDV_GATED);

    /* Every receive descriptor gets its buffer and goes to the card at
       once; nothing is sent yet, so the transmit ring is all ours */
    for (int i = 0; i < RX_DESC; i++) {
        rx_ring[i].addr = (uint64_t)(uintptr_t)rx_bufs[i];
        rx_ring[i].opts2 = 0;
        rx_ring[i].opts1 = DESC_OWN | (i == RX_DESC - 1 ? DESC_EOR : 0) |
                           BUF_SIZE;
    }
    memset(tx_ring, 0, sizeof(tx_ring));
    rx_current = tx_next = 0;

    /* Linux's rtl_hw_start, for what this driver does with the card */
    outb(io + REG_9346CR, 0xC0);
    if (g) {
        /* ASPM and clock requests off in the chip, before the PCIe PHY
           is touched; Linux never turns them back on for the 8168GU
           ("can even harm bus communication of other PCI devices") */
        outb(io + REG_CONFIG5, inb(io + REG_CONFIG5) & ~CONFIG5_ASPM);
        outb(io + REG_CONFIG2, inb(io + REG_CONFIG2) & ~CONFIG2_CLKREQ);
    }
    outw(io + REG_CPCR, cp_cmd);
    /* From the 8168E-VL on this is the early transmit threshold rather
       than a size limit: Linux's EarlySize, 0x27 (4992 bytes) */
    outb(io + REG_MTPS, g ? 0x27 : 0x3F);
    if (xid == 0x4c0 || xid == 0x509)
        start_8168g();
    outw(io + REG_INTRMIT, 0);
    /* What brings the link out of L1: received data, LTR messages, a
       poll of the transmit ring among them (Linux's rtl_enable_exit_l1) */
    if (g)
        mac_ocp_modify(0xC0AC, 0, 0x1F80);
    outw(io + REG_RMS, BUF_SIZE);
    uint64_t rx = (uint64_t)(uintptr_t)rx_ring, tx = (uint64_t)(uintptr_t)tx_ring;
    outl(io + REG_TNPDS, (uint32_t)tx);
    outl(io + REG_TNPDS + 4, (uint32_t)(tx >> 32));
    outl(io + REG_RDSAR, (uint32_t)rx);
    outl(io + REG_RDSAR + 4, (uint32_t)(rx >> 32));
    outb(io + REG_9346CR, 0x00);

    /* As Linux does it: the ring on first, then what it is to take */
    outb(io + REG_CMD, CMD_RX_ENABLE | CMD_TX_ENABLE);
    outl(io + REG_TCR, TCR_IFG_DMA | (g ? TCR_AUTO_FIFO : 0));
    outl(io + REG_RCR, (g ? RCR_G : RCR_OLD) | RCR_AB | RCR_APM | RCR_AM);
    /* No multicast group of anyone's: all of the filter zero */
    outl(io + REG_MAR0, 0);
    outl(io + REG_MAR0 + 4, 0);

    present = 1;
    uint8_t st = inb(io + REG_PHYSTATUS);
    printk("[ OK ] RTL8168 (chip %x): %x:%x:%x:%x:%x:%x, link %s\n",
           xid, mac[0], mac[1], mac[2], mac[3], mac[4], mac[5],
           !(st & PHYSTATUS_LINK) ? "down (yet)" :
           st & PHYSTATUS_1000 ? "1000 Mb/s" :
           st & PHYSTATUS_100 ? "100 Mb/s" : "10 Mb/s");
    if (g)
        printk("[rtl8168] as found: %s, C+ command %x, ASPM L1 %s; "
               "the FIFO list %s\n",
               mcu & MCU_NOW_IS_OOB ? "out of band (taken back)" : "in band",
               cp_found, aspm & 2 ? "on (turned off)" : "off",
               fifo_ready ? "laid out" : "NOT READY");
    task_create("rtl8168", rx_thread, 0);
    device_up(&dev);
    return 1;
}
