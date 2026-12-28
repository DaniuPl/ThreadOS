/* Kernel threads in long mode
 *
 * The list is circular, and every core has an idle task that never
 * sleeps. Thanks to that the scheduler always has somebody to pick and
 * need not know the case "nobody is ready". (The main thread, the one
 * that came straight from the boot, goes to sleep for good once the
 * boot is over - see the end of kmain64.c.)
 *
 * Finished threads stay on the list as zombies and disappear at the
 * next switch - we never clean up the one on whose stack we are
 * standing.
 */

#include <stddef.h>
#include <stdint.h>
#include "task64.h"
#include "../kernel/include/signal.h"
#include "signal64.h"
#include "paging64.h"
#include "syscall64.h"
#include "elf64.h"
#include "fpu64.h"
#include "../kernel/include/fs.h"
#include "../kernel/include/user.h"
#include "pipe64.h"
#include "../kernel/include/ipc.h"
#include "proc64.h"
#include "../kernel/include/spinlock.h"
#include "../kernel/include/smp.h"
#include "../kernel/include/biglock.h"
#include "../kernel/include/heap.h"
#include "../kernel/include/pmm.h"
#include "../kernel/include/pit.h"
#include "../kernel/include/printk.h"
#include "../kernel/include/isr.h"
#include "../kernel/include/task.h"
#include "../kernel/include/string.h"
#include "../kernel/include/io.h"
#include "../kernel/include/hda.h"
#include "../kernel/include/sound.h"
#include "../kernel/include/uvc.h"
#include "../kernel/include/suspend.h"
#include "futex64.h"

#define STACK_SIZE 16384

/* switch_to's "sleep, unless task64_wake came first" */
#define SWITCH_BLOCK 100
/* ... and "sleep, if the programs are stopped" */
#define SWITCH_FREEZE 101
#define NAME_MAX   16

/* Open file descriptors.
 *
 * The first three numbers are taken from the outset and refer to no
 * file: zero is the keyboard, one is the console, two is left for
 * errors. The rest are files on disk - each with its own position in
 * the file, because two processes may read the same file at different
 * paces. */
/* 256: a program in several processes (WebKit's) holds sockets,
   shared memory and fonts open besides its files, and 32 was a number
   from when a program opened a file or two */
#define FD_MAX   256
#define FD_FIRST 3

/* The kinds live in the header - programs and syscalls know about them
   too, and so does struct fd_entry, which kernel/ipc.c carries between
   processes. A free number 0, 1 or 2 means "the default input and
   output": the keyboard and the console. Only a redirection puts
   something else there. */

/* The table lives apart from the task because threads share it: a file
   one thread opens is there for the others, as a C program expects, and
   a pipe end counts once for the process, not once per thread holding a
   copy. The last task to let go of it closes what is left. */
struct fd_table {
    int refs;
    struct fd_entry fds[FD_MAX];
};

enum task_state { TASK_READY, TASK_RUNNING, TASK_SLEEPING, TASK_ZOMBIE };

struct task64 {
    uint64_t rsp;                /* the top of the stack while the thread is not running */
    void *stack;                 /* NULL for the main thread - its stack comes from the boot */
    void (*entry)(void *);
    void *arg;
    enum task_state state;
    uint32_t wake_at;
    int iced;                    /* stopped by task64_freeze */
    uint64_t space;              /* its own address space (0 = the kernel's) */
    uint64_t kstack_top;         /* the kernel stack for entries from ring 3 */
    int id;
    int parent;                  /* who created it - for waiting on its end */
    /* Signals, as bits - signal n is bit n-1: those sent to this thread
       and not yet delivered, those it holds back (sigprocmask), and
       while it waits in sigsuspend, the mask it had before. Who sent
       each and how is what its handler's siginfo_t says. */
    volatile uint64_t sig_pending;
    uint64_t sig_blocked;
    uint64_t sig_saved;
    int sig_suspended;
    int32_t sig_from[64];        /* the sender's program (0: the kernel) */
    int16_t sig_code[64];        /* SI_USER, SI_TKILL, SI_KERNEL */
    int sig_fault;               /* a fault of its own, as a signal: which */
    uint64_t sig_fault_addr;     /* ... and where (siginfo_t's si_addr) */
    uint64_t sig_handler;        /* the program's handler (0 = kill) */
    uint64_t sig_restorer;       /* the return from the handler into the kernel */
    struct fd_entry *fds;        /* = table->fds */
    struct fd_table *table;
    void *fpu;                   /* the floating-point register state */
    uint64_t fsbase;             /* the FS segment base: a C library's thread pointer */
    uint64_t brk_base;           /* the start of the heap (past the program image) */
    uint64_t brk;                /* how far the program has asked for it */
    uint64_t mmap;               /* the next free address for mappings */
    uint64_t exec;               /* ... and for executable ones */
    struct file_map {
        uint64_t start, end;  /* the address range (0 = a free entry) */
        uint32_t size;        /* how many bytes the file itself has */
        uint32_t nblocks_of;
        uint32_t *blocks;         /* the TFS block numbers, in order */
        int file_slot;             /* inode whose permissions guard writeback */
        uint32_t write;          /* 1 = changes go back to the file */
    } maps[MMAP_FILES];
    int cwd;                     /* the working directory (an inode, FS_ROOT = /) */
    int vc;                      /* the virtual console it writes to */
    /* What this task may do: USER_ADMIN or USER_PLAIN. A child gets
       what its parent had - the level travels with the process. */
    int level;
    int uid;
    /* The bits a file or directory it makes is born without (umask(2)),
       handed to its children; and why its last file system call failed,
       for the C library's errno */
    int umask;
    int fserr;
    /* The file system's own note of why the call in progress failed,
       read back by its caller (kernel/fs.c): one per task, as two
       cores make file system calls at once */
    int fs_note;
    /* Where this task may be run.
       'anycore' = 1 means any core may take it. The default is zero
       and that is how it should be: a task reaching for the disk, the
       network or anything else written for a single core stays where
       it was. 'idle_for_core' >= 0 means this is THIS core's idle
       task - it stands on that core's stack and nobody else runs it. */
    int anycore;
    /* 'nolock' = 1 means the thread does not take the big kernel lock:
       whoever asked for it took on the promise that the thread touches
       only things that survive two cores at once. A ring 3 process
       does NOT have this - its kernel side is ordinary kernel code and
       is to be protected like any other. */
    int nolock;
    int idle_for_core;
    /* Timer ticks it was found running on (how much of the processor
       it has had), and bytes through its sockets: what Monitor shows */
    uint64_t cpu_ticks;
    uint64_t net_bytes;
    char name[NAME_MAX];
    /* Threads of one program form a group named after its first task.
       tgid == id is that first task: the one its parent waits for. */
    int tgid;
    /* Where to write zero, and whom to wake, when this thread ends: a C
       library's way of learning that a thread is really gone (Linux's
       clear_child_tid). 0 = nowhere. */
    uint64_t clear_tid;
    /* A thread a C library made (SYS64_CLONE). Its library joins it
       through clear_tid, so it is nobody's child: it leaves no exit
       record and wait() does not see it. A thread made by SYS64_THREAD
       is still waited for like a child, as the programs written for
       that call expect. */
    int lib_thread;
    /* Another thread ended the group (ENDED_BY_EXIT, ENDED_BY_EXEC):
       on the way out, die with this code rather than as killed */
    int group_exit;
    int group_code;
    /* ENDED_BY_EXEC: the thread the program goes on in, which takes
       over what this one forked */
    int heir;
    /* Set by task64_wake. A task about to block looks at it under the
       task list lock, so a wake that came just before the sleep is not
       lost. */
    int woken;
    void *raw;                   /* what kmalloc gave, before aligning */
    struct task64 *next;
};

/* Why another thread ended this one (group_exit) */
#define ENDED_BY_EXIT 1      /* exit() in another: end with its code */
#define ENDED_BY_EXEC 2      /* exec in another: the program goes on there */

extern void context_switch64(uint64_t *old_rsp, uint64_t new_rsp);

/* A signal waits for this task that it does not hold back */
static int deliverable(const struct task64 *t)
{
    return (t->sig_pending & ~t->sig_blocked) != 0;
}

/* --- What belongs to a core ------------------------------------------
 *
 * Through this kernel's whole history the current task was ONE global
 * variable - and that is exactly why more than one core had no way to
 * run tasks. Now there are as many of them as there are cores, and
 * which one is mine the processor says itself (the number in its local
 * APIC).
 */
/* A task structure gets a cache line to itself: its first words - the
   stack pointer and the state - are written on every context switch,
   by whichever core is running it, and two structures sharing a line
   means two cores writing into one line - a slowdown that came and
   went with unrelated edits, as the structures moved about. */
#define MSR_FS_BASE 0xC0000100

static void write_fsbase(uint64_t v)
{
    __asm__ volatile("wrmsr" : : "c"(MSR_FS_BASE), "a"((uint32_t)v),
                     "d"((uint32_t)(v >> 32)));
}

static struct task64 *task_alloc(void)
{
    char *raw = kmalloc(sizeof(struct task64) + 64);
    if (!raw)
        return (struct task64 *)0;
    uintptr_t at = ((uintptr_t)raw + 63) & ~(uintptr_t)63;
    struct task64 *t = (struct task64 *)at;
    memset(t, 0, sizeof(*t));        /* a field nobody set is a zero, not junk */
    t->raw = raw;
    return t;
}

static void task_free(struct task64 *t)
{
    if (t)
        kfree(t->raw);
}

/* A task's own, empty descriptor table */
static int table_new(struct task64 *t)
{
    struct fd_table *ft = kmalloc(sizeof(*ft));
    if (!ft)
        return -1;
    ft->refs = 1;
    for (int i = 0; i < FD_MAX; i++)
        ft->fds[i].kind = FDK_FREE;
    t->table = ft;
    t->fds = ft->fds;
    return 0;
}

/* One cache line per core.
 *
 * These two pointers are written on every context switch, by the core
 * they belong to. Four cores' worth of them side by side is four cores
 * writing into ONE cache line - and then the line spends its time
 * travelling between them instead of the cores doing work. It cost
 * about ten times the running time of four kernel threads, and which
 * way it fell depended on where the line boundary happened to land,
 * so unrelated code growing elsewhere in the kernel would make the
 * machine slow or fast. Sixty-four bytes per core is the cheapest
 * thing this kernel buys. */
#define CACHELINE 64
struct core {
    struct task64 *running;
    struct task64 *idle;
    /* Timer ticks this core has taken, and in how many of them it had
       something other than its idle thread to run: written by this
       core alone, so they share its line */
    uint64_t ticks, busy;
    char pad[CACHELINE - 2 * sizeof(struct task64 *) - 2 * sizeof(uint64_t)];
} __attribute__((aligned(CACHELINE)));
static struct core cores[SMP_CORES];

/* The task running on this core, read with interrupts off. Code that
   runs with them on and without the big lock - a file system call gone
   from under it (kernel/fs.c) - is preempted and moved to another core
   like any program; moved between finding its core and reading that
   core's task, it would take whoever runs there now for itself. */
static inline struct task64 *running_here(void)
{
    irqflags_t flags = irq_save();
    struct task64 *t = cores[smp_core()].running;
    irq_restore(flags);
    return t;
}

#define current   (running_here())
#define idle_task (cores[smp_core()].idle)

