/* The RTL8168 driver against a model of the chip, on the host
 *
 * No emulator has this card, so the card is written here instead -
 * from Realtek's description of it and what Linux's r8169 relies on,
 * not from our driver - and the driver (kernel/rtl8168.c, compiled
 * as it is) is run against it:
 *
 *   registers behind I/O ports; a reset that takes a few reads to end;
 *   the descriptor addresses and size limits taken only while the
 *   configuration registers are unlocked (9346CR);
 *   two rings of descriptors in the host's memory, with OWN and EOR;
 *   TPPoll: the card takes the frames the driver handed it, in order;
 *   frames from the wire go into the receive ring only where the
 *   driver handed a descriptor back, and only as RxConfig allows -
 *   broadcast, our address, never another's;
 *   the PHY behind PHYAR on the older chips and behind OCP from the
 *   8168G on (each ignores the other road), possibly powered down;
 *   from the 8168G on, receiving gated until MISC says otherwise;
 *   the 8168G and later found as firmware leaves them for wake-on-LAN:
 *   "out of band" (NOW_IS_OOB in MCU), the chip's own controller
 *   holding the MAC. Such a chip sends nothing - its transmit
 *   descriptors stay its own - until the driver has taken the MAC back
 *   and then had the shared FIFO's list laid out again (OCP 0xE8DE:
 *   bit 14 cleared, ready waited for, bit 15 set), the order Linux's
 *   rtl_hw_init_8168g keeps. That is the assumption the laptop's
 *   8168GU suggested: frames came in, nothing sent was ever answered;
 *   the extended (ERI), MAC OCP and PCIe PHY (EPHY) registers, and the
 *   values Linux's r8169 writes there, copied here from r8169_main.c;
 *   the tally counters the chip writes into memory when asked (DTCCR);
 *   a PCI Express capability whose Link Control has ASPM L1 on.
 *
 * Usage: rtl8168_model <chip version, hex> <initial BMCR, hex>
 * Prints "ok: ..." or "FAIL: ..." per check.
 */

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "include/pci.h"
#include "include/rtl8168.h"
#include "include/net.h"
#include "devices_rec.h"

#define IO_BASE 0xC000

/* --- the card ---------------------------------------------------------- */

static uint8_t regs[256];
static uint32_t xid;
static int g_family;
static int unlocked;
static int reset_reads;            /* reads left before the reset ends */
static uint16_t bmcr;
static int phy_writes;
static uint32_t phy_reply;         /* what PHYAR/OCP read back */
static unsigned rx_at, tx_at;      /* where the card is in each ring */
static int missed, filtered;

/* The 8168G and later: MCU, the MAC's OCP registers, ERI, EPHY */
#define MCU_OOB      0x80
#define MCU_RXTX     0x30
#define MCU_LL_READY 0x02
static uint16_t mac_ocp[0x8000];   /* by address / 2 */
static uint32_t ocp_reply;
static int ll_wait;                /* MCU reads before the list is ready */
static int ll_step, ll_waited, ll_ok;
static uint8_t eri[0x400];
static int pf_cleared, pf_reset;   /* the packet filter, off and on again */
static uint16_t ephy[32];
static int stray_ephy;

/* What the card counts, for the tally dump */
static uint32_t c_tx, c_rx, c_rx_err, c_missed, c_unicast, c_bcast;

/* PCI configuration space: a capability list ending in PCI Express */
static uint32_t cfg[64];
static int stray_cfg;

static const uint8_t card_mac[6] = { 0x00, 0xE0, 0x4C, 0x68, 0x01, 0x02 };

struct desc {
    uint32_t opts1, opts2;
    uint64_t addr;
};

static uint32_t reg32(int r)
{
    return regs[r] | regs[r + 1] << 8 | regs[r + 2] << 16 |
           (uint32_t)regs[r + 3] << 24;
}

static struct desc *ring(int r)
{
    uint64_t a = reg32(r) | (uint64_t)reg32(r + 4) << 32;
    return (struct desc *)(uintptr_t)a;
}

