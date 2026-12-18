/* memprot: the rights a program gives its memory - mmap's prot, mprotect
 *
 * HotSpot, the Java VM, reserves its heap and its class space with
 * PROT_NONE and commits them a piece at a time by mapping the piece
 * again, MAP_FIXED, readable and writable - and uncommits it the same
 * way, PROT_NONE. It shuts guard zones below its threads' stacks and a
 * page in front of its heap, and lives on the SIGSEGV a touch there
 * gives: a StackOverflowError, a NullPointerException, a safepoint. A
 * garbage collector with a write barrier makes pages read-only and
 * gives them write back from its handler, as the access is made again.
 * musl itself keeps a guard page below every thread's stack. This does
 * each of those and says what happened:
 *
 *   a reservation made PROT_NONE: a read and a write there are SIGSEGV,
 *     at that byte, SEGV_ACCERR - on a page never touched, and on one
 *     that was there before it was shut
 *   what a page held survives being shut and opened again
 *   read-only: a read goes through, a write is SIGSEGV; a handler that
 *     gives the page write back sees the write made again, and done
 *   a gigabyte reserved PROT_NONE: a megabyte in it committed with
 *     MAP_FIXED, used, uncommitted with MAP_FIXED PROT_NONE (shut, and
 *     zeros once committed again), the rest still shut
 *   MAP_FIXED_NOREPLACE over memory that is there: EEXIST
 *   a page thrown away (MADV_DONTNEED) while read-only: zeros, and
 *     still read-only
 *   munmap of a shut range: memory asked for afterwards is writable
 *   after fork: the child's memory has the parent's rights, and the
 *     child opening its copy changes nothing of the parent's
 *   a thread's stack: the page below it is a guard, SIGSEGV
 *   code memory made read-and-execute: a write there is SIGSEGV
 *
 * The program is built on Linux too, and has to print the same there
 * (t_libc compares the two).
 */

#define _GNU_SOURCE
#include <errno.h>
#include <pthread.h>
#include <setjmp.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/mman.h>
#include <sys/wait.h>

#ifndef MAP_FIXED_NOREPLACE
#define MAP_FIXED_NOREPLACE 0x100000
#endif

#define PAGE 4096UL
#define GIG (1UL << 30)
#define MEG (1UL << 20)

/* --- the handler ------------------------------------------------------ */

static sigjmp_buf back;
static void *volatile fault_addr;
static volatile int fault_code;
static volatile int faults;
/* Set: the handler gives this page these rights and returns, so that
   the access is made again - a write barrier's way. Unset: it jumps
   back to the probe. */
static char *volatile fix_at;
static volatile int fix_prot;

static void on_segv(int sig, siginfo_t *si, void *uc)
{
	(void)sig;
	(void)uc;
	faults++;
	fault_addr = si->si_addr;
	fault_code = si->si_code;
	char *at = fix_at;
	if (at) {
		fix_at = 0;
		if (mprotect(at, PAGE, fix_prot) == 0)
			return;
	}
	siglongjmp(back, 1);
}

static char said[160];

static const char *how(int code)
{
	return code == SEGV_ACCERR ? "SEGV_ACCERR"
	       : code == SEGV_MAPERR ? "SEGV_MAPERR" : "another code";
}

/* One access, and what came of it */
static const char *touch(volatile char *at, int write, char value)
{
	faults = 0;
	fault_addr = 0;
	if (sigsetjmp(back, 1) == 0) {
		if (write)
			*at = value;
		else
			value = *at;
		if (!faults)
			snprintf(said, sizeof(said), "went through");
		else
			snprintf(said, sizeof(said),
			         "SIGSEGV %s, %s, then went through",
			         fault_addr == (void *)at ? "at that byte"
			                                  : "at another address",
			         how(fault_code));
		return said;
	}
	snprintf(said, sizeof(said), "SIGSEGV %s, %s",
	         fault_addr == (void *)at ? "at that byte" : "at another address",
	         how(fault_code));
	return said;
}

static void *map(void *hint, size_t len, int prot, int flags)
{
	return mmap(hint, len, prot, MAP_PRIVATE | MAP_ANONYMOUS | flags, -1, 0);
}

static int all(const char *p, size_t len, char c)
{
	for (size_t i = 0; i < len; i++)
		if (p[i] != c)
			return 0;
	return 1;
}

