/* USB keyboards (HID): the keys, and the media keys
 *
 * Recognising the device goes the way it goes in every system: reset
 * the port, ask for the device descriptor at address zero, assign an
 * address, ask for the configuration and find in it the interfaces of
 * the HID class.
 *
 * The keyboard itself - the interface in the HID boot version - is
 * switched into the boot protocol, the one the BIOS uses, and from then
 * on we get a fixed eight-byte report: the modifiers and up to six
 * pressed keys.
 *
 * The keys a keyboard has beyond those - louder, quieter, mute - come
 * almost always on a SECOND interface of the same device, in a report
 * whose layout the device describes itself (kernel/hid.c reads it).
 * So does a volume knob, which is nothing but that interface, and a
 * keyboard that reports more than six keys at once. Each such
 * interface gets its own interrupt endpoint, read by the same thread.
 *
 * A report says what IS pressed, not what has just changed - so we
 * compare it with the previous one and act only on the new keys.
 *
 * We poll from a thread, a few dozen times a second. The keyboard has
 * nothing more urgent to say anyway, and having no interrupts means
 * one road fewer along which something can go wrong.
 */

#include <stdint.h>
#include "include/usbkbd.h"
#include "include/usbhc.h"
#include "include/keyboard.h"
#include "include/kbdmap.h"
#include "include/task.h"
#include "include/printk.h"
#include "include/string.h"
#include "include/hid.h"
#include "include/hidin.h"
#include "include/usbmouse.h"

/* The buffers are static, because the controller reaches for them
   itself - they have to lie in contiguous memory and at an address it
   understands directly */
static uint8_t desc_buf[512] __attribute__((aligned(16)));
static uint8_t rdesc[512] __attribute__((aligned(16)));

/* One interrupt endpoint we read: a boot keyboard's, or an interface
   whose reports the device described */
/* Several keyboards' worth: one plugged in later, a keyboard with
   media keys (two endpoints), a receiver for a keyboard and a mouse.
   An entry is given up when its device is pulled out; 'live' is set
   last when one is filled and cleared first when it goes, so the
   thread reading them never sees half of one. */
#define HID_EPS 8
static struct hep {
    volatile int live;
    int port, dev, ep, maxpacket;
    int boot;                       /* the fixed eight bytes */
    struct hid_map map;             /* otherwise: where what is */
    struct hidin in;                /* and what its reports said is down */
    uint8_t prev[6], prev_mods;     /* a boot report's keys, last time */
} eps[HID_EPS];
static uint8_t reports[HID_EPS][64] __attribute__((aligned(16)));
static struct hid_map scratch_map;  /* a descriptor being read */
static int found;
static int thread_up;

/* An interface of the HID class as the configuration describes it */
struct iface {
    int num, subclass, protocol;
    int ep, maxpacket, interval;
    int rdesc_len;                  /* its report descriptor's length */
};
#define IFACES 8

/* The HID interfaces in a configuration (alternate setting 0), with
   their interrupt IN endpoints. Returns how many. */
static int find_hid(const uint8_t *cfg, int total, struct iface *out)
{
    int n = 0, cur = -1;
    for (int i = 0; i + 1 < total;) {
        int dlen = cfg[i];
        uint8_t dtype = cfg[i + 1];
        if (dlen < 2 || i + dlen > total)
            break;
        if (dtype == 0x04 && dlen >= 9) {               /* an interface */
            cur = -1;
            /* class 3 = HID; alternate settings other than 0 are not
               what a device starts in */
            if (cfg[i + 5] == 3 && cfg[i + 3] == 0 && n < IFACES) {
                cur = n++;
                out[cur].num = cfg[i + 2];
                out[cur].subclass = cfg[i + 6];
                out[cur].protocol = cfg[i + 7];
                out[cur].ep = 0;
                out[cur].rdesc_len = 0;
            }
        } else if (dtype == 0x21 && cur >= 0 && dlen >= 9) {   /* HID */
            if (cfg[i + 6] == 0x22)                         /* report */
                out[cur].rdesc_len = cfg[i + 7] | (cfg[i + 8] << 8);
        } else if (dtype == 0x05 && cur >= 0 && dlen >= 7 && !out[cur].ep) {
            uint8_t addr = cfg[i + 2];
            uint8_t attr = cfg[i + 3];
            if ((addr & 0x80) && (attr & 0x03) == 0x03) {  /* IN, interrupt */
                out[cur].ep = addr & 0x0F;
                out[cur].maxpacket = cfg[i + 4] | (cfg[i + 5] << 8);
                if (out[cur].maxpacket > 64)
                    out[cur].maxpacket = 64;
                out[cur].interval = cfg[i + 6];
            }
        }
        i += dlen;
    }
    return n;
}

