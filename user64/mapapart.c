/* mapapart - two programs' mappings stay apart
 *
 * Every program's mapping area starts at the same address (512 GiB,
 * USER64_MMAP_BASE), so two programs asking for memory get the same
 * numbers - and must get different pages. They did not on a machine
 * whose firmware put a device's registers above 512 GiB: the kernel
 * mapped them in the top-level entry the mapping area uses, and every
 * program's space was given the kernel's table there, so all their
 * mappings went into one table and the first program to end handed
 * that table back while the kernel still used it. t_highbar starts
 * 'hold' in the background and then 'peek' twice.
 *
 * Usage: mapapart hold <ms> - map, write, wait, see that it is still
 *                             what was written
 *        mapapart peek      - map at the same address, see zeros, and
 *                             write over them
 */

#include "usys64.h"
#include "compat64.h"

#define PAGES 4
#define SIZE  (PAGES * 4096)

static void say_num(const char *a, uint64_t v, const char *b)
{
    char line[128], tmp[24];
    int n = 0;
    while (*a)
        line[n++] = *a++;
    utoa(v, tmp);
    for (int i = 0; tmp[i]; i++)
        line[n++] = tmp[i];
    while (*b)
        line[n++] = *b++;
    line[n] = '\0';
    print(line);
}

/* The byte 'hold' writes at offset i: no page of it is all zeros, and
   no two pages are alike */
static uint8_t held(uint32_t i)
{
    return (uint8_t)(0x41 + i * 7 + i / 4096);
}

static int hold(int64_t ms)
{
    uint8_t *p = sys_mmap(SIZE);
    if (!p) {
        print("mapapart: hold got no memory\n");
        return 1;
    }
    for (uint32_t i = 0; i < SIZE; i++)
        p[i] = held(i);
    say_num("mapapart: holding at ", (uint64_t)(uintptr_t)p, "\n");
    sys_sleep((uint32_t)ms);
    uint64_t changed = 0;
    for (uint32_t i = 0; i < SIZE; i++)
        if (p[i] != held(i))
            changed++;
    say_num("mapapart: held at ", (uint64_t)(uintptr_t)p, "");
    say_num(", ", changed, " bytes changed\n");
    return changed != 0;
}

static int peek(void)
{
    uint8_t *p = sys_mmap(SIZE);
    if (!p) {
        print("mapapart: peek got no memory\n");
        return 1;
    }
    /* Fresh memory is zeros; anything else is somebody else's */
    uint64_t seen = 0;
    for (uint32_t i = 0; i < SIZE; i++)
        if (p[i])
            seen++;
    for (uint32_t i = 0; i < SIZE; i++)
        p[i] = 0x5A;
    say_num("mapapart: peeked at ", (uint64_t)(uintptr_t)p, "");
    say_num(", ", seen, " bytes not zero\n");
    return seen != 0;
}

void _start(int argc, char **argv)
{
    if (argc >= 3 && argv[1][0] == 'h')
        sys_exit(hold(uatoi(argv[2])));
    if (argc >= 2 && argv[1][0] == 'p')
        sys_exit(peek());
    print("usage: mapapart hold <ms> | mapapart peek\n");
    sys_exit(1);
}
