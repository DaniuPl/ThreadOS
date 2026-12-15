#include <dlfcn.h>
#include "dynlink.h"
#include "dlsyms.h"

/* There is no dynamic linker on ThreadOS: programs are static, and no
   library can be loaded into one. What can be asked for is the program
   itself, dlopen(NULL) - Java's launcher and virtual machine, built as
   one static program, find their own JNI functions that way - and its
   handle is one dlsym searches the program's table with (__dlsym.c). */
const char __tos_dlself;

void *dlopen(const char *file, int mode)
{
	(void)mode;
	if (!file)
		return (void *)&__tos_dlself;
	__dl_seterr("Dynamic loading not supported");
	return 0;
}