/* The task list is one for the whole machine, so the lock is one too.
   It is held ACROSS a context switch and released by whoever arrives
   on the other side - only then is the previous task's stack really
   free. */
/* And the lock on a line of its own, for the same reason. */
static struct spinlock lock __attribute__((aligned(CACHELINE)))
    = SPINLOCK_FREE;

/* The machine is asleep and no program goes back to ring 3 (changed
   under the lock) */
static volatile int frozen;

static int next_id;
static int scheduler_up;

static void set_name(struct task64 *t, const char *name)
{
    int i = 0;
    for (; name[i] && i < NAME_MAX - 1; i++)
        t->name[i] = name[i];
    t->name[i] = '\0';
}

static void apply_context(struct task64 *t, int nr);

/* The first code of every new thread - context_switch64 "returns" here */
static void trampoline(void)
{
    /* The task list lock is still held by whoever switched us in here -
       and it is up to us to release it. A new task does not return
       from a context switch the way all the others do, so it has to do
       the same thing here. */
    spin_unlock(&lock);
    /* A new task starts in kernel code, so it takes the big lock.
     *
     * The only one that does not is a task any core may run - because
     * whoever asked for it has already taken on that its thread
     * touches only things that survive two cores at once. */
    if (!current->nolock)
        biglock_enter();
    /* The context loaded again, now that it is final. A task is ready
     * to run from the moment task64_create links it in, and its creator
     * goes on setting it up after that: a thread's address space
     * (task64_create_thread) and thread pointer (task64_thread_setup),
     * a forked child's thread pointer (task64_inherit_brk). It does
     * that under the big lock, which is ours only now - but a core
     * looking for work meanwhile (one yielding in a loop finds it at
     * once) switched us in with what the task had then. The thread
     * pointer was zero: the thread went to ring 3 without one and died
     * at its first errno. */
    write_fsbase(current->fsbase);
    apply_context(current, smp_core());
    __asm__ volatile("sti");
    current->entry(current->arg);
    task64_exit();
}

/* The idle thread: it does nothing and never sleeps.
 *
 * It exists so that the scheduler always has somebody to pick. Without
 * it the scheduler would have to handle the case "nobody is ready" -
 * and the only thing it could do then would be to wait for an
 * interrupt inside its own call. Had that call come from the timer
 * interrupt handler, the next tick would step into it, and so on
 * without end. */
static void idle_loop(void *arg)
{
    (void)arg;
    for (;;)
        suspend_rest();
}

/* The thread kmain64 runs in. It never leaves the stack boot64.S gave
   it, and never ends. */
static struct task64 *boot_task;
extern char stack_top[];
extern char _kernel_start[], _text_end[];
#define BOOT_STACK_BYTES 16384          /* boot64.S */

void task_report_boot(const struct regs *r)
{
    uint64_t hi = (uint64_t)(uintptr_t)stack_top;
    uint64_t lo = hi - BOOT_STACK_BYTES;
    uint64_t sp;
    /* The timer came in on the boot thread's own stack: it was running,
       so whatever holds it up, it is busy at it - a loop waiting for a
       device. Otherwise it is switched out, waiting to be woken, and
       its saved stack starts at the switch. */
    if (r && r->rsp >= lo && r->rsp < hi) {
        sp = r->rsp;
        printk("[boot] The boot thread is running, at %x. Calls:",
               (uint32_t)r->rip);
    } else if (boot_task && boot_task->rsp >= lo && boot_task->rsp < hi) {
        sp = boot_task->rsp;
        printk("[boot] The boot thread is waiting. Calls:");
    } else {
        printk("[boot] The boot thread's stack is out of sight\n");
        return;
    }
    /* No frame pointers: every word on the stack that points into the
       kernel's code is taken for a return address. A stale one may come
       along; the innermost ones are the calls it is in. */
    int n = 0;
    for (uint64_t a = sp & ~7ull; a + 8 <= hi && n < 12; a += 8) {
        uint64_t v = *(const uint64_t *)(uintptr_t)a;
        if (v > (uint64_t)(uintptr_t)_kernel_start &&
            v < (uint64_t)(uintptr_t)_text_end) {
            printk(" %x", (uint32_t)v);
            n++;
        }
    }
    printk("\n");
}

void scheduler64_init(void)
{
    struct task64 *main_task = task_alloc();
    main_task->stack = NULL;
    main_task->state = TASK_RUNNING;
    main_task->id = next_id++;
    main_task->wake_at = 0;
    main_task->space = 0;
    main_task->kstack_top = 0;
    main_task->parent = -1;
    main_task->sig_handler = 0;
    main_task->sig_restorer = 0;
    table_new(main_task);
    main_task->brk_base = main_task->brk = 0;
    main_task->mmap = USER64_MMAP_BASE;
    main_task->exec = USER64_EXEC_BASE;
    for (int i = 0; i < MMAP_FILES; i++)
        main_task->maps[i].start = main_task->maps[i].end = 0;
    main_task->fpu = fpu64_alloc();
    main_task->cwd = FS_ROOT;
    main_task->level = USER_ADMIN;
    main_task->uid = 0;
    main_task->vc = 0;
    set_name(main_task, "main");
    boot_task = main_task;
    main_task->anycore = 0;
    main_task->nolock = 0;
    main_task->idle_for_core = -1;
    main_task->tgid = main_task->id;
    main_task->next = main_task;
    cores[0].running = main_task;

    cores[0].idle = task64_create("idle", idle_loop, 0);
    cores[0].idle->idle_for_core = 0;
    /* Like the other cores' idle tasks, it does not take the big lock.
       Holding it, the boot core stood on hlt with the whole kernel shut
       until its next tick - ten milliseconds every time it had nothing
       to do, while another core waited to finish a system call. A
       device's interrupt that wakes it takes the lock itself
       (isr64_handler). */
    cores[0].idle->nolock = 1;
    scheduler_up = 1;

    /* The main thread is finishing the boot, so from now on it is an
       ordinary task inside kernel code */
    biglock_enter();
}

int task_scheduler_ready(void)
{
    return scheduler_up;
}

struct task64 *task64_create(const char *name, void (*entry)(void *),
                             void *arg)
{
    struct task64 *t = task_alloc();
    if (!t)
        return NULL;
    t->stack = kmalloc(STACK_SIZE);
    if (!t->stack) {
        task_free(t);
        return NULL;
    }
    t->entry = entry;
    t->arg = arg;
    t->state = TASK_READY;
    t->wake_at = 0;
    t->space = 0;
    t->kstack_top = 0;
    t->parent = current ? current->id : -1;
    t->sig_handler = 0;
    t->sig_restorer = 0;
    if (table_new(t) < 0) {
        kfree(t->stack);
        task_free(t);
        return NULL;
    }
    t->brk_base = t->brk = 0;
    t->mmap = USER64_MMAP_BASE;
    t->exec = USER64_EXEC_BASE;
    for (int i = 0; i < MMAP_FILES; i++)
        /* The whole entry, not only its ends: 'blocks' is a pointer
           that gets freed when the mapping goes, and a pointer left
           unset is whatever was in that memory before - a free of
           something that was never allocated. It waited a long time
           for a heap that handed out a block with rubbish in it. */
        {
            t->maps[i].start = t->maps[i].end = 0;
            t->maps[i].size = 0;
            t->maps[i].nblocks_of = 0;
            t->maps[i].blocks = (void *)0;
            t->maps[i].write = 0;
        }
    t->fpu = fpu64_alloc();
    t->cwd = current ? current->cwd : FS_ROOT;
    /* A thread standing in the kernel's own address space is the kernel
       shell as far as this is concerned - the shell is not a task of
       its own, so its level lives beside it. */
    t->level = (current && current->space &&
                current->space != paging64_kernel_space())
                   ? current->level : user_shell_level();
    t->uid = (current && current->space &&
              current->space != paging64_kernel_space())
                 ? current->uid : user_shell_uid();
    t->umask = (current && current->space &&
                current->space != paging64_kernel_space())
                   ? current->umask : 022;
    t->fserr = 0;
    t->fs_note = 0;
    t->vc = current ? current->vc : 0;
    t->id = next_id++;
    t->tgid = t->id;
    t->anycore = 0;            /* until somebody says otherwise */
    t->nolock = 0;
    t->idle_for_core = -1;
    set_name(t, name);

    /* We lay the stack out so that context_switch64 takes six zeros off
       it and "returns" into the trampoline. One spare word at the top
       maintains the stack alignment the calling convention requires. */
    uint64_t *sp = (uint64_t *)((uint8_t *)t->stack + STACK_SIZE);
    *--sp = 0;                            /* alignment to 16 bytes */
    *--sp = (uint64_t)(uintptr_t)trampoline;   /* the return address */
    for (int i = 0; i < 6; i++)
        *--sp = 0;                        /* rbp, rbx, r12-r15 */
    t->rsp = (uint64_t)(uintptr_t)sp;

    irqflags_t flags = spin_lock_irq(&lock);
    t->next = current->next;
    current->next = t;
    spin_unlock_irq(&lock, flags);
    return t;
}

/* A thread of the current process: the SAME address space, its own
   kernel stack, and everything else the process has - the working
   directory, the console, the descriptor table (shared, not copied),
   the signal handler. The space is freed by whichever of them ends
   last.

   The right to run on any core comes along: a thread is the same
   program, and since a changed mapping now reaches the other cores
   (kernel/tlb.c), two cores standing in one space is no longer a
   thing to be afraid of. */
struct task64 *task64_create_thread(const char *name, void (*entry)(void *),
                                    void *arg, uint64_t space)
{
    struct task64 *t = task64_create(name, entry, arg);
    if (!t)
        return NULL;
    irqflags_t flags = irq_save();
    t->space = space;
    t->brk_base = current->brk_base;
    t->brk = current->brk;
    t->mmap = current->mmap;
    t->exec = current->exec;
    t->cwd = current->cwd;
    t->level = current->level;
    t->uid = current->uid;
    t->umask = current->umask;
    t->fserr = 0;
    t->fs_note = 0;
    t->vc = current->vc;
    t->anycore = current->anycore;
    t->tgid = current->tgid;
    t->sig_handler = current->sig_handler;
    t->sig_restorer = current->sig_restorer;
    /* As on Linux, the creator's mask: a C library holds every signal
       back while it makes a thread, and the thread lets them through
       itself once it is ready for a handler */
    t->sig_blocked = current->sig_blocked;
    kfree(t->table);             /* the empty one task64_create made */
    t->table = current->table;
    t->fds = current->table->fds;
    t->table->refs++;
    irq_restore(flags);
    return t;
}

/* A task that EVERY core may run. An ordinary one stays on the boot
   core: the rest of the kernel is written for a single core. */
struct task64 *task64_create_anycore(const char *name,
                                      void (*entry)(void *), void *arg)
{
    struct task64 *t = task64_create(name, entry, arg);
    if (t) {
        t->anycore = 1;
        t->nolock = 1;
    }
    return t;
}

/* Marks the CURRENT task as one that any core may run. A ring 3
   process uses this: its kernel side stays ordinary kernel code under
   the big lock, but the computing it does in ring 3 may go in parallel
   with others. */
void task_set_anycore(void)
{
    if (current)
        current->anycore = 1;
}

/* The trace of a finished task.
 *
 * The task itself leaves the list at the next switch, but its parent
 * may want to learn the exit code after the fact - and need not get
 * round to asking before the child finishes. So this one entry is left
 * behind, which the parent collects when it waits.
 *
 * When nobody comes for it, the oldest entry gives way to a newer one:
 * this is a trace, not a queue that may be filled up. */
