#include <dlfcn.h>
#include "dynlink.h"
#include "tos_symbols.h"

int dlclose(void *p)
{
	/* ThreadOS: the program, from dlopen(0), is closed by nothing */
	if (p && TOS_HAVE_SYMBOLS && p == TOS_SELF)
		return 0;
	return __dl_invalid_handle(p);
}
