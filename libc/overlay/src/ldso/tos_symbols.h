/* A static program's own symbols, by name (libc/overlay/src/ldso)
 *
 * ThreadOS loads no shared objects, so dlopen of a file cannot work.
 * dlopen(0) - the program itself - and dlsym on it can, given a table
 * of its symbols, which a program that wants it links in: a static
 * link knows nothing of --export-dynamic, so apps/java/jdk-cc.in links
 * such a program twice and puts the second time a table, sorted by
 * name, of what the first exported (OpenJDK's static java launcher
 * finds its native methods so). A program without one has neither
 * symbol - the weak references are null - and dlsym finds nothing in
 * it. */
#ifndef TOS_SYMBOLS_H
#define TOS_SYMBOLS_H

struct tos_symbol {
	const char *name;
	void *at;
};

extern const struct tos_symbol __tos_symbols[] __attribute__((__weak__));
extern const unsigned long __tos_nsymbols __attribute__((__weak__));

/* The libraries whose code is linked into the program, by the names a
   program asks dlopen for (libglfw.so, libGL.so.1), ended by a null: a
   program that carries another's code - java, with LWJGL's and the
   libraries LWJGL opens by name - lists them, and dlopen of one, in
   whatever directory, gives the program (dlopen.c). A program without
   a list has none. */
extern const char *const __tos_libraries[] __attribute__((__weak__));

/* the handle dlopen(0) gives back: the program, which is there whether
   or not it has a table (dlopen.c) */
extern const char __tos_self __attribute__((__visibility__("hidden")));
#define TOS_SELF ((void *)&__tos_self)
#define TOS_HAVE_SYMBOLS (&__tos_nsymbols != 0)

#endif
