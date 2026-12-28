/* Asleep: what a laptop is with its lid closed
 *
 * Not ACPI's S3, on purpose. There the firmware takes the power from
 * everything but the memory, and afterwards every driver has to bring
 * its device up again from nothing. The screen is the one that cannot
 * be: the firmware lit it at the start, before this system ran, and
 * there is no driver here that could do it a second time. The machine
 * would come back, and nobody would see it.
 *
 * So the machine stays on and is given nothing to do, as Linux does it
 * on laptops that have no S3 any more ("suspend to idle"):
 *
 *   programs stop where they would go back to ring 3 (task64_freeze) -
 *   there, because a program stopped in the middle of the kernel could
 *   be holding a lock that the disk or the desktop waits for
 *
 *   the screen is black and its light is out, where the light is ours,
 *   and the sound card stands still
 *
 *   the timers come a fifth as often, and a core with nothing to do is
 *   left in the deepest state it has rather than the lightest
 *
 * The kernel's own threads go on, at that slower pace: the network is
 * still there when the lid opens. It takes more from the battery than
 * S3 would, and that is the price.
 */

#include "include/suspend.h"
#include "include/backlight.h"
#include "include/hda.h"
#include "include/pit.h"
#include "../kernel64/task64.h"

#define NO_MWAIT 0xFFFFFFFFu

static volatile int asleep;
static volatile int asked;
static uint32_t depth = NO_MWAIT;
static int looked;

static void cpuid(uint32_t leaf, uint32_t *a, uint32_t *b, uint32_t *c,
                  uint32_t *d)
{
    __asm__ volatile("cpuid" : "=a"(*a), "=b"(*b), "=c"(*c), "=d"(*d)
                     : "a"(leaf), "c"(0));
}

/* HLT leaves a core in the lightest state there is. MWAIT can ask for a
   deeper one - where the core's own timer goes on in it (ARAT: the other
   cores have no other to wake them) and so does the counter of cycles,
   which drivers measure short times with. On anything but Intel's
   processors the deeper states are not MWAIT's to ask for. */
static void find_depth(void)
{
    uint32_t a, b, c, d, last;
    looked = 1;
    cpuid(0, &last, &b, &c, &d);
    if (b != 0x756E6547 || last < 6)         /* "Genu"ineIntel */
        return;
    cpuid(1, &a, &b, &c, &d);
    if (!(c & (1u << 3)))                    /* MONITOR and MWAIT */
        return;
    cpuid(6, &a, &b, &c, &d);
    if (!(a & (1u << 2)))                    /* ARAT */
        return;
    cpuid(0x80000000u, &last, &b, &c, &d);
    if (last < 0x80000007u)
        return;
    cpuid(0x80000007u, &a, &b, &c, &d);
    if (!(d & (1u << 8)))                    /* the counter never stops */
        return;
    cpuid(5, &a, &b, &c, &d);
    depth = suspend_depth(d);
}

int suspend_asleep(void)
{
    return asleep;
}

void suspend_ask(void)
{
    asked = 1;
}

int suspend_asked(void)
{
    int was = asked;
    asked = 0;
    return was;
}

void suspend_enter(void)
{
    if (!looked)
        find_depth();
    /* The desktop sees this at its next frame, and the frame it draws is
       a black one. The light goes out here as well: there may be no
       desktop. */
    asleep = 1;
    backlight_dark(1);
    task64_freeze(1);
    hda_pause(1);
    pit_stretch(SUSPEND_STRETCH);
}

void suspend_leave(void)
{
    pit_stretch(1);
    asleep = 0;
    hda_pause(0);
    task64_freeze(0);
    backlight_dark(0);
}

void suspend_rest(void)
{
    static volatile uint64_t line __attribute__((aligned(64)));

    if (!asleep || depth == NO_MWAIT) {
        __asm__ volatile("hlt");
        return;
    }
    /* MWAIT waits for a line of memory to be written or an interrupt,
       and it is the interrupt that is meant: nobody writes this line */
    __asm__ volatile("monitor" : : "a"(&line), "c"(0), "d"(0));
    if (asleep)
        __asm__ volatile("mwait" : : "a"(depth), "c"(0));
}
