/* The PS/2 keyboard in long mode
 *
 * Scancode translation is kernel/kbdmap.c's - what stays here is only
 * what depends on the system: taking the interrupt and deciding where
 * the finished character goes.
 *
 * There are four consoles and each has its own character queue. A key
 * lands in the one we are currently looking at, and is read by
 * whoever is typing on it - so a program started on the second console
 * waits for its own keys and does not take somebody else's.
 * Alt+F1..F4 switches the picture.
 *
 * The interrupt only puts the character into the queue: inside its
 * handler there is nothing to print and nothing to wait for.
 */

#include <stdint.h>
#include "keyboard64.h"
#include "task64.h"
#include "../kernel/include/kbdmap.h"
#include "../kernel/include/io.h"
#include "../kernel/include/isr.h"
#include "../kernel/include/pic.h"
#include "../kernel/include/pit.h"
#include "../kernel/include/vga.h"
#include "../kernel/include/suspend.h"
#include "signal64.h"

#define KBD_DATA_PORT 0x60
#define KBD_BUF_SIZE  128

/* One queue per console. Who gets Ctrl+C is a matter of the console
   too: the shell sets that for the time it waits for its child -
   outside that time there is nobody to interrupt. */
struct queue {
    char buf[KBD_BUF_SIZE];
    uint32_t head, tail;
    int intr_target;
};
static struct queue queues[CONSOLE_COUNT];
static int queues_ready;

static struct queue *console(int n)
{
    if (!queues_ready) {              /* -1 instead of zero for the Ctrl+C target */
        for (int i = 0; i < CONSOLE_COUNT; i++)
            queues[i].intr_target = -1;
        queues_ready = 1;
    }
    if (n < 0 || n >= CONSOLE_COUNT)
        n = 0;
    return &queues[n];
}

/* The desktop runs in graphics mode, where a text console makes no
   sense - so it intercepts all keys before they reach the queue the
   shell reads from. */
static void (*override)(char c);
static void (*fkey_override)(int fkey);
static void (*raw_handler)(int usage, int down);

static volatile uint32_t pressed_at;       /* pit_ticks(); 0 = never */

/* Every key of every keyboard passes here */
static void key_moved(int usage, int down)
{
    if (down && usage < 0xE0)
        pressed_at = pit_ticks() | 1;     /* never the "never" */
    if (raw_handler)
        raw_handler(usage, down);
}

void keyboard64_set_raw_handler(void (*handler)(int usage, int down))
{
    raw_handler = handler;
}

void keyboard64_set_override(void (*handler)(char c))
{
    override = handler;
}

void keyboard64_set_fkey_override(void (*handler)(int fkey))
{
    fkey_override = handler;
}

/* The Ctrl+C target is set by the shell of the console it types on
   itself */
void keyboard64_set_intr_target(int id)
{
    console(task64_vc())->intr_target = id;
}

/* Delivering a finished character. Called from the keyboard interrupt
   and from the USB keyboard thread - the character's path is the same
   in both cases. */
/* Into the queue of the console being looked at - which is where a
   key goes when nobody has taken the keyboard over. */
static void to_console(char c)
{
    struct queue *k = console(console_active());

    /* Ctrl+C is not a character to be read but a request to interrupt
       the program holding the console */
    if (c == KEY_INTR) {
        /* Not to the shell that is waiting, but to whatever is really
           running at the end of the chain */
        if (k->intr_target >= 0)
            task64_signal(task64_foreground(k->intr_target), SIGINT);
        return;
    }

    /* A line typed at a console has its cursor at its end: there is
       nothing after it to delete. And what reads such a line takes 0x7F
       for a terminal's Backspace, which this key is not. The sound's
       key is the desktop's alone. */
    if (c == KEY_DELETE || c == KEY_MUTE)
        return;

    if (k->head - k->tail < KBD_BUF_SIZE)
        k->buf[k->head++ & (KBD_BUF_SIZE - 1)] = c;
}

/* The same road, opened to whoever took the keyboard over: the desktop
   hands back the keys no window wants (keyboard_console_handler() gives
   this out), so that the kernel's shell can still be typed at from a
   screen full of windows. */
void keyboard64_to_console(char c)
{
    to_console(c);
}

static void dorecz(char c)
{
    if (override) {                      /* the desktop takes everything */
        override(c);
        return;
    }
    to_console(c);
}

