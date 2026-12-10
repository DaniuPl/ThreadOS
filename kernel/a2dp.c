/* A2DP's source: L2CAP, AVDTP and RTP over one ACL connection
 *
 * The order a source sets a stream up in (AVDTP 1.3, 6.11 and A2DP
 * 1.3, 3.2): the signalling channel; DISCOVER, to learn the device's
 * stream end points; GET_CAPABILITIES of each audio sink until one
 * takes SBC; SET_CONFIGURATION with what was chosen from that; OPEN;
 * the transport channel; and then START whenever there is sound, and
 * SUSPEND when it has stopped for a while - a suspended stream lets
 * the headphones save their battery, and starting one again is a
 * single round trip.
 *
 * The device asks things of its own on the same channel: a pause
 * button sends SUSPEND, a delay report says how late it plays. Those
 * are answered as the source's side of the stream.
 *
 * Anything the device sends is read with its length checked first:
 * this is parsing what a radio heard.
 */

#include <stdint.h>
#include "include/a2dp.h"
#include "include/string.h"

/* L2CAP signalling (Core 5.4 vol 3 part A, 4) */
#define L2_REJECT       0x01
#define L2_CONN_REQ     0x02
#define L2_CONN_RSP     0x03
#define L2_CONF_REQ     0x04
#define L2_CONF_RSP     0x05
#define L2_DISC_REQ     0x06
#define L2_DISC_RSP     0x07
#define L2_ECHO_REQ     0x08
#define L2_ECHO_RSP     0x09
#define L2_INFO_REQ     0x0A
#define L2_INFO_RSP     0x0B

#define CID_SIGNAL      0x0001
#define CID_SIG_LOCAL   0x0040
#define CID_MEDIA_LOCAL 0x0041
#define OUR_MTU         672             /* what we take in: answers are short */
#define DEFAULT_MTU     672             /* theirs, when they do not say */

/* AVDTP (1.3, 8.4 - 8.19) */
#define AV_DISCOVER     0x01
#define AV_GET_CAPS     0x02
#define AV_SET_CONFIG   0x03
#define AV_GET_CONFIG   0x04
#define AV_RECONFIG     0x05
#define AV_OPEN         0x06
#define AV_START        0x07
#define AV_CLOSE        0x08
#define AV_SUSPEND      0x09
#define AV_ABORT        0x0A
#define AV_GET_ALL_CAPS 0x0C
#define AV_DELAY_REPORT 0x0D

#define MSG_COMMAND     0
#define MSG_GEN_REJECT  1
#define MSG_ACCEPT      2
#define MSG_REJECT      3

#define CAT_TRANSPORT   1
#define CAT_CODEC       7

#define ERR_BAD_ACP_SEID 0x12
#define ERR_SEP_IN_USE  0x13
#define ERR_BAD_STATE   0x31

#define OUR_SEID        1
#define ANSWER_MS       4000            /* for each answer waited for */
#define IDLE_MS         2500            /* quiet before the stream suspends */
#define LEAD_MS         40              /* sound sent ahead of the clock */
#define BEHIND_MS       200             /* further behind: skipped, not rushed */
#define HELD_MS         3000            /* the device paused it: let it be */
#define RTP_HEADER      13              /* RTP's twelve, and SBC's count */

static void fail(struct a2dp *a, const char *why, int err)
{
    if (a->state == A2DP_FAILED)
        return;
    a->state = A2DP_FAILED;
    a->why = why;
    a->err = err;
}

static void wait_for(struct a2dp *a, int state, uint32_t now)
{
    a->state = state;
    a->deadline = now + ANSWER_MS;
}

static void put16(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
}

static uint16_t get16(const uint8_t *p)
{
    return (uint16_t)(p[0] | (p[1] << 8));
}

/* --- L2CAP ------------------------------------------------------------ */