#define EXIT_SLOTS 16

struct exit_rec {
    int used;
    int id;
    int parent;
    int code;
};

static struct exit_rec finished[EXIT_SLOTS];
static uint32_t exit_next;

static void record_exit(struct task64 *t, int code)
{
    /* A C library's thread is part of its program, not a child of it:
       the parent waits for the program, and a thread's exit filling one
       of these slots would also push out a child's record that is still
       to be collected */
    if (t->lib_thread)
        return;
    for (int i = 0; i < EXIT_SLOTS; i++) {
        if (!finished[i].used) {
            finished[i].used = 1;
            finished[i].id = t->id;
            finished[i].parent = t->parent;
            finished[i].code = code;
            return;
        }
    }
    /* Everything taken - we overwrite in turn, so that one forgetful
       parent does not block the register forever */
    struct exit_rec *r = &finished[exit_next++ % EXIT_SLOTS];
    r->used = 1;
    r->id = t->id;
    r->parent = t->parent;
    r->code = code;
}

/* Does the task still have live children? Without this, waiting for a
   non-existent child would last forever. */
static int has_children(int id)
{
    struct task64 *t = current;
    do {
        if (t != current && t->parent == id && !t->lib_thread &&
            t->state != TASK_ZOMBIE)
            return 1;
        t = t->next;
    } while (t != current);
    return 0;
}

/* Waits for any child of its own to end. Returns its number and writes
   the exit code; -1 means "there is nothing to wait for", -2 "the wait
   was interrupted by a signal" (a program's is made again after the
   handler, syscall64.c).
 *
 * The second of those matters here as much as the first. A signal is
 * delivered ONLY on the return to ring 3, and this loop never returns
 * there - so without this check a signal sent to a waiting process
 * would wait for delivery as long as the wait lasts. When the child
 * does not finish by itself, that means: forever. */
int task64_wait(int *code)
{
    for (;;) {
        irqflags_t flags = irq_save();
        /* Asked BEFORE the table is read: a child leaves its trace
           before it stops being alive, so one that has ended by now
           has its trace in the table already. Asked after, a child
           ending on another core in between was neither. */
        int alive = has_children(current->id);
        int signalled = deliverable(current);
        for (int i = 0; i < EXIT_SLOTS; i++) {
            if (finished[i].used && finished[i].parent == current->id) {
                int id = finished[i].id;
                if (code)
                    *code = finished[i].code;
                finished[i].used = 0;
                irq_restore(flags);
                return id;
            }
        }
        irq_restore(flags);

        if (!alive)
            return -1;
        if (signalled)
            return -2;
        task64_sleep(10);
    }
}

/* Waits for ONE child, the one with this number. Returns that number
   and writes its exit code; -1 when it is neither alive nor has left a
   trace.
 *
 * This is the kernel shell's wait. Its 'runw' starts children it never
 * waits for, and the first of those to end used to be taken for the
 * program 'run' had just started: its code reported under the wrong
 * name, the prompt back while the program still ran. The other
 * children's traces are cleared on the way - nobody will ever collect
 * them, and left in the table they would push out traces somebody is
 * waiting for.
 *
 * A pending signal does not end this wait as it ends task64_wait: the
 * caller is a kernel thread, which never returns to ring 3 where a
 * signal is delivered, so a signal sent to it would stay pending and
 * end every wait after it at once. */
int task64_wait_for(int id, int *code)
{
    for (;;) {
        irqflags_t flags = irq_save();
        int alive = task64_alive(id);     /* first, as in task64_wait */
        int found = 0;
        for (int i = 0; i < EXIT_SLOTS; i++) {
            if (!finished[i].used || finished[i].parent != current->id)
                continue;
            if (finished[i].id == id) {
                if (code)
                    *code = finished[i].code;
                found = 1;
            }
            finished[i].used = 0;
        }
        irq_restore(flags);

        if (found)
            return id;
        if (!alive)
            return -1;
        task64_sleep(10);
    }
}

/* Who really holds the console: the deepest live descendant of a task.
 *
 * A shell waits for its child, and that one may wait for its own -
 * Ctrl+C is to hit whatever at the end of that chain is actually
 * running, not the shell that is merely waiting. Otherwise
 * interrupting a program would kill the shell and leave the program
 * alive.
 *
 * The descent terminates on its own - a child gets a higher number
 * than its parent, so 'best' grows at every step - but the bound stays
 * anyway. A loop looking for the end of a loop is the last place where
 * one wants to rely on reasoning. */
int task64_foreground(int root)
{
    irqflags_t flags = irq_save();
    int best = root;

    for (int depth = 0; depth < 64; depth++) {
        struct task64 *t = current;
        int found = 0;
        do {
            /* a library's thread is not a descendant: Ctrl+C goes to
               its program */
            if (t->parent == best && t->id > best && !t->lib_thread &&
                t->state != TASK_ZOMBIE) {
                best = t->id;
                found = 1;
                break;
            }
            t = t->next;
        } while (t != current);
        if (!found)
            break;
    }
    irq_restore(flags);
    return best;
}

/* Where the last sweep for a page to evict stopped (task64_reclaim_page):
   a task, so it is let go of when that task is reaped - kept past its
   end, it was a pointer into freed memory for the next sweep to start
   from */
static struct task64 *reclaim_cursor;

/* Reaps finished threads - never the one on whose stack we stand */
static void reap_zombies(void)
{
    struct task64 *t = current;
    while (t->next != current) {
        if (t->next->state == TASK_ZOMBIE) {
            struct task64 *z = t->next;
            t->next = z->next;
            if (z == reclaim_cursor)
                reclaim_cursor = 0;
            fpu64_free(z->fpu);
            kfree(z->stack);
            task_free(z);
        } else {
            t = t->next;
        }
    }
}

/* Walks the list, waking those whose sleep is over, and returns the
   first ready one other than the current. We take the idle thread only
   when there is nobody else - otherwise it would eat half the CPU time
   doing nothing. */
/* May core 'nr' take this task?
 *
 * The boot core runs everything, as it always has. A secondary core -
 * only what somebody explicitly allowed, because the rest of the
 * kernel is written for a single core and quietly counts on it. An
 * idle task belongs to its own core and to nobody else. */
static int may_run(const struct task64 *t, int nr)
{
    if (t->idle_for_core >= 0)
        return t->idle_for_core == nr;
    return nr == 0 || t->anycore;
}

static struct task64 *pick_ready(int nr)
{
    uint32_t now = pit_ticks();
    struct task64 *ja = cores[nr].running;
    struct task64 *my_idle = cores[nr].idle;
    struct task64 *t = ja->next;
    struct task64 *found = NULL;

    while (t != ja) {
        if (t->state == TASK_SLEEPING && now >= t->wake_at)
            t->state = TASK_READY;
        if (t->state == TASK_READY && !found && t != my_idle &&
            may_run(t, nr))
            found = t;
        t = t->next;
    }
    if (!found && my_idle && my_idle != ja &&
        my_idle->state == TASK_READY)
        found = my_idle;
    return found;
}

/* Sets on the processor what belongs to the chosen task: its address
   space and the stack the kernel is to enter on an interrupt or a
   system call from ring 3.
 *
 * We reload CR3 only when it really changes - every reload throws away
 * the whole address translation buffer, so doing it while switching
 * between kernel threads would be a pure loss. */
static void apply_context(struct task64 *t, int nr)
{
    uint64_t want = t->space ? t->space : paging64_kernel_space();
    if (paging64_current_space() != want)
        paging64_switch(want);
    /* The kernel stack for entries from ring 3 - in THIS core's task
       state segment, because each has its own */
    (void)nr;
    if (t->kstack_top)
        syscall64_set_kernel_stack(t->kstack_top);
}

/* Gives up the task's address space and returns to the kernel's.
   Called when a task dies - and it dies while still standing on its
   own CR3, so it has to step off it first. */
/* Is anybody else still standing in this space?
 *
 * Threads share one, so the last one out turns the lights off. Freeing
 * it on the first thread's death would pull the tables out from under
 * the others - and they are still running in them. */
static int space_in_use(uint64_t space, struct task64 *except)
{
    struct task64 *t = current;
    do {
        if (t != except && t->space == space && t->state != TASK_ZOMBIE)
            return 1;
        t = t->next;
    } while (t != current);
    return 0;
}

static void drop_space(struct task64 *t)
{
    if (!t->space)
        return;
    uint64_t doomed = t->space;
    int last = !space_in_use(doomed, t);
    t->space = 0;
    t->kstack_top = 0;
    paging64_switch(paging64_kernel_space());
    if (last)
        paging64_free_space(doomed);
}

/* Takes ownership of an address space and moves onto it at once.
   Called by a thread that has just loaded a program. */
void task64_enter_space(uint64_t space, uint64_t kstack_top)
{
    irqflags_t flags = irq_save();
    current->space = space;
    current->kstack_top = kstack_top;
    apply_context(current, smp_core());
    irq_restore(flags);
}

void task64_give_space(struct task64 *t, uint64_t space)
{
    irqflags_t flags = irq_save();
    t->space = space;
    irq_restore(flags);
}

/* Replaces the address space with a new one and hands back the old -
   for the caller to free, but only AFTER the processor has stepped off
   it. */
uint64_t task64_swap_space(uint64_t space, uint64_t kstack_top)
{
    irqflags_t flags = irq_save();
    uint64_t old = current->space;
    current->space = space;
    if (kstack_top)              /* zero = leave the kernel stack unchanged */
        current->kstack_top = kstack_top;
    apply_context(current, smp_core());
    irq_restore(flags);
    return old;
}

void task64_rename(const char *name)
{
    irqflags_t flags = irq_save();
    set_name(current, name);
    irq_restore(flags);
}

/* Picks the next thread and switches context. Call with IF=0.
 *
 * We take the task list lock without touching IF: if the timer stepped
 * into the middle of a section holding that lock, it would wait for it
 * forever, because only the code it just interrupted could release it.
 * We hold it ACROSS the switch, and it is released by whoever arrives
 * on the other side - only then is the previous task's stack really
 * free.
 */
