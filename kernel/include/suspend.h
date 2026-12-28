#ifndef THREADOS_SUSPEND_H
#define THREADOS_SUSPEND_H

#include <stdint.h>

/* Asleep (kernel/suspend.c): no program runs, the screen has no light
   and the processor is left alone as much as it can be. When, and until
   when, is decided by the power thread (kernel/power.c). */

/* The timers come this many times less often while asleep; a tick of
   pit_ticks() stays ten milliseconds */
#define SUSPEND_STRETCH 5

/* 1 from falling asleep until awake again */
int suspend_asleep(void);

/* Somebody asks for it: the shell's 'suspend', a key with a moon on it.
   Done by the power thread a moment later. */
void suspend_ask(void);
/* ... which hears of it here, once */
int suspend_asked(void);

void suspend_enter(void);
void suspend_leave(void);

/* What a core with nothing to do does, until the next interrupt */
void suspend_rest(void);

/* The deepest state to leave a core in while asleep, as MWAIT is told
   it, out of what CPUID says there is (leaf 5, EDX: four bits for every
   state, how many kinds of it). None past the third, which is where a
   core has no power any more on Intel's laptops: the deeper ones are
   about the rest of the chip, which is awake here anyway, and have a
   history of processors that did not come back. On the small ones
   (Atom) the third does not exist and the same history begins right
   after it, so those stay in the first. */
static inline uint32_t suspend_depth(uint32_t states)
{
    for (uint32_t n = 3; n > 1; n--)
        if (states >> (4 * n) & 15)
            return (n - 1) << 4;
    return 0;
}

#endif
