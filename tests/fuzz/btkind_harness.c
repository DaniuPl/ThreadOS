/* Putting kernel/btkind.c through what a device might advertise
 *
 * Every byte of a Bluetooth advertisement, an extended inquiry result
 * or a name is the device's - anybody's in the room - and btkind.c
 * reads them to say what the device is and to make its name fit to
 * show. The kernel's own source is compiled here as it is
 * (kstub/btkind.c is a link to it), with the sanitizers watching.
 *
 * Two ways to run it:
 *
 *   btkind_harness <file>          the file is advertising data: it is
 *                                  read for a label, and taken for a
 *                                  name at every size of buffer
 *   btkind_harness --name <room>   a line of hex on stdin is a name as
 *                                  sent; what is made of it goes out
 *                                  as hex, a line for each, for
 *                                  scripts/fuzz_parsers.py to compare
 *                                  with Python's own reading of UTF-8
 *
 * Usage: btkind_harness <file> | --name <room>
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "btkind.h"

/* A translation longer than the English, the order changed, and one
   with a brace left open: the label is filled from whatever the table
   holds */
static const char *tr_long(const char *s)
{
    if (!strcmp(s, "{m} {k}"))
        return "{K} made by {m}, which is a long way of saying it {";
    if (!strcmp(s, "{m} device"))
        return "{k}{K}{m}{x}{";
    return "a translation much longer than any room it is given here";
}

/* What the label and the name have to be whatever came in: ended
   within the room, as long as was said, and nothing below a space */
static void sane(const char *out, int room, int said)
{
    if (room < 1)
        return;
    int n = 0;
    while (n < room && out[n])
        n++;
    if (n >= room || n != said)
        abort();
    for (int i = 0; i < n; i++)
        if ((unsigned char)out[i] < 0x20 || out[i] == 0x7F)
            abort();
}

static int names(int room)
{
    static char line[8192];
    static unsigned char in[4096];
    static char out[4096];
    if (room < 1 || room > (int)sizeof(out))
        return 2;
    while (fgets(line, sizeof(line), stdin)) {
        int n = 0;
        for (char *p = line; p[0] && p[1] && p[0] != '\n' &&
             n < (int)sizeof(in); p += 2) {
            unsigned v;
            if (sscanf(p, "%2x", &v) != 1)
                break;
            in[n++] = (unsigned char)v;
        }
        /* exactly its length: a read past it is a read past an
           allocation */
        unsigned char *src = malloc(n ? (size_t)n : 1);
        memcpy(src, in, (size_t)n);
        int said = btkind_name(out, room, src, n);
        free(src);
        sane(out, room, said);
        for (int i = 0; i < said; i++)
            printf("%02x", (unsigned char)out[i]);
        printf("\n");
        fflush(stdout);
    }
    return 0;
}

int main(int argc, char **argv)
{
    if (argc < 2) {
        fprintf(stderr, "usage: %s <file> | --name <room>\n", argv[0]);
        return 2;
    }
    if (!strcmp(argv[1], "--name"))
        return names(argc > 2 ? atoi(argv[2]) : 32);

    static unsigned char buf[1 << 16];
    FILE *f = fopen(argv[1], "rb");
    if (!f) {
        perror(argv[1]);
        return 2;
    }
    size_t len = fread(buf, 1, sizeof(buf), f);
    fclose(f);

    unsigned char *ad = malloc(len ? len : 1);
    memcpy(ad, buf, len);

    struct bt_traits t;
    btkind_clear(&t);
    btkind_ad(&t, ad, (int)len);
    /* a class of device out of the first bytes, as an inquiry gives it */
    uint32_t cod = len >= 3 ? (uint32_t)(ad[0] | ad[1] << 8 | ad[2] << 16) : 0;
    const char *kind, *maker;
    btkind_of(&t, cod, &kind, &maker);
    btkind_of(&t, 0, &kind, &maker);
    static char out[256];
    for (int room = 0; room <= 64; room++) {
        btkind_of(&t, cod, &kind, &maker);
        sane(out, room, btkind_text(out, room, kind, maker, 0));
        sane(out, room, btkind_text(out, room, kind, maker, tr_long));
        sane(out, room, btkind_name(out, room, ad, (int)len));
    }
    free(ad);
    return 0;
}
