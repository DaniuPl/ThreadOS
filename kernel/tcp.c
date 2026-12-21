/* TCP
 *
 * Both sides of a connection: the active open (client: SYN -> SYN|ACK ->
 * ACK) and the passive one (server: listening, a queue of established
 * connections), data both ways with acknowledgements and retransmission,
 * and closing through FIN.
 *
 * It began as a toy: one segment in flight at a time, an 8 KiB window,
 * no options in its SYN - so a server sent it 536-byte pieces - and
 * every segment that came after a lost one thrown away. Eight kilobytes
 * per round trip is 100 KB/s from a server 80 ms away, and a video page
 * that wants megabytes sat on its spinner. What it does now:
 *  - the SYN offers MSS, window scaling and SACK: full-size segments,
 *    and windows past 64 KiB;
 *  - a connection's receive buffer grows to 256 KiB of whole pages from
 *    the frame allocator (the kernel heap is a few megabytes, and every
 *    window's pixels live there too);
 *  - a segment that arrives after a hole is kept where it belongs in
 *    that buffer and reported in SACK blocks, so the sender repeats the
 *    lost segment, not everything after it;
 *  - a send copies into a buffer and returns: segments go out as far as
 *    the peer's window and a congestion window (slow start, congestion
 *    avoidance, fast retransmit and NewReno recovery) allow, and the
 *    retransmission timeout follows the measured round trip;
 *  - close() returns at once, and the rest of the data and the FIN go
 *    out after it, as they do everywhere else.
 * Still missing: TIME_WAIT, timestamps, and acting on the SACK blocks a
 * peer sends us. We permit them all the same: a sender that ignores
 * them is still a correct one, and without our permission a Linux peer
 * would not take ours.
 *
 * The state is changed by two worlds: the card's interrupt (tcp_input)
 * and threads making syscalls - so every access to the connection
 * table happens with interrupts disabled (and under the PC's big kernel
 * lock, or ARM64's network lock in kernelarm64/netglue.c). The timers -
 * retransmission, delayed ACKs, window probes, connections finishing
 * after close() - are the 'tcpd' thread's.
 */

#include "include/tcp.h"
#include "include/net.h"
#include "include/task.h"
#include "include/pit.h"
#include "include/printk.h"
#include "include/string.h"
#include "include/io.h"
#include "include/random.h"
#include "include/heap.h"
#include "include/pmm.h"

/* Every connection of every program - a web page opens several at once,
   and a listener's half-open ones (at most ACCEPT_QUEUE) take room too;
   six was a page and a half. */
#define TCP_CONNS     32
#define ACCEPT_QUEUE  4
#define MSS           1460      /* ours: what fits an Ethernet frame */
#define MSS_DEFAULT   536       /* the peer's, when its SYN does not say */

/* Buffers. A connection starts with a few pages inside its table entry -
   enough for a handshake, and all it keeps when memory is short - and
   takes whole frames once a thread is there to ask for them: the PC's
   allocator may have to page something out first, which an interrupt
   cannot wait for. 256 KiB of window keeps 3 MB/s coming from a server
   80 ms away. */
#define RING_PAGES    64
#define RX_PAGES      64        /* 256 KiB */
#define TX_PAGES      16        /* 64 KiB */
#define RX_INLINE     2
#define TX_INLINE     1
#define FRAMES_SPARE  4096      /* 16 MiB the network leaves to everything else */
#define RCV_WSCALE    3         /* 65535 << 3 covers the 256 KiB */
#define OOO_MAX       8         /* runs of data held past a hole */

#define FIN 0x01
#define SYN 0x02
#define RST 0x04
#define PSH 0x08
#define ACK 0x10

/* Times in milliseconds; pit_ticks() counts hundredths of a second */
#define TICK_MS       10
#define SYN_RTO_MS    500       /* a SYN is repeated as it always was: */
#define SYN_RETRIES   8         /* twice a second, eight times */
#define RTO_INIT_MS   1000      /* RFC 6298, before the first sample */
#define RTO_MIN_MS    200
#define RTO_MAX_MS    4000
#define RETRANS_MAX   10        /* timeouts in a row before the connection dies */
#define TCPD_MS       20        /* the timer thread's beat - and the longest
                                   an ACK is held back for a second segment */
#define TCPD_IDLE_MS  100       /* and with no connection to look after */
#define PERSIST_MAX_MS 5000     /* the slowest a closed window is asked about */
#define FIN_WAIT_MS   2000      /* how long a closed connection waits for the peer's FIN */
#define ORPHAN_MS     20000     /* and how long it may take to finish at all */
#define PORT_MIN      49152

#define ORPHAN        (-2)      /* the owner of a connection closed by its program */

enum tcp_state {
    TCP_CLOSED = 0,
    TCP_LISTEN,
    TCP_SYN_SENT,
    TCP_SYN_RECEIVED,
    TCP_ESTABLISHED,
    TCP_FIN_WAIT,
    TCP_CLOSE_WAIT,
    TCP_LAST_ACK,
};

static const char *state_name[] = {
    "CLOSED", "LISTEN", "SYN-SENT", "SYN-RECEIVED",
    "ESTABLISHED", "FIN-WAIT", "CLOSE-WAIT", "LAST-ACK",
};

/* A ring of bytes over pages that need not be adjacent */
struct ring {
    uint8_t *pg[RING_PAGES];
    uint32_t size;              /* bytes: whole pages */
    uint32_t head;              /* where the first byte is */
    uint32_t len;               /* bytes held from there */
    uint16_t pages;
    uint8_t own;                /* the pages are frames, to be given back */
};

struct tcp_conn {
    int used;
    int owner;                  /* the owner's pid, -1 = the kernel, ORPHAN */
    enum tcp_state state;
    int error;                  /* 1 = RST or retransmissions exhausted */

    uint32_t remote_ip;
    uint16_t remote_port, local_port;
    uint8_t remote_mac[6];

    /* Receiving. rx holds rx.len bytes in order, the ones before
       rcv_nxt; the room after them is the window, and a run that came
       after a hole already lies in it where it belongs. */
    uint32_t rcv_nxt;           /* what we expect from the other side */
    struct ring rx;
    uint32_t ooo[OOO_MAX][2];   /* those runs, [start, end), the latest first */
    int nooo;
    uint32_t adv_edge;          /* rcv_nxt + the window, as last offered */
    uint8_t rcv_wscale;         /* what our windows are shifted by */
    uint8_t ws_ok, sack_ok;     /* the peer offered window scaling, SACK */
    int fin_received;
    int fin_ahead;              /* a FIN came after a hole, at fin_ahead_seq */
    uint32_t fin_ahead_seq;
    int ack_owed;               /* in-order segments not acknowledged yet */