static void switch_to(int new_state)
{
    int nr = smp_core();
    if (!cores[nr].running)
        return;

    /* We give the big kernel lock up FOR THE DURATION OF THE SWITCH -
       holding it across a context change would close the kernel for
       everybody until this task wakes again. The depth lives on THIS
       task's stack, so each one gets exactly its own back. */
    int depth = biglock_release_all();

    spin_lock(&lock);
    /* We change the current task's state already under the lock,
       together with picking the next one: setting it earlier would
       leave a window in which the task is marked as sleeping while its
       stack is still in use. */
    /* Decided under the lock that task64_wake takes too, so a wake that
       came after the waiter queued itself and before it got here turns
       the sleep into a mere yield. The same for a signal a program lets
       through: a sender that looked at its mask before sigsuspend
       changed it did not wake it, but set the bit before this lock was
       free. (A kernel thread never takes a signal - one left pending
       must not turn its every sleep into a yield.) */
    if (new_state == SWITCH_FREEZE) {
        new_state = frozen ? TASK_SLEEPING : -1;
        cores[nr].running->iced = frozen;
    }
    if (new_state == SWITCH_BLOCK)
        new_state = cores[nr].running->woken ||
                    (cores[nr].running->space &&
                     deliverable(cores[nr].running)) ? -1 : TASK_SLEEPING;
    if (new_state >= 0)
        cores[nr].running->state = (enum task_state)new_state;
    reap_zombies();

    struct task64 *next = pick_ready(nr);

    /* There is nobody else - we stay, provided we can carry on
       ourselves. The idle thread makes the case "there is nobody and
       we cannot" simply not arise. */
    if (!next)
        next = cores[nr].running;
    /* A task giving up its turn while it could go on does not hand the
       core to the idle task: that one only halts until the next tick,
       and a thread yielding in a loop (sched_yield, a lock it spins on)
       would wait ten milliseconds every time for nothing */
    if (new_state < 0 && next == cores[nr].idle &&
        cores[nr].running->state == TASK_RUNNING)
        next = cores[nr].running;

    if (next == cores[nr].running) {
        if (new_state < 0)
            next->state = TASK_RUNNING;
        spin_unlock(&lock);
        biglock_restore(depth);
        return;
    }

    struct task64 *prev = cores[nr].running;
    if (prev->state == TASK_RUNNING)
        prev->state = TASK_READY;
    next->state = TASK_RUNNING;
    cores[nr].running = next;

    /* The floating-point registers are as much part of a task's state
       as the rest - with the difference that the processor saves them
       with one instruction into a 512-byte area. Without this two
       programs computing at the same time would overwrite each other's
       results without knowing it. */
    fpu64_save(prev->fpu);
    fpu64_load(next->fpu);
    /* And the FS base, which a C library points at its thread's own
       block (errno and the rest live there). The program sets it
       through SYS64_SET_FS, which writes both; the creator of a new
       task sets the kernel's copy alone, and the task loads it itself
       (trampoline) before interrupts can take it off the core. Either
       way the processor holds the copy of the task leaving it, and
       there is nothing to read back. */
    if (prev->fsbase != next->fsbase)
        write_fsbase(next->fsbase);

    apply_context(next, nr);
    context_switch64(&prev->rsp, next->rsp);
    spin_unlock(&lock);
    /* From this moment on it is the task that came back here that is
       running - and it is the one that takes its own depth off its own
       stack */
    biglock_restore(depth);
}

void schedule(void)
{
    switch_to(-1);
}

/* Only the core itself writes its counters and charges its running
   thread, from its own timer interrupt - no lock. Charging the thread
   found at the tick is sampling, not a stopwatch: over a second's
   hundred ticks it comes to what each had. */
void scheduler_tick(void)
{
    if (!scheduler_up)
        return;
    int me = smp_core();
    if (me < 0 || me >= SMP_CORES)
        return;
    struct core *c = &cores[me];
    c->ticks++;
    struct task64 *t = c->running;
    if (t && t->idle_for_core < 0) {
        c->busy++;
        t->cpu_ticks++;
    }
}

void task64_core_ticks(int core, uint64_t *ticks, uint64_t *busy)
{
    if (core < 0 || core >= SMP_CORES) {
        *ticks = *busy = 0;
        return;
    }
    *ticks = cores[core].ticks;
    *busy = cores[core].busy;
}

void task64_net_bytes(int64_t n)
{
    if (n > 0)
        current->net_bytes += (uint64_t)n;
}

/* --- A secondary core joins the scheduler -----------------------------
 *
 * Every core needs a task to fall back on when there is nothing to
 * do - otherwise there would be nowhere to put its context. That task
 * is its property: it stands on the stack the core was given when it
 * was woken, and nobody else has the right to run it. This function
 * does not return.
 */
void task_core_enter(int nr)
{
    if (nr <= 0 || nr >= SMP_CORES || !scheduler_up)
        return;

    struct task64 *t = task_alloc();
    if (!t)
        return;
    t->stack = NULL;             /* its stack comes from the boot trampoline */
    t->state = TASK_RUNNING;
    t->id = -nr;                 /* a negative number: this is not a process */
    t->wake_at = 0;
    t->space = 0;
    t->kstack_top = 0;
    t->parent = -1;
    t->sig_handler = 0;
    t->sig_restorer = 0;
    if (table_new(t) < 0) {
        task_free(t);
        return;
    }
    t->brk_base = t->brk = 0;
    t->mmap = USER64_MMAP_BASE;
    t->exec = USER64_EXEC_BASE;
    for (int i = 0; i < MMAP_FILES; i++)
        /* The whole entry, not only its ends: 'blocks' is a pointer
           that gets freed when the mapping goes, and a pointer left
           unset is whatever was in that memory before - a free of
           something that was never allocated. It waited a long time
           for a heap that handed out a block with rubbish in it. */
        {
            t->maps[i].start = t->maps[i].end = 0;
            t->maps[i].size = 0;
            t->maps[i].nblocks_of = 0;
            t->maps[i].blocks = (void *)0;
            t->maps[i].write = 0;
        }
    t->fpu = fpu64_alloc();
    t->cwd = FS_ROOT;
    t->level = USER_ADMIN;       /* a kernel thread is the kernel */
    t->uid = 0;
    t->umask = 022;
    t->fserr = 0;
    t->fs_note = 0;
    t->vc = 0;
    t->anycore = 0;
    t->nolock = 1;         /* an idle task does not take the lock */
    t->idle_for_core = nr;
    t->tgid = t->id;
    set_name(t, "idle");
    /* the core's number goes right after the name, wherever it ends -
       a fixed index is a trap for whoever renames the task */
    int len = 0;
    while (t->name[len])
        len++;
    t->name[len] = (char)('0' + nr);
    t->name[len + 1] = '\0';

    irqflags_t flags = spin_lock_irq(&lock);
    t->next = cores[0].running->next;
    cores[0].running->next = t;
    cores[nr].running = t;
    cores[nr].idle = t;
    spin_unlock_irq(&lock, flags);

    __asm__ volatile("sti");
    for (;;) {
        smp_run_work(nr);
        task64_yield();
        /* Nothing for me - stand still until the next interrupt */
        suspend_rest();
    }
}

#define RFLAGS_IF 0x200

void task64_yield(void)
{
    irqflags_t flags = irq_save();
    schedule();
    /* A system call runs with interrupts off. When there was nobody to
       give the turn to, nothing has let the timer in: a driver that
       yields until so many ticks have passed would yield for ever, and
       the machine stood still because a stick had stopped answering.
       Whoever yields has to expect anything to happen meanwhile, so
       what is due may as well happen here. (sti takes effect after the
       instruction that follows it.) */
    if (!(flags & RFLAGS_IF))
        __asm__ volatile("sti; nop; cli" : : : "memory");
    irq_restore(flags);
}

void task64_sleep(uint32_t ms)
{
    if (!ms) {                   /* a sleep of nothing is giving up the turn */
        task64_yield();
        return;
    }
    irqflags_t flags = irq_save();
    current->wake_at = pit_ticks() + (ms + 9) / 10;   /* one tick = 10 ms */
    switch_to(TASK_SLEEPING);
    irq_restore(flags);
}

/* What every way out of a thread does before anything else: tell the
   C library it is gone (clear_tid), while the address space is still
   there and interrupts are still on - the word may be on a page that
   went out to disk, and fetching it back needs the disk's interrupt.
   SYS64_CLONE took only a word the program could write, but the check
   is the one for writing here as well: a page shared with a child
   forked since is split rather than written through, and a word the
   kernel may not write is left alone, as Linux leaves it, rather than
   faulted on in ring 0. */
static void say_gone(void)
{
    uint64_t at = current->clear_tid;
    if (!at || !current->space)
        return;
    current->clear_tid = 0;
    if (!paging64_user_writable(at, 4) &&
        !(paging64_swap_in(current->space, at) &&
          paging64_user_writable(at, 4)))
        return;
    *(volatile uint32_t *)(uintptr_t)at = 0;
    futex64_wake(current->space, at, 1);
}

/* The other threads of this one's program end too. They are told to the
   way a signal is, so whichever is sleeping in the kernel wakes and
   whichever is computing in ring 3 is stopped at its next interrupt;
   on its way out each takes 'code' with it (task64_kill_current). */
static void end_group(int code)
{
    spin_lock(&lock);
    struct task64 *t = current;
    do {
        if (t != current && t->tgid == current->tgid && t->space &&
            t->state != TASK_ZOMBIE) {
            t->group_exit = ENDED_BY_EXIT;
            t->group_code = code;
            __atomic_fetch_or(&t->sig_pending, SIG_BIT(SIGKILL),
                              __ATOMIC_SEQ_CST);
            t->woken = 1;
            if (t->state == TASK_SLEEPING)
                t->state = TASK_READY;
        }
        t = t->next;
    } while (t != current);
    spin_unlock(&lock);
}

/* The descriptor table goes with the last thread holding it. Counted
   down here, at the exit, and not when the zombie is reaped: two
   threads ending one after the other would each see the other still
   holding it, and nobody would close the pipes. */
static void let_go_of_fds(void)
{
    struct fd_table *ft = current->table;
    if (!ft)
        return;
    if (ft->refs == 1) {
        task64_fd_close_all();
        /* The program is gone with its last thread: so is its hold on
           the camera (asked only - the stream's thread stops it) */
        uvc_release(current->tgid);
        hda_mic_release(current->tgid);
    }
    current->table = NULL;
    current->fds = NULL;
    if (--ft->refs == 0)
        kfree(ft);
}

/* How the last programs ended, for whoever has to say why one is gone
   when nobody waited for it - the installer's screen, which gives up
   on a program that dies at once three times and has to say more than
   that it did. Kept per program (tgid): the first word about one is
   the cause, the threads that end after it only follow. */
#define ENDS_KEPT 8
static struct {
    int tgid, code;
    char why[40];
    uint64_t addr;
} ends[ENDS_KEPT];
static unsigned ends_next;

static void note_end(int code, const char *why, uint64_t addr)
{
    if (!current->space)
        return;
    for (unsigned n = 0; n < ENDS_KEPT && n < ends_next; n++)
        if (ends[(ends_next - 1 - n) % ENDS_KEPT].tgid == current->tgid)
            return;
    unsigned i = ends_next++ % ENDS_KEPT;
    ends[i].tgid = current->tgid;
    ends[i].code = code;
    ends[i].addr = addr;
    int k = 0;
    for (; why && why[k] && k < (int)sizeof(ends[i].why) - 1; k++)
        ends[i].why[k] = why[k];
    ends[i].why[k] = 0;
}

int task64_end_of(int id, int *code, const char **why, uint64_t *addr)
{
    for (unsigned n = 0; n < ENDS_KEPT && n < ends_next; n++) {
        unsigned i = (ends_next - 1 - n) % ENDS_KEPT;
        if (ends[i].tgid == id) {
            *code = ends[i].code;
            *why = ends[i].why;
            *addr = ends[i].addr;
            return 1;
        }
    }
    return 0;
}

/* A child is its forking thread's (task64_create), and so is the
   record it leaves when it ends. A thread exec ends leaves the program
   behind, and the program's children with it: they go to the thread the
   program goes on in, whose wait() would otherwise find nothing while
   they ran. At the end rather than when the thread is told to end: a
   fork it was in the middle of then gives the child too. */
static void hand_over_children(int heir)
{
    spin_lock(&lock);
    struct task64 *t = current;
    do {
        if (t != current && t->parent == current->id)
            t->parent = heir;
        t = t->next;
    } while (t != current);
    for (int i = 0; i < EXIT_SLOTS; i++)
        if (finished[i].used && finished[i].parent == current->id)
            finished[i].parent = heir;
    spin_unlock(&lock);
}