static void l2_send(struct a2dp *a, uint8_t code, uint8_t id,
                    const uint8_t *d, int n)
{
    uint8_t m[4 + 48];
    if (n > 48)
        return;
    m[0] = code;
    m[1] = id;
    put16(m + 2, (uint32_t)n);
    if (n)
        memcpy(m + 4, d, (uint32_t)n);
    a->send(a->ctx, CID_SIGNAL, m, 4 + n);
}

static uint8_t l2_ask(struct a2dp *a, uint8_t code)
{
    if (++a->ident == 0)
        a->ident = 1;
    a->asked_ident = a->ident;
    a->asked_code = code;
    return a->ident;
}

static void l2_connect(struct a2dp *a, struct l2chan *c, uint16_t local,
                       int state, uint32_t now)
{
    memset(c, 0, sizeof(*c));
    c->local = local;
    c->mtu = DEFAULT_MTU;
    uint8_t d[4];
    put16(d, A2DP_PSM);
    put16(d + 2, local);
    l2_send(a, L2_CONN_REQ, l2_ask(a, L2_CONN_REQ), d, 4);
    wait_for(a, state, now);
}

static struct l2chan *chan_of(struct a2dp *a, uint16_t local)
{
    if (local && local == a->sig.local)
        return &a->sig;
    if (local && local == a->media.local)
        return &a->media;
    return (struct l2chan *)0;
}

static void av_command(struct a2dp *a, uint8_t signal, const uint8_t *d,
                       int n, uint32_t now);

/* Both directions configured: the channel is open */
static void chan_open(struct a2dp *a, struct l2chan *c, uint32_t now)
{
    if (!c->ours_ok || !c->theirs_ok)
        return;
    if (c == &a->sig && a->state == A2DP_SIG_CONFIG) {
        a->nseps = 0;
        av_command(a, AV_DISCOVER, (const uint8_t *)0, 0, now);
        wait_for(a, A2DP_DISCOVER, now);
    } else if (c == &a->media && a->state == A2DP_MEDIA_CONFIG) {
        int fb = sbc_frame_bytes(&a->enc);
        int room = (c->mtu < A2DP_OUT_MAX ? c->mtu : A2DP_OUT_MAX) - RTP_HEADER;
        a->per_packet = room / fb;
        if (a->per_packet > 15)         /* the count has four bits */
            a->per_packet = 15;
        if (a->per_packet < 1) {
            fail(a, "its transport channel is too small for a frame", 0);
            return;
        }
        a->state = A2DP_READY;
    }
}

/* Their configuration request: the MTU is what we may send them; the
   other options are taken as they come, but for a retransmission mode
   - only basic mode is spoken here - and options not known, which are
   named back unless marked as hints */
static void l2_their_config(struct a2dp *a, uint8_t id, const uint8_t *d,
                            int n, uint32_t now)
{
    if (n < 4)
        return;
    struct l2chan *c = chan_of(a, get16(d));
    if (!c || !c->remote) {
        uint8_t r[6];
        put16(r, 0x0002);               /* invalid CID in request */
        put16(r + 2, get16(d));
        put16(r + 4, 0);
        l2_send(a, L2_REJECT, id, r, 6);
        return;
    }
    uint16_t flags = get16(d + 2);
    uint8_t r[48];
    int k = 6, result = 0;
    for (int i = 4; i + 2 <= n;) {
        int type = d[i], len = d[i + 1];
        if (i + 2 + len > n)
            break;
        const uint8_t *v = d + i + 2;
        switch (type & 0x7F) {
        case 0x01:                      /* MTU */
            if (len == 2 && get16(v) >= 48)
                c->mtu = get16(v);
            break;
        case 0x04:                      /* retransmission and flow control */
            if (len >= 1 && v[0] != 0 && result != 3 && k + 11 <= 48) {
                result = 1;             /* unacceptable: basic mode, please */
                r[k] = 0x04;
                r[k + 1] = 9;
                memset(r + k + 2, 0, 9);
                k += 11;
            }
            break;
        case 0x02: case 0x03: case 0x05: case 0x06: case 0x07:
            break;
        default:
            if (!(type & 0x80)) {
                if (result != 3)
                    k = 6;
                result = 3;             /* unknown options, named back */
                if (k + 2 + len <= 48) {
                    memcpy(r + k, d + i, (uint32_t)(2 + len));
                    k += 2 + len;
                }
            }
            break;
        }
        i += 2 + len;
    }
    if (result == 0 && (flags & 1)) {
        /* more of it to come: taken so far */
        put16(r, c->remote);
        put16(r + 2, 1);
        put16(r + 4, 0);
        l2_send(a, L2_CONF_RSP, id, r, 6);
        return;
    }
    put16(r, c->remote);
    put16(r + 2, 0);
    put16(r + 4, (uint32_t)result);
    l2_send(a, L2_CONF_RSP, id, r, result ? k : 6);
    if (result == 0) {
        c->theirs_ok = 1;
        chan_open(a, c, now);
    }
}

