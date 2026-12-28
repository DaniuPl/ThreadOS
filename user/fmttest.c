/* fmttest - what the Format window asks of the kernel, without a window
 *
 *   fmttest                          what is plugged in, a line each
 *   fmttest N fat32|exfat [NAME]     medium N made empty: what it said
 *   fmttest others                   every number no stick or card has,
 *                                    the system's own disk among them:
 *                                    each has to be refused
 *
 * For scripts/tests/t_format.py, which reads the media back on the
 * other side.
 */

#include "uapi.h"

static int same(const char *a, const char *b)
{
    while (*a && *a == *b) {
        a++;
        b++;
    }
    return *a == *b;
}

static uint32_t number(const char *s)
{
    uint32_t v = 0;
    while (*s >= '0' && *s <= '9')
        v = v * 10 + (uint32_t)(*s++ - '0');
    return v;
}

static int listed(uint32_t id)
{
    struct media_info v;
    for (int i = 0; vol_media(i, &v, 0) == 1; i++)
        if (v.medium == id)
            return 1;
    return 0;
}

static void result(const char *what, int r)
{
    print("fmttest: ");
    print(what);
    print(" ");
    if (r < 0)
        print("-");
    print_dec((uint32_t)(r < 0 ? -r : r));
    print("\n");
}

void _start(int argc, char **argv)
{
    struct media_info v;

    if (argc == 2 && same(argv[1], "others")) {
        int refused = 0, taken = 0;
        for (uint32_t id = 0; id < 200; id++) {
            if (id && listed(id))
                continue;
            if (vol_format(id, VOL_FAT32, "OOPS") == -2)
                refused++;
            else
                taken++;
        }
        result("refused", refused);
        result("not refused", taken);
        sys_exit(0);
    }
    if (argc >= 3) {
        result("said", vol_format(number(argv[1]),
                                  same(argv[2], "exfat") ? VOL_EXFAT
                                                         : VOL_FAT32,
                                  argc > 3 ? argv[3] : ""));
        sys_exit(0);
    }
    for (int i = 0; vol_media(i, &v, 0) == 1; i++) {
        print("medium ");
        print_dec(v.medium);
        print(v.is_card ? " card " : " stick ");
        print_dec((uint32_t)(v.medium_bytes >> 20));
        print(" MB: ");
        print(v.name);
        print(", ");
        print(v.kind[0] ? v.kind : "unknown");
        print(v.path[0] ? ", is " : "");
        print(v.path);
        print("\n");
    }
    result("listed", 0);
    sys_exit(0);
}