void task64_exit_code(int code)
{
    /* Ended by another thread's exec: the program has not ended, so
       there is no end of it to note, say or report to its parent */
    int quiet = current->group_exit == ENDED_BY_EXEC;
    say_gone();
    if (!quiet)
        note_end(code, (const char *)0, 0);
    /* A program that ends by itself says so, with its code: a window
       closed from the desktop has no shell waiting for it to report
       the end, and "ended" and "was killed" are different outcomes to
       whoever reads the log. Its C library's threads are part of it,
       and a kernel thread is no program. */
    if (current->space && !current->lib_thread && !quiet)
        printk("[kernel] process '%s' has ended (code %d)\n",
               current->name, code);
    irq_save();
    sound_abort(current->id);
    let_go_of_fds();
    /* Write back to disk what the process wrote into a writable
       mapping and did not manage to write back itself - this has to
       happen NOW, while its address space is still alive */
    proc64_msync();
    task64_mmap_release();
    drop_space(current);
    if (!quiet)
        record_exit(current, code);
    else
        hand_over_children(current->heir);
    switch_to(TASK_ZOMBIE);
    for (;;)                              /* a zombie will not be picked */
        __asm__ volatile("hlt");
}

void task64_exit(void)
{
    task64_exit_code(0);
}

/* exit() in a C program: the whole program ends, whichever of its
   threads called it, and its parent learns 'code' */
void task64_exit_group(int code)
{
    irqflags_t flags = irq_save();
    end_group(code);
    irq_restore(flags);
    task64_exit_code(code);
}

int task64_group_exiting(void)
{
    return current && current->group_exit;
}

/* The thread that execs becomes the program, as on Linux: it takes the
   first thread's number, parent and place, and the first thread, about
   to end, takes its. The program's parent waits for that number - and
   learned the program's end from a thread exec stopped, while its new
   image ran on as a thread nobody waits for. Exchanged while both are
   alive, so that no moment has the number name nobody. What this
   thread had forked comes back to it from the first thread's end
   (hand_over_children). Under the task list lock. */
static void take_place(struct task64 *first)
{
    int mine = current->id;
    current->id = first->id;
    current->parent = first->parent;
    current->lib_thread = 0;
    first->id = mine;
    first->parent = current->id;
    first->lib_thread = 1;
}

/* exec: the program is to be this thread alone before its old image
   goes. The others run in the space exec frees - in ring 3 on another
   core, or asleep in the kernel with the space theirs - and each one's
   end would free it again. So they are told to end, as exit() tells
   them (end_group), and exec waits until none of them stands in the
   space. Told again each time round: one of them may have made another
   thread meanwhile.
 *
 * Returns -1, with the code this thread is to end with, when another
 * thread's exit() or exec came first. */
int task64_exec_alone(int *code)
{
    uint64_t space = current->space;
    for (;;) {
        irqflags_t flags = irq_save();
        spin_lock(&lock);
        if (current->group_exit) {
            *code = current->group_code;
            spin_unlock(&lock);
            irq_restore(flags);
            return -1;
        }
        /* The number first: each thread told below learns whose the
           program is now */
        struct task64 *t = current;
        do {
            if (t != current && t->id == current->tgid && t->space &&
                t->state != TASK_ZOMBIE)
                take_place(t);
            t = t->next;
        } while (t != current);
        int others = 0;
        do {
            if (t != current && t->state != TASK_ZOMBIE && t->space &&
                (t->space == space || t->tgid == current->tgid)) {
                others++;
                t->group_exit = ENDED_BY_EXEC;
                t->group_code = 0;
                t->heir = current->id;
                __atomic_fetch_or(&t->sig_pending, SIG_BIT(SIGKILL),
                                  __ATOMIC_SEQ_CST);
                t->woken = 1;
                if (t->state == TASK_SLEEPING)
                    t->state = TASK_READY;
            }
            t = t->next;
        } while (t != current);
        spin_unlock(&lock);
        irq_restore(flags);
        if (!others)
            break;
        task64_sleep(10);
    }
    /* Where the old image's C library wanted zero written when this
       thread ends: an address in the space about to go, and in the new
       image whatever lies there */
    current->clear_tid = 0;
    return 0;
}

/* Sleeps until task64_wake, a signal, or 'ticks' timer ticks (0 = no
   limit). The caller has already put itself where a waker will find it,
   after task64_block_prepare. */
void task64_block_prepare(void)
{
    current->woken = 0;
}

void task64_block(uint32_t ticks)
{
    irqflags_t flags = irq_save();
    current->wake_at = ticks ? pit_ticks() + ticks : 0xFFFFFFFFu;
    switch_to(SWITCH_BLOCK);
    irq_restore(flags);
}

/* --- the machine asleep (kernel/suspend.c) --- */

void task64_freeze(int on)
{
    irqflags_t flags = spin_lock_irq(&lock);
    frozen = on;
    if (!on) {
        struct task64 *t = current;
        do {
            if (t->iced) {
                t->iced = 0;
                if (t->state == TASK_SLEEPING)
                    t->state = TASK_READY;
            }
            t = t->next;
        } while (t != current);
    }
    spin_unlock_irq(&lock, flags);
}

/* On the way back to ring 3, and nowhere else: a program that is still
   doing something in the kernel is let finish it, because it may hold
   what somebody in the kernel is waiting for. A signal sent meanwhile
   is taken after it. */
void task64_freeze_here(void)
{
    while (frozen) {
        irqflags_t flags = irq_save();
        current->wake_at = 0xFFFFFFFFu;
        switch_to(SWITCH_FREEZE);
        irq_restore(flags);
    }
}

void task64_wake(struct task64 *t)
{
    irqflags_t flags = spin_lock_irq(&lock);
    t->woken = 1;
    if (t->state == TASK_SLEEPING)
        t->state = TASK_READY;
    spin_unlock_irq(&lock, flags);
}

struct task64 *task64_self(void) { return current; }
int task64_tgid(void) { return current ? current->tgid : -1; }

/* What a new thread is given besides its entry point: where its C
   library wants zero written when it ends, and its thread pointer */
void task64_thread_setup(struct task64 *t, uint64_t clear_tid, uint64_t fs)
{
    irqflags_t flags = irq_save();
    t->clear_tid = clear_tid;
    t->fsbase = fs;
    t->lib_thread = 1;
    /* A program starts threads to compute side by side, and its first
       thread may well be one the shell keeps on the boot core: the
       threads go wherever there is a free core. Their kernel side is
       under the big lock like any other. */
    t->anycore = 1;
    irq_restore(flags);
}

/* Kills the current task with a given reason. Does not return.
 *
 * Called from an exception handler when a ring 3 program was at fault.
 * The only difference from task64_exit is that here there is something
 * to say: the task did not finish by itself, it was stopped. */
static void kill_current(const char *why, uint64_t addr)
{
    /* Ended by another thread's exit(): a normal end, with its code */
    if (current->group_exit)
        task64_exit_code(current->group_code);
    say_gone();
    irq_save();
    printk("[kernel] task %d (%s) killed: %s\n",
           current->id, current->name, why);
    note_end(-1, why, addr);
    /* A program dies whole, as on Linux: its other threads would go on
       in memory that a faulting thread may have left half-written */
    end_group(-1);
    sound_abort(current->id);
    let_go_of_fds();
    /* A killed process gets the same as one that exited: what it wrote
       into a writable mapping goes back to its file while the space
       still holds it, and the mappings' block tables are freed. Killing
       it is no reason to lose its writes. */
    proc64_msync();
    task64_mmap_release();
    drop_space(current);
    record_exit(current, -1);          /* killed, that is not of its own death */
    switch_to(TASK_ZOMBIE);
    for (;;)
        __asm__ volatile("hlt");
}

void task64_kill_current(const char *why)
{
    kill_current(why, 0);
}

void task64_kill_fault(const char *why, uint64_t addr)
{
    kill_current(why, addr);
}

/* --- Signals -------------------------------------------------------
 *
 * As on Linux: a thread has a bit for each signal sent to it and not
 * yet delivered, and a mask of those it holds back. A signal is sent
 * to a thread by its number (tkill) or to a program (kill), and one
 * for a program goes to the thread named if that one lets it through,
 * else to the first of the program's threads that does - WebKit's
 * collector and every C library count on a thread that holds a signal
 * back not being the one interrupted by it.
 *
 * Delivery cannot happen here: the task is somewhere else at this
 * moment, it may be asleep, it may be in the middle of a system call.
 * It will receive it only on the return to ring 3 - and that is the
 * only moment at which its frame can be replaced (signal64.c). A wait
 * in the kernel ends for a signal the task lets through, and a
 * program's is made again after the handler (syscall64.c). */

/* The thread a signal for a whole program goes to. Under the lock. */
static struct task64 *taker(struct task64 *named, int sig)
{
    if (!(named->sig_blocked & SIG_BIT(sig)) || !named->space)
        return named;
    for (struct task64 *t = named->next; t != named; t = t->next)
        if (t->tgid == named->tgid && t->space &&
            t->state != TASK_ZOMBIE && !(t->sig_blocked & SIG_BIT(sig)))
            return t;
    return named;                /* it waits there until let through */
}

/* 'from' < 0: the current program is the sender */
static int send(int id, int sig, int to_thread, int from, int code)
{
    if (sig < 0 || sig > 64)
        return 0;
    /* Under the task list lock, like task64_wake: a task going to sleep
       in task64_block decides there whether something woke it */
    irqflags_t flags = spin_lock_irq(&lock);
    struct task64 *t = current, *named = NULL, *group = NULL;
    do {
        if (t->state != TASK_ZOMBIE) {
            if (t->id == id) {
                named = t;
                break;
            }
            /* a program whose first thread has ended lives on in the
               others, and kill still reaches it by its number */
            if (!to_thread && !group && t->tgid == id && t->space)
                group = t;
        }
        t = t->next;
    } while (t != current);
    if (!named)
        named = group;
    if (named && sig) {
        struct task64 *to = to_thread ? named : taker(named, sig);
        to->sig_from[sig - 1] = from < 0 ? current->tgid : from;
        to->sig_code[sig - 1] = (int16_t)code;
        __atomic_fetch_or(&to->sig_pending, SIG_BIT(sig), __ATOMIC_SEQ_CST);
        /* A wait it is in ends now - unless it holds the signal back,
           when it would only end too soon: a sleep cut short for a
           signal that is then not taken */
        if (!(to->sig_blocked & SIG_BIT(sig))) {
            to->woken = 1;
            if (to->state == TASK_SLEEPING)
                to->state = TASK_READY;
        }
    }
    spin_unlock_irq(&lock, flags);
    return named != NULL;
}

int task64_signal(int id, int sig)
{
    return send(id, sig, 0, 0, SI_KERNEL);
}

int task64_kill(int id, int sig, int to_thread)
{
    return send(id, sig, to_thread, -1, to_thread ? SI_TKILL : SI_USER);
}

int task64_signal_pending(void)
{
    return current ? deliverable(current) : 0;
}

