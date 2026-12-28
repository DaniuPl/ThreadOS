#ifndef THREADOS_TASK64_H
#define THREADOS_TASK64_H

#include <stdint.h>

/* Kernel threads in long mode
 *
 * A circular list, preemption on every timer tick, and an idle thread
 * for when nobody else wants the processor. The context switch
 * (boot64/switch64.S) saves the six registers the calling convention
 * leaves to the callee.
 *
 * A process - an address space, descriptors, signals - is a task with
 * more of it filled in (proc64.c, signal64.c).
 */

struct task64;

void scheduler64_init(void);
/* A task that any core is allowed to run */
struct task64 *task64_create_anycore(const char *name,
                                      void (*entry)(void *), void *arg);

/* Has the scheduler started yet (a secondary core waits before it
   joins) */
/* From now on the current task may be run by any core */
void task_set_anycore(void);

int task_scheduler_ready(void);

/* A secondary core joins the scheduler. Does not return. */
void task_core_enter(int nr);

struct task64 *task64_create(const char *name, void (*entry)(void *),
                             void *arg);
void task64_yield(void);
void task64_sleep(uint32_t ms);
void task64_exit(void);
void task64_exit_code(int code);    /* the same, but with an exit code for the parent */
/* Ends every thread of the current program, this one last; the parent
   gets 'code'. Does not return. */
void task64_exit_group(int code);
/* Was the current thread ended by another one's task64_exit_group */
int task64_group_exiting(void);
/* exec: ends the program's other threads and waits for them; -1, with
   the code to end with, when this thread is to end instead */
int task64_exec_alone(int *code);
/* The current program's number: the id of its first thread */
int task64_tgid(void);

/* Sleeping until somebody wakes this task in particular (futexes).
   A waiter calls task64_block_prepare, puts itself where its waker
   looks, then task64_block; a task64_wake in between is not lost.
   task64_block also returns on a signal, or after 'ticks' timer ticks
   unless that is 0. */
void task64_block_prepare(void);
void task64_block(uint32_t ticks);
void task64_wake(struct task64 *t);

/* The machine asleep (kernel/suspend.c). 1: every program stops where it
   would go back to ring 3 - freeze_here, called there, returns when it
   may go on. The kernel's own threads are not touched. */
void task64_freeze(int on);
void task64_freeze_here(void);
struct task64 *task64_self(void);

/* A thread's C library: where to write zero (and wake a futex waiter)
   when the thread ends, and its FS base from its first instruction.
   Such a thread may run on any core. */
void task64_thread_setup(struct task64 *t, uint64_t clear_tid, uint64_t fs);

/* Waits for any of our own children to end. Returns its number and
   writes out the exit code; -1 = there is nothing to wait for. */
int task64_wait(int *code);

/* Waits for the one child with this number, and forgets the traces of
   the caller's other finished children: for a waiter that starts
   children it never collects (the kernel shell's 'runw'). Returns the
   number, or -1 when that child is gone without a trace. */
int task64_wait_for(int id, int *code);

/* The deepest living descendant of a task - it is the one holding the
   console and the one Ctrl+C belongs to, not the shell waiting for it */
int task64_foreground(int root);

/* A thread of the current process: the same address space, its own
   kernel stack. The space is freed by whichever of them ends last. */
struct task64 *task64_create_thread(const char *name, void (*entry)(void *),
                                    void *arg, uint64_t space);

/* Does the address lie in anonymous memory the process asked for and
   has now touched for the first time? The page fault handler asks. */
int task64_in_mmap(uint64_t addr);
int task64_in_exec(uint64_t addr);

/* Takes an address space into the current task's ownership and
   switches to it right away. It frees itself when the task ends. */
void task64_enter_space(uint64_t space, uint64_t kstack_top);

/* Names the space a new task will enter when it first runs (fork's
   child) as its own from now on, for those who look for the owners of
   its pages; the task still enters it itself. */
void task64_give_space(struct task64 *t, uint64_t space);

/* Replaces the space and hands back the old one - to be freed by the
   caller only after the processor has left it (exec) */
uint64_t task64_swap_space(uint64_t space, uint64_t kstack_top);

/* Changes the current task's name (after an exec it shows what is
   really running) */
void task64_rename(const char *name);

/* Kills the current task (a program error in ring 3). Does not
   return. */
void task64_kill_current(const char *why);
/* The same for a processor exception, with the address it was about
   (the page fault's, or where the program was) */
void task64_kill_fault(const char *why, uint64_t addr);
/* Signals. Sending merely marks a signal at a thread and wakes it, if
   it lets that signal through - it is delivered only by the return to
   ring 3. task64_signal is the kernel's own (Ctrl+C, the desktop, the
   shell), to a program; task64_kill a program's (SYS64_KILL): to the
   thread with number 'id' (tkill), or to the program, one of whose
   threads that lets the signal through takes it (kill). Signal 0 only
   asks. 1 = there is such a task. */
