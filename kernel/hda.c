/* Intel HD Audio
 *
 * The sound controller every machine made after about 2005 has. It is
 * not a device one writes samples to, and that is the whole of what
 * makes it work to write: there are TWO things in the machine.
 *
 * The CONTROLLER sits on PCI and moves bytes out of memory by itself.
 * One hands it a list of buffers - a BDL - and tells it to go round
 * them; from then on it reads and the driver's only job is to keep
 * ahead of it.
 *
 * The CODEC sits behind the controller on a serial link, and it is a
 * graph. Not a register set: a set of numbered widgets - converters
 * that turn samples into a signal, pins that end at a socket or a
 * speaker, mixers between them - and the driver has to WALK it to find
 * out which converter reaches which pin. Two machines with the same
 * controller can have completely different graphs.
 *
 * Talking to the codec goes through two rings in memory: commands out
 * (CORB) and answers back (RIRB). Every question is a packet with the
 * codec's address, the node number, the verb and its payload, and the
 * answer comes back in its own time.
 *
 * We poll rather than take an interrupt, for the same reason as the
 * USB drivers here: a thread is polling anyway, and one road fewer is
 * one place fewer where something can go wrong.
 *
 * Everything the controller reads has to lie in physically contiguous
 * memory at an address it can use directly - the identity mapping,
 * where the virtual address equals the physical one.
 */

#include <stdint.h>
#include "include/hda.h"
#include "include/pci.h"
#include "include/devices.h"
#include "include/pmm.h"
#include "include/printk.h"
#include "include/string.h"
#include "include/pit.h"
#include "include/config.h"
#include "include/task.h"

#include "../kernel64/paging64.h"
#define MAP_PHYS(a, n)   paging64_map_phys((a), (n))

/* --- the controller's registers ------------------------------------- */

#define REG_GCAP        0x00        /* 16: how many streams of each kind */
#define REG_GCTL        0x08        /* 32: bit 0 = out of reset */
#define REG_STATESTS    0x0E        /* 16: a bit per codec that answered */
#define REG_CORBLBASE   0x40
#define REG_CORBUBASE   0x44
#define REG_CORBWP      0x48        /* 16 */
#define REG_CORBRP      0x4A        /* 16 */
#define REG_CORBCTL     0x4C        /* 8 */
#define REG_CORBSIZE    0x4E        /* 8 */
#define REG_RIRBLBASE   0x50
#define REG_RIRBUBASE   0x54
#define REG_RIRBWP      0x58        /* 16 */
#define REG_RINTCNT     0x5A        /* 16 */
#define REG_RIRBCTL     0x5C        /* 8 */
#define REG_RIRBSTS     0x5D        /* 8 */
#define REG_RIRBSIZE    0x5E        /* 8 */

/* One output stream's registers, from its own base */
#define SD_CTL          0x00        /* 24 bits, so written as bytes */
#define SD_STS          0x03        /* 8 */
#define SD_LPIB         0x04        /* 32: where the controller is reading */
#define SD_CBL          0x08        /* 32: how much there is altogether */
#define SD_LVI          0x0C        /* 16: the last valid BDL entry */
#define SD_FMT          0x12        /* 16 */
#define SD_BDPL         0x18
#define SD_BDPU         0x1C

#define SDCTL_RUN       0x02
#define SDCTL_RESET     0x01

/* --- the codec's verbs ------------------------------------------------ */

/* Verbs come in two lengths and the length decides where they sit in
   the command word: a four-bit verb leaves sixteen bits of payload, a
   twelve-bit one leaves eight. Writing the short ones already shifted
   - 0x200 for verb two - is the mistake that makes a codec answer
   nothing, so they are written here as the numbers they are. */
#define VERB_GET_PARAM        0xF00
#define VERB_SET_CONV_FMT     0x002
#define VERB_SET_AMP          0x003
#define VERB_SET_CONV_STREAM  0x706
#define VERB_SET_PIN_CTL      0x707
#define VERB_SET_POWER        0x705

#define PARAM_VENDOR      0x00
#define PARAM_SUBNODES    0x04
#define PARAM_FUNC_TYPE   0x05
#define PARAM_WIDGET_CAP  0x09
#define PARAM_PIN_CAP     0x0C
#define PARAM_CONN_LIST   0x0E
#define PARAM_AMP_OUT_CAP 0x12
#define PARAM_AMP_IN_CAP  0x0D
#define VERB_GET_CONFIG       0xF1C
#define VERB_GET_CONN_LIST    0xF02
#define VERB_SET_CONN_SELECT  0x701

#define WIDGET_OUTPUT     0x0
#define WIDGET_INPUT      0x1
#define WIDGET_MIXER      0x2
#define WIDGET_SELECTOR   0x3
#define WIDGET_PIN        0x4

/* 48 kHz, sixteen bits, two channels. The one format a codec has to
   support, so the one worth having. */
#define FORMAT_48K_16_2   0x0011
#define RATE              48000

#define CORB_ENTRIES      256
#define RIRB_ENTRIES      256
#define BDL_ENTRIES       4

static volatile uint8_t *reg;
static uint32_t out_base;             /* the first output stream's registers */
static int codec;                     /* which address answered */
static int dac, pin;                  /* the two nodes the sound goes through */
static int ready;
static int stream_active;
static int stream_owner = -1;
static uint32_t stream_fill;
static volatile uint8_t stream_peaks[HDA_LEVELS];
static char name[48];

