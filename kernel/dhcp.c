/* The DHCP client
 *
 * Instead of a hardcoded address the system asks the network for one:
 *   DISCOVER (broadcast) -> OFFER -> REQUEST -> ACK
 * From the answer we take the address (yiaddr) and the options: the
 * netmask (1), the gateway (3) and the DNS server (6). Without this
 * ThreadOS would only work in QEMU's user network, where the addresses
 * are known up front.
 *
 * DHCP runs over UDP (68 -> 67), so it uses the stack's ordinary
 * sockets. Until we have an address, packets have to go out as
 * broadcasts and with the source address 0.0.0.0 - hence
 * net_udp_send_raw() instead of net_udp_send().
 */

#include "include/dhcp.h"
#include "include/net.h"
#include "include/netdev.h"
#include "include/task.h"
#include "include/pit.h"
#include "include/printk.h"
#include "include/string.h"

#define DHCP_CLIENT_PORT 68
#define DHCP_SERVER_PORT 67

#define BOOTREQUEST 1
#define BOOTREPLY   2

#define DHCP_DISCOVER 1
#define DHCP_OFFER    2
#define DHCP_REQUEST  3
#define DHCP_ACK      5
#define DHCP_NAK      6

#define OPT_SUBNET    1
#define OPT_ROUTER    3
#define OPT_DNS       6
#define OPT_REQUESTED 50
#define OPT_LEASE     51
#define OPT_MSGTYPE   53
#define OPT_SERVERID  54
#define OPT_PARAMLIST 55
#define OPT_END       255

#define BOOTP_FIXED   236            /* the fixed part of the packet (before the options) */
#define PKT_MAX       548
#define MAGIC_COOKIE  0x63825363u

static const uint8_t bcast_mac[6] = { 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF };

static uint32_t lease_s;             /* the last lease's length, seconds */

static void put32be(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v >> 24);
    p[1] = (uint8_t)(v >> 16);
    p[2] = (uint8_t)(v >> 8);
    p[3] = (uint8_t)v;
}

static uint32_t get32be(const uint8_t *p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}

/* Assembles the fixed part of the packet; returns the offset of the
   first option */
static int bootp_header(uint8_t *pkt, uint32_t xid)
{
    memset(pkt, 0, PKT_MAX);
    pkt[0] = BOOTREQUEST;
    pkt[1] = 1;                      /* Ethernet */
    pkt[2] = 6;                      /* hardware address length */
    put32be(pkt + 4, xid);
    pkt[10] = 0x80;                  /* the broadcast flag: answer by broadcast
                                        (we have no address yet, so we
                                        would not receive a unicast
                                        packet) */
    memcpy(pkt + 28, netdev_mac(), 6);
    put32be(pkt + BOOTP_FIXED, MAGIC_COOKIE);
    return BOOTP_FIXED + 4;
}

/* Looks up an option in the packet; returns a pointer to the data or 0 */
static const uint8_t *find_option(const uint8_t *pkt, int len, uint8_t want,
                                  uint8_t *out_len)
{
    int i = BOOTP_FIXED + 4;
    while (i + 1 < len) {
        uint8_t code = pkt[i];
        if (code == OPT_END)
            break;
        if (code == 0) {             /* padding */
            i++;
            continue;
        }
        uint8_t olen = pkt[i + 1];
        if (i + 2 + olen > len)
            break;
        if (code == want) {
            if (out_len)
                *out_len = olen;
            return pkt + i + 2;
        }
        i += 2 + olen;
    }
    return 0;
}

static uint8_t option_msgtype(const uint8_t *pkt, int len)
{
    uint8_t olen;
    const uint8_t *p = find_option(pkt, len, OPT_MSGTYPE, &olen);
    return (p && olen == 1) ? *p : 0;
}

static uint32_t option_ip(const uint8_t *pkt, int len, uint8_t code)
{
    uint8_t olen;
    const uint8_t *p = find_option(pkt, len, code, &olen);
    return (p && olen >= 4) ? get32be(p) : 0;
}

/* Waits for a server answer with our xid and of the requested type */
static int wait_reply(int sock, uint8_t *pkt, uint32_t xid, uint8_t want,
                      uint32_t timeout_ms)
{
    uint32_t waited = 0;
    while (waited < timeout_ms) {
        int n = net_udp_recv(sock, -1, 0, 0, pkt, PKT_MAX, 200);
        waited += 200;
        if (n < BOOTP_FIXED + 4)
            continue;
        if (pkt[0] != BOOTREPLY || get32be(pkt + 4) != xid)
            continue;
        uint8_t type = option_msgtype(pkt, n);
        if (type == want)
            return n;
        if (type == DHCP_NAK)
            return -1;
    }
    return -1;
}

