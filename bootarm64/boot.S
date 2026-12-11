/* ThreadOS on ARM64 - the first instructions
 *
 * Two loaders start this code. QEMU's virt machine loads the ELF file
 * where it was linked and jumps to _start; a phone's bootloader (and
 * QEMU, given threados-arm64.img) takes the same bytes as a Linux
 * Image - the header below says how big it is and that it may go at
 * any 2 MiB boundary - puts it where it likes and jumps to its first
 * word with the device tree's address in x0. Either way the MMU is
 * off and only one core runs. What there is to do before C can run
 * is short, but each step has a reason:
 *
 *   1. one core only. With -smp the others are normally held off by
 *      the firmware's PSCI until somebody asks for them, but nothing
 *      promises that on other boards, and two cores sharing one stack
 *      is a crash nobody can read. So all but core 0 wait.
 *   2. the kernel where it is. It is linked at 0x40200000 as a
 *      position-independent executable: code reaches everything
 *      relative to itself, and the addresses kept in data (tables of
 *      functions, of strings) are listed in .rela.dyn. Moved by any
 *      amount, those are moved by the same - before C reads one.
 *   3. down to EL1. The kernel runs where an operating system runs. A
 *      machine with virtualization on starts us one level higher, in
 *      the hypervisor's EL2, and that level has to be left on purpose:
 *      say that EL1 is 64-bit, let it read the timer, and return into
 *      it with eret as if from an exception.
 *   4. a stack, and a zeroed .bss - C assumes both.
 *
 * x0 may hold the address of the device tree, the board's description
 * of itself. It is kept for kmain, which also looks at the start of
 * RAM, where QEMU puts the tree for a kernel that is not Linux.
 */

/* From EL2, if that is where this core is, down to EL1; from EL1,
   nothing. Every core goes through it, the first and the ones PSCI
   starts later. Uses x1 only. */
.macro to_el1
    mrs     x1, CurrentEL
    lsr     x1, x1, #2
    cmp     x1, #2
    b.ne    9f
    mov     x1, #(1 << 31)              /* HCR_EL2.RW: EL1 runs AArch64 */
    msr     hcr_el2, x1
    mov     x1, #3                      /* EL1 may read the counter and timer */
    msr     cnthctl_el2, x1
    msr     cntvoff_el2, xzr
    /* With a GICv3 (ID_AA64PFR0_EL1.GIC), EL1 may use its CPU interface
       as system registers only if EL2 says so: ICC_SRE_EL2's SRE and
       Enable. Without them EL1's first ICC_ access traps to here.
       QEMU's GICv3 allows it whatever this says, so only a real board
       can show it missing. */
    mrs     x1, id_aa64pfr0_el1
    ubfx    x1, x1, #24, #4
    cbz     x1, 8f
    mrs     x1, S3_4_C12_C9_5           /* ICC_SRE_EL2 */
    orr     x1, x1, #1                  /* SRE */
    orr     x1, x1, #8                  /* Enable */
    msr     S3_4_C12_C9_5, x1
    isb
8:
    ldr     x1, =0x30D00800             /* SCTLR_EL1: the RES1 bits, MMU off */
    msr     sctlr_el1, x1
    mov     x1, #0x3C5                  /* EL1h, every exception masked */
    msr     spsr_el2, x1
    adr     x1, 9f
    msr     elr_el2, x1
    eret
9:
.endm

.section .text.boot, "ax"
.global _start
/* The arm64 Image header (Linux's Documentation/arch/arm64/booting.rst):
   what a bootloader reads before it jumps to the first word */
_start:
    b       start                       /* code0: past the header */
    nop                                 /* code1 */
    .quad   0                           /* text_offset: at the boundary */
    .quad   __image_size                /* image_size: with .bss */
    .quad   0xA                         /* flags: little-endian, 4 KiB
                                           pages, anywhere in RAM */
    .quad   0, 0, 0
    .ascii  "ARM\x64"                   /* magic */
    .word   0                           /* no PE header: not an EFI app */

start:
    mrs     x1, mpidr_el1
    and     x1, x1, #0xFF               /* Aff0: the core within its cluster */
    cbz     x1, 1f
0:  wfe                                 /* not core 0: wait for good */
    b       0b

1:  mov     x19, x0                     /* the device tree, perhaps */

    /* Where the kernel is against where it was linked: every
       R_AARCH64_RELATIVE entry says "this doubleword holds this address
       of the image", both as linked; each is written again, moved. The
       linker makes no other kind for a static position-independent
       executable. Written with the MMU off, straight to memory: kmain
       has the caches forget the image before it turns them on. */
    adrp    x2, _start
    add     x2, x2, :lo12:_start
    movz    x3, #:abs_g1:__kernel_link
    movk    x3, #:abs_g0_nc:__kernel_link
    sub     x2, x2, x3                  /* how far it moved */
    adrp    x4, __rela_start
    add     x4, x4, :lo12:__rela_start
    adrp    x5, __rela_end
    add     x5, x5, :lo12:__rela_end
2:  cmp     x4, x5
    b.hs    3f
    ldp     x6, x7, [x4], #16           /* r_offset, r_info */
    ldr     x8, [x4], #8                /* r_addend */
    cmp     w7, #1027                   /* R_AARCH64_RELATIVE */
    b.ne    2b
    add     x8, x8, x2
    str     x8, [x6, x2]
    b       2b
3:  adrp    x3, kernel_moved
    str     x2, [x3, :lo12:kernel_moved]    /* for kmain to say */

    mrs     x1, CurrentEL
    lsr     x1, x1, #2
    adrp    x2, boot_el
    str     w1, [x2, :lo12:boot_el]
    to_el1

    adrp    x1, stack_top
    add     x1, x1, :lo12:stack_top
    mov     sp, x1
    /* The FP/SIMD registers trap until allowed. The kernel is built
       not to use them, but a trap here would be silent and fatal. */
    mov     x1, #(3 << 20)
    msr     cpacr_el1, x1
    isb

    adrp    x1, __bss_start
    add     x1, x1, :lo12:__bss_start
    adrp    x2, __bss_end
    add     x2, x2, :lo12:__bss_end
4:  cmp     x1, x2
    b.hs    5f
    str     xzr, [x1], #8
    b       4b

5:  mov     x0, x19
    bl      kmain
6:  wfi
    b       6b

/* Where PSCI starts every further core, MMU off, with its index in x0.
   Its stack was put in secondary_stacks[index] by the first core. */
.global secondary_entry
secondary_entry:
    mov     x19, x0
    to_el1
    adrp    x1, secondary_stacks
    add     x1, x1, :lo12:secondary_stacks
    ldr     x2, [x1, x19, lsl #3]
    mov     sp, x2
    mov     x1, #(3 << 20)              /* FP/SIMD not trapped, as on core 0 */
    msr     cpacr_el1, x1
    isb
    mov     x0, x19
    bl      secondary_main
6:  wfi
    b       6b

/* Where we were started, and how far from where the kernel was linked
   it was put. In .data, not .bss: they are written before the .bss is
   cleared. */
.section .data
.global boot_el
.align 2
boot_el:
    .word 0
.global kernel_moved
.align 3
kernel_moved:
    .quad 0

.section .bss
.align 4
stack_bottom:
    .space 16384
stack_top:
