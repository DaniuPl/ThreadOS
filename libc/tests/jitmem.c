/* jitmem: memory a program writes code into and runs - a JIT's
 *
 * A JavaScript engine that compiles (JavaScriptCore's JIT) asks for
 * memory with PROT_EXEC, writes machine code into it and jumps there;
 * throws pages away (MADV_DONTNEED) and writes new code over them;
 * reserves a gigabyte of it at once and uses a little at a time. This
 * does each of those with the smallest function there is - one that
 * returns a number - and says what came back:
 *
 *   a page asked for executable: written, run, written over, run again
 *   its page thrown away: zeros on the next read, and new code runs
 *   a gigabyte reserved: a function on its first and its last page
 *   a thread asks for code memory and writes a function; the main
 *     thread runs it, asks for some too, and both still run - the two
 *     were handed different addresses
 *   after fork: the child runs the parent's function, writes over it
 *     and runs its own, the parent's still its own
 *   memory that was not asked for executable - a mapping, the heap, the
 *     stack - does not run: the jump into it is a SIGSEGV whose address
 *     is the first instruction (in a child, which ends in its handler)
 *   mprotect: making code memory read-and-execute is fine
 *
 * The program is built on Linux too, and has to print the same there
 * (t_libc, t_arm64libc). Lines starting with '~' are the machine's own:
 * whether data memory can be made executable after the fact (on Linux
 * and the PC's kernel it can, on the ARM64 one it cannot).
 */

#define _GNU_SOURCE
#include <errno.h>
#include <pthread.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/mman.h>
#include <sys/wait.h>

#define RWX (PROT_READ | PROT_WRITE | PROT_EXEC)
#define BIG (1UL << 30)

/* A function that returns n, at 'at': its length */
static size_t emit(void *at, int n)
{
#if defined(__x86_64__)
	unsigned char *p = at;
	p[0] = 0xB8;                       /* mov eax, imm32 */
	memcpy(p + 1, &n, 4);
	p[5] = 0xC3;                       /* ret */
	return 6;
#elif defined(__aarch64__)
	uint32_t w[2] = {
		0x52800000u | ((uint32_t)n & 0xFFFF) << 5,   /* movz w0, #n */
		0xD65F03C0u                                  /* ret */
	};
	memcpy(at, w, sizeof(w));
	return sizeof(w);
#else
#error "jitmem knows the x86-64 and AArch64 instructions only"
#endif
}

/* Written, then run: the processor fetches instructions through caches
   of its own, which on ARM do not see what was just written as data
   until they are told (as a JIT tells them) */
static int write_and_run(void *at, int n)
{
	size_t len = emit(at, n);
	__builtin___clear_cache((char *)at, (char *)at + len);
	return ((int (*)(void))at)();
}

static int run(void *at)
{
	return ((int (*)(void))at)();
}

static void *code_page(size_t len)
{
	void *p = mmap(0, len, RWX, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE,
	               -1, 0);
	return p == MAP_FAILED ? 0 : p;
}

/* --- memory not asked for executable ---------------------------------- */

static void *volatile target;

static void on_segv(int sig, siginfo_t *si, void *uc)
{
	(void)uc;
	char line[96];
	int n = snprintf(line, sizeof(line),
	                 "  %s, at %s, code %d\n",
	                 sig == SIGSEGV ? "SIGSEGV" : "another signal",
	                 si->si_addr == target ? "its first instruction"
	                                       : "another address",
	                 si->si_code);
	if (write(1, line, n) < 0)
		_exit(9);
	_exit(7);
}

/* In a child: the jump, which is to end in the handler */
static void must_not_run(const char *what, void *at)
{
	fflush(stdout);
	pid_t pid = fork();
	if (pid == 0) {
		struct sigaction sa;
		memset(&sa, 0, sizeof(sa));
		sa.sa_sigaction = on_segv;
		sa.sa_flags = SA_SIGINFO;
		sigaction(SIGSEGV, &sa, 0);
		target = at;
		emit(at, 99);
		printf("%s: written; running it\n", what);
		fflush(stdout);
		int r = run(at);
		printf("  it ran and returned %d\n", r);
		fflush(stdout);
		_exit(0);
	}
	int status = 0;
	waitpid(pid, &status, 0);
	printf("  the child ended with %s %d\n",
	       WIFSIGNALED(status) ? "signal" : "exit",
	       WIFSIGNALED(status) ? WTERMSIG(status) : WEXITSTATUS(status));
}

