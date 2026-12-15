/* mprot: memory a program says what may be done with - mprotect(2)
 *
 * Java's virtual machine is built on it: a guard zone under every
 * thread's stack that turns recursion gone too deep into an exception,
 * a page made unreadable to stop every thread at once, reservations of
 * address space taken PROT_NONE and committed piece by piece with
 * mmap(MAP_FIXED). This does each of those on a small scale and says
 * what happened - what a touch did, and where it faulted:
 *
 *   a PROT_NONE reservation faults on a read and on a write, at the
 *     address touched, as SEGV_ACCERR
 *   a page of it made readable and writable works, its neighbours
 *     still fault; made PROT_NONE and back it still holds its data
 *   read-only: reads work, a write faults; writable again, it works
 *   mmap(MAP_FIXED) commits a piece of a reservation, and mapping
 *     PROT_NONE over it takes it back: mapped again, it reads zeros
 *   MAP_FIXED over memory in use: zeros where the data was
 *   memory asked for without PROT_EXEC, made executable by mprotect,
 *     runs the code written into it; made writable alone again, a call
 *     into it faults at the function
 *   after fork both sides keep the word: the child's guard page faults,
 *     and a page the child makes read-only is still writable in the
 *     parent
 *   a thread's stack has a guard below it (pthread_attr_setguardsize)
 *   a range given back and asked for again is ordinary memory, zeros
 *   an address asked for (a hint) is given when it is free
 *   a gigabyte reserved, given back and taken again RW costs no memory
 *     until it is touched
 *
 * The program is built on Linux too, and has to print the same there
 * (t_mprotect). Nothing printed depends on where things landed.
 */

#define _GNU_SOURCE
#include <errno.h>
#include <pthread.h>
#include <setjmp.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/mman.h>
#include <sys/sysinfo.h>
#include <sys/wait.h>

#define PG 4096UL
#define GIB (1UL << 30)

static __thread sigjmp_buf back;
static __thread volatile uintptr_t fault_at;
static __thread volatile int fault_code;
static __thread volatile int armed;

static void on_segv(int sig, siginfo_t *si, void *uc)
{
	(void)sig;
	(void)uc;
	if (!armed) {
		/* a fault nobody expected: say so and go */
		static const char msg[] = "mprot: unexpected fault\n";
		ssize_t n = write(2, msg, sizeof(msg) - 1);
		(void)n;
		_exit(99);
	}
	fault_at = (uintptr_t)si->si_addr;
	fault_code = si->si_code;
	armed = 0;
	siglongjmp(back, 1);
}

static const char *code_name(int c)
{
	return c == SEGV_ACCERR ? "SEGV_ACCERR"
	     : c == SEGV_MAPERR ? "SEGV_MAPERR" : "another code";
}

/* What a read (or a write) of one byte did: "read 'x'", "wrote",
   or "fault at +offset SEGV_..." relative to base */
static char said[128];

static const char *touch(volatile char *p, int write, char val, char *base)
{
	if (sigsetjmp(back, 1)) {
		snprintf(said, sizeof(said), "fault at +%ld %s",
		         (long)(fault_at - (uintptr_t)base), code_name(fault_code));
		return said;
	}
	armed = 1;
	if (write) {
		*p = val;
		armed = 0;
		snprintf(said, sizeof(said), "wrote");
	} else {
		char c = *p;
		armed = 0;
		snprintf(said, sizeof(said), "read %d", c);
	}
	return said;
}

#define READ(p, base)     touch((volatile char *)(p), 0, 0, (char *)(base))
#define WRITE(p, v, base) touch((volatile char *)(p), 1, (v), (char *)(base))

/* A function that returns n, at 'at' */
static void emit(void *at, int n)
{
#if defined(__x86_64__)
	unsigned char *p = at;
	p[0] = 0xB8;                       /* mov eax, imm32 */
	memcpy(p + 1, &n, 4);
	p[5] = 0xC3;                       /* ret */
#elif defined(__aarch64__)
	uint32_t w[2] = {
		0x52800000u | ((uint32_t)n & 0xFFFF) << 5,   /* movz w0, #n */
		0xD65F03C0u                                  /* ret */
	};
	memcpy(at, w, sizeof(w));
	__builtin___clear_cache((char *)at, (char *)at + sizeof(w));
#endif
}