/* Where it stopped, when it stopped. A driver for a device that is
   there but silent is worth nothing without this: "no sound" can mean
   six different things and each has a different answer. */
static const char *why = "never looked for";


static volatile uint32_t *corb;
static volatile uint64_t *rirb;
static uint32_t corb_phys, rirb_phys;
static uint16_t corb_wp, rirb_rp;

static volatile uint8_t *bdl;
static uint32_t bdl_phys;
static volatile int16_t *buf;         /* the samples the controller reads */
static uint32_t buf_phys;

/* Loudness. Two widgets can have an amplifier - the converter and the
   pin - and which of them has a usable range differs between codecs,
   so both are moved together and the range is whichever has one. */
static int amp_node[2] = { -1, -1 };
static int amp_steps[2];
static int volume = 80;
static int muted;

/* Two pages of samples: at 48 kHz stereo that is about 43 ms, which is
   short enough to fill without hearing the seam and long enough that
   filling it is not a busy loop. */
#define BUF_PAGES 2
#define BUF_BYTES (BUF_PAGES * PAGE_SIZE)
#define BUF_FRAMES (BUF_BYTES / 4)

static uint32_t rd32(uint32_t off)  { return *(volatile uint32_t *)(reg + off); }
static uint16_t rd16(uint32_t off)  { return *(volatile uint16_t *)(reg + off); }
static void wr32(uint32_t off, uint32_t v) { *(volatile uint32_t *)(reg + off) = v; }
static void wr16(uint32_t off, uint16_t v) { *(volatile uint16_t *)(reg + off) = v; }
static void wr8(uint32_t off, uint8_t v)   { *(volatile uint8_t *)(reg + off) = v; }

/* Waiting here SLEEPS rather than spins, and that is not a nicety.
 *
 * A system call in long mode is entered with interrupts off - the
 * processor clears the flag on the way in. A driver that then spins
 * for a fifth of a second leaves the machine deaf for a fifth of a
 * second: no timer, and a PS/2 mouse that loses the middle of a packet
 * and never finds the framing again. Sleeping hands the core back to
 * the scheduler, which is where interrupts come back on.
 *
 * Before the scheduler exists there is nothing to sleep on, so the
 * spin stays as the fallback - and at that point in the boot nothing
 * else wants the machine anyway. */
static void wait_ms(uint32_t ms)
{
    if (ready) {
        task_sleep(ms);
        return;
    }
    uint32_t until = pit_ticks() + (ms + 9) / 10 + 1;
    while (pit_ticks() < until)
        __asm__ volatile("pause" ::: "memory");
}

/* --- asking the codec ------------------------------------------------
 *
 * A command goes into the ring and the write pointer is moved; the
 * answer turns up in the other ring in its own time. Waiting for it by
 * watching the write pointer is enough here - nothing else is asking.
 */
static uint32_t verb(int node, uint32_t v, uint32_t payload)
{
    uint32_t base = ((uint32_t)codec << 28) | ((uint32_t)node << 20);
    uint32_t cmd;

    if (v < 0x10)                      /* four-bit verb: sixteen of payload */
        cmd = base | (v << 16) | (payload & 0xFFFF);
    else                               /* twelve-bit verb: eight of payload */
        cmd = base | (v << 8) | (payload & 0xFF);

    corb_wp = (uint16_t)((corb_wp + 1) % CORB_ENTRIES);
    corb[corb_wp] = cmd;
    wr16(REG_CORBWP, corb_wp);

    for (int spin = 0; spin < 200000; spin++) {
        uint16_t wp = rd16(REG_RIRBWP) & 0xFF;
        if (wp != rirb_rp) {
            uint32_t answer;
            rirb_rp = (uint16_t)((rirb_rp + 1) % RIRB_ENTRIES);
            answer = (uint32_t)rirb[rirb_rp];
            /* And the thing without which exactly ONE question ever
               gets answered: the controller counts responses and
               stops running the command ring when the count reaches
               RINTCNT - which is one - until the status bit it raised
               is cleared. It is cleared by writing it back. */
            wr8(REG_RIRBSTS, 0x05);
            return answer;
        }
        __asm__ volatile("pause" ::: "memory");
    }
    return 0xFFFFFFFFu;                /* no answer - the caller decides */
}

static uint32_t param(int node, uint32_t which)
{
    return verb(node, VERB_GET_PARAM, which);
}

/* --- walking the graph -----------------------------------------------
 *
 * The root says how many function groups there are; a group says how
 * many widgets. We are looking for two of them: a converter that turns
 * samples into a signal, and a pin that ends somewhere a person can
 * hear. Taking the first of each is enough on every machine that has
 * one speaker, and on a machine with several it takes the one the
 * codec lists first - which is the one its maker put first.
 */
static void find_input(uint16_t gcap);