/* Switching the picture to another console. The desktop holds the
   whole screen, so with it there is nothing to switch. */
static void switch_to(int vc)
{
    if (override)
        return;
    console_switch(vc);
}

/* Alt and a function key, counted from zero. In graphics mode there are
   no consoles to switch between, so Alt+F4 and its neighbours go where
   the keys go: to whoever took the keyboard over. */
static void alt_fkey(int fkey)
{
    if (override && fkey_override)
        fkey_override(fkey);
    else if (fkey >= 0 && fkey < CONSOLE_COUNT)
        switch_to(fkey);
}

static void keyboard_irq(struct regs *r)
{
    (void)r;

    char c = 0;
    int fkey = -1;
    uint8_t sc = inb(KBD_DATA_PORT);
    /* The key first and its character after, the order a USB keyboard
       and every window system give them in */
    int down;
    int usage = kbdmap_usage(sc, &down);
    if (usage)
        key_moved(usage, down);
    int co = kbdmap_feed(sc, &c, &fkey);

    /* The machine is asleep: a key can wake it (pressed_at), or was
       pressed by the lid, and in neither case was it meant for whoever
       reads the keyboard - who would find it there on waking */
    if (suspend_asleep())
        return;
    if (co == KBD_FKEY) {
        alt_fkey(fkey);
        return;
    }
    if (co != KBD_CHAR)
        return;

    dorecz(c);
    while (kbdmap_more(&c))             /* a letter of two bytes */
        dorecz(c);
}

/* A character from a source other than PS/2 (a USB keyboard). Called
   from a thread, so we close the critical section ourselves. */
void keyboard64_inject(char c)
{
    irqflags_t flags = irq_save();
    if (!suspend_asleep())
        dorecz(c);
    irq_restore(flags);
}

void keyboard64_raw(int usage, int down)
{
    irqflags_t flags = irq_save();
    key_moved(usage, down);
    irq_restore(flags);
}

uint32_t keyboard64_quiet_ms(void)
{
    uint32_t ticks = pit_ticks() - pressed_at;
    /* never pressed, or so long ago that it wrapped: long ago */
    if (!pressed_at || ticks > 100000)
        ticks = 100000;
    return ticks * 10;
}

void keyboard64_inject_fkey(int fkey)
{
    irqflags_t flags = irq_save();
    if (!suspend_asleep())
        alt_fkey(fkey);
    irq_restore(flags);
}

/* Waits for a key. We poll with sleeping instead of blocking the task:
   with a single reader the difference is invisible and there is half
   as much code - waking from an interrupt will come along with the
   second reader. */
char keyboard64_getchar(void)
{
    for (;;) {
        irqflags_t flags = irq_save();
        struct queue *k = console(task64_vc());
        if (k->tail != k->head) {
            char c = k->buf[k->tail++ & (KBD_BUF_SIZE - 1)];
            irq_restore(flags);
            return c;
        }
        irq_restore(flags);
        task64_sleep(10);
    }
}

/* A read for a program in ring 3.
 *
 * It blocks until the first character, then hands over everything that
 * managed to accumulate - like every sensible input: we wait for
 * anything at all, not for a full buffer.
 *
 * A signal interrupts the wait and returns an error. Without that
 * Ctrl+C would have no way of reaching a program that is waiting for a
 * key - and that is exactly the program that needs Ctrl+C most
 * often. */
int keyboard64_read(char *out, uint32_t len)
{
    if (!len)
        return 0;

    for (;;) {
        irqflags_t flags = irq_save();
        /* A program reads from ITS OWN console, not from the one we happen
           to be looking at - otherwise switching the screen would
           redirect the keyboard in the middle of somebody's read */
        struct queue *k = console(task64_vc());
        uint32_t got = 0;
        while (k->tail != k->head && got < len)
            out[got++] = k->buf[k->tail++ & (KBD_BUF_SIZE - 1)];
        irq_restore(flags);

        if (got)
            return (int)got;
        if (task64_signal_pending())
            return -1;
        task64_sleep(10);
    }
}

int keyboard64_pending(void)
{
    struct queue *k = console(task64_vc());
    return k->tail != k->head;
}

void keyboard64_init(void)
{
    irq_install_handler(1, keyboard_irq);
    pic_unmask(1);
}