static const char *call(void *fn, char *base, int *got)
{
	if (sigsetjmp(back, 1)) {
		snprintf(said, sizeof(said), "fault at +%ld %s",
		         (long)(fault_at - (uintptr_t)base), code_name(fault_code));
		return said;
	}
	armed = 1;
	*got = ((int (*)(void))fn)();
	armed = 0;
	snprintf(said, sizeof(said), "returned %d", *got);
	return said;
}

static void *thread_guard(void *arg)
{
	(void)arg;
	pthread_attr_t a;
	void *lo;
	size_t size;
	if (pthread_getattr_np(pthread_self(), &a) ||
	    pthread_attr_getstack(&a, &lo, &size)) {
		printf("thread: no stack attributes\n");
		return 0;
	}
	char *below = (char *)lo - 1;
	printf("thread: its stack's lowest byte: %s\n",
	       strncmp(WRITE(lo, 1, lo), "wrote", 5) ? said : "writable");
	printf("thread: the byte below its stack: %s\n",
	       READ(below, lo));
	printf("thread: a guard page lower down: %s\n",
	       READ((char *)lo - 3 * PG, lo));
	pthread_attr_destroy(&a);
	return 0;
}

static unsigned long free_ram(void)
{
	struct sysinfo si;
	if (sysinfo(&si))
		return 0;
	return si.freeram * si.mem_unit;
}