static int phy_up(void)
{
    return !(bmcr & 0x0800);
}

/* What went out on the wire */
static uint8_t wire[512][2048];
static uint16_t wire_len[512];
static int wire_n;

static void transmit(void)
{
    if (!(regs[0x37] & 0x04))
        return;                        /* the transmitter is off */
    if (g_family && ((regs[0xD3] & MCU_OOB) || !ll_ok))
        return;                        /* out of band, or no FIFO list */
    struct desc *t = ring(0x20);
    for (;;) {
        struct desc *d = &t[tx_at];
        if (!(d->opts1 & (1u << 31)))
            break;
        uint32_t len = d->opts1 & 0x3FFF;
        int whole = (d->opts1 & (3u << 28)) == (3u << 28);
        if (whole && phy_up() && wire_n < 512) {
            memcpy(wire[wire_n], (void *)(uintptr_t)d->addr, len);
            wire_len[wire_n++] = (uint16_t)len;
            c_tx++;
            regs[0x3E] |= 0x04;        /* TOK */
        }
        int eor = (d->opts1 >> 30) & 1;
        d->opts1 &= ~(1u << 31);
        tx_at = eor ? 0 : tx_at + 1;
        if (tx_at > 4096)
            abort();                   /* a ring without EOR: runs away */
    }
}

/* A frame arrives from the wire: what the card does with it */
static void arrive(const uint8_t *f, uint16_t len, int bad_crc)
{
    if (!(regs[0x37] & 0x08) || !phy_up())
        return;
    if (g_family && (reg32(0xF0) & (1u << 19))) {
        filtered++;                    /* gated */
        return;
    }
    uint32_t rcr = reg32(0x44);
    int bcast = !memcmp(f, "\xff\xff\xff\xff\xff\xff", 6);
    int mine = !memcmp(f, regs, 6);
    if (!(rcr & 1) && !(bcast && (rcr & 8)) && !(mine && (rcr & 2))) {
        filtered++;
        return;
    }
    struct desc *r = ring(0xE4);
    struct desc *d = &r[rx_at];
    if (!(d->opts1 & (1u << 31))) {
        missed++;                      /* the driver has not given it back */
        c_missed++;
        return;
    }
    uint32_t size = d->opts1 & 0x3FFF;
    int eor = (d->opts1 >> 30) & 1;
    uint32_t rms = regs[0xDA] | regs[0xDB] << 8;
    if ((uint32_t)len + 4 > size || (uint32_t)len + 4 > rms) {
        missed++;
        c_missed++;
        return;
    }
    if (bad_crc) {
        c_rx_err++;
        regs[0x3E] |= 0x02;            /* RER */
    } else {
        c_rx++;
        if (bcast)
            c_bcast++;
        else
            c_unicast++;
        regs[0x3E] |= 0x01;            /* ROK */
    }
    memcpy((void *)(uintptr_t)d->addr, f, len);
    memset((uint8_t *)(uintptr_t)d->addr + len, 0xCC, 4);     /* the CRC */
    d->opts1 = (eor ? 1u << 30 : 0) | (3u << 28) | (len + 4u) |
               (bad_crc ? (1u << 21) | (1u << 19) : 0);
    rx_at = eor ? 0 : rx_at + 1;
}

uint32_t model_in(uint16_t port, int size)
{
    int r = port - IO_BASE;
    if (r < 0 || r + size > 256)
        abort();
    if (r == 0x37 && reset_reads > 0 && --reset_reads == 0)
        regs[0x37] &= ~0x10;
    if (r == 0x6C)
        regs[0x6C] = phy_up() ? 0x13 : 0x00;   /* link, 1000, full */
    if (r == 0x60 || r == 0xB8)
        return phy_reply;
    if (r == 0xB0)
        return ocp_reply;
    if (r == 0xD3 && g_family && ll_wait > 0 && --ll_wait == 0) {
        regs[0xD3] |= MCU_LL_READY;
        if (ll_step == 1)
            ll_waited = 1;
    }
    uint32_t v = 0;
    for (int i = 0; i < size; i++)
        v |= (uint32_t)regs[r + i] << (8 * i);
    return v;
}

