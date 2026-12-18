#define _GNU_SOURCE
#include <dlfcn.h>
#include <limits.h>
#include <stdint.h>
#include <unistd.h>
#include "lock.h"
#include "tos_symbols.h"

/* ThreadOS: what can be said of an address in a static program - that
   it is in the program's code, whose file /proc/self/exe names
   (src/threados/syscall.c), and, when the program has a table of its
   symbols (tos_symbols.h), which of them lies nearest below it. Only
   code is answered for: the linker scripts (libc/libc64.ld,
   libcarm64.ld) mark where it ends and not where the data does.
   OpenJDK's static java finds its home so - its VM asks where its own
   code is and takes the directory above bin/ - and prints the
   functions of a crash's stack. musl's static library answers no
   address at all. */

#define CODE_END __attribute__((__weak__, __visibility__("hidden")))
extern const unsigned char __tos_text_start[] CODE_END;
extern const unsigned char __tos_text_end[] CODE_END;

static char self[PATH_MAX];
static volatile int lock[1];

int dladdr(const void *addr, Dl_info *info)
{
	uintptr_t a = (uintptr_t)addr;
	if (!__tos_text_start || a < (uintptr_t)__tos_text_start ||
	    a >= (uintptr_t)__tos_text_end)
		return 0;

	/* The name outlives the call, so it is kept; it is the same for
	   every caller, and the first one fills it in */
	LOCK(lock);
	if (!self[0]) {
		ssize_t n = readlink("/proc/self/exe", self, sizeof self - 1);
		self[n > 0 ? n : 0] = 0;
	}
	UNLOCK(lock);
	if (!self[0])
		return 0;

	info->dli_fname = self;
	info->dli_fbase = (void *)__tos_text_start;
	info->dli_sname = 0;
	info->dli_saddr = 0;
	if (TOS_HAVE_SYMBOLS) {
		uintptr_t best = 0;
		for (unsigned long i = 0; i < __tos_nsymbols; i++) {
			uintptr_t at = (uintptr_t)__tos_symbols[i].at;
			if (at <= a && at >= best && at >= (uintptr_t)__tos_text_start) {
				best = at;
				info->dli_sname = __tos_symbols[i].name;
				info->dli_saddr = __tos_symbols[i].at;
			}
		}
	}
	return 1;
}