static void boot_report(struct hep *h, const uint8_t *report)
{
    uint8_t mods = report[0];
    uint8_t *prev = h->prev;
    /* The Windows key is a modifier in a USB report (GUI, left 0x08,
       right 0x80) - it opens the menu the moment it goes down */
    if ((mods & 0x88) && !(h->prev_mods & 0x88))
        keyboard_inject(KEY_MENU);
    /* As keys: the modifiers are bits here and usages E0-E7 anywhere
       else; a held key is in every report, and 1-3 are the keyboard's
       errors (too many keys at once), not keys */
    for (int b = 0; b < 8; b++)
        if ((mods ^ h->prev_mods) & (1 << b))
            keyboard_raw(0xE0 + b, (mods >> b) & 1);
    for (int i = 0; i < 6; i++) {
        uint8_t k = prev[i];
        int still = 0;
        for (int j = 0; j < 6; j++)
            if (report[2 + j] == k)
                still = 1;
        if (k > 3 && !still)
            keyboard_raw(k, 0);
    }
    for (int i = 0; i < 6; i++) {
        uint8_t k = report[2 + i];
        int seen = 0;
        for (int j = 0; j < 6; j++)
            if (prev[j] == k)
                seen = 1;
        if (k > 3 && !seen)
            keyboard_raw(k, 1);
    }
    h->prev_mods = mods;
    kbdmap_usb_mods(mods);
    /* The report says what is pressed NOW - a new key is one that was
       not in the previous report */
    for (int i = 0; i < 6; i++) {
        uint8_t k = report[2 + i];
        if (!k)
            continue;
        int seen = 0;
        for (int j = 0; j < 6; j++)
            if (prev[j] == k)
                seen = 1;
        if (!seen)
            hidin_key(k, mods);
    }
    for (int i = 0; i < 6; i++)
        prev[i] = report[2 + i];
}

static void poll_thread(void *arg)
{
    (void)arg;

    for (;;) {
        /* A call either hands the controller a read to wait in, or takes
           what that read brought - never both. Taking one report a round
           meant a read was out only every other round: a report every
           forty milliseconds, two to a key (pressed, let go) - a dozen
           keys a second, and a fast typist's next ones queued in the
           keyboard until it threw them away. So a report taken is
           followed at once by the next read, and the thread sleeps only
           while every endpoint has one out with nothing come back yet. */
        int any = 0;
        for (int i = 0; i < HID_EPS; i++) {
            struct hep *h = &eps[i];
            if (!h->live)
                continue;
            int n = usbhc_int_in(h->dev, h->ep, reports[i], h->maxpacket);
            if (n <= 0 || !h->live)
                continue;
            any = 1;
            if (h->boot && n >= 8)
                boot_report(h, reports[i]);
            else if (!h->boot)
                hidin_report(&h->map, &h->in, reports[i], n);
        }
        if (!any)
            task_sleep(10);
    }
}

/* Asks for an interface's report descriptor and reads it. 1 = it has
   keys we act on (the keyboard page or the consumer page). */
static int describe(int dev, const struct iface *f, struct hid_map *m)
{
    int len = f->rdesc_len;
    if (len <= 0 || len > (int)sizeof(rdesc))
        return 0;
    /* GET_DESCRIPTOR addressed to the interface: type 0x22, a report */
    uint8_t setup[8] = { 0x81, 0x06, 0x00, 0x22, (uint8_t)f->num, 0,
                         (uint8_t)len, (uint8_t)(len >> 8) };
    if (usbhc_control(dev, setup, rdesc, len, 1) < len)
        return 0;
    if (hid_parse(rdesc, len, m) < 0)
        return 0;
    return hid_has_page(m, HID_PAGE_CONSUMER) ||
           hid_has_page(m, HID_PAGE_KEYBOARD);
}

static int add_endpoint(int port, int dev, const struct iface *f, int boot,
                        const struct hid_map *map)
{
    int slot = -1;
    for (int i = 0; i < HID_EPS && slot < 0; i++)
        if (!eps[i].live)
            slot = i;
    if (slot < 0 || !f->ep)
        return -1;
    if (usbhc_int_endpoint(dev, f->ep, f->maxpacket, f->interval) < 0)
        return -1;
    struct hep *h = &eps[slot];
    h->port = port;
    h->dev = dev;
    h->ep = f->ep;
    h->maxpacket = f->maxpacket;
    h->boot = boot;
    if (map)
        h->map = *map;
    memset(&h->in, 0, sizeof(h->in));
    memset(h->prev, 0, sizeof(h->prev));
    h->prev_mods = 0;
    __atomic_store_n(&h->live, 1, __ATOMIC_RELEASE);
    return slot;
}

/* One socket: a keyboard in it - with its media keys, and with the
   mouse of a device that is both - configured and read. 1 = taken. */
