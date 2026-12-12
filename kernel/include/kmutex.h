#ifndef THREADOS_KMUTEX_H
#define THREADOS_KMUTEX_H

/* A sleeping lock for kernel code that holds it a long time
 *
 * A spinlock is right for a few instructions: whoever waits for it
 * waits with the processor. A file system call that reads a disk is
 * milliseconds, a sync is seconds, and a core spinning through them
 * does nothing else - and the old way, interrupts off around the whole
 * call so nothing could step in, stopped the keyboard, the network and
 * the scheduler with it. A task that finds this lock taken tries for
 * a few tens of microseconds - a call that finds its blocks in memory
 * is over by then - and then goes to sleep, and the core runs somebody
 * else. Letting go wakes the first sleeper, which then takes the lock
 * like anybody else: handed straight to a task still asleep, the lock
 * would belong to somebody who runs at its core's next timer tick, and
 * every task running meanwhile would wait for that too. A sleeper that
 * found the lock taken again on waking is handed it outright the next
 * time, so nobody waits for ever.
 *
 * Sleeping gives the big kernel lock up (the context switch does), so
 * a task that waits here while holding it does not hold up the rest of
 * the kernel. Interrupt handlers never take it: they cannot sleep.
 *
 * It is not meant to be taken twice by its holder. A task that does is
 * a bug, which is reported once on the console ("kmutex ... taken
 * again") and then let through, counted, rather than hanging the
 * machine on itself.
 */

#include <stdint.h>
#include "spinlock.h"

struct kwaiter;

struct kmutex {
    struct spinlock guard;       /* the fields below, for a moment */
    const char *name;            /* for the report */
    void *owner;                 /* the task holding it, 0 when free */
    uint32_t depth;              /* > 1 only after a bug */
    struct kwaiter *head, *tail; /* the tasks waiting, oldest first */
    uint32_t waits;              /* times somebody had to wait */
    int reported;
    int handoff;                 /* the next to let go gives it to the first sleeper */
};

#define KMUTEX_INIT(n) { SPINLOCK_FREE, (n), 0, 0, 0, 0, 0, 0, 0 }

void kmutex_lock(struct kmutex *m);
void kmutex_unlock(struct kmutex *m);

/* Whether somebody is waiting for it - a holder in the middle of long
   work asks between its steps */
int kmutex_waited_for(struct kmutex *m);

/* The holder steps aside for whoever waits - hands it to the first of
   them - and takes it back after them; without anyone waiting, nothing
   happens */
void kmutex_yield(struct kmutex *m);

/* Whether the calling task holds it */
int kmutex_mine(struct kmutex *m);

#endif
