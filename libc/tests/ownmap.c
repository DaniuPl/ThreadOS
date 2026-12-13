/* ownmap - one shared page mapped more times than a frame's count of
 * owners once held
 *
 * Every entry that maps a frame owns it once, and the memfd holding
 * the frame owns it once more. The count stopped at 0xFFFE on the
 * ARM64 kernel (kernelarm64/pmm.c): a child that mapped a memfd's
 * pages more often than that took owners that were never counted,
 * gave them all back as it ended - and the memfd's own went with them.
 * Its frames were free while it still named them, for the next program
 * to take and write over.
 *
 * The mappings are made with the kernel's own call (kernel/ipc.c's
 * IPC_MAP), not musl's mmap: libc/overlay keeps a table of 256 shared
 * mappings, and a program that calls the kernel itself keeps none.
 * Then: did any page come free when the child ended, and does the
 * memfd still hold what was written into it.
 */

#include <stdio.h>
#include <string.h>
#include <sys/sysinfo.h>
#include <sys/wait.h>
#include <unistd.h>
#include "usys64.h"

#define PAGES 4
#define MAPS 65536
#define IPC_MAP 7

static long ipc_map(int fd, unsigned long len)
{
    return (long)syscall64_4(SYS64_IPC, IPC_MAP, fd, 0, (int64_t)len);
}

/* Free memory in KiB once it has stopped moving: an earlier program's
   pages may still be on their way back */
static long settled_free_kib(void)
{
    long last = -1;
    for (int i = 0; i < 100; i++) {
        struct sysinfo si;
        sysinfo(&si);
        long kib = (long)(si.freeram * si.mem_unit / 1024);
        if (kib == last)
            return kib;
        last = kib;
        usleep(20000);
    }
    return last;
}

int main(void)
{
    setvbuf(stdout, 0, _IOLBF, 0);
    int fd = sys_memfd();
    long at = fd >= 0 && sys_ftruncate(fd, PAGES * 4096) == 0
              ? ipc_map(fd, PAGES * 4096) : -1;
    if (at <= 0) {
        printf("ownmap: no memfd to map\n");
        return 1;
    }
    unsigned char *mine = (unsigned char *)at;
    for (int i = 0; i < PAGES * 4096; i++)
        mine[i] = (unsigned char)(i * 7 + i / 4096);

    long before = settled_free_kib();
    pid_t pid = fork();
    if (pid == 0) {
        long maps = 0;
        while (maps < MAPS && ipc_map(fd, PAGES * 4096) > 0)
            maps++;
        printf("ownmap: the child mapped the memfd %ld times\n", maps);
        _exit(maps == MAPS ? 0 : 1);
    }
    int status = 0;
    waitpid(pid, &status, 0);
    printf("ownmap: and ended well: %s\n",
           pid > 0 && WIFEXITED(status) && WEXITSTATUS(status) == 0
           ? "yes" : "no");
    printf("ownmap: pages free afterwards that were not before: %ld\n",
           (settled_free_kib() - before) / 4);

    /* Taken by whatever came next, a freed page shows it here; looked
       at through a fresh mapping, which is the memfd's frames as it
       names them now */
    unsigned char *again = (unsigned char *)ipc_map(fd, PAGES * 4096);
    int same = (long)again > 0;
    for (int i = 0; same && i < PAGES * 4096; i++)
        same = again[i] == (unsigned char)(i * 7 + i / 4096);
    printf("ownmap: the memfd still holds what was written: %s\n",
           same ? "yes" : "no");
    return 0;
}