/* --- a thread's code memory ------------------------------------------- */

static void *thread_code(void *arg)
{
	(void)arg;
	void *p = code_page(4096);
	if (p) {
		emit(p, 48);
		__builtin___clear_cache((char *)p, (char *)p + 16);
	}
	return p;
}

int main(void)
{
	setvbuf(stdout, 0, _IOLBF, 0);

	/* --- a page asked for executable */
	char *p = code_page(4096);
	if (!p) {
		printf("mmap with PROT_EXEC failed: %s\n", strerror(errno));
		return 1;
	}
	printf("a code page: %d\n", write_and_run(p, 42));
	printf("written over: %d\n", write_and_run(p, 43));
	/* two functions on the page, the second near its end */
	emit(p + 4096 - 16, 41);
	__builtin___clear_cache(p + 4096 - 16, p + 4096);
	printf("two on the page: %d and %d\n", run(p), run(p + 4096 - 16));

	/* --- thrown away */
	madvise(p, 4096, MADV_DONTNEED);
	int zeros = 1;
	for (int i = 0; i < 4096; i++)
		if (p[i])
			zeros = 0;
	printf("after MADV_DONTNEED: %s\n", zeros ? "zeros" : "the old bytes");
	printf("and new code there: %d\n", write_and_run(p, 44));

	/* --- a gigabyte, as JavaScriptCore reserves on x86-64 */
	char *big = code_page(BIG);
	if (!big) {
		printf("a gigabyte with PROT_EXEC: %s\n", strerror(errno));
		return 1;
	}
	printf("a gigabyte: first page %d, last page %d\n",
	       write_and_run(big, 45), write_and_run(big + BIG - 4096, 46));
	printf("its munmap: %d\n", munmap(big, BIG));

	/* --- a thread's */
	pthread_t t;
	void *theirs = 0;
	if (pthread_create(&t, 0, thread_code, 0) ||
	    pthread_join(t, &theirs) || !theirs) {
		printf("the thread got no code memory\n");
		return 1;
	}
	char *mine = code_page(4096);
	printf("the thread's function: %d\n", run(theirs));
	printf("mine after it: %d, the thread's still %d, different pages: %s\n",
	       mine ? write_and_run(mine, 49) : -1, run(theirs),
	       mine && mine != theirs ? "yes" : "no");

	/* --- fork */
	write_and_run(p, 50);
	fflush(stdout);
	pid_t pid = fork();
	if (pid == 0) {
		int before = run(p);
		int after = write_and_run(p, 51);
		_exit(before == 50 && after == 51 ? 51 : 1);
	}
	int status = 0;
	waitpid(pid, &status, 0);
	printf("fork: the child ran the parent's and then its own (exit %d), "
	       "the parent's still %d\n",
	       WIFEXITED(status) ? WEXITSTATUS(status) : -1, run(p));

	/* --- memory that is not code */
	char *data = mmap(0, 4096, PROT_READ | PROT_WRITE,
	                  MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
	char *heap = malloc(256);
	char stack[64] __attribute__((aligned(16)));
	must_not_run("a mapping without PROT_EXEC", data);
	must_not_run("the heap", heap);
	must_not_run("the stack", stack);

	/* --- mprotect */
	printf("mprotect of code memory to read and execute: %d\n",
	       mprotect(p, 4096, PROT_READ | PROT_EXEC));
	errno = 0;
	int r = mprotect(data, 4096, RWX);
	printf("~mprotect PROT_EXEC on data: %s\n", r ? strerror(errno) : "done");

	printf("jitmem: done\n");
	return 0;
}