static int try_port(int port)
{
    /* The port reset, the device address and the endpoint zero packet
       size are handled by the controller layer - each of them looks
       different there, and from here the difference is invisible */
    int dev = usbhc_attach(port);
    if (dev < 0)
        return 0;

    if (usbhc_descriptor(dev, 0x02, 0, desc_buf, 9) < 9)
        return 0;
    int total = desc_buf[2] | (desc_buf[3] << 8);
    if (total > (int)sizeof(desc_buf))
        total = (int)sizeof(desc_buf);
    if (usbhc_descriptor(dev, 0x02, 0, desc_buf, total) < total)
        return 0;

    struct iface ifs[IFACES];
    int nifs = find_hid(desc_buf, total, ifs);
    /* A mouse is the mouse driver's, media buttons and all: a device
       with a boot mouse and no boot keyboard is left alone */
    int kbd = 0, mouse = 0;
    for (int i = 0; i < nifs; i++) {
        if (ifs[i].subclass == 1 && ifs[i].protocol == 1)
            kbd = 1;
        if (ifs[i].subclass == 1 && ifs[i].protocol == 2)
            mouse = 1;
    }
    if (!nifs || (mouse && !kbd))
        return 0;                        /* something other than a keyboard */

    uint8_t cfg_value = desc_buf[5];
    if (usbhc_request(dev, 0x00, 0x09, cfg_value, 0) < 0)
        return 0;                        /* SET_CONFIGURATION */

    int bound = 0;
    for (int i = 0; i < nifs; i++) {
        struct iface *f = &ifs[i];
        /* A device that is a keyboard AND a mouse - a mouse with
           buttons that type, a receiver for both - is configured here,
           once, and its mouse is the mouse driver's to read. Skipped,
           as it used to be, it was a mouse whose pointer never moved
           and whose light, on some, never came on. */
        if (f->subclass == 1 && f->protocol == 2) {
            if (f->ep && usbmouse_bind(port, dev, f->num, f->ep,
                                       f->maxpacket, f->interval) == 0)
                bound++;
            continue;
        }
        int boot = f->subclass == 1 && f->protocol == 1;
        if (!boot && !describe(dev, f, &scratch_map))
            continue;                    /* no keys of ours in it */
        /* SET_IDLE 0 - report changes only, do not repeat endlessly */
        usbhc_request(dev, 0x21, 0x0A, 0, (uint16_t)f->num);
        /* SET_PROTOCOL 0 - the boot protocol, a fixed 8-byte report;
           the others stay in the report protocol they start in */
        if (boot && usbhc_request(dev, 0x21, 0x0B, 0, (uint16_t)f->num) < 0)
            printk("[usb] socket %d: the keyboard refused the boot "
                   "protocol\n", port + 1);
        int slot = add_endpoint(port, dev, f, boot,
                                boot ? (struct hid_map *)0 : &scratch_map);
        if (slot < 0)
            continue;
        bound++;
        if (boot)
            printk("[ OK ] A USB keyboard (HID, %s) on port %d, "
                   "endpoint %d\n", usbhc_port_hc(port), port + 1, f->ep);
        else
            printk("[ OK ] USB %s (HID report of %d field%s) on port "
                   "%d, interface %d, endpoint %d\n",
                   hid_has_page(&eps[slot].map, HID_PAGE_CONSUMER)
                       ? "media keys" : "keys",
                   eps[slot].map.nfields,
                   eps[slot].map.nfields == 1 ? "" : "s",
                   port + 1, f->num, f->ep);
    }
    if (!bound)
        return 0;
    usbhc_claim(port, "usbkbd");
    found = 1;
    if (!thread_up) {
        thread_up = 1;
        task_create("usbkbd", poll_thread, 0);
    }
    return 1;
}

/* Plugged in after start-up: greeted the way start-up greets. Before
   this a keyboard plugged into a running machine was listed and never
   configured - it stayed dark, with no driver. */
static int on_plug(int port)
{
    return try_port(port);
}

static void on_unplug(int port)
{
    int was = 0;
    for (int i = 0; i < HID_EPS; i++)
        if (eps[i].live && eps[i].port == port) {
            __atomic_store_n(&eps[i].live, 0, __ATOMIC_RELEASE);
            was = 1;
        }
    if (was)
        printk("[usb] the keyboard in socket %d was pulled out\n", port + 1);
}

int usbkbd_init(void)
{
    if (!usbhc_init())
        return 0;

    int any = 0;
    for (int port = 0; port < usbhc_ports(); port++)
        any |= try_port(port);

    usbhc_on_plug(on_plug);
    usbhc_on_unplug(on_unplug);
    usbhc_watch();
    return any;
}

int usbkbd_present(void)
{
    return found;
}
