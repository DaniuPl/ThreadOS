#include <dlfcn.h>
#include <string.h>
#include "dynlink.h"
#include "tos_symbols.h"

/* ThreadOS: a name looked up in the program's own table, when it has
   one (tos_symbols.h) - by halves, the table being sorted by name as
   strcmp orders it. RTLD_DEFAULT and RTLD_NEXT find the program's too:
   there is nothing else loaded. */
static void *stub_dlsym(void *restrict p, const char *restrict s, void *restrict ra)
{
	if (TOS_HAVE_SYMBOLS &&
	    (p == RTLD_DEFAULT || p == RTLD_NEXT || p == TOS_SELF)) {
		unsigned long lo = 0, hi = __tos_nsymbols;
		while (lo < hi) {
			unsigned long mid = lo + (hi - lo) / 2;
			int c = strcmp(s, __tos_symbols[mid].name);
			if (!c)
				return __tos_symbols[mid].at;
			if (c < 0)
				hi = mid;
			else
				lo = mid + 1;
		}
	}
	__dl_seterr("Symbol not found: %s", s);
	return 0;
}

weak_alias(stub_dlsym, __dlsym);

#if _REDIR_TIME64
weak_alias(stub_dlsym, __dlsym_redir_time64);
#endif
