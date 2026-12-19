#define _GNU_SOURCE
#include <stddef.h>
#include <stdint.h>

/* ThreadOS: glibc's _dl_find_object, for a static program.

   GCC's unwinder (libgcc_eh's unwind-dw2-fde-dip.c, built for glibc
   2.35 or later) asks it, for the address of a frame's code, where the
   table of the unwinding instructions for that code is: the program's
   .eh_frame_hdr, made by linking with --eh-frame-hdr. That is how a
   C++ exception finds its way to a handler, frame by frame. glibc's
   loader answers for every object it loaded; a ThreadOS program is one
   object, whose linker script marks its code (libc/libc64.ld) and, in
   a program linked to throw, its table (libc/libceh.ld). A program
   linked without the table - the others drop it, nothing in them
   throws - has none to give: -1, and the unwinder finds no frame, as
   for code without unwinding instructions. */

struct link_map;

struct dl_find_object {
	unsigned long long dlfo_flags;
	void *dlfo_map_start;
	void *dlfo_map_end;
	struct link_map *dlfo_link_map;
	void *dlfo_eh_frame;
	unsigned long long __dlfo_reserved[7];
};

#define LINKED __attribute__((__weak__, __visibility__("hidden")))
extern const unsigned char __tos_text_start[] LINKED;
extern const unsigned char __tos_text_end[] LINKED;
extern const unsigned char __tos_eh_frame_hdr[] LINKED;
extern const unsigned char __tos_eh_frame_hdr_end[] LINKED;

int _dl_find_object(void *pc, struct dl_find_object *result)
{
	uintptr_t a = (uintptr_t)pc;
	if (!__tos_text_start || !__tos_eh_frame_hdr ||
	    (uintptr_t)__tos_eh_frame_hdr_end == (uintptr_t)__tos_eh_frame_hdr ||
	    a < (uintptr_t)__tos_text_start || a >= (uintptr_t)__tos_text_end)
		return -1;
	*result = (struct dl_find_object){
		.dlfo_map_start = (void *)__tos_text_start,
		.dlfo_map_end = (void *)__tos_text_end,
		.dlfo_eh_frame = (void *)__tos_eh_frame_hdr,
	};
	return 0;
}
