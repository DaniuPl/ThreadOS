/* Common interrupt handling in long mode
 *
 * A processor exception stops the system with a diagnostic, and a
 * hardware interrupt goes to the handler registered by a driver.
 */

#include <stddef.h>
#include <stdint.h>
#include "../kernel/include/isr.h"
#include "../kernel/include/pic.h"
#include "../kernel/include/smp.h"
#include "../kernel/include/tlb.h"
#include "../kernel/include/biglock.h"
#include "../kernel/include/printk.h"
#include "../kernel/include/vga.h"
#include "task64.h"
#include "elf64.h"
#include "isr64.h"
#include "../kernel/include/random.h"
#include "paging64.h"
#include "vprot64.h"
#include "signal64.h"
#include "../kernel/include/pmm.h"
#include "../kernel/include/string.h"
#include "../kernel/include/fs.h"
#include "../kernel/include/blk.h"

static const char *exception_names[32] = {
    "Divide Error", "Debug", "NMI", "Breakpoint",
    "Overflow", "BOUND Range Exceeded", "Invalid Opcode",
    "Device Not Available", "Double Fault", "Coprocessor Segment Overrun",
    "Invalid TSS", "Segment Not Present", "Stack-Segment Fault",
    "General Protection Fault", "Page Fault", "(reserved)",
    "x87 FPU Error", "Alignment Check", "Machine Check",
    "SIMD FP Exception", "Virtualization Exception", "Control Protection",
    "(reserved)", "(reserved)", "(reserved)",
    "(reserved)", "(reserved)", "(reserved)",
    "(reserved)", "(reserved)", "(reserved)",
    "(reserved)",
};

static irq_handler_t irq_handlers[16];

/* The trace left by the last exception from ring 3 - to be inspected
   after the guilty program is no longer alive */
static int user_fault_seen;
static uint32_t user_fault_vec, user_fault_err;
static uint32_t heap_pages;        /* how many heap pages really came into being */
static uint32_t stack_pages;       /* and how many pages the stack gained */
static uint32_t mmap_pages;        /* and how many were read from mapped files */
static uint64_t user_fault_addr;

int isr64_user_fault(void)            { return user_fault_seen; }
uint32_t isr64_user_fault_vector(void) { return user_fault_vec; }
uint32_t isr64_user_fault_err(void)    { return user_fault_err; }
uint64_t isr64_user_fault_addr(void)   { return user_fault_addr; }
void isr64_forget_user_fault(void)     { user_fault_seen = 0; }
uint32_t isr64_heap_pages(void)        { return heap_pages; }
uint32_t isr64_stack_pages(void)       { return stack_pages; }
uint32_t isr64_mmap_pages(void)        { return mmap_pages; }

static uint64_t read_cr2(void)
{
    uint64_t cr2;
    __asm__ volatile("movq %%cr2, %0" : "=r"(cr2));
    return cr2;
}

void irq_install_handler(int irq, irq_handler_t handler)
{
    if (irq >= 0 && irq < 16)
        irq_handlers[irq] = handler;
}

static void isr64_dispatch(struct regs *r);

/* Entry into the kernel from ring 3 takes the big kernel lock.
 *
 * A program may run on any core, but inside the kernel there is to be
 * one at a time. An interrupt that caught the processor already in the
 * kernel takes nothing new: the lock is recursive. */
/* --- the fault causes that need no big kernel lock -------------------
 *
 * Heap, stack and anonymous memory in the mapping area. A frame, four
 * kilobytes of zeros and one entry in a table - and all three have
 * locks of their own. Everything else reaches for the disk or for the
 * task list and goes in as before.
 *
 * Returns 1 when it dealt with the fault.
 */
/* The rights of a fresh page of a program's: what the program said of
   it (mprotect, kernel64/vprot64.c), and where it said nothing,
   writable, and executable only in the window for code
   (USER64_EXEC_BASE), which the program asked for as such */
static uint64_t data_or_code(uint64_t addr)
{
    int prot = vprot64_get(paging64_current_space(), addr);
    if (prot >= 0) {
        uint64_t right = PG_USER;
        if (prot & VPROT_WRITE)
            right |= PG_WRITE;
        if (!(prot & VPROT_EXEC))
            right |= PG_NX;
        return right;
    }
    return task64_in_exec(addr) ? PG_USER | PG_WRITE
                                : PG_USER | PG_WRITE | PG_NX;
}

