#include <dlfcn.h>
#include <string.h>
#include "dynlink.h"
#include "dlsyms.h"

/* A symbol of the program by name, from the table it was linked with
   (dlsyms.h) - the program itself (dlopen(NULL)), RTLD_DEFAULT and
   RTLD_NEXT all name the same one program. Without a table, or for a
   name not in it, it is not found, as musl's static build has it. */
static void *find(const char *s)
{
	if (!__tos_dlsyms || !&__tos_ndlsyms)
		return 0;
	unsigned long lo = 0, hi = __tos_ndlsyms;
	while (lo < hi) {
		unsigned long mid = lo + (hi - lo) / 2;
		int c = strcmp(s, __tos_dlsyms[mid].name);
		if (!c)
			return __tos_dlsyms[mid].addr;
		if (c < 0)
			hi = mid;
		else
			lo = mid + 1;
	}
	return 0;
}

static void *tos_dlsym(void *restrict p, const char *restrict s, void *restrict ra)
{
	(void)ra;
	if (p != RTLD_DEFAULT && p != RTLD_NEXT && p != (void *)&__tos_dlself) {
		__dl_invalid_handle(p);
		return 0;
	}
	void *a = find(s);
	if (!a)
		__dl_seterr("Symbol not found: %s", s);
	return a;
}

weak_alias(tos_dlsym, __dlsym);

#if _REDIR_TIME64
weak_alias(tos_dlsym, __dlsym_redir_time64);
#endif
