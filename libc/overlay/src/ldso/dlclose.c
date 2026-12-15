#include <dlfcn.h>
#include "dynlink.h"
#include "dlsyms.h"

/* The program's own handle (dlopen.c) closes as a loaded library does:
   there is nothing to let go of */
int dlclose(void *p)
{
	if (p == (void *)&__tos_dlself)
		return 0;
	return __dl_invalid_handle(p);
}