static void l2_command(struct a2dp *a, uint8_t code, uint8_t id,
                       const uint8_t *d, int n, uint32_t now)
{
    uint8_t r[8];
    struct l2chan *c;
    int ours = id == a->asked_ident && a->asked_code;

    switch (code) {
    case L2_CONN_REQ:
        /* The device's own channels are not taken: this side opens the
           ones it needs, and a device that tried first uses ours */
        if (n < 4)
            return;
        put16(r, 0);
        put16(r + 2, get16(d + 2));
        put16(r + 4, get16(d) == A2DP_PSM ? 0x0004 : 0x0002);
        put16(r + 6, 0);
        l2_send(a, L2_CONN_RSP, id, r, 8);
        return;
    case L2_CONN_RSP:
        if (n < 8 || !ours || a->asked_code != L2_CONN_REQ)
            return;
        c = chan_of(a, get16(d + 2));
        if (!c)
            return;
        if (get16(d + 4) == 1) {        /* pending: authorisation, say */
            a->deadline = now + ANSWER_MS;
            return;
        }
        a->asked_code = 0;
        if (get16(d + 4) != 0 || !get16(d)) {
            fail(a, "it refused the channel", get16(d + 4));
            return;
        }
        c->remote = get16(d);
        {
            uint8_t q[8];
            put16(q, c->remote);
            put16(q + 2, 0);
            q[4] = 0x01;                /* our MTU */
            q[5] = 2;
            put16(q + 6, OUR_MTU);
            l2_send(a, L2_CONF_REQ, l2_ask(a, L2_CONF_REQ), q, 8);
        }
        wait_for(a, c == &a->sig ? A2DP_SIG_CONFIG : A2DP_MEDIA_CONFIG, now);
        return;
    case L2_CONF_REQ:
        l2_their_config(a, id, d, n, now);
        return;
    case L2_CONF_RSP:
        if (n < 6 || !ours || a->asked_code != L2_CONF_REQ)
            return;
        c = chan_of(a, get16(d));
        if (!c)
            return;
        if (get16(d + 4) == 4) {        /* pending */
            a->deadline = now + ANSWER_MS;
            return;
        }
        a->asked_code = 0;
        if (get16(d + 4) != 0) {
            fail(a, "it would not take the channel's settings", get16(d + 4));
            return;
        }
        c->ours_ok = 1;
        chan_open(a, c, now);
        return;
    case L2_DISC_REQ:
        if (n < 4)
            return;
        memcpy(r, d, 4);
        l2_send(a, L2_DISC_RSP, id, r, 4);
        if (chan_of(a, get16(d)))
            fail(a, "it closed the channel", 0);
        return;
    case L2_ECHO_REQ:
        l2_send(a, L2_ECHO_RSP, id, (const uint8_t *)0, 0);
        return;
    case L2_INFO_REQ:
        if (n < 2)
            return;
        put16(r, get16(d));
        put16(r + 2, 0x0001);           /* not supported */
        l2_send(a, L2_INFO_RSP, id, r, 4);
        return;
    case L2_REJECT:
        if (ours)
            fail(a, "it did not understand us", n >= 2 ? get16(d) : 0);
        return;
    case L2_DISC_RSP:
    case L2_ECHO_RSP:
    case L2_INFO_RSP:
        return;
    default:
        put16(r, 0);                    /* command not understood */
        l2_send(a, L2_REJECT, id, r, 2);
        return;
    }
}

