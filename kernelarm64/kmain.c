/* ThreadOS on ARM64 - the kernel's first steps
 *
 * Stage one established, from the machine itself, the facts every
 * later stage stands on - the level it runs at, the processor, the
 * memory, the cores - and said them on the serial port, where a test
 * can hold them against what QEMU was told to build.
 *
 * Stage two made it a machine that can be relied on: exceptions are
 * caught and named instead of hanging the core, the MMU gives every
 * range of memory its proper kind and leaves address 0 unmapped, and
 * the interrupt controller delivers the timer, a hundred times a
 * second.
 *
 * Stage three gives it memory to hand out and more than one thing to
 * do at a time: pages from the device tree's RAM, the shared kernel
 * heap (kernel/heap.c, the same file the x86 kernels use) on top of
 * them, threads the timer takes turns between, and every core the
 * board has, woken through the firmware.
 *
 * Stage four is a phone's: a screen (QEMU's ramfb, upright, 720 x 1280),
 * the initrd with the fonts (through fw_cfg), the time (PL031), a
 * touchscreen (virtio-input) and on them ThreadOS mobile's first shell
 * (mobile.c), drawn by the PC's own graphics code - each only when the
 * machine has it, so a virt machine without them boots as before.
 *
 * Stage five runs programs: an AArch64 ELF file from the initrd in an
 * address space of its own, at EL0, entering the kernel only by a system
 * call, an interrupt or a fault - which ends the program, not the
 * kernel (proc.c). The command line's run=NAME,ARG,... words start
 * them, all at once, and their ends are said with their codes.
 *
 * Two self-tests can be asked for on the command line (QEMU's -append,
 * which lands in the device tree's /chosen/bootargs): selftest=brk
 * takes a breakpoint and must come back with the registers intact,
 * selftest=abort reads address 0x10 and must be stopped by the MMU.
 */

#include <stdint.h>
#include "arm64.h"
#include "uart.h"
#include "fdt.h"
#include "fbcon.h"
#include "thread.h"
#include "fwcfg.h"
#include "video64.h"
#include "rtc.h"
#include "virtio.h"
#include "netglue.h"
#include "vsnd.h"
#include "../kernel/include/net.h"
#include "../kernel/include/dhcp.h"
#include "../kernel/include/tcp.h"
#include "../kernel/include/random.h"
#include "touch.h"
#include "mobile.h"
#include "mobapps.h"
#include "proc.h"
#include "../kernel/include/string.h"
#include "../kernel/include/heap.h"
#include "../kernel/include/pmm.h"
#include "../kernel/include/initrd.h"
#include "../kernel/include/fonts.h"
#include "../kernel/include/video.h"
#include "../kernel/include/bootsplash.h"

/* Written by boot.S before it left EL2, if it was there */
extern uint32_t boot_el;
/* The kernel's image and .bss, from the linker script - where they are
   now, the code being position-independent */
extern char __kernel_start[], __kernel_end[];
/* How far from where it was linked the kernel was put (boot.S) */
extern int64_t kernel_moved;

/* Where QEMU's virt machine puts the device tree for a kernel that is
   not Linux: the very start of RAM */
#define VIRT_RAM_START 0x40000000UL
/* virt's serial port: written to only when there is no tree to say
   where one is - with nothing more to be learnt, it is the last chance
   of being heard */
#define VIRT_UART 0x09000000UL
/* The most of it that is read: the gap the linker script leaves below
   the kernel. QEMU's tree is a megabyte at most. */
#define FDT_ROOM 0x200000u

/* MIDR_EL1 says who designed the core (bits 31..24) and which core it
   is (15..4). The names are Arm's; a core this list does not know is
   reported by its numbers. */
static const char *core_name(uint64_t midr)
{
    static const struct { uint16_t part; const char *name; } arm[] = {
        {0xD03, "Cortex-A53"}, {0xD04, "Cortex-A35"}, {0xD05, "Cortex-A55"},
        {0xD07, "Cortex-A57"}, {0xD08, "Cortex-A72"}, {0xD09, "Cortex-A73"},
        {0xD0A, "Cortex-A75"}, {0xD0B, "Cortex-A76"}, {0xD0C, "Neoverse N1"},
        {0xD0D, "Cortex-A77"}, {0xD40, "Neoverse V1"}, {0xD41, "Cortex-A78"},
        {0xD44, "Cortex-X1"},  {0xD46, "Cortex-A510"}, {0xD47, "Cortex-A710"},
        {0xD49, "Neoverse N2"},
    };
    if (((midr >> 24) & 0xFF) != 0x41)
        return 0;
    uint16_t part = (midr >> 4) & 0xFFF;
    for (unsigned i = 0; i < sizeof(arm) / sizeof(arm[0]); i++)
        if (arm[i].part == part)
            return arm[i].name;
    return 0;
}

/* Whether the ramdisk /chosen names can be ThreadOS's to read: in RAM
   the kernel maps, ending after it starts, and small enough for the
   initrd's 32-bit sizes. The tree is the bootloader's word, and a wrong
   range would otherwise send the page allocator and the scan below into
   memory that is not there. */
