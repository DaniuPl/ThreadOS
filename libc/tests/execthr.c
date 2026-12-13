/* exec while the program has other threads
 *
 * After exec the program is its new image alone: every other thread of
 * the old one is gone before exec returns, whichever thread called it,
 * and the thread that called it is now the program - its number is the
 * program's, and the program's parent waits for it.
 *
 * The old image's threads give a sign of life the new image can count:
 * a byte into a pipe every millisecond, a pipe the new image inherits.
 * It empties the pipe, waits, and counts what arrived meanwhile. A
 * thread of the old image still running wrote it - in a space exec has
 * already freed.
 *
 *   execthr main     main execs while a second thread writes
 *   execthr thread   a second thread execs while main writes
 *   execthr both     two threads exec at once while main writes: one
 *                    of them wins, the other ends with the old image
 *   execthr fork     a second thread forks a child, then waits for a
 *                    pipe nobody writes to, with no end in sight, while
 *                    main execs: exec has to wake it to end it, and the
 *                    child it forked is the new image's to wait for
 *
 * Plain portable C: the test builds it on the host against glibc too,
 * and the two outputs have to be the same, line for line.
 */

#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

static int pfd[2];
static const char *self;
static const char *mode;
static pid_t child;

static void nap(long ms)
{
    struct timespec ts = { ms / 1000, (ms % 1000) * 1000000L };
    while (nanosleep(&ts, &ts) < 0 && errno == EINTR)
        ;
}

/* The old image's sign of life. Bounded, so that a kernel which leaves
   the writer running still lets the program end. */
static void beat(void)
{
    for (int i = 0; i < 3000; i++) {
        if (write(pfd[1], "x", 1) != 1)
            return;
        nap(1);
    }
}

static void *beater(void *arg)
{
    (void)arg;
    beat();
    return 0;
}

/* Until the other thread has written three times: it is running, and
   not merely created */
static void see_beats(void)
{
    char c;
    for (int got = 0; got < 3; )
        if (read(pfd[0], &c, 1) == 1)
            got++;
}

static void become_new(void)
{
    char r[16], w[16], p[16];
    snprintf(r, sizeof r, "%d", pfd[0]);
    snprintf(w, sizeof w, "%d", pfd[1]);
    snprintf(p, sizeof p, "%d", (int)getpid());
    char c[16];
    snprintf(c, sizeof c, "%d", (int)child);
    char *av[] = { (char *)self, "after", r, w, p, (char *)mode, c, 0 };
    execv(self, av);
    printf("exec failed: %s\n", strerror(errno));
    exit(1);
}

static void *execer(void *arg)
{
    (void)arg;
    see_beats();
    printf("a second thread execs while main writes\n");
    become_new();
    return 0;
}

/* Two threads let go at the same moment, each spinning rather than
   asleep, so that on more than one core both are in the kernel's exec
   together: the one that comes second has been told to end by the
   first, and has to give way rather than wait for the first to end */
static atomic_int ready, go;

static void *racer(void *arg)
{
    (void)arg;
    atomic_fetch_add(&ready, 1);
    while (!atomic_load(&go))
        ;
    become_new();
    return 0;
}

static int idle[2];

static void *forker(void *arg)
{
    (void)arg;
    pid_t c = fork();
    if (c == 0) {
        nap(300);
        _exit(5);
    }
    child = c;
    if (write(pfd[1], "f", 1) != 1)
        return 0;
    char b;
    while (read(idle[0], &b, 1) < 0 && errno == EINTR)
        ;
    return 0;
}

/* Every read until the pipe is empty, as non-blocking reads say it; -1
   for a read that fails otherwise */
static long take_all(int fd)
{
    char buf[256];
    long got = 0;
    for (;;) {
        ssize_t n = read(fd, buf, sizeof buf);
        if (n > 0) {
            got += n;
            continue;
        }
        if (n < 0 && errno == EAGAIN)
            return got;
        printf("new image: read: %s\n", n ? strerror(errno) : "end of file");
        return -1;
    }
}