/* A signalling C-frame may carry several commands */
static void l2_signal(struct a2dp *a, const uint8_t *p, int n, uint32_t now)
{
    while (n >= 4) {
        int len = get16(p + 2);
        if (len > n - 4)
            return;
        l2_command(a, p[0], p[1], p + 4, len, now);
        p += 4 + len;
        n -= 4 + len;
    }
}

/* --- AVDTP ------------------------------------------------------------ */

static void av_send(struct a2dp *a, uint8_t label, uint8_t msg, uint8_t signal,
                    const uint8_t *d, int n)
{
    uint8_t m[2 + 16];
    if (n > 16 || !a->sig.remote)
        return;
    m[0] = (uint8_t)(label << 4 | msg);         /* a single packet */
    m[1] = signal;
    if (n)
        memcpy(m + 2, d, (uint32_t)n);
    a->send(a->ctx, a->sig.remote, m, 2 + n);
}

static void av_command(struct a2dp *a, uint8_t signal, const uint8_t *d,
                       int n, uint32_t now)
{
    a->label = (uint8_t)((a->label + 1) & 15);
    a->asked_signal = signal;
    a->deadline = now + ANSWER_MS;
    av_send(a, a->label, MSG_COMMAND, signal, d, n);
}

static void av_seid(struct a2dp *a, uint8_t signal, int state, uint32_t now)
{
    uint8_t s = (uint8_t)(a->seid << 2);
    av_command(a, signal, &s, 1, now);
    wait_for(a, state, now);
}

static void put_text(char *w, const char *s, int *at, int room)
{
    while (*s && *at < room - 1)
        w[(*at)++] = *s++;
    w[*at] = 0;
}

/* SBC as the sink takes it (A2DP 1.3, 4.3.2): 48 kHz - every sink
   must take it, and it is what the sound calls hand over; stereo
   before joint, joint before two channels, one channel last (both
   mixed down to it); the most blocks; eight subbands; loudness; and
   the bitpool A2DP calls high quality, inside the sink's range */
static int choose(struct a2dp *a, const uint8_t *c)
{
    static const uint8_t mode_bits[4] = { 0x02, 0x01, 0x04, 0x08 };
    static const int modes[4] = { SBC_STEREO, SBC_JOINT, SBC_DUAL, SBC_MONO };
    static const char *mode_names[4] = { "stereo", "joint stereo",
                                         "dual channel", "mono" };
    static const uint8_t block_bits[4] = { 0x10, 0x20, 0x40, 0x80 };
    static const int blocks[4] = { 16, 12, 8, 4 };

    if (!(c[0] & 0x10)) {
        a->why = "it does not take 48 kHz sound";
        return -1;
    }
    if (!(c[1] & 0x04)) {
        a->why = "it takes only four subbands";
        return -1;
    }
    int m = 0, b = 0;
    while (m < 4 && !(c[0] & mode_bits[m]))
        m++;
    while (b < 4 && !(c[1] & block_bits[b]))
        b++;
    if (m == 4 || b == 4) {
        a->why = "its SBC capabilities are empty";
        return -1;
    }
    int alloc = (c[1] & 0x01) ? SBC_LOUDNESS : SBC_SNR;
    if (!(c[1] & 0x03)) {
        a->why = "its SBC capabilities are empty";
        return -1;
    }
    int lo = c[2] < 2 ? 2 : c[2];
    int pool = modes[m] == SBC_STEREO || modes[m] == SBC_JOINT ? 51 : 29;
    if (pool > c[3])
        pool = c[3];
    if (pool < lo || sbc_enc_init(&a->enc, SBC_FREQ_48000, blocks[b],
                                  modes[m], alloc, pool) < 0) {
        a->why = "its bitpool range is one SBC cannot use";
        return -1;
    }
    a->cfg[0] = (uint8_t)(0x10 | mode_bits[m]);
    a->cfg[1] = (uint8_t)(block_bits[b] | 0x04 |
                          (alloc == SBC_LOUDNESS ? 0x01 : 0x02));
    a->cfg[2] = (uint8_t)lo;
    a->cfg[3] = (uint8_t)pool;

    int at = 0;
    char num[4];
    a->text[0] = 0;
    put_text(a->text, "SBC, 48 kHz, ", &at, sizeof(a->text));
    put_text(a->text, mode_names[m], &at, sizeof(a->text));
    put_text(a->text, ", bitpool ", &at, sizeof(a->text));
    num[0] = (char)('0' + pool / 100);
    num[1] = (char)('0' + pool / 10 % 10);
    num[2] = (char)('0' + pool % 10);
    num[3] = 0;
    put_text(a->text, num + (pool < 10 ? 2 : pool < 100 ? 1 : 0), &at,
             sizeof(a->text));
    return 0;
}