static int ramdisk_sane(const struct fdt_info *fi)
{
    uint64_t lo = fi->initrd_start, hi = fi->initrd_end;
    return hi > lo && hi - lo < 0xFFFFFFFFull &&
           mmu_ram_mapped(fi, lo, hi - lo);
}

/* What the tree says is not the kernel's: the holes between memory
   ranges and the no-map regions are not RAM to it at all, the other
   reserved regions are RAM someone else is using. */
static void hold_back(const struct fdt_info *fi)
{
    uint64_t at = fi->mem_base;
    for (;;) {
        /* the next range up from at; the list is in the tree's order */
        uint64_t next = fi->mem_top;
        int any = 0;
        for (int i = 0; i < fi->mem_n; i++) {
            uint64_t lo = fi->mem_start[i], hi = lo + fi->mem_size[i];
            if (lo <= at && hi > at) {
                at = hi;
                any = 1;
                break;
            }
            if (lo > at && lo < next)
                next = lo;
        }
        if (any)
            continue;
        if (at >= fi->mem_top)
            break;
        pmm_hole(at, next - at);
        at = next;
    }
    for (int i = 0; i < fi->resv_n; i++)
        if (fi->resv_nomap[i])
            pmm_hole(fi->resv_start[i], fi->resv_size[i]);
    for (int i = 0; i < fi->resv_n; i++)
        if (!fi->resv_nomap[i])
            pmm_reserve(fi->resv_start[i], fi->resv_size[i]);
}

/* The ramdisk a bootloader put in RAM and named in /chosen: QEMU's
   -initrd, a phone's boot.img (scripts/mkbootimg.py). It is not always
   ThreadOS's alone. A phone with a version 4 boot image has its
   bootloader put the vendor's ramdisk (from the vendor_boot partition)
   first and the boot image's right after it, byte for byte, and may
   append its boot configuration at the end. So the image is looked for
   by its magic, and the first place it checks out as one (kernel/
   initrd.c reads its whole listing) is taken. It is checked where it
   lies - the MMU is on, so an odd address only costs time - and then,
   if that place is not 8-byte aligned, copied to fresh pages, so that
   no program, font or package inside it is read at an odd address. */
static void take_ramdisk(const struct fdt_info *fi)
{
    const uint8_t *p = (const uint8_t *)(uintptr_t)fi->initrd_start;
    uint32_t len = (uint32_t)(fi->initrd_end - fi->initrd_start);
    for (uint32_t off = 0; off + 8 <= len; off++) {
        if (p[off] != 'T' || p[off + 1] != 'I' || p[off + 2] != 'R' ||
            p[off + 3] != 'D' || initrd_use(p + off, len - off) != 0)
            continue;
        uint32_t size = len - off;
        if ((uintptr_t)(p + off) % 8) {
            uint8_t *copy = (uint8_t *)(uintptr_t)pmm_alloc_contiguous(
                (size + PAGE_SIZE - 1) / PAGE_SIZE);
            if (copy) {
                memcpy(copy, p + off, size);
                initrd_use(copy, size);
            } else {
                printk("initrd: no room to move it to an aligned place; "
                       "read where it is\n");
            }
        }
        printk("initrd: %u files, %u bytes, from the bootloader (at 0x%lx",
               initrd_file_count(), size, fi->initrd_start);
        if (off)
            printk(", %u bytes in", off);
        printk(")\n");
        fonts_init();
        return;
    }
    printk("initrd: the bootloader's ramdisk (%u bytes at 0x%lx) holds "
           "no ThreadOS image\n", len, fi->initrd_start);
}

/* Application packages (.tapp, scripts/mktapp.py): what the PC's loader
   hands over as modules, QEMU hands over as fw_cfg files under
   opt/threados/apps/ (-fw_cfg name=opt/threados/apps/weft,file=...).
   Each is checked and taken as on the PC (kernel/initrd.c) - an image of
   ThreadOS's, a manifest, programs for this processor - and its programs
   run like the initrd's. */
static void load_packages(void)
{
    uint16_t item;
    uint32_t size;
    for (int n = 0; fwcfg_find_nth("opt/threados/apps/", n, &item, &size) == 0;
         n++) {
        void *image = (void *)(uintptr_t)pmm_alloc_contiguous(
            (size + PAGE_SIZE - 1) / PAGE_SIZE);
        if (!image || fwcfg_read(item, image, size) != 0) {
            printk("[ !! ] a package could not be read (%u bytes)\n", size);
            continue;
        }
        int rc = package_use(image, size);
        if (rc < 0) {
            printk("[ !! ] a package passed over: %s\n", package_why(rc));
            continue;
        }
        const struct package *p = package_at(package_count() - 1);
        printk("[ OK ] Package %s %u: %s, %u KiB\n", p->id, p->version,
               p->name, size / 1024);
        mobile_notify(p->name, "Installed and ready to open");
    }
}

/* The value of a "name=value" word of the command line, into out */
static int word_value(const char *line, const char *name, char *out, int max)
{
    size_t n = strlen(name);
    for (const char *p = line; p && *p; ) {
        while (*p == ' ')
            p++;
        const char *start = p;
        while (*p && *p != ' ')
            p++;
        if ((size_t)(p - start) > n && !memcmp(start, name, n)) {
            int k = 0;
            for (const char *c = start + n; c < p && k < max - 1; c++)
                out[k++] = *c;
            out[k] = 0;
            return 1;
        }
    }
    return 0;
}