static int find_output(void)
{
    uint32_t sub = param(0, PARAM_SUBNODES);
    int first = (int)((sub >> 16) & 0xFF), count = (int)(sub & 0xFF);

    for (int fg = first; fg < first + count; fg++) {
        if ((param(fg, PARAM_FUNC_TYPE) & 0x7F) != 0x01)
            continue;                  /* not the audio one */

        uint32_t ws = param(fg, PARAM_SUBNODES);
        int wf = (int)((ws >> 16) & 0xFF), wc = (int)(ws & 0xFF);

        /* The function group has to be awake before anything below it
           answers with anything but zeros */
        verb(fg, VERB_SET_POWER, 0);
        wait_ms(10);

        dac = pin = -1;
        for (int w = wf; w < wf + wc; w++) {
            uint32_t cap = param(w, PARAM_WIDGET_CAP);
            int type = (int)((cap >> 20) & 0x0F);
            if (type == WIDGET_OUTPUT && dac < 0)
                dac = w;
            if (type == WIDGET_PIN && pin < 0) {
                /* An output pin, not a microphone socket: the pin's
                   capabilities say which way it goes. */
                if (param(w, PARAM_PIN_CAP) & (1u << 4))
                    pin = w;
            }
        }
        if (dac >= 0 && pin >= 0)
            return 1;
    }
    return 0;
}

/* --- listening: the way from a microphone to memory --------------------
 *
 * Sound in goes the other way through the codec: from a pin (the
 * microphone's socket, or the one built into the lid), sometimes
 * through a mixer or a selector, into an input converter, and from
 * there into an input stream the controller writes into memory. Each
 * widget lists what it takes its signal from; the way is found by
 * walking those lists from every converter back towards the pin, and
 * whatever chooses among its inputs on the way is told which one.
 *
 * The pin is chosen by what the codec's maker wrote into its default
 * configuration: a microphone first, then a line in - and not a socket
 * marked as connected to nothing, which every codec has a few of.
 */
static uint32_t in_base;              /* the first input stream's registers */
static int adc = -1, mic = -1;        /* the converter and the pin */
static int mic_kind;                  /* what the pin is: 0xA mic, 0x8 line */
static int way[3], way_pick[3], way_n;   /* converter -> ... -> pin */
static volatile uint8_t *cbdl;
static uint32_t cbdl_phys;
static volatile uint8_t *cbuf;
static uint32_t cbuf_phys;
static int cap_ready, cap_active, cap_owner = -1;
static uint32_t cap_read;             /* the next byte to hand out */
static char in_name[56];
#define CAP_PAGES 32                  /* 128 KiB: two thirds of a second */
#define CAP_BYTES (CAP_PAGES * PAGE_SIZE)

/* What a widget takes its signal from: up to 'max' node numbers */
static int conn_list(int node, int *out, int max)
{
    uint32_t len = param(node, PARAM_CONN_LIST);
    if (len == 0xFFFFFFFFu)
        return 0;
    int n = (int)(len & 0x7F), lng = (int)(len >> 7) & 1, got = 0;
    for (int i = 0; i < n && got < max; i += lng ? 2 : 4) {
        uint32_t e = verb(node, VERB_GET_CONN_LIST, (uint32_t)i);
        for (int k = 0; k < (lng ? 2 : 4) && i + k < n && got < max; k++) {
            uint32_t v = lng ? (e >> (16 * k)) & 0xFFFF : (e >> (8 * k)) & 0xFF;
            /* (a range of nodes is rare enough to be read as its ends) */
            out[got++] = (int)(v & (lng ? 0x7FFF : 0x7F));
        }
    }
    return got;
}

static int widget_type(int node)
{
    return (int)((param(node, PARAM_WIDGET_CAP) >> 20) & 0x0F);
}

/* The way from converter 'from' back to the pin, at most three widgets
   long: 1 when found, way[] and way_pick[] filled from 'depth' on */
static int find_way(int from, int depth)
{
    int list[16];
    int n = conn_list(from, list, 16);
    way[depth] = from;
    for (int i = 0; i < n; i++) {
        if (list[i] == mic) {
            way_pick[depth] = i;
            way_n = depth + 1;
            return 1;
        }
    }
    if (depth >= 2)
        return 0;
    for (int i = 0; i < n; i++) {
        int t = widget_type(list[i]);
        if ((t == WIDGET_MIXER || t == WIDGET_SELECTOR) &&
            find_way(list[i], depth + 1)) {
            way_pick[depth] = i;
            return 1;
        }
    }
    return 0;
}