static void phy_access(uint32_t v, int ocp)
{
    /* The road this chip does not have: nothing happens */
    if (ocp != g_family) {
        phy_reply = 0;
        return;
    }
    int reg = ocp ? (int)((((v >> 16) & 0x7FFF) << 1) - 0xA400) / 2
                  : (int)((v >> 16) & 0x1F);
    if (v & (1u << 31)) {
        if (reg == 0) {
            bmcr = (uint16_t)v & ~0x0200;      /* (restart: self-clearing) */
            phy_writes++;
        }
        phy_reply = 0;                         /* done */
    } else {
        phy_reply = (1u << 31) | (reg == 0 ? bmcr : 0x7949);
    }
}

static void mac_ocp_write(uint32_t reg, uint16_t v)
{
    mac_ocp[reg / 2] = v;
    if (reg != 0xE8DE)
        return;
    /* The list is laid out again: not ready for a few looks */
    regs[0xD3] &= ~MCU_LL_READY;
    ll_wait = 3;
    if (v & 0x8000) {
        /* the second step: only after the first, and its wait */
        if (ll_step == 1 && ll_waited)
            ll_ok = 1;
    } else if (!(v & 0x4000) && !(regs[0xD3] & MCU_OOB)) {
        ll_step = 1;                   /* the first, in band */
        ll_waited = 0;
    }
}

static void eri_access(uint32_t v)
{
    uint32_t addr = v & 0xFFC;
    if (addr + 4 > sizeof(eri))
        abort();
    if (v & (1u << 31)) {
        uint32_t data = reg32(0x70), bytes = (v >> 12) & 0xF;
        int pf_before = addr == 0xDC ? (eri[0xDC] & 1) : -1;
        for (int b = 0; b < 4; b++)
            if (bytes & (1u << b))
                eri[addr + b] = (uint8_t)(data >> (8 * b));
        if (pf_before == 1 && !(eri[0xDC] & 1))
            pf_cleared = 1;
        if (pf_before == 0 && (eri[0xDC] & 1) && pf_cleared)
            pf_reset = 1;
        v &= ~(1u << 31);              /* done */
    } else {
        uint32_t d = eri[addr] | eri[addr + 1] << 8 | eri[addr + 2] << 16 |
                     (uint32_t)eri[addr + 3] << 24;
        for (int i = 0; i < 4; i++)
            regs[0x70 + i] = (uint8_t)(d >> (8 * i));
        v |= 1u << 31;                 /* the data is there */
    }
    for (int i = 0; i < 4; i++)
        regs[0x74 + i] = (uint8_t)(v >> (8 * i));
}

static void ephy_access(uint32_t v)
{
    int reg = (v >> 16) & 0x1F;
    if (v & (1u << 31)) {
        ephy[reg] = (uint16_t)v;
        v &= ~(1u << 31);
    } else {
        v = (1u << 31) | (uint32_t)reg << 16 | ephy[reg];
    }
    for (int i = 0; i < 4; i++)
        regs[0x80 + i] = (uint8_t)(v >> (8 * i));
}

static void put32le(uint8_t *p, uint32_t v)
{
    for (int i = 0; i < 4; i++)
        p[i] = (uint8_t)(v >> (8 * i));
}

/* The tally counters, into memory where DTCCR says (Linux's struct
   rtl8169_counters); the 64-bit ones with their high half zero */