/* The PC's network stack (kernel/net.c, tcp.c, dhcp.c) on the virtio
   card, if there is one: DHCP asks for an address, and the programs on
   the command line start once it has one - or after a few seconds
   without, as on a machine with no network behind its card. "dns=IP"
   names the name server in place of DHCP's, as the PC's shell command
   'dns' does. */
static void start_network(struct virtio_dev *vdevs, int nv,
                          const char *line)
{
    if (vnet_init(vdevs, nv) < 0)
        return;
    dhcp_start();
    tcp_init();
    for (int i = 0; i < 800 && !net_configured(); i++)
        thread_sleep_ms(10);
    if (net_configured()) {
        uint32_t ip = net_ip();
        char s[48];
        int n = 0;
        const char *head = "Connected, ";
        while (head[n]) {
            s[n] = head[n];
            n++;
        }
        for (int i = 3; i >= 0; i--) {
            uint32_t v = (ip >> (i * 8)) & 0xFF;
            if (v >= 100)
                s[n++] = (char)('0' + v / 100);
            if (v >= 10)
                s[n++] = (char)('0' + v / 10 % 10);
            s[n++] = (char)('0' + v % 10);
            if (i)
                s[n++] = '.';
        }
        s[n] = 0;
        mobile_notify("Network", s);
    }
    char text[20];
    uint32_t ip;
    if (word_value(line, "dns=", text, sizeof(text)) &&
        net_parse_ip(text, &ip)) {
        net_enter();
        net_set_dns(ip);
        net_leave();
        printk("[net] DNS server set by the command line: %s\n", text);
    }
}

/* Every "run=NAME,ARG,ARG" word of the command line: the programs, all
   started before any is waited for - so that they run beside each other
   - and each one's end said with its code */
static void run_programs(const char *line)
{
    int pids[16];
    char names[16][16];
    int n = 0;
    uint32_t free_before = pmm_total_frames() - pmm_used_frames();
    for (const char *p = line; p && *p && n < 16; ) {
        while (*p == ' ')
            p++;
        const char *word = p;
        while (*p && *p != ' ')
            p++;
        if (p - word <= 4 || memcmp(word, "run=", 4))
            continue;
        char args[256];          /* proc_spawn's copy takes as much */
        int k = 0;
        for (const char *c = word + 4; c < p && k < (int)sizeof(args) - 1;
             c++)
            args[k++] = *c == ',' ? ' ' : *c;
        args[k] = 0;
        int m = 0;
        while (args[m] && args[m] != ' ' && m < 15) {
            names[n][m] = args[m];
            m++;
        }
        names[n][m] = 0;
        pids[n] = proc_spawn(names[n], args);
        if (pids[n] < 0)
            printk("[proc] %s could not be started (%d)\n", names[n],
                   pids[n]);
        else
            printk("[proc] %s started, pid %d\n", names[n], pids[n]);
        n++;
    }
    for (int i = 0; i < n; i++)
        if (pids[i] > 0)
            printk("[proc] %s (pid %d) ended with code %d\n", names[i],
                   pids[i], proc_wait(pids[i]));
    /* And what they started and left behind */
    proc_wait_orphans();
    /* Every page a program had - its file, its stack, its heap and its
       tables - is back */
    if (n)
        printk("[proc] pages free: %u before the programs, %u after\n",
               free_before, pmm_total_frames() - pmm_used_frames());
}

/* Whether a word stands on its own in the command line */
static int has_word(const char *line, const char *word)
{
    if (!line)
        return 0;
    size_t n = strlen(word);
    const char *p = line;
    while (*p) {
        while (*p == ' ')
            p++;
        const char *start = p;
        while (*p && *p != ' ')
            p++;
        if ((size_t)(p - start) == n && memcmp(start, word, n) == 0)
            return 1;
    }
    return 0;
}

/* A value is put in x9 - a register the C handler is free to use for
   anything - and must still be there after the breakpoint: only the
   vector's saving and restoring can keep it. */
static void selftest_brk(void)
{
    uint64_t before = 0x0123456789ABCDEFULL, after;
    __asm__ volatile("mov x9, %1\n\t"
                     "brk #0x7a\n\t"
                     "mov %0, x9"
                     : "=r"(after) : "r"(before) : "x9", "memory");
    printk("Back from the breakpoint, x9 %s\n",
           after == before ? "kept" : "LOST");
}

/* What a driver set up at start-up does when its device is slow to
   answer - the sound card's control queue - before there are threads:
   sleep a while, and give the core away. Both must come back, and the
   sleep last about as long as it was asked to. */
static void selftest_sleep(void)
{
    uint64_t start = counter_now();
    thread_yield();
    thread_sleep_ms(20);
    printk("Slept 20 ms before the scheduler: %lu ms by the counter\n",
           (counter_now() - start) * 1000 / timer_freq());
}

/* Address 0x10 is in the flash on virt: readable with the MMU off,
   a translation fault with it on - unless the tables are wrong */
static void selftest_abort(void)
{
    volatile uint32_t *p = (volatile uint32_t *)0x10;
    uint32_t v = *p;
    printk("Read address 0x10 without a fault (0x%x)\n", v);
}

