/* fsdrip - writes one file over and over, and reads it back each time
 *
 * A file system that reaches its disk through "the disk in use" goes
 * wherever that is pointed. The installer points it at the disk it
 * installs onto for each of its steps, and a step that writes to a USB
 * stick waits for the stick with the kernel let go - so a program
 * writing files in the meantime runs while the machine is pointed at
 * somebody else's disk. t_tfs3disk runs this through an install: every
 * round has to land on the system's own disk and read back as written.
 *
 * Usage: fsdrip <rounds> <ms between them>
 */

#include "usys64.h"
#include "compat64.h"

#define NAME "/drip.txt"

static char line[64], back[64];

static int fill(uint64_t round)
{
    const char *a = "drip ";
    char tmp[24];
    int n = 0;
    while (*a)
        line[n++] = *a++;
    utoa(round, tmp);
    for (int i = 0; tmp[i]; i++)
        line[n++] = tmp[i];
    line[n++] = '\n';
    return n;
}

static void report(uint64_t rounds, uint64_t wrong)
{
    char out[96], tmp[24];
    int n = 0;
    const char *parts[] = { "fsdrip: ", " rounds, ", " read back wrong\n" };
    uint64_t nums[] = { rounds, wrong };
    for (int p = 0; p < 3; p++) {
        for (const char *c = parts[p]; *c; c++)
            out[n++] = *c;
        if (p < 2) {
            utoa(nums[p], tmp);
            for (int i = 0; tmp[i]; i++)
                out[n++] = tmp[i];
        }
    }
    out[n] = '\0';
    print(out);
}

void _start(int argc, char **argv)
{
    int64_t rounds = argc > 1 ? uatoi(argv[1]) : 100;
    int64_t ms = argc > 2 ? uatoi(argv[2]) : 20;
    if (rounds < 1 || ms < 0) {
        print("usage: fsdrip <rounds> <ms>\n");
        sys_exit(1);
    }
    print("fsdrip: started\n");
    uint64_t wrong = 0, done = 0;
    for (int64_t r = 0; r < rounds; r++) {
        int len = fill((uint64_t)r);
        int fd = u_open(NAME, O_WRITE | O_CREATE | O_TRUNC);
        if (fd < 0 || sys_write(fd, line, (uint64_t)len) != len) {
            wrong++;
            if (fd >= 0)
                sys_close(fd);
            continue;
        }
        sys_close(fd);
        fd = u_open(NAME, O_READ);
        int got = fd >= 0 ? (int)sys_read(fd, back, sizeof(back)) : -1;
        if (fd >= 0)
            sys_close(fd);
        int same = got == len;
        for (int i = 0; same && i < len; i++)
            same = back[i] == line[i];
        if (!same)
            wrong++;
        done++;
        if (ms)
            sys_sleep((uint32_t)ms);
    }
    report(done, wrong);
    print("fsdrip done\n");
    sys_exit(wrong ? 1 : 0);
}
