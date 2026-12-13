/* musl on ThreadOS: where a program was when a signal ended it
 *
 * A program that aborts - and WebKit's RELEASE_ASSERT is abort() in a
 * build for users - dies with nothing but its exit code; one that
 * faults, with the kernel's word on the instruction. Neither says what
 * led there, and in a program of a hundred megabytes the callers are
 * what one needs. There are no unwind tables to walk (libc/libc64.ld
 * throws .eh_frame away) and the code keeps no frame pointers. What
 * there is, is the stack, and on it the return address of every call
 * still open.
 *
 * So the stack is read from where the program stopped up to its top,
 * and every word that points into the program's code just after a call
 * instruction - one whose target is in the code too - is taken for a
 * return address. A word left behind by a call that has returned can
 * pass the same test, so the line is a list to read nearest first with
 * addr2line against the unstripped program, not a proven chain:
 *
 *   [crash] wpewebproc (pid 12, thread 14): SIGABRT at 0x40a1b2c3 ...;
 *   called from 0x4123abcd 0x40c0ffee ...
 *
 * syscall.c asks for it where a crash ends the program: when the
 * program sends itself SIGABRT and the action is the default one, from
 * the system call - before the kernel ends it, which it does without a
 * word to a program that set no handler at all - and otherwise in its
 * signal handler, when the action is the default one. Once: abort()
 * raises the signal a second time when the first comes back.
 */

#define _GNU_SOURCE
#include <signal.h>
#include <stdint.h>
#include <ucontext.h>
#include "pthread_impl.h"
#include "tos.h"

#define HIDDEN __attribute__((__visibility__("hidden")))

/* The program's code: libc/libc64.ld and libcarm64.ld name its ends */
#define CODE_END __attribute__((__weak__, __visibility__("hidden")))
extern const unsigned char __tos_text_start[] CODE_END;
extern const unsigned char __tos_text_end[] CODE_END;

#define SCAN  (128UL << 10)          /* the most of the stack read */
#define SAID  32                     /* the most return addresses said */

static int in_code(uintptr_t a)
{
	return a >= (uintptr_t)__tos_text_start && a < (uintptr_t)__tos_text_end;
}

#if !defined(__aarch64__)
/* The length of an indirect call, FF /2, from its ModRM byte on */
static int ff2_length(const unsigned char *m)
{
	int mod = m[0] >> 6, rm = m[0] & 7, n = 2;
	if (mod == 3)
		return 2;
	if (rm == 4) {
		n++;                               /* a SIB byte */
		if (mod == 0 && (m[1] & 7) == 5)
			n += 4;
	} else if (mod == 0 && rm == 5)
		n += 4;                            /* relative to RIP */
	return n + (mod == 1 ? 1 : mod == 2 ? 4 : 0);
}
#endif

/* Whether the code just before this address is a call */
static int after_call(uintptr_t r)
{
	if (!__tos_text_start || r < (uintptr_t)__tos_text_start + 8 ||
	    r > (uintptr_t)__tos_text_end)
		return 0;
#if defined(__aarch64__)
	if (r & 3)
		return 0;
	uint32_t i = *(const uint32_t *)(r - 4);
	if ((i & 0xfffffc1f) == 0xd63f0000)          /* blr */
		return 1;
	if ((i & 0xfc000000) != 0x94000000)          /* bl */
		return 0;
	int64_t off = (int64_t)((uint64_t)(i & 0x03ffffff) << 38) >> 36;
	return in_code(r - 4 + off);
#else
	const unsigned char *p = (const unsigned char *)r;
	if (p[-5] == 0xe8) {                         /* call rel32 */
		int32_t off;
		__builtin_memcpy(&off, p - 4, 4);
		if (in_code(r + off))
			return 1;
	}
	for (int k = 2; k <= 7; k++)                 /* call through ... */
		if (p[-k] == 0xff && (p[-k + 1] >> 3 & 7) == 2 &&
		    ff2_length(p - k + 1) == k)
			return 1;
	return 0;
#endif
}

/* How far up from sp the stack is this thread's */
static uintptr_t stack_end(uintptr_t sp)
{
	struct pthread *self = __pthread_self();
	uintptr_t top = (uintptr_t)self->stack;
	uintptr_t low = top - self->stack_size;
	if (!top) {                                  /* the main thread */
		top = T_STACK_TOP;
		low = T_STACK_TOP - T_STACK_ROOM;
	}
	/* on a stack of its own - a signal's, a coroutine's - only what
	   is certain to be there: the rest of its page */
	if (sp < low || sp >= top)
		top = (sp | 4095) + 1;
	return top - sp > SCAN ? sp + SCAN : top;
}