/* A number at p, hexadecimal after "0x" and decimal otherwise; *end
   is left after it */
static uint64_t number_at(const char *p, const char **end)
{
    uint64_t v = 0;
    int hex = p[0] == '0' && p[1] == 'x';
    for (p += hex ? 2 : 0;; p++) {
        int d = *p >= '0' && *p <= '9'           ? *p - '0'
              : hex && *p >= 'a' && *p <= 'f' ? *p - 'a' + 10 : -1;
        if (d < 0)
            break;
        v = v * (hex ? 16 : 10) + (uint64_t)d;
    }
    if (end)
        *end = p;
    return v;
}

/* The hexadecimal number a word "key0x..." gives, or 0 */
static uint64_t word_hex(const char *line, const char *key)
{
    char v[24];
    if (!word_value(line, key, v, sizeof(v)) || v[0] != '0' || v[1] != 'x')
        return 0;
    return number_at(v, 0);
}

/* fb=0xADDRESS,WIDTHxHEIGHT: a screen the bootloader left lit that its
   device tree does not name - as a phone's does not: its bootloader
   draws its logo and the kernel is expected to bring its own display
   driver. a8r8g8b8, four bytes a pixel and no gap between rows, is what
   Qualcomm's bootloaders leave. */
static void fb_from_args(struct fdt_info *fi)
{
    char v[48];
    const char *p = v;
    if (!word_value(fi->bootargs, "fb=", v, sizeof(v)) || v[0] != '0' ||
        v[1] != 'x')
        return;
    uint64_t at = number_at(p, &p);
    if (*p++ != ',')
        return;
    uint64_t w = number_at(p, &p);
    if (*p++ != 'x')
        return;
    uint64_t h = number_at(p, &p);
    if (*p || !at || !w || !h || w > 16384 || h > 16384)
        return;
    fi->fb_base = at;
    fi->fb_w = (uint32_t)w;
    fi->fb_h = (uint32_t)h;
    fi->fb_stride = (uint32_t)w * 4;
    fi->fb_size = (uint64_t)fi->fb_stride * h;
    fi->fb_format = FB_XRGB8888;
}

/* Whether [a, a+n) and [b, b+m) share a byte */
static int overlap(uint64_t a, uint64_t n, uint64_t b, uint64_t m)
{
    return n && m && a < b + m && b < a + n;
}

/* The first core's timer, started and timed: a hundred ticks by the
   counter. Not by waiting for interrupts alone - were the tree's
   number for the timer not the one it raises, none would come to wake
   the core, and a phone would sit on its first screen saying nothing.
   So the first tick has three seconds; without it, the kernel says
   what the timer did and which of the core's own interrupts are
   pending, which is the number the tree should have given. */
static int first_ticks(void)
{
    uint64_t start = counter_now(), wait = 3 * timer_freq();
    timer_start(HZ);
    irq_enable();
    while (timer_ticks() == 0 && counter_now() - start < wait)
        __asm__ volatile("yield");
    if (timer_ticks() == 0) {
        int fired = (read_sysreg(cntv_ctl_el0) >> 2) & 1;
        uint32_t pending = gic_private_pending();
        timer_stop();
        printk("Timer: no interrupt %u in %lu ms; the timer %s; pending "
               "at the interrupt controller:", timer_irq(),
               (counter_now() - start) * 1000 / timer_freq(),
               fired ? "fired" : "did not fire");
        int any = 0;
        for (unsigned id = 16; id < 32; id++)
            if (pending >> id & 1) {
                printk(" %u", id);
                any = 1;
            }
        printk(any ? "\n" : " none\n");
        return 0;
    }
    while (timer_ticks() < HZ)
        __asm__ volatile("wfi");
    uint64_t ms = (counter_now() - start) * 1000 / timer_freq();
    printk("Timer: %u ticks took %lu ms by the counter\n", HZ, ms);
    return 1;
}

/* peek=0x...: one read of that address, once the tables are the
   kernel's. A test points it at what a device tree keeps from the
   kernel - a no-map region, the hole between two memory ranges - where
   the read has to end in a translation fault; mapped, it would just
   read back whatever is there. */
static void selftest_peek(uint64_t a)
{
    printk("Reading 0x%lx\n", a);
    uint64_t v = *(volatile uint64_t *)(uintptr_t)a;
    printk("Read 0x%lx without a fault (0x%lx)\n", a, v);
}

/* A 'ret' written into the last page of RAM, made visible to the
   instruction side, and called: outside the kernel's gigabyte RAM may
   not be run (mmu.c), so this has to end in an instruction abort. With
   one gigabyte there is no RAM outside the kernel's to try. */
static void selftest_xn(uint64_t ram_top)
{
    uint64_t last = ram_top - 4096;
    if (last / (1UL << 30) == (uint64_t)(uintptr_t)selftest_xn / (1UL << 30)) {
        printk("No RAM outside the kernel's gigabyte to try running\n");
        return;
    }
    volatile uint32_t *code = (volatile uint32_t *)(uintptr_t)last;
    code[0] = 0xd65f03c0;                /* ret */
    __asm__ volatile("dc cvau, %0\n dsb ish\n ic ivau, %0\n dsb ish\n isb"
                     : : "r"(last) : "memory");
    printk("Running a data page at 0x%lx\n", last);
    ((void (*)(void))(uintptr_t)last)();
    printk("Ran code from a data page - nothing stopped it\n");
}