/* --- a thread's stack ------------------------------------------------- */

static void *below_stack(void *arg)
{
	(void)arg;
	pthread_attr_t a;
	void *lo = 0;
	size_t size = 0;
	if (pthread_getattr_np(pthread_self(), &a) ||
	    pthread_attr_getstack(&a, &lo, &size))
		return strdup("its stack could not be found");
	pthread_attr_destroy(&a);
	char *guard = (char *)lo - 1;
	return strdup(touch(guard, 0, 0));
}

int main(void)
{
	setvbuf(stdout, 0, _IOLBF, 0);
	struct sigaction sa;
	memset(&sa, 0, sizeof(sa));
	sa.sa_sigaction = on_segv;
	sa.sa_flags = SA_SIGINFO | SA_NODEFER;
	sigaction(SIGSEGV, &sa, 0);

	/* --- shut from the start: pages never touched */
	char *p = map(0, 4 * PAGE, PROT_NONE, MAP_NORESERVE);
	if (p == MAP_FAILED) {
		printf("mmap PROT_NONE: %s\n", strerror(errno));
		return 1;
	}
	printf("PROT_NONE, never touched: a read %s\n", touch(p + 10, 0, 0));
	printf("PROT_NONE, never touched: a write %s\n", touch(p + PAGE, 1, 1));

	/* --- opened, written, shut, opened again */
	printf("mprotect to read and write: %d\n",
	       mprotect(p, 4 * PAGE, PROT_READ | PROT_WRITE));
	printf("then a write %s\n", touch(p + 2 * PAGE + 5, 1, 'x'));
	memset(p, 'a', 4 * PAGE);
	printf("shut again: %d\n", mprotect(p + PAGE, 2 * PAGE, PROT_NONE));
	printf("a read of a page that was there %s\n", touch(p + PAGE + 7, 0, 0));
	printf("its neighbours are open: before %s",
	       touch(p + PAGE - 1, 0, 0));
	printf(", after %s\n", touch(p + 3 * PAGE, 1, 'a'));
	printf("opened read-only: %d\n", mprotect(p + PAGE, 2 * PAGE, PROT_READ));
	printf("what they held: %s\n",
	       all(p, 4 * PAGE, 'a') ? "all there" : "changed");

	/* --- read-only */
	printf("read-only: a read %s\n", touch(p + PAGE + 100, 0, 0));
	printf("read-only: a write %s\n", touch(p + PAGE + 100, 1, 'b'));
	printf("and the byte is still %c\n", p[PAGE + 100]);
	fix_at = p + 2 * PAGE;
	fix_prot = PROT_READ | PROT_WRITE;
	printf("a handler that gives write back: the write %s\n",
	       touch(p + 2 * PAGE + 9, 1, 'c'));
	printf("and the byte is %c", p[2 * PAGE + 9]);
	printf(", its page writable: a write %s\n", touch(p + 2 * PAGE + 10, 1, 'd'));
	printf("the page before it still read-only: a write %s\n",
	       touch(p + PAGE, 1, 'e'));

	/* --- thrown away while read-only */
	printf("MADV_DONTNEED: %d\n", madvise(p + PAGE, PAGE, MADV_DONTNEED));
	printf("then the page reads %s",
	       all(p + PAGE, PAGE, 0) ? "zeros" : "the old bytes");
	printf(", and a write %s\n", touch(p + PAGE, 1, 'f'));

	/* --- given back while shut, then asked for again */
	char *q = map(0, 64 * PAGE, PROT_NONE, MAP_NORESERVE);
	printf("munmap of a shut range: %d\n", munmap(q, 64 * PAGE));
	int writable = 1;
	for (int i = 0; i < 8; i++) {
		char *r = map(0, 64 * PAGE, PROT_READ | PROT_WRITE, 0);
		if (r == MAP_FAILED || strcmp(touch(r + 63 * PAGE, 1, 1),
		                              "went through"))
			writable = 0;
		if (r != MAP_FAILED)
			munmap(r, 64 * PAGE);
	}
	printf("memory asked for after it: %s\n",
	       writable ? "writable" : "not writable");

	/* --- a gigabyte, the way HotSpot has its heap */
	char *heap = map(0, GIG, PROT_NONE, MAP_NORESERVE);
	if (heap == MAP_FAILED) {
		printf("a gigabyte PROT_NONE: %s\n", strerror(errno));
		return 1;
	}
	char *piece = heap + 300 * MEG;
	char *got = mmap(piece, MEG, PROT_READ | PROT_WRITE,
	                 MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0);
	printf("a gigabyte PROT_NONE; a megabyte in it committed with "
	       "MAP_FIXED: %s\n", got == piece ? "there" : "elsewhere or not");
	memset(piece, 'h', MEG);
	printf("the megabyte: %s\n", all(piece, MEG, 'h') ? "written" : "not");
	printf("just below it a read %s\n", touch(piece - 1, 0, 0));
	printf("just above it a write %s\n", touch(piece + MEG, 1, 1));
	printf("the gigabyte's last byte: a read %s\n", touch(heap + GIG - 1, 0, 0));
	got = mmap(piece + MEG / 2, MEG / 2, PROT_NONE,
	           MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED | MAP_NORESERVE, -1, 0);
	printf("its upper half uncommitted with MAP_FIXED PROT_NONE: %s\n",
	       got == piece + MEG / 2 ? "there" : "elsewhere or not");
	printf("then a read there %s", touch(piece + MEG - 5, 0, 0));
	printf(", below it %s\n",
	       all(piece, MEG / 2, 'h') ? "still written" : "changed");
	got = mmap(piece + MEG / 2, MEG / 2, PROT_READ | PROT_WRITE,
	           MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0);
	printf("committed again: %s, and it reads %s\n",
	       got == piece + MEG / 2 ? "there" : "elsewhere or not",
	       all(piece + MEG / 2, MEG / 2, 0) ? "zeros" : "the old bytes");

	/* --- "there or not at all", over memory that is there */
	errno = 0;
	got = map(piece, PAGE, PROT_READ | PROT_WRITE, MAP_FIXED_NOREPLACE);
	printf("MAP_FIXED_NOREPLACE over the megabyte: %s\n",
	       got == MAP_FAILED ? strerror(errno) : "mapped");
	printf("and the megabyte is %s\n",
	       all(piece, MEG / 2, 'h') ? "untouched" : "changed");

	/* --- fork */
	char *shut = map(0, PAGE, PROT_NONE, MAP_NORESERVE);
	char *ro = map(0, PAGE, PROT_READ | PROT_WRITE, 0);
	memset(ro, 'r', PAGE);
	mprotect(ro, PAGE, PROT_READ);
	fflush(stdout);
	pid_t pid = fork();
	if (pid == 0) {
		int ok = !strcmp(touch(shut, 0, 0), "SIGSEGV at that byte, SEGV_ACCERR") &&
		         !strcmp(touch(ro + 1, 1, 'w'), "SIGSEGV at that byte, SEGV_ACCERR") &&
		         ro[1] == 'r' &&
		         !strcmp(touch(piece + 2, 0, 0), "went through");
		/* the child's copy opened and written: the parent's stays */
		mprotect(ro, PAGE, PROT_READ | PROT_WRITE);
		ro[2] = 'c';
		_exit(ok ? 42 : 1);
	}
	int status = 0;
	waitpid(pid, &status, 0);
	printf("fork: the child found the parent's rights (exit %d)\n",
	       WIFEXITED(status) ? WEXITSTATUS(status) : -1);
	printf("and the parent's page is still %s",
	       all(ro, PAGE, 'r') ? "all r" : "changed");
	printf(", read-only: a write %s\n", touch(ro, 1, 'p'));

	/* --- a thread's stack */
	pthread_t t;
	void *what = 0;
	if (pthread_create(&t, 0, below_stack, 0) || pthread_join(t, &what)) {
		printf("no thread\n");
		return 1;
	}
	printf("below a thread's stack: a read %s\n", (char *)what);
	free(what);

	/* --- code memory made read-and-execute */
	char *code = map(0, PAGE, PROT_READ | PROT_WRITE | PROT_EXEC, 0);
	printf("code memory to read and execute: %d\n",
	       code == MAP_FAILED ? -2 : mprotect(code, PAGE, PROT_READ | PROT_EXEC));
	printf("then a write %s\n", touch(code + 3, 1, 1));
	printf("back to read, write and execute: %d",
	       mprotect(code, PAGE, PROT_READ | PROT_WRITE | PROT_EXEC));
	printf(", a write %s\n", touch(code + 3, 1, 1));

	printf("memprot: done\n");
	return 0;
}
