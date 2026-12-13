/* abortwhere: programs that crash, for the line the C library leaves
 *
 * The C library says on stderr where a crash ended a program (libc/
 * overlay/src/threados/crash.c): the address it stopped at and the
 * return addresses it found on the stack, nearest first. This one
 * crashes three ways, each in a child of its own, through three
 * functions of its own - outer calls middle, middle calls deepest -
 * and says first where those are, so that the tests (t_libc on the
 * PC, t_arm64libc on ARM64) can find each in the line, in its order:
 *
 *   abort() in a program that set no handler, which the kernel ends
 *   abort() in one that did, which the library's handler ends
 *   a write where nothing is, in one that did
 *
 * and, just before, deepest calls decoy, whose calls are over by the
 * time it crashes: none of its return addresses may be in the line.
 */

#define _GNU_SOURCE
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>
#include <sys/wait.h>

static volatile int sink;
static int *volatile nowhere;        /* a null the compiler cannot see */

static void on_usr1(int sig)
{
	(void)sig;
}

/* Return addresses of calls that are over: well below its caller's
   frame - where the C library's system call entry has its own a moment
   later, when deepest calls abort() - and nowhere nearer. The line is
   to come from the calls still open, so none of these may be in it */
__attribute__((noipa)) static void decoy_down(int n)
{
	if (n)
		decoy_down(n - 1);
	sink++;
}

__attribute__((noipa)) static void decoy(void)
{
	volatile char room[640];
	room[0] = 0;
	decoy_down(16);
	sink += room[0];
}

/* Out of line and never called last, so that each call is a call with
   a return address of its own, in the function that makes it - and in
   one piece: GCC would move the way to abort(), which it takes to be
   rare, to a function of its own (deepest.cold) */
__attribute__((noipa, optimize("no-reorder-blocks-and-partition")))
static void deepest(int how)
{
	sink = how;
	decoy();
	if (how == 2)
		*nowhere = how;
	else
		abort();
	sink++;
}

__attribute__((noipa)) static void middle(int how)
{
	deepest(how);
	sink++;
}

__attribute__((noipa)) static void outer(int how)
{
	middle(how);
	sink++;
}

int main(void)
{
	static const char *const ways[] = {
		"abort", "abort with a handler", "fault with a handler" };
	printf("abortwhere: outer %p, middle %p, deepest %p, decoy %p, "
	       "decoy_down %p\n", (void *)outer, (void *)middle,
	       (void *)deepest, (void *)decoy, (void *)decoy_down);
	fflush(stdout);
	for (int how = 0; how < 3; how++) {
		pid_t pid = fork();
		if (pid < 0) {
			perror("fork");
			return 1;
		}
		if (pid == 0) {
			if (how)
				signal(SIGUSR1, on_usr1);
			printf("abortwhere: %s, pid %d\n", ways[how], (int)getpid());
			fflush(stdout);
			outer(how);
			_exit(0);
		}
		int status = 0;
		waitpid(pid, &status, 0);
		printf("abortwhere: %s ended: %s %d\n", ways[how],
		       WIFSIGNALED(status) ? "signal" : "exit",
		       WIFSIGNALED(status) ? WTERMSIG(status) :
		                             WEXITSTATUS(status));
		fflush(stdout);
	}
	return 0;
}
