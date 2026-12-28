/* System call handling in long mode
 *
 * The syscall/sysret instructions have to be enabled first, and the
 * processor told three things:
 *
 *   EFER.SCE - permission to use these instructions at all,
 *   STAR     - which selectors to build the segments from on entry
 *              and on return,
 *   LSTAR    - what address to jump to,
 *   SFMASK   - which flags to clear on entry; we clear IF so that the
 *              kernel starts work with interrupts off, just as with a
 *              gate.
 */

#include "../kernel/include/initrd.h"
#include "../kernel/include/sem.h"
#include <stdint.h>
#include <stddef.h>
#include "syscall64.h"
#include "../kernel/include/video.h"
#include "../kernel/include/smp.h"
#include "../kernel/include/user.h"
#include "../kernel/include/install.h"
#include "../kernel/include/backlight.h"
#include "../kernel/include/power.h"
#include "../kernel/include/hda.h"
#include "../kernel/include/sound.h"
#include "../kernel/include/clip.h"
#include "../kernel/include/config.h"
#include "../kernel/include/biglock.h"
#include "gdt64.h"
#include "task64.h"
#include "paging64.h"
#include "../kernel/include/pmm.h"
#include "../kernel/include/string.h"
#include "../kernel/include/printk.h"
#include "../kernel/include/pit.h"
#include "../kernel/include/isr.h"
#include "proc64.h"
#include "futex64.h"
#include "signal64.h"
#include "keyboard64.h"
#include "../kernel/include/fs.h"
#include "../kernel/include/heap.h"
#include "elf64.h"
#include "pipe64.h"
#include "../kernel/include/net.h"
#include "../kernel/include/netdev.h"
#include "../kernel/include/blk.h"
#include "../kernel/include/tcp.h"
#include "../kernel/include/desktop.h"
#include "../kernel/include/shm.h"
#include "../kernel/include/pci.h"
#include "../kernel/include/pci_info.h"
#include "../kernel/include/bt.h"
#include "../kernel/include/bt_info.h"
#include "../kernel/include/iwlwifi.h"
#include "../kernel/include/wifi_info.h"
#include "../kernel/include/devices.h"
#include "../kernel/include/uvc.h"
#include "../kernel/include/cam_info.h"
#include "../kernel/include/ipc.h"
#include "../kernel/include/mic_info.h"
#include "../kernel/include/rtc.h"
#include "../kernel/include/random.h"
#include "../kernel/include/vol.h"
#include "../kernel/include/media.h"
#include "../kernel/include/fat.h"

#define USER_AUTH_WINDOW_TICKS 30000u
static int auth_pid = -1;
static int auth_uid = -1;
static uint32_t auth_tick;

/* A password given is the program's that asked for it: every thread
   of it, since they share its memory and so whatever one of them may
   do, the others can make it do (the installer's step runs in a thread
   while the window's thread draws) */
static void auth_remember(void)
{
    auth_pid = task64_tgid();
    auth_uid = task64_uid();
    auth_tick = pit_ticks();
}

static void auth_forget_current(void)
{
    if (task64_tgid() == auth_pid)
        auth_pid = -1;
}

static int auth_recent(void)
{
    return auth_pid == task64_tgid() && auth_uid == task64_uid() &&
           (uint32_t)(pit_ticks() - auth_tick) <= USER_AUTH_WINDOW_TICKS;
}

#define MSR_EFER   0xC0000080
#define MSR_STAR   0xC0000081
#define MSR_LSTAR  0xC0000082
#define MSR_SFMASK 0xC0000084
#define MSR_KERNEL_GS 0xC0000102

#define EFER_SCE   (1u << 0)
#define RFLAGS_IF  0x200

extern void syscall64_entry(void);

/* The core's data block, seen by the entry stub through the GS
   register. The layout has to match boot64/syscall64.S. A cache line
   each: the stub writes the scratch cell on every system call, and
   cores sharing a line made two processes calling the kernel on two
   cores wait for each other's line - by how much depended on where an
   unrelated variable of .data put the array's start. */
struct core_syscall {
    uint64_t kernel_rsp;     /* offset 0 */
    uint64_t scratch;        /* offset 8 */
    uint8_t pad[48];
};
extern struct core_syscall syscall64_blocks[];
_Static_assert(sizeof(struct core_syscall) == 64,
               "the stub's array has a cache line per core");

static int user_ran;
static uint32_t user_cs;
static int user_exited;
static int user_status;
static int user_exits, user_failures;

static void wrmsr(uint32_t msr, uint64_t value)
{
    __asm__ volatile("wrmsr"
                     : : "c"(msr), "a"((uint32_t)value),
                         "d"((uint32_t)(value >> 32)));
}

static uint64_t rdmsr(uint32_t msr)
{
    uint32_t low, high;
    __asm__ volatile("rdmsr" : "=a"(low), "=d"(high) : "c"(msr));
    return ((uint64_t)high << 32) | low;
}

/* Called on EVERY core: all these registers are its own. A core that
   does not set them will not accept the syscall instruction at all. */
void syscall64_init(void)
{
    wrmsr(MSR_EFER, rdmsr(MSR_EFER) | EFER_SCE);

    /* Pointer to this core's block. The entry stub reaches for it
       through swapgs - the only way with no free register. */
    wrmsr(MSR_KERNEL_GS,
          (uint64_t)(uintptr_t)&syscall64_blocks[smp_core()]);

    /* Bits 47-32: the kernel code selector on entry.
       Bits 63-48: the base from which sysret builds the program's
       selectors - data is base + 8, code is base + 16. That is why we
       write the kernel DATA selector here, not the user code one. */
    wrmsr(MSR_STAR, ((uint64_t)GDT64_KERNEL_DATA << 48) |
                    ((uint64_t)GDT64_KERNEL_CODE << 32));
    wrmsr(MSR_LSTAR, (uint64_t)(uintptr_t)syscall64_entry);
    wrmsr(MSR_SFMASK, RFLAGS_IF);
}

void syscall64_set_kernel_stack(uint64_t rsp)
{
    syscall64_blocks[smp_core()].kernel_rsp = rsp;
    gdt64_set_kernel_stack(rsp);   /* the same for interrupts from ring 3 */
}

int syscall64_user_ran(void)
{
    return user_ran;
}

uint32_t syscall64_user_cs(void)
{
    return user_cs;
}

int syscall64_user_exited(void)
{
    return user_exited;
}

int syscall64_user_status(void)
{
    return user_status;
}

int syscall64_user_exits(void)
{
    return user_exits;
}

int syscall64_user_failures(void)
{
    return user_failures;
}

void syscall64_forget_user(void)
{
    user_ran = 0;
    user_cs = 0;
    user_exited = 0;
    user_status = 0;
    user_exits = 0;
    user_failures = 0;
}

/* Called from the stub in boot64/syscall64.S.
 *
 * The stub lays down exactly the frame an interrupt lays down and
 * passes a pointer to it. The call number is in RAX, the arguments in
 * RDI and RSI, and the result goes back where the program looks for it
 * - into the frame's rax field, because that is what the processor
 * restores the registers from on return.
 *
 * Pointers from ring 3 must not be taken on trust: before the kernel
 * reads anything through them, it asks the page tables whether the
 * program has any right to reach there at all. Without that it would
 * be enough to pass a kernel memory address to have it printed out.
 * Where the kernel WRITES, it asks paging64_user_writable instead: a
 * read() into the program's own code passes the first question, and
 * the write that followed would stop the whole system. */
/* A short name from program memory into a buffer of cap bytes.
   Returns 0 or -1. */
static int name_from_ring3(uint64_t ptr, uint64_t len, char *out,
                           uint64_t cap)
{
    if (len == 0 || len >= cap || !paging64_user_range(ptr, len))
        return -1;
    const char *src = (const char *)(uintptr_t)ptr;
    for (uint64_t i = 0; i < len; i++)
        out[i] = src[i];
    out[len] = '\0';
    return 0;
}

/* What a file call answers in the new calls: -errno (Linux's numbers)
   when it failed. Every file call leaves its reason with the task, for
   SYS64_FSERRNO - the older calls answer only -1. */
static int64_t fs_answer(int r)
{
    int e = r < 0 ? (fs_errno() ? fs_errno() : FS_EIO) : 0;
    task64_set_fserr(e);
    return r < 0 ? -(int64_t)e : r;
}

static int fs_noted(int r)
{
    task64_set_fserr(r < 0 ? (fs_errno() ? fs_errno() : FS_EIO) : 0);
    return r;
}

/* A file system's answer about a file in the shape programs read */
static void stat_out(const struct fs_stat *st, struct stat64k *out)
{
    memset(out, 0, sizeof(*out));
    out->type = st->type == FS_T_DIR ? DT2_DIR
                : st->type == FS_T_LINK ? DT2_LINK : DT2_FILE;
    out->mode = st->mode;
    out->size = st->size;
    out->ino = st->ino;
    out->uid = (uint32_t)st->owner;
    out->gid = st->gid;
    out->nlink = st->nlink ? st->nlink : 1;
    out->blksize = fs_block_size();
    out->atime = st->atime;
    out->mtime = st->mtime;
    out->ctime = st->ctime;
    out->blocks = st->blocks512 ? st->blocks512
                  : out->blksize ? (st->size + out->blksize - 1) /
                                       out->blksize * (out->blksize / 512)
                                 : 0;
}

/* A path from program memory, up to FS_PATH_MAX with its NUL, onto the
   heap (kfree it): a path that long has no place on a kernel stack of
   16 KiB, two of them in a rename even less. NULL when it does not fit
   or is not the program's memory. */
static char *path_from_ring3(uint64_t ptr, uint64_t len)
{
    if (len == 0 || len >= FS_PATH_MAX || !paging64_user_range(ptr, len))
        return 0;
    char *p = kmalloc(len + 1);
    if (p && name_from_ring3(ptr, len, p, len + 1) < 0) {
        kfree(p);
        return 0;
    }
    return p;
}

/* A zero-terminated string from program memory into the kernel. We do
   not know the length up front, so every byte has to be checked
   separately: the string may reach the last byte of a mapping and not
   one further. Returns 0, or -1 when the string runs past the
   program's memory or does not fit in the buffer. */
static int text_from_ring3(uint64_t ptr, char *out, int max);

/* SYS64_VOLUME: a stick's FAT for a program (kernel/vol.c). Every path
   is copied in first; every buffer is the program's own, checked, before
   FAT reads into it or writes from it */
static int64_t volume_call(uint64_t op, uint64_t a2, uint64_t a3, uint64_t a4)
{
    char path[256];
    if (op == VOL64_LIST) {
        int max = (int)a3;
        if (max <= 0 || max > 16 ||
            !paging64_user_writable(a2, (uint64_t)max * sizeof(struct vol_info)))
            return -1;
        return vol_list((struct vol_info *)(uintptr_t)a2, max);
    }
    if (op == VOL64_MOUNT)
        return vol_mount((int)a2, (uint32_t)a3);
    if (op == VOL64_UMOUNT) {
        vol_umount();
        return 0;
    }
    /* These two lock for themselves: the case below calls this without
       the volumes held */
    if (op == VOL64_FORMAT) {
        char name[48];
        if (text_from_ring3(a4, name, sizeof(name)) < 0)
            return -FS_EINVAL;
        return media_format((uint32_t)a2, (int)a3, name);
    }
    if (op == VOL64_MEDIA) {
        /* Filled before it is copied out */
        struct media_info said;
        if (!paging64_user_writable(a3, sizeof(said)))
            return -1;
        if (media_info((int)a2, &said, a4 != 0) != 1)
            return 0;
        memcpy((void *)(uintptr_t)a3, &said, sizeof(said));
        return 1;
    }
    if (op > VOL64_UNLINK || text_from_ring3(a2, path, sizeof(path)) < 0)
        return -1;
    switch (op) {
    case VOL64_STAT:
        if (!paging64_user_writable(a3, sizeof(struct vol_entry)))
            return -1;
        return vol_stat(path, (struct vol_entry *)(uintptr_t)a3);
    case VOL64_DIR:
        if (!paging64_user_writable(a4, sizeof(struct vol_entry)))
            return -1;
        return vol_dir(path, (int)a3, (struct vol_entry *)(uintptr_t)a4);
    case VOL64_READ: {
        struct { uint32_t off, len; uint64_t buf; } rq;
        if (!paging64_user_range(a3, sizeof(rq)))
            return -1;
        rq = *(const typeof(rq) *)(uintptr_t)a3;
        if (rq.len > (16u << 20) || !paging64_user_writable(rq.buf, rq.len))
            return -1;
        return vol_read(path, rq.off, (void *)(uintptr_t)rq.buf, rq.len);
    }
    case VOL64_WRITE:
        if (a4 > (64u << 20) || !paging64_user_range(a3, a4))
            return -1;
        return vol_write(path, (const void *)(uintptr_t)a3, (uint32_t)a4);
    case VOL64_MKDIR:
        return vol_mkdir(path);
    case VOL64_UNLINK:
        return vol_unlink(path);
    }
    return -1;
}

