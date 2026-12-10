/* Putting the kernel's A2DP source through what headphones might say
 *
 * kernel/a2dp.c reads L2CAP signalling and AVDTP from whatever paired
 * with the machine: lengths, channel numbers, stream end points and
 * capabilities are all the device's to make up. The kernel's own
 * source is compiled here as it is (kstub/a2dp.c and kstub/sbc.c are
 * links to it), with the sanitizers watching.
 *
 * Two ways to run it:
 *
 *   a2dp_harness <file>    the file is what the device says: frames of
 *                          two bytes of channel, two of length and the
 *                          bytes, each handed in as received 7 ms after
 *                          the one before, with sound queued all along
 *                          so a stream that opens is played into
 *   a2dp_harness --dialog  a conversation on stdin and stdout, a line
 *                          each way - scripts/fuzz_parsers.py plays the
 *                          headphones with scripts/btsink.py:
 *                            in:  rx <cid> <hex>   a frame from them
 *                                 tick <ms>        the clock
 *                                 tone <frames> <left Hz> <right Hz>
 *                                 state            how far it got
 *                            out: send <cid> <hex> a frame to them
 *                                 state <n> <why>|<settings>
 *                                 ok               after each line in
 *
 * Usage: a2dp_harness <file> | --dialog
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>

#include "a2dp.h"

static struct a2dp a;
static int dialog;
static uint32_t now = 1000;
static int slots = 6;                   /* --dialog: the controller's buffers */

static int send_cb(void *ctx, uint16_t cid, const uint8_t *p, int n)
{
    (void)ctx;
    if (n < 0 || n > A2DP_OUT_MAX)
        abort();
    if (dialog) {
        printf("send %04x ", cid);
        for (int i = 0; i < n; i++)
            printf("%02x", p[i]);
        printf("\n");
    }
    return 0;
}

static int room_cb(void *ctx, int n)
{
    (void)ctx;
    (void)n;
    return slots > 0;
}

static void check(void)
{
    if (a.state < A2DP_IDLE || a.state > A2DP_FAILED || a.nseps < 0 ||
        a.nseps > A2DP_SEPS || a.sep_at < 0 || a.per_packet < 0 ||
        a.per_packet > 15 || a2dp_queued(&a) > A2DP_RING)
        abort();
    if (a.state == A2DP_FAILED && !a.why)
        abort();
}

/* A tone in each ear, for the stream to carry */
/* A triangle wave: its fundamental is what the listener looks for */
static int16_t triangle(uint64_t t, int hz)
{
    uint32_t phase = (uint32_t)(t * (uint32_t)hz * 65536 / A2DP_RATE % 65536);
    int v = (int)(phase < 32768 ? phase : 65536 - phase);   /* 0..32768 */
    return (int16_t)((v - 16384) * 16000 / 16384);
}

static void tone(uint32_t frames, int left, int right)
{
    static int16_t pcm[1024 * 2];
    static uint64_t t;
    while (frames) {
        uint32_t n = frames < 1024 ? frames : 1024;
        for (uint32_t i = 0; i < n; i++) {
            pcm[i * 2] = triangle(t + i, left);
            pcm[i * 2 + 1] = triangle(t + i, right);
        }
        uint32_t k = a2dp_put(&a, pcm, n);
        t += k;
        frames -= k;
        if (k < n)
            break;                      /* full: the rest is not taken */
    }
}

static int unhex(const char *s, uint8_t *out, int cap)
{
    int n = 0;
    while (s[0] && s[1] && n < cap) {
        unsigned v;
        if (sscanf(s, "%2x", &v) != 1)
            break;
        out[n++] = (uint8_t)v;
        s += 2;
    }
    return n;
}

static int run_dialog(void)
{
    static char line[8192];
    static uint8_t buf[4096];
    dialog = 1;
    a2dp_init(&a, send_cb, room_cb, (void *)0);
    a2dp_begin(&a, now);
    printf("ok\n");
    fflush(stdout);
    while (fgets(line, sizeof(line), stdin)) {
        unsigned cid, ms;
        int f, l, r;
        if (sscanf(line, "rx %x", &cid) == 1) {
            /* (kstub's string.h has no strchr: the stub stands in for
               the kernel's, which has none either) */
            const char *hex = line + 3;
            while (*hex && *hex != ' ')
                hex++;
            int n = *hex ? unhex(hex + 1, buf, sizeof(buf)) : 0;
            a2dp_rx(&a, (uint16_t)cid, buf, n, now);
        } else if (sscanf(line, "tick %u", &ms) == 1) {
            /* the clock moves on in steps, as the links thread's does */
            for (unsigned t = 0; t < ms; t += 10) {
                now += 10;
                a2dp_tick(&a, now);
            }
        } else if (sscanf(line, "tone %d %d %d", &f, &l, &r) == 3) {
            tone((uint32_t)f, l, r);
        } else if (!memcmp(line, "state", 5)) {
            printf("state %d %s\n", a.state,
                   a.state == A2DP_FAILED ? a.why
                   : a2dp_ready(&a) ? a.text : "-");
        }
        check();
        printf("ok\n");
        fflush(stdout);
    }
    return 0;
}

int main(int argc, char **argv)
{
    if (argc != 2) {
        fprintf(stderr, "usage: a2dp_harness <file> | --dialog\n");
        return 2;
    }
    if (!strcmp(argv[1], "--dialog"))
        return run_dialog();

    FILE *f = fopen(argv[1], "rb");
    if (!f)
        return 2;
    static uint8_t data[1 << 16];
    size_t len = fread(data, 1, sizeof(data), f);
    fclose(f);

    a2dp_init(&a, send_cb, room_cb, (void *)0);
    a2dp_begin(&a, now);
    for (size_t at = 0; at + 4 <= len;) {
        uint16_t cid = (uint16_t)(data[at] | (data[at + 1] << 8));
        size_t n = (size_t)(data[at + 2] | (data[at + 3] << 8));
        at += 4;
        if (n > len - at)
            n = len - at;
        /* a copy of exactly its length: anything read past it is a
           read past what the device sent */
        uint8_t *frame = malloc(n ? n : 1);
        memcpy(frame, data + at, n);
        a2dp_rx(&a, cid, frame, (int)n, now);
        free(frame);
        at += n;
        tone(700, 440, 1000);
        now += 7;
        a2dp_tick(&a, now);
        check();
    }
    for (int i = 0; i < 50; i++) {
        now += 10;
        a2dp_tick(&a, now);
        check();
    }
    return 0;
}