int task64_signal(int id, int sig);
int task64_kill(int id, int sig, int to_thread);
/* Is a signal waiting that the current task lets through */
int task64_signal_pending(void);
/* Takes the lowest such signal off the current task's pending set and
   says who sent it how (siginfo_t's si_pid and si_code), and the mask
   its handler's frame is to give back - the one from before
   sigsuspend while in it, which is also the task's mask again now.
   0 = none. */
int task64_take_signal(uint64_t *mask, int *from, int *code);
/* A fault of the current thread's own as a signal to it, delivered on
   the way back to the instruction: 0 when it has no handler or holds
   the signal back, and the fault is the kernel's to end. And, as the
   signal is taken, where the fault was (siginfo_t's si_addr) */
int task64_fault_signal(int sig, int code, uint64_t addr);
int task64_fault_addr(int sig, uint64_t *addr);
/* The current task's mask; SIGKILL and SIGSTOP are never held back */
uint64_t task64_sigmask(void);
void task64_set_sigmask(uint64_t mask);
/* Waits with 'mask' in place until a signal it lets through is to be
   delivered; the delivery gives the old mask back */
void task64_sigsuspend(uint64_t mask);
/* A program's sleep: cut short by a signal it lets through. The
   milliseconds left then (at least 1); 0 = it slept them all. */
uint32_t task64_sleep_signal(uint32_t ms);
/* fork: the child gets the handler and the mask */
void task64_inherit_signals(struct task64 *child);
void task64_set_sighandler(uint64_t handler, uint64_t restorer);
uint64_t task64_sighandler(void);
uint64_t task64_sigrestorer(void);
int task64_current_id(void);
int task64_id_current(void);

/* The task's virtual console (inherited from the parent) */
/* Handing pages out to disk when the PMM has no free frames left */
int task64_reclaim_page(void);
/* Programs' pages in the frames [lo, hi) handed out to disk: how many
   frames came free */
int task64_reclaim_frames(uint32_t lo, uint32_t hi);
/* The address spaces of the live tasks, each once, at most 'max' of
   them in 'out': how many */
int task64_spaces(uint64_t *out, int max);
/* Every page of every program that lies in the swap file brought back
   into memory (with the big lock held, and no new ones going out):
   how many came back, or -1 when one did not */
int task64_swap_in_all(void);

int task64_vc(void);

/* What the running task may do (USER_ADMIN / USER_PLAIN, see
   kernel/include/user.h). Inherited by every child. */
/* A wait that does not wait - see task64.c */
int task64_trywait(int id, int *code);

int task64_level(void);
void task64_set_level(int level);
int task64_level_of(int pid);
int task64_uid(void);
int task64_uid_of(int pid);
void task64_set_uid(int uid);
/* umask(2), handed from parent to child; and why the task's last file
   system call failed (FS_E*, Linux's errno numbers) */
int task64_umask(void);
void task64_set_umask(int mask);
int task64_fserr(void);
void task64_set_fserr(int err);
int *task64_fs_note(void);
void task64_set_identity_name(const char *name, int uid, int level, int cwd);
void task64_set_level_name(const char *name, int level);
void task64_kill_uid(int uid);
void task64_set_vc(int vc);
int task64_alive(int id);
/* How a program that has ended ended: its exit code, or -1 and why it
   was stopped (and the address of the fault, if that was it). 0 = it
   is not among the last few ends. */
int task64_end_of(int id, int *code, const char **why, uint64_t *addr);            /* is the task with this number alive */

/* The task's working directory - a child starts where the parent
   stood */
int task64_cwd(void);
void task64_set_cwd(int slot);

/* The program's heap: the kernel moves the limit, and the pages are
   allocated only by the page fault handler, on the first touch */
void task64_set_brk_base(uint64_t base);
void task64_set_brk(uint64_t brk);
uint64_t task64_brk(void);
/* The FS segment base of the running task (a C library's thread
   pointer); kept per task and loaded on every switch */
void task64_set_fsbase(uint64_t v);
uint64_t task64_brk_base(void);
int task64_in_heap(uint64_t addr);
void task64_inherit_brk(struct task64 *child);

/* --- Files mapped into memory --------------------------------------
 *
 * A file seen as memory: the program gets an address and the pages
 * appear under its fingers - just like the heap, only filled with
 * content from disk instead of zeros.
 *
 * We work the block numbers out once, when the mapping is set up, and
 * from then on read them through the block layer, bypassing the TFS
 * code. The reason is the same as with page swapping: TFS has one
 * shared buffer for a block, and a page fault can land in the middle
 * of any file operation.
 *
 * MMAP_FILES says how many mappings one process may have at a time. */
#define MMAP_FILES 4

/* Sets up a mapping: remembers its source inode, address range and
   block numbers so writeback can recheck access. Returns 0 or -1. */
int task64_mmap_add(uint64_t start, uint64_t end, uint32_t size,
                      uint32_t *blocks, uint32_t nblocks_of, int file_slot,
                      uint32_t write);