int task64_take_signal(uint64_t *mask, int *from, int *code)
{
    irqflags_t flags = irq_save();
    /* The mask the frame is to give back: in sigsuspend, the one from
       before it - the handler's return ends the wait's own mask */
    uint64_t before = current->sig_suspended ? current->sig_saved
                                             : current->sig_blocked;
    uint64_t ready = current->sig_pending & ~current->sig_blocked;
    current->sig_blocked = before;
    current->sig_suspended = 0;
    if (!ready) {
        irq_restore(flags);
        return 0;
    }
    int sig = __builtin_ctzll(ready) + 1;
    __atomic_fetch_and(&current->sig_pending, ~SIG_BIT(sig), __ATOMIC_SEQ_CST);
    *mask = before;
    *from = current->sig_from[sig - 1];
    *code = current->sig_code[sig - 1];
    irq_restore(flags);
    return sig;
}

int task64_fault_signal(int sig, int code, uint64_t addr)
{
    if (!current || !task64_sighandler() ||
        (current->sig_blocked & SIG_BIT(sig)))
        return 0;
    current->sig_from[sig - 1] = current->tgid;
    current->sig_code[sig - 1] = (int16_t)code;
    current->sig_fault = sig;
    current->sig_fault_addr = addr;
    __atomic_fetch_or(&current->sig_pending, SIG_BIT(sig), __ATOMIC_SEQ_CST);
    return 1;
}

int task64_fault_addr(int sig, uint64_t *addr)
{
    if (!current || current->sig_fault != sig)
        return 0;
    current->sig_fault = 0;
    *addr = current->sig_fault_addr;
    return 1;
}

uint64_t task64_sigmask(void)
{
    return current->sig_blocked;
}

/* Only the thread itself changes its mask; a sender reads it under the
   task list lock and at worst wakes a thread that then goes on waiting */
void task64_set_sigmask(uint64_t mask)
{
    current->sig_blocked = mask & ~SIG_ALWAYS;
}

void task64_sigsuspend(uint64_t mask)
{
    irqflags_t flags = irq_save();
    current->sig_saved = current->sig_blocked;
    current->sig_blocked = mask & ~SIG_ALWAYS;
    current->sig_suspended = 1;
    irq_restore(flags);
    for (;;) {
        task64_block_prepare();
        if (deliverable(current))
            return;
        task64_block(0);
    }
}

uint32_t task64_sleep_signal(uint32_t ms)
{
    uint32_t until = pit_ticks() + (ms + 9) / 10;   /* one tick = 10 ms */
    for (;;) {
        task64_block_prepare();
        if (deliverable(current))
            break;
        int32_t left = (int32_t)(until - pit_ticks());
        if (left <= 0)
            return 0;
        task64_block((uint32_t)left);
    }
    int32_t left = (int32_t)(until - pit_ticks());
    return left > 0 ? (uint32_t)left * 10 : 1;
}

void task64_set_sighandler(uint64_t handler, uint64_t restorer)
{
    irqflags_t flags = irq_save();
    current->sig_handler = handler;
    current->sig_restorer = restorer;
    irq_restore(flags);
}

/* fork: the handler and the mask go with the memory they belong to; what
   was sent to the parent stays the parent's */
void task64_inherit_signals(struct task64 *child)
{
    irqflags_t flags = irq_save();
    child->sig_handler = current->sig_handler;
    child->sig_restorer = current->sig_restorer;
    child->sig_blocked = current->sig_blocked;
    irq_restore(flags);
}

uint64_t task64_sighandler(void)  { return current->sig_handler; }
uint64_t task64_sigrestorer(void) { return current->sig_restorer; }
int task64_current_id(void)       { return current ? current->id : -1; }
int task64_id_current(void)       { return current ? current->id : -1; }

/* Is the task with this number still alive. A zombie does not count -
   the network code asks this in order to clean up the sockets of the
   dead. */
/* A wait that does not wait: -3 while the process is still running,
   0 once it has ended (and then its exit code is taken out of the
   table, so that nobody reaps it twice), -4 when there is nothing
   there any more. */
int task64_trywait(int id, int *code)
{
    if (task64_alive(id))
        return -3;
    irqflags_t flags = irq_save();
    for (int i = 0; i < EXIT_SLOTS; i++) {
        if (finished[i].used && finished[i].id == id) {
            if (code)
                *code = finished[i].code;
            finished[i].used = 0;
            irq_restore(flags);
            return 0;
        }
    }
    irq_restore(flags);
    return -4;
}

int task64_alive(int id)
{
    irqflags_t flags = irq_save();
    struct task64 *t = current;
    int alive = 0;
    do {
        if (t->id == id && t->state != TASK_ZOMBIE) {
            alive = 1;
            break;
        }
        t = t->next;
    } while (t != current);
    irq_restore(flags);
    return alive;
}

/* The working directory is a property of a task, just like its
   descriptors: two processes may stand in different places of the tree
   and neither gets in the other's way. A child starts where its parent
   stood. */
int task64_cwd(void)          { return current ? current->cwd : FS_ROOT; }
void task64_set_cwd(int slot) { if (current) current->cwd = slot; }

/* The virtual console is a property of a task for the same reason as
   the working directory: a program started on the second console keeps
   writing to it even while we are looking at the first. Before the
   scheduler starts (boot messages) there is no task yet - then it is
   the first console. */
/* --- Swapping: who is to give something back ------------------------
 *
 * The PMM asks the kernel about this when it runs out of frames. We go
 * round the tasks in a circle and ask each one to give pages to disk.
 * We start from the one after the last visited, so as not to strip the
 * same process over and over.
 *
 * Kernel threads are skipped: their space is the kernel's space, and
 * kernel memory does not go to disk - there would be nobody to bring
 * it back, because it is brought back by the page fault handler, which
 * itself sits inside the kernel.
 *
 * Everything runs with interrupts off, and that is not merely caution
 * about the task list: between clearing a page entry and writing the
 * page to disk nobody may get the CPU.
 *
 * And only by a core holding the big kernel lock. A page fault that
 * needs a fresh page is served without it (isr64.c), so two threads of
 * one program out of memory at once came here together, two sweeps
 * over the same tables side by side: one page could be taken by both
 * and its frame freed twice, to go on as two things at once. The
 * program died on a table of its pages written over as data
 * (t_swaprace). The lock also keeps a fork, an unmap or an exit from
 * changing the tables under the sweep, and it is what a thread
 * touching a page on its way out waits for. Who comes without it is
 * told no: the fault handler then tries again with the lock, and
 * anything else finds memory short as it would have without swap. */
int task64_reclaim_page(void)
{
    if (!current)                    /* the scheduler has not started yet */
        return 0;
    if (!biglock_held())
        return 0;

    irqflags_t flags = irq_save();
    struct task64 *start = (reclaim_cursor &&
                            reclaim_cursor->state != TASK_ZOMBIE)
                               ? reclaim_cursor : current;
    struct task64 *t = start;
    int given_back = 0;

    do {
        t = t->next;
        if (!t->space || t->state == TASK_ZOMBIE)
            continue;
        /* In batches: sweeping the page tables alone costs more than
           writing one page, so it does not pay to walk them from
           scratch for every missing frame. Once a page is taken the
           call has slept on the disk, and this task may have ended
           meanwhile: the walk stops there, and the next one starts
           from it only if it is still on the list. */
        reclaim_cursor = t;
        int r = paging64_reclaim_pages(t->space, 32);
        if (r) {
            given_back = r > 0;
            break;
        }
    } while (t != start);

    irq_restore(flags);
    return given_back;
}

/* --- Emptying the swap file ------------------------------------------
 *
 * The disk the swap file lies on is about to be written over (the
 * installer, a format): every page in it comes back into memory first
 * (kernel/swap.c, swap_let_go). The pages belong to every program
 * there is, and bringing one back sleeps on the disk - long enough for
 * its program to end and the next one to begin. So nothing is held
 * across a sleep: the programs are gone through by their numbers, and
 * each space is looked for on the list again before its tables are
 * read and after the page is read. The big lock, held between the
 * sleeps, keeps a space from being freed while that is done. */

/* The space of the first live task numbered above 'after', and that
   number in *id; 0 when there is none */
static uint64_t space_after(int after, int *id)
{
    uint64_t found = 0;
    int best = 0;
    irqflags_t flags = irq_save();
    spin_lock(&lock);
    struct task64 *t = current;
    do {
        if (t->space && t->state != TASK_ZOMBIE && t->id > after &&
            (!found || t->id < best)) {
            found = t->space;
            best = t->id;
        }
        t = t->next;
    } while (t != current);
    spin_unlock(&lock);
    irq_restore(flags);
    *id = best;
    return found;
}

int task64_spaces(uint64_t *out, int max)
{
    int n = 0;
    irqflags_t flags = irq_save();
    spin_lock(&lock);
    struct task64 *t = current;
    do {
        if (t->space && t->state != TASK_ZOMBIE) {
            int k = 0;
            while (k < n && out[k] != t->space)
                k++;
            if (k == n && n < max)
                out[n++] = t->space;
        }
        t = t->next;
    } while (t != current);
    spin_unlock(&lock);
    irq_restore(flags);
    return n;
}

static int space_alive(uint64_t space)
{
    irqflags_t flags = irq_save();
    spin_lock(&lock);
    int alive = space_in_use(space, 0);
    spin_unlock(&lock);
    irq_restore(flags);
    return alive;
}

/* The frames [lo, hi) emptied of programs' pages (pmm_alloc_contiguous
 * wants a run of frames there). Any page in them may be any program's,
 * so every space is swept for them, by the tasks' numbers as above:
 * each batch sleeps on the disk, and the space is looked for again
 * before the next. Only under the big lock, as task64_reclaim_page.
 * Returns how many frames came free. */
int task64_reclaim_frames(uint32_t lo, uint32_t hi)
{
    if (!current || !biglock_held() || lo >= hi)
        return 0;
    /* Interrupts off, as for task64_reclaim_page: a kernel thread (the
       desktop, wanting a window's buffer) holds the big lock with them
       on, and a tick that switched it away mid-walk would let the lock
       go - an exit on another core could then free the very tables the
       walk is reading. A sleep on the disk keeps them off across it. */
    irqflags_t flags = irq_save();
    int freed = 0, id = 0;
    uint32_t batches = (hi - lo) / PAGE_SIZE / 32 + 2;
    uint64_t space;
    while ((space = space_after(id, &id)) != 0) {
        for (uint32_t b = 0; b < batches && space_alive(space); b++) {
            int r = paging64_reclaim_frames(space, lo, hi);
            if (r <= 0)
                break;
            freed += r;
        }
    }
    irq_restore(flags);
    return freed;
}

int task64_swap_in_all(void)
{
    if (!current || !biglock_held())
        return -1;
    int back = 0;
    /* A fork in the meantime gives a child entries naming the slots of
       a space already gone through - another round finds them */
    for (int round = 0; round < 8; round++) {
        int found = 0, id = 0;
        uint64_t space;
        while ((space = space_after(id, &id)) != 0) {
            uint64_t virt = 0;
            int failed = 0;
            while (space_alive(space) &&
                   paging64_next_swapped(space, &virt)) {
                found++;
                uint64_t was;
                uint64_t frame;
                int r = paging64_swap_fetch(space, virt, &was, &frame);
                if (r == -1)
                    return -1;          /* no frame to bring it into */
                if (r == -2) {
                    /* The slot did not give it: brought back by its
                       own program meanwhile, unmapped - or a disk that
                       will not read. The entry is read again. */
                    if (++failed > 3)
                        return -1;
                    continue;
                }
                if (r == 1) {
                    if (!space_alive(space)) {
                        pmm_free_frame(frame);
                        break;
                    }
                    back += paging64_swap_settle(space, virt, was, frame);
                }
                failed = 0;
                virt += PAGE_SIZE;
            }
        }
        if (!found)
            return back;
    }
    return -1;
}