    /* Sending. tx holds the bytes from snd_una on: first the ones sent
       and not acknowledged, then the ones not sent yet. */
    uint32_t snd_una;           /* the oldest unacknowledged number */
    uint32_t snd_nxt;           /* the next to send (goes back after a timeout) */
    uint32_t snd_max;           /* the highest ever sent */
    struct ring tx;
    uint32_t snd_wnd;           /* the peer's window, in bytes */
    uint8_t snd_wscale;
    uint16_t mss;               /* the largest segment we send */
    int fin_queued;             /* close(): a FIN follows the data, at fin_seq */
    uint32_t fin_seq;

    uint32_t cwnd, ssthresh;    /* congestion control, bytes */
    int dupacks;
    int recovering;             /* fast recovery until snd_una passes recover */
    uint32_t recover;

    int have_rtt;
    uint32_t srtt, rttvar, rto; /* ms */
    int rtt_timing;             /* one segment at a time is timed (Karn) */
    uint32_t rtt_seq, rtt_tick;
    int timer_on;               /* the retransmission timer */
    uint32_t timer_due;
    int retries;
    uint32_t persist_due, persist_ms;

    uint8_t pending_flags;      /* a SYN awaiting acknowledgement */
    uint32_t last_send;         /* the tick the SYN last went out */

    int listener;               /* for connections from a listener: the socket id */
    int accepted;               /* has it been taken by tcp_accept */
    uint32_t closed_tick;       /* when the program closed it */
    uint32_t fin_acked_tick;    /* when our FIN was acknowledged (0 = not yet) */

    uint8_t rx_mem[RX_INLINE * PAGE_SIZE];
    uint8_t tx_mem[TX_INLINE * PAGE_SIZE];
};

static struct tcp_conn conns[TCP_CONNS];
static uint16_t next_port = PORT_MIN;

/* --- helpers ------------------------------------------------------- */

static void put16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)(v >> 8);
    p[1] = (uint8_t)v;
}

static uint16_t get16(const uint8_t *p)
{
    return (uint16_t)((p[0] << 8) | p[1]);
}

static void put32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v >> 24);
    p[1] = (uint8_t)(v >> 16);
    p[2] = (uint8_t)(v >> 8);
    p[3] = (uint8_t)v;
}

static uint32_t get32(const uint8_t *p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}

/* Comparing sequence numbers in a way that survives counter wraparound */
static int seq_lt(uint32_t a, uint32_t b)
{
    return (int32_t)(a - b) < 0;
}

static int seq_le(uint32_t a, uint32_t b)
{
    return (int32_t)(a - b) <= 0;
}

static uint32_t ms_ticks(uint32_t ms)
{
    return (ms + TICK_MS - 1) / TICK_MS;
}

static int tick_due(uint32_t due)
{
    return (int32_t)(pit_ticks() - due) >= 0;
}

/* --- rings ---------------------------------------------------------- */

static void ring_inline(struct ring *r, uint8_t *mem, int pages)
{
    for (int i = 0; i < pages; i++)
        r->pg[i] = mem + i * PAGE_SIZE;
    r->pages = (uint16_t)pages;
    r->size = (uint32_t)pages * PAGE_SIZE;
    r->head = r->len = 0;
    r->own = 0;
}

/* Copies n bytes in at 'off' bytes past the first */
static void ring_put(struct ring *r, uint32_t off, const uint8_t *src,
                     uint32_t n)
{
    uint32_t pos = (r->head + off) % r->size;
    while (n) {
        uint32_t o = pos % PAGE_SIZE, k = PAGE_SIZE - o;
        if (k > n)
            k = n;
        memcpy(r->pg[pos / PAGE_SIZE] + o, src, k);
        src += k;
        n -= k;
        pos += k;
        if (pos == r->size)
            pos = 0;
    }
}

/* And out */
static void ring_get(const struct ring *r, uint32_t off, uint8_t *dst,
                     uint32_t n)
{
    uint32_t pos = (r->head + off) % r->size;
    while (n) {
        uint32_t o = pos % PAGE_SIZE, k = PAGE_SIZE - o;
        if (k > n)
            k = n;
        memcpy(dst, r->pg[pos / PAGE_SIZE] + o, k);
        dst += k;
        n -= k;
        pos += k;
        if (pos == r->size)
            pos = 0;
    }
}

static void ring_drop(struct ring *r, uint32_t n)
{
    r->head = (r->head + n) % r->size;
    r->len -= n;
}

static void give_frames(uint8_t **pg, int n)
{
    for (int i = 0; i < n; i++)
        pmm_free_frame((uint64_t)(uintptr_t)pg[i]);
}

/* Thread context, interrupts on. Only while there is plenty: a busy
   page of tabs must not take the last memory a program needed. */
static int take_frames(uint8_t **pg, int n)
{
    uint32_t total = pmm_total_frames(), used = pmm_used_frames();
    if (used > total || total - used < FRAMES_SPARE + (uint32_t)n)
        return 0;
    for (int i = 0; i < n; i++) {
        uint32_t f = pmm_alloc_frame();
        if (!f) {
            give_frames(pg, i);
            return 0;
        }
        pg[i] = (uint8_t *)(uintptr_t)f;
    }
    return 1;
}

/* Moves a ring onto bigger pages. Everything goes to the same place
   counted from the first byte - the bytes in order and the runs held
   past a hole alike - so nothing about the connection changes but the
   room. Interrupts off. */
static void ring_adopt(struct ring *r, uint8_t **pg, int n)
{
    for (uint32_t i = 0; i < r->pages; i++)
        ring_get(r, i * PAGE_SIZE, pg[i], PAGE_SIZE);
    for (int i = 0; i < n; i++)
        r->pg[i] = pg[i];
    r->pages = (uint16_t)n;
    r->size = (uint32_t)n * PAGE_SIZE;
    r->head = 0;
    r->own = 1;
}

static void ring_free(struct ring *r)
{
    if (r->own)
        give_frames(r->pg, r->pages);
    r->own = 0;
    r->pages = 0;
}

/* --- the table ------------------------------------------------------ */

static struct tcp_conn *conn_at(int id, int owner)
{
    if (id < 0 || id >= TCP_CONNS)
        return 0;
    struct tcp_conn *c = &conns[id];
    if (!c->used || c->owner != owner)
        return 0;
    return c;
}

static void conn_release(struct tcp_conn *c)
{
    ring_free(&c->rx);
    ring_free(&c->tx);
    c->used = 0;
}

/* Releases connections of processes that are no longer alive */
static void tcp_reap(void)
{
    for (int i = 0; i < TCP_CONNS; i++)
        if (conns[i].used && conns[i].owner >= 0 &&
            !task_alive(conns[i].owner))
            conn_release(&conns[i]);
}

/* The first sequence number of a connection. It has to be unguessable:
   whoever can guess it can send a segment the connection takes as its
   own - an RST that ends it, or data in the middle of it - without
   seeing a byte of it. It used to be the uptime times a constant, and
   the uptime is no secret. */
static uint32_t initial_seq(void)
{
    uint32_t isn;
    random_bytes(&isn, sizeof(isn));
    return isn;
}

static void tcp_out(struct tcp_conn *c, uint8_t flags, uint32_t seq,
                    uint32_t off, uint16_t len);

