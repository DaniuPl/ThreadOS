/* tcpbench - a stream over TCP, timed
 *
 *   tcpbench get IP PORT N   asks the server for N bytes and reads them
 *                            until it closes
 *   tcpbench put IP PORT N   sends N bytes and reads the server's
 *                            answer until it closes
 *
 * The request is one line, "get N" or "put N". The bytes are a pattern
 * that is a function of their position alone, so one in the wrong place
 * changes the FNV-1a hash this prints - and scripts/tests/t_tcpwin.py,
 * the server at the other end, computes the same pattern and hash for
 * itself. The time is from connect() to the server's close: for a put
 * that includes the wait for its answer, since the kernel's send
 * returns as soon as the bytes are in its buffer.
 */

#include <arpa/inet.h>
#include <netinet/in.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

static unsigned char pattern(unsigned long i)
{
    unsigned x = (unsigned)i * 2654435761u;
    return (unsigned char)((x >> 24) ^ (x >> 11));
}

static unsigned long long fnv_step(unsigned long long h, unsigned char b)
{
    return (h ^ b) * 1099511628211ull;
}

static long long now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (long long)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static int send_all(int fd, const unsigned char *p, size_t n)
{
    while (n) {
        ssize_t r = send(fd, p, n, 0);
        if (r <= 0)
            return -1;
        p += r;
        n -= (size_t)r;
    }
    return 0;
}

int main(int argc, char **argv)
{
    if (argc != 5 || (strcmp(argv[1], "get") && strcmp(argv[1], "put"))) {
        fprintf(stderr, "usage: tcpbench get|put IP PORT BYTES\n");
        return 2;
    }
    int put = !strcmp(argv[1], "put");
    unsigned long total = strtoul(argv[4], 0, 10);

    struct sockaddr_in sa;
    memset(&sa, 0, sizeof(sa));
    sa.sin_family = AF_INET;
    sa.sin_port = htons((unsigned short)atoi(argv[3]));
    if (inet_pton(AF_INET, argv[2], &sa.sin_addr) != 1) {
        fprintf(stderr, "tcpbench: bad address %s\n", argv[2]);
        return 2;
    }

    long long t0 = now_ms();
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0 || connect(fd, (struct sockaddr *)&sa, sizeof(sa)) < 0) {
        perror("tcpbench: connect");
        return 1;
    }
    char req[64];
    int rl = snprintf(req, sizeof(req), "%s %lu\n", argv[1], total);
    if (send_all(fd, (const unsigned char *)req, (size_t)rl) < 0) {
        perror("tcpbench: send");
        return 1;
    }

    static unsigned char buf[16384];
    unsigned long long hash = 1469598103934665603ull;
    unsigned long moved = 0;
    if (put) {
        while (moved < total) {
            size_t n = total - moved < sizeof(buf) ? total - moved
                                                   : sizeof(buf);
            for (size_t i = 0; i < n; i++) {
                buf[i] = pattern(moved + i);
                hash = fnv_step(hash, buf[i]);
            }
            if (send_all(fd, buf, n) < 0) {
                perror("tcpbench: send");
                return 1;
            }
            moved += n;
        }
    }

    /* What the server says, until it closes: the data for a get, its
       verdict for a put */
    char answer[128];
    size_t alen = 0;
    for (;;) {
        ssize_t r = recv(fd, buf, sizeof(buf), 0);
        if (r < 0) {
            perror("tcpbench: recv");
            return 1;
        }
        if (r == 0)
            break;
        if (put) {
            for (ssize_t i = 0; i < r && alen + 1 < sizeof(answer); i++)
                answer[alen++] = (char)buf[i];
        } else {
            for (ssize_t i = 0; i < r; i++)
                hash = fnv_step(hash, buf[i]);
            moved += (unsigned long)r;
        }
    }
    long long ms = now_ms() - t0;
    close(fd);
    answer[alen] = 0;
    while (alen && (answer[alen - 1] == '\n' || answer[alen - 1] == '\r'))
        answer[--alen] = 0;

    printf("tcpbench: %s %lu bytes in %lld ms, fnv %016llx%s%s\n",
           argv[1], moved, ms, hash, put ? ", server: " : "",
           put ? answer : "");
    return moved == total ? 0 : 1;
}