/* Blocks of many sizes, each filled with its own byte and read back
   whole before any is freed: two blocks handed out over each other
   would overwrite one another's byte. Ten rounds, freed in a different
   order from the one they were taken in, and at the end the heap must
   be exactly as full as it was. */
static void heap_selftest(void)
{
    enum { N = 200, ROUNDS = 10 };
    static uint8_t *blocks[N];
    static uint32_t sizes[N];
    uint32_t before = heap_used_bytes();
    unsigned bad = 0, missing = 0;

    for (unsigned round = 0; round < ROUNDS; round++) {
        for (unsigned i = 0; i < N; i++) {
            sizes[i] = 1 + (i * 37 + round * 101) % 2000;
            blocks[i] = kmalloc(sizes[i]);
            if (!blocks[i]) {
                missing++;
                continue;
            }
            memset(blocks[i], (int)(i ^ round), sizes[i]);
        }
        for (unsigned i = 0; i < N; i++)
            for (uint32_t k = 0; blocks[i] && k < sizes[i]; k++)
                if (blocks[i][k] != (uint8_t)(i ^ round)) {
                    bad++;
                    break;
                }
        for (unsigned i = 1; i < N; i += 2)
            kfree(blocks[i]);
        for (unsigned i = 0; i < N; i += 2)
            kfree(blocks[i]);
    }
    printk("Heap: %u allocations, %u refused, %u overlapping, %u bytes "
           "still in use after freeing them all\n", N * ROUNDS, missing,
           bad, heap_used_bytes() - before);
    /* Sizes the arithmetic could wrap on - near the top of size_t,
       rounding up to 8 makes 0 - and one just past the whole heap:
       none of them can be had (kernel/heap.c) */
    unsigned given = 0;
    if (kmalloc((size_t)-3))
        given++;
    if (kmalloc((size_t)-64))
        given++;
    if (kmalloc((size_t)heap_total_bytes() + 1))
        given++;
    printk("Heap: impossible sizes given %u times of 3\n", given);
}

/* Threads that never give the processor up of their own accord: only
   the timer can take it from them. Each counts as fast as it can; how
   far each got is its share of the time. One more of them than there
   are cores, so that one always waits and the timer has to hand every
   core round: with as many as cores nobody waits, each keeps the core
   it started on, and its count says only how much of the host QEMU's
   thread for that core got. Each counter has a cache line of its own,
   or the first one's writes win the line more often than the rest. */
#define SPINNERS_MAX (MAX_CORES + 1)
static volatile uint64_t spins[SPINNERS_MAX][8] __attribute__((aligned(64)));
static volatile int stop;

static void spinner(void *arg)
{
    unsigned i = (unsigned)(uintptr_t)arg;
    while (!stop)
        spins[i][0]++;
}

static unsigned bits(uint32_t m)
{
    unsigned n = 0;
    for (; m; m &= m - 1)
        n++;
    return n;
}

static void threads_selftest(void)
{
    uint32_t heap_before = heap_used_bytes();
    unsigned n = (unsigned)smp_online() + 1;
    if (n > SPINNERS_MAX)
        n = SPINNERS_MAX;
    struct thread *t[SPINNERS_MAX];
    uint32_t where[SPINNERS_MAX];
    for (unsigned i = 0; i < n; i++)
        t[i] = thread_create("spinner", spinner, (void *)(uintptr_t)i);
    printk("Threads: %u that never yield, preempted %d times a second\n",
           n, HZ);

    uint64_t start = counter_now();
    thread_sleep_ms(500);
    uint64_t slept = (counter_now() - start) * 1000 / timer_freq();
    printk("Threads: main slept 500 ms and woke after %lu ms by the "
           "counter\n", slept);

    /* Where each ran while all of them wanted a core, before the stop
       lets them go wherever on the way out */
    for (unsigned i = 0; i < n; i++)
        where[i] = t[i]->cores;
    stop = 1;
    uint32_t cores = 0;
    uint64_t total = 0;
    for (unsigned i = 0; i < n; i++) {
        cores |= t[i]->cores;
        thread_join(t[i]);
        total += spins[i][0];
    }
    printk("Threads: shares");
    for (unsigned i = 0; i < n; i++)
        printk(" %lu%%", total ? spins[i][0] * 100 / total : 0);
    printk("\n");
    printk("Threads: cores each ran on:");
    for (unsigned i = 0; i < n; i++)
        printk(" %u", bits(where[i]));
    printk("\n");
    printk("Threads ran on cores:");
    for (unsigned c = 0; c < MAX_CORES; c++)
        if (cores & (1u << c))
            printk(" %u", c);
    printk("\n");
    printk("Threads: all %u joined, %u bytes of the heap not given back\n",
           n, heap_used_bytes() - heap_before);
}