static void find_input(uint16_t gcap)
{
    if (!((gcap >> 8) & 0x0F))
        return;                        /* the controller has no input stream */
    uint32_t sub = param(0, PARAM_SUBNODES);
    int first = (int)((sub >> 16) & 0xFF), count = (int)(sub & 0xFF);
    for (int fg = first; fg < first + count && adc < 0; fg++) {
        if ((param(fg, PARAM_FUNC_TYPE) & 0x7F) != 0x01)
            continue;
        uint32_t ws = param(fg, PARAM_SUBNODES);
        int wf = (int)((ws >> 16) & 0xFF), wc = (int)(ws & 0xFF);
        int best = -1, best_rank = 0;
        for (int w = wf; w < wf + wc; w++) {
            if (widget_type(w) != WIDGET_PIN ||
                !(param(w, PARAM_PIN_CAP) & (1u << 5)))
                continue;              /* not a pin that takes sound in */
            uint32_t cfg = verb(w, VERB_GET_CONFIG, 0);
            int device = (int)((cfg >> 20) & 0xF);
            if (((cfg >> 30) & 3) == 1)
                continue;              /* connected to nothing */
            int rank = device == 0xA ? 3 : device == 0x8 ? 2 : 1;
            if (rank > best_rank) {
                best = w;
                best_rank = rank;
                mic_kind = device;
            }
        }
        if (best < 0)
            continue;
        mic = best;
        for (int w = wf; w < wf + wc && adc < 0; w++)
            if (widget_type(w) == WIDGET_INPUT && find_way(w, 0))
                adc = w;
    }
    if (adc < 0) {
        mic = -1;
        return;
    }
    cbdl_phys = pmm_alloc_frame();
    cbuf_phys = pmm_alloc_contiguous(CAP_PAGES);
    if (!cbdl_phys || !cbuf_phys) {
        adc = mic = -1;
        return;
    }
    cbdl = (volatile uint8_t *)(uintptr_t)cbdl_phys;
    cbuf = (volatile uint8_t *)(uintptr_t)cbuf_phys;
    memset((void *)cbdl, 0, PAGE_SIZE);
    for (int i = 0; i < 2; i++) {
        volatile uint32_t *e = (volatile uint32_t *)(cbdl + i * 16);
        e[0] = cbuf_phys + (uint32_t)i * (CAP_BYTES / 2);
        e[1] = 0;
        e[2] = CAP_BYTES / 2;
        e[3] = 0;
    }
    in_base = 0x80;                    /* the first input stream */

    /* The way, told: every widget on it awake, each one that chooses
       pointed at the next, every amplifier on it open at 0 dB - the
       offset its capabilities give, which is where 0 dB is */
    verb(mic, VERB_SET_POWER, 0);
    verb(mic, VERB_SET_PIN_CTL, mic_kind == 0xA ? 0x21 : 0x20);  /* in; mic bias */
    for (int k = 0; k < way_n; k++) {
        int node = way[k];
        verb(node, VERB_SET_POWER, 0);
        if (widget_type(node) != WIDGET_MIXER)
            verb(node, VERB_SET_CONN_SELECT, (uint32_t)way_pick[k]);
        uint32_t cap = param(node, PARAM_AMP_IN_CAP);
        if (cap != 0xFFFFFFFFu && cap) {
            uint32_t gain = cap & 0x7F;
            /* in, both sides, the input it chose, unmuted */
            verb(node, VERB_SET_AMP, (1u << 14) | (3u << 12) |
                 ((uint32_t)way_pick[k] << 8) | gain);
        }
    }
    uint32_t pin_cap = param(mic, PARAM_AMP_IN_CAP);
    if (pin_cap != 0xFFFFFFFFu && pin_cap)
        verb(mic, VERB_SET_AMP, (1u << 14) | (3u << 12) | (pin_cap & 0x7F));
    verb(adc, VERB_SET_CONV_FMT, FORMAT_48K_16_2);
    verb(adc, VERB_SET_CONV_STREAM, 0x20);       /* tag 2, channel 0 */
    cap_ready = 1;

    int n = 0;
    const char *p = mic_kind == 0xA ? "microphone, socket " :
                    mic_kind == 0x8 ? "line in, socket " : "input, socket ";
    while (*p)
        in_name[n++] = *p++;
    in_name[n++] = (char)('0' + (mic / 10) % 10);
    in_name[n++] = (char)('0' + mic % 10);
    p = " -> input ";
    while (*p)
        in_name[n++] = *p++;
    in_name[n++] = (char)('0' + (adc / 10) % 10);
    in_name[n++] = (char)('0' + adc % 10);
    in_name[n] = '\0';
}

/* --- the rings and the buffers --------------------------------------- */

/* The memory is taken once: a controller passed over gives its rings
   to the next one it tries (hda_init), held in reset first so that it
   no longer reads or writes them */
static int rings_setup(void)
{
    if (!corb_phys)
        corb_phys = pmm_alloc_frame();
    if (!rirb_phys)
        rirb_phys = pmm_alloc_frame();
    if (!bdl_phys)
        bdl_phys = pmm_alloc_frame();
    if (!corb_phys || !rirb_phys || !bdl_phys)
        return 0;
    corb = (volatile uint32_t *)(uintptr_t)corb_phys;
    rirb = (volatile uint64_t *)(uintptr_t)rirb_phys;
    bdl = (volatile uint8_t *)(uintptr_t)bdl_phys;
    memset((void *)corb, 0, PAGE_SIZE);
    memset((void *)rirb, 0, PAGE_SIZE);
    memset((void *)bdl, 0, PAGE_SIZE);

    /* The sample buffer: pages next to each other, because the
       controller reads it as one run of bytes and knows nothing about
       our page tables. The allocator hands out frames in order, so
       asking for two in a row either works at once or not at all -
       and saying so is better than quietly playing somebody else's
       memory. */
    if (!buf_phys) {
        uint32_t first = pmm_alloc_frame();
        if (!first)
            return 0;
        uint32_t prev = first;
        for (int i = 1; i < BUF_PAGES; i++) {
            uint32_t f = pmm_alloc_frame();
            if (!f || f != prev + PAGE_SIZE)
                return 0;
            prev = f;
        }
        buf_phys = first;
    }
    buf = (volatile int16_t *)(uintptr_t)buf_phys;
    memset((void *)buf, 0, BUF_BYTES);

    wr8(REG_CORBCTL, 0);
    wr8(REG_RIRBCTL, 0);
    wr32(REG_CORBLBASE, corb_phys);
    wr32(REG_CORBUBASE, 0);
    wr32(REG_RIRBLBASE, rirb_phys);
    wr32(REG_RIRBUBASE, 0);
    wr8(REG_CORBSIZE, 0x02);           /* 256 entries */
    wr8(REG_RIRBSIZE, 0x02);

    /* The read pointer is reset by setting a bit and waiting for it to
       come back - the one place in this driver where the controller
       answers rather than obeys. */
    wr16(REG_CORBRP, 0x8000);
    for (int i = 0; i < 1000 && !(rd16(REG_CORBRP) & 0x8000); i++)
        ;
    wr16(REG_CORBRP, 0);
    wr16(REG_CORBWP, 0);
    corb_wp = 0;

    wr16(REG_RIRBWP, 0x8000);          /* the same, the other way */
    /* How many answers the controller collects before it decides we
       are not keeping up. It stops running the command ring at that
       count until the status bit is cleared - so with a count of one,
       exactly one question ever gets answered, and every one after it
       waits for an interrupt we do not take. We poll, so the count is
       set out of the way and the status is cleared after every answer
       anyway. */
    wr16(REG_RINTCNT, 0xFF);
    rirb_rp = 0;

    wr8(REG_CORBCTL, 0x02);            /* run */
    wr8(REG_RIRBCTL, 0x02);
    return 1;
}