int task64_level(void)       { return current ? current->level : USER_ADMIN; }
void task64_set_level(int l)  { if (current) current->level = l; }
int task64_uid(void)          { return current ? current->uid : 0; }
void task64_set_uid(int uid)  { if (current && uid >= 0) current->uid = uid; }
int task64_umask(void)         { return current ? current->umask : 022; }
void task64_set_umask(int m)   { if (current) current->umask = m & 0777; }
int task64_fserr(void)         { return current ? current->fserr : 0; }
/* Before the scheduler, the one start-up thread has this one */
static int boot_fs_note;
int *task64_fs_note(void)      { return current ? &current->fs_note : &boot_fs_note; }
void task64_set_fserr(int e)   { if (current) current->fserr = e; }
void task64_set_identity_name(const char *name, int uid, int level, int cwd)
{
    if (!current || !name || uid < 0)
        return;
    irqflags_t flags = irq_save();
    struct task64 *t = current;
    do {
        if (t->state != TASK_ZOMBIE && !t->space &&
            !strcmp(t->name, name)) {
            t->uid = uid;
            t->level = level;
            t->cwd = cwd;
        }
        t = t->next;
    } while (t != current);
    irq_restore(flags);
}
void task64_set_level_name(const char *name, int level)
{
    if (!current || !name)
        return;
    irqflags_t flags = irq_save();
    struct task64 *t = current;
    do {
        if (t->state != TASK_ZOMBIE && !t->space &&
            !strcmp(t->name, name))
            t->level = level;
        t = t->next;
    } while (t != current);
    irq_restore(flags);
}
void task64_kill_uid(int uid)
{
    if (!current || uid < 0)
        return;
    irqflags_t flags = irq_save();
    struct task64 *t = current;
    do {
        if (t->uid == uid && t->space && t->state != TASK_ZOMBIE) {
            t->level = USER_PLAIN;
            __atomic_fetch_or(&t->sig_pending, SIG_BIT(SIGKILL),
                              __ATOMIC_SEQ_CST);
            t->woken = 1;
            if (t->state == TASK_SLEEPING)
                t->state = TASK_READY;
        }
        t = t->next;
    } while (t != current);
    irq_restore(flags);
}

/* The level of the process with that pid, so that a caller can ask
   whether what it is about to signal is its own. */
int task64_level_of(int pid)
{
    if (!current)
        return USER_ADMIN;
    irqflags_t flags = irq_save();
    struct task64 *t = current;
    int level = current->level;
    do {
        if (t->id == pid) {
            level = t->level;
            break;
        }
        t = t->next;
    } while (t != current);
    irq_restore(flags);
    return level;
}

/* Whose a process is - the current task's own uid for a pid that is
   not there, as task64_level_of answers, so that the caller's own
   check is what decides */
int task64_uid_of(int pid)
{
    if (!current)
        return 0;
    irqflags_t flags = irq_save();
    struct task64 *t = current;
    int uid = current->uid;
    do {
        if (t->id == pid) {
            uid = t->uid;
            break;
        }
        t = t->next;
    } while (t != current);
    irq_restore(flags);
    return uid;
}

int task64_vc(void)          { return current ? current->vc : 0; }
void task64_set_vc(int vc)   { if (current) current->vc = vc; }

/* --- The program heap ----------------------------------------------
 *
 * The kernel allocates not one page here. It only moves the boundary
 * and remembers how far the program has asked for it - the pages
 * appear on first touch, in the page fault handler.
 *
 * The difference is bigger than it looks: asking for a megabyte costs
 * zero, and a program that asked and did not touch takes nothing away
 * from anybody. */
void task64_set_brk_base(uint64_t base)
{
    current->brk_base = base;
    current->brk = base;
    task64_set_fsbase(0);            /* the new image sets up its own */
    /* A new program image is a new memory layout - the mappings from
       the previous one vanished with its address space */
    current->mmap = USER64_MMAP_BASE;
    current->exec = USER64_EXEC_BASE;
}

/* --- The mapping area ------------------------------------------------
 *
 * Successive mappings go one after another upwards, without freeing:
 * the process takes this whole area with it when it ends anyway. */
int task64_mmap_add(uint64_t start, uint64_t end, uint32_t size,
                      uint32_t *blocks, uint32_t nblocks_of, int file_slot,
                      uint32_t write)
{
    if (!current)
        return -1;
    for (int i = 0; i < MMAP_FILES; i++) {
        if (current->maps[i].end)
            continue;
        current->maps[i].start = start;
        current->maps[i].size = size;
        current->maps[i].blocks = blocks;
        current->maps[i].nblocks_of = nblocks_of;
        current->maps[i].file_slot = file_slot;
        current->maps[i].write = write;
        /* 'end' says the entry is in use, so it goes in LAST. The page
           fault handler reads this table without the big kernel lock,
           and it is to see either a free entry or a whole one - never
           a marker over fields that are not written yet. */
        __asm__ volatile("" ::: "memory");
        current->maps[i].end = end;
        return 0;
    }
    return -1;
}

/* Called from the page fault handler, so it has to be short and
   without any surprises: just a lookup in a table of four entries. */
int task64_mmap_find(uint64_t addr, uint32_t *first_block,
                       uint32_t *nbytes, uint32_t *write)
{
    if (!current)
        return 0;
    uint64_t page = addr & ~0xFFFULL;

    for (int i = 0; i < MMAP_FILES; i++) {
        struct file_map *m = &current->maps[i];
        if (!m->end || page < m->start || page >= m->end)
            continue;

        uint64_t offset = page - m->start;
        uint32_t bs = fs_block_size();
        if (!bs)
            return 0;
        uint32_t index = (uint32_t)(offset / bs);
        if (index >= m->nblocks_of)
            return 0;
        *first_block = index;
        /* How much of the file is left from the start of this page - the
           tail of the last page is to be zeroed, not filled with
           rubbish from disk */
        *nbytes = (offset < m->size)
                      ? (uint32_t)(m->size - offset) : 0;
        *write = m->write;
        return 1;
    }
    return 0;
}

/* The TFS block number at a given index of the mapping covering an address */
uint32_t task64_mmap_block(uint64_t addr, uint32_t index)
{
    uint64_t page = addr & ~0xFFFULL;
    for (int i = 0; i < MMAP_FILES; i++) {
        struct file_map *m = &current->maps[i];
        if (!m->end || page < m->start || page >= m->end)
            continue;
        return index < m->nblocks_of ? m->blocks[index] : 0;
    }
    return 0;
}

void task64_mmap_release(void)
{
    if (!current)
        return;
    for (int i = 0; i < MMAP_FILES; i++) {
        if (current->maps[i].blocks)
            kfree(current->maps[i].blocks);
        current->maps[i].blocks = (uint32_t *)0;
        current->maps[i].start = current->maps[i].end = 0;
    }
}

/* The child gets its own copy of the descriptions: each one frees its
   block number table itself, so they cannot be shared. When the copy
   fails, the child simply does not see that file - and that is better
   than two tasks freeing the same pointer. */
void task64_mmap_inherit(struct task64 *child)
{
    for (int i = 0; i < MMAP_FILES; i++) {
        child->maps[i] = current->maps[i];
        child->maps[i].blocks = (uint32_t *)0;
        if (!current->maps[i].end)
            continue;
        uint32_t n = current->maps[i].nblocks_of;
        uint32_t *copy = kmalloc(n * sizeof(uint32_t));
        if (!copy) {
            child->maps[i].start = child->maps[i].end = 0;
            continue;
        }
        for (uint32_t k = 0; k < n; k++)
            copy[k] = current->maps[i].blocks[k];
        child->maps[i].blocks = copy;
    }
}

/* The description of the current process's i-th mapping - for writing
   pages back to disk, which has to go through each of them in turn.
   Returns 0 when the entry is free. */
int task64_mmap_info(int i, uint64_t *start, uint64_t *end,
                     uint32_t *size, uint32_t *write, int *file_slot)
{
    if (!current || i < 0 || i >= MMAP_FILES || !current->maps[i].end)
        return 0;
    *start = current->maps[i].start;
    *end = current->maps[i].end;
    *size = current->maps[i].size;
    *write = current->maps[i].write;
    *file_slot = current->maps[i].file_slot;
    return 1;
}

/* --- what belongs to the SPACE, not to the task ----------------------
 *
 * The heap limit and the next free mapping address describe an address
 * space, and threads share one. Kept per task they would be copied at
 * creation and moved separately afterwards - so two threads asking for
 * memory at the same moment would be handed the SAME address, each
 * convinced it was the first there. So it is written to every task
 * standing in the same space. */
static void set_in_space(int which, uint64_t value)
{
    irqflags_t flags = irq_save();
    struct task64 *t = current;
    do {
        if (t->space == current->space) {
            if (which == 1)
                t->brk = value;
            else if (which == 2)
                t->exec = value;
            else
                t->mmap = value;
        }
        t = t->next;
    } while (t != current);
    irq_restore(flags);
}

uint64_t task64_mmap_next(void)          { return current ? current->mmap : 0; }
void task64_set_mmap_next(uint64_t adr)  { if (current) set_in_space(0, adr); }
uint64_t task64_exec_next(void)          { return current ? current->exec : 0; }
void task64_set_exec_next(uint64_t adr)  { if (current) set_in_space(2, adr); }

uint64_t task64_brk(void)      { return current->brk; }

void task64_set_fsbase(uint64_t v)
{
    current->fsbase = v;
    write_fsbase(v);
}

uint64_t task64_brk_base(void) { return current->brk_base; }

void task64_set_brk(uint64_t brk)
{
    set_in_space(1, brk);
}

/* Does the address lie in the part of the mapping area already handed
   out, but not covered by a mapped file? Then it is anonymous memory
   the process asked for and has now touched for the first time. */
int task64_in_mmap(uint64_t addr)
{
    return current && ((addr >= USER64_MMAP_BASE && addr < current->mmap) ||
                       task64_in_exec(addr));
}

/* ... and in the part of it for code: executable memory handed out */
int task64_in_exec(uint64_t addr)
{
    return current && addr >= USER64_EXEC_BASE && addr < current->exec;
}

/* Does the address belong to the current task's heap? The page fault
   handler asks this before calling it a program error. */
int task64_in_heap(uint64_t addr)
{
    return current && current->brk_base &&
           addr >= current->brk_base && addr < current->brk;
}

void task64_inherit_brk(struct task64 *child)
{
    child->brk_base = current->brk_base;
    child->brk = current->brk;
    child->mmap = current->mmap;     /* the child sees the same layout */
    child->exec = current->exec;
    child->fsbase = current->fsbase; /* and its memory, thread block included */
    /* The child inherits the right to run on any core: that is a
       property of the program, not of a single task */
    child->anycore = current->anycore;
}

/* --- Descriptors ---------------------------------------------------
 *
 * The table belongs to a task, so one process's descriptor means
 * nothing in another - and that is the whole difference between a
 * descriptor number and an inode, which is shared by the whole
 * system. */
int task64_fd_open(int slot)
{
    irqflags_t flags = irq_save();
    int fd = -1;
    for (int i = FD_FIRST; i < FD_MAX; i++) {
        if (current->fds[i].kind == FDK_FREE) {
            current->fds[i].kind = FDK_FILE;
            current->fds[i].slot = slot;
            current->fds[i].pos = 0;
            fd = i;
            break;
        }
    }
    irq_restore(flags);
    return fd;
}