static struct tcp_conn *conn_alloc(void)
{
    tcp_reap();
    struct tcp_conn *c = 0, *oldest = 0;
    for (int i = 0; i < TCP_CONNS && !c; i++) {
        if (!conns[i].used)
            c = &conns[i];
        else if (conns[i].owner == ORPHAN &&
                 (!oldest ||
                  (int32_t)(conns[i].closed_tick - oldest->closed_tick) < 0))
            oldest = &conns[i];
    }
    /* A full table gives up the connection a program closed longest
       ago before it turns a new one away */
    if (!c && oldest) {
        tcp_out(oldest, RST | ACK, oldest->snd_nxt, 0, 0);
        conn_release(oldest);
        c = oldest;
    }
    if (!c)
        return 0;
    memset(c, 0, sizeof(*c));
    c->used = 1;
    c->listener = -1;
    ring_inline(&c->rx, c->rx_mem, RX_INLINE);
    ring_inline(&c->tx, c->tx_mem, TX_INLINE);
    c->mss = MSS_DEFAULT;
    c->rto = RTO_INIT_MS;
    return c;
}

static int conn_id(const struct tcp_conn *c)
{
    return (int)(c - conns);
}

static int port_taken(uint16_t port)
{
    for (int i = 0; i < TCP_CONNS; i++)
        if (conns[i].used && conns[i].local_port == port)
            return 1;
    return 0;
}

/* --- sending segments ---------------------------------------------- */

/* One segment. Its data, if any, is 'len' bytes from the send ring at
   'off' past snd_una. */
static void tcp_out(struct tcp_conn *c, uint8_t flags, uint32_t seq,
                    uint32_t off, uint16_t len)
{
    static uint8_t seg[20 + 40 + MSS];

    if (len > MSS)
        len = MSS;

    uint32_t irq = irq_save();

    uint8_t *o = seg + 20;
    int ol = 0;
    if (flags & SYN) {
        /* Ours offers everything; an answer offers what the SYN it
           answers did, as RFC 7323 and 2018 ask */
        int active = c->state == TCP_SYN_SENT;
        o[ol++] = 2;
        o[ol++] = 4;
        put16(o + ol, MSS);
        ol += 2;
        if (active || c->sack_ok) {
            o[ol++] = 1;
            o[ol++] = 1;
            o[ol++] = 4;
            o[ol++] = 2;
        }
        if (active || c->ws_ok) {
            o[ol++] = 1;
            o[ol++] = 3;
            o[ol++] = 3;
            o[ol++] = RCV_WSCALE;
        }
    } else if (flags == ACK && !len && c->sack_ok && c->nooo) {
        /* What we hold past the hole, so only the hole comes again */
        int n = c->nooo < 4 ? c->nooo : 4;
        o[ol++] = 1;
        o[ol++] = 1;
        o[ol++] = 5;
        o[ol++] = (uint8_t)(2 + 8 * n);
        for (int i = 0; i < n; i++) {
            put32(o + ol, c->ooo[i][0]);
            put32(o + ol + 4, c->ooo[i][1]);
            ol += 8;
        }
    }
    uint16_t hl = (uint16_t)(20 + ol);

    put16(seg + 0, c->local_port);
    put16(seg + 2, c->remote_port);
    put32(seg + 4, seq);
    put32(seg + 8, c->rcv_nxt);
    seg[12] = (uint8_t)((hl / 4) << 4);
    seg[13] = flags;
    /* The window is never scaled in a SYN (RFC 7323) */
    int shift = (flags & SYN) ? 0 : c->rcv_wscale;
    uint32_t w = (c->rx.size - c->rx.len) >> shift;
    if (w > 0xFFFF)
        w = 0xFFFF;
    put16(seg + 14, (uint16_t)w);
    c->adv_edge = c->rcv_nxt + (w << shift);
    if (flags & ACK)
        c->ack_owed = 0;
    put16(seg + 16, 0);
    put16(seg + 18, 0);
    if (len)
        ring_get(&c->tx, off, seg + hl, len);

    uint16_t total = (uint16_t)(hl + len);
    put16(seg + 16, net_transport_checksum(net_ip(), c->remote_ip, 6, seg,
                                           total));

    net_ip_send_mac(c->remote_ip, c->remote_mac, 6, seg, total);
    irq_restore(irq);
}

static void send_ack(struct tcp_conn *c)
{
    tcp_out(c, ACK, c->snd_nxt, 0, 0);
}

/* An RST answer to a segment that matches no connection */
static void tcp_reset(uint32_t dst_ip, const uint8_t *dst_mac,
                      uint16_t local_port, uint16_t remote_port,
                      uint32_t seq, uint32_t ack, int had_ack)
{
    uint8_t seg[20];

    put16(seg + 0, local_port);
    put16(seg + 2, remote_port);
    put32(seg + 4, had_ack ? ack : 0);
    put32(seg + 8, seq);
    seg[12] = 5 << 4;
    seg[13] = had_ack ? RST : (RST | ACK);
    put16(seg + 14, 0);
    put16(seg + 16, 0);
    put16(seg + 18, 0);
    put16(seg + 16, net_transport_checksum(net_ip(), dst_ip, 6, seg, 20));

    net_ip_send_mac(dst_ip, dst_mac, 6, seg, 20);
}

static void rto_reset(struct tcp_conn *c)
{
    if (!c->have_rtt) {
        c->rto = RTO_INIT_MS;
        return;
    }
    uint32_t var = 4 * c->rttvar;
    if (var < TICK_MS)
        var = TICK_MS;
    c->rto = c->srtt + var;
    if (c->rto < RTO_MIN_MS)
        c->rto = RTO_MIN_MS;
    if (c->rto > RTO_MAX_MS)
        c->rto = RTO_MAX_MS;
}

/* RFC 6298 */
static void rtt_sample(struct tcp_conn *c, uint32_t ms)
{
    if (!c->have_rtt) {
        c->srtt = ms;
        c->rttvar = ms / 2;
        c->have_rtt = 1;
    } else {
        uint32_t d = c->srtt > ms ? c->srtt - ms : ms - c->srtt;
        c->rttvar = (3 * c->rttvar + d) / 4;
        c->srtt = (7 * c->srtt + ms) / 8;
    }
    rto_reset(c);
}

static void timer_start(struct tcp_conn *c)
{
    c->timer_on = 1;
    c->timer_due = pit_ticks() + ms_ticks(c->rto);
}

/* Sends what lies at 'seq': up to 'limit' bytes of data (and a
   segment), or the FIN. Returns how many numbers that took. */
static uint32_t send_at(struct tcp_conn *c, uint32_t seq, uint32_t limit)
{
    uint32_t off = seq - c->snd_una;
    if (off < c->tx.len) {
        uint32_t n = c->tx.len - off;
        if (n > c->mss)
            n = c->mss;
        if (n > limit)
            n = limit;
        if (!n)
            return 0;
        uint8_t flags = ACK;
        if (off + n == c->tx.len)
            flags |= PSH;
        tcp_out(c, flags, seq, off, (uint16_t)n);
        return n;
    }
    if (c->fin_queued && seq == c->fin_seq) {
        tcp_out(c, ACK | FIN, seq, 0, 0);
        return 1;
    }
    return 0;
}