/* The list of buffers the controller walks in a circle. Two halves of
   one run of memory, so that filling one while the other plays is a
   question of which half rather than of which allocation. */
static void bdl_setup(void)
{
    for (int i = 0; i < 2; i++) {
        volatile uint32_t *e = (volatile uint32_t *)(bdl + i * 16);
        e[0] = buf_phys + (uint32_t)i * (BUF_BYTES / 2);
        e[1] = 0;
        e[2] = BUF_BYTES / 2;
        e[3] = 0;                      /* no interrupt: we poll */
    }
}

static void stream_setup(void)
{
    wr8(out_base + SD_CTL, SDCTL_RESET);
    wait_ms(2);
    wr8(out_base + SD_CTL, 0);
    wait_ms(2);

    wr32(out_base + SD_BDPL, bdl_phys);
    wr32(out_base + SD_BDPU, 0);
    wr32(out_base + SD_CBL, BUF_BYTES);
    wr16(out_base + SD_LVI, 1);        /* two entries, so the last is one */
    wr16(out_base + SD_FMT, FORMAT_48K_16_2);
    /* Stream tag one, in the top nibble of the third byte of CTL */
    wr8(out_base + SD_CTL + 2, 0x10);
    wr8(out_base + SD_STS, 0x1C);      /* clear whatever was there */

    /* And the codec's end of the same stream */
    verb(dac, VERB_SET_CONV_FMT, FORMAT_48K_16_2);
    verb(dac, VERB_SET_CONV_STREAM, 0x10);   /* tag 1, channel 0 */
    verb(dac, VERB_SET_POWER, 0);
    verb(pin, VERB_SET_POWER, 0);
    verb(pin, VERB_SET_PIN_CTL, 0x40);       /* output enabled */

    /* What the amplifiers are, before anything is asked of them.
       Asking for more gain than a widget has is answered by ignoring
       the whole command, so the range comes from the widget itself:
       'numsteps' in its capabilities is its loudest. A widget with no
       amplifier says zero, and is then left alone. */
    for (int i = 0; i < 2; i++) {
        int node = i ? pin : dac;
        uint32_t cap = param(node, PARAM_AMP_OUT_CAP);
        /* The amplifier's capabilities, and the two fields in them are
           easy to swap: the NUMBER OF STEPS is at bits 14..8 and the
           SIZE of a step at 22..16, not the other way round. Reading
           them the wrong way round does not fail - it gives a mixer
           with three positions on a codec that has seventy-four, and
           the only sign of it is that quiet and loud sound the same. */
        int steps = (int)((cap >> 8) & 0x7F);
        amp_node[i] = node;
        amp_steps[i] = (cap == 0xFFFFFFFFu) ? 0 : steps;
    }
    /* How loud, from the settings - so it survives a restart like the
       background and the machine's name do. */
    volume = (int)config_get_num("volume", 80);
    hda_set_volume(volume);
}

/* --- coming up --------------------------------------------------------- */

/* One controller: out of reset, and its codecs asked one by one for an
   output to play through. NULL when it is the one; otherwise why not. */
static const char *try_controller(const struct pci_dev *dev,
                                  uint32_t *vendor, uint16_t *gcap)
{
    reg = (volatile uint8_t *)0;
    uint32_t bar = dev->bar[0] & 0xFFFFFFF0u;
    if (!bar || (dev->bar[0] & 0x01))
        return "a controller with no registers in memory";
    pci_enable_bus_master(dev);
    if (MAP_PHYS(bar, 0x4000) < 0)
        return "I cannot map the registers";
    reg = (volatile uint8_t *)(uintptr_t)bar;

    /* Out of reset. The controller says when it is ready by reading
       the bit back, and nothing below works before it does. */
    wr32(REG_GCTL, 0);
    wait_ms(5);
    wr32(REG_GCTL, 1);
    for (int i = 0; i < 100 && !(rd32(REG_GCTL) & 1); i++)
        wait_ms(1);
    if (!(rd32(REG_GCTL) & 1))
        return "the controller will not come out of reset";
    wait_ms(10);                       /* the codecs need a moment to answer */

    uint16_t states = rd16(REG_STATESTS);
    if (!states)
        return "no codec answered";

    /* Where the output streams begin: after the input ones, and how
       many of those there are is in GCAP. */
    *gcap = rd16(REG_GCAP);
    int in_streams = (*gcap >> 8) & 0x0F;
    out_base = 0x80 + (uint32_t)in_streams * 0x20;

    if (!rings_setup())
        return "no memory for the rings and the buffer";

    /* Every codec that answered, not only the first: a controller can
       carry the speakers' codec and a display's side by side */
    const char *reason = "the codec does not answer questions";
    for (codec = 0; codec < 15; codec++) {
        if (!(states & (1u << codec)))
            continue;
        *vendor = param(0, PARAM_VENDOR);
        if (*vendor == 0xFFFFFFFFu)
            continue;
        if (find_output())
            return (const char *)0;
        reason = "the codec has no output I know how to find";
    }
    return reason;
}

