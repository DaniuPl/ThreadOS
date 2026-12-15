/* hog - a program that uses the machine, for Monitor's test
 *
 * Monitor says how much of the processor and of the memory each
 * program has. A test of that needs a program whose share is known
 * from outside: this one touches the mebibytes it is given, every page
 * of them, so they are really there, and then spins - with nothing
 * else to do, it takes whatever processor it is given.
 *
 * With 'idle' it sleeps instead, and touches nothing more: the swap
 * tests count the pages the kernel writes out for one request, and a
 * spinning program whose code or stack page was among them brings it
 * straight back - on a full machine at the cost of another batch of
 * the swapper's, which is that page's, not the request's.
 *
 * Usage: run hog <MiB> [idle]
 */

#include "usys64.h"

void _start(int argc, char **argv)
{
    int64_t mib = argc > 1 ? uatoi(argv[1]) : 0;
    if (mib < 0 || mib > 1024)
        mib = 0;
    uint64_t bytes = (uint64_t)mib << 20;
    if (bytes) {
        volatile uint8_t *p = sys_mmap(bytes);
        if (!p) {
            print("[hog] no memory\n");
            sys_exit(1);
        }
        for (uint64_t o = 0; o < bytes; o += 4096)
            p[o] = 1;
    }
    char n[24];
    int k = 0;
    uint64_t v = (uint64_t)mib;
    char rev[24];
    do {
        rev[k++] = (char)('0' + v % 10);
        v /= 10;
    } while (v);
    for (int i = 0; i < k; i++)
        n[i] = rev[k - 1 - i];
    n[k] = 0;
    const char *how = argc > 2 ? argv[2] : "";
    int idle = how[0] == 'i' && how[1] == 'd' && how[2] == 'l' &&
               how[3] == 'e' && !how[4];
    print("[hog] holding ");
    print(n);
    print(idle ? " MiB, idle\n" : " MiB, spinning\n");
    if (idle)
        for (;;)
            sys_sleep(3600u * 1000);
    for (volatile uint64_t spun = 0;; spun++)
        ;
}