int main(void)
{
	setvbuf(stdout, 0, _IONBF, 0);
	struct sigaction sa;
	memset(&sa, 0, sizeof(sa));
	sa.sa_sigaction = on_segv;
	sa.sa_flags = SA_SIGINFO | SA_NODEFER;
	sigaction(SIGSEGV, &sa, 0);
	sigaction(SIGBUS, &sa, 0);

	/* --- a reservation */
	char *r = mmap(0, 4 * PG, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
	printf("reserve 4 pages PROT_NONE: %s\n", r == MAP_FAILED ? strerror(errno) : "ok");
	printf("read page 0: %s\n", READ(r + 10, r));
	printf("write page 2: %s\n", WRITE(r + 2 * PG + 5, 1, r));
	printf("mprotect page 1 RW: %d\n", mprotect(r + PG, PG, PROT_READ | PROT_WRITE));
	printf("write page 1: %s\n", WRITE(r + PG + 7, 'x', r));
	printf("read page 1: %s\n", READ(r + PG + 7, r));
	printf("read page 0 still: %s\n", READ(r + PG - 1, r));
	printf("read page 2 still: %s\n", READ(r + 2 * PG, r));
	printf("mprotect page 1 NONE: %d\n", mprotect(r + PG, PG, PROT_NONE));
	printf("read page 1: %s\n", READ(r + PG + 7, r));
	printf("mprotect page 1 RW again: %d\n", mprotect(r + PG, PG, PROT_READ | PROT_WRITE));
	printf("read page 1, its data kept: %s\n", READ(r + PG + 7, r));

	/* --- read-only */
	printf("mprotect page 1 READ: %d\n", mprotect(r + PG, PG, PROT_READ));
	printf("read page 1: %s\n", READ(r + PG + 7, r));
	printf("write page 1: %s\n", WRITE(r + PG + 8, 'y', r));
	printf("mprotect pages 1-3 RW: %d\n", mprotect(r + PG, 3 * PG, PROT_READ | PROT_WRITE));
	printf("write page 1: %s\n", WRITE(r + PG + 8, 'y', r));
	printf("write page 3: %s\n", WRITE(r + 3 * PG, 'z', r));
	printf("read page 0 still: %s\n", READ(r, r));

	/* a page that was there before it was made read-only */
	char *d = mmap(0, 2 * PG, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
	strcpy(d, "data");
	strcpy(d + PG, "more");
	printf("mprotect a written mapping READ: %d\n", mprotect(d, 2 * PG, PROT_READ));
	printf("read it: %s (%s %s)\n", READ(d, d), d, d + PG);
	printf("write its second page: %s\n", WRITE(d + PG + 1, 'q', d));
	printf("mprotect its first page NONE: %d\n", mprotect(d, PG, PROT_NONE));
	printf("read the first: %s\n", READ(d + 3, d));
	printf("read the second: %s\n", READ(d + PG, d));
	printf("mprotect both RW: %d\n", mprotect(d, 2 * PG, PROT_READ | PROT_WRITE));
	printf("both kept: %s %s\n", d, d + PG);

	/* --- MAP_FIXED: commit and uncommit */
	char *v = mmap(0, 16 * PG, PROT_NONE,
	               MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
	char *c = mmap(v + 4 * PG, 4 * PG, PROT_READ | PROT_WRITE,
	               MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0);
	printf("MAP_FIXED commit of pages 4-7: %s\n",
	       c == v + 4 * PG ? "at the address" : c == MAP_FAILED ? strerror(errno) : "elsewhere");
	printf("write page 4: %s\n", WRITE(v + 4 * PG, 'c', v));
	printf("write page 7: %s\n", WRITE(v + 8 * PG - 1, 'C', v));
	printf("read page 3: %s\n", READ(v + 4 * PG - 1, v));
	printf("read page 8: %s\n", READ(v + 8 * PG, v));
	c = mmap(v + 4 * PG, 4 * PG, PROT_NONE,
	         MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED | MAP_NORESERVE, -1, 0);
	printf("MAP_FIXED PROT_NONE over them: %s\n",
	       c == v + 4 * PG ? "at the address" : c == MAP_FAILED ? strerror(errno) : "elsewhere");
	printf("read page 4: %s\n", READ(v + 4 * PG, v));
	c = mmap(v + 4 * PG, 4 * PG, PROT_READ | PROT_WRITE,
	         MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0);
	printf("committed again: %s\n", c == v + 4 * PG ? "at the address" : "elsewhere");
	printf("read page 4, zeros now: %s\n", READ(v + 4 * PG, v));
	printf("read page 7, zeros now: %s\n", READ(v + 8 * PG - 1, v));

	char *u = mmap(0, 3 * PG, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
	memset(u, 7, 3 * PG);
	c = mmap(u + PG, PG, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0);
	printf("MAP_FIXED over memory in use: %s; bytes %d %d %d %d\n",
	       c == u + PG ? "at the address" : "elsewhere",
	       u[PG - 1], u[PG], u[2 * PG - 1], u[2 * PG]);

	/* --- data made executable */
	char *x = mmap(0, PG, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
	emit(x, 42);
	printf("mprotect data READ|EXEC: %d\n", mprotect(x, PG, PROT_READ | PROT_EXEC));
	int got = 0;
	printf("call it: %s\n", call(x, x, &got));
	printf("write it now: %s\n", WRITE(x + 100, 1, x));
	printf("mprotect it RW: %d\n", mprotect(x, PG, PROT_READ | PROT_WRITE));
	emit(x, 43);
	printf("call it: %s\n", call(x, x, &got));
	printf("mprotect it RWX: %d\n", mprotect(x, PG, PROT_READ | PROT_WRITE | PROT_EXEC));
	printf("call it: %s\n", call(x, x, &got));

	/* --- fork */
	char *g = mmap(0, 2 * PG, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
	strcpy(g + PG, "parent");
	mprotect(g, PG, PROT_NONE);                 /* a guard page */
	pid_t pid = fork();
	if (pid == 0) {
		int bits = 0;
		if (!strncmp(READ(g + 1, g), "fault at +1 SEGV_ACCERR", 23))
			bits |= 1;                           /* the guard came along */
		if (!strcmp(g + PG, "parent"))
			bits |= 2;
		mprotect(g + PG, PG, PROT_READ);
		if (!strncmp(WRITE(g + PG, 'C', g), "fault", 5))
			bits |= 4;                           /* its own read-only page */
		_exit(bits);
	}
	int status = 0;
	waitpid(pid, &status, 0);
	printf("fork: the child (exit %d: guard %s, data %s, its read-only page %s)\n",
	       WIFEXITED(status) ? WEXITSTATUS(status) : -1,
	       WIFEXITED(status) && (WEXITSTATUS(status) & 1) ? "faulted" : "did not fault",
	       WIFEXITED(status) && (WEXITSTATUS(status) & 2) ? "kept" : "lost",
	       WIFEXITED(status) && (WEXITSTATUS(status) & 4) ? "faulted" : "did not fault");
	printf("fork: the parent's page after the child's mprotect: %s\n",
	       WRITE(g + PG, 'P', g));
	printf("fork: the parent's guard: %s\n", READ(g, g));

	/* --- a thread's guard */
	pthread_attr_t ta;
	pthread_attr_init(&ta);
	pthread_attr_setstacksize(&ta, 256 * 1024);
	pthread_attr_setguardsize(&ta, 4 * PG);
	pthread_t t;
	if (pthread_create(&t, &ta, thread_guard, 0))
		printf("thread: not started\n");
	else
		pthread_join(t, 0);
	pthread_attr_destroy(&ta);

	/* --- given back and taken again */
	char *w = mmap(0, 8 * PG, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
	mprotect(w + 2 * PG, 2 * PG, PROT_READ | PROT_WRITE);
	memset(w + 2 * PG, 9, 2 * PG);
	mprotect(w + 3 * PG, PG, PROT_READ);
	munmap(w, 8 * PG);
	char *w2 = mmap(0, 8 * PG, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
	int ok = 1;
	for (unsigned long i = 0; i < 8 * PG; i += 512) {
		if (strcmp(WRITE(w2 + i, 5, w2), "wrote"))
			ok = 0;
	}
	int zero = 1;
	char *w3 = mmap(0, 8 * PG, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
	munmap(w2, 8 * PG);
	char *w4 = mmap(0, 8 * PG, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
	for (unsigned long i = 0; i < 8 * PG; i++)
		if (w4[i])
			zero = 0;
	printf("a range with guards given back, taken again: %s, %s\n",
	       ok ? "writable everywhere" : "not all writable",
	       zero ? "zeros" : "old data");
	munmap(w3, 8 * PG);
	munmap(w4, 8 * PG);

	/* --- an address asked for */
	char *h = mmap(0, 4 * PG, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
	munmap(h, 4 * PG);
	char *h2 = mmap(h, 4 * PG, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
	printf("an address asked for, free: %s\n", h2 == h ? "given" : "not given");
	printf("it is PROT_NONE: %s\n", READ(h2 + PG, h2));
	munmap(h2, 4 * PG);

	/* --- a gigabyte */
	char *big = mmap(0, GIB, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
	printf("reserve a gigabyte PROT_NONE: %s\n", big == MAP_FAILED ? strerror(errno) : "ok");
	if (big != MAP_FAILED) {
		char *mid = big + GIB / 2;
		mmap(mid, PG, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0);
		printf("its middle page committed: %s\n", WRITE(mid + 9, 'm', big));
		printf("its last page: %s\n", READ(big + GIB - 1, big));
		munmap(big, GIB);
		unsigned long before = free_ram();
		char *again = mmap(0, GIB, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
		unsigned long after = free_ram();
		printf("a gigabyte taken again RW: %s, cost %s\n",
		       again == MAP_FAILED ? strerror(errno) : "ok",
		       before - after < 256UL << 20 || after > before ? "little" : "its pages");
		if (again != MAP_FAILED) {
			printf("its first page: %s\n", READ(again, again));
			printf("its middle page reads zero: %s\n", READ(again + GIB / 2 + 9, again));
			munmap(again, GIB);
		}
	}

	printf("mprot: done\n");
	return 0;
}