static void ask_caps(struct a2dp *a, uint32_t now)
{
    uint8_t s = (uint8_t)(a->seps[a->sep_at] << 2);
    av_command(a, AV_GET_CAPS, &s, 1, now);
    wait_for(a, A2DP_CAPS, now);
}

static void got_caps(struct a2dp *a, const uint8_t *d, int n, uint32_t now)
{
    int transport = 0;
    const uint8_t *sbc = (const uint8_t *)0;
    for (int i = 0; i + 2 <= n;) {
        int cat = d[i], len = d[i + 1];
        if (i + 2 + len > n)
            break;
        if (cat == CAT_TRANSPORT)
            transport = 1;
        else if (cat == CAT_CODEC && len >= 6 && (d[i + 2] >> 4) == 0 &&
                 d[i + 3] == 0)
            sbc = d + i + 4;
        i += 2 + len;
    }
    if (transport && sbc && choose(a, sbc) == 0) {
        a->seid = a->seps[a->sep_at];
        uint8_t q[12] = { (uint8_t)(a->seid << 2), OUR_SEID << 2,
                          CAT_TRANSPORT, 0, CAT_CODEC, 6, 0x00, 0x00,
                          a->cfg[0], a->cfg[1], a->cfg[2], a->cfg[3] };
        av_command(a, AV_SET_CONFIG, q, 12, now);
        wait_for(a, A2DP_SET_CONFIG, now);
        return;
    }
    if (++a->sep_at < a->nseps) {
        ask_caps(a, now);
        return;
    }
    fail(a, a->why ? a->why : "it takes no SBC sound", 0);
}

/* An answer to our command, accepted */
static void av_accepted(struct a2dp *a, uint8_t signal, const uint8_t *d,
                        int n, uint32_t now)
{
    switch (signal) {
    case AV_DISCOVER:
        if (a->state != A2DP_DISCOVER)
            return;
        for (int i = 0; i + 1 < n && a->nseps < A2DP_SEPS; i += 2) {
            int seid = d[i] >> 2, in_use = (d[i] >> 1) & 1;
            int media = d[i + 1] >> 4, sink = (d[i + 1] >> 3) & 1;
            if (seid && !in_use && media == 0 && sink)
                a->seps[a->nseps++] = (uint8_t)seid;
        }
        if (!a->nseps) {
            fail(a, "it has no sound sink free", 0);
            return;
        }
        a->sep_at = 0;
        a->why = (const char *)0;
        ask_caps(a, now);
        return;
    case AV_GET_CAPS:
        if (a->state == A2DP_CAPS)
            got_caps(a, d, n, now);
        return;
    case AV_SET_CONFIG:
        if (a->state == A2DP_SET_CONFIG)
            av_seid(a, AV_OPEN, A2DP_OPEN, now);
        return;
    case AV_OPEN:
        if (a->state == A2DP_OPEN)
            l2_connect(a, &a->media, CID_MEDIA_LOCAL, A2DP_MEDIA_CONNECT, now);
        return;
    case AV_START:
        if (a->state == A2DP_STARTING) {
            a->state = A2DP_STREAMING;
            a->t0 = now;
            a->sent = 0;
            a->last_sound = now;
        }
        return;
    case AV_SUSPEND:
        if (a->state == A2DP_SUSPENDING)
            a->state = A2DP_READY;
        return;
    }
}

