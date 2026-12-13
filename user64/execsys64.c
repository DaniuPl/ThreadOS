/* execsys64 - exec while a thread of the kernel's own kind runs
 *
 * A thread made by SYS64_THREAD is waited for like a child, by the
 * thread that made it - unlike a C library's thread (execthr,
 * libc/tests/), whose end leaves no trace. When exec ends such a
 * thread, the program has not ended and that thread was no child: its
 * end may leave no exit record for the new image's wait to collect and
 * no "has ended" line in the log.
 *
 * The old image's thread says it is still there on the console every
 * 100 ms and into a pipe every 10 ms; the test reads the console, and a
 * line from it after the new image has started is a thread exec left
 * running.
 *
 *   execsys64 main     the first thread execs while the other runs
 *   execsys64 thread   the other thread execs while the first runs
 */

#include "usys64.h"

static int pfd[2];
static const char *mode;

static int same(const char *a, const char *b)
{
    while (*a && *a == *b)
        a++, b++;
    return *a == *b;
}

/* Three seconds of signs of life at most, so that a kernel which
   leaves the thread running still lets the program end */
static void beat(void)
{
    for (int i = 0; i < 300; i++) {
        if (i % 10 == 0)
            print("old image: still here\n");
        if (sys_write(pfd[1], "x", 1) != 1)
            break;
        sys_sleep(10);
    }
}

static void beater(void *arg)
{
    (void)arg;
    beat();
    sys_exit(0);
}

/* Until the other thread has written three times: it runs */
static void see_beats(void)
{
    char c;
    for (int got = 0; got < 3; )
        if (sys_read(pfd[0], &c, 1) == 1)
            got++;
}

static void become_new(void)
{
    char *av[] = { "execsys64", "after", (char *)mode, 0 };
    sys_exec("execsys64", av);
    print("exec failed\n");
    sys_exit(1);
}

static void execer(void *arg)
{
    (void)arg;
    see_beats();
    print("the other thread execs while the first runs\n");
    become_new();
}

/* A line is one write: a thread exec left running prints its own
   between two writes of one */
static char line[96];
static int at;

static void put(const char *s)
{
    while (*s && at < (int)sizeof(line) - 1)
        line[at++] = *s++;
}

static void put_num(int64_t v)
{
    char n[24];
    if (v < 0) {
        put("-");
        v = -v;
    }
    utoa((uint64_t)v, n);
    put(n);
}

static void say(void)
{
    put("\n");
    sys_write(FD_STDOUT, line, (uint64_t)at);
    at = 0;
}

static void after(void)
{
    put("new image (");
    put(mode);
    put("): started");
    say();
    /* Time for a thread exec left running to say so */
    sys_sleep(300);
    int code = -1;
    int64_t who = sys_wait(&code);
    if (who < 0) {
        put("new image: wait finds no child: yes");
    } else {
        put("new image: wait finds no child: no (task ");
        put_num(who);
        put(", code ");
        put_num(code);
        put(")");
    }
    say();
    put("new image: ends with 7");
    say();
    sys_exit(7);
}

void _start(int argc, char **argv)
{
    if (argc >= 3 && same(argv[1], "after")) {
        mode = argv[2];
        after();
    }
    if (argc < 2 || (!same(argv[1], "main") && !same(argv[1], "thread"))) {
        print("usage: execsys64 main|thread\n");
        sys_exit(2);
    }
    mode = argv[1];
    if (sys_pipe(pfd) < 0) {
        print("pipe failed\n");
        sys_exit(1);
    }
    if (same(mode, "main")) {
        if (sys_thread(beater, 0) < 0) {
            print("sys_thread failed\n");
            sys_exit(1);
        }
        see_beats();
        print("the first thread execs while the other runs\n");
        become_new();
    }
    if (sys_thread(execer, 0) < 0) {
        print("sys_thread failed\n");
        sys_exit(1);
    }
    beat();
    print("first thread: still running after the other thread's exec\n");
    sys_exit(3);
}