/* Does the address belong to one of the mappings. If so, it writes out
   the TFS block number, how many bytes of the file are left from that
   point and whether the mapping is writable. */
int task64_mmap_find(uint64_t addr, uint32_t *first_block,
                       uint32_t *nbytes, uint32_t *write);

/* A description of the current process's i-th mapping (0 = a free
   entry) - for flushing dirty pages, which walks them in turn. */
int task64_mmap_info(int i, uint64_t *start, uint64_t *end,
                     uint32_t *size, uint32_t *write, int *file_slot);

/* The TFS block number at the given index in the mapping covering an
   address */
uint32_t task64_mmap_block(uint64_t addr, uint32_t index);

/* Cleanup: on exec and at the end of a task */
void task64_mmap_release(void);
void task64_mmap_inherit(struct task64 *child);

/* The next free address in the process's mapping area */
uint64_t task64_mmap_next(void);
void task64_set_mmap_next(uint64_t adr);
uint64_t task64_exec_next(void);
void task64_set_exec_next(uint64_t adr);

/* Descriptors of open files - the table belongs to the task */
/* The kind of thing sitting under a number (has to match task64.c) */
#define FDK_FREE   0
#define FDK_FILE    1
#define FDK_POTOK_R 2
#define FDK_POTOK_W 3
#define FDK_USOCK   4                /* an end of a Unix socket pair (kernel/ipc.c) */
#define FDK_MEMFD   5                /* shared memory with a descriptor (kernel/ipc.c) */
#define FDK_NULL    6                /* /dev/null: reads end at once, writes vanish */

/* What a descriptor number stands for. Public because a descriptor can
   travel: kernel/ipc.c carries copies of these from one process to another */
struct fd_entry {
    int kind;
    int slot;                    /* a TFS inode, a pipe, a socket end, a memfd */
    uint64_t pos;                /* where this particular reader stands */
    uint32_t cloexec;            /* closed by exec (FD_CLOEXEC) */
};

/* For kernel/ipc.c: a copy of descriptor 'fd' with its own hold on what it
   stands for (0, or -1 for no such descriptor); a copy put into the
   current table, the hold going with it (the number, or -1 when the
   table is full - the hold is then let go); a copy's hold let go */
int task64_fd_copy(int fd, struct fd_entry *out);
int task64_fd_install(const struct fd_entry *e);
void task64_fd_drop(struct fd_entry *e);

int task64_fd_open(int slot);        /* returns a descriptor number or -1 */
int task64_slot_open(int slot);      /* is the inode open anywhere */
int task64_slot_cwd(int slot);       /* is it any task's working directory */
int task64_fd_new(int kind, int slot);   /* the first free number, or -1 */
int task64_fd_kind(int fd);
int task64_fd_dup2(int old, int fresh_one);
void task64_fd_close_all(void);

/* FD_CLOEXEC: 'value' -1 asks, 0 or 1 sets; the flag (0/1), or -1 for
   no such descriptor. exec closes the marked ones
   (task64_fd_close_on_exec). */
int task64_fd_cloexec(int fd, int value);
void task64_fd_close_on_exec(void);
int task64_fd_slot(int fd);          /* TFS inode / pipe number */
uint64_t *task64_fd_pos_at(int fd);
uint64_t task64_fd_pos(int fd);
void task64_fd_advance(int fd, uint32_t n);
int task64_fd_seek(int fd, uint64_t pos);
int task64_fd_close(int fd);
void task64_inherit_fds(struct task64 *child);

int  task64_id(const struct task64 *t);
int  task64_count(void);            /* how many tasks are on the list */
void task64_dump(void);

/* The task list as a program sees it - the layout matches struct
   psinfo in user64/usys64.h, which hands it to ring 3 as it is. */
#define PS_NAME_MAX64 16
struct psinfo64 {
    int pid;
    int parent;
    int state;
    int anycore;
    int ring3;
    char name[PS_NAME_MAX64];
};
int task64_ps(int index, struct psinfo64 *out);

/* What Monitor shows of a task: SYS64_PROCSTAT's row, as struct
   procstat in user64/usys64.h has it. cpu_ticks are timer ticks (100
   a second on each core) it was found running on; mem_bytes the pages
   of its address space, on a program's first thread only; net_bytes
   what went through its sockets. */
struct procstat64 {
    int pid;
    int tgid;
    int parent;
    int state;
    int ring3;
    int core_idle;               /* a core's idle thread */
    char name[PS_NAME_MAX64];
    uint64_t cpu_ticks;
    uint64_t mem_bytes;
    uint64_t net_bytes;
};
int task64_stat(int index, struct procstat64 *out);
/* A core's timer ticks, and those it had work in */
void task64_core_ticks(int core, uint64_t *ticks, uint64_t *busy);
/* Bytes through a socket, charged to the calling thread */
void task64_net_bytes(int64_t n);

#endif
