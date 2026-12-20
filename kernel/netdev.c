/* The network card layer: one name, several drivers
 *
 * Exactly the same idea as blk.c for disks. Until now the network code
 * asked for the RTL8139 directly, and that showed in every line that
 * needed a MAC address. There is more than one kind of card, though,
 * and they differ in everything: the RTL8139 is configured through I/O
 * ports and has one ring of bytes, the e1000 has registers in memory
 * and two rings of descriptors, and VirtIO uses split queues. To ARP
 * and IP that makes no difference whatsoever.
 *
 * The order of attempts goes from newer to older: when a machine has
 * both cards, it is better to take the one that can do more.
 *
 * A laptop has a cable card AND a radio, and often a USB card in a
 * docking station besides. The machine's own card is the one used
 * while its cable works; with the cable out, or a cable that gets no
 * answer from DHCP, the network goes over Wi-Fi once it has joined a
 * network, or over the USB card - and back to the cable when one is
 * plugged in. The first laptop this ran on had its Wi-Fi up and joined
 * and still no network: everything was sent down a cable card with no
 * cable in it. netdev_choose decides; the DHCP thread asks it.
 */

#include "include/netdev.h"
#include "include/net.h"
#include "include/rtl8139.h"
#include "include/e1000.h"
#include "include/virtio_net.h"
#include "include/usbnet.h"
#include "include/rtl8168.h"
#include "include/iwlwifi.h"
#include "include/pit.h"
#include "include/printk.h"

#define NIC_NONE    0
#define NIC_E1000   NET_CARD_E1000
#define NIC_VIRTIO  NET_CARD_VIRTIO
#define NIC_RTL8139 NET_CARD_RTL8139
#define NIC_RTL8168 NET_CARD_RTL8168
#define NIC_USB     NET_CARD_USB
#define NIC_WIFI    NET_CARD_WIFI

#define TICKS_S 100                 /* pit_ticks() a second */
/* How long a cable has to stay out before the network leaves it: a
   PHY that has just been reset reads "no link" for a second or two
   while it agrees a speed, and a cable plugged in at boot is not to
   send the machine off to another network and back */
#define CABLE_WAIT 5

static int primary;                 /* the machine's own card */
static int have_usb, have_wifi;     /* and the others it can go over */
static volatile int nic;            /* the card in use now */

static int gave_up;                 /* the own card's DHCP got no answer */
static int primary_link = -2;       /* as last seen (-2: not yet) */
static uint32_t down_since;         /* when its cable went out */

int netdev_init(void)
{
    if (primary)
        return 1;
    if (e1000_init())
        primary = NIC_E1000;
    else if (virtio_net_init())
        primary = NIC_VIRTIO;
    else if (rtl8139_init())
        primary = NIC_RTL8139;
    else if (rtl8168_init())
        primary = NIC_RTL8168;
    /* And the one in the socket: a machine with a card of its own
       keeps using it, and has the docking station's to turn to; a
       machine with nothing else reaches the network through it. */
    if (usbnet_init()) {
        have_usb = 1;
        if (!primary)
            primary = NIC_USB;
    }
    /* And the radio: it carries nothing until it has joined a network
       (iwlwifi_link says when) */
    if (iwlwifi_present()) {
        have_wifi = 1;
        if (!primary)
            primary = NIC_WIFI;
    }
    nic = primary;
    return nic != NIC_NONE;
}

int netdev_present(void)
{
    return nic != NIC_NONE;
}

static const char *name_of(int c)
{
    switch (c) {
    case NIC_E1000:   return "e1000";
    case NIC_VIRTIO:  return "VirtIO-net";
    case NIC_RTL8139: return "RTL8139";
    case NIC_RTL8168: return "RTL8168";
    case NIC_USB:     return "USB (RNDIS)";
    case NIC_WIFI:    return "Wi-Fi (Intel 3160)";
    default:          return "none";
    }
}

static int link_of(int c)
{
    switch (c) {
    case NIC_WIFI:    return iwlwifi_link();
    case NIC_RTL8168: return rtl8168_link();
    case NIC_RTL8139: return rtl8139_link();
    case NIC_E1000:   return e1000_link();
    default:          return -1;
    }
}

