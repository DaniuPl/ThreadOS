#ifndef THREADOS_BOOTSPLASH_H
#define THREADOS_BOOTSPLASH_H

#include <stdint.h>

void boot_splash_start(int requested);
void boot_splash_update(int progress, const char *status);

/* What the step is doing now, for the stalled-start report: a string
   that lives for good (a literal) */
void boot_splash_note(const char *what);

/* A step that takes minutes, 'done' of 'total' through it: a line under
   the bar says 'what' and the percentage, and the stall count starts
   again ('what' lives for good, a literal) */
void boot_splash_progress(const char *what, uint32_t done, uint32_t total);

/* The screen has been taken by the desktop: the start is over */
void boot_splash_end(void);

/* The timer's once-a-second call. 1 = the start had stood still too
   long and the console has just been put back on the screen with the
   step named; the caller adds what only it knows (where the boot
   thread is). */
int boot_splash_second(void);

#endif