static void advance(struct tcp_conn *c, uint32_t n)
{
    c->snd_nxt += n;
    if (seq_lt(c->snd_max, c->snd_nxt))
        c->snd_max = c->snd_nxt;
    if (n && !c->timer_on)
        timer_start(c);
}

static int sending_state(const struct tcp_conn *c)
{
    return c->state == TCP_ESTABLISHED || c->state == TCP_CLOSE_WAIT ||
           c->state == TCP_FIN_WAIT || c->state == TCP_LAST_ACK;
}

/* Sends whatever the windows allow */
static void tcp_push(struct tcp_conn *c)
{
    if (!sending_state(c))
        return;
    uint32_t wnd = c->snd_wnd < c->cwnd ? c->snd_wnd : c->cwnd;
    for (;;) {
        uint32_t flight = c->snd_nxt - c->snd_una;
        if (flight >= c->tx.len) {
            /* All the data is out. The FIN goes whatever the window:
               it takes no room in the peer's buffer. */
            if (c->fin_queued && c->snd_nxt == c->fin_seq)
                advance(c, send_at(c, c->snd_nxt, 1));
            return;
        }
        if (flight >= wnd)
            return;
        uint32_t n = c->tx.len - flight;
        if (n > c->mss)
            n = c->mss;
        if (n > wnd - flight) {
            /* A sliver of window: wait for the ACKs that will open more
               rather than send runts into it (the silly window
               syndrome) - unless nothing is in flight to bring them */
            if (flight)
                return;
            n = wnd - flight;
        }
        if (!c->rtt_timing && c->snd_nxt == c->snd_max) {
            c->rtt_timing = 1;
            c->rtt_seq = c->snd_nxt + n;
            c->rtt_tick = pit_ticks();
        }
        advance(c, send_at(c, c->snd_nxt, n));
    }
}

/* --- receiving (card interrupt context) ------------------------------ */

static struct tcp_conn *find_conn(uint16_t local_port, uint32_t remote_ip,
                                  uint16_t remote_port)
{
    struct tcp_conn *listener = 0;

    for (int i = 0; i < TCP_CONNS; i++) {
        struct tcp_conn *c = &conns[i];
        if (!c->used || c->local_port != local_port)
            continue;
        if (c->state == TCP_LISTEN) {
            listener = c;
            continue;
        }
        if (c->remote_ip == remote_ip && c->remote_port == remote_port)
            return c;
    }
    return listener;                     /* a new connection for a listener */
}

/* What the other side's SYN says it can do */
static void peer_options(struct tcp_conn *c, const uint8_t *seg,
                         uint16_t hlen)
{
    uint16_t mss = MSS_DEFAULT;
    int ws = -1, sack = 0;
    const uint8_t *p = seg + 20, *end = seg + hlen;
    while (p < end) {
        if (p[0] == 0)
            break;
        if (p[0] == 1) {
            p++;
            continue;
        }
        if (p + 1 >= end || p[1] < 2 || p + p[1] > end)
            break;
        if (p[0] == 2 && p[1] == 4)
            mss = get16(p + 2);
        else if (p[0] == 3 && p[1] == 3)
            ws = p[2] > 14 ? 14 : p[2];
        else if (p[0] == 4 && p[1] == 2)
            sack = 1;
        p += p[1];
    }
    if (mss > MSS)
        mss = MSS;
    if (mss < 64)
        mss = 64;
    c->mss = mss;
    c->sack_ok = (uint8_t)sack;
    /* Scaling is on only when both sides asked for it */
    c->ws_ok = ws >= 0;
    c->snd_wscale = (uint8_t)(ws >= 0 ? ws : 0);
    c->rcv_wscale = ws >= 0 ? RCV_WSCALE : 0;
}

static void established(struct tcp_conn *c)
{
    c->state = TCP_ESTABLISHED;
    c->pending_flags = 0;
    c->retries = 0;
    c->cwnd = 10 * c->mss;               /* RFC 6928 */
    c->ssthresh = 0x7FFFFFFF;
    c->recover = c->snd_una;
}

/* A new incoming connection: a SYN landed on a listening socket */
static void accept_syn(struct tcp_conn *lis, uint32_t src_ip,
                       const uint8_t *src_mac, const uint8_t *seg,
                       uint16_t hlen, uint16_t src_port)
{
    int queued = 0;
    for (int i = 0; i < TCP_CONNS; i++)
        if (conns[i].used && conns[i].listener == conn_id(lis) &&
            !conns[i].accepted)
            queued++;
    if (queued >= ACCEPT_QUEUE)
        return;                          /* the queue is full - let it repeat */

    struct tcp_conn *c = conn_alloc();
    if (!c)
        return;

    c->owner = lis->owner;
    c->listener = conn_id(lis);
    c->local_port = lis->local_port;
    c->remote_ip = src_ip;
    c->remote_port = src_port;
    memcpy(c->remote_mac, src_mac, 6);   /* the MAC straight from the frame - there
                                            is no point asking ARP about
                                            somebody who has just spoken */
    c->state = TCP_SYN_RECEIVED;
    peer_options(c, seg, hlen);
    c->rcv_nxt = get32(seg + 4) + 1;
    c->snd_una = c->snd_nxt = initial_seq();
    c->snd_wnd = get16(seg + 14);
    c->pending_flags = SYN;

    tcp_out(c, SYN | ACK, c->snd_nxt, 0, 0);
    c->snd_nxt++;                        /* a SYN takes up one number */
    c->snd_max = c->snd_nxt;
    c->last_send = pit_ticks();
}

static void ooo_remove(struct tcp_conn *c, int i)
{
    for (; i + 1 < c->nooo; i++) {
        c->ooo[i][0] = c->ooo[i + 1][0];
        c->ooo[i][1] = c->ooo[i + 1][1];
    }
    c->nooo--;
}

/* A run that came after a hole: it joins whatever it touches and goes
   first, since RFC 2018 wants the block of the latest segment reported
   first */
static void ooo_add(struct tcp_conn *c, uint32_t s, uint32_t e)
{
    for (int i = 0; i < c->nooo;) {
        uint32_t a = c->ooo[i][0], b = c->ooo[i][1];
        if (seq_le(a, e) && seq_le(s, b)) {
            if (seq_lt(a, s))
                s = a;
            if (seq_lt(e, b))
                e = b;
            ooo_remove(c, i);
        } else {
            i++;
        }
    }
    if (c->nooo == OOO_MAX)
        c->nooo--;                       /* the oldest is forgotten: sent again */
    for (int i = c->nooo; i > 0; i--) {
        c->ooo[i][0] = c->ooo[i - 1][0];
        c->ooo[i][1] = c->ooo[i - 1][1];
    }
    c->ooo[0][0] = s;
    c->ooo[0][1] = e;
    c->nooo++;
}

/* The bytes in order have reached runs held past a hole: they are in
   order now too */
