#ifndef THREADOS_A2DP_H
#define THREADOS_A2DP_H

#include <stdint.h>
#include "sbc.h"

/* A2DP's source: this machine's sound, to headphones
 *
 * On one ACL connection that is up and encrypted, two L2CAP channels
 * to AVDTP's PSM (25): signalling - which of the device's stream end
 * points is an SBC sink, what it takes, the configuration chosen from
 * that, open, start and suspend - and then transport, which carries
 * the sound as RTP packets of SBC frames (A2DP 1.3, AVDTP 1.3, L2CAP
 * in Core 5.4 vol 3 part A).
 *
 * Nothing here talks to hardware or sleeps: what arrives is handed in,
 * what is to go out leaves through 'send', and time is a number of
 * milliseconds passed in - so the whole conversation can be driven on
 * the host (tests/fuzz/a2dp_harness.c).
 */

#define A2DP_PSM            0x0019
#define A2DP_RATE           48000       /* what the sound calls hand over */
#define A2DP_RING           16384       /* frames waiting to be encoded */
#define A2DP_OUT_MAX        1000        /* the largest L2CAP payload sent */

enum {
    A2DP_IDLE,
    A2DP_SIG_CONNECT,       /* L2CAP: the signalling channel asked for */
    A2DP_SIG_CONFIG,
    A2DP_DISCOVER,          /* AVDTP: the device's stream end points */
    A2DP_CAPS,              /* what each audio sink takes */
    A2DP_SET_CONFIG,
    A2DP_OPEN,
    A2DP_MEDIA_CONNECT,     /* L2CAP: the transport channel */
    A2DP_MEDIA_CONFIG,
    A2DP_READY,             /* open, not playing */
    A2DP_STARTING,
    A2DP_STREAMING,
    A2DP_SUSPENDING,
    A2DP_FAILED,
};

#define A2DP_SEPS           8

struct l2chan {
    uint16_t local, remote;             /* CIDs */
    uint16_t mtu;                       /* the most we may send on it */
    int ours_ok;                        /* our configuration was taken */
    int theirs_ok;                      /* and we took theirs */
};

struct a2dp {
    int state;
    const char *why;                    /* A2DP_FAILED: in words */
    int err;                            /* and the device's error code */
    uint32_t deadline;                  /* ms: the answer waited for */

    /* An L2CAP payload for the device's channel 'cid'. 0 = sent */
    int (*send)(void *ctx, uint16_t cid, const uint8_t *p, int n);
    /* May an L2CAP frame of n bytes, header and all, go to the
       controller now (it has buffers for it) */
    int (*room)(void *ctx, int n);
    void *ctx;

    struct l2chan sig, media;
    uint8_t ident;                      /* L2CAP signalling */
    uint8_t asked_ident, asked_code;    /* our request waiting */
    uint8_t label;                      /* AVDTP transactions */
    uint8_t asked_signal;               /* our command waiting, or 0 */

    int nseps, sep_at;
    uint8_t seps[A2DP_SEPS];            /* audio sinks not in use: SEIDs */
    uint8_t seid;                       /* the one configured */
    uint8_t cfg[4];                     /* the SBC configuration, as sent */
    char text[48];                      /* and in words */

    struct sbc_enc enc;
    int per_packet;                     /* SBC frames in an RTP packet */

    /* Streaming */
    uint32_t t0;                        /* ms the clock counts from */
    uint64_t sent;                      /* samples since t0 */
    uint32_t last_sound;                /* ms: when sound was last queued */
    uint32_t held_until;                /* ms: the device paused it */
    uint16_t seq;
    uint32_t stamp;
    uint32_t packets;                   /* RTP packets sent, all told */
    uint32_t starved;                   /* samples of silence put in */
    volatile int drop;                  /* what is queued is thrown away */
    uint8_t out[A2DP_OUT_MAX];
    int16_t ring[A2DP_RING * 2];
    volatile uint32_t head, tail;       /* frames: written, taken */
};

void a2dp_init(struct a2dp *a,
               int (*send)(void *, uint16_t, const uint8_t *, int),
               int (*room)(void *, int), void *ctx);
/* The ACL connection is up and encrypted: start talking */
void a2dp_begin(struct a2dp *a, uint32_t now);
/* An L2CAP frame from the device: the channel it came on (ours) and
   its payload */
void a2dp_rx(struct a2dp *a, uint16_t cid, const uint8_t *p, int n,
             uint32_t now);
/* Timeouts, starting and suspending, and the sound that is due */
void a2dp_tick(struct a2dp *a, uint32_t now);

/* Sound in, 16-bit stereo at A2DP_RATE: how many frames were taken.
   One writer and one reader (a2dp_tick) may run at the same time. */
uint32_t a2dp_put(struct a2dp *a, const int16_t *pcm, uint32_t frames);
uint32_t a2dp_queued(const struct a2dp *a);
void a2dp_drop(struct a2dp *a);

/* Open, and so taking sound: ready, starting, playing or pausing */
int a2dp_ready(const struct a2dp *a);

#endif