/* A controller passed over: its rings stopped and the controller held
   in reset, so that it touches none of the memory the next one is given */
static void let_go(void)
{
    if (!reg)
        return;
    wr8(REG_CORBCTL, 0);
    wr8(REG_RIRBCTL, 0);
    wr32(REG_GCTL, 0);
    reg = (volatile uint8_t *)0;
}

/* Every HD Audio controller in turn, until one has a codec with an
   output. The first is not always the one: a laptop of 2014 has two,
   and the first (00:03.0) is the graphics chip's, whose codec has
   nothing but the HDMI and DisplayPort sockets - taking it alone, the
   driver failed there and never looked at the second, the one with the
   speakers and the headphone socket. */
#define HDA_TRIES 8

int hda_init(void)
{
    struct pci_dev dev, passed[HDA_TRIES];
    const char *passed_why[HDA_TRIES];
    int n_passed = 0, found = 0;
    uint32_t vendor = 0;
    uint16_t gcap = 0;

    if (ready)
        return 1;
    /* Class 0x04 (multimedia), subclass 0x03 (HD Audio). The
       programming interface is zero on every one of them. */
    why = "there is no HDA controller on the PCI bus";
    for (int n = 0; n < HDA_TRIES && pci_find_class_nth(0x04, 0x03, 0x00, n, &dev);
         n++) {
        device_claim(&dev, "hda");
        const char *reason = try_controller(&dev, &vendor, &gcap);
        if (!reason) {
            found = 1;
            break;
        }
        let_go();
        why = reason;
        device_trouble(&dev, DEV_FAILED, reason);
        passed[n_passed] = dev;
        passed_why[n_passed++] = reason;
    }
    if (!found)
        return 0;
    /* The ones passed over are not broken - only not the one that plays:
       the Device Manager says so, and why */
    for (int i = 0; i < n_passed; i++)
        device_trouble(&passed[i], DEV_SPARE, passed_why[i]);

    bdl_setup();
    stream_setup();
    /* A microphone, if the codec has one and the controller an input
       stream: no sound out is a reason to give up, no sound in is not */
    find_input(gcap);

    /* The name is the codec's own identifier and the two nodes the
       sound goes through - which is what one wants to see on a machine
       where it does not work. */
    int n = 0;
    const char *hex = "0123456789abcdef";
    const char *p = "codec ";
    while (*p)
        name[n++] = *p++;
    for (int s = 28; s >= 0; s -= 4)
        name[n++] = hex[(vendor >> s) & 0xF];
    p = ", output ";
    while (*p)
        name[n++] = *p++;
    name[n++] = (char)('0' + (dac / 10) % 10);
    name[n++] = (char)('0' + dac % 10);
    p = " -> socket ";
    while (*p)
        name[n++] = *p++;
    name[n++] = (char)('0' + (pin / 10) % 10);
    name[n++] = (char)('0' + pin % 10);
    name[n] = '\0';

    ready = 1;
    device_up(&dev);
    return 1;
}

int hda_present(void)
{
    return ready;
}

const char *hda_name(void)
{
    return ready ? name : why;
}

/* --- playing ----------------------------------------------------------
 *
 * The controller walks the two halves of the buffer for ever; playing
 * is keeping the half it is NOT in filled with what comes next. When
 * the samples run out the rest is filled with silence, because a
 * buffer left as it was would be played again - a circle does not
 * stop by itself.
 */

/* The machine asleep: nobody fills the ring, and the controller would go
   round in what is there - a buzz out of a closed laptop. So it stands,
   and goes on from the same place. Whoever is waiting for a half to be
   free waits meanwhile without counting how long. */
static int playing_one;                   /* inside hda_play */
static volatile int paused;

void hda_pause(int on)
{
    paused = on;
    if (ready && (stream_active || playing_one))
        wr8(out_base + SD_CTL, on ? 0 : SDCTL_RUN);
}