static void ooo_absorb(struct tcp_conn *c)
{
    int moved;
    do {
        moved = 0;
        for (int i = 0; i < c->nooo; i++) {
            uint32_t a = c->ooo[i][0], b = c->ooo[i][1];
            if (!seq_le(a, c->rcv_nxt))
                continue;
            if (seq_lt(c->rcv_nxt, b)) {
                c->rx.len += b - c->rcv_nxt;
                c->rcv_nxt = b;
            }
            ooo_remove(c, i);
            moved = 1;
            break;
        }
    } while (moved);
}

static void take_fin(struct tcp_conn *c)
{
    c->fin_received = 1;
    c->fin_ahead = 0;
    c->rcv_nxt++;
    if (c->state == TCP_ESTABLISHED)
        c->state = TCP_CLOSE_WAIT;
    /* FIN-WAIT ends once our own FIN is acknowledged too (check_closed) */
}

/* Data, and perhaps the FIN after it */
static void receive(struct tcp_conn *c, uint32_t seq, const uint8_t *data,
                    uint32_t dlen, int fin)
{
    if (c->fin_received) {
        send_ack(c);                     /* a repeat: our ACK was lost */
        return;
    }
    uint32_t s = seq, e = seq + dlen;
    uint32_t edge = c->rcv_nxt + (c->rx.size - c->rx.len);
    int now = 0;                         /* acknowledge at once, not with the next */

    if (seq_lt(s, c->rcv_nxt)) {         /* a repeat, at least in part */
        now = 1;
        if (seq_le(e, c->rcv_nxt)) {
            s = e = c->rcv_nxt;
        } else {
            data += c->rcv_nxt - s;
            s = c->rcv_nxt;
        }
    }
    if (seq_lt(edge, e)) {               /* past the window: the rest comes again */
        now = 1;
        fin = 0;
        e = seq_lt(edge, s) ? s : edge;
    }
    if (seq_lt(s, e)) {
        ring_put(&c->rx, c->rx.len + (s - c->rcv_nxt), data, e - s);
        if (s == c->rcv_nxt) {
            if (c->nooo)
                now = 1;                 /* a hole filled: say how far at once */
            c->rx.len += e - s;
            c->rcv_nxt = e;
            ooo_absorb(c);
            c->ack_owed++;
        } else {
            ooo_add(c, s, e);
            now = 1;
        }
    }

    if (fin) {
        uint32_t at = seq + dlen;
        if (at == c->rcv_nxt) {
            take_fin(c);
        } else if (seq_lt(c->rcv_nxt, at)) {
            c->fin_ahead = 1;
            c->fin_ahead_seq = at;
            now = 1;
        }
    }
    if (c->fin_ahead && !c->fin_received && c->rcv_nxt == c->fin_ahead_seq)
        take_fin(c);

    /* Every second segment, as RFC 1122 asks; a single one waits for
       the timer thread's next beat */
    if (now || c->fin_received || c->ack_owed >= 2)
        send_ack(c);
}

/* An acknowledgement, in a synchronized state */
static void ack_in(struct tcp_conn *c, uint32_t ack, uint32_t wnd, int pure)
{
    if (seq_lt(c->snd_max, ack)) {       /* for something never sent */
        send_ack(c);
        return;
    }
    if (seq_lt(ack, c->snd_una))
        return;                          /* an old one, overtaken */

    if (ack == c->snd_una) {
        /* A duplicate: the peer got a segment after a hole. Three of
           them and the hole is taken to be a loss (RFC 5681, 6582). */
        if (pure && wnd == c->snd_wnd && c->snd_max != c->snd_una) {
            c->dupacks++;
            if (c->dupacks == 3 && !c->recovering &&
                seq_le(c->recover, c->snd_una)) {
                uint32_t flight = c->snd_max - c->snd_una;
                c->ssthresh = flight / 2 > 2u * c->mss ? flight / 2
                                                       : 2u * c->mss;
                c->recovering = 1;
                c->recover = c->snd_max;
                c->rtt_timing = 0;
                send_at(c, c->snd_una, c->mss);
                c->cwnd = c->ssthresh + 3u * c->mss;
                timer_start(c);
            } else if (c->dupacks > 3 && c->recovering) {
                c->cwnd += c->mss;       /* one more has left the network */
            }
        }
        c->snd_wnd = wnd;
        return;
    }

    /* New data acknowledged */
    uint32_t acked = ack - c->snd_una;
    ring_drop(&c->tx, acked < c->tx.len ? acked : c->tx.len);
    c->snd_una = ack;
    if (seq_lt(c->snd_nxt, ack))
        c->snd_nxt = ack;
    c->snd_wnd = wnd;
    c->retries = 0;
    c->dupacks = 0;
    if (c->rtt_timing && seq_le(c->rtt_seq, ack)) {
        rtt_sample(c, (pit_ticks() - c->rtt_tick) * TICK_MS);
        c->rtt_timing = 0;
    } else {
        rto_reset(c);                    /* the backoff ends with progress */
    }

    if (c->recovering) {
        if (seq_le(c->recover, ack)) {
            uint32_t flight = c->snd_max - c->snd_una;
            c->recovering = 0;
            c->cwnd = c->ssthresh < flight + c->mss ? c->ssthresh
                                                    : flight + c->mss;
        } else {
            /* A partial ACK: the next hole starts right here */
            send_at(c, c->snd_una, c->mss);
            c->cwnd = c->cwnd > acked ? c->cwnd - acked + c->mss : c->mss;
        }
    } else if (c->cwnd < c->ssthresh) {
        c->cwnd += acked < 2u * c->mss ? acked : 2u * c->mss;
    } else {
        uint32_t inc = (uint32_t)c->mss * c->mss / c->cwnd;
        c->cwnd += inc ? inc : 1;
    }
    if (c->cwnd > (16u << 20))
        c->cwnd = 16u << 20;

    if (c->snd_una == c->snd_max)
        c->timer_on = 0;
    else
        timer_start(c);
}

static int fin_acked(const struct tcp_conn *c)
{
    return c->fin_queued && seq_lt(c->fin_seq, c->snd_una);
}

static void check_closed(struct tcp_conn *c)
{
    if (!fin_acked(c))
        return;
    if (!c->fin_acked_tick)
        c->fin_acked_tick = pit_ticks() | 1;
    if (c->state == TCP_LAST_ACK ||
        (c->state == TCP_FIN_WAIT && c->fin_received)) {
        c->state = TCP_CLOSED;
        c->timer_on = 0;
    }
}