static int after(char **argv)
{
    int rfd = atoi(argv[2]);
    int wfd = atoi(argv[3]);
    int was = atoi(argv[4]);
    printf("new image (%s): started\n", argv[5]);
    printf("new image: the same process: %s\n",
           (int)getpid() == was ? "yes" : "no");
    printf("new image: its thread is the program's first: %s\n",
           (int)gettid() == (int)getpid() ? "yes" : "no");

    /* What the old threads wrote before they ended goes; then a byte of
       the new image's own goes through the pipe, so that a count of
       nothing below is a pipe that works and not one that fails */
    fcntl(rfd, F_SETFL, fcntl(rfd, F_GETFL) | O_NONBLOCK);
    if (take_all(rfd) < 0)
        return 1;
    char c = 0;
    int through = write(wfd, "M", 1) == 1;
    for (int i = 0; through && i < 100; i++) {
        ssize_t n = read(rfd, &c, 1);
        if (n == 1 && c == 'M')
            break;
        if (n < 0 && errno != EAGAIN)
            break;
        nap(1);
    }
    printf("new image: the inherited pipe works: %s\n",
           through && c == 'M' ? "yes" : "no");

    /* What comes after that is from a thread that should not exist */
    long late = 0;
    for (int i = 0; i < 30; i++) {
        nap(10);
        long n = take_all(rfd);
        if (n < 0)
            return 1;
        late += n;
    }
    printf("new image: bytes written by the old image after exec: %ld\n",
           late);

    /* A child the old image's other thread forked is the program's: the
       new image waits for it as for its own */
    int forked = atoi(argv[6]);
    if (forked > 0) {
        int st = 0;
        pid_t got = wait(&st);
        if (got == forked && WIFEXITED(st))
            printf("new image: wait collects the child the other thread "
                   "forked, code %d\n", WEXITSTATUS(st));
        else
            printf("new image: wait does not collect the child the other "
                   "thread forked (%s)\n",
                   got < 0 ? strerror(errno) : "another one");
    }
    printf("new image: ends with 7\n");
    return 7;
}

int main(int argc, char **argv)
{
    /* Unbuffered: a line held in the old image's buffer would be lost
       with it, and the output is compared line for line */
    setvbuf(stdout, 0, _IONBF, 0);
    self = argv[0];
    if (argc >= 7 && !strcmp(argv[1], "after"))
        return after(argv);
    if (argc < 2 || (strcmp(argv[1], "main") && strcmp(argv[1], "thread") &&
                     strcmp(argv[1], "both") && strcmp(argv[1], "fork"))) {
        printf("usage: execthr main|thread|both|fork\n");
        return 2;
    }
    mode = argv[1];
    if (pipe(pfd) < 0) {
        printf("pipe: %s\n", strerror(errno));
        return 1;
    }
    pthread_t t;
    if (!strcmp(mode, "fork")) {
        char c;
        if (pipe(idle) < 0 || pthread_create(&t, 0, forker, 0)) {
            printf("pipe or pthread_create failed\n");
            return 1;
        }
        while (read(pfd[0], &c, 1) != 1)
            ;
        /* Time for it to be asleep in the read before the exec */
        nap(50);
        printf("main execs while a second thread waits, its child running\n");
        become_new();
    }
    if (!strcmp(mode, "main")) {
        if (pthread_create(&t, 0, beater, 0)) {
            printf("pthread_create failed\n");
            return 1;
        }
        see_beats();
        printf("main execs while a second thread writes\n");
        become_new();
    }
    if (!strcmp(mode, "both")) {
        pthread_t u;
        if (pthread_create(&t, 0, racer, 0) || pthread_create(&u, 0, racer, 0)) {
            printf("pthread_create failed\n");
            return 1;
        }
        while (atomic_load(&ready) < 2)
            ;
        printf("two threads exec at once while main writes\n");
        atomic_store(&go, 1);
    } else if (pthread_create(&t, 0, execer, 0)) {
        printf("pthread_create failed\n");
        return 1;
    }
    beat();
    /* Three seconds of writing and the exec in the other thread has
       not ended this one */
    printf("main: still running after the other thread's exec\n");
    return 3;
}