/* What the source offers when asked: SBC at 48 kHz in every way */
static const uint8_t our_caps[10] = { CAT_TRANSPORT, 0, CAT_CODEC, 6, 0x00,
                                      0x00, 0x1F, 0xF7, 2, 53 };

/* A command of the device's own */
static void av_asked(struct a2dp *a, uint8_t label, uint8_t signal,
                     const uint8_t *d, int n, uint32_t now)
{
    uint8_t r[16];
    int configured = a->state >= A2DP_OPEN && a->state != A2DP_FAILED;
    int open = a->state >= A2DP_READY && a->state <= A2DP_SUSPENDING;
    int ours = n >= 1 && (d[0] >> 2) == OUR_SEID;

    switch (signal) {
    case AV_DISCOVER:
        r[0] = (uint8_t)(OUR_SEID << 2 | (configured ? 2 : 0));
        r[1] = 0x00;                    /* audio, a source */
        av_send(a, label, MSG_ACCEPT, signal, r, 2);
        return;
    case AV_GET_CAPS:
    case AV_GET_ALL_CAPS:
        if (!ours) {
            r[0] = ERR_BAD_ACP_SEID;
            av_send(a, label, MSG_REJECT, signal, r, 1);
            return;
        }
        av_send(a, label, MSG_ACCEPT, signal, our_caps, sizeof(our_caps));
        return;
    case AV_GET_CONFIG:
        if (!ours || !configured) {
            r[0] = ours ? ERR_BAD_STATE : ERR_BAD_ACP_SEID;
            av_send(a, label, MSG_REJECT, signal, r, 1);
            return;
        }
        memcpy(r, our_caps, 6);
        memcpy(r + 6, a->cfg, 4);
        av_send(a, label, MSG_ACCEPT, signal, r, 10);
        return;
    case AV_SET_CONFIG:
    case AV_RECONFIG:
        /* configured from this side only */
        r[0] = 0;
        r[1] = ERR_SEP_IN_USE;
        av_send(a, label, MSG_REJECT, signal, r, 2);
        return;
    case AV_START:
        if (!ours || !open) {
            r[0] = n >= 1 ? d[0] : 0;
            r[1] = ours ? ERR_BAD_STATE : ERR_BAD_ACP_SEID;
            av_send(a, label, MSG_REJECT, signal, r, 2);
            return;
        }
        av_send(a, label, MSG_ACCEPT, signal, (const uint8_t *)0, 0);
        if (a->state != A2DP_STREAMING) {
            a->state = A2DP_STREAMING;
            a->asked_signal = 0;        /* a START or SUSPEND of ours crossed */
            a->t0 = now;
            a->sent = 0;
            a->last_sound = now;
        }
        return;
    case AV_SUSPEND:
        if (!ours || !open) {
            r[0] = n >= 1 ? d[0] : 0;
            r[1] = ours ? ERR_BAD_STATE : ERR_BAD_ACP_SEID;
            av_send(a, label, MSG_REJECT, signal, r, 2);
            return;
        }
        av_send(a, label, MSG_ACCEPT, signal, (const uint8_t *)0, 0);
        a->state = A2DP_READY;
        a->asked_signal = 0;
        a->held_until = now + HELD_MS;
        return;
    case AV_OPEN:
        r[0] = ERR_BAD_STATE;
        av_send(a, label, MSG_REJECT, signal, r, 1);
        return;
    case AV_CLOSE:
    case AV_ABORT:
        av_send(a, label, MSG_ACCEPT, signal, (const uint8_t *)0, 0);
        fail(a, signal == AV_CLOSE ? "it closed the stream"
                                   : "it abandoned the stream", 0);
        return;
    case AV_DELAY_REPORT:
        av_send(a, label, MSG_ACCEPT, signal, (const uint8_t *)0, 0);
        return;
    default:
        /* not a signal answered here (security control, or one from
           after AVDTP 1.3) */
        av_send(a, label, MSG_GEN_REJECT, signal, (const uint8_t *)0, 0);
        return;
    }
}