void tcp_input(uint32_t src_ip, uint32_t dst_ip, const uint8_t *src_mac,
               const uint8_t *seg, uint16_t len)
{
    if (len < 20)
        return;
    /* The checksum, over the pseudo-header too: a segment that does not
       add up is dropped before anything in it is believed - ports,
       numbers, flags. Summed with its own checksum a whole segment
       comes to zero. */
    if (net_transport_checksum(src_ip, dst_ip, 6, seg, len))
        return;

    uint16_t src_port = get16(seg + 0);
    uint16_t dst_port = get16(seg + 2);
    uint32_t seq = get32(seg + 4);
    uint32_t ack = get32(seg + 8);
    uint16_t hlen = (uint16_t)((seg[12] >> 4) * 4);
    uint8_t flags = seg[13];
    uint16_t wnd = get16(seg + 14);

    if (hlen < 20 || hlen > len)
        return;

    const uint8_t *data = seg + hlen;
    uint16_t dlen = (uint16_t)(len - hlen);

    struct tcp_conn *c = find_conn(dst_port, src_ip, src_port);
    /* A listening socket is only as good as the program behind it. One
       whose program was killed stays in the table until somebody asks
       for a free entry - and accept_syn asks for one, so the listener
       was let go in the middle of its own use and the same entry came
       back as the new connection, with the port and the owner wiped.
       So it goes now, and the port answers as any other port nobody
       listens on. */
    if (c && c->state == TCP_LISTEN && c->owner >= 0 &&
        !task_alive(c->owner)) {
        tcp_reap();
        c = 0;
    }
    if (!c) {
        /* Nobody is listening on that port - send an RST back, as is proper */
        if (!(flags & RST))              /* one does not answer an RST with an RST */
            tcp_reset(src_ip, src_mac, dst_port, src_port,
                      seq + dlen + ((flags & (SYN | FIN)) ? 1 : 0), ack,
                      flags & ACK ? 1 : 0);
        return;
    }

    if (c->state == TCP_LISTEN) {
        if ((flags & SYN) && !(flags & ACK))
            accept_syn(c, src_ip, src_mac, seg, hlen, src_port);
        return;
    }

    if (flags & RST) {
        c->error = 1;
        c->state = TCP_CLOSED;
        c->timer_on = 0;
        if (c->owner == ORPHAN)
            conn_release(c);
        return;
    }

    switch (c->state) {
    case TCP_SYN_SENT:
        if ((flags & (SYN | ACK)) == (SYN | ACK) && ack == c->snd_nxt) {
            peer_options(c, seg, hlen);
            c->rcv_nxt = seq + 1;
            c->snd_una = ack;
            c->snd_max = c->snd_nxt;
            c->snd_wnd = wnd;            /* never scaled in a SYN */
            if (!c->retries)
                rtt_sample(c, (pit_ticks() - c->last_send) * TICK_MS);
            established(c);
            send_ack(c);
        }
        return;

    case TCP_SYN_RECEIVED:
        if ((flags & SYN) && !(flags & ACK)) {
            /* The SYN again: our SYN|ACK was lost */
            tcp_out(c, SYN | ACK, c->snd_una, 0, 0);
            return;
        }
        if (!(flags & ACK) || ack != c->snd_nxt)
            return;
        c->snd_una = ack;
        c->snd_wnd = (uint32_t)wnd << c->snd_wscale;
        if (!c->retries)
            rtt_sample(c, (pit_ticks() - c->last_send) * TICK_MS);
        established(c);
        break;                           /* the same segment may carry data */

    case TCP_CLOSED:
        return;

    default:
        if (flags & SYN) {
            send_ack(c);                 /* a SYN|ACK again: our ACK was lost */
            return;
        }
        if (flags & ACK)
            ack_in(c, ack, (uint32_t)wnd << c->snd_wscale,
                   !dlen && !(flags & FIN));
        break;
    }

    if (dlen || (flags & FIN)) {
        if (c->state == TCP_ESTABLISHED || c->state == TCP_FIN_WAIT)
            receive(c, seq, data, dlen, flags & FIN);
        else
            send_ack(c);                 /* the peer has finished: a repeat */
    }

    check_closed(c);
    tcp_push(c);
    if (c->owner == ORPHAN && c->state == TCP_CLOSED)
        conn_release(c);
}

/* --- API for syscalls (thread context) -------------------------------- */

/* Waits until the 'state' condition stops being transitional or the
   time runs out */
static int wait_established(struct tcp_conn *c, uint32_t timeout_ms)
{
    uint32_t waited = 0;
    while (waited < timeout_ms) {
        if (c->error || !c->used)
            return -1;
        if (c->state == TCP_ESTABLISHED)
            return 0;
        if (c->state == TCP_CLOSED)
            return -1;
        task_sleep(10);
        waited += 10;
        if (task_killed())
            return -1;
    }
    return -1;
}

/* The receive buffer at its full size, once there is a thread to ask */
static void grow_rx(struct tcp_conn *c, int owner)
{
    if (c->rx.own)
        return;
    uint8_t *pg[RX_PAGES];
    if (!take_frames(pg, RX_PAGES))
        return;
    uint32_t irq = irq_save();
    if (c->used && c->owner == owner && !c->rx.own) {
        ring_adopt(&c->rx, pg, RX_PAGES);
        /* The window it was offered was the small one: say there is more */
        if (c->state == TCP_ESTABLISHED)
            send_ack(c);
        irq_restore(irq);
        return;
    }
    irq_restore(irq);
    give_frames(pg, RX_PAGES);
}

static void grow_tx(struct tcp_conn *c, int owner)
{
    if (c->tx.own)
        return;
    uint8_t *pg[TX_PAGES];
    if (!take_frames(pg, TX_PAGES))
        return;
    uint32_t irq = irq_save();
    if (c->used && c->owner == owner && !c->tx.own) {
        ring_adopt(&c->tx, pg, TX_PAGES);
        irq_restore(irq);
        return;
    }
    irq_restore(irq);
    give_frames(pg, TX_PAGES);
}

int tcp_connect_start(uint32_t ip, uint16_t port, int owner)
{
    uint8_t mac[6];
    if (net_resolve_mac(ip, mac) < 0)
        return -1;

    uint8_t *pg[RX_PAGES];
    int big = take_frames(pg, RX_PAGES);

    uint32_t irq = irq_save();
    struct tcp_conn *c = conn_alloc();
    if (!c) {
        irq_restore(irq);
        if (big)
            give_frames(pg, RX_PAGES);
        return -1;
    }
    if (big)
        ring_adopt(&c->rx, pg, RX_PAGES);

    while (port_taken(next_port) || next_port < PORT_MIN)
        next_port++;

    c->owner = owner;
    c->local_port = next_port++;
    c->remote_ip = ip;
    c->remote_port = port;
    memcpy(c->remote_mac, mac, 6);
    c->snd_una = c->snd_nxt = initial_seq();
    c->state = TCP_SYN_SENT;
    c->pending_flags = SYN;
    c->snd_wnd = MSS;

    tcp_out(c, SYN, c->snd_nxt, 0, 0);
    c->snd_nxt++;                        /* a SYN takes up one number */
    c->snd_max = c->snd_nxt;
    c->last_send = pit_ticks();
    int id = conn_id(c);
    irq_restore(irq);
    return id;
}

int tcp_connect(uint32_t ip, uint16_t port, int owner, uint32_t timeout_ms)
{
    int id = tcp_connect_start(ip, port, owner);
    if (id < 0)
        return -1;
    if (wait_established(&conns[id], timeout_ms) < 0) {
        tcp_close(id, owner);
        return -1;
    }
    return id;
}