int hda_play(const int16_t *samples, uint32_t frames)
{
    uint32_t half = BUF_FRAMES / 2;
    uint32_t done = 0;
    int filling, silent = 0;

    if (!ready || stream_active)
        return -1;

    /* Both halves before starting, so that nothing plays whatever was
       in the buffer before. Short of a whole buffer, the rest is
       silence - the samples are not repeated to fill it. */
    for (uint32_t i = 0; i < BUF_FRAMES; i++) {
        int16_t l = 0, r = 0;
        if (done < frames) {
            l = samples[done * 2];
            r = samples[done * 2 + 1];
            done++;
        }
        buf[i * 2] = l;
        buf[i * 2 + 1] = r;
    }

    playing_one = 1;
    wr8(out_base + SD_STS, 0x1C);
    wr8(out_base + SD_CTL, SDCTL_RUN);
    wr8(out_base + SD_CTL + 2, 0x10);          /* stream tag one */

    /* The controller walks the two halves for ever; playing is keeping
       the one it is NOT in filled with what comes next. When the
       samples run out the filling goes on with silence for two more
       halves - the whole buffer - because a circle does not stop by
       itself, and a half left as it was would be played a second
       time. That is the difference between a tone of the length asked
       for and a tone with a stutter on the end. */
    filling = 0;
    uint32_t guard = 0;
    while ((done < frames || silent < 2) && guard < 5000) {
        uint32_t pos = rd32(out_base + SD_LPIB);
        int playing = pos >= BUF_BYTES / 2;
        if (playing == filling) {
            /* Half a buffer is about twenty milliseconds, so a
               millisecond of sleep is fine grain and lets everything
               else on the machine keep running while we play. */
            guard += !paused;
            task_sleep(1);
            continue;
        }
        guard = 0;
        if (done >= frames)
            silent++;
        for (uint32_t i = 0; i < half; i++) {
            uint32_t at = (uint32_t)filling * half + i;
            int16_t l = 0, r = 0;
            if (done < frames) {
                l = samples[done * 2];
                r = samples[done * 2 + 1];
                done++;
            }
            buf[at * 2] = l;
            buf[at * 2 + 1] = r;
        }
        filling ^= 1;
    }

    /* And let the silence through before stopping, so the last thing
       out of the speaker is nothing rather than a cut-off half. */
    wait_ms(BUF_FRAMES * 1000 / RATE + 5);
    playing_one = 0;
    wr8(out_base + SD_CTL, 0);
    return 0;
}

/* The codec reads the DMA ring while the caller prepares its next
   decoded frame. Wait until the half being filled is no longer in use;
   sleeping leaves the other programs responsive while audio plays. */
static int stream_wait_half(uint32_t filling)
{
    uint32_t guard = 0;
    while (guard < 5000) {
        if (task_killed())
            return -1;
        int playing = rd32(out_base + SD_LPIB) >= BUF_BYTES / 2;
        if ((uint32_t)playing != filling)
            return 0;
        guard += !paused;
        task_sleep(1);
    }
    return -1;
}

int hda_stream_begin(void)
{
    if (!ready || stream_active)
        return -1;
    for (uint32_t i = 0; i < BUF_FRAMES * 2; i++)
        buf[i] = 0;
    stream_fill = 0;
    /* the program's, not the thread's: a player begins, feeds and ends
       its sound from threads of its own (GStreamer's ring buffer and
       its state changes are not the same thread) */
    stream_owner = task_current_group();
    stream_active = 1;
    wr8(out_base + SD_STS, 0x1C);
    wr8(out_base + SD_CTL, SDCTL_RUN);
    wr8(out_base + SD_CTL + 2, 0x10);
    return 0;
}

int hda_stream_owned(void)
{
    return stream_active && stream_owner == task_current_group();
}

int hda_stream_write(const int16_t *samples, uint32_t frames)
{
    uint32_t half = BUF_FRAMES / 2;
    if (!stream_active || stream_owner != task_current_group() ||
        frames > half || (frames && !samples))
        return -1;
    if (stream_wait_half(stream_fill) < 0) {
        wr8(out_base + SD_CTL, 0);
        stream_active = 0;
        stream_owner = -1;
        return -1;
    }
    uint32_t at = stream_fill * half;
    int peak[HDA_LEVELS] = { 0 };
    for (uint32_t i = 0; i < half; i++) {
        int l = i < frames ? samples[i * 2] : 0;
        int r = i < frames ? samples[i * 2 + 1] : 0;
        buf[(at + i) * 2] = (int16_t)l;
        buf[(at + i) * 2 + 1] = (int16_t)r;
        int q = (int)(i * HDA_LEVELS / half);
        l = l < 0 ? -l : l;
        r = r < 0 ? -r : r;
        if (l > peak[q])
            peak[q] = l;
        if (r > peak[q])
            peak[q] = r;
    }
    for (int q = 0; q < HDA_LEVELS; q++)
        stream_peaks[q] = (uint8_t)(peak[q] > 32767 ? 255 : peak[q] * 255 / 32767);
    stream_fill ^= 1;
    return 0;
}

int hda_stream_who(void)
{
    return stream_active ? stream_owner : -1;
}

void hda_stream_levels(uint8_t out[HDA_LEVELS])
{
    for (int q = 0; q < HDA_LEVELS; q++)
        out[q] = stream_active ? stream_peaks[q] : 0;
}

int hda_stream_end(void)
{
    if (!stream_active || stream_owner != task_current_group())
        return -1;
    /* The empty half follows the last samples, so the output stops on
       silence rather than cutting off the final decoded block. */
    if (hda_stream_write((const int16_t *)0, 0) < 0 ||
        stream_wait_half(stream_fill) < 0) {
        stream_active = 0;
        stream_owner = -1;
        wr8(out_base + SD_CTL, 0);
        return -1;
    }
    wr8(out_base + SD_CTL, 0);
    stream_active = 0;
    stream_owner = -1;
    return 0;
}

void hda_stream_abort(int task_id)
{
    if (stream_active && stream_owner == task_id) {
        wr8(out_base + SD_CTL, 0);
        stream_active = 0;
        stream_owner = -1;
    }
}

/* A square wave, because it is the shape a speaker makes loudest and
   the shape a test can recognise without a Fourier transform: the
   samples change sign exactly twice per period. */