/* May the program's access bring this page in? Not where it said the
   page is not to be touched, and not for a write where it said only
   reading. (A page brought in for reading where only reading is
   allowed comes without write permission: data_or_code.) */
static int access_allowed(uint64_t addr, int write)
{
    int prot = vprot64_get(paging64_current_space(), addr);
    return prot < 0 || (prot && (!write || (prot & VPROT_WRITE)));
}

static int demand_page_nolock(uint64_t addr, int store)
{
    uint64_t page = addr & ~0xFFFULL;
    uint32_t first = 0, remaining = 0, write = 0;

    int in_heap = task64_in_heap(addr);
    int in_mmap = task64_in_mmap(addr);
    int in_stack = addr < USER64_STACK_TOP &&
                   addr >= USER64_STACK_TOP - USER64_STACK_MAX;
    if (!in_heap && !in_mmap && !in_stack)
        return 0;
    if (in_mmap && !access_allowed(addr, store))
        return 0;                   /* the program's own word: a fault */
    if (in_mmap && task64_mmap_find(addr, &first, &remaining, &write))
        return 0;                   /* a file - that one reaches for the disk */
    /* The processor found nothing here, yet the page is there now:
       another thread of the program touched it on another core in
       between and brought it. The instruction is to be repeated, not
       judged - handed on, it reached the locked path's "present, so
       not absence" and a fresh page shared by two threads killed the
       program (malloc's new group, touched by both at once). An access
       the page does not allow faults again, as present this time. */
    if (paging64_lookup(page))
        return 1;
    if (!paging64_entry_empty(page))
        return 0;                   /* on the disk - not ours */

    uint32_t frame = pmm_alloc_user_frame();
    if (!frame)
        return 0;                   /* out of memory - let the locked path try */
    memset(phys_ptr(frame), 0, PAGE_SIZE);
    if (paging64_map_if_absent(page, frame, data_or_code(addr))) {
        if (in_stack)
            stack_pages++;
        else if (in_mmap)
            mmap_pages++;
        else
            heap_pages++;
        return 1;
    }
    /* Not mapped. Another core got here first with its own frame - the
       page is there, the instruction may be repeated, ours is spare.
       Or the page's 2 MiB has no table yet and no frame was left for
       one: ours was the last, and only the locked path can evict to
       make another. Taken for the first, that came back here for ever,
       the last frame taken and given back each time (t_swap64, the
       edge). */
    pmm_free_frame(frame);
    return !paging64_entry_empty(page);
}

/* A fresh zeroed page at 'page', writable and with no execute
   permission - there is no code in a program's data, and if there were,
   the processor would not run it - unless it lies in the window for
   code a program writes itself (data_or_code). Mapped only where
   nothing is yet: another core may be faulting on the same page through
   the path above. 1 = the page is there now, whoever brought it. */
static int fresh_page(uint64_t page, uint32_t *count)
{
    uint32_t frame = pmm_alloc_user_frame();
    if (!frame)
        return 0;
    memset(phys_ptr(frame), 0, PAGE_SIZE);
    if (paging64_map_if_absent(page, frame, data_or_code(page))) {
        (*count)++;
        return 1;
    }
    pmm_free_frame(frame);
    return paging64_lookup(page) != 0;
}

/* The program's own page that is not there (see paging64.h). A fault
 * from ring 3 comes here, and so does the kernel before it touches a
 * buffer a program passed to a system call: a program may well hand
 * over memory it asked for and never touched, and that memory is still
 * its own. */