int tcp_poll(int conn, int owner)
{
    struct tcp_conn *c = conn_at(conn, owner);
    if (!c)
        return -1;
    uint32_t irq = irq_save();
    int bits = 0;
    if (c->state == TCP_LISTEN) {
        for (int i = 0; i < TCP_CONNS; i++)
            if (conns[i].used && conns[i].listener == conn &&
                !conns[i].accepted && conns[i].state == TCP_ESTABLISHED)
                bits |= TCP_POLL_ACCEPT;
    } else {
        int live = c->state == TCP_ESTABLISHED || c->state == TCP_CLOSE_WAIT;
        if (c->rx.len)
            bits |= TCP_POLL_IN;
        if (c->fin_received || c->state == TCP_CLOSED)
            bits |= TCP_POLL_EOF;
        if (c->error)
            bits |= TCP_POLL_ERROR;
        if (live || c->state == TCP_FIN_WAIT || c->state == TCP_LAST_ACK ||
            c->fin_received)
            bits |= TCP_POLL_CONNECTED;
        /* Room in the send buffer - or a small one that a send will grow */
        if (live && (c->tx.len < c->tx.size || !c->tx.own))
            bits |= TCP_POLL_OUT;
        /* At most 0x7FFF: the result must stay positive, -1 is "no such
           connection", and a buffer holds far more than 64 KiB now */
        bits |= (int)((c->rx.len > 0x7FFF ? 0x7FFF : c->rx.len) << 16);
    }
    irq_restore(irq);
    return bits;
}

int tcp_addresses(int conn, int owner, uint32_t *remote_ip,
                  uint16_t *remote_port, uint16_t *local_port)
{
    struct tcp_conn *c = conn_at(conn, owner);
    if (!c)
        return -1;
    *remote_ip = c->remote_ip;
    *remote_port = c->remote_port;
    *local_port = c->local_port;
    return 0;
}

int tcp_listen(uint16_t port, int owner)
{
    uint32_t irq = irq_save();
    /* Before the port is looked up, not only in conn_alloc after it: a
       server that was killed leaves its listening socket behind, and
       the port would stay taken for the one started in its place. */
    tcp_reap();
    if (port_taken(port)) {
        irq_restore(irq);
        return -1;
    }
    struct tcp_conn *c = conn_alloc();
    if (!c) {
        irq_restore(irq);
        return -1;
    }
    c->owner = owner;
    c->local_port = port;
    c->state = TCP_LISTEN;
    int id = conn_id(c);
    irq_restore(irq);
    return id;
}

int tcp_accept(int listener, int owner, uint32_t timeout_ms)
{
    struct tcp_conn *lis = conn_at(listener, owner);
    if (!lis || lis->state != TCP_LISTEN)
        return -1;

    uint32_t waited = 0;
    for (;;) {
        uint32_t irq = irq_save();
        for (int i = 0; i < TCP_CONNS; i++) {
            struct tcp_conn *c = &conns[i];
            if (c->used && c->listener == listener && !c->accepted &&
                c->state == TCP_ESTABLISHED) {
                c->accepted = 1;
                irq_restore(irq);
                grow_rx(c, owner);
                return i;
            }
        }
        irq_restore(irq);

        if (waited >= timeout_ms)
            return -1;
        task_sleep(10);
        waited += 10;
        if (task_killed() || !lis->used)
            return -1;
    }
}

/* Copies into the send buffer and returns: what the windows do not let
   out now goes as the ACKs come. Waits only for room in the buffer. */
int tcp_send(int conn, int owner, const void *data, uint16_t len,
             uint32_t timeout_ms)
{
    struct tcp_conn *c = conn_at(conn, owner);
    if (!c || (c->state != TCP_ESTABLISHED && c->state != TCP_CLOSE_WAIT))
        return -1;
    if (!len)
        return 0;
    if (c->tx.size - c->tx.len < len)
        grow_tx(c, owner);

    /* The program's bytes are read with interrupts on, into a buffer
       of the kernel's own: see tcp_recv */
    uint8_t *tmp = kmalloc(len);
    if (!tmp)
        return -1;
    memcpy(tmp, data, len);

    uint32_t done = 0, waited = 0;
    for (;;) {
        uint32_t irq = irq_save();
        if (c->error || !c->used || c->owner != owner ||
            (c->state != TCP_ESTABLISHED && c->state != TCP_CLOSE_WAIT)) {
            irq_restore(irq);
            break;
        }
        uint32_t room = c->tx.size - c->tx.len;
        if (room) {
            uint32_t n = len - done < room ? len - done : room;
            ring_put(&c->tx, c->tx.len, tmp + done, n);
            c->tx.len += n;
            done += n;
            tcp_push(c);
        }
        irq_restore(irq);
        if (done == len || waited >= timeout_ms)
            break;
        task_sleep(10);
        waited += 10;
        if (task_killed())
            break;
    }
    kfree(tmp);
    return done ? (int)done : -1;
}

/* Whether reading has opened the window enough to say so. Linux's rule:
   once less than half the buffer is on offer and reading has made room
   for twice that. Otherwise a sender that filled the window waits for
   its persist timer, and the transfer drops to a crawl. */
static int window_opened(const struct tcp_conn *c)
{
    if ((c->state != TCP_ESTABLISHED && c->state != TCP_FIN_WAIT) ||
        c->fin_received)
        return 0;
    uint32_t left = seq_lt(c->adv_edge, c->rcv_nxt)
                        ? 0 : c->adv_edge - c->rcv_nxt;
    uint32_t room = (c->rx.size - c->rx.len) >> c->rcv_wscale;
    if (room > 0xFFFF)
        room = 0xFFFF;
    room <<= c->rcv_wscale;
    return 2 * left <= c->rx.size && room >= 2 * left &&
           room - left >= c->mss;
}

int tcp_recv(int conn, int owner, void *buf, uint16_t max, uint32_t timeout_ms)
{
    struct tcp_conn *c = conn_at(conn, owner);
    if (!c)
        return -1;

    /* The data goes into the program's buffer only with interrupts on:
       the page was checked when the call came in, but this waits, and
       a page can be swapped out meanwhile - bringing it back in with
       interrupts off would wait for a disk that cannot answer. So it is
       taken under the lock into a buffer of the kernel's own first. */
    uint8_t *tmp = kmalloc(max ? max : 1);
    if (!tmp)
        return -1;
    uint32_t waited = 0;
    for (;;) {
        uint32_t irq = irq_save();
        if (c->rx.len) {
            uint32_t n = c->rx.len < max ? c->rx.len : max;
            ring_get(&c->rx, 0, tmp, n);
            ring_drop(&c->rx, n);
            if (window_opened(c))
                send_ack(c);
            irq_restore(irq);
            memcpy(buf, tmp, n);
            kfree(tmp);
            return (int)n;
        }
        int done = c->fin_received || c->state == TCP_CLOSED;
        int failed = c->error;
        irq_restore(irq);

        int out = failed ? -1 : done ? 0 : 1;
        if (out == 1 && waited >= timeout_ms)
            out = -1;
        if (out == 1) {
            task_sleep(10);
            waited += 10;
            if (task_killed() || !c->used)
                out = -1;
        }
        if (out != 1) {
            kfree(tmp);
            return out;                  /* 0 is the end of the stream */
        }
    }
}

