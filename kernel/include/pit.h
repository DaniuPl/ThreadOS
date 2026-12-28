#ifndef THREADOS_PIT_H
#define THREADOS_PIT_H

#include <stdint.h>

/* Programs the PIT to a given frequency and unmasks IRQ0 */
void pit_init(uint32_t frequency_hz);

/* Number of ticks since startup (at 100 Hz: 1 tick = 10 ms) */
uint32_t pit_ticks(void);

/* An interrupt for every n ticks instead of every one, for a machine
   that is asleep (kernel/suspend.c); n up to 5, 1 = as usual. The time
   is counted the same. */
void pit_stretch(uint32_t n);

#endif