int dhcp_configure(void)
{
    static uint8_t pkt[PKT_MAX];     /* .bss - too large for a thread stack (8 KiB) */

    int sock = net_udp_open(DHCP_CLIENT_PORT, -1);
    if (sock < 0) {
        printk("[net] DHCP: no free socket\n");
        return 0;
    }

    /* The xid has to tell our exchanges apart from other people's - it
   mixes the MAC with the clock */
    const uint8_t *mac = netdev_mac();
    uint32_t xid = (uint32_t)(mac[3] << 24 | mac[4] << 16 | mac[5] << 8) ^
                   (pit_ticks() * 2654435761u);

    for (int attempt = 0; attempt < 3; attempt++) {
        /* --- DISCOVER --- */
        int o = bootp_header(pkt, xid);
        pkt[o++] = OPT_MSGTYPE;
        pkt[o++] = 1;
        pkt[o++] = DHCP_DISCOVER;
        pkt[o++] = OPT_PARAMLIST;
        pkt[o++] = 3;
        pkt[o++] = OPT_SUBNET;
        pkt[o++] = OPT_ROUTER;
        pkt[o++] = OPT_DNS;
        pkt[o++] = OPT_END;

        net_udp_send_raw(0, 0xFFFFFFFFu, bcast_mac, DHCP_CLIENT_PORT,
                         DHCP_SERVER_PORT, pkt, (uint16_t)o);

        int n = wait_reply(sock, pkt, xid, DHCP_OFFER, 2000);
        if (n < 0)
            continue;                /* no offer - try again */

        uint32_t offered = get32be(pkt + 16);          /* yiaddr */
        uint32_t server = option_ip(pkt, n, OPT_SERVERID);

        /* --- REQUEST --- */
        o = bootp_header(pkt, xid);
        pkt[o++] = OPT_MSGTYPE;
        pkt[o++] = 1;
        pkt[o++] = DHCP_REQUEST;
        pkt[o++] = OPT_REQUESTED;
        pkt[o++] = 4;
        put32be(pkt + o, offered);
        o += 4;
        if (server) {
            pkt[o++] = OPT_SERVERID;
            pkt[o++] = 4;
            put32be(pkt + o, server);
            o += 4;
        }
        pkt[o++] = OPT_PARAMLIST;
        pkt[o++] = 3;
        pkt[o++] = OPT_SUBNET;
        pkt[o++] = OPT_ROUTER;
        pkt[o++] = OPT_DNS;
        pkt[o++] = OPT_END;

        net_udp_send_raw(0, 0xFFFFFFFFu, bcast_mac, DHCP_CLIENT_PORT,
                         DHCP_SERVER_PORT, pkt, (uint16_t)o);

        n = wait_reply(sock, pkt, xid, DHCP_ACK, 2000);
        if (n < 0)
            continue;

        uint32_t ip = get32be(pkt + 16);
        uint32_t mask = option_ip(pkt, n, OPT_SUBNET);
        uint32_t gw = option_ip(pkt, n, OPT_ROUTER);
        uint32_t dns = option_ip(pkt, n, OPT_DNS);
        lease_s = option_ip(pkt, n, OPT_LEASE);
        if (!ip)
            continue;
        if (!mask)
            mask = IP4(255, 255, 255, 0);

        net_udp_close(sock, -1);
        net_set_config(ip, mask, gw, dns);

        printk("[net] DHCP: granted ");
        net_print_ip(ip);
        printk(", gateway ");
        net_print_ip(gw);
        printk(", DNS ");
        net_print_ip(dns);
        printk("\n");
        return 1;
    }

    net_udp_close(sock, -1);
    return 0;
}

/* The client's thread, for as long as the machine runs.
 *
 * It used to ask once: five seconds for the cable, three tries of two
 * seconds each, and then the address QEMU's own network uses - for
 * good. A laptop whose router answered a moment later, or whose cable
 * went in after start-up, stayed on 10.0.2.15, an address that leads
 * nowhere outside QEMU, and no page loaded until the next restart. So
 * while there is no lease it keeps asking - every five seconds at
 * first, every thirty after a while - and it asks again at once when
 * the cable comes back, when dhcp_start is called again (a Wi-Fi
 * network was joined), and when half of the lease has run out.
 *
 * The fallback stays as it was for a network that never answers: an
 * address to be going on with, given after ten seconds without one.
 * Every failure is said in the log with the frames the card has sent
 * and received - on a laptop that gets no address, "received 0" and
 * "received 300" are two different broken things.
 */
static volatile int kicked;
static int running;

#define TICKS_S 100                  /* pit_ticks() a second */