int isr64_page_in(uint64_t addr)
{
    uint64_t page = addr & ~0xFFFULL;

    /* Nothing of a range the program made untouchable comes in, from
       the disk or fresh - by its own access, or by a system call's
       look at a buffer in it (that one then fails with EFAULT, as on
       Linux) */
    if (task64_in_mmap(addr) && !access_allowed(addr, 0))
        return 0;

    /* A page that went out to disk. We fetch it back - as far as the
       program is concerned nothing happened beyond a moment's delay. */
    if (paging64_swap_in(paging64_current_space(), addr))
        return 1;
    /* Present now, though absent when the processor looked (every
       caller comes here on absence): another core brought it in the
       meantime. Repeating the access is the answer - one the page does
       not allow faults again as present, and is judged then. */
    if (paging64_lookup(page))
        return 1;

    /* A page of a file mapped into memory.
     *
     * The bytes come from disk only now - through the block layer, by
     * the numbers worked out when the mapping was set up. We do not
     * step into file system code here: it has one shared buffer for a
     * block, and a page fault can land in the middle of any file
     * operation.
     *
     * The tail of the last page is zeroed out - a file ends where it
     * ends.
     *
     * A writable mapping gets write permission and the PG_FILE flag;
     * without it the page is read-only and an attempted write has to
     * end in a fault rather than in data quietly getting lost. */
    uint32_t first = 0, remaining = 0, write = 0;
    if (task64_mmap_find(addr, &first, &remaining, &write)) {
        /* A read-only page is a program's page like any other, which
           the swapper sends out: from where programs' pages come, and
           noted as one, or a run of frames could never be made across
           it. A writable one stays the file's (PG_FILE) and never goes. */
        uint32_t frame = write ? pmm_alloc_frame() : pmm_alloc_user_frame();
        if (!frame)
            return 0;
        uint8_t *dst = phys_ptr(frame);
        memset(dst, 0, PAGE_SIZE);
        /* the block size is the format's constant: asking for it
           steps into no file system state */
        uint32_t bs = fs_block_size();
        for (uint32_t b = 0; bs && b < PAGE_SIZE / bs &&
                             remaining > b * bs; b++) {
            uint32_t block = task64_mmap_block(addr, first + b);
            if (!block)
                break;
            /* as the file system has it in memory, if it does: a
               write() a moment ago may not be on the disk yet */
            fs_block_fill(block, dst + b * bs);
        }
        uint64_t right = PG_USER | PG_NX;
        if (write)
            right |= PG_WRITE | PG_FILE;
        if (paging64_map_if_absent(page, frame, right)) {
            mmap_pages++;
            return 1;
        }
        pmm_free_frame(frame);
        return paging64_lookup(page) != 0;
    }

    /* Anonymous memory the process asked for in the mapping area.
     *
     * The same bargain as the heap: asking reserved addresses and
     * nothing more, and the page appears the moment somebody touches
     * it. This is what a thread's stack is made of, so it has to come
     * AFTER the mapped-file case - both live in the same area, and a
     * file has contents while this has zeros. */
    if (task64_in_mmap(addr))
        return fresh_page(page, &mmap_pages);

    /* The stack, which has just grown downwards.
     *
     * A program gets four pages to start with and we add the rest under
     * its fingers - exactly like the heap. The limit is there so that a
     * wild pointer does not quietly turn into a mapped page: below it a
     * page fault stays a fault. */
    if (addr < USER64_STACK_TOP && addr >= USER64_STACK_TOP - USER64_STACK_MAX)
        return fresh_page(page, &stack_pages);

    /* A heap page the program asked for but which does not exist yet.
     * This is not an error but the moment memory becomes real: asking
     * for a megabyte cost zero, and payment is due only for the pages
     * actually used. */
    if (task64_in_heap(addr))
        return fresh_page(page, &heap_pages);
    return 0;
}

/* How many page faults were served without the big kernel lock, and
   how many had to take it. Nothing depends on these; they are here so
   that the question "is the lock really not being taken" has an answer
   that is not a stopwatch. */
static uint32_t faults_nolock;
static uint32_t faults_locked;

/* Counted on any core at once - that is the point of not taking the
   lock - so the count goes up in one locked instruction. A plain ++ is
   a read and a write, and two cores doing it together lose one: the
   test saw 17980 of 18000. */
static inline void count_nolock(void)
{
    __atomic_fetch_add(&faults_nolock, 1, __ATOMIC_RELAXED);
}

uint32_t isr_faults_nolock(void) { return faults_nolock; }
uint32_t isr_faults_locked(void) { return faults_locked; }

