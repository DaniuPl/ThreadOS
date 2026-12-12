/* A sleeping kernel lock (kernel/include/kmutex.h)
 *
 * The waiters are a list of records on their own stacks: a task asleep
 * in kmutex_lock keeps its frame, so nothing has to be allocated and
 * nothing can run out. The guard spinlock covers the fields and the
 * list for a few instructions at a time, with interrupts off so a
 * holder of the guard is never preempted and nobody spins on it long.
 *
 * A lost wake-up is the one thing to get right. A sleeper looks at the
 * lock and marks itself about to sleep (task64_block_prepare) under the
 * guard; whoever lets go changes the lock and picks the task to wake
 * under the same guard, and wakes it after - and a wake that comes
 * between the sleeper letting go of the guard and its sleep turns the
 * sleep into a mere yield (task64_block), after which the sleeper looks
 * again.
 */

#include <stdint.h>
#include "task64.h"
#include "../kernel/include/kmutex.h"
#include "../kernel/include/printk.h"
#include "../kernel/include/tlb.h"

struct kwaiter {
    struct task64 *task;
    struct kwaiter *next;
    volatile int granted;        /* handed over: the owner is this task */
};

/* Before the scheduler there is no task to name as the holder, and no
   second one to wait - one start-up thread does it all */
static int boot_holder;

static void *me(void)
{
    struct task64 *t = task64_self();
    return t ? (void *)t : (void *)&boot_holder;
}

/* How long a task that finds the lock taken keeps trying before it
   goes to sleep, in time stamp counts (some tens of microseconds). A
   file system call that finds its blocks in memory is over sooner
   than a sleeping task can be woken: a core with nothing else to run
   stands on hlt and hears of the wake-up only at its next tick, ten
   milliseconds away. A holder that stays longer (a disk read, a
   sync's batch) is waited for asleep. */
#define SPIN_COUNTS 150000

static inline uint64_t counts(void)
{
    uint32_t lo, hi;
    __asm__ volatile("rdtsc" : "=a"(lo), "=d"(hi));
    return ((uint64_t)hi << 32) | lo;
}

/* Free, and not promised to a sleeper: ours. Under the guard. */
static int take(struct kmutex *m, void *self)
{
    if (m->owner || m->handoff)
        return 0;
    m->owner = self;
    m->depth = 1;
    return 1;
}

/* Free, and promised to nobody or to us: ours, and the record leaves
   the line. Under the guard. */
static int claim(struct kmutex *m, struct kwaiter *w, void *self)
{
    if (m->owner || (m->handoff && m->head != w))
        return 0;
    struct kwaiter **at = &m->head, *prev = 0;
    while (*at != w) {
        prev = *at;
        at = &(*at)->next;
    }
    *at = w->next;
    if (m->tail == w)
        m->tail = prev;
    m->handoff = 0;
    m->owner = self;
    m->depth = 1;
    return 1;
}

/* Gives it to the first sleeper, under the guard; the task to wake */
static struct task64 *hand_over(struct kmutex *m)
{
    struct kwaiter *w = m->head;
    m->head = w->next;
    if (!m->head)
        m->tail = 0;
    m->owner = w->task ? (void *)w->task : (void *)&boot_holder;
    m->depth = 1;
    m->handoff = 0;
    struct task64 *t = w->task;
    /* the sleeper may return the moment it sees this - and its record
       goes with its stack frame: nothing of 'w' after it */
    w->granted = 1;
    return t;
}

/* Tries for a while with the processor, as a running task can; 1 when
   it is ours. A task in the line ('w') also watches for being handed
   it. */
static int spin(struct kmutex *m, struct kwaiter *w, void *self)
{
    uint64_t until = counts() + SPIN_COUNTS;
    do {
        /* spinning with interrupts off - a system call comes so - a
           core still answers a changed mapping (kernel/biglock.c says
           why) */
        tlb_service();
        __asm__ volatile("pause" ::: "memory");
        if (w && w->granted)
            return 1;
        if (!m->owner && (!m->handoff || (w && m->head == w))) {
            irqflags_t flags = spin_lock_irq(&m->guard);
            int got = w ? w->granted || claim(m, w, self) : take(m, self);
            spin_unlock_irq(&m->guard, flags);
            if (got)
                return 1;
        }
    } while (counts() < until);
    return 0;
}

void kmutex_lock(struct kmutex *m)
{
    void *self = me();
    irqflags_t flags = spin_lock_irq(&m->guard);
    if (m->owner == self) {
        m->depth++;
        int first = !m->reported;
        m->reported = 1;
        spin_unlock_irq(&m->guard, flags);
        if (first)
            printk("[ !! ] kmutex %s taken again by its holder\n",
                   m->name ? m->name : "?");
        return;
    }
    int got = take(m, self);
    spin_unlock_irq(&m->guard, flags);
    if (got || spin(m, 0, self))
        return;

    struct kwaiter w = { task64_self(), 0, 0 };
    flags = spin_lock_irq(&m->guard);
    if (take(m, self)) {
        spin_unlock_irq(&m->guard, flags);
        return;
    }
    if (m->tail)
        m->tail->next = &w;
    else
        m->head = &w;
    m->tail = &w;
    m->waits++;
    for (;;) {
        if (w.granted || claim(m, &w, self))
            break;
        /* no task yet (a sleeper before the scheduler cannot happen,
           but if it did, spinning is all it could do) */
        if (w.task)
            task64_block_prepare();
        spin_unlock_irq(&m->guard, flags);
        if (w.task)
            task64_block(0);
        else
            __asm__ volatile("pause" ::: "memory");

        /* Running again, woken to try. A task that kept running took
           it meanwhile, as like as not: the first in line asks for it
           to be handed over and tries with the processor - a short
           holder gives it to us in a moment, while we are still here
           to take it. */
        flags = spin_lock_irq(&m->guard);
        if (w.granted || claim(m, &w, self))
            break;
        if (m->head == &w)
            m->handoff = 1;
        spin_unlock_irq(&m->guard, flags);
        if (spin(m, &w, self))
            return;
        flags = spin_lock_irq(&m->guard);
    }
    spin_unlock_irq(&m->guard, flags);
}

void kmutex_unlock(struct kmutex *m)
{
    irqflags_t flags = spin_lock_irq(&m->guard);
    if (m->depth > 1) {
        m->depth--;
        spin_unlock_irq(&m->guard, flags);
        return;
    }
    struct task64 *wake = 0;
    if (m->head && m->handoff) {
        wake = hand_over(m);
    } else {
        /* free for whoever comes first - the first sleeper too, woken
           here, and still first in the line */
        m->owner = 0;
        m->depth = 0;
        if (m->head)
            wake = m->head->task;
    }
    spin_unlock_irq(&m->guard, flags);
    if (wake)
        task64_wake(wake);
}

int kmutex_waited_for(struct kmutex *m)
{
    return m->head != 0;
}

void kmutex_yield(struct kmutex *m)
{
    irqflags_t flags = spin_lock_irq(&m->guard);
    if (!m->head || m->depth > 1) {
        spin_unlock_irq(&m->guard, flags);
        return;
    }
    /* let go the usual way and the holder, running, would take it
       straight back */
    struct task64 *wake = hand_over(m);
    spin_unlock_irq(&m->guard, flags);
    if (wake)
        task64_wake(wake);
    kmutex_lock(m);
}

int kmutex_mine(struct kmutex *m)
{
    return m->owner == me();
}