const char *netdev_name(void)
{
    return name_of(nic);
}

const char *netdev_primary_name(void)
{
    return name_of(primary);
}

int netdev_primary_link(void)
{
    return link_of(primary);
}

int netdev_on_primary(void)
{
    return nic == primary;
}

int netdev_is_wifi(void)
{
    return nic == NIC_WIFI;
}

const uint8_t *netdev_mac(void)
{
    static const uint8_t zeros[6];
    switch (nic) {
    case NIC_E1000:   return e1000_mac();
    case NIC_VIRTIO:  return virtio_net_mac();
    case NIC_RTL8139: return rtl8139_mac();
    case NIC_RTL8168: return rtl8168_mac();
    case NIC_USB:     return usbnet_mac();
    case NIC_WIFI:    return iwlwifi_mac();
    default:            return zeros;
    }
}

int netdev_send(const void *frame, uint16_t len)
{
    switch (nic) {
    case NIC_E1000:   return e1000_send(frame, len);
    case NIC_VIRTIO:  return virtio_net_send(frame, len);
    case NIC_RTL8139: return rtl8139_send(frame, len);
    case NIC_RTL8168: return rtl8168_send(frame, len);
    case NIC_USB:     return usbnet_send(frame, len);
    case NIC_WIFI:    return iwlwifi_send(frame, len);
    default:            return -1;
    }
}

void net_rx_from(int card, const uint8_t *frame, uint16_t len)
{
    if (card == nic)
        net_rx(frame, len);
}

uint32_t netdev_rx_packets(void)
{
    switch (nic) {
    case NIC_E1000:   return e1000_rx_packets();
    case NIC_VIRTIO:  return virtio_net_rx_packets();
    case NIC_RTL8139: return rtl8139_rx_packets();
    case NIC_RTL8168: return rtl8168_rx_packets();
    case NIC_USB:     return usbnet_rx_packets();
    case NIC_WIFI:    return iwlwifi_rx_packets();
    default:            return 0;
    }
}

uint32_t netdev_tx_packets(void)
{
    switch (nic) {
    case NIC_E1000:   return e1000_tx_packets();
    case NIC_VIRTIO:  return virtio_net_tx_packets();
    case NIC_RTL8139: return rtl8139_tx_packets();
    case NIC_RTL8168: return rtl8168_tx_packets();
    case NIC_USB:     return usbnet_tx_packets();
    case NIC_WIFI:    return iwlwifi_tx_packets();
    default:            return 0;
    }
}

int netdev_link(void)
{
    return link_of(nic);
}

void netdev_dhcp_result(int answered)
{
    if (nic == primary)
        gave_up = !answered;
    /* The network layer saw nothing for it: what the card saw */
    if (!answered && nic == NIC_RTL8168)
        rtl8168_report();
}

int netdev_choose(void)
{
    if (nic == NIC_NONE)
        return 0;
    uint32_t now = pit_ticks();
    int pl = link_of(primary);
    if (pl == 0 && primary_link != 0)
        down_since = now;
    /* A cable plugged in is a cable to try again, whatever its card
       got from DHCP before */
    if (pl > 0 && primary_link == 0)
        gave_up = 0;
    primary_link = pl;

    int want = primary;
    int out = pl == 0 && now - down_since >= CABLE_WAIT * TICKS_S;
    if (out || gave_up) {
        /* Wi-Fi first: joining a network is something a person did;
           a USB card says nothing of its cable and may have none */
        if (have_wifi && primary != NIC_WIFI && iwlwifi_link() == 1)
            want = NIC_WIFI;
        else if (have_usb && primary != NIC_USB)
            want = NIC_USB;
    }
    if (want == nic)
        return 0;
    if (want == primary)
        printk("[net] the network goes over %s again\n", name_of(want));
    else if (out)
        printk("[net] the cable is not connected: the network goes over "
               "%s\n", name_of(want));
    else
        printk("[net] %s got no answer from DHCP: the network goes over "
               "%s\n", name_of(primary), name_of(want));
    nic = want;
    return 1;
}
