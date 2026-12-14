/* Putting the kernel's GATT client (HID over GATT) through what a
 * device might answer
 *
 * A Bluetooth keyboard answers every question kernel/gatt.c asks it,
 * and the answers are the device's: lengths, handles, ranges that go
 * backwards or never end. The kernel's own source is compiled here as
 * it is (kstub/gatt.c is a link to it), with the sanitizers watching.
 *
 * Two ways to run it:
 *
 *   gatt_harness <file>    the file is the device's answers, each two
 *                          bytes of length (little-endian) and the
 *                          bytes; each is fed to the client in turn,
 *                          as though it answered the last question
 *   gatt_harness --dialog  the questions go out on stdout and the
 *                          answers come in on stdin, a line of hex
 *                          each - scripts/fuzz_parsers.py answers them
 *                          from scripts/btadapter.py's GATT server -
 *                          and what the client found is printed at the
 *                          end, to be compared with that server's
 *                          database
 *   gatt_harness --name    the same for the other client in gatt.c,
 *                          the one that reads a device's name (GAP's
 *                          Device Name), which prints the name's bytes
 *
 * A file is fed to both clients, one after the other.
 *
 * Usage: gatt_harness <file> | --dialog | --name
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "gatt.h"
#include "hid.h"

static struct gatt_hid g;

static void check(void)
{
    if (g.nsvc < 0 || g.nsvc > GATT_SERVICES || g.nch < 0 ||
        g.nch > GATT_CHARS || g.nrep < 0 || g.nrep > GATT_REPORTS)
        abort();
    for (int i = 0; i < g.nsvc; i++)
        if (g.svc[i].map_len < 0 || g.svc[i].map_len > GATT_MAP_MAX ||
            g.svc[i].end < g.svc[i].start)
            abort();
    for (int i = 0; i < g.nrep; i++)
        if (g.rep[i].service >= g.nsvc)
            abort();
}

static void found(int rc)
{
    printf("done %d %d\n", rc, g.error);
    for (int i = 0; i < g.nsvc; i++) {
        printf("service %d %d map ", g.svc[i].start, g.svc[i].end);
        for (int k = 0; k < g.svc[i].map_len; k++)
            printf("%02x", g.svc[i].map[k]);
        printf("\n");
    }
    for (int i = 0; i < g.nrep; i++)
        printf("report %d cccd %d ref %d id %d type %d on %d service %d\n",
               g.rep[i].value, g.rep[i].cccd, g.rep[i].ref, g.rep[i].id,
               g.rep[i].type, g.rep[i].on, g.rep[i].service);
}

static struct gatt_name gn;

static void check_name(void)
{
    if (gn.len < 0 || gn.len > GATT_NAME_MAX)
        abort();
}

static int dialog(int name)
{
    uint8_t q[GATT_REQ_MAX];
    int n = name ? gatt_name_begin(&gn, q) : gatt_hid_begin(&g, q);
    static char line[4096];
    static uint8_t rsp[2048];
    for (int round = 0; n > 0 && round < 10000; round++) {
        for (int i = 0; i < n; i++)
            printf("%02x", q[i]);
        printf("\n");
        fflush(stdout);
        if (!fgets(line, sizeof(line), stdin))
            return 1;
        int len = 0;
        for (char *p = line; p[0] && p[1] && p[0] != '\n' &&
             len < (int)sizeof(rsp); p += 2) {
            unsigned v;
            if (sscanf(p, "%2x", &v) != 1)
                break;
            rsp[len++] = (uint8_t)v;
        }
        if (name) {
            n = gatt_name_next(&gn, rsp, len, q);
            check_name();
            continue;
        }
        n = gatt_hid_next(&g, rsp, len, q);
        check();
    }
    if (name) {
        printf("done %d %d name ", n, gn.error);
        for (int i = 0; i < gn.len; i++)
            printf("%02x", gn.name[i]);
        printf("\n");
        return 0;
    }
    found(n);
    return 0;
}

int main(int argc, char **argv)
{
    if (argc < 2) {
        fprintf(stderr, "usage: %s <file> | --dialog\n", argv[0]);
        return 2;
    }
    if (!strcmp(argv[1], "--dialog"))
        return dialog(0);
    if (!strcmp(argv[1], "--name"))
        return dialog(1);

    static unsigned char in[1 << 16];
    FILE *f = fopen(argv[1], "rb");
    if (!f) {
        perror(argv[1]);
        return 2;
    }
    size_t len = fread(in, 1, sizeof(in), f);
    fclose(f);

    uint8_t q[GATT_REQ_MAX], out[8];
    int rc = gatt_hid_begin(&g, q);
    for (size_t at = 0; at + 2 <= len && rc > 0;) {
        size_t n = in[at] | (size_t)in[at + 1] << 8;
        at += 2;
        if (n > len - at)
            n = len - at;
        /* An answer of exactly its length: a read past it is a read
           past an allocation */
        unsigned char *r = malloc(n ? n : 1);
        memcpy(r, in + at, n);
        if (gatt_answer(r, (int)n, out) > 5)
            abort();
        if (n >= 3)
            gatt_hid_report_of(&g, (uint16_t)(r[1] | r[2] << 8));
        rc = gatt_hid_next(&g, r, (int)n, q);
        free(r);
        check();
        if (rc > GATT_REQ_MAX)
            abort();
        at += n;
    }
    /* What it found goes where the kernel sends it: the report maps
       into the HID parser */
    for (int i = 0; i < g.nsvc; i++) {
        static struct hid_map m;
        hid_parse(g.svc[i].map, g.svc[i].map_len, &m);
    }
    gatt_hid_inputs(&g);

    /* The same answers to the name's client */
    rc = gatt_name_begin(&gn, q);
    for (size_t at = 0; at + 2 <= len && rc > 0;) {
        size_t n = in[at] | (size_t)in[at + 1] << 8;
        at += 2;
        if (n > len - at)
            n = len - at;
        unsigned char *r = malloc(n ? n : 1);
        memcpy(r, in + at, n);
        rc = gatt_name_next(&gn, r, (int)n, q);
        free(r);
        check_name();
        if (rc > GATT_REQ_MAX)
            abort();
        at += n;
    }
    return 0;
}
