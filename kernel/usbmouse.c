/* USB mouse (HID, boot protocol)
 *
 * The same road as the keyboard, and deliberately so: reset the port,
 * ask for the configuration, find an interface of the HID class in its
 * boot version - and there the two part company on one byte. The
 * interface protocol is 1 for a keyboard and 2 for a mouse; everything
 * else, up to and including the poll thread, is the same shape.
 *
 * Why this exists at all: a laptop made in the last few years may have
 * no 8042 controller, and then it has no PS/2 anything - keyboard and
 * touchpad both arrive as HID devices. The PS/2 driver next door will
 * find nothing on such a machine, and this one will find the pointer.
 * On a machine that has both, both work, and there is still one
 * pointer on the screen because both roads end in mouse_inject().
 *
 * The boot report is three bytes and sometimes four: the buttons, the
 * movement in X, the movement in Y, and - on a device that has a wheel
 * and a report descriptor to say so - a notch count. The movement is
 * signed and RELATIVE, which is the whole reason a mouse needs a
 * driver rather than a reading.
 */

#include <stdint.h>
#include "include/usbmouse.h"
#include "include/usbhc.h"
#include "include/mouse.h"
#include "include/task.h"
#include "include/printk.h"

/* The controller reaches for these itself, so they lie still and
   aligned - as with the keyboard */
static uint8_t desc_buf[256] __attribute__((aligned(16)));

/* Every mouse being read. More than one, because a laptop's touchpad
   can be a USB device already, and somebody plugs a mouse in beside
   it; and an entry is given up when its mouse is pulled out, so the
   next one plugged in takes its place. 'live' is set last when an
   entry is filled and cleared first when it goes: the thread that
   reads them never sees half of one. */
#define MICE 4
static struct umouse {
    volatile int live;
    int port, dev, ep, maxpacket;
} mice[MICE];
static uint8_t report[MICE][64] __attribute__((aligned(16)));
static int found;
static int thread_up;

/* Looks in the configuration for a boot-protocol mouse and its
   interrupt endpoint. Returns the interface number or -1; *kbd says
   whether the device has a boot keyboard as well - such a device is
   the keyboard driver's to set up (kernel/usbkbd.c), and it hands the
   mouse's interface back here through usbmouse_bind. */
static int find_boot_mouse(const uint8_t *cfg, int total, int *ep_num,
                           int *ep_maxpacket, int *ep_interval, int *kbd)
{
    int iface = -1, cur = -1;
    *kbd = 0;
    for (int i = 0; i + 1 < total;) {
        int dlen = cfg[i];
        uint8_t dtype = cfg[i + 1];
        if (dlen < 2)
            break;

        if (dtype == 0x04 && i + 8 < total) {          /* an interface */
            cur = -1;
            /* class 3 = HID, subclass 1 = boot, protocol 2 = mouse;
               alternate settings other than 0 are not where a device
               starts */
            if (cfg[i + 5] == 3 && cfg[i + 6] == 1 && cfg[i + 3] == 0) {
                if (cfg[i + 7] == 1)
                    *kbd = 1;
                if (cfg[i + 7] == 2 && iface < 0)
                    cur = cfg[i + 2];
            }
        } else if (dtype == 0x05 && cur >= 0 && i + 6 < total) {
            uint8_t addr = cfg[i + 2];
            uint8_t attr = cfg[i + 3];
            if ((addr & 0x80) && (attr & 0x03) == 0x03) {  /* IN, interrupt */
                *ep_num = addr & 0x0F;
                /* The endpoint's own packet size, whatever it is. It
                   used to be cut to the boot report's eight bytes, and
                   a controller told "eight" by a mouse whose packets
                   are larger counts the rest as babble and stops the
                   endpoint. */
                *ep_maxpacket = (cfg[i + 4] | (cfg[i + 5] << 8)) & 0x7FF;
                if (*ep_maxpacket > 64)
                    *ep_maxpacket = 64;
                *ep_interval = cfg[i + 6];
                iface = cur;
                cur = -1;
            }
        }
        i += dlen;
    }
    return iface;
}