static void tally_dump(void)
{
    uint64_t a = (reg32(0x10) & ~0x3Fu) | (uint64_t)reg32(0x14) << 32;
    uint8_t *t = (uint8_t *)(uintptr_t)a;
    memset(t, 0, 64);
    put32le(t + 0, c_tx);
    put32le(t + 8, c_rx);
    put32le(t + 24, c_rx_err);
    t[28] = (uint8_t)c_missed;
    t[29] = (uint8_t)(c_missed >> 8);
    put32le(t + 40, c_unicast);
    put32le(t + 48, c_bcast);
    regs[0x10] &= ~0x08;               /* done */
}

void model_out(uint16_t port, uint32_t value, int size)
{
    int r = port - IO_BASE;
    if (r < 0 || r + size > 256)
        abort();
    if (r == 0x60 || r == 0xB8) {
        phy_access(value, r == 0xB8);
        return;
    }
    if (r == 0xB0 && size == 4) {
        uint32_t reg = (value >> 15) & 0xFFFE;
        if (value & (1u << 31))
            mac_ocp_write(reg, (uint16_t)value);
        else
            ocp_reply = mac_ocp[reg / 2];
        return;
    }
    if (r == 0x74 && size == 4) {
        eri_access(value);
        return;
    }
    if (r == 0x80 && size == 4) {
        if (!g_family) {
            stray_ephy++;
            return;
        }
        ephy_access(value);
        return;
    }
    if ((r >= 0x20 && r < 0x28) || (r >= 0xE4 && r < 0xEC) || r == 0xDA ||
        r == 0xEC || (r >= 0x51 && r <= 0x56)) {
        if (!unlocked)
            return;                    /* locked: the write goes nowhere */
    }
    if (r == 0x3E) {                   /* ISR: a one clears the bit */
        regs[0x3E] &= ~(uint8_t)value;
        regs[0x3F] &= ~(uint8_t)(value >> 8);
        return;
    }
    if (r >= 0x40 && r < 0x44 && size == 4)
        value = (value & ~(0x7cfu << 20)) | xid << 20;   /* version: read-only */
    for (int i = 0; i < size; i++)
        regs[r + i] = (uint8_t)(value >> (8 * i));
    if (r == 0x50)
        unlocked = (value & 0xC0) == 0xC0;
    if (r == 0x37 && (value & 0x10)) {
        reset_reads = 3;
        rx_at = tx_at = 0;
        regs[0x37] = 0x10;
    }
    if (r == 0x38 && (value & 0x40))
        transmit();
    if (r == 0x10 && size == 4 && (value & 0x08))
        tally_dump();
}

uint32_t pci_config_read(int bus, int slot, int func, int off)
{
    (void)bus;
    (void)slot;
    (void)func;
    return cfg[(off & 0xFC) / 4];
}

void pci_config_write(int bus, int slot, int func, int off, uint32_t value)
{
    (void)bus;
    (void)slot;
    (void)func;
    if ((off & 0xFC) != 0x80) {
        stray_cfg++;
        return;
    }
    /* Link Control as written; Link Status: a one clears its top two
       bits, the rest read-only */
    uint32_t st = (cfg[0x20] >> 16) & ~(value >> 16 & 0xC000);
    cfg[0x20] = st << 16 | (value & 0xFFFF);
}

/* --- what the driver sees around it ------------------------------------ */

int pci_find_device(uint16_t vendor, uint16_t device, struct pci_dev *out)
{
    if (vendor != 0x10EC || device != 0x8168)
        return 0;
    memset(out, 0, sizeof(*out));
    out->vendor = vendor;
    out->device = device;
    out->bar[0] = out->bar0 = IO_BASE | 1;
    return 1;
}

static int bus_master;
void pci_enable_bus_master(const struct pci_dev *dev)
{
    (void)dev;
    bus_master = 1;
}

static int threads;
struct task *task_create(const char *name, void (*entry)(void *), void *arg)
{
    (void)name;
    (void)entry;
    (void)arg;
    threads++;
    return 0;
}

void task_sleep(uint32_t ms)
{
    (void)ms;
}

static uint8_t got[512][2048];
static uint16_t got_len[512];
static int got_n;