void kmain(uint64_t x0)
{
    /* First of all, so that whatever goes wrong next is said in words */
    exceptions_init();

    printk("\nThreadOS on ARM64\n");
    printk("Entered at EL%u, running at EL%u\n", boot_el,
           (uint32_t)(read_sysreg(CurrentEL) >> 2) & 3);

    uint64_t midr = read_sysreg(midr_el1);
    const char *name = core_name(midr);
    if (name)
        printk("CPU: Arm %s (MIDR %x)\n", name, (uint32_t)midr);
    else
        printk("CPU: implementer %x, part %x (MIDR %x)\n",
               (uint32_t)(midr >> 24) & 0xFF, (uint32_t)(midr >> 4) & 0xFFF,
               (uint32_t)midr);

    /* Where the kernel runs: where QEMU loads the ELF file, or where a
       bootloader put the Image - anywhere, boot.S having moved what
       has to move */
    uint64_t at = (uint64_t)(uintptr_t)__kernel_start;
    printk("Kernel: at 0x%lx, linked at 0x%lx\n", at,
           at - (uint64_t)kernel_moved);

    /* x0 first: a bootloader that starts Linux - a phone's, or QEMU's
       given the Image - puts the tree's address there, and on a phone
       the start of QEMU's RAM may be no memory at all, an abort with
       nothing on the screen yet to say so. QEMU starting an ELF file
       leaves x0 at 0 and the tree at the start of RAM. */
    const void *dtb = 0;
    const char *where = "";
    if (x0 && (x0 & 7) == 0 && fdt_valid((const void *)x0)) {
        dtb = (const void *)x0;
        where = "x0";
    } else if (!x0 && fdt_valid((const void *)VIRT_RAM_START)) {
        dtb = (const void *)VIRT_RAM_START;
        where = "the start of RAM";
    }
    if (!dtb) {
        uart_attach(VIRT_UART);
        printk("No device tree - nothing more can be known about this "
               "machine.\n");
        arm64_halt();
    }
    printk("Device tree: %u bytes at 0x%lx (found at %s)\n",
           fdt_size(dtb), (uint64_t)(uintptr_t)dtb, where);

    static struct fdt_info fi;
    if (fdt_scan(dtb, FDT_ROOM, &fi) < 0) {
        uart_attach(VIRT_UART);
        printk("The device tree does not add up - stopping here.\n");
        arm64_halt();
    }
    /* A serial port only where the tree says there is one - and in the
       first gigabyte, which mmu.c maps as devices */
    if (fi.uart && fi.uart < (1UL << 30))
        uart_attach(fi.uart);
    if (fi.mem_n > 1)
        printk("Memory: %lu MiB at 0x%lx, in %d ranges up to 0x%lx\n",
               fi.mem_total >> 20, fi.mem_base, fi.mem_n, fi.mem_top);
    else
        printk("Memory: %lu MiB at 0x%lx\n", fi.mem_total >> 20, fi.mem_base);
    if (fi.resv_n) {
        uint64_t kept = 0, nomap = 0;
        for (int i = 0; i < fi.resv_n; i++) {
            kept += fi.resv_size[i];
            if (fi.resv_nomap[i])
                nomap += fi.resv_size[i];
        }
        printk("Reserved: %d regions, %lu KiB, %lu KiB of it not mapped\n",
               fi.resv_n, kept >> 10, nomap >> 10);
    }
    printk("Cores: %d\n", fi.cpus);
    if (fi.bootargs && fi.bootargs[0])
        printk("Command line: %s\n", fi.bootargs);

    /* A region the tree keeps that this kernel did not keep could be
       handed out as free pages while the firmware is using it */
    if (fi.resv_lost) {
        printk("Reserved: %d more regions than this kernel can keep - "
               "stopping here.\n", fi.resv_lost);
        arm64_halt();
    }
    uint64_t kernel_end = (uint64_t)(uintptr_t)__kernel_end;

    /* The screen the bootloader left lit, if any: the tree's, or the
       command line's. Its memory is the display's, not the kernel's: a
       no-map region, so that mmu_build leaves it out and the page
       allocator never hands it out, and then mapped not cached. Not
       over the kernel, its tree or its ramdisk, which have to stay
       mapped as they are. */
    if (!fi.fb_format)
        fb_from_args(&fi);
    int fbscreen = 0;
    if (fi.fb_format) {
        const char *why = 0;
        if (overlap(fi.fb_base, fi.fb_size, at, kernel_end - at) ||
            overlap(fi.fb_base, fi.fb_size, (uint64_t)(uintptr_t)dtb,
                    fdt_size(dtb)) ||
            overlap(fi.fb_base, fi.fb_size, fi.initrd_start,
                    fi.initrd_end - fi.initrd_start))
            why = "it lies over the kernel, its tree or its ramdisk";
        else if (fi.resv_n == FDT_MAX_RESERVED)
            why = "no room left to keep it back";
        if (why) {
            printk("Console: the screen at 0x%lx is not used - %s\n",
                   fi.fb_base, why);
        } else {
            fi.resv_start[fi.resv_n] = fi.fb_base;
            fi.resv_size[fi.resv_n] = fi.fb_size;
            fi.resv_nomap[fi.resv_n] = 1;
            fi.resv_n++;
            fbscreen = 1;
        }
    }
    if (!mmu_ram_mapped(&fi, at, kernel_end - at) ||
        !mmu_ram_mapped(&fi, (uint64_t)(uintptr_t)dtb, fdt_size(dtb))) {
        printk("The kernel or its device tree lies outside the RAM the tree "
               "lets it map - stopping here.\n");
        arm64_halt();
    }
    int built = mmu_build(&fi);
    if (built < 0) {
        printk("Memory this kernel cannot map yet (%s) - stopping here.\n",
               built == -2 ? "too many holes in it" : "not where it maps RAM");
        arm64_halt();
    }
    if (fbscreen && mmu_map_nc(fi.fb_base, fi.fb_size) < 0) {
        printk("Console: the screen at 0x%lx cannot be mapped\n", fi.fb_base);
        fbscreen = 0;
    }
    mmu_forget(at, (uint64_t)(uintptr_t)__kernel_end);
    mmu_switch_on();
    uart_lock_output();
    if (fbscreen && fbcon_init(fi.fb_base, fi.fb_w, fi.fb_h, fi.fb_stride,
                             fi.fb_format) == 0) {
        console_attach(fbcon_putc);
        printk("Console: on the bootloader's screen, %ux%u %s at 0x%lx, "
               "%u x %u characters\n", fi.fb_w, fi.fb_h, fbcon_format(),
               fi.fb_base, fbcon_cols(), fbcon_rows());
    }
    uint64_t sctlr = read_sysreg(sctlr_el1);
    printk("MMU on: RAM cached, devices not, address 0 unmapped "
           "(SCTLR M%u C%u I%u)\n", (uint32_t)(sctlr & 1),
           (uint32_t)(sctlr >> 2) & 1, (uint32_t)(sctlr >> 12) & 1);

    /* Taken: the kernel, wherever it was put, the tree, wherever that
       is - kmain reads it to the end (bootargs) - the ramdisk, which
       must outlive heap_init's first pages, and what the tree reserves.
       Not the memory below the kernel: a bootloader that put the Image
       high leaves nothing there the kernel needs. */
    pmm_init_range(fi.mem_base, fi.mem_top - fi.mem_base, fi.mem_base);
    hold_back(&fi);
    pmm_reserve(at, kernel_end - at);
    pmm_reserve((uint64_t)(uintptr_t)dtb, fdt_size(dtb));
    int ramdisk = fi.initrd_start || fi.initrd_end;
    if (ramdisk && !ramdisk_sane(&fi)) {
        printk("initrd: /chosen names 0x%lx-0x%lx, which is not in RAM; "
               "passed over\n", fi.initrd_start, fi.initrd_end);
        ramdisk = 0;
    }
    if (ramdisk)
        pmm_reserve(fi.initrd_start, fi.initrd_end - fi.initrd_start);
    printk("Pages: %u free of %u, %u under the device tree and the "
           "kernel%s%s\n", pmm_total_frames() - pmm_used_frames(),
           pmm_total_frames(), pmm_used_frames(),
           ramdisk ? " and the ramdisk" : "",
           fi.resv_n ? " and the reserved regions" : "");
    heap_init();
    printk("Heap: %u KiB\n", heap_total_bytes() / 1024);
    heap_selftest();
    if (ramdisk)
        take_ramdisk(&fi);

    /* --- a phone's devices, where the machine has them ------------- */
    static struct mobile_info mi;
    static struct virtio_dev vdevs[FDT_MAX_VIRTIO];
    int screen = 0;
    if (fwcfg_init(fi.fwcfg) == 0) {
        /* The screen first, so that the loading screen - the PC's own,
           kernel/bootsplash.c - is up for the rest of the start */
        /* panel=720x1600: a phone's own panel (the Moto G34's), where
           the tests' phone is 720x1280 */
        int pw = 720, ph = 1280;
        char v[16];
        if (word_value(fi.bootargs, "panel=", v, sizeof(v))) {
            int a = 0, b = 0, i = 0;
            while (v[i] >= '0' && v[i] <= '9')
                a = a * 10 + (v[i++] - '0');
            if (v[i] == 'x')
                for (i++; v[i] >= '0' && v[i] <= '9'; i++)
                    b = b * 10 + (v[i] - '0');
            if (a >= 320 && a <= 4096 && b >= 320 && b <= 4096) {
                pw = a;
                ph = b;
            }
        }
        /* A tablet starts on its side, a phone upright: one whose
           shorter side is 600 logical pixels or more at the phone's
           200% is a tablet (Android's line between the two) */
        int shorter = pw < ph ? pw : ph;
        if ((shorter / 2 >= 600) != (pw > ph)) {
            int t = pw;
            pw = ph;
            ph = t;
        }
        int r = video_ramfb_init(pw, ph, 32);
        if (r == 0) {
            screen = 1;
            printk("Screen: ramfb, %dx%d, two pixels to one\n", pw, ph);
            boot_splash_start(1);
        } else if (r != -1) {
            printk("Screen: ramfb would not start (%d)\n", r);
        }
        uint16_t item;
        uint32_t size;
        if (!initrd_image(0) &&
            fwcfg_find("opt/threados/initrd", &item, &size) == 0) {
            void *image = (void *)(uintptr_t)pmm_alloc_contiguous(
                (size + PAGE_SIZE - 1) / PAGE_SIZE);
            if (image && fwcfg_read(item, image, size) == 0 &&
                initrd_use(image, size) == 0) {
                printk("initrd: %u files, %u bytes, through fw_cfg\n",
                       initrd_file_count(), size);
                fonts_init();
            } else {
                printk("initrd: fw_cfg has one, but it could not be "
                       "read or is not an initrd\n");
            }
        }
        load_packages();
        boot_splash_update(25, "Loading system files");
    }
    if (fi.rtc) {
        rtc_init(fi.rtc);
        struct rtc_time t;
        rtc_split(rtc_seconds(), &t);
        printk("Clock: %u-%u-%u %u:%u:%u UTC\n", (uint32_t)t.year,
               (uint32_t)t.month, (uint32_t)t.day, (uint32_t)t.hour,
               (uint32_t)t.min, (uint32_t)t.sec);
    }
    int nv = virtio_probe(fi.virtio_base, fi.virtio_irq, fi.virtio_n, vdevs,
                          FDT_MAX_VIRTIO);
    /* The PC's pool of random numbers, and the entropy device's bytes in
       it when the machine has one */
    random_init();
    vrng_init(vdevs, nv);
    vsnd_init(vdevs, nv);
    if (screen && touch_init(vdevs, nv, video_w(), video_h()) == 0)
        mi.touch = touch_name();
    static char cpu_text[32];
    if (name) {
        char *p = cpu_text;
        const char *a = "Arm ";
        while (*a)
            *p++ = *a++;
        for (const char *n = name; *n && p < cpu_text + sizeof(cpu_text) - 1;)
            *p++ = *n++;
        *p = 0;
    }
    mi.cpu = name ? cpu_text : "an ARM64 core";
    mi.cores = fi.cpus;
    {
        /* scale=150 or 175: the phone's display size from the start */
        char v[8];
        if (word_value(fi.bootargs, "scale=", v, sizeof(v))) {
            int n = 0;
            for (int i = 0; v[i] >= '0' && v[i] <= '9'; i++)
                n = n * 10 + (v[i] - '0');
            mi.scale = n;
        }
    }
    /* lang=pl: the language Settings start with, as a phone set up in
       Poland would */
    if (has_word(fi.bootargs, "lang=pl"))
        mob_prefs.language = 1;
    /* theme=glass, matte or solid: the panels' look Settings start with */
    if (has_word(fi.bootargs, "theme=glass"))
        mob_prefs.theme = MOB_THEME_GLASS;
    else if (has_word(fi.bootargs, "theme=solid"))
        mob_prefs.theme = MOB_THEME_SOLID;
    mi.mem_mib = (uint32_t)(fi.mem_total >> 20);
    mi.screen_w = video_pw();
    mi.screen_h = video_ph();

    if (has_word(fi.bootargs, "selftest=brk"))
        selftest_brk();
    if (has_word(fi.bootargs, "selftest=abort"))
        selftest_abort();
    if (has_word(fi.bootargs, "selftest=xn"))
        selftest_xn(fi.mem_top);
    uint64_t peek = word_hex(fi.bootargs, "peek=");
    if (peek)
        selftest_peek(peek & ~7UL);
    if (has_word(fi.bootargs, "selftest=sleep"))
        selftest_sleep();

    sched_init();
    int gic = gic_init(fi.gic_version, fi.gic_dist, fi.gic_cpu);
    int ticking = 0;
    if (gic < 0) {
        if (gic == -2)
            printk("Interrupt controller: GICv3 at 0x%lx, but no "
                   "redistributor at 0x%lx is this core's - so no "
                   "timer.\n", fi.gic_dist, fi.gic_cpu);
        else
            printk("No interrupt controller this kernel knows - so no "
                   "timer.\n");
    } else {
        if (fi.gic_version == 3)
            printk("Interrupt controller: GICv3, distributor 0x%lx, "
                   "redistributors 0x%lx\n", fi.gic_dist, fi.gic_cpu);
        else
            printk("Interrupt controller: GICv2, distributor 0x%lx, "
                   "CPU interface 0x%lx\n", fi.gic_dist, fi.gic_cpu);
        timer_use_irq(fi.vtimer);
        printk("Timer: a %lu Hz counter, %u ticks a second, interrupt %u%s\n",
               timer_freq(), HZ, timer_irq(),
               fi.vtimer ? "" : " (the tree names no timer)");
        ticking = first_ticks();
    }
    if (!ticking) {
        printk("No timer, so no threads and no other cores.\n");
    } else {
        if (has_word(fi.bootargs, "selftest=spi"))
            gic_selftest_spi();
        boot_splash_update(50, "Waking the cores");

        smp_start(&fi);
        boot_splash_update(70, "Checking the threads");
        threads_selftest();
        start_network(vdevs, nv, fi.bootargs);
        /* The phone before the programs: a program's window needs a
           screen to go to */
        boot_splash_update(96, "Starting the phone");
        if (screen && mobile_init(&mi) == 0)
            thread_create("mobile", mobile_main, 0);
        run_programs(fi.bootargs);
    }

    printk("The ARM64 kernel is ready.\n");
    for (;;)
        __asm__ volatile("wfi");          /* the timer keeps ticking */
}