void isr64_handler(struct regs *r)
{
    int z_ring3 = (r->cs & 3) == 3;

    /* A page fault is the commonest way into the kernel there is, and
       most of them are not errors. Those causes are served before the
       lock is taken - the tables, the frame allocator and the
       translation buffers have locks of their own. Copy-on-write goes
       the same way, and it is the sharper case: there the page is
       present and the frame under it changes. */
    if (r->int_no == 14) {
        uint64_t cr2 = read_cr2();
        if (((r->err_code & 0x02) &&
             paging64_handle_cow(cr2, (int)(r->err_code & 0x01))) ||
            (z_ring3 && !(r->err_code & 0x01) &&
             demand_page_nolock(cr2, (r->err_code & 0x02) != 0))) {
            count_nolock();
            /* A thread that only touches new memory still takes a
               signal sent to it on its way back */
            if (z_ring3 && task64_signal_pending()) {
                biglock_enter();
                signal64_deliver(r);
                biglock_leave();
            }
            return;
        }
        faults_locked++;
    }

    /* A device's interrupt runs under the big lock, whatever it
       interrupted. The controller sends them all to the boot core, and
       kernel code there used to hold the lock everywhere; now some of
       it runs without (its idle task, a file system call gone from
       under it - kernel/fs.c), and a handler meeting another core in
       the middle of the same driver or the network stack would find
       its structures half-changed. Taking it there cannot hang: such
       code holds no spinlock with interrupts on. Held already, it is
       only counted once more. */
    int device = r->int_no >= IRQ_BASE && r->int_no < IRQ_BASE + 16;
    if (z_ring3 || device)
        biglock_enter();
    isr64_dispatch(r);
    /* A program interrupted mid-step is the most frequent moment at
       which a signal can be delivered - and the only one that works
       even when the program asks the kernel for nothing: a thread
       computing on a secondary core comes here on its timer's tick and
       on nothing else */
    if (z_ring3)
        signal64_deliver(r);
    if (z_ring3 || device)
        biglock_leave();
}


