/* ThreadOS programs that throw C++ exceptions: given before the
 * machine's own script (libc/libc64.ld, libc/libcarm64.ld), which it
 * adds to.
 *
 * Those scripts drop the unwinding tables - nothing in a program built
 * without exceptions reads them, and they would only fill memory. A
 * thrown exception is carried up the stack by GCC's unwinder
 * (libgcc_eh), which finds each frame's instructions in .eh_frame
 * through the sorted index the linker writes into .eh_frame_hdr
 * (--eh-frame-hdr), and each function's handlers in .gcc_except_table.
 * They go after the read-only data, with which they are mapped; the
 * symbols at the end are what libc/overlay/src/ldso/dl_find_object.c
 * answers the unwinder with. --gc-sections, with which C++ programs are
 * linked, would keep no .eh_frame - nothing refers to it - without
 * KEEP.
 */

SECTIONS
{
    .gcc_except_table : { *(.gcc_except_table .gcc_except_table.*) }
    .eh_frame_hdr : { *(.eh_frame_hdr) }
    .eh_frame : { KEEP(*(.eh_frame)) }
}
INSERT AFTER .rodata;

HIDDEN(__tos_eh_frame_hdr     = ADDR(.eh_frame_hdr));
HIDDEN(__tos_eh_frame_hdr_end = ADDR(.eh_frame_hdr) + SIZEOF(.eh_frame_hdr));
