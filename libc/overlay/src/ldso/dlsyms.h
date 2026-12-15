/* The symbols a statically built program can find in itself with
 * dlopen(NULL) and dlsym - see __dlsym.c. The table is the program's:
 * scripts/mkdlsyms.py writes it from the program's own symbols after a
 * first link, and the program is linked again with it. A program
 * without one has an empty table (the declarations are weak). */

#ifndef _TOS_DLSYMS_H
#define _TOS_DLSYMS_H

struct __tos_dlsym {
	const char *name;
	void *addr;
};

/* Sorted by name, as strcmp orders them */
extern const struct __tos_dlsym __tos_dlsyms[] __attribute__((__weak__));
extern const unsigned long __tos_ndlsyms __attribute__((__weak__));

/* What dlopen(NULL) hands out: the program itself */
extern const char __tos_dlself;

#endif