static void isr64_dispatch(struct regs *r)
{
    if (r->int_no < 32) {
        /* A breakpoint is a trap exception: report it and carry on */
        if (r->int_no == 3) {
            printk("[INT3] a breakpoint at rip=%x\n", (uint32_t)r->rip);
            return;
        }

        /* A write to a page shared after a fork is not an error but a bill
         * to be paid: the page has to be split and the program allowed
         * to repeat the instruction.
         *
         * We check this before anything else and regardless of the
         * ring - with write protection enabled the kernel gets a fault
         * here too when it writes to a process's memory. */
        if (r->int_no == 14 && (r->err_code & 0x02) &&
            paging64_handle_cow(read_cr2(), (int)(r->err_code & 0x01)))
            return;

        /* A page that is not there. For a program that may be a page of
         * its own that it has simply not touched yet (isr64_page_in).
         * The kernel gets here only on a program's page that went out
         * to disk while a system call was using it - it was there when
         * the call checked the pointer - so for the kernel the disk is
         * the only answer. */
        if (r->int_no == 14 && !(r->err_code & 0x01)) {
            uint64_t addr = read_cr2();
            if ((r->cs & 3) == 3
                    ? isr64_page_in(addr)
                    : paging64_swap_in(paging64_current_space(), addr))
                return;
        }

        /* An exception from ring 3 is the PROGRAM's error, not the
         * system's.
         *
         * The two lowest bits of the code selector say where the
         * interrupt came from - and it is the processor that puts them
         * there, so the program has no way of lying. If it was at
         * fault, only it dies: the kernel prints what happened and
         * goes back to work. Stopping the whole system because one
         * program reached where it must not was fine in the days
         * before memory protection.
         *
         * The handler does not return from this exception: schedule()
         * switches to another thread and the interrupt frame is
         * abandoned together with the dead task's stack. */
        if ((r->cs & 3) == 3) {
            /* A program that handles its faults hears of this one as
               Linux tells it - the signal, why (si_code) and where -
               on its way back; one that does not is ended below */
            int sig = 0, code = 0;
            uint64_t where = r->rip;
            switch (r->int_no) {
            case 14:
                /* Something of the program's there, but not to be done
                   that way - or, as far as the program is concerned,
                   nothing: the kernel's own pages are no more its than
                   pages that are not there */
                where = read_cr2();
                /* A page another thread has just opened (mprotect)
                   between the processor's look and this one: the
                   access is repeated, not punished */
                if (paging64_access_ok(where, (r->err_code & 0x02) != 0,
                                       (r->err_code & 0x10) != 0))
                    return;
                sig = SIG_SEGV;
                /* A range the program closed itself (mprotect) is
                   there, only not to be used so - ACCERR, as Linux
                   says of a mapping without the right */
                code = (task64_in_mmap(where) &&
                        vprot64_get(paging64_current_space(), where) >= 0) ||
                       ((r->err_code & 0x01) && paging64_user_range(where, 1))
                       ? SEGV_ACCERR : SEGV_MAPERR;
                break;
            case 13:
                sig = SIG_SEGV;
                code = SI_KERNEL;
                where = 0;
                break;
            case 12:
                sig = SIG_BUS;
                code = SI_KERNEL;
                where = 0;
                break;
            case 6:
                sig = SIG_ILL;
                code = ILL_ILLOPN;
                break;
            case 0:
                sig = SIG_FPE;
                code = FPE_INTDIV;
                break;
            case 16:
            case 19:
                sig = SIG_FPE;
                code = FPE_FLTINV;
                break;
            case 17:
                sig = SIG_BUS;
                code = BUS_ADRALN;
                break;
            }
            if (sig && task64_fault_signal(sig, code, where))
                return;
            user_fault_seen = 1;
            user_fault_vec = (uint32_t)r->int_no;
            user_fault_err = (uint32_t)r->err_code;
            user_fault_addr = r->int_no == 14 ? read_cr2() : r->rip;

            vga_set_color(VGA_LIGHT_RED, VGA_BLACK);
            /* (the address whole: the mapping area lies above 4 GiB,
               and its low half alone points into the kernel's image) */
            if (user_fault_addr >> 32)
                printk("[kernel] exception %u (%s) in a program: err=%x, "
                       "rip=%x, address=%x:%x\n",
                       (uint32_t)r->int_no, exception_names[r->int_no],
                       (uint32_t)r->err_code, (uint32_t)r->rip,
                       (uint32_t)(user_fault_addr >> 32),
                       (uint32_t)user_fault_addr);
            else
                printk("[kernel] exception %u (%s) in a program: err=%x, "
                       "rip=%x, address=%x\n",
                       (uint32_t)r->int_no, exception_names[r->int_no],
                       (uint32_t)r->err_code, (uint32_t)r->rip,
                       (uint32_t)user_fault_addr);
            vga_set_color(VGA_LIGHT_GREY, VGA_BLACK);
            task64_kill_fault(exception_names[r->int_no], user_fault_addr);
        }

        printk_screen_output(1);
        vga_set_color(VGA_LIGHT_RED, VGA_BLACK);
        printk("\n!!! CPU EXCEPTION %u: %s (err=%x)\n",
               (uint32_t)r->int_no, exception_names[r->int_no],
               (uint32_t)r->err_code);
        printk("rip=%x:%x rsp=%x:%x\n",
               (uint32_t)(r->rip >> 32), (uint32_t)r->rip,
               (uint32_t)(r->rsp >> 32), (uint32_t)r->rsp);
        if (r->int_no == 14) {
            uint64_t cr2 = read_cr2();
            printk("Page fault at the address (CR2): %x:%x\n",
                   (uint32_t)(cr2 >> 32), (uint32_t)cr2);
        }
        printk("The system has stopped.\n");
        for (;;)
            __asm__ volatile("cli; hlt");
    }

    /* The local APIC timer. It did not come through the PIC, so there is
       nothing to close there - the acknowledgement goes to this core's
       own APIC. On a secondary core this is the only interrupt that
       arrives at all. */
    if (r->int_no == 48) {
        random_add_interrupt(16);
        smp_timer_tick();
        return;
    }

    /* A wake-up from another core. It carries no content: the point was
       only to pull this processor out of a hlt instruction. */
    if (r->int_no == 49) {
        smp_wakeup_recv();
        return;
    }

    /* A mapping has changed on another core and it is waiting for our
       answer. Nothing here may take a lock: the core on the other side
       is holding one and standing still until we reply. */
    if (r->int_no == 50) {
        tlb_ipi_recv();
        return;
    }

    if (r->int_no >= IRQ_BASE && r->int_no < IRQ_BASE + 16) {
        int irq = (int)(r->int_no - IRQ_BASE);
        /* EOI before the handler: the timer's may switch tasks and not
           come back here for a while, and until the PIC hears the EOI
           it sends nothing more */
        pic_send_eoi(irq);
        random_add_interrupt(irq);
        if (irq_handlers[irq])
            irq_handlers[irq](r);
    }
}
