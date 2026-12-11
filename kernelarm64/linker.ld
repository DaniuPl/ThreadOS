/* The ARM64 kernel's layout.
 *
 * Linked for QEMU's virt machine: RAM starts at 0x40000000, and for a
 * kernel that is not Linux QEMU puts the device tree right there, at the
 * very start. The kernel goes two megabytes higher so the two never
 * overlap - the tree QEMU makes is a megabyte at most.
 *
 * It is a position-independent executable all the same: a phone's
 * bootloader puts the Image wherever it has room, and boot.S moves the
 * addresses .rela.dyn lists by however far that is from here. The
 * table is part of the Image, before the .bss; so is everything the
 * linker makes for a PIE (.dynamic, .dynsym, ...), which nothing reads.
 */

ENTRY(_start)

__kernel_link = 0x40200000;

SECTIONS
{
    . = __kernel_link;
    __kernel_start = .;

    .text : {
        *(.text.boot)
        *(.text .text.*)
    }
    .rodata : ALIGN(8) {
        *(.rodata .rodata.*)
    }
    .data : ALIGN(8) {
        *(.data .data.*)
    }
    .got : ALIGN(8) {
        *(.got .got.plt)
    }
    .rela.dyn : ALIGN(8) {
        __rela_start = .;
        *(.rela.dyn .rela.*)
        __rela_end = .;
    }
    .dynsym : { *(.dynsym) }
    .dynstr : { *(.dynstr) }
    .hash : { *(.hash) }
    .gnu.hash : { *(.gnu.hash) }
    .dynamic : ALIGN(8) { *(.dynamic) }
    .bss : ALIGN(16) {
        __bss_start = .;
        *(.bss .bss.*)
        *(COMMON)
        . = ALIGN(8);
        __bss_end = .;
    }
    __kernel_end = .;
    __image_size = ABSOLUTE(__kernel_end - __kernel_start);

    /DISCARD/ : {
        *(.comment)
        *(.note .note.*)
        *(.interp)
    }
}
