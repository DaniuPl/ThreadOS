#ifndef THREADOS_NETDEV_H
#define THREADOS_NETDEV_H

#include <stdint.h>

/* The network card layer
 *
 * The same thing blk.c does for disks: above the drivers there is one
 * name, and which of them answered is a matter for startup. The
 * network code asks for a MAC address and sends frames without knowing
 * whether underneath sits an RTL8139 with I/O ports, an e1000 with
 * registers in memory, or a VirtIO device with split queues.
 *
 * Reception goes the other way: the driver hands each frame to
 * net_rx_from (net.h) with its own number, which passes it on while
 * that card is the one in use.
 */

/* Looks for the cards and starts them; the machine's own is used
   first. 1 = there is a card. */
int netdev_init(void);
int netdev_present(void);

/* Name of the card in use (for messages) */
const char *netdev_name(void);

const uint8_t *netdev_mac(void);
int netdev_send(const void *frame, uint16_t len);
uint32_t netdev_rx_packets(void);
uint32_t netdev_tx_packets(void);

/* Whether the cable has a link: 1, 0, or -1 for a card that does not
   say (a virtual one is always up). DHCP waits for it - a real PHY
   needs seconds to agree a speed with the other end. */
int netdev_link(void);

/* The machine's own card - the cable one, on a laptop - whichever is
   in use: its name, its cable's link, and whether it is the one */
const char *netdev_primary_name(void);
int netdev_primary_link(void);
int netdev_on_primary(void);
int netdev_is_wifi(void);

/* Which card to go over now: the own card while its cable is in and
   DHCP answers it; with the cable out (for a few seconds) or no
   answer, Wi-Fi once it has joined a network, else a USB card; the
   own card again once a cable is plugged in. 1 = it changed (the
   address then belongs to the old network). The DHCP thread asks,
   and says how its asking went. */
int netdev_choose(void);
void netdev_dhcp_result(int answered);

#endif