/* Returns at once. What is still in the send buffer goes out after it,
   then the FIN, and the connection leaves the table when that is done
   (tcpd) - its program may be gone by then. */
void tcp_close(int conn, int owner)
{
    struct tcp_conn *c = conn_at(conn, owner);
    if (!c)
        return;

    uint32_t irq = irq_save();
    if (c->state == TCP_LISTEN) {
        /* Its queue goes with it: nobody is left to accept those */
        for (int i = 0; i < TCP_CONNS; i++) {
            struct tcp_conn *q = &conns[i];
            if (q->used && q != c && q->listener == conn && !q->accepted) {
                tcp_out(q, RST | ACK, q->snd_nxt, 0, 0);
                conn_release(q);
            }
        }
        conn_release(c);
    } else if (c->state == TCP_ESTABLISHED || c->state == TCP_CLOSE_WAIT) {
        c->fin_queued = 1;
        c->fin_seq = c->snd_una + c->tx.len;
        c->state = c->state == TCP_CLOSE_WAIT ? TCP_LAST_ACK : TCP_FIN_WAIT;
        c->owner = ORPHAN;
        c->closed_tick = pit_ticks();
        tcp_push(c);
    } else {
        conn_release(c);
    }
    irq_restore(irq);
}

/* --- the timer thread ------------------------------------------------- */

static void fail(struct tcp_conn *c)
{
    c->error = 1;
    c->state = TCP_CLOSED;
    c->timer_on = 0;
}

/* The retransmission timer: everything from snd_una is taken to be
   lost, and the congestion window starts again from one segment */
static void on_timeout(struct tcp_conn *c)
{
    if (c->retries >= RETRANS_MAX) {
        fail(c);
        return;
    }
    c->retries++;
    uint32_t flight = c->snd_max - c->snd_una;
    c->ssthresh = flight / 2 > 2u * c->mss ? flight / 2 : 2u * c->mss;
    c->cwnd = c->mss;
    c->recovering = 0;
    c->recover = c->snd_max;
    c->dupacks = 0;
    c->rtt_timing = 0;
    c->rto = c->rto * 2 > RTO_MAX_MS ? RTO_MAX_MS : c->rto * 2;
    c->snd_nxt = c->snd_una;
    /* The first segment goes whatever the window: it was inside it when
       it was sent first */
    c->snd_nxt += send_at(c, c->snd_nxt, c->mss);
    timer_start(c);
}

/* A peer whose window is shut is asked now and then whether it has
   opened, with a number it has already acknowledged - it must answer
   that with an ACK, and the ACK says the window. Without the asking an
   update lost on the way would leave both sides waiting for ever. */
static void persist(struct tcp_conn *c)
{
    int stuck = c->snd_wnd == 0 && c->snd_una == c->snd_max &&
                c->snd_nxt - c->snd_una < c->tx.len;
    if (!stuck) {
        c->persist_due = 0;
        return;
    }
    if (!c->persist_due) {
        c->persist_ms = c->rto;
        c->persist_due = (pit_ticks() + ms_ticks(c->persist_ms)) | 1;
    } else if (tick_due(c->persist_due)) {
        tcp_out(c, ACK, c->snd_una - 1, 0, 0);
        c->persist_ms = c->persist_ms * 2 > PERSIST_MAX_MS ? PERSIST_MAX_MS
                                                           : c->persist_ms * 2;
        c->persist_due = (pit_ticks() + ms_ticks(c->persist_ms)) | 1;
    }
}

/* Whether a connection its program closed is finished with */
static int orphan_done(struct tcp_conn *c)
{
    uint32_t now = pit_ticks();
    if (c->state == TCP_CLOSED)
        return 1;
    if (now - c->closed_tick >= ms_ticks(ORPHAN_MS)) {
        tcp_out(c, RST | ACK, c->snd_nxt, 0, 0);
        return 1;
    }
    /* Our FIN is acknowledged and the peer's has not come: it gets a
       while, not for ever */
    return c->fin_acked_tick &&
           now - c->fin_acked_tick >= ms_ticks(FIN_WAIT_MS);
}

static void tcpd(void *arg)
{
    (void)arg;
    int busy = 0;
    for (;;) {
        /* Its beat only while there are connections: an idle machine
           (a laptop on battery) is woken ten times a second, as before */
        task_sleep(busy ? TCPD_MS : TCPD_IDLE_MS);
        busy = 0;
        uint32_t irq = irq_save();
        for (int i = 0; i < TCP_CONNS; i++) {
            struct tcp_conn *c = &conns[i];
            if (!c->used || c->state == TCP_LISTEN)
                continue;
            busy = 1;
            if (c->owner == ORPHAN && orphan_done(c)) {
                conn_release(c);
                continue;
            }
            if (c->state == TCP_CLOSED)
                continue;

            if (c->pending_flags & SYN) {
                if (pit_ticks() - c->last_send < ms_ticks(SYN_RTO_MS))
                    continue;
                if (c->retries >= SYN_RETRIES) {
                    fail(c);
                    continue;
                }
                tcp_out(c, c->state == TCP_SYN_RECEIVED ? (SYN | ACK) : SYN,
                        c->snd_una, 0, 0);
                c->last_send = pit_ticks();
                c->retries++;
                continue;
            }

            if (c->ack_owed)
                send_ack(c);             /* the delayed ACK */
            if (c->timer_on && tick_due(c->timer_due)) {
                on_timeout(c);
                if (c->state == TCP_CLOSED)
                    continue;
            }
            persist(c);
            tcp_push(c);
        }
        irq_restore(irq);
    }
}

void tcp_init(void)
{
    task_create("tcpd", tcpd, 0);
}

void tcp_dump(void)
{
    int shown = 0;
    for (int i = 0; i < TCP_CONNS; i++) {
        struct tcp_conn *c = &conns[i];
        if (!c->used)
            continue;
        printk("  %d  port %u  %s", i, c->local_port, state_name[c->state]);
        if (c->state != TCP_LISTEN) {
            printk("  <-> ");
            net_print_ip(c->remote_ip);
            printk(":%u  received %u B of %u KiB", c->remote_port,
                   c->rx.len, c->rx.size / 1024);
            if (c->nooo)
                printk(" (+%d runs)", c->nooo);
            printk("  in flight %u B  cwnd %u B  rtt %u ms",
                   c->snd_max - c->snd_una, c->cwnd, c->srtt);
            if (c->owner == ORPHAN)
                printk("  closed");
        }
        printk("\n");
        shown++;
    }
    if (!shown)
        printk("no TCP connections\n");
}
