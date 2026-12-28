/* PIT 8253/8254 - the programmable timer
 *
 * Channel 0 generates IRQ0 at a given frequency. This is the heart of
 * the future scheduler; for now it counts time and shows the uptime in
 * a corner of the screen.
 */

#include "include/pit.h"
#include "include/io.h"
#include "include/isr.h"
#include "include/pic.h"
#include "include/vga.h"
#include "include/task.h"
#include "include/bootsplash.h"

#define PIT_CHANNEL0 0x40
#define PIT_COMMAND  0x43
#define PIT_BASE_HZ  1193182u

static volatile uint32_t ticks;
static uint32_t frequency;
static uint32_t step = 1;                /* ticks an interrupt stands for */

uint32_t pit_ticks(void)
{
    return ticks;
}

/* Draws "uptime: Ns" in the top right corner, once a second */
static void draw_uptime(uint32_t seconds)
{
    char buf[24] = "uptime: ";
    int i = 8;
    char tmp[11];
    int t = 0;

    do {
        tmp[t++] = '0' + seconds % 10;
        seconds /= 10;
    } while (seconds);
    while (t)
        buf[i++] = tmp[--t];
    buf[i++] = 's';
    buf[i] = '\0';

    vga_write_at(80 - i, 0, buf);
}

static void pit_irq(struct regs *r)
{
    uint32_t second = ticks / frequency;
    ticks += step;
    if (ticks / frequency != second) {
        draw_uptime(ticks / frequency);
        /* The start standing still: the console is back with the step
           named, and here is where the boot thread was caught */
        if (boot_splash_second())
            task_report_boot(r);
    }

    /* Preemption: on every tick give the CPU to the next thread - the
       one leaving it is charged for the tick first */
    scheduler_tick();
    schedule();
}

static void set_divisor(uint32_t divisor)
{
    /* channel 0, lobyte/hibyte, mode 3 (square wave) */
    outb(PIT_COMMAND, 0x36);
    outb(PIT_CHANNEL0, divisor & 0xFF);
    outb(PIT_CHANNEL0, (divisor >> 8) & 0xFF);
}

/* The divisor is a multiple of the usual one rather than one of its own,
   so that a clock counted in ticks runs exactly as fast */
void pit_stretch(uint32_t n)
{
    irqflags_t flags = irq_save();
    if (n && n != step && PIT_BASE_HZ / frequency * n <= 0xFFFF) {
        step = n;
        set_divisor(PIT_BASE_HZ / frequency * n);
    }
    irq_restore(flags);
}

void pit_init(uint32_t frequency_hz)
{
    frequency = frequency_hz;
    set_divisor(PIT_BASE_HZ / frequency_hz);

    irq_install_handler(0, pit_irq);
    pic_unmask(0);
}
