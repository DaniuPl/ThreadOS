#include <dlfcn.h>
#include <string.h>
#include "dynlink.h"
#include "tos_symbols.h"

/* ThreadOS: the program itself, and no file, ever. The program is
   there to be opened whether or not it carries a table of its symbols
   (tos_symbols.h) to find them in: LLVM's JIT, which llvmpipe compiles
   shaders with, opens it before anything else and gives up when it
   cannot. A name looked up in it is found only in a table (__dlsym.c).
   A library the program has linked in and lists (__tos_libraries) is
   the program too - wherever the file it is asked for by would lie:
   LWJGL opens GLFW by the path it unpacked a Linux build of it to. */
hidden const char __tos_self;

static void *stub_dlopen(const char *file, int mode)
{
	if (!file)
		return TOS_SELF;
	if (__tos_libraries) {
		const char *base = strrchr(file, '/');
		base = base ? base + 1 : file;
		for (const char *const *l = __tos_libraries; *l; l++)
			if (!strcmp(base, *l))
				return TOS_SELF;
	}
	__dl_seterr("Dynamic loading not supported");
	return 0;
}

weak_alias(stub_dlopen, dlopen);