static void av_rx(struct a2dp *a, const uint8_t *p, int n, uint32_t now)
{
    if (n < 2)
        return;
    uint8_t label = (uint8_t)(p[0] >> 4);
    int type = (p[0] >> 2) & 3, msg = p[0] & 3;
    uint8_t signal = (uint8_t)(p[1] & 0x3F);
    /* A message in pieces: none of ours is that long, and none of the
       answers we wait for */
    if (type != 0)
        return;
    if (msg == MSG_COMMAND) {
        av_asked(a, label, signal, p + 2, n - 2, now);
        return;
    }
    if (!a->asked_signal || label != a->label || signal != a->asked_signal)
        return;
    a->asked_signal = 0;
    if (msg == MSG_ACCEPT) {
        av_accepted(a, signal, p + 2, n - 2, now);
        return;
    }
    /* Refused: the error code is the last byte of a reject */
    int err = msg == MSG_REJECT && n > 2 ? p[n - 1] : 0;
    if (signal == AV_GET_CAPS && a->state == A2DP_CAPS &&
        a->sep_at + 1 < a->nseps) {
        a->sep_at++;
        ask_caps(a, now);
        return;
    }
    fail(a, signal == AV_SET_CONFIG ? "it refused the configuration"
            : signal == AV_START ? "it would not start the stream"
            : "it refused a step of setting the stream up", err);
}

/* --- the sound -------------------------------------------------------- */

uint32_t a2dp_queued(const struct a2dp *a)
{
    return __atomic_load_n(&a->head, __ATOMIC_ACQUIRE) - a->tail;
}

uint32_t a2dp_put(struct a2dp *a, const int16_t *pcm, uint32_t frames)
{
    uint32_t head = a->head;
    uint32_t free = A2DP_RING - (head - __atomic_load_n(&a->tail,
                                                        __ATOMIC_ACQUIRE));
    if (frames > free)
        frames = free;
    for (uint32_t i = 0; i < frames; i++) {
        uint32_t at = (head + i) % A2DP_RING;
        a->ring[at * 2] = pcm[i * 2];
        a->ring[at * 2 + 1] = pcm[i * 2 + 1];
    }
    __atomic_store_n(&a->head, head + frames, __ATOMIC_RELEASE);
    return frames;
}

void a2dp_drop(struct a2dp *a)
{
    a->drop = 1;
}

/* One frame's samples from the ring, silence where it ran short */
static void take(struct a2dp *a, int16_t *pcm, int samples, uint32_t now)
{
    uint32_t have = a2dp_queued(a), tail = a->tail;
    int n = have < (uint32_t)samples ? (int)have : samples;
    int mono = a->enc.mode == SBC_MONO;
    for (int i = 0; i < samples; i++) {
        int16_t l = 0, r = 0;
        if (i < n) {
            uint32_t at = (tail + (uint32_t)i) % A2DP_RING;
            l = a->ring[at * 2];
            r = a->ring[at * 2 + 1];
        }
        if (mono) {
            pcm[i] = (int16_t)((l + r) / 2);
        } else {
            pcm[i * 2] = l;
            pcm[i * 2 + 1] = r;
        }
    }
    __atomic_store_n(&a->tail, tail + (uint32_t)n, __ATOMIC_RELEASE);
    if (n)
        a->last_sound = now;
    a->starved += (uint32_t)(samples - n);
}

static void put32be(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v >> 24);
    p[1] = (uint8_t)(v >> 16);
    p[2] = (uint8_t)(v >> 8);
    p[3] = (uint8_t)v;
}

/* RTP packets of SBC frames (A2DP 1.3, 4.3.4), sent as the clock says
   they are due and a little ahead, so the sink always has some; never
   more than the controller has buffers for */