void net_rx(const void *frame, uint16_t len)
{
    if (got_n < 512) {
        memcpy(got[got_n], frame, len);
        got_len[got_n++] = len;
    }
}

/* Under its own card's number, or the network layer would not listen:
   a frame under another one is not kept, and the checks on what came
   up then fail */
void net_rx_from(int card, const void *frame, uint16_t len)
{
    if (card == NET_CARD_RTL8168)
        net_rx(frame, len);
}

/* --- the checks -------------------------------------------------------- */

/* The report is the driver's newest call: a driver without it still
   builds against the model, and that check fails */
void rtl8168_report(void);
#pragma weak rtl8168_report

static int failures;

/* What the driver prints, taken from stdout while it runs (and printed
   after, so that it is still seen) */
static char said[16384];
static int said_pipe[2], said_saved;

static void listen(void)
{
    fflush(stdout);
    if (pipe(said_pipe) != 0)
        abort();
    said_saved = dup(1);
    dup2(said_pipe[1], 1);
}

static const char *heard(void)
{
    fflush(stdout);
    dup2(said_saved, 1);
    close(said_saved);
    close(said_pipe[1]);
    size_t n = 0;
    ssize_t k;
    while (n < sizeof(said) - 1 &&
           (k = read(said_pipe[0], said + n, sizeof(said) - 1 - n)) > 0)
        n += (size_t)k;
    said[n] = 0;
    close(said_pipe[0]);
    fputs(said, stdout);
    return said;
}

/* Linux's PCIe PHY tables (r8169_main.c, e_info_8168g_1 and _2):
   register, bits cleared, bits set, in order */
struct fix { int reg; uint16_t clear, set; };
static const struct fix linux_8168g_1[] = {
    { 0x00, 0x0008, 0x0000 }, { 0x0c, 0x3ff0, 0x0820 },
    { 0x1e, 0x0000, 0x0001 }, { 0x19, 0x8000, 0x0000 }, { -1, 0, 0 } };
static const struct fix linux_8168g_2[] = {
    { 0x00, 0x0008, 0x0000 }, { 0x0c, 0x3ff0, 0x0820 },
    { 0x19, 0xffff, 0x7c00 }, { 0x1e, 0xffff, 0x20eb },
    { 0x0d, 0xffff, 0x1666 }, { 0x00, 0xffff, 0x10a3 },
    { 0x06, 0xffff, 0xf050 }, { 0x04, 0x0000, 0x0010 },
    { 0x1d, 0x4000, 0x0000 }, { -1, 0, 0 } };

static uint16_t ephy_start(int reg)
{
    return (uint16_t)(0x9A5C + reg * 0x0101);
}

static uint32_t eri32(int a)
{
    return eri[a] | eri[a + 1] << 8 | eri[a + 2] << 16 |
           (uint32_t)eri[a + 3] << 24;
}

static void check(const char *what, int ok)
{
    printf("%s: %s\n", ok ? "ok" : "FAIL", what);
    if (!ok)
        failures++;
}

static void frame(uint8_t *f, const uint8_t *to, int n, uint16_t len)
{
    memcpy(f, to, 6);
    memcpy(f + 6, "\x52\x54\x00\x12\x34\x56", 6);
    f[12] = 0x08;
    f[13] = 0x00;
    for (int i = 14; i < len; i++)
        f[i] = (uint8_t)(n * 7 + i);
}

