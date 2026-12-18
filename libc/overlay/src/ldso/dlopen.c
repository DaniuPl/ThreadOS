#include <dlfcn.h>
#include "dynlink.h"
#include "tos_symbols.h"

/* ThreadOS: the program itself, for a program that carries a table of
   its symbols (tos_symbols.h); no file, ever */
static void *stub_dlopen(const char *file, int mode)
{
	if (!file && TOS_HAVE_SYMBOLS)
		return TOS_SELF;
	__dl_seterr("Dynamic loading not supported");
	return 0;
}

weak_alias(stub_dlopen, dlopen);