/* And what those were: an answer that came and was not taken shows up
   as IPv4 for another address, with the last one's addresses and ports
   - from a laptop's screen, the one thing that tells it from an answer
   that never came */
static void say_counts(void)
{
    struct net_rx_kinds k;
    net_rx_kinds(&k);
    printk(" (the card has sent %u frames and received %u: %u ARP, "
           "%u IPv4, %u of other kinds",
           netdev_tx_packets(), netdev_rx_packets(), k.arp, k.ip, k.other);
    if (k.ip_others) {
        printk("; %u IPv4 for other addresses, the last from ",
               k.ip_others);
        net_print_ip(k.last_src);
        printk(" to ");
        net_print_ip(k.last_dst);
        if (k.last_proto == 17 || k.last_proto == 6)
            printk(", %s %u to %u", k.last_proto == 17 ? "UDP" : "TCP",
                   k.last_sport, k.last_dport);
        else
            printk(", protocol %u", k.last_proto);
    }
    /* Neither ARP nor IPv4 on a home network: a switch's loop check, a
       powerline adapter, IPv6 - or frames misread. Which, the last one
       says. */
    if (k.other) {
        static const uint8_t all[6] = { 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF };
        printk("; the last of another kind type %x from ", k.other_type);
        net_print_mac(k.other_src);
        printk(" to ");
        if (!memcmp(k.other_dst, all, 6))
            printk("everybody");
        else
            net_print_mac(k.other_dst);
    }
    printk(")");
}

static void dhcp_thread(void *arg)
{
    (void)arg;
    uint32_t start = pit_ticks();
    uint32_t next = start;           /* when to ask next */
    uint32_t gap = 5;                /* seconds between tries, no lease */
    int want = 1;                    /* is there anything to ask */
    int leased = 0;
    int was = netdev_link();

    for (;;) {
        uint32_t now = pit_ticks();
        /* Another card to go over (kernel/netdev.c): the cable pulled
           out with Wi-Fi joined, or plugged in again. Another card is
           another network as far as anything here knows, so what was
           leased or fallen back to is let go, and the new one is asked
           from the start - its link as it is now, not news */
        if (netdev_choose()) {
            net_set_config(0, 0, 0, 0);
            start = now;
            next = now;
            gap = 5;
            want = 1;
            leased = 0;
            was = netdev_link();
        }
        int link = netdev_link();

        if (link != was) {
            if (link > 0) {
                /* A cable plugged in may be a different network: what
                   the last one leased says nothing about this one */
                printk("[net] the cable is connected\n");
                want = 1;
                next = now;
                gap = 5;
            } else if (link == 0) {
                printk("[net] the cable was pulled out\n");
            }
            was = link;
        }
        if (kicked) {
            kicked = 0;
            want = 1;
            next = now;
            gap = 5;
        }

        if (link == 0) {
            /* Nothing to ask without a cable. A real PHY needs a few
               seconds to agree a speed with the other end, so the
               fallback waits ten for it */
            if (!net_configured() && now - start > 10 * TICKS_S) {
                net_use_fallback();
                printk("[net] DHCP: no cable, using the fallback address ");
                net_print_ip(net_ip());
                printk(" until one is connected\n");
            }
            task_sleep(200);
            continue;
        }

        if (want && (int32_t)(now - next) >= 0) {
            int answered = dhcp_configure();
            netdev_dhcp_result(answered);
            if (answered) {
                leased = 1;
                gap = 5;
                /* Asked again when half of the lease is gone, which is
                   when RFC 2131 has a client renew; a lease of more
                   than a day is renewed daily all the same */
                if (lease_s && lease_s != 0xFFFFFFFFu) {
                    uint32_t half = lease_s / 2;
                    if (half > 86400)
                        half = 86400;
                    if (half < 30)
                        half = 30;
                    next = pit_ticks() + half * TICKS_S;
                } else {
                    want = 0;                /* given for good */
                }
            } else {
                if (!net_configured()) {
                    net_use_fallback();
                    printk("[net] DHCP: no answer, using the fallback "
                           "address ");
                    net_print_ip(net_ip());
                } else {
                    printk("[net] DHCP: no answer%s",
                           leased ? " to the renewal" : "");
                }
                say_counts();
                printk(", asking again in %u s\n", gap);
                next = pit_ticks() + gap * TICKS_S;
                if (gap < 30)
                    gap = gap * 2 > 30 ? 30 : gap * 2;
            }
        }
        task_sleep(200);
    }
}

void dhcp_start(void)
{
    /* One thread: a second call (a Wi-Fi network joined) only has the
       one there is ask again */
    if (running) {
        kicked = 1;
        return;
    }
    running = 1;
    task_create("dhcp", dhcp_thread, 0);
}
