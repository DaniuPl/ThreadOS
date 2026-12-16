/* printk - formatted kernel printing
 *
 * Every character goes to the VGA screen and to the serial port at the
 * same time, so the messages are also visible when QEMU is started
 * with -serial stdio.
 *
 * The whole print is atomic. Without that a message from a thread -
 * a DHCP lease, for instance - could land in the middle of a line
 * being printed by another thread or by an interrupt handler, and what
 * was left on the screen was a mess.
 *
 * Since there is more than one core, turning interrupts off is no
 * longer enough: two cores really do write at the same time and
 * interleave character by character. The console is one, so the lock
 * is one too.
 */

#include <stdarg.h>
#include <stdint.h>
#include "include/printk.h"
#include "include/vga.h"
#include "include/serial.h"
#include "include/io.h"
#include "include/locale.h"
#include "include/spinlock.h"

void printk_screen_output(int enabled)
{
    /* Silencing the console means the screen shows a picture of its own
       (the loading screen), and the console's corner - the uptime - is
       to stay off it as well, as it does off the desktop. Turning the
       console back on is for a message that has to be seen, an error
       at boot, a start that has stopped or a fatal exception, so the
       screen goes back with it - with the lines said meanwhile. */
    if (enabled)
        vga_show();
    else
        vga_screen_taken(1);
}

/* Everything printed is also kept here, for dmesg.
 *
 * The serial port is where these messages were always read, and a
 * laptop has none: on real hardware the boot messages flashed past
 * under the loading screen and were gone, and a mouse that did not
 * move or a network that got no address left nothing behind to say
 * why. The newest 64 KiB stay; the oldest go first. Written under
 * printk's lock, so a line is never split by another core's. */
#define KLOG_SIZE 65536
static char klog[KLOG_SIZE];
static uint64_t klog_written;        /* bytes since start, wrapped or not */

/* The console keeps its text while it is not drawn, as it does under
   the desktop: when it comes back, what led up to the message is
   there above it instead of whatever the screen showed before the
   picture. */
static void kputchar(char c)
{
    vga_putchar(c);
    serial_putchar(c);
    klog[klog_written % KLOG_SIZE] = c;
    klog_written++;
}

static void kputs(const char *s)
{
    while (*s)
        kputchar(*s++);
}

static void print_uint(uintptr_t value, uint32_t base)
{
    char buf[11]; /* at most 10 decimal digits plus a NUL */
    static const char digits[] = "0123456789abcdef";
    int i = sizeof(buf) - 1;

    buf[i] = '\0';
    do {
        buf[--i] = digits[value % base];
        value /= base;
    } while (value);
    kputs(&buf[i]);
}

static struct spinlock lock = SPINLOCK_FREE;

void printk(const char *fmt, ...)
{
    fmt = locale_text(fmt);
    va_list args;
    va_start(args, fmt);

    irqflags_t irq = spin_lock_irq(&lock);

    for (; *fmt; fmt++) {
        if (*fmt != '%') {
            kputchar(*fmt);
            continue;
        }
        switch (*++fmt) {
        case 's':
            kputs(va_arg(args, const char *));
            break;
        case 'c':
            kputchar((char)va_arg(args, int));
            break;
        case 'd': {
            int v = va_arg(args, int);
            if (v < 0) {
                kputchar('-');
                v = -v;
            }
            print_uint((uint32_t)v, 10);
            break;
        }
        case 'u':
            print_uint(va_arg(args, uint32_t), 10);
            break;
        case 'x':
            print_uint(va_arg(args, uint32_t), 16);
            break;
        case 'p':
            kputs("0x");
            print_uint((uintptr_t)va_arg(args, void *), 16);
            break;
        case '%':
            kputchar('%');
            break;
        case '\0':
            va_end(args);
            spin_unlock_irq(&lock, irq);
            return;
        default:
            kputchar('%');
            kputchar(*fmt);
        }
    }

    va_end(args);
    spin_unlock_irq(&lock, irq);
}

/* The newest 'len' bytes of the kept log (all of it, when it is
   shorter), oldest first, into 'dst' - kernel memory: the caller copies
   on to a program. Returns how many.

   All in one go, under the lock: what a program reading the log
   prints goes into the log as well, and read a piece at a time the
   log would move under it - its own lines read back and printed
   again, the oldest pushed out between two pieces. */
uint32_t printk_log_copy(char *dst, uint32_t len)
{
    irqflags_t irq = spin_lock_irq(&lock);
    uint64_t kept = klog_written < KLOG_SIZE ? klog_written : KLOG_SIZE;
    uint32_t n = kept < len ? (uint32_t)kept : len;
    uint64_t first = klog_written - n;
    for (uint32_t i = 0; i < n; i++)
        dst[i] = klog[(first + i) % KLOG_SIZE];
    spin_unlock_irq(&lock, irq);
    return n;
}
