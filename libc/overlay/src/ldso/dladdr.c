#define _GNU_SOURCE
#include <dlfcn.h>
#include "libc.h"
#include "dlsyms.h"

hidden const char *__tos_self_path(void);

/* The program's image, from its code to the end of its zeroed data:
   libc/libc64.ld and libcarm64.ld name its ends */
#define IMAGE_END __attribute__((__weak__, __visibility__("hidden")))
extern const unsigned char __tos_text_start[] IMAGE_END;
extern const unsigned char __tos_image_end[] IMAGE_END;

/* Which file an address of the program lies in - the program's own,
   the only one there is - as glibc answers for its main program. Java's
   virtual machine finds the JDK from it. A name goes with it only for
   an address the program's table has (dlsyms.h): the table holds no
   sizes, and the nearest name below another function's address would
   name the wrong one. */
int dladdr(const void *addr, Dl_info *info)
{
	unsigned long a = (unsigned long)addr;
	if (!__tos_text_start || !__tos_image_end ||
	    a < (unsigned long)__tos_text_start ||
	    a >= (unsigned long)__tos_image_end)
		return 0;
	const char *self = __tos_self_path();
	info->dli_fname = self ? self : __progname_full;
	info->dli_fbase = (void *)__tos_text_start;
	info->dli_sname = 0;
	info->dli_saddr = 0;
	if (__tos_dlsyms && &__tos_ndlsyms)
		for (unsigned long i = 0; i < __tos_ndlsyms; i++)
			if (__tos_dlsyms[i].addr == addr) {
				info->dli_sname = __tos_dlsyms[i].name;
				info->dli_saddr = __tos_dlsyms[i].addr;
				break;
			}
	return 1;
}
