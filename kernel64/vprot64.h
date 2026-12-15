#ifndef THREADOS_VPROT64_H
#define THREADOS_VPROT64_H

#include <stdint.h>

/* What a program has said its own memory may be used for - mprotect(2)
 * and mmap's PROT_* (kernel64/vprot64.c says why this is kept apart
 * from the page tables).
 *
 * Only the mapping area is covered (USER64_MMAP_BASE up to
 * USER64_MMAP_MAX); there a range nobody has spoken about is readable
 * and writable, and in the window for code executable as well - as it
 * was before programs could say anything. */
#define VPROT_READ  1
#define VPROT_WRITE 2
#define VPROT_EXEC  4
#define VPROT_ALL   7

/* What the address may be used for in this space: VPROT_* bits, or -1
   when nothing was said about it (the area's default holds). Callable
   from a page fault on any core. */
int vprot64_get(uint64_t space, uint64_t addr);

/* Sets [start, end) - page-aligned, inside the mapping area - to
   'prot'; a range given its area's default is forgotten instead.
   0 = done, -1 = no memory for the record (nothing changed). */
int vprot64_set(uint64_t space, uint64_t start, uint64_t end, int prot,
                int is_default);

/* fork: the child's space starts with the parent's record. -1 = no
   memory (the child gets nothing and the fork has to fail). */
int vprot64_copy(uint64_t from, uint64_t to);

/* The space is gone (exit, exec): its record goes with it */
void vprot64_drop(uint64_t space);

/* How many ranges a space has on record (for the tests) */
int vprot64_count(uint64_t space);

#endif