static void stream(struct a2dp *a, uint32_t now)
{
    int spf = sbc_frame_samples(&a->enc);
    int fb = sbc_frame_bytes(&a->enc);
    uint32_t spp = (uint32_t)(a->per_packet * spf);
    uint64_t due = (uint64_t)(now - a->t0) * A2DP_RATE / 1000 +
                   LEAD_MS * A2DP_RATE / 1000;
    if (due > a->sent + BEHIND_MS * A2DP_RATE / 1000) {
        /* the controller had no room for a while: what was missed is
           missed, and the timestamps say so */
        uint64_t skip = due - a->sent - LEAD_MS * A2DP_RATE / 1000;
        a->stamp += (uint32_t)skip;
        a->sent += skip;
    }
    static int16_t pcm[16 * SBC_SUBBANDS * 2];
    for (int k = 0; k < 4 && a->sent < due; k++) {
        int bytes = RTP_HEADER + a->per_packet * fb;
        if (!a->room(a->ctx, 4 + bytes))
            return;
        uint8_t *o = a->out;
        o[0] = 0x80;                    /* version 2 */
        o[1] = 96;                      /* a dynamic payload type */
        o[2] = (uint8_t)(a->seq >> 8);
        o[3] = (uint8_t)a->seq;
        put32be(o + 4, a->stamp);
        put32be(o + 8, 1);              /* the source */
        o[12] = (uint8_t)a->per_packet;
        for (int f = 0; f < a->per_packet; f++) {
            take(a, pcm, spf, now);
            sbc_encode(&a->enc, pcm, o + RTP_HEADER + f * fb);
        }
        a->send(a->ctx, a->media.remote, o, bytes);
        a->seq++;
        a->stamp += spp;
        a->sent += spp;
        a->packets++;
    }
}

/* --- the outside ------------------------------------------------------ */

void a2dp_init(struct a2dp *a,
               int (*send)(void *, uint16_t, const uint8_t *, int),
               int (*room)(void *, int), void *ctx)
{
    memset(a, 0, sizeof(*a));
    a->send = send;
    a->room = room;
    a->ctx = ctx;
}

void a2dp_begin(struct a2dp *a, uint32_t now)
{
    if (a->state != A2DP_IDLE)
        return;
    l2_connect(a, &a->sig, CID_SIG_LOCAL, A2DP_SIG_CONNECT, now);
}

void a2dp_rx(struct a2dp *a, uint16_t cid, const uint8_t *p, int n,
             uint32_t now)
{
    if (n <= 0)
        return;
    if (cid == CID_SIGNAL)
        l2_signal(a, p, n, now);
    else if (cid == a->sig.local && a->sig.remote)
        av_rx(a, p, n, now);
    /* the transport channel carries nothing back */
}

int a2dp_ready(const struct a2dp *a)
{
    return a->state >= A2DP_READY && a->state <= A2DP_SUSPENDING;
}

void a2dp_tick(struct a2dp *a, uint32_t now)
{
    if (a->drop) {
        __atomic_store_n(&a->tail, __atomic_load_n(&a->head, __ATOMIC_ACQUIRE),
                         __ATOMIC_RELEASE);
        a->drop = 0;
    }
    int waiting = (a->state > A2DP_IDLE && a->state < A2DP_READY) ||
                  a->state == A2DP_STARTING || a->state == A2DP_SUSPENDING;
    if (waiting && (int32_t)(now - a->deadline) > 0) {
        fail(a, "it stopped answering", 0);
        return;
    }
    uint32_t queued = a2dp_queued(a);
    if (queued)
        a->last_sound = now;
    if (a->state == A2DP_READY && queued &&
        (int32_t)(now - a->held_until) >= 0) {
        av_seid(a, AV_START, A2DP_STARTING, now);
    } else if (a->state == A2DP_STREAMING) {
        stream(a, now);
        if (!a2dp_queued(a) && now - a->last_sound > IDLE_MS)
            av_seid(a, AV_SUSPEND, A2DP_SUSPENDING, now);
    }
}
