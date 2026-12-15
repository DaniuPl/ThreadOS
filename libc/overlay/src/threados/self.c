/* musl on ThreadOS: the file the program was started from
 *
 * What Linux's /proc/self/exe names, and what a program asks for when
 * it looks for what came with it: Java's launcher reads that link, and
 * its virtual machine asks dladdr where its own code lies, and both
 * find the JDK as the directory above. The kernel keeps no record of
 * the file, but it found it by the name argv[0] still holds, and the
 * same search finds it again (kernel/prog.c): a bare name is the
 * initrd's program, then /usr/bin's, then the one where the program
 * stood; a path is where it points. A program of the initrd has no
 * file, and no answer.
 */

#define _GNU_SOURCE
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "libc.h"
#include "tos.h"

#define T_INITRD_READ 76             /* (name, len, buf, size): -1 none */

static char self_path[PATH_MAX];
static int self_known;               /* 1: found, -1: there is none */
static volatile int self_lock;

static int find(char *out)
{
	const char *p = __progname_full;
	if (!p || !*p)
		return 0;
	if (strchr(p, '/'))
		return realpath(p, out) != 0;
	char none;
	if (tos(T_INITRD_READ, (long)p, (long)strlen(p), (long)&none, 0) >= 0)
		return 0;
	char t[PATH_MAX];
	if (snprintf(t, sizeof(t), "/usr/bin/%s", p) < (int)sizeof(t) &&
	    !access(t, F_OK) && realpath(t, out))
		return 1;
	/* realpath answers only for a file that is there */
	return realpath(p, out) != 0;
}

/* Worked out once, the first time it is asked for - before the program
   could have moved away from where it was started, in every program
   that asks at all: the ones that do ask as they start */
hidden const char *__tos_self_path(void)
{
	while (__atomic_exchange_n(&self_lock, 1, __ATOMIC_ACQUIRE))
		;
	if (!self_known)
		self_known = find(self_path) ? 1 : -1;
	int k = self_known;
	__atomic_store_n(&self_lock, 0, __ATOMIC_RELEASE);
	return k > 0 ? self_path : 0;
}