int task64_fd_kind(int fd)
{
    if (fd < 0 || fd >= FD_MAX)
        return FDK_FREE;
    return current->fds[fd].kind;
}

int task64_fd_slot(int fd)
{
    if (fd < 0 || fd >= FD_MAX || current->fds[fd].kind == FDK_FREE)
        return -1;
    return current->fds[fd].slot;
}

/* A file and a memfd have a place where reading goes on */
static int seekable(int fd)
{
    return fd >= 0 && fd < FD_MAX &&
           (current->fds[fd].kind == FDK_FILE ||
            current->fds[fd].kind == FDK_MEMFD);
}

uint64_t task64_fd_pos(int fd)
{
    if (!seekable(fd))
        return 0;
    return current->fds[fd].pos;
}

/* Where a file's reading point lives, for a read or write that moves
   it on without the big kernel lock (fs_read_away): the entry stays
   where it is while the thread lives, whatever its neighbours do */
uint64_t *task64_fd_pos_at(int fd)
{
    return seekable(fd) ? &current->fds[fd].pos : 0;
}

void task64_fd_advance(int fd, uint32_t n)
{
    if (seekable(fd))
        current->fds[fd].pos += n;
}

/* Puts the reading point where the program says. Only a file (or a
   memfd) has one - a pipe or the keyboard has nowhere to go back to. */
int task64_fd_seek(int fd, uint64_t pos)
{
    if (!seekable(fd))
        return -1;
    current->fds[fd].pos = pos;
    return 0;
}

/* One more holder of what an entry stands for - a copy in another
   number (dup2), another process (fork), or a message (kernel/ipc.c) */
static void hold(const struct fd_entry *e)
{
    if (e->kind == FDK_POTOK_R || e->kind == FDK_POTOK_W)
        pipe64_ref(e->slot);
    else if (e->kind == FDK_USOCK)
        usock64_ref(e->slot);
    else if (e->kind == FDK_MEMFD)
        memfd64_ref(e->slot);
}

/* And one fewer. Closing a pipe end decreases the owner count - and it
   is exactly that which lets a reader ever see the end of the data;
   the same for a socket's peer */
static void let_go(const struct fd_entry *e)
{
    if (e->kind == FDK_POTOK_R || e->kind == FDK_POTOK_W)
        pipe64_unref(e->slot);
    else if (e->kind == FDK_USOCK)
        usock64_unref(e->slot);
    else if (e->kind == FDK_MEMFD)
        memfd64_unref(e->slot);
    /* an unlinked file goes with the last descriptor on it */
    else if (e->kind == FDK_FILE)
        fs_slot_closed(e->slot);
}

static void release(struct task64 *t, int fd)
{
    struct fd_entry e = t->fds[fd];
    t->fds[fd].kind = FDK_FREE;
    t->fds[fd].cloexec = 0;      /* the number's next owner starts clean */
    let_go(&e);
}

/* A number for a pipe's end, a socket's or a memfd. We look from the
   third, because zero and one have a conventional meaning and are only
   put there through dup2. */
int task64_fd_new(int kind, int slot)
{
    irqflags_t flags = irq_save();
    int fd = -1;
    for (int i = FD_FIRST; i < FD_MAX; i++) {
        if (current->fds[i].kind == FDK_FREE) {
            current->fds[i].kind = kind;
            current->fds[i].slot = slot;
            current->fds[i].pos = 0;
            fd = i;
            break;
        }
    }
    irq_restore(flags);
    return fd;
}

int task64_fd_copy(int fd, struct fd_entry *out)
{
    if (fd < 0 || fd >= FD_MAX || current->fds[fd].kind == FDK_FREE)
        return -1;
    irqflags_t flags = irq_save();
    *out = current->fds[fd];
    hold(out);
    irq_restore(flags);
    return 0;
}

int task64_fd_install(const struct fd_entry *e)
{
    irqflags_t flags = irq_save();
    int fd = -1;
    for (int i = FD_FIRST; i < FD_MAX; i++)
        if (current->fds[i].kind == FDK_FREE) {
            current->fds[i] = *e;
            current->fds[i].cloexec = 0;   /* not the sender's flag */
            fd = i;
            break;
        }
    irq_restore(flags);
    if (fd < 0)
        let_go(e);
    return fd;
}

void task64_fd_drop(struct fd_entry *e)
{
    let_go(e);
}

/* Does any descriptor of any task hold this inode open? The filesystem
   asks before it frees an unlinked file. Threads share a table, so one
   table may be seen several times; the answer is the same. */
int task64_slot_open(int slot)
{
    irqflags_t flags = irq_save();
    struct task64 *t = current;
    int open = 0;
    do {
        if (t->state != TASK_ZOMBIE && t->fds)
            for (int i = 0; i < FD_MAX && !open; i++)
                open = t->fds[i].kind == FDK_FILE && t->fds[i].slot == slot;
        t = t->next;
    } while (t != current && !open);
    irq_restore(flags);
    return open;
}

/* Is it any task's working directory? A slot under /media stands for
   a directory only as long as somebody needs it (kernel/media.c). */
int task64_slot_cwd(int slot)
{
    irqflags_t flags = irq_save();
    struct task64 *t = current;
    int stands = 0;
    if (t)
        do {
            stands = t->state != TASK_ZOMBIE && t->cwd == slot;
            t = t->next;
        } while (t != current && !stands);
    irq_restore(flags);
    return stands;
}

int task64_fd_close(int fd)
{
    if (fd < 0 || fd >= FD_MAX || current->fds[fd].kind == FDK_FREE)
        return -1;
    irqflags_t flags = irq_save();
    release(current, fd);
    irq_restore(flags);
    return 0;
}

/* Copying a number: this is how input and output are redirected. The
   destination is closed first, because it is usually zero or one. */
int task64_fd_dup2(int old, int fresh_one)
{
    if (old < 0 || old >= FD_MAX || fresh_one < 0 || fresh_one >= FD_MAX)
        return -1;
    if (current->fds[old].kind == FDK_FREE)
        return -1;
    if (old == fresh_one)
        return fresh_one;

    irqflags_t flags = irq_save();
    if (current->fds[fresh_one].kind != FDK_FREE)
        release(current, fresh_one);
    current->fds[fresh_one] = current->fds[old];
    current->fds[fresh_one].cloexec = 0;    /* a copy is open across exec */
    hold(&current->fds[fresh_one]);
    irq_restore(flags);
    return fresh_one;
}

/* Closes everything in the task's table - called when the last task
   holding the table ends. Without this a pipe would never see the end
   of its writers. */
void task64_fd_close_all(void)
{
    for (int i = 0; i < FD_MAX; i++)
        if (current->fds[i].kind != FDK_FREE)
            release(current, i);
}

int task64_fd_cloexec(int fd, int value)
{
    if (fd < 0 || fd >= FD_MAX || current->fds[fd].kind == FDK_FREE)
        return -1;
    if (value >= 0)
        current->fds[fd].cloexec = value ? 1 : 0;
    return (int)current->fds[fd].cloexec;
}

/* A program that starts another hands it some descriptors and not
   others; the ones it marked are not the new program's business. It
   matters more than tidiness: a parent learns that exec worked by a
   marked pipe closing (GLib's spawning, musl's posix_spawn) - kept
   open, the parent would wait until the child ended. */
void task64_fd_close_on_exec(void)
{
    irqflags_t flags = irq_save();
    for (int i = 0; i < FD_MAX; i++)
        if (current->fds[i].kind != FDK_FREE && current->fds[i].cloexec)
            release(current, i);
    irq_restore(flags);
}

/* A child inherits open files together with the position they stand
   at - just as it inherits memory. Pipes get one more owner in the
   process, because from now on two hold them. */
void task64_inherit_fds(struct task64 *child)
{
    irqflags_t flags = irq_save();
    for (int i = 0; i < FD_MAX; i++) {
        child->fds[i] = current->fds[i];
        hold(&child->fds[i]);
    }
    irq_restore(flags);
}

int task64_id(const struct task64 *t)
{
    return t ? t->id : -1;
}

int task64_count(void)
{
    irqflags_t flags = irq_save();
    int n = 0;
    struct task64 *t = current;
    do {
        n++;
        t = t->next;
    } while (t != current);
    irq_restore(flags);
    return n;
}

/* One row of the task list for a program in ring 3 - the same thing
   the shell's 'ps' prints, only readable rather than printed. The list
   a program shows is one refresh behind. */
int task64_ps(int index, struct psinfo64 *out)
{
    if (index < 0 || !out)
        return -1;

    irqflags_t flags = spin_lock_irq(&lock);
    struct task64 *t = current;
    int i = 0, found = 0;
    do {
        if (i == index) {
            out->pid = t->id;
            out->parent = t->parent;
            out->state = (int)t->state;
            out->anycore = t->anycore;
            /* Its own address space is what makes a process; a
               kernel thread runs in the kernel's. */
            out->ring3 = t->space ? 1 : 0;
            for (int k = 0; k < PS_NAME_MAX64 - 1; k++) {
                out->name[k] = t->name[k];
                if (!t->name[k])
                    break;
            }
            out->name[PS_NAME_MAX64 - 1] = '\0';
            found = 1;
            break;
        }
        i++;
        t = t->next;
    } while (t != current);
    spin_unlock_irq(&lock, flags);
    return found ? 0 : -1;
}

/* A row of Monitor's list: task_ps's and what it has used. The pages
   are counted on the first thread of a program only - its threads
   share them, and counting them on every thread would count them as
   often. */
int task64_stat(int index, struct procstat64 *out)
{
    if (index < 0 || !out)
        return -1;

    uint64_t space = 0;
    int found = 0;
    irqflags_t flags = spin_lock_irq(&lock);
    struct task64 *t = current;
    int i = 0;
    do {
        if (i == index) {
            out->pid = t->id;
            out->tgid = t->tgid;
            out->parent = t->parent;
            out->state = (int)t->state;
            out->ring3 = t->space ? 1 : 0;
            out->core_idle = t->idle_for_core >= 0;
            for (int k = 0; k < PS_NAME_MAX64 - 1; k++) {
                out->name[k] = t->name[k];
                if (!t->name[k])
                    break;
            }
            out->name[PS_NAME_MAX64 - 1] = '\0';
            out->cpu_ticks = t->cpu_ticks;
            out->net_bytes = t->net_bytes;
            if (t->tgid == t->id)
                space = t->space;
            found = 1;
            break;
        }
        i++;
        t = t->next;
    } while (t != current);
    spin_unlock_irq(&lock, flags);
    /* The walk happens outside the list's lock, which keeps interrupts
       off; the big lock the caller holds keeps the space from being
       freed under it, as every space is freed under it */
    out->mem_bytes = space ? paging64_space_bytes(space) : 0;
    return found ? 0 : -1;
}

void task64_dump(void)
{
    static const char *state_names[] = { "ready", "running", "sleeping",
                                         "zombie" };
    irqflags_t flags = irq_save();
    printk("  ID  STATE   NAME\n");
    struct task64 *t = current;
    do {
        printk("  %d   %s  %s%s\n", t->id, state_names[t->state], t->name,
               t == current ? " (current)" : "");
        t = t->next;
    } while (t != current);
    irq_restore(flags);
}