static int text_from_ring3(uint64_t ptr, char *out, int max)
{
    for (int i = 0; i < max - 1; i++) {
        if (!paging64_user_range(ptr + (uint64_t)i, 1))
            return -1;
        out[i] = *(const char *)(uintptr_t)(ptr + (uint64_t)i);
        if (!out[i])
            return 0;
    }
    out[max - 1] = '\0';
    return 0;
}

/* Drawing commands passed by the program. The layout has to match the
   one in user64/usys64.h - in long mode a pointer is eight bytes wide
   and needs alignment, hence the hole after the three numbers. */
struct win_rect_cmd64 {
    int32_t x, y, w, h, color;
};
struct win_text_cmd64 {
    int32_t x, y, color;
    uint64_t text;
};
struct win_event64 {
    int32_t typ;
    int32_t x, y;
    int32_t val;
};

/* A socket description passed by the program. The layout has to match
   the one in user64/usys64.h. */
struct udp_info {
    int sock;
    uint32_t ip;
    uint16_t port;
    uint16_t _padding;
    uint32_t timeout;
};

static void handle(struct regs *r);

/* A wait cut short by a signal is made again after the handler, as
   Linux does for a handler with SA_RESTART - the only kind a program
   here has: the frame goes back onto the syscall instruction (0F 05,
   two bytes) with the call's number, its arguments still where they
   were. Should no handler run after all, the call is simply made
   again. */
static void again(struct regs *r, uint64_t nr)
{
    r->rip -= 2;
    r->rax = nr;
}

/* Sockets belong to a program, not to one of its threads: a C library
   opens a connection in one thread and reads it in another. The kernel
   closes those of a program that has ended. */
static int net_owner(void)
{
    return task64_tgid();
}

/* SYS64_TCP_ADDR's answer */
struct tcp_addr_info {
    uint32_t remote_ip;
    uint16_t remote_port;
    uint16_t local_port;
};

/* Entry from the stub. We deliver the signal just before returning -
   then and only then does the frame describe the program, not the
   kernel. */
/* --- which calls do not need the big kernel lock ------------------
 *
 * There is one lock for the whole kernel and every entry from ring 3
 * takes it, because the drivers, the file system and page swapping
 * were written for a single core and quietly count on it. But not
 * every call reaches there. The ones below touch ONLY the calling
 * task's state and things that have locks of their own - two cores can
 * be inside them at once and nothing comes of it.
 *
 * The list is short and explicit on purpose: adding a call to it is a
 * promise that it was read to the end, together with whatever it calls
 * further on. The default answer is "with the lock" and that is how it
 * should stay.
 */
static int lockless(uint64_t nr)
{
    switch (nr) {
    case SYS64_GETPID:   /* own number, a single task field */
    case SYS64_GETTGID:  /* the same */
    case SYS64_NCORES:   /* a counter set once, at boot */
    case SYS64_TICKS:    /* the timer interrupt counter, a single word */
    case SYS64_RING:     /* own code selector from the interrupt frame */
    case SYS64_CORE:    /* a question to our own local APIC */
    case SYS64_SLEEP:    /* our own "wake me up" and the scheduler, which
                            has a lock of its own - and across a context
                            switch the big lock is not held anyway */
        return 1;
    default:
        return 0;
    }
}

/* A system call comes from ring 3, so it takes the big kernel lock:
   a program may run on any core, but inside the kernel there is to be
   one at a time. The syscall instruction does not go through the
   interrupt table, so this is the only place where that can be done
   for it. */
void syscall64_handler(struct regs *r)
{
    if (lockless(r->rax)) {
        handle(r);
        if ((r->cs & 3) == 3)
            task64_freeze_here();
        /* A signal changes the program's stack and return address - that
           is no longer work "on our own only". We take the lock only
           when there really is something to deliver, though. */
        if ((r->cs & 3) == 3 && task64_signal_pending()) {
            biglock_enter();
            signal64_deliver(r);
            biglock_leave();
        }
        return;
    }

    biglock_enter();
    handle(r);
    if ((r->cs & 3) == 3) {
        task64_freeze_here();
        signal64_deliver(r);
    }
    biglock_leave();
}