int main(int argc, char **argv)
{
    if (argc < 3) {
        fprintf(stderr, "usage: %s <chip version> <BMCR>\n", argv[0]);
        return 2;
    }
    xid = (uint32_t)strtoul(argv[1], 0, 16);
    bmcr = (uint16_t)strtoul(argv[2], 0, 16);
    int was_down = !phy_up();
    /* The 8168G family and later, as Realtek numbers them */
    g_family = xid == 0x4c0 || xid == 0x4c1 || xid == 0x509 || xid == 0x5c8 ||
               xid == 0x500 || xid == 0x501 || xid == 0x502 ||
               (xid & 0x7c8) == 0x540 || xid == 0x6c0;
    memcpy(regs, card_mac, 6);
    regs[0x43] = (uint8_t)(xid >> 4);
    regs[0x42] = (uint8_t)((xid & 0xF) << 4);
    if (g_family)
        regs[0xF2] = 0x08;             /* RXDV_GATED_EN, as it comes up */
    /* As firmware leaves the card: C+ with debug output, ASF management
       and checksums on; ASPM and clock requests on, ready for L2/L3;
       interrupt coalescing set; ASPM L0s and L1 on the PCIe link */
    regs[0xE0] = 0x21;
    regs[0xE1] = 0x61;
    regs[0x53] = 0x85;
    regs[0x54] = 0x22;
    regs[0x56] = 0x41;
    regs[0xE2] = 0x51;
    regs[0xE3] = 0x51;
    cfg[0x04 / 4] = 0x0010u << 16;     /* a capability list */
    cfg[0x34 / 4] = 0x40;
    cfg[0x40 / 4] = 0x5001;            /* power management, then 0x50 */
    cfg[0x50 / 4] = 0x7005;            /* MSI, then 0x70 */
    cfg[0x70 / 4] = 0x00020010;        /* PCI Express, the last */
    cfg[0x80 / 4] = 0xC011u << 16 | 0x0043;
    int g_start = xid == 0x4c0 || xid == 0x509;
    if (g_family) {
        /* Out of band, its own list laid out for its own controller */
        regs[0xD3] = MCU_OOB | MCU_RXTX | MCU_LL_READY;
        mac_ocp[0xE8DE / 2] = 0x4000;
        mac_ocp[0xC0AC / 2] = 0x0001;
        eri[0xDC] = 0x01;
        eri[0x2FC] = 0x06;
        eri[0x1B1] = 0x10;             /* bit 12 of 0x1B0 */
        eri[0xC0] = eri[0xC1] = 0xFF;
        eri[0xB8] = eri[0xB9] = 0xFF;
        put32le(eri + 0xC8, 0x12345678);
        for (int i = 0; i < 32; i++)
            ephy[i] = ephy_start(i);
    }

    listen();
    int started = rtl8168_init();
    const char *boot_log = heard();
    check("the card is found and started", started == 1);
    check("and the Device Manager is told: rtl8168 has it, and it is up",
          dev_rec.claims == 1 && !strcmp(dev_rec.driver, "rtl8168") &&
          dev_rec.up);
    check("bus mastering on, the receive thread made",
          bus_master && threads == 1);
    check("its address is the one in IDR0-5",
          !memcmp(rtl8168_mac(), card_mac, 6));
    check(was_down ? "the PHY, left powered down, is powered up"
                   : "the PHY, up already, is left alone",
          was_down ? phy_up() && phy_writes == 1 : phy_writes == 0);
    check("the transmitter and the receiver are on",
          (regs[0x37] & 0x0C) == 0x0C);
    uint32_t rcr = reg32(0x44);
    check("RxConfig: broadcast and our address, not everybody's",
          (rcr & 0x0A) == 0x0A && !(rcr & 0x01));
    if (g_family)
        check("receiving is no longer gated (8168G and later)",
              !(reg32(0xF0) & (1u << 19)));
    check("there is a link", rtl8168_link() == 1);

    /* What Linux's r8169 does to such a card, done here too */
    check("the C+ command as found, without its debug output and ASF "
          "bits (0x6121 to 0x2021)",
          (regs[0xE0] | regs[0xE1] << 8) == 0x2021);
    check("ASPM L1 off on the PCIe link; L0s, the rest of Link Control "
          "and Link Status as they were, nothing else written",
          (cfg[0x20] & 0xFFFF) == 0x0041 && cfg[0x20] >> 16 == 0xC011 &&
          stray_cfg == 0);
    check("interrupt coalescing off", regs[0xE2] == 0 && regs[0xE3] == 0);
    check(g_family ? "the early transmit threshold: Linux's EarlySize, 0x27"
                   : "the largest frame to send: 0x3F (8064 bytes)",
          regs[0xEC] == (g_family ? 0x27 : 0x3F));
    check("the configuration registers locked again",
          !unlocked);
    if (g_family) {
        check("the MAC taken back from the chip's own controller "
              "(out of band no more)", !(regs[0xD3] & MCU_OOB));
        check("and then the shared FIFO's list laid out again, each step "
              "waited for (OCP 0xE8DE)", ll_ok);
        check("ASPM and clock requests off in the chip (Config5, Config2)",
              regs[0x56] == 0x40 && regs[0x53] == 0x05);
        check("L1 left on data, LTR and transmit polls (OCP 0xC0AC)",
              mac_ocp[0xC0AC / 2] == 0x1F81);
        check("the log says how the card was found: out of band, C+ 6121, "
              "ASPM L1 on; and that the list is laid out",
              strstr(boot_log, "[rtl8168] as found: out of band (taken back), "
                          "C+ command 6121, ASPM L1 on (turned off); the "
                          "FIFO list laid out") != 0);
    } else {
        check("ASPM settings in the chip left alone before the 8168G",
              regs[0x56] == 0x41 && regs[0x53] == 0x85 &&
              regs[0x54] == 0x22);
        check("and nothing written to a PCIe PHY it does not have, nor "
              "anything of the 8168G's said",
              stray_ephy == 0 && !strstr(boot_log, "as found"));
    }
    if (g_start) {
        check("the 8168G's FIFO sizes and pause thresholds (ERI 0xC8, "
              "0xE8, 0xCC, 0xD0)",
              eri32(0xC8) == 0x00080002 && eri32(0xE8) == 0x00100006 &&
              eri[0xCC] == 0x38 && eri[0xD0] == 0x48);
        check("its packet filter reset: off, then on again",
              pf_reset && (eri[0xDC] & 1));
        check("and the rest of Linux's rtl_hw_start_8168g (ERI 0x2F8, 0xC0, "
              "0xB8, 0x2FC, 0x1B0; Config3 not ready for L2/L3)",
              (eri32(0x2F8) & 0xFFFF) == 0x1D8F &&
              (eri32(0xC0) & 0xFFFF) == 0 && (eri32(0xB8) & 0xFFFF) == 0 &&
              eri32(0x2FC) == 0x01 && !(eri32(0x1B0) & (1u << 12)) &&
              regs[0x54] == 0x20);
        uint16_t want[32];
        for (int i = 0; i < 32; i++)
            want[i] = ephy_start(i);
        const struct fix *t = xid == 0x509 ? linux_8168g_2 : linux_8168g_1;
        for (; t->reg >= 0; t++)
            want[t->reg] = (uint16_t)((want[t->reg] & ~t->clear) | t->set);
        check(xid == 0x509 ? "the PCIe PHY as Linux's table for the 8168GU"
                           : "the PCIe PHY as Linux's table for the 8168G",
              !memcmp(want, ephy, sizeof(want)));
    }

    /* Sending: more frames than the ring has descriptors, any length */
    uint8_t f[2048];
    int sent_ok = 1;
    for (int n = 0; n < 100; n++) {
        uint16_t len = (uint16_t)(n == 0 ? 20 : 60 + (n * 37) % 1440);
        frame(f, (const uint8_t *)"\xff\xff\xff\xff\xff\xff", n, len);
        if (rtl8168_send(f, len) != 0)
            sent_ok = 0;
    }
    int same = wire_n == 100;
    for (int n = 0; same && n < 100; n++) {
        uint16_t len = (uint16_t)(n == 0 ? 20 : 60 + (n * 37) % 1440);
        frame(f, (const uint8_t *)"\xff\xff\xff\xff\xff\xff", n, len);
        uint16_t want = len < 60 ? 60 : len;
        same = wire_len[n] == want && !memcmp(wire[n], f, len);
        for (int i = len; same && i < want; i++)
            same = wire[n][i] == 0;
    }
    check("100 frames sent through a ring of 32 reach the wire, whole, "
          "in order; a short one padded with zeros to 60 bytes",
          sent_ok && same && rtl8168_tx_packets() == 100);

    /* Receiving: frames to us, to everybody, and to somebody else */
    int ok = 1, expect = 0;
    for (int n = 0; n < 150; n++) {
        uint16_t len = (uint16_t)(60 + (n * 53) % 1454);
        const uint8_t *to = n % 3 == 0 ? (const uint8_t *)"\xff\xff\xff\xff\xff\xff"
                          : n % 3 == 1 ? card_mac
                                       : (const uint8_t *)"\x00\x11\x22\x33\x44\x55";
        frame(f, to, n, len);
        arrive(f, len, 0);
        if (n % 3 != 2)
            expect++;
        if (n % 10 == 9)
            rtl8168_poll();
    }
    rtl8168_poll();
    for (int n = 0, k = 0; ok && n < 150; n++) {
        if (n % 3 == 2)
            continue;
        uint16_t len = (uint16_t)(60 + (n * 53) % 1454);
        frame(f, n % 3 ? card_mac : (const uint8_t *)"\xff\xff\xff\xff\xff\xff",
              n, len);
        ok = k < got_n && got_len[k] == len && !memcmp(got[k], f, len);
        k++;
    }
    check("100 frames for us, through a ring of 64, reach the network "
          "code whole and in order, without their CRC; none for another "
          "address", ok && got_n == expect && missed == 0 && filtered == 50);

    /* A damaged frame is not passed on, and its descriptor goes back */
    got_n = 0;
    frame(f, card_mac, 1, 100);
    arrive(f, 100, 1);
    frame(f, card_mac, 2, 100);
    arrive(f, 100, 0);
    rtl8168_poll();
    check("a frame with a bad CRC is dropped; the one after it arrives",
          got_n == 1 && got[0][14] == (uint8_t)(2 * 7 + 14));

    /* A burst larger than the ring before the driver looks: what did
       not fit is lost, and the ring works on afterwards */
    got_n = 0;
    missed = 0;
    for (int n = 0; n < 70; n++) {
        frame(f, card_mac, n, 200);
        arrive(f, 200, 0);
    }
    rtl8168_poll();
    int first = got_n, lost = missed;
    for (int n = 0; n < 10; n++) {
        frame(f, card_mac, 100 + n, 300);
        arrive(f, 300, 0);
    }
    rtl8168_poll();
    check("a burst of 70 into a ring of 64: 64 taken, 6 lost, and the "
          "ring takes more afterwards",
          first == 64 && lost == 6 && got_n == 74 && missed == 6);

    /* What the card counted, as the driver says it when DHCP gets no
       answer */
    if (!rtl8168_report) {
        check("the driver says what the card counted (rtl8168_report)", 0);
    } else {
        listen();
        rtl8168_report();
        const char *r = heard();
        char want1[128], want2[400];
        snprintf(want1, sizeof(want1),
                 "[rtl8168] %d of %d frames handed back by the card; "
                 "status 7 (sent)", wire_n, wire_n);
        snprintf(want2, sizeof(want2),
                 "[rtl8168] the card counts %u sent (0 errors, 0 aborted, "
                 "0 underrun, 0+0 collisions), %u received (%u errors, "
                 "%u missed; %u to us, %u broadcast, 0 multicast)",
                 c_tx, c_rx, c_rx_err, c_missed, c_unicast, c_bcast);
        check("the report: every frame handed back, and the status bits "
              "the card raised (sent, received, a receive error)",
              strstr(r, want1) != 0);
        check("the report: the card's own counts, from the tally it wrote "
              "into memory", strstr(r, want2) != 0 && c_rx > c_unicast);
    }

    printf("%d check(s) failed\n", failures);
    return failures ? 1 : 0;
}