int hda_beep(uint32_t hz, uint32_t ms)
{
    static int16_t tone[RATE / 4 * 2];      /* up to a quarter of a second */
    if (!ready || !hz)
        return -1;
    if (ms > 250)
        ms = 250;

    uint32_t frames = RATE * ms / 1000;
    uint32_t period = RATE / hz;
    if (!period)
        return -1;
    if (frames > sizeof(tone) / sizeof(tone[0]) / 2)
        frames = sizeof(tone) / sizeof(tone[0]) / 2;

    for (uint32_t i = 0; i < frames; i++) {
        int16_t v = (i % period) < period / 2 ? 8000 : -8000;
        tone[i * 2] = v;
        tone[i * 2 + 1] = v;
    }
    return hda_play(tone, frames);
}

/* --- how loud ----------------------------------------------------------
 *
 * The percentage is of the widget's own range, because that is the
 * only range there is. The steps are decibels, so thirty per cent is
 * far quieter than a third - which is how loudness works and not
 * something to correct.
 */
static void apply_volume(void)
{
    for (int i = 0; i < 2; i++) {
        int gain;
        if (amp_node[i] < 0 || !amp_steps[i])
            continue;
        gain = amp_steps[i] * volume / 100;
        if (gain > amp_steps[i])
            gain = amp_steps[i];
        /* bit 15 the output amp, 13 and 12 both channels, 7 mute */
        verb(amp_node[i], VERB_SET_AMP,
             0xB000 | (muted || !volume ? 0x80 : 0) | (uint32_t)(gain & 0x7F));
    }
}

void hda_set_volume(int percent)
{
    if (percent < 0)
        percent = 0;
    if (percent > 100)
        percent = 100;
    volume = percent;
    if (ready || amp_node[0] >= 0)
        apply_volume();
}

int hda_volume(void)
{
    return volume;
}

void hda_set_mute(int on)
{
    muted = on ? 1 : 0;
    if (ready)
        apply_volume();
}

int hda_muted(void)
{
    return muted;
}

int hda_volume_steps(void)
{
    int most = 0;
    for (int i = 0; i < 2; i++)
        if (amp_steps[i] > most)
            most = amp_steps[i];
    return most;
}

/* Written down the way the background and the machine's name are.
 * Loudness is a knob and not a change to the system, which is why
 * nothing here asks who is turning it - and why it is the one setting
 * a program in ring 3 may write.
 */
int hda_remember(void)
{
    char text[8];
    int n = 0, v = volume;

    do {
        text[n++] = (char)('0' + v % 10);
        v /= 10;
    } while (v && n < 4);
    for (int i = 0; i < n / 2; i++) {
        char t = text[i];
        text[i] = text[n - 1 - i];
        text[n - 1 - i] = t;
    }
    text[n] = '\0';
    return config_set_system("volume", text);
}

/* --- recording ----------------------------------------------------------
 *
 * The input stream runs round its buffer for as long as something is
 * listening, and its position (LPIB) says how far it has written; a
 * read hands out what lies between where the last read stopped and
 * there. Two thirds of a second of room: whoever records has to come
 * back sooner than that.
 */
int hda_mic_present(void)
{
    return ready && cap_ready;
}

const char *hda_mic_name(void)
{
    return hda_mic_present() ? in_name : "no microphone";
}

int hda_mic_start(int owner)
{
    if (!hda_mic_present())
        return -1;
    if (cap_active)
        return -2;
    wr8(in_base + SD_CTL, SDCTL_RESET);
    wait_ms(2);
    wr8(in_base + SD_CTL, 0);
    wait_ms(2);
    wr32(in_base + SD_BDPL, cbdl_phys);
    wr32(in_base + SD_BDPU, 0);
    wr32(in_base + SD_CBL, CAP_BYTES);
    wr16(in_base + SD_LVI, 1);
    wr16(in_base + SD_FMT, FORMAT_48K_16_2);
    wr8(in_base + SD_CTL + 2, 0x20);           /* stream tag two */
    wr8(in_base + SD_STS, 0x1C);
    memset((void *)cbuf, 0, CAP_BYTES);
    cap_read = 0;
    cap_owner = owner;
    cap_active = 1;
    wr8(in_base + SD_CTL, SDCTL_RUN);
    return 0;
}

int hda_mic_read(int16_t *out, uint32_t frames)
{
    if (!cap_active)
        return -1;
    uint32_t pos = rd32(in_base + SD_LPIB) % CAP_BYTES;
    uint32_t avail = (pos + CAP_BYTES - cap_read) % CAP_BYTES;
    uint32_t want = frames * 4;
    if (want > avail)
        want = avail;
    want &= ~3u;                               /* whole frames */
    uint8_t *o = (uint8_t *)out;
    for (uint32_t i = 0; i < want; i++)
        o[i] = cbuf[(cap_read + i) % CAP_BYTES];
    cap_read = (cap_read + want) % CAP_BYTES;
    return (int)(want / 4);
}

void hda_mic_stop(void)
{
    if (!cap_active)
        return;
    wr8(in_base + SD_CTL, 0);
    cap_active = 0;
    cap_owner = -1;
}

int hda_mic_who(void)
{
    return cap_active ? cap_owner : -1;
}

int hda_mic_on(void)
{
    return cap_active;
}

void hda_mic_release(int tgid)
{
    /* A register write: safe from the middle of a program's exit */
    if (cap_active && cap_owner == tgid && tgid >= 0)
        hda_mic_stop();
}