static char *put(char *o, const char *s)
{
	while (*s)
		*o++ = *s++;
	return o;
}

static char *put_dec(char *o, long v)
{
	char t[24];
	int n = 0;
	unsigned long u = v < 0 ? -(unsigned long)v : (unsigned long)v;
	do
		t[n++] = '0' + u % 10;
	while (u /= 10);
	if (v < 0)
		*o++ = '-';
	while (n)
		*o++ = t[--n];
	return o;
}

static char *put_hex(char *o, uintptr_t v)
{
	int n = 60;
	o = put(o, "0x");
	while (n > 0 && !(v >> n & 15))
		n -= 4;
	for (; n >= 0; n -= 4)
		*o++ = "0123456789abcdef"[v >> n & 15];
	return o;
}

static const char *signal_name(int sig)
{
	switch (sig) {
	case SIGABRT: return "SIGABRT";
	case SIGSEGV: return "SIGSEGV";
	case SIGBUS:  return "SIGBUS";
	case SIGILL:  return "SIGILL";
	case SIGTRAP: return "SIGTRAP";
	case SIGFPE:  return "SIGFPE";
	case SIGSYS:  return "SIGSYS";
	}
	return 0;
}

static volatile int reported;

/* Out of line, so that its frame - the line it builds, the addresses
   found - lies below the stack it reads */
static __attribute__((noinline))
void report(int sig, uintptr_t pc, uintptr_t sp, uintptr_t lr)
{
	if (__atomic_exchange_n(&reported, 1, __ATOMIC_ACQ_REL))
		return;
	char line[160 + SAID * 20], *o = line;
	o = put(o, "[crash] ");
	o = put(o, __progname && *__progname ? __progname : "?");
	o = put(o, " (pid ");
	o = put_dec(o, __syscall(SYS_getpid));
	o = put(o, ", thread ");
	o = put_dec(o, __pthread_self()->tid);
	o = put(o, "): ");
	const char *name = signal_name(sig);
	if (name)
		o = put(o, name);
	else
		o = put_dec(o, sig);
	o = put(o, " at ");
	o = put_hex(o, pc);
	o = put(o, " (sp ");
	o = put_hex(o, sp);
	if (lr) {
		o = put(o, ", lr ");
		o = put_hex(o, lr);
	}
	o = put(o, "); called from");
	int said = 0;
	uintptr_t last = 0, end = stack_end(sp & -8UL);
	/* On ARM64 a call leaves its return address in x30, and a function
	   that calls nothing never puts it on the stack: the first caller
	   of a fault in one is there alone */
	if (lr && after_call(lr)) {
		*o++ = ' ';
		o = put_hex(o, lr);
		last = lr;
		said++;
	}
	for (uintptr_t a = sp & -8UL; a < end && said < SAID; a += 8) {
		uintptr_t w = *(const uintptr_t *)a;
		if (w == last || !after_call(w))
			continue;
		*o++ = ' ';
		o = put_hex(o, w);
		last = w;
		said++;
	}
	if (!said)
		o = put(o, " (nothing found on the stack)");
	*o++ = '\n';
	__syscall(SYS_write, 2, line, o - line);
}

/* From the signal handler: the registers the program stopped with */
HIDDEN void __tos_crash_report(int sig, void *uc)
{
	const mcontext_t *m = &((const ucontext_t *)uc)->uc_mcontext;
#if defined(__aarch64__)
	report(sig, m->pc, m->sp, m->regs[30]);
#else
	report(sig, m->gregs[REG_RIP], m->gregs[REG_RSP], 0);
#endif
}

/* From kill and tkill with SIGABRT and its default action: when it is
   sent to itself, the way to abort() starts where the system call was
   made - 'from', in the function that made it - and its stack where
   that function's frame does. Not from the signal handler: below there
   is syscall.c's own frame, a kilobyte that no call of the program's
   writes, holding words of calls that ended long before */
HIDDEN void __tos_crash_kill(long target, int thread, void *frame, void *from)
{
	if (thread ? target != __pthread_self()->tid :
	    target && target != __syscall(SYS_getpid))
		return;
	report(SIGABRT, (uintptr_t)from, (uintptr_t)frame, 0);
}