static void handle(struct regs *r)
{
    /* The fourth argument travels in R10, not in RCX: the syscall
       instruction writes the return address into RCX, so RCX has no
       chance of carrying an argument. Linux does the same and for the
       same reason. */
    uint64_t nr = r->rax, a1 = r->rdi, a2 = r->rsi, a3 = r->rdx,
             a4 = r->r10;

    switch (nr) {
    case SYS64_WRITE: {
        const char *buf = (const char *)(uintptr_t)a2;
        if (a3 > 4096)
            a3 = 4096;               /* clamp first, check second -
                                        otherwise a length of the order
                                        of billions of pages would tie
                                        the kernel up for good */
        if (!paging64_user_range(a2, a3)) {
            printk("[kernel] write: the pointer %x does not belong to the program\n",
                   (uint32_t)a2);
            r->rax = (uint64_t)-1;
            return;
        }
        /* Where a write goes is decided by the KIND of the descriptor,
           not by its number. One with no redirection is the console -
           but after a dup2 it may be the end of a pipe, and the program
           does not see that. */
        int kind = task64_fd_kind((int)a1);
        if (kind == FDK_FREE) {
            if (a1 != FD_STDOUT) {
                r->rax = (uint64_t)-1;
                return;
            }
            for (uint64_t i = 0; i < a3; i++)
                printk("%c", buf[i]);
            r->rax = a3;
            return;
        }
        if (kind == FDK_POTOK_W) {
            int n = pipe64_write(task64_fd_slot((int)a1), buf, (uint32_t)a3);
            if (n == PIPE64_EINTR)
                again(r, nr);
            else
                r->rax = (uint64_t)(int64_t)n;
            return;
        }
        if (kind == FDK_USOCK) {
            long n = usock64_write(task64_fd_slot((int)a1), buf, (uint32_t)a3);
            if (n == -IPC_EINTR)
                again(r, nr);
            else
                r->rax = (uint64_t)(int64_t)(n < 0 ? -1 : n);
            return;
        }
        if (kind == FDK_NULL) {
            r->rax = a3;             /* taken, and gone */
            return;
        }
        if (kind == FDK_MEMFD) {
            long n = memfd64_rw(task64_fd_slot((int)a1), task64_fd_pos((int)a1),
                                (void *)buf, (uint32_t)a3, 1);
            if (n > 0)
                task64_fd_advance((int)a1, (uint32_t)n);
            r->rax = (uint64_t)(int64_t)(n < 0 ? -1 : n);
            return;
        }
        if (kind != FDK_FILE) {
            r->rax = (uint64_t)-1;   /* write into the read end */
            return;
        }
        int slot = task64_fd_slot((int)a1);
        /* A file behind descriptor ONE is a redirected stdout, and a
           redirected stdout is shared: the program and everything it
           starts write into it. Each of them keeps an offset of its
           own, so the only place they can all agree on is the end -
           otherwise a shell's next prompt lands on top of what its
           child has just written. */
        uint64_t at = task64_fd_pos((int)a1);
        /* Any other file is written without the big kernel lock, from
           a copy taken now, while the program's pages are surely in
           memory (fs_write_away). The end of a shared stdout is not: it
           is looked up and written in one step. */
        uint64_t *pos = task64_fd_pos_at((int)a1);
        void *copy = a1 != FD_STDOUT && pos && a3 ? kmalloc((uint32_t)a3) : 0;
        if (copy) {
            memcpy(copy, buf, (uint32_t)a3);
            int n = fs_write_away(slot, pos, copy, (uint32_t)a3);
            kfree(copy);
            r->rax = (uint64_t)(int64_t)n;
            return;
        }
        if (a1 == FD_STDOUT) {
            int64_t sz = fs_size(slot);
            at = sz > 0 ? (uint64_t)sz : 0;
        }
        int n = fs_write_at(slot, at, buf, (uint32_t)a3);
        if (n > 0)
            task64_fd_seek((int)a1, at + (uint64_t)n);
        r->rax = (uint64_t)(int64_t)n;
        return;
    }
    case SYS64_EXIT:
        /* a thread that ends leaves its program's password as it was */
        if (task64_current_id() == task64_tgid())
            auth_forget_current();
        user_status = (int)a1;
        user_exited = 1;
        user_exits++;
        if (a1)
            user_failures++;
        task64_exit_code((int)a1);   /* does not return - the scheduler goes on */
        return;
    case SYS64_RING:                 /* the program says which ring it is in */
        user_cs = (uint32_t)a1;
        user_ran = 1;
        r->rax = 0;
        return;
    case SYS64_SLEEP: {
        if (!a1) {
            task64_yield();          /* a sleep of nothing gives up the turn */
            r->rax = 0;
            return;
        }
        uint32_t left = task64_sleep_signal((uint32_t)a1);
        if (left) {
            r->rdi = left;           /* the rest of it, after the handler */
            again(r, nr);
            return;
        }
        r->rax = 0;
        return;
    }
    case SYS64_TICKS:
        r->rax = pit_ticks();
        return;
    case SYS64_FORK:
        r->rax = (uint64_t)proc64_fork(r);
        return;
    case SYS64_EXEC:
        /* On success it does not return where it was called from: the
           frame already describes the new program and the old one does
           not exist */
        r->rax = (uint64_t)proc64_exec(r, (const char *)(uintptr_t)a1,
                                       a2, a3);
        return;
    case SYS64_WAIT: {
        int code = 0;
        int id = task64_wait(&code);
        if (id == -2) {
            again(r, nr);
            return;
        }
        /* A bad pointer loses the exit code and nothing else: the child
           has been collected by now, so the caller still gets its id -
           returning here without one left the call's own number in rax,
           and the program took that for a child. */
        if (id >= 0 && a1 && paging64_user_writable(a1, sizeof(int)))
            *(int *)(uintptr_t)a1 = code;
        r->rax = (uint64_t)(int64_t)id;
        return;
    }
    case SYS64_READ: {
        if (a3 > 4096)
            a3 = 4096;
        if (!paging64_user_writable(a2, a3)) {
            printk("[kernel] read: the pointer %x does not belong to the program\n",
                   (uint32_t)a2);
            r->rax = (uint64_t)-1;
            return;
        }
        int kind = task64_fd_kind((int)a1);
        if (kind == FDK_FREE) {
            if (a1 != FD_STDIN) {
                r->rax = (uint64_t)-1;
                return;
            }
            int n = keyboard64_read((char *)(uintptr_t)a2, (uint32_t)a3);
            r->rax = (uint64_t)(int64_t)n;
            return;
        }
        if (kind == FDK_POTOK_R) {
            int n = pipe64_read(task64_fd_slot((int)a1),
                                (char *)(uintptr_t)a2, (uint32_t)a3);
            if (n == PIPE64_EINTR)
                again(r, nr);
            else
                r->rax = (uint64_t)(int64_t)n;
            return;
        }
        if (kind == FDK_USOCK) {
            long n = usock64_read(task64_fd_slot((int)a1),
                                  (void *)(uintptr_t)a2, (uint32_t)a3);
            if (n == -IPC_EINTR)
                again(r, nr);
            else
                r->rax = (uint64_t)(int64_t)(n < 0 ? -1 : n);
            return;
        }
        if (kind == FDK_NULL) {
            r->rax = 0;              /* the end of nothing */
            return;
        }
        if (kind == FDK_MEMFD) {
            long n = memfd64_rw(task64_fd_slot((int)a1), task64_fd_pos((int)a1),
                                (void *)(uintptr_t)a2, (uint32_t)a3, 0);
            if (n > 0)
                task64_fd_advance((int)a1, (uint32_t)n);
            r->rax = (uint64_t)(int64_t)(n < 0 ? -1 : n);
            return;
        }
        if (kind != FDK_FILE) {
            r->rax = (uint64_t)-1;   /* read from the write end */
            return;
        }
        int slot = task64_fd_slot((int)a1);
        /* Read without the big kernel lock into a buffer of ours, and
           handed over once it is ours again: the program's page may
           have gone out to the swap file meanwhile, and the look below
           brings it back */
        uint64_t *pos = task64_fd_pos_at((int)a1);
        void *copy = pos && a3 ? kmalloc((uint32_t)a3) : 0;
        if (copy) {
            int n = fs_read_away(slot, pos, copy, (uint32_t)a3);
            if (n > 0 && !paging64_user_writable(a2, (uint64_t)n))
                n = -1;
            if (n > 0)
                memcpy((void *)(uintptr_t)a2, copy, (uint32_t)n);
            kfree(copy);
            r->rax = (uint64_t)(int64_t)n;
            return;
        }
        int n = fs_read_at(slot, task64_fd_pos((int)a1),
                           (void *)(uintptr_t)a2, (uint32_t)a3);
        if (n > 0)
            task64_fd_advance((int)a1, (uint32_t)n);
        r->rax = (uint64_t)(int64_t)n;
        return;
    }
    case SYS64_PREAD:
    case SYS64_PWRITE: {
        /* pread and pwrite: at a4, with the descriptor's own place left
           where it is. A C library that made them of lseek, read and
           lseek had two threads reading one file move each other's
           place between the three - HotSpot reads every class it loads
           out of lib/modules so, from whichever thread wants it. */
        int write = nr == SYS64_PWRITE;
        if (a3 > 4096)
            a3 = 4096;
        if (write ? !paging64_user_range(a2, a3)
                  : !paging64_user_writable(a2, a3)) {
            r->rax = (uint64_t)-1;
            return;
        }
        int kind = task64_fd_kind((int)a1);
        if (kind == FDK_NULL) {
            r->rax = write ? a3 : 0;
            return;
        }
        if (kind == FDK_MEMFD) {
            long n = a4 + a3 < a4 || a4 + a3 > 0xFFFFFFFFULL
                         ? -1
                         : memfd64_rw(task64_fd_slot((int)a1), (uint32_t)a4,
                                      (void *)(uintptr_t)a2, (uint32_t)a3,
                                      write);
            r->rax = (uint64_t)(int64_t)(n < 0 ? -1 : n);
            return;
        }
        if (kind != FDK_FILE) {
            r->rax = (uint64_t)-2;   /* no place to read at: ESPIPE */
            return;
        }
        int slot = task64_fd_slot((int)a1);
        uint64_t at = a4;
        /* Through a copy, without the big kernel lock, as read and
           write do: the program's page may go to the swap file in the
           meantime */
        void *copy = a3 ? kmalloc((uint32_t)a3) : 0;
        int n;
        if (copy) {
            if (write)
                memcpy(copy, (const void *)(uintptr_t)a2, (uint32_t)a3);
            n = write ? fs_write_away(slot, &at, copy, (uint32_t)a3)
                      : fs_read_away(slot, &at, copy, (uint32_t)a3);
            if (!write && n > 0) {
                if (paging64_user_writable(a2, (uint64_t)n))
                    memcpy((void *)(uintptr_t)a2, copy, (uint32_t)n);
                else
                    n = -1;
            }
            kfree(copy);
        } else {
            n = write ? fs_write_at(slot, at, (const void *)(uintptr_t)a2,
                                    (uint32_t)a3)
                      : fs_read_at(slot, at, (void *)(uintptr_t)a2,
                                   (uint32_t)a3);
        }
        r->rax = (uint64_t)(int64_t)n;
        return;
    }
    case SYS64_OPEN: {
        char *name = path_from_ring3(a1, a2);
        if (!name) {
            r->rax = (uint64_t)-1;
            return;
        }

        /* The system's own files may be read by anybody; opening one
           to create or truncate it is changing the system. */
        if (a3 && user_is_system_file(name) &&
            task64_level() != USER_ADMIN) {
            kfree(name);
            r->rax = (uint64_t)-2;              /* not allowed */
            return;
        }

        int slot = fs_noted(fs_open(task64_cwd(), name,
                                    (int)(a3 & OPEN64_CREATE)));
        kfree(name);
        if (slot < 0) {
            r->rax = (uint64_t)-1;
            return;
        }
        if (a3 & OPEN64_TRUNC)
            fs_truncate(slot);
        r->rax = (uint64_t)(int64_t)task64_fd_open(slot);
        return;
    }
    case SYS64_SBRK: {
        /* We return the old limit - the program gets the address it may
           start writing from. A shift of zero is the question "where am
           I". */
        int64_t delta = (int64_t)a1;
        uint64_t old_one = task64_brk();
        if (!old_one) {
            r->rax = (uint64_t)-1;
            return;
        }
        uint64_t fresh = old_one + (uint64_t)delta;
        if (fresh < task64_brk_base() || fresh >= USER64_TOP) {
            r->rax = (uint64_t)-1;   /* below its own memory or into the stack */
            return;
        }
        /* Shrinking gives the pages back at once - otherwise the memory
           would return to the pool only together with the whole
           process */
        for (uint64_t va = fresh & ~0xFFFULL; va + 4096 <= old_one;
             va += 4096) {
            if (va < fresh)
                continue;
            uint64_t f = paging64_unmap(va);
            if (f)
                pmm_free_frame(f);
        }
        task64_set_brk(fresh);
        r->rax = old_one;
        return;
    }
    case SYS64_MKDIR: {
        char *name = path_from_ring3(a1, a2);
        r->rax = (uint64_t)(int64_t)(name ? fs_noted(fs_mkdir(task64_cwd(),
                                                              name)) : -1);
        kfree(name);
        return;
    }
    case SYS64_CHDIR: {
        char *name = path_from_ring3(a1, a2);
        int fresh_one = FS_ROOT;
        int ok = name &&
                 fs_noted(fs_chdir(task64_cwd(), name, &fresh_one)) == 0;
        kfree(name);
        if (!ok) {
            r->rax = (uint64_t)-1;
            return;
        }
        task64_set_cwd(fresh_one);
        r->rax = 0;
        return;
    }
    case SYS64_GETCWD: {
        /* The path is put together here before it is copied out: a
           chain of directories deep enough is longer than any fixed
           buffer, and this one once sat on the kernel's stack with
           nothing to stop the names running past it */
        char *path = kmalloc(FS_PATH_MAX);
        if (!path || a2 == 0 || !paging64_user_writable(a1, a2) ||
            fs_getpath(task64_cwd(), path, FS_PATH_MAX) < 0) {
            kfree(path);
            r->rax = (uint64_t)-1;
            return;
        }
        char *dst = (char *)(uintptr_t)a1;
        uint64_t i = 0;
        while (i + 1 < a2 && path[i]) {
            dst[i] = path[i];
            i++;
        }
        dst[i] = '\0';
        kfree(path);
        r->rax = i;
        return;
    }
    case SYS64_READDIR: {
        /* One entry per call - the program asks for successive numbers
           as long as it keeps getting an answer. The buffer is described
           by struct dirent64 from usys64.h and lives on the program's
           side: 63 bytes of name, a 32-bit size. Programs built for it
           still run, so an entry whose name does not fit is left out
           rather than cut - a cut name opens nothing, or the wrong
           file - and the numbers count only what is shown. */
        struct {
            char name[64];
            uint32_t size;
            int is_dir;
        } entry;
        static struct fs_dirent e;
        static struct {
            int valid, dir, index;        /* where the last call stopped */
            uint64_t cursor;
        } at;

        if (!paging64_user_writable(a2, sizeof(entry)) || (int64_t)a1 < 0) {
            r->rax = (uint64_t)-1;
            return;
        }
        int dir = task64_cwd(), want = (int)a1, n = 0;
        uint64_t cursor = 0;
        if (at.valid && at.dir == dir && at.index <= want) {
            n = at.index;
            cursor = at.cursor;
        }
        at.valid = 0;
        for (;;) {
            if (fs_readdir_at(dir, &cursor, &e) != 1) {
                r->rax = (uint64_t)-1;
                return;
            }
            if (strlen(e.name) >= sizeof(entry.name))
                continue;
            if (n++ == want)
                break;
        }
        at.valid = 1;
        at.dir = dir;
        at.index = want + 1;
        at.cursor = cursor;
        memset(&entry, 0, sizeof(entry));
        memcpy(entry.name, e.name, strlen(e.name));
        entry.size = e.size > 0xFFFFFFFFull ? 0xFFFFFFFFu : (uint32_t)e.size;
        entry.is_dir = e.is_dir;
        memcpy((void *)(uintptr_t)a2, &entry, sizeof(entry));
        r->rax = 0;
        return;
    }
    case SYS64_READDIR2: {
        static struct fs_dirent e;
        struct dirent2_64 out;
        char *path = path_from_ring3(a1, a2);
        int dir;
        if (!path || !paging64_user_writable(a3, sizeof(uint64_t)) ||
            !paging64_user_writable(a4, sizeof(out)) ||
            fs_noted(fs_chdir(task64_cwd(), path, &dir)) < 0) {
            kfree(path);
            r->rax = (uint64_t)-1;
            return;
        }
        kfree(path);
        uint64_t cursor = *(uint64_t *)(uintptr_t)a3;
        fs_set_errno(0);
        int got = fs_noted(fs_readdir_at(dir, &cursor, &e));
        if (got == 1) {
            memset(&out, 0, sizeof(out));
            out.size = e.size;
            out.ino = e.ino;
            out.type = e.is_dir ? DT2_DIR : DT2_FILE;
            out.name_len = (uint32_t)strlen(e.name);
            memcpy(out.name, e.name, out.name_len);
            memcpy((void *)(uintptr_t)a4, &out, sizeof(out));
            *(uint64_t *)(uintptr_t)a3 = cursor;
        }
        r->rax = (uint64_t)(int64_t)got;
        return;
    }
    case SYS64_STAT: {
        struct fs_stat st;
        struct stat64k out;
        char *path = path_from_ring3(a1, a2);
        int ok = path && paging64_user_writable(a3, sizeof(out)) &&
                 fs_noted((a4 & STAT64_NOFOLLOW)
                              ? fs_lstat_path(task64_cwd(), path, &st)
                              : fs_stat_path(task64_cwd(), path, &st)) == 0;
        kfree(path);
        if (!ok) {
            r->rax = (uint64_t)-1;
            return;
        }
        stat_out(&st, &out);
        memcpy((void *)(uintptr_t)a3, &out, sizeof(out));
        r->rax = 0;
        return;
    }
    case SYS64_FDSTAT: {
        struct fs_stat st;
        struct stat64k out;
        if (!paging64_user_writable(a2, sizeof(out)) ||
            task64_fd_kind((int)a1) != FDK_FILE) {
            r->rax = (uint64_t)-9;            /* EBADF */
            return;
        }
        int64_t got = fs_answer(fs_stat_slot(task64_fd_slot((int)a1), &st));
        if (got == 0) {
            stat_out(&st, &out);
            memcpy((void *)(uintptr_t)a2, &out, sizeof(out));
        }
        r->rax = (uint64_t)got;
        return;
    }
    case SYS64_OPEN2: {
        char *name = path_from_ring3(a1, a2);
        int64_t got;
        struct fs_stat st;
        if (!name) {
            r->rax = (uint64_t)-14;           /* EFAULT */
            return;
        }
        int cwd = task64_cwd();
        fs_set_errno(0);
        if ((a3 & (OPEN64_CREATE | OPEN64_TRUNC)) &&
            user_is_system_file(name) && task64_level() != USER_ADMIN) {
            fs_set_errno(FS_EACCES);
            got = fs_answer(-1);
        } else if ((a3 & OPEN64_EXCL) &&
                   fs_lstat_path(cwd, name, &st) == 0) {
            fs_set_errno(FS_EEXIST);
            got = fs_answer(-1);
        } else {
            int slot = fs_open_mode(cwd, name, (int)(a3 & OPEN64_CREATE),
                                    (uint32_t)a4);
            got = fs_answer(slot < 0 ? -1 : 0);
            if (slot >= 0)
                fs_set_errno(0);
            if (slot >= 0 && (a3 & (OPEN64_TRUNC | 8)) &&
                !fs_can_write(slot)) {     /* 8: opened for writing */
                if (!fs_errno())           /* (or a volume only read) */
                    fs_set_errno(FS_EACCES);
                got = fs_answer(-1);
            } else if (slot >= 0 && (a3 & OPEN64_TRUNC) &&
                       fs_truncate(slot) < 0) {
                got = fs_answer(-1);
            } else if (slot >= 0) {
                int fd = task64_fd_open(slot);
                got = fd < 0 ? -24 : fd;      /* EMFILE */
            }
        }
        kfree(name);
        r->rax = (uint64_t)got;
        return;
    }
    case SYS64_MKDIR2: {
        char *name = path_from_ring3(a1, a2);
        r->rax = (uint64_t)(name ? fs_answer(fs_mkdir_mode(task64_cwd(), name,
                                                           (uint32_t)a3))
                                 : -14);
        kfree(name);
        return;
    }
    case SYS64_CHMOD:
    case SYS64_CHOWN:
    case SYS64_UTIMES: {
        int64_t times[2] = { 0, 0 };
        if (nr == SYS64_UTIMES) {
            if (!paging64_user_range(a3, sizeof(times))) {
                r->rax = (uint64_t)-14;
                return;
            }
            memcpy(times, (const void *)(uintptr_t)a3, sizeof(times));
        }
        int rc;
        if (a2 == 0) {                         /* by descriptor */
            if (task64_fd_kind((int)a1) != FDK_FILE) {
                r->rax = (uint64_t)-9;
                return;
            }
            int slot = task64_fd_slot((int)a1);
            fs_set_errno(0);
            rc = nr == SYS64_CHMOD ? fs_fchmod(slot, (uint32_t)a3)
                 : nr == SYS64_CHOWN ? -1
                 : fs_futimes(slot, times[0], times[1]);
            if (nr == SYS64_CHOWN)
                fs_set_errno(FS_EPERM);       /* fchown: not kept apart */
        } else {
            char *name = path_from_ring3(a1, a2);
            if (!name) {
                r->rax = (uint64_t)-14;
                return;
            }
            int cwd = task64_cwd();
            rc = nr == SYS64_CHMOD ? fs_chmod(cwd, name, (uint32_t)a3)
                 : nr == SYS64_CHOWN ? fs_chown(cwd, name, (int)(int64_t)a3,
                                                (int)(int64_t)a4)
                 : fs_utimes(cwd, name, times[0], times[1]);
            kfree(name);
        }
        r->rax = (uint64_t)fs_answer(rc);
        return;
    }
    case SYS64_LINK:
    case SYS64_SYMLINK: {
        char *a = path_from_ring3(a1, a2);
        char *b = path_from_ring3(a3, a4);
        int64_t got = -14;
        if (a && b)
            got = fs_answer(nr == SYS64_LINK
                                ? fs_link(task64_cwd(), a, b)
                                : fs_symlink(task64_cwd(), a, b));
        kfree(a);
        kfree(b);
        r->rax = (uint64_t)got;
        return;
    }
    case SYS64_READLINK: {
        char *name = path_from_ring3(a1, a2);
        int64_t got = -14;
        if (name && a4 && paging64_user_writable(a3, a4)) {
            char *buf = kmalloc(FS_PATH_MAX);
            int n = buf ? fs_readlink(task64_cwd(), name, buf, FS_PATH_MAX)
                        : -1;
            got = fs_answer(n);
            if (n >= 0) {
                if ((uint64_t)n > a4)
                    n = (int)a4;
                memcpy((void *)(uintptr_t)a3, buf, (uint32_t)n);
                got = n;
            }
            kfree(buf);
        }
        kfree(name);
        r->rax = (uint64_t)got;
        return;
    }
    case SYS64_ACCESS: {
        char *name = path_from_ring3(a1, a2);
        r->rax = (uint64_t)(name ? fs_answer(fs_access(task64_cwd(), name,
                                                       (int)a3))
                                 : -14);
        kfree(name);
        return;
    }
    case SYS64_UMASK: {
        int old = task64_umask();
        if ((int64_t)a1 >= 0)
            task64_set_umask((int)a1);
        r->rax = (uint64_t)old;
        return;
    }
    case SYS64_FSERRNO:
        r->rax = (uint64_t)task64_fserr();
        return;
    case SYS64_UNLINK: {
        char *name = path_from_ring3(a1, a2);
        if (!name)
            r->rax = (uint64_t)-1;
        else if (user_is_system_file(name) && task64_level() != USER_ADMIN)
            r->rax = (uint64_t)-2;
        else
            r->rax = (uint64_t)(int64_t)fs_noted(fs_unlink(task64_cwd(), name));
        kfree(name);
        return;
    }
    case SYS64_PIPE: {
        /* The program gets two numbers: the read end and the write end.
           As long as it holds both, the pipe will never end - which is
           why the shell closes both of its own as soon as it has handed
           them to the children. */
        if (!paging64_user_writable(a1, 2 * sizeof(int))) {
            r->rax = (uint64_t)-1;
            return;
        }
        int rend, wend;
        if (pipe64_new(&rend, &wend) < 0) {
            r->rax = (uint64_t)-1;
            return;
        }
        int rfd = task64_fd_new(FDK_POTOK_R, rend);
        int wfd = rfd >= 0 ? task64_fd_new(FDK_POTOK_W, wend) : -1;
        if (wfd < 0) {
            if (rfd >= 0)
                task64_fd_close(rfd);
            else
                pipe64_unref(rend);
            pipe64_unref(wend);
            r->rax = (uint64_t)-1;
            return;
        }
        int *out = (int *)(uintptr_t)a1;
        out[0] = rfd;
        out[1] = wfd;
        r->rax = 0;
        return;
    }
    case SYS64_DUP2:
        r->rax = (uint64_t)(int64_t)task64_fd_dup2((int)a1, (int)a2);
        return;
    /* --- Network ------------------------------------------------
     *
     * A socket belongs to the task that opened it - the kernel keeps
     * its number and cleans up after its death. Thanks to that a
     * program cannot reach somebody else's socket by passing its
     * number. */
    case SYS64_NETINFO: {
        /* Four addresses: own, mask, gateway, DNS */
        if (!paging64_user_writable(a1, 4 * sizeof(uint32_t))) {
            r->rax = (uint64_t)-1;
            return;
        }
        uint32_t *out = (uint32_t *)(uintptr_t)a1;
        out[0] = net_ip();
        out[1] = net_mask();
        out[2] = net_gw();
        out[3] = net_dns();
        r->rax = (uint64_t)net_configured();
        return;
    }
    case SYS64_UDP_OPEN:
        r->rax = (uint64_t)(int64_t)net_udp_open((uint16_t)a1,
                                                 net_owner());
        return;
    case SYS64_UDP_CLOSE:
        net_udp_close((int)a1, net_owner());
        r->rax = 0;
        return;
    case SYS64_UDP_SEND: {
        /* Everything except the data itself travels in one description.
           Three registers for arguments are too few for a socket, an
           address, a port, a length and a timeout - and packing two
           things into one register reads terribly and breaks at the
           first change. */
        struct udp_info info;
        if (!paging64_user_range(a1, sizeof(info))) {
            r->rax = (uint64_t)-1;
            return;
        }
        memcpy(&info, (const void *)(uintptr_t)a1, sizeof(info));
        if (a3 > 1400 || !paging64_user_range(a2, a3)) {
            r->rax = (uint64_t)-1;
            return;
        }
        r->rax = (uint64_t)(int64_t)net_udp_send(
            info.sock, net_owner(), info.ip, info.port,
            (const void *)(uintptr_t)a2, (uint16_t)a3);
        if ((int64_t)r->rax >= 0)
            task64_net_bytes((int64_t)a3);   /* a datagram goes whole */
        return;
    }
    case SYS64_UDP_RECV: {
        struct udp_info info;
        if (!paging64_user_writable(a1, sizeof(info))) {
            r->rax = (uint64_t)-1;
            return;
        }
        memcpy(&info, (const void *)(uintptr_t)a1, sizeof(info));
        /* A buffer larger than any datagram is cut down, not refused,
           as in SYS64_TCP_RECV: what arrives is 1024 bytes at most, so
           nothing is lost to the cut, and a program with room to spare
           is not turned away for it. */
        if (a3 > 1400)
            a3 = 1400;
        if (!paging64_user_writable(a2, a3)) {
            r->rax = (uint64_t)-1;
            return;
        }

        uint32_t from_ip = 0;
        uint16_t from_port = 0;
        int n = net_udp_recv(info.sock, net_owner(),
                             &from_ip, &from_port,
                             (void *)(uintptr_t)a2, (uint16_t)a3,
                             info.timeout);
        if (n > 0) {
            /* Who sent it - the program asks about that through the same
           description */
            info.ip = from_ip;
            info.port = from_port;
            memcpy((void *)(uintptr_t)a1, &info, sizeof(info));
            task64_net_bytes(n);
        }
        r->rax = (uint64_t)(int64_t)n;
        return;
    }
    case SYS64_TCP_CONNECT: {
        /* The same description as for UDP - the port and the timeout have
           their place there, and the address is where it can be seen */
        struct udp_info info;
        if (!paging64_user_range(a1, sizeof(info))) {
            r->rax = (uint64_t)-1;
            return;
        }
        memcpy(&info, (const void *)(uintptr_t)a1, sizeof(info));
        r->rax = (uint64_t)(int64_t)tcp_connect(info.ip, info.port,
                                                net_owner(),
                                                info.timeout);
        return;
    }
    case SYS64_TCP_SEND:
        if (a3 > 1400 || !paging64_user_range(a2, a3)) {
            r->rax = (uint64_t)-1;
            return;
        }
        r->rax = (uint64_t)(int64_t)tcp_send(
            (int)a1, net_owner(), (const void *)(uintptr_t)a2,
            (uint16_t)a3, 5000);
        task64_net_bytes((int64_t)r->rax);
        return;
    case SYS64_TCP_RECV:
        /* A stream may always answer with less than was asked for, so
           a big buffer is cut down, not refused: TLS asks for the whole
           rest of a record at once, and a record runs to 16 KiB. Clamp
           first, check second, as with read(). */
        if (a3 > 4096)
            a3 = 4096;
        if (!paging64_user_writable(a2, a3)) {
            r->rax = (uint64_t)-1;
            return;
        }
        r->rax = (uint64_t)(int64_t)tcp_recv(
            (int)a1, net_owner(), (void *)(uintptr_t)a2,
            (uint16_t)a3, 5000);
        task64_net_bytes((int64_t)r->rax);
        return;
    case SYS64_TCP_CLOSE:
        tcp_close((int)a1, net_owner());
        r->rax = 0;
        return;
    case SYS64_TCP_LISTEN:
        r->rax = (uint64_t)(int64_t)tcp_listen((uint16_t)a1, net_owner());
        return;
    case SYS64_TCP_ACCEPT:
        r->rax = (uint64_t)(int64_t)tcp_accept((int)a1, net_owner(),
                                               (uint32_t)a2);
        return;
    case SYS64_TCP_POLL:
        r->rax = (uint64_t)(int64_t)tcp_poll((int)a1, net_owner());
        return;
    case SYS64_TCP_START: {
        struct udp_info info;
        if (!paging64_user_range(a1, sizeof(info))) {
            r->rax = (uint64_t)-1;
            return;
        }
        memcpy(&info, (const void *)(uintptr_t)a1, sizeof(info));
        r->rax = (uint64_t)(int64_t)tcp_connect_start(info.ip, info.port,
                                                      net_owner());
        return;
    }
    case SYS64_TCP_RECVT:
        if (a3 > 1400 || !paging64_user_writable(a2, a3)) {
            r->rax = (uint64_t)-1;
            return;
        }
        r->rax = (uint64_t)(int64_t)tcp_recv(
            (int)a1, net_owner(), (void *)(uintptr_t)a2, (uint16_t)a3,
            (uint32_t)a4);
        task64_net_bytes((int64_t)r->rax);
        return;
    case SYS64_TCP_ADDR: {
        struct tcp_addr_info ai;
        if (!paging64_user_writable(a2, sizeof(ai)) ||
            tcp_addresses((int)a1, net_owner(), &ai.remote_ip,
                          &ai.remote_port, &ai.local_port) < 0) {
            r->rax = (uint64_t)-1;
            return;
        }
        memcpy((void *)(uintptr_t)a2, &ai, sizeof(ai));
        r->rax = 0;
        return;
    }
    case SYS64_UDP_POLL:
        r->rax = (uint64_t)(int64_t)net_udp_pending((int)a1, net_owner());
        return;
    case SYS64_UDP_PORT:
        r->rax = (uint64_t)(net_udp_pending((int)a1, net_owner()) < 0
                                ? 0 : net_udp_port((int)a1));
        return;
    case SYS64_GETRANDOM:
        if (a2 > 4096 || !paging64_user_writable(a1, a2)) {
            r->rax = (uint64_t)-1;
            return;
        }
        while (!random_ready()) {
            if (a3 & GETRANDOM_NOWAIT) {
                r->rax = (uint64_t)-2;
                return;
            }
            task64_sleep(10);
        }
        random_bytes((void *)(uintptr_t)a1, (uint32_t)a2);
        r->rax = a2;
        return;
    case SYS64_CLOSE:
        r->rax = (uint64_t)(int64_t)task64_fd_close((int)a1);
        return;
    case SYS64_SIGNAL:
        /* The program supplies its own handler and the address to return
           to once it finishes. The latter has to come from it:
           executable code lives only in its own pages - and both are
           held to that here, as a thread's entry is (SYS64_THREAD), so
           that what the kernel later jumps to on the program's behalf
           is never anything but the program's own code. 0 is no
           handler: the signal kills. */
        if ((a2 && !paging64_user_code(a2)) ||
            (a2 && !paging64_user_code(a3))) {
            r->rax = (uint64_t)-1;
            return;
        }
        task64_set_sighandler(a2, a2 ? a3 : 0);
        r->rax = 0;
        return;
    case SYS64_SIGRETURN:
        if (signal64_return(r) < 0) {
            printk("[kernel] sigreturn: no signal frame the program could "
                   "go back to\n");
            task64_kill_current("a broken sigreturn");
        }
        return;                      /* the frame already describes the interrupted spot */
    case SYS64_SIGMASK: {
        /* (how: 0 block, 1 unblock, 2 set, 3 only ask; the bits; where
           the old mask goes, or 0) */
        if (a1 > 3 || (a3 && !paging64_user_writable(a3, 8))) {
            r->rax = (uint64_t)-1;
            return;
        }
        uint64_t was = task64_sigmask();
        if (a1 == 0)
            task64_set_sigmask(was | a2);
        else if (a1 == 1)
            task64_set_sigmask(was & ~a2);
        else if (a1 == 2)
            task64_set_sigmask(a2);
        if (a3)
            *(uint64_t *)(uintptr_t)a3 = was;
        r->rax = 0;
        return;                      /* a signal let through goes now */
    }
    case SYS64_SIGSUSPEND:
        /* Until a signal the mask lets through has its handler run -
           which is on the way out of here: the frame gets the mask from
           before. Always "interrupted". */
        task64_sigsuspend(a1);
        r->rax = (uint64_t)-1;
        return;
    case SYS64_KILL:
        /* A plain user may signal only their own processes: the same
           level and the same user - two people signed in at the same
           level are still two people. An admin may signal anyone. */
        if (task64_level() != USER_ADMIN &&
            (task64_level_of((int)a1) != task64_level() ||
             task64_uid_of((int)a1) != task64_uid())) {
            r->rax = (uint64_t)-2;
            return;
        }
        /* (the third argument: 1 says the number is a thread's, tkill;
           0 a program's, kill) */
        if ((int64_t)a2 < 0 || a2 > 64) {
            r->rax = (uint64_t)-1;
            return;
        }
        r->rax = task64_kill((int)a1, (int)a2, a3 == 1) ? 0 : (uint64_t)-1;
        return;

    /* --- who is at the machine: up by a password, down for free --- */
    case SYS64_AUTH: {
        char pass[USER_PASSWORD_MAX + 1];
        if (text_from_ring3(a1, pass, sizeof(pass)) < 0) {
            memset(pass, 0, sizeof(pass));
            r->rax = (uint64_t)-1;
            return;
        }
        if (!user_password_ok(pass)) {
            memset(pass, 0, sizeof(pass));
            r->rax = (uint64_t)-2;
            return;
        }
        memset(pass, 0, sizeof(pass));
        task64_set_level(USER_ADMIN);
        auth_remember();
        r->rax = 0;
        return;
    }
    case SYS64_DROP:
        task64_set_level(USER_PLAIN);
        auth_forget_current();
        r->rax = 0;
        return;
    case SYS64_LEVEL:
        r->rax = (uint64_t)(int64_t)task64_level();
        return;
    case SYS64_CLIP_SET: {
        uint64_t len = a2 > CLIP_MAX ? CLIP_MAX : a2;
        if (len && !paging64_user_range(a1, len)) {
            r->rax = (uint64_t)-1;
            return;
        }
        r->rax = clip_set((const char *)(uintptr_t)a1, (uint32_t)len);
        return;
    }
    case SYS64_CLIP_GET: {
        uint64_t max = a2 > CLIP_MAX + 1 ? CLIP_MAX + 1 : a2;
        if (!max || !paging64_user_writable(a1, max)) {
            r->rax = (uint64_t)-1;
            return;
        }
        r->rax = clip_get((char *)(uintptr_t)a1, (uint32_t)max);
        return;
    }
    case SYS64_SEEK:
        /* the whole register: a program built when positions were 32
           bits passed them zero-extended, which reads the same */
        r->rax = (uint64_t)(int64_t)task64_fd_seek((int)a1, a2);
        return;
    case SYS64_FDINODE:
        r->rax = (uint64_t)(int64_t)(task64_fd_kind((int)a1) == FDK_FILE
                                         ? task64_fd_slot((int)a1) : -1);
        return;
    case SYS64_FTRUNCATE: {
        if (task64_fd_kind((int)a1) == FDK_MEMFD) {
            r->rax = (uint64_t)(int64_t)memfd64_resize(
                task64_fd_slot((int)a1), a2);
            return;
        }
        int slot = task64_fd_kind((int)a1) == FDK_FILE
                       ? task64_fd_slot((int)a1) : -1;
        if (slot < 0 || (int64_t)a2 < 0)
            r->rax = (uint64_t)-1;
        else if (!fs_can_write(slot))
            r->rax = (uint64_t)-2;
        else
            r->rax = (uint64_t)(int64_t)fs_truncate_to(slot, a2);
        return;
    }
    case SYS64_TRYWAIT: {
        int code = 0;
        int rc = task64_trywait((int)a1, &code);
        if (rc == 0 && a2) {
            if (!paging64_user_writable(a2, sizeof(int))) {
                r->rax = (uint64_t)-1;
                return;
            }
            *(int *)(uintptr_t)a2 = code;
        }
        r->rax = (uint64_t)(int64_t)rc;
        return;
    }
    /* Windows. The owner is the process, not whoever passes a window
       number: the compositor checks it on every draw, so a program will
       not draw anything in somebody else's window. */
    case SYS64_WIN_CREATE: {
        char title[64];
        if (text_from_ring3(a3, title, sizeof(title)) < 0) {
            r->rax = (uint64_t)-1;
            return;
        }
        r->rax = (uint64_t)(int64_t)desktop_win_create(
            task64_current_id(), (int)a1, (int)a2, title);
        return;
    }
    case SYS64_WIN_RECT: {
        struct win_rect_cmd64 c;
        if (!paging64_user_range(a2, sizeof(c))) {
            r->rax = (uint64_t)-1;
            return;
        }
        c = *(const struct win_rect_cmd64 *)(uintptr_t)a2;
        r->rax = (uint64_t)(int64_t)desktop_win_rect(
            (int)a1, task64_current_id(), c.x, c.y, c.w, c.h,
            (uint8_t)c.color);
        return;
    }
    case SYS64_WIN_TEXT: {
        struct win_text_cmd64 c;
        char s[128];
        if (!paging64_user_range(a2, sizeof(c))) {
            r->rax = (uint64_t)-1;
            return;
        }
        c = *(const struct win_text_cmd64 *)(uintptr_t)a2;
        if (text_from_ring3(c.text, s, sizeof(s)) < 0) {
            r->rax = (uint64_t)-1;
            return;
        }
        r->rax = (uint64_t)(int64_t)desktop_win_text(
            (int)a1, task64_current_id(), c.x, c.y, s, (uint8_t)c.color);
        return;
    }
    /* Shared memory. The region lives in the kernel and is common to
       everyone who gives the same key; a process gets it at the next
       free address of its mapping area. */
    case SYS64_SHM:
        r->rax = proc64_shm((int)a1, a2);
        return;
    case SYS64_SYSINFO: {
        /* The same thing 'mem' and 'uptime' show - only to a program.
           Nothing here is a secret: the numbers describe the machine,
           not somebody else's processes. */
        struct {
            uint32_t ram_kib;
            uint32_t used_kib;
            uint32_t uptime_s;
        } info;

        if (!paging64_user_writable(a1, sizeof(info))) {
            r->rax = (uint64_t)-1;
            return;
        }
        info.ram_kib = pmm_ram_kib();
        info.used_kib = pmm_used_frames() * 4;
        info.uptime_s = pit_ticks() / 100;
        *(typeof(info) *)(uintptr_t)a1 = info;
        r->rax = 0;
        return;
    }
    case SYS64_MMAP_FILE: {
        char *name = path_from_ring3(a1, a2);
        if (!name || !paging64_user_writable(a3, sizeof(uint64_t))) {
            kfree(name);
            r->rax = 0;
            return;
        }
        uint64_t size = 0;
        uint64_t addr = proc64_mmap_file(name, &size, a4);
        kfree(name);
        if (addr)
            *(uint64_t *)(uintptr_t)a3 = size;
        r->rax = addr;
        return;
    }
    case SYS64_MSYNC:
        r->rax = proc64_msync();
        return;
    /* The core number. The program has no way of reading it itself -
       the local APIC is outside its space. */
    case SYS64_CORE:
        r->rax = (uint64_t)(uint32_t)smp_core();
        return;
    case SYS64_MMAP:
        /* a2 = 1: memory to run code from (a JIT's), in its window */
        r->rax = a2 == 1 ? proc64_mmap_exec(a1) : proc64_mmap(a1);
        return;
    case SYS64_IPC: {
        long n = ipc64_call(a1, a2, a3, a4);
        if (n == -IPC_EINTR)
            again(r, nr);
        else
            r->rax = (uint64_t)n;
        return;
    }
    case SYS64_FDCTL:
        r->rax = (uint64_t)(int64_t)task64_fd_cloexec((int)a1, (int)a2);
        return;
    case SYS64_DISCARD:
        /* Only the program's own memory: a range that leaves it is
           refused rather than cut. (Not paging64_user_range: that
           brings every page of the range in first.) */
        r->rax = a1 + a2 >= a1 &&
                 ((a1 >= USER64_BASE && a1 + a2 <= USER64_STACK_TOP) ||
                  (a1 >= USER64_MMAP_BASE && a1 + a2 <= USER64_MMAP_MAX))
                     ? (uint64_t)(int64_t)paging64_discard(a1, a2)
                     : (uint64_t)(int64_t)-1;
        return;
    case SYS64_PROTECT: {
        uint64_t at = a1 & ~0xFFFULL;
        uint64_t end = (a1 + a2 + 0xFFF) & ~0xFFFULL;
        uint32_t prot = (uint32_t)a3 & (PROT64_READ | PROT64_WRITE |
                                        PROT64_EXEC);
        int64_t rc = -3;
        if (!a2)
            rc = 0;
        else if (a1 + a2 < a1 || end <= at)
            rc = -3;
        else if (at >= USER64_MMAP_BASE && end <= task64_mmap_next() &&
                 end <= USER64_DATA_MAX)
            /* Data runs nothing - not even when its program asks:
               code has the window of its own, and the program knows
               which of its memory it asked for as such */
            rc = (prot & PROT64_EXEC)
                     ? -2
                     : paging64_protect(at, end - at, prot,
                                        PROT64_READ | PROT64_WRITE);
        else if (at >= USER64_EXEC_BASE && end <= task64_exec_next())
            rc = paging64_protect(at, end - at, prot,
                                  PROT64_READ | PROT64_WRITE | PROT64_EXEC);
        r->rax = (uint64_t)rc;
        return;
    }
    case SYS64_THREAD:
        /* A thread starts in ring 3, so its entry point has to be the
           program's own code - and the program is the only one that
           can say where that is. Code, not just memory: a thread sent
           into the heap or the stack would die on its first
           instruction, and the call can say no instead. */
        r->rax = paging64_user_code(a1)
                     ? (uint64_t)(int64_t)proc64_thread(a1, a2)
                     : (uint64_t)(int64_t)-1;
        return;
    case SYS64_GETPID:
        r->rax = (uint64_t)(int64_t)task64_current_id();
        return;
    case SYS64_GETTGID:
        r->rax = (uint64_t)(int64_t)task64_tgid();
        return;
    case SYS64_NCORES:
        r->rax = (uint64_t)(smp_started() + 1);   /* the boot core, and those woken */
        return;
    case SYS64_CLONE: {
        struct clone64 c;
        if (!paging64_user_range(a1, sizeof(c))) {
            r->rax = (uint64_t)-1;
            return;
        }
        memcpy(&c, (const void *)(uintptr_t)a1, sizeof(c));
        r->rax = (uint64_t)(int64_t)proc64_clone(&c);
        return;
    }
    case SYS64_FUTEX:
        if (a2 == FUTEX64_OP_WAIT) {
            uint32_t ms = (uint32_t)a4;
            int got = futex64_wait(a1, (uint32_t)a3, &ms);
            if (got == -FUTEX64_EINTR) {
                r->r10 = ms;         /* the time that is left */
                again(r, nr);
            } else {
                r->rax = (uint64_t)(int64_t)got;
            }
        } else if (a2 == FUTEX64_OP_WAKE)
            r->rax = (uint64_t)(int64_t)futex64_wake(
                paging64_current_space(), a1, (int)(a3 > 0x7FFFFFFF ? 0x7FFFFFFF : a3));
        else if (a2 == FUTEX64_OP_REQUEUE)
            r->rax = (uint64_t)(int64_t)futex64_requeue(
                a1, (int)(a3 & 0x7FFFFFFF), (int)((a3 >> 32) & 0x7FFFFFFF), a4);
        else
            r->rax = (uint64_t)(int64_t)-FUTEX64_EINVAL;
        return;
    case SYS64_EXIT_GROUP:
        auth_forget_current();
        user_status = (int)a1;
        user_exited = 1;
        user_exits++;
        if (a1)
            user_failures++;
        task64_exit_group((int)a1);    /* does not return */
        return;
    case SYS64_TIME: {
        struct rtc_time t;
        if (!paging64_user_writable(a1, sizeof(t))) {
            r->rax = (uint64_t)-1;
            return;
        }
        rtc_read(&t);
        *(struct rtc_time *)(uintptr_t)a1 = t;
        r->rax = 0;
        return;
    }
    case SYS64_WIN_POLL: {
        struct win_event64 ev;
        int got = desktop_win_poll((int)a1, task64_current_id(), &ev);
        if (got == 1) {
            if (!paging64_user_writable(a2, sizeof(ev))) {
                r->rax = (uint64_t)-1;
                return;
            }
            *(struct win_event64 *)(uintptr_t)a2 = ev;
        }
        r->rax = (uint64_t)(int64_t)got;
        return;
    }
    case SYS64_PS: {
        struct psinfo64 info;
        if (!paging64_user_writable(a2, sizeof(info)) ||
            task64_ps((int)a1, &info) < 0) {
            r->rax = (uint64_t)-1;
            return;
        }
        *(struct psinfo64 *)(uintptr_t)a2 = info;
        r->rax = 0;
        return;
    }
    case SYS64_RENAME: {
        char *from = path_from_ring3(a1, a2);
        char *to = path_from_ring3(a3, a4);
        if (!from || !to)
            r->rax = (uint64_t)-1;
        /* The system's own files on both sides: renaming one away is
           as good as deleting it, and renaming onto its name puts a
           stranger's file where the system looks for its own. */
        else if ((user_is_system_file(from) || user_is_system_file(to)) &&
                 task64_level() != USER_ADMIN)
            r->rax = (uint64_t)-2;
        else
            r->rax = (uint64_t)(int64_t)fs_noted(fs_rename(task64_cwd(), from,
                                                          to));
        kfree(from);
        kfree(to);
        return;
    }
    case SYS64_WIN_BLIT: {
        struct win_blit_cmd64 {
            int32_t x, y, w, h;
            uint64_t pixels;
        } c;
        if (!paging64_user_range(a2, sizeof(c))) {
            r->rax = (uint64_t)-1;
            return;
        }
        c = *(const struct win_blit_cmd64 *)(uintptr_t)a2;
        if (c.w <= 0 || c.h <= 0 || c.w > 1024 || c.h > 1024 ||
            c.w * c.h > 4096 ||
            !paging64_user_range(c.pixels, (uint64_t)(c.w * c.h))) {
            r->rax = (uint64_t)-1;
            return;
        }
        r->rax = (uint64_t)(int64_t)desktop_win_blit(
            (int)a1, task64_current_id(), c.x, c.y, c.w, c.h,
            (const uint8_t *)(uintptr_t)c.pixels);
        return;
    }
    /* --- installing onto this machine's own disk -------------------
     *
     * Looking is reading and is allowed to anybody. Writing is not:
     * behind it is the disk of a machine that boots without us. */
    case SYS64_INSTALL_LOOK: {
        struct install_info info;
        if (!paging64_user_writable(a2, sizeof(info))) {
            r->rax = (uint64_t)-1;
            return;
        }
        int can = install_look((int)a1, (int)(int64_t)a3, &info);
        *(struct install_info *)(uintptr_t)a2 = info;
        r->rax = (uint64_t)(int64_t)can;
        return;
    }
    case SYS64_INSTALL_STEP:
        /* Writing a disk is an admin's who has just given the password -
           on a stick as much as on an installed system: whatever runs
           there may be somebody else's program. The one exception is
           the installer the kernel itself put on the whole screen (the
           kiosk: booted to install, or 'install' at the console) on a
           system that is not installed - whoever started it is the one
           at the machine, nothing else runs beside it, and the word
           YES is its confirmation (t_ginstal). The kiosk is a
           program, any thread of it. */
        if (!(desktop_kiosk_is(task64_tgid()) &&
              !install_update_allowed()) &&
            (task64_level() != USER_ADMIN || !auth_recent())) {
            r->rax = (uint64_t)(int64_t)-2;
            return;
        }
        r->rax = (uint64_t)(int64_t)install_step((int)a1);
        return;
    case SYS64_INSTALL_PROGRESS:
        /* a count, and no more of the disk than the step already says
           in the window that runs it */
        r->rax = (uint64_t)(int64_t)install_progress();
        return;

    case SYS64_KLOG: {
        /* Through a buffer of the kernel's own: printk's lock is held
           while the log is copied, and a program's page may first have
           to be made, which no lock may wait on. The log is 64 KiB;
           more is never asked for. */
        uint64_t len = a2 > 65536 ? 65536 : a2;
        if (!len || !paging64_user_writable(a1, len)) {
            r->rax = (uint64_t)-1;
            return;
        }
        char *copy = kmalloc(len);
        if (!copy) {
            r->rax = (uint64_t)-1;
            return;
        }
        uint32_t got = printk_log_copy(copy, (uint32_t)len);
        memcpy((char *)(uintptr_t)a1, copy, got);
        kfree(copy);
        r->rax = got;
        return;
    }

    /* --- sound ------------------------------------------------------
     *
     * Loudness is a knob and not a change to the system, so nothing
     * here asks who is turning it. */
    case SYS64_SND_GET: {
        struct snd_info info;
        if (!paging64_user_writable(a1, sizeof(info))) {
            r->rax = (uint64_t)-1;
            return;
        }
        info.present = (uint32_t)sound_present();
        info.volume = (uint32_t)hda_volume();
        info.muted = (uint32_t)hda_muted();
        info.steps = (uint32_t)hda_volume_steps();
        *(struct snd_info *)(uintptr_t)a1 = info;
        r->rax = 0;
        return;
    }
    case SYS64_SND_SET:
        if ((int64_t)a1 >= 0)
            hda_set_volume((int)a1);
        if ((int64_t)a2 >= 0)
            hda_set_mute((int)a2);
        hda_remember();
        r->rax = 0;
        return;
    case SYS64_SND_BEEP:
        r->rax = (uint64_t)(int64_t)sound_beep((uint32_t)a1, (uint32_t)a2);
        return;
    case SYS64_SND_STREAM: {
        static int16_t samples[HDA_STREAM_MAX_FRAMES * 2];
        int result = -1;
        if ((int64_t)a1 == SND_STREAM_BEGIN) {
            result = sound_begin();
        } else if ((int64_t)a1 == SND_STREAM_WRITE) {
            if (sound_owned() && a3 <= HDA_STREAM_MAX_FRAMES &&
                (!a3 || paging64_user_range(a2, a3 * 4))) {
                if (a3)
                    memcpy(samples, (const void *)(uintptr_t)a2,
                           (size_t)(a3 * 4));
                result = sound_write(samples, (uint32_t)a3);
            } else if (a3 <= HDA_STREAM_MAX_FRAMES && a3 &&
                       !paging64_user_range(a2, a3 * 4)) {
                result = -1;
            }
        } else if ((int64_t)a1 == SND_STREAM_END) {
            result = sound_end();
        }
        r->rax = (uint64_t)(int64_t)result;
        return;
    }

    /* --- semaphores: waiting for one another ----------------------- */
    case SYS64_SEM_GET:
        r->rax = (uint64_t)(int64_t)sem_get((int)a1, (int)a2);
        return;
    case SYS64_SEM_WAIT:
        r->rax = (uint64_t)(int64_t)sem_wait((int)a1);
        return;
    case SYS64_SEM_POST:
        r->rax = (uint64_t)(int64_t)sem_post((int)a1);
        return;

    case SYS64_WIN_DRAW: {
        struct win_draw_cmd64 {
            int32_t op, x, y, w, h, r;
            uint32_t rgb, rgb2;
            int32_t a, font, px;
            uint64_t s;
        } c;
        char s[256];
        if (!paging64_user_range(a2, sizeof(c))) {
            r->rax = (uint64_t)-1;
            return;
        }
        c = *(const struct win_draw_cmd64 *)(uintptr_t)a2;
        if (c.s && text_from_ring3(c.s, s, sizeof(s)) < 0) {
            r->rax = (uint64_t)-1;
            return;
        }
        struct win_draw d = { c.op, c.x, c.y, c.w, c.h, c.r, c.rgb, c.rgb2,
                              c.a, c.font, c.px };
        r->rax = (uint64_t)(int64_t)desktop_win_draw(
            (int)a1, task64_current_id(), &d, c.s ? s : (const char *)0);
        return;
    }
    case SYS64_UI_LOOK: {
        /* as many words as the program knows, and never more: a
           program from before ProtonUI v2 has room for eleven */
        int n = UI_LOOK_WORDS(a2) ? UI_LOOK_WORDS(a2) : UI_LOOK_N;
        if (n > UI_LOOK_MAX)
            n = UI_LOOK_MAX;
        if (!paging64_user_writable(a1, (uint64_t)n * sizeof(uint32_t))) {
            r->rax = (uint64_t)-1;
            return;
        }
        uint32_t look[UI_LOOK_MAX];
        desktop_ui_look(UI_LOOK_THEME(a2), look);
        memcpy((void *)(uintptr_t)a1, look, (uint32_t)n * sizeof(uint32_t));
        r->rax = 0;
        return;
    }
    case SYS64_CFG_GET: {
        /* struct cfg_entry in user64/compat64.h */
        struct { char name[32], value[32], help[80]; } out;
        const char *name = config_name((int)a1);
        if (!name || !paging64_user_writable(a2, sizeof(out))) {
            r->rax = (uint64_t)-1;
            return;
        }
        memset(&out, 0, sizeof(out));
        const char *v = config_value((int)a1), *h = config_help((int)a1);
        for (int i = 0; name[i] && i < 31; i++)
            out.name[i] = name[i];
        for (int i = 0; v && v[i] && i < 31; i++)
            out.value[i] = v[i];
        for (int i = 0; h && h[i] && i < 79; i++)
            out.help[i] = h[i];
        *(__typeof__(out) *)(uintptr_t)a2 = out;
        r->rax = 0;
        return;
    }
    case SYS64_CFG_SET: {
        char name[32], value[32];
        if (text_from_ring3(a1, name, sizeof(name)) < 0 ||
            text_from_ring3(a2, value, sizeof(value)) < 0) {
            r->rax = (uint64_t)-1;
            return;
        }
        /* Changing what the system reads at boot is changing the
           system: an admin's business */
        if (task64_level() != USER_ADMIN || config_is_hidden(name)) {
            r->rax = (uint64_t)-2;
            return;
        }
        r->rax = (uint64_t)(int64_t)config_set(name, value);
        return;
    }
    case SYS64_USER: {
        struct user_ctl ctl = { 0 };
        if (!paging64_user_range(a1, sizeof(ctl))) {
            memset(&ctl, 0, sizeof(ctl));
            r->rax = (uint64_t)-1;
            return;
        }
        ctl = *(const struct user_ctl *)(uintptr_t)a1;
        int rc = -1;
        if (ctl.op == USER_CTL_LIST) {
            int uid, level;
            memset(ctl.name, 0, sizeof(ctl.name));
            rc = user_account_info(ctl.index, ctl.name, sizeof(ctl.name),
                                   &uid, &level);
            if (rc == 0 && !paging64_user_writable(a1, sizeof(ctl)))
                rc = -1;
            if (rc == 0) {
                ctl.uid = uid;
                ctl.level = level;
                memset(ctl.password, 0, sizeof(ctl.password));
                memset(ctl.admin_password, 0, sizeof(ctl.admin_password));
                *(struct user_ctl *)(uintptr_t)a1 = ctl;
            }
        } else if (ctl.op == USER_CTL_WHOAMI) {
            const char *who = user_current_name();
            int home = user_current_home() == 0;
            rc = paging64_user_writable(a1, sizeof(ctl)) ? 0 : -1;
            if (rc == 0) {
                memset(&ctl, 0, sizeof(ctl));
                ctl.op = USER_CTL_WHOAMI;
                ctl.index = home;
                for (int i = 0; who && who[i] && i < USER_NAME_MAX; i++)
                    ctl.name[i] = who[i];
                *(struct user_ctl *)(uintptr_t)a1 = ctl;
            }
        } else if (ctl.op == USER_CTL_UNLOCK_INFO) {
            int mode, pin;
            rc = user_unlock_info(&mode, &pin);
            if (rc == 0 && !paging64_user_writable(a1, sizeof(ctl)))
                rc = -1;
            if (rc == 0) {
                memset(&ctl, 0, sizeof(ctl));
                ctl.op = USER_CTL_UNLOCK_INFO;
                ctl.level = mode;
                ctl.index = pin;
                *(struct user_ctl *)(uintptr_t)a1 = ctl;
            }
        } else {
            char name[16] = { 0 };
            char password[USER_PASSWORD_MAX + 1] = { 0 };
            char admin_password[USER_PASSWORD_MAX + 1] = { 0 };
            uint64_t p = a1 + offsetof(struct user_ctl, name);
            if (text_from_ring3(p, name, sizeof(name)) < 0) {
                memset(name, 0, sizeof(name));
                memset(password, 0, sizeof(password));
                memset(admin_password, 0, sizeof(admin_password));
                memset(&ctl, 0, sizeof(ctl));
                r->rax = (uint64_t)-1;
                return;
            }
            if ((ctl.op == USER_CTL_ADD || ctl.op == USER_CTL_PASSWORD ||
                 ctl.op == USER_CTL_UNLOCK) &&
                text_from_ring3(a1 + offsetof(struct user_ctl, password),
                                password, sizeof(password)) < 0) {
                memset(name, 0, sizeof(name));
                memset(password, 0, sizeof(password));
                memset(admin_password, 0, sizeof(admin_password));
                memset(&ctl, 0, sizeof(ctl));
                r->rax = (uint64_t)-1;
                return;
            }
            if ((ctl.op == USER_CTL_ADD || ctl.op == USER_CTL_DELETE ||
                 ctl.op == USER_CTL_PASSWORD || ctl.op == USER_CTL_ROLE ||
                 ctl.op == USER_CTL_UNLOCK) &&
                text_from_ring3(a1 + offsetof(struct user_ctl, admin_password),
                                admin_password, sizeof(admin_password)) < 0) {
                memset(name, 0, sizeof(name));
                memset(password, 0, sizeof(password));
                memset(admin_password, 0, sizeof(admin_password));
                memset(&ctl, 0, sizeof(ctl));
                r->rax = (uint64_t)-1;
                return;
            }
            if (ctl.op == USER_CTL_ADD)
                rc = user_account_add(name, password, ctl.level,
                                      admin_password);
            else if (ctl.op == USER_CTL_DELETE)
                rc = user_account_delete(name, admin_password);
            else if (ctl.op == USER_CTL_ROLE)
                rc = user_account_set_level(name, ctl.level, admin_password);
            else if (ctl.op == USER_CTL_UNLOCK)
                rc = user_set_unlock(ctl.level, password, admin_password);
            else if (ctl.op == USER_CTL_PASSWORD) {
                if (!strcmp(name, user_current_name()))
                    rc = user_password_current_ok(admin_password)
                             ? user_set_password(password) : -2;
                else
                    rc = user_set_password_for(name, password, admin_password);
            }
            memset(name, 0, sizeof(name));
            memset(password, 0, sizeof(password));
            memset(admin_password, 0, sizeof(admin_password));
        }
        memset(&ctl, 0, sizeof(ctl));
        r->rax = (uint64_t)(int64_t)rc;
        return;
    }
    case SYS64_FDINFO: {
        struct { int32_t kind; uint32_t size, pos; } info;
        if (!paging64_user_writable(a2, sizeof(info)) || (int64_t)a1 < 0) {
            r->rax = (uint64_t)-1;
            return;
        }
        info.kind = task64_fd_kind((int)a1);
        info.size = info.pos = 0;
        if (info.kind < 0) {
            r->rax = (uint64_t)-1;
            return;
        }
        if (info.kind == FDK_FILE) {
            /* past 4 GiB the old shape cannot say it: it says as much
               as it can, and SYS64_FDINFO2 says the rest */
            int64_t sz = fs_size(task64_fd_slot((int)a1));
            uint64_t pos = task64_fd_pos((int)a1);
            info.size = sz <= 0 ? 0 : sz > 0xFFFFFFFFll ? 0xFFFFFFFFu
                                                         : (uint32_t)sz;
            info.pos = pos > 0xFFFFFFFFull ? 0xFFFFFFFFu : (uint32_t)pos;
        } else if (info.kind == FDK_MEMFD) {
            info.size = (uint32_t)memfd64_size(task64_fd_slot((int)a1));
            info.pos = task64_fd_pos((int)a1);
        } else if (info.kind == FDK_USOCK) {
            /* for a socket: the bytes waiting, and its type in 'pos' */
            int type;
            usock64_info(task64_fd_slot((int)a1), &info.size, &type);
            info.pos = (uint32_t)type;
        }
        *(__typeof__(info) *)(uintptr_t)a2 = info;
        r->rax = 0;
        return;
    }
    case SYS64_FDINFO2: {
        struct fdinfo2_64 info;
        if (!paging64_user_writable(a2, sizeof(info)) || (int64_t)a1 < 0) {
            r->rax = (uint64_t)-1;
            return;
        }
        memset(&info, 0, sizeof(info));
        info.kind = task64_fd_kind((int)a1);
        if (info.kind < 0) {
            r->rax = (uint64_t)-1;
            return;
        }
        if (info.kind == FDK_FILE) {
            struct fs_stat st;
            if (fs_stat_slot(task64_fd_slot((int)a1), &st) == 0) {
                info.size = st.size;
                info.ino = st.ino;
            }
            info.pos = task64_fd_pos((int)a1);
        } else if (info.kind == FDK_MEMFD) {
            info.size = (uint64_t)memfd64_size(task64_fd_slot((int)a1));
            info.pos = task64_fd_pos((int)a1);
        } else if (info.kind == FDK_USOCK) {
            uint32_t waiting;
            int type;
            usock64_info(task64_fd_slot((int)a1), &waiting, &type);
            info.size = waiting;
            info.pos = (uint64_t)type;
        }
        memcpy((void *)(uintptr_t)a2, &info, sizeof(info));
        r->rax = 0;
        return;
    }
    case SYS64_INITRD_READ: {
        char name[64];
        uint32_t size = 0;
        if (name_from_ring3(a1, a2, name, sizeof(name)) < 0) {
            r->rax = (uint64_t)-1;
            return;
        }
        const void *f = initrd_find(name, &size);
        if (!f) {
            r->rax = (uint64_t)-1;
            return;
        }
        /* Only what will be written is checked: checking brings the
           untouched pages in, and a buffer said to be a gigabyte long
           would get them all for a file of a few kilobytes */
        uint64_t n = size < a4 ? size : a4;
        if (n && !paging64_user_writable(a3, n)) {
            r->rax = (uint64_t)-1;
            return;
        }
        memcpy((void *)(uintptr_t)a3, f, n);
        r->rax = n;
        return;
    }
    case SYS64_PACKAGE: {
        /* The layout of struct tapp_info in user64/compat64.h */
        struct {
            char id[16], name[32], name_pl[32], exec[16];
            uint32_t version;
            int32_t art;
            uint32_t dock, size;
        } info;
        const struct package *p = package_at((int)a1);
        if (!p || !paging64_user_writable(a2, sizeof(info))) {
            r->rax = (uint64_t)-1;
            return;
        }
        memset(&info, 0, sizeof(info));
        memcpy(info.id, p->id, sizeof(info.id));
        memcpy(info.name, p->name, sizeof(info.name));
        memcpy(info.name_pl, p->name_pl, sizeof(info.name_pl));
        memcpy(info.exec, p->exec, sizeof(info.exec));
        info.version = p->version;
        info.art = p->art;
        info.dock = (uint32_t)p->dock;
        info.size = p->size;
        *(__typeof__(info) *)(uintptr_t)a2 = info;
        r->rax = 0;
        return;
    }
    case SYS64_PACKAGE_READ: {
        const struct package *p = package_at((int)a1);
        if (!p || a2 > p->size) {
            r->rax = (uint64_t)-1;
            return;
        }
        uint64_t n = p->size - a2 < a4 ? p->size - a2 : a4;
        if (n && !paging64_user_writable(a3, n)) {
            r->rax = (uint64_t)-1;
            return;
        }
        memcpy((void *)(uintptr_t)a3, (const uint8_t *)p->base + a2, n);
        r->rax = n;
        return;
    }
    case SYS64_PACKAGE_INSTALL: {
        /* Putting a program on the system for everybody is an
           administrator's to do, as replacing the system is */
        if (task64_level() != USER_ADMIN) {
            r->rax = (uint64_t)-2;
            return;
        }
        if (!a2 || a2 > 256u * 1024 * 1024 || !paging64_user_range(a1, a2)) {
            r->rax = (uint64_t)-1;
            return;
        }
        int rc = install_package((const void *)(uintptr_t)a1, (uint32_t)a2);
        if (rc == INSTPKG_NOW)
            desktop_packages_changed();
        r->rax = (uint64_t)(int64_t)rc;
        return;
    }
    case SYS64_UPDATE_ALLOWED:
        r->rax = (uint64_t)(int64_t)install_update_allowed();
        return;
    case SYS64_BT: {
        if (a1 == 1) {
            r->rax = (uint64_t)(int64_t)bt_scan_start();
            return;
        }
        if (a1 == 2 || a1 == 4) {       /* pair, forget: an address */
            char at[18];
            if (!paging64_user_range(a2, 17)) {
                r->rax = (uint64_t)-1;
                return;
            }
            memcpy(at, (const void *)(uintptr_t)a2, 17);
            at[17] = 0;
            r->rax = (uint64_t)(int64_t)(a1 == 2 ? bt_pair_start(at)
                                                 : bt_forget(at));
            return;
        }
        if (a1 == 3) {                  /* the numbers match, or not */
            bt_pair_answer(a2 != 0);
            r->rax = 0;
            return;
        }
        if (a1 != 0 || !paging64_user_writable(a2, sizeof(struct bt_info))) {
            r->rax = (uint64_t)-1;
            return;
        }
        /* Filled on the kernel's side and copied whole, so that a
           search finishing half way through is not seen half done */
        static struct bt_info bi;
        bt_info_fill(&bi);
        *(struct bt_info *)(uintptr_t)a2 = bi;
        r->rax = 0;
        return;
    }
    case SYS64_WIFI: {
        if (a1 == 1) {
            r->rax = (uint64_t)(int64_t)iwlwifi_scan_start();
            return;
        }
        if (a1 == 2) {                  /* join: started, not waited for */
            if (!paging64_user_range(a2, sizeof(struct wifi_join))) {
                r->rax = (uint64_t)-1;
                return;
            }
            struct wifi_join j = *(const struct wifi_join *)(uintptr_t)a2;
            j.ssid[sizeof(j.ssid) - 1] = 0;
            j.password[sizeof(j.password) - 1] = 0;
            r->rax = (uint64_t)(int64_t)iwlwifi_join_start(j.ssid, j.password);
            memset(&j, 0, sizeof(j));
            return;
        }
        if (a1 == 3) {
            iwlwifi_leave();
            r->rax = 0;
            return;
        }
        if (a1 == 4) {                  /* forget a kept network, by name */
            if (!paging64_user_range(a2, sizeof(struct wifi_join))) {
                r->rax = (uint64_t)-1;
                return;
            }
            struct wifi_join j = *(const struct wifi_join *)(uintptr_t)a2;
            j.ssid[sizeof(j.ssid) - 1] = 0;
            r->rax = (uint64_t)(int64_t)iwlwifi_forget(j.ssid);
            memset(&j, 0, sizeof(j));
            return;
        }
        if (a1 != 0 ||
            !paging64_user_writable(a2, sizeof(struct wifi_info))) {
            r->rax = (uint64_t)-1;
            return;
        }
        static struct wifi_info wi;
        iwlwifi_info_fill(&wi);
        *(struct wifi_info *)(uintptr_t)a2 = wi;
        r->rax = 0;
        return;
    }
    case SYS64_MIC: {
        /* As the camera: one program records, its end stops it */
        int me = task64_tgid();
        if (a1 == MIC_INFO) {
            if (!paging64_user_writable(a2, sizeof(struct mic_info))) {
                r->rax = (uint64_t)-1;
                return;
            }
            struct mic_info *mi = (struct mic_info *)(uintptr_t)a2;
            memset(mi, 0, sizeof(*mi));
            mi->present = hda_mic_present();
            mi->recording = hda_mic_on();
            mi->owner = hda_mic_who();
            mi->rate = 48000;
            mi->channels = 2;
            const char *nm = hda_mic_name();
            for (int i = 0; nm[i] && i < (int)sizeof(mi->name) - 1; i++)
                mi->name[i] = nm[i];
            r->rax = 0;
        } else if (a1 == MIC_OPEN) {
            r->rax = (uint64_t)(int64_t)hda_mic_start(me);
        } else if (a1 == MIC_READ) {
            if (hda_mic_who() != me || a3 > 48000 ||
                !paging64_user_writable(a2, a3 * 4)) {
                r->rax = (uint64_t)-1;
                return;
            }
            r->rax = (uint64_t)(int64_t)hda_mic_read(
                (int16_t *)(uintptr_t)a2, (uint32_t)a3);
        } else if (a1 == MIC_CLOSE) {
            if (hda_mic_who() == me)
                hda_mic_stop();
            r->rax = 0;
        } else {
            r->rax = (uint64_t)-1;
        }
        return;
    }
    case SYS64_CAMERA: {
        /* One program has the camera at a time; it is the one that may
           take its frames and close it, and its end closes it too */
        int me = task64_tgid();
        if (a1 == CAM_INFO) {
            if (!paging64_user_writable(a2, sizeof(struct cam_info))) {
                r->rax = (uint64_t)-1;
                return;
            }
            static struct cam_info ci;
            uvc_info(&ci);
            *(struct cam_info *)(uintptr_t)a2 = ci;
            r->rax = 0;
        } else if (a1 == CAM_OPEN) {
            r->rax = (uint64_t)(int64_t)uvc_start((int)a2, me);
        } else if (a1 == CAM_FRAME) {
            if (!paging64_user_writable(a2, sizeof(struct cam_frame))) {
                r->rax = (uint64_t)-1;
                return;
            }
            struct cam_frame *cf = (struct cam_frame *)(uintptr_t)a2;
            if (uvc_owner() != me ||
                !paging64_user_writable(cf->buf, cf->cap)) {
                r->rax = (uint64_t)-1;
                return;
            }
            uint32_t seq = cf->seq, len = 0;
            const uint8_t *f = uvc_frame(&len, &seq);
            if (!f) {
                r->rax = 0;
                return;
            }
            if (len > cf->cap) {
                r->rax = (uint64_t)-2;      /* a buffer too small */
                return;
            }
            memcpy((void *)(uintptr_t)cf->buf, f, len);
            const struct uvc_desc *d = uvc_desc();
            struct cam_info ci;
            uvc_info(&ci);
            cf->seq = seq;
            cf->bytes = len;
            if (d && ci.streaming >= 0) {
                cf->fourcc = d->modes[ci.streaming].fourcc;
                cf->w = d->modes[ci.streaming].w;
                cf->h = d->modes[ci.streaming].h;
            }
            r->rax = len;
        } else if (a1 == CAM_CLOSE) {
            if (uvc_owner() == me)
                uvc_stop();
            r->rax = 0;
        } else {
            r->rax = (uint64_t)-1;
        }
        return;
    }
    case SYS64_DEVICE: {
        if ((int64_t)a1 < 0 ||
            !paging64_user_writable(a2, sizeof(struct device_info))) {
            r->rax = (uint64_t)-1;
            return;
        }
        static struct device_info di;
        int found = devices_get((int)a1, &di);
        if (found)
            *(struct device_info *)(uintptr_t)a2 = di;
        r->rax = (uint64_t)found;
        return;
    }
    case SYS64_PCI_INFO: {
        struct pci_info info;
        struct pci_dev dev;
        uint32_t class_code;
        if ((int64_t)a1 < 0 || !paging64_user_writable(a2, sizeof(info))) {
            r->rax = (uint64_t)-1;
            return;
        }
        int found = pci_enumerate((int)a1, &dev, &class_code);
        if (found <= 0) {
            r->rax = (uint64_t)(int64_t)found;
            return;
        }
        info.bus = (uint32_t)dev.bus;
        info.slot = (uint32_t)dev.slot;
        info.function = (uint32_t)dev.func;
        info.vendor = dev.vendor;
        info.device = dev.device;
        info.class_code = class_code;
        *(struct pci_info *)(uintptr_t)a2 = info;
        r->rax = 1;
        return;
    }
    case SYS64_UPDATE_WRITE: {
        /* Replacing the system is the most an admin can do */
        if (task64_level() != USER_ADMIN) {
            r->rax = (uint64_t)-2;
            return;
        }
        /* A file up to the size of the EFI partition it goes to: the
           initrd has passed 64 MiB, and an update that refused it would
           leave every machine on the release it has */
        if (!a3 || a3 > 256 * 1024 * 1024 || !paging64_user_range(a2, a3)) {
            r->rax = (uint64_t)-1;
            return;
        }
        r->rax = (uint64_t)(int64_t)install_update_file((int)a1,
                     (const void *)(uintptr_t)a2, (uint32_t)a3);
        return;
    }
    case SYS64_UPDATE_ROLLBACK:
        if (task64_level() != USER_ADMIN)
            r->rax = (uint64_t)-2;
        else
            r->rax = (uint64_t)(int64_t)install_update_rollback();
        return;
    case SYS64_SET_FS:
        /* Only an address the program could have - a kernel address in
           FS would not let it read the kernel (the pages say so), but
           there is no reason to allow it */
        if (a1 && !paging64_user_range(a1, 8)) {
            r->rax = (uint64_t)-1;
            return;
        }
        task64_set_fsbase(a1);
        r->rax = 0;
        return;
    case SYS64_NOTIFY: {
        char title[40], body[80];
        if (text_from_ring3(a1, title, sizeof(title)) < 0 ||
            text_from_ring3(a2, body, sizeof(body)) < 0) {
            r->rax = (uint64_t)-1;
            return;
        }
        /* on its program's thread, not on one named after its title */
        desktop_note((int)task64_current_id(), -1, NOTE_NORMAL, title, body,
                     0, 0);
        r->rax = 0;
        return;
    }
    case SYS64_NOTE: {
        struct {
            int32_t win, weight;
            char title[40], body[80];
            char act[2][NOTE_ACT_LEN];
        } n;
        if (!paging64_user_range(a1, sizeof(n))) {
            r->rax = (uint64_t)-1;
            return;
        }
        n = *(const typeof(n) *)(uintptr_t)a1;
        n.title[sizeof(n.title) - 1] = 0;
        n.body[sizeof(n.body) - 1] = 0;
        n.act[0][NOTE_ACT_LEN - 1] = n.act[1][NOTE_ACT_LEN - 1] = 0;
        r->rax = (uint64_t)(int64_t)desktop_note(
            (int)task64_current_id(), n.win, n.weight, n.title, n.body,
            n.act[0], n.act[1]);
        return;
    }
    case SYS64_SHUTTLE: {
        struct {
            int32_t win, kind, value;
            uint32_t dye;
            char title[40], sub[40];
        } a;
        if (!paging64_user_range(a1, sizeof(a))) {
            r->rax = (uint64_t)-1;
            return;
        }
        a = *(const typeof(a) *)(uintptr_t)a1;
        a.title[sizeof(a.title) - 1] = 0;
        a.sub[sizeof(a.sub) - 1] = 0;
        r->rax = (uint64_t)(int64_t)desktop_shuttle(
            (int)task64_current_id(), a.win, a.kind, a.value, a.dye, a.title,
            a.sub);
        return;
    }
    case SYS64_BG_PREVIEW: {
        struct { int32_t bg, dark, w, h; uint64_t out; } c;
        if (!paging64_user_range(a1, sizeof(c))) {
            r->rax = (uint64_t)-1;
            return;
        }
        c = *(const __typeof__(c) *)(uintptr_t)a1;
        /* Each side bounded before they are multiplied: two large ones
           make a product that wraps in 32 bits to something small, and
           the buffer checked would be smaller than the one painted */
        if (c.w <= 0 || c.h <= 0 || c.w > BG_PREVIEW_SIDE ||
            c.h > BG_PREVIEW_SIDE || c.w * c.h > BG_PREVIEW_MAX ||
            !paging64_user_writable(c.out, (uint64_t)c.w * c.h * 4)) {
            r->rax = (uint64_t)-1;
            return;
        }
        r->rax = (uint64_t)(int64_t)desktop_bg_preview(
            c.bg, c.dark, c.w, c.h, (uint32_t *)(uintptr_t)c.out);
        return;
    }
    case SYS64_WIN_TRUECOL:
        r->rax = (uint64_t)(int64_t)desktop_win_truecolour(
            (int)a1, task64_current_id());
        return;
    case SYS64_WIN_KEYBOARD:
        r->rax = 0;                      /* the PC has a real one */
        return;
    case SYS64_WIN_BACK:
        r->rax = 0;                      /* the PC has no back gesture */
        return;
    case SYS64_WIN_FULL:
        r->rax = (uint64_t)(int64_t)desktop_win_full(
            (int)a1, task64_current_id(), (int)a2);
        return;
    case SYS64_WIN_INPUT:
        r->rax = (uint64_t)(int64_t)desktop_win_input(
            (int)a1, task64_current_id(), (int)a2);
        return;
    case SYS64_SCREEN:
        r->rax = ((uint64_t)(uint32_t)video_w() << 32) |
                 (uint32_t)video_h();
        return;
    case SYS64_BACKLIGHT:
        if ((int64_t)a1 >= 0)
            backlight_set(a1 > 100 ? 100 : (int)a1);
        r->rax = (uint64_t)(int64_t)(backlight_present() ? backlight_level()
                                                         : -1);
        return;
    case SYS64_LID:
        r->rax = (uint64_t)(int64_t)power_lid();
        return;
    case SYS64_NOW_PLAYING: {
        struct { int32_t win, state; char title[64]; } np;
        if (!paging64_user_range(a1, sizeof(np))) {
            r->rax = (uint64_t)-1;
            return;
        }
        np = *(const typeof(np) *)(uintptr_t)a1;
        np.title[sizeof(np.title) - 1] = 0;
        r->rax = (uint64_t)(int64_t)desktop_now_playing(
            np.win, task64_current_id(), np.state, np.title);
        return;
    }
    case SYS64_WIN_BLIT32:
    case SYS64_WIN_BLITHI: {
        struct win_blit_cmd64 {
            int32_t x, y, w, h;
            uint64_t pixels;
        } c;
        if (!paging64_user_range(a2, sizeof(c))) {
            r->rax = (uint64_t)-1;
            return;
        }
        c = *(const struct win_blit_cmd64 *)(uintptr_t)a2;
        if (c.w <= 0 || c.h <= 0 || c.w > 1024 || c.h > 1024 ||
            c.w * c.h > 1024 ||
            !paging64_user_range(c.pixels, (uint64_t)(c.w * c.h) * 4)) {
            r->rax = (uint64_t)-1;
            return;
        }
        r->rax = (uint64_t)(int64_t)(nr == SYS64_WIN_BLITHI ?
            desktop_win_blit_hi : desktop_win_blit32)(
            (int)a1, task64_current_id(), c.x, c.y, c.w, c.h,
            (const uint32_t *)(uintptr_t)c.pixels);
        return;
    }
    case SYS64_PALETTE: {
        if (!paging64_user_writable(a1, 256 * sizeof(uint32_t))) {
            r->rax = (uint64_t)-1;
            return;
        }
        uint32_t *out = (uint32_t *)(uintptr_t)a1;
        for (int i = 0; i < 256; i++)
            out[i] = video_palette_rgb((uint8_t)i);
        r->rax = 0;
        return;
    }
    case SYS64_WIN_TITLE: {
        char title[64];
        if (text_from_ring3(a2, title, sizeof(title)) < 0) {
            r->rax = (uint64_t)-1;
            return;
        }
        r->rax = (uint64_t)(int64_t)desktop_win_title(
            (int)a1, task64_current_id(), title);
        return;
    }
    case SYS64_VOLUME:
        /* the one FAT volume and the disk pointed at for it: not while
           an install step or another program works on them (fat_hold) */
        if (a1 == VOL64_MEDIA || a1 == VOL64_FORMAT) {
            r->rax = (uint64_t)(int64_t)volume_call(a1, a2, a3, a4);
            return;
        }
        fat_hold();
        r->rax = (uint64_t)(int64_t)volume_call(a1, a2, a3, a4);
        fat_let_go();
        return;
    case SYS64_FS_USAGE: {
        uint64_t used, total;
        if (!paging64_user_writable(a1, 2 * sizeof(uint64_t))) {
            r->rax = (uint64_t)-1;
            return;
        }
        fs_usage(&used, &total);
        uint64_t *out = (uint64_t *)(uintptr_t)a1;
        out[0] = used * fs_block_size();
        out[1] = total * fs_block_size();
        r->rax = total ? 0 : (uint64_t)-1;
        return;
    }
    case SYS64_PROCSTAT: {
        /* What every program has used is no secret, as 'ps' is not:
           the figures describe the machine's load, not what is in
           anyone's memory */
        struct procstat64 st;
        if (!paging64_user_writable(a2, sizeof(st)) ||
            task64_stat((int)a1, &st) < 0) {
            r->rax = (uint64_t)-1;
            return;
        }
        *(struct procstat64 *)(uintptr_t)a2 = st;
        r->rax = 0;
        return;
    }
    case SYS64_MACHSTAT: {
        struct machstat64 m;
        if (!paging64_user_writable(a1, sizeof(m))) {
            r->rax = (uint64_t)-1;
            return;
        }
        memset(&m, 0, sizeof(m));
        int n = smp_started() + 1;   /* the boot core, and those woken */
        m.cores = (uint32_t)(n < 1 ? 1 : n > MACHSTAT_CORES ? MACHSTAT_CORES
                                                          : n);
        m.hz = 100;
        for (int c = 0; c < MACHSTAT_CORES; c++)
            task64_core_ticks(c, &m.ticks[c], &m.busy[c]);
        blk_bytes(&m.disk_read, &m.disk_written);
        net_bytes(&m.net_rx, &m.net_tx);
        m.ram_kib = pmm_ram_kib();
        m.used_kib = pmm_used_frames() * 4;
        const char *d = blk_present() ? blk_short_name() : "no disk";
        for (int i = 0; d[i] && i < (int)sizeof(m.disk) - 1; i++)
            m.disk[i] = d[i];
        const char *nn = netdev_present() ? netdev_name() : "no network";
        for (int i = 0; nn[i] && i < (int)sizeof(m.net) - 1; i++)
            m.net[i] = nn[i];
        *(struct machstat64 *)(uintptr_t)a1 = m;
        r->rax = 0;
        return;
    }
    case SYS64_SYNC:
        r->rax = (uint64_t)(int64_t)fs_sync();
        return;
    case SYS64_KIOSK:
        r->rax = (uint64_t)(int64_t)desktop_kiosk_ask(
            (int)task64_current_id(), (int)a1, (int)a2);
        return;
    case SYS64_WIN_THEMEBAR:
        r->rax = (uint64_t)(int64_t)desktop_win_theme_bar(
            (int)a1, task64_current_id(), (int)a2);
        return;
    case SYS64_WIN_KEEP:
        r->rax = (uint64_t)(int64_t)desktop_win_keep((int)a1,
                                                     task64_current_id());
        return;
    default:
        printk("[kernel] unknown system call %u\n", (uint32_t)nr);
        r->rax = (uint64_t)-1;
        return;
    }
}