static void handle_report(const uint8_t *r, int n)
{
    /* Signed bytes, and they have to be read as signed: a movement of
       minus one arrives as 0xFF, and taken as 255 it would throw the
       pointer across the screen. */
    int dx = (int8_t)r[1];
    int dy = (int8_t)r[2];
    int notches = n >= 4 ? (int8_t)r[3] : 0;
    mouse_inject(dx, dy, r[0] & 0x07, notches);
}

static void poll_thread(void *arg)
{
    (void)arg;

    for (;;) {
        for (int i = 0; i < MICE; i++) {
            struct umouse *m = &mice[i];
            if (!m->live)
                continue;
            int n = usbhc_int_in(m->dev, m->ep, report[i], m->maxpacket);
            if (n >= 3 && m->live)
                handle_report(report[i], n);
        }
        /* Faster than the keyboard's round, because a pointer that
           lags is a pointer nobody can aim: at fifty rounds a second
           the movement is already made of small steps, and any slower
           and it starts to jump. */
        task_sleep(10);
    }
}

int usbmouse_bind(int port, int dev, int iface, int ep, int maxpacket,
                  int interval)
{
    int slot = -1;
    for (int i = 0; i < MICE && slot < 0; i++)
        if (!mice[i].live)
            slot = i;
    if (slot < 0 || ep < 1 || maxpacket < 3)
        return -1;

    /* SET_IDLE 0 - say something only when something changed. A mouse
       may refuse it (the HID specification makes it optional for
       anything but a keyboard), and that is no reason to stop. */
    usbhc_request(dev, 0x21, 0x0A, 0, (uint16_t)iface);
    /* SET_PROTOCOL 0 - the boot protocol, a fixed short report */
    if (usbhc_request(dev, 0x21, 0x0B, 0, (uint16_t)iface) < 0)
        printk("[usb] socket %d: the mouse refused the boot protocol\n",
               port + 1);

    if (usbhc_int_endpoint(dev, ep, maxpacket, interval) < 0)
        return -1;

    struct umouse *m = &mice[slot];
    m->port = port;
    m->dev = dev;
    m->ep = ep;
    m->maxpacket = maxpacket;
    __atomic_store_n(&m->live, 1, __ATOMIC_RELEASE);
    found = 1;
    if (!thread_up) {
        thread_up = 1;
        task_create("usbmouse", poll_thread, 0);
    }
    printk("[ OK ] A USB mouse (HID, %s) on port %d, interface %d, "
           "endpoint %d\n", usbhc_port_hc(port), port + 1, iface, ep);
    return 0;
}

/* One socket: a mouse in it is configured and read. 1 = it was taken. */
static int try_port(int port)
{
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

    int ep = 0, maxpacket = 0, interval = 8, kbd;
    int iface = find_boot_mouse(desc_buf, total, &ep, &maxpacket,
                                &interval, &kbd);
    if (iface < 0 || kbd)
        return 0;        /* not a mouse, or the keyboard driver's */

    uint8_t cfg_value = desc_buf[5];
    if (usbhc_request(dev, 0x00, 0x09, cfg_value, 0) < 0)
        return 0;                        /* SET_CONFIGURATION */

    if (usbmouse_bind(port, dev, iface, ep, maxpacket, interval) < 0)
        return 0;
    usbhc_claim(port, "usbmouse");
    return 1;
}

/* Plugged in after start-up - the same greeting as at start-up */
static int on_plug(int port)
{
    return try_port(port);
}

static void on_unplug(int port)
{
    for (int i = 0; i < MICE; i++)
        if (mice[i].live && mice[i].port == port) {
            __atomic_store_n(&mice[i].live, 0, __ATOMIC_RELEASE);
            printk("[usb] the mouse in socket %d was pulled out\n",
                   port + 1);
        }
}

int usbmouse_init(void)
{
    if (!usbhc_init())
        return 0;

    int any = 0;
    for (int port = 0; port < usbhc_ports(); port++)
        any |= try_port(port);

    /* A mouse is the one thing most likely to be plugged in after the
       machine is up - and was the one thing that, plugged in then,
       nobody greeted */
    usbhc_on_plug(on_plug);
    usbhc_on_unplug(on_unplug);
    usbhc_watch();
    return any;
}

int usbmouse_present(void)
{
    return found;
}
