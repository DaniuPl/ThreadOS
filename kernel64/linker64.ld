/* The linker script for the kernel: the image at 1 MiB, the Multiboot 2
   header at the start. GRUB loads the ELF64 image and leaves us in
   protected mode - long mode we enter ourselves (boot64/boot64.S). */

ENTRY(_start)

SECTIONS
{
    . = 1M;

    _kernel_start = .;

    .multiboot : ALIGN(8)
    {
        KEEP(*(.multiboot))
    }

    /* The .text.* pieces are the compilers': GCC's for code it thinks
       cold, rustc's for every function. So are .data.* and .bss.*,
       which must be named here - left to the linker they would land
       past _kernel_end, in memory the kernel hands out. */
    .text : ALIGN(4K) { *(.text .text.*) }
    /* Code ends where the constants start: what a stack word must lie
       below to be a return address (task64.c, a start that stands
       still) */
    .rodata : ALIGN(4K) { _text_end = .; *(.rodata*) }
    .data : ALIGN(4K) { *(.data .data.* .got .got.*) }
    .bss : ALIGN(4K)
    {
        *(COMMON)
        *(.bss .bss.*)
    }

    _kernel_end = .;

    /DISCARD/ : { *(.note*) *(.comment) *(.eh_frame*) }
}
