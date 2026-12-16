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
 */

#include "include/netdev.h"
#include "include/rtl8139.h"
#include "include/e1000.h"
#include "include/virtio_net.h"
#include "include/usbnet.h"
#include "include/rtl8168.h"
#include "include/iwlwifi.h"

enum { NIC_NONE, NIC_E1000, NIC_VIRTIO, NIC_RTL8139, NIC_RTL8168, NIC_USB,
       NIC_WIFI };

static int nic;

int netdev_init(void)
{
    if (nic)
        return 1;
    if (e1000_init())
        nic = NIC_E1000;
    else if (virtio_net_init())
        nic = NIC_VIRTIO;
    else if (rtl8139_init())
        nic = NIC_RTL8139;
    else if (rtl8168_init())
        nic = NIC_RTL8168;
    /* And last the one in the socket: a machine with a card of its own
       keeps using it, and a machine with nothing else can still reach
       the network through a docking station. */
    else if (usbnet_init())
        nic = NIC_USB;
    /* And the radio, when there is no wire at all: it carries nothing
       until it has joined a network (netdev_link says when) */
    else if (iwlwifi_present())
        nic = NIC_WIFI;
    return nic != NIC_NONE;
}

int netdev_present(void)
{
    return nic != NIC_NONE;
}

const char *netdev_name(void)
{
    switch (nic) {
    case NIC_E1000:   return "e1000";
    case NIC_VIRTIO:  return "VirtIO-net";
    case NIC_RTL8139: return "RTL8139";
    case NIC_RTL8168: return "RTL8168";
    case NIC_USB:     return "USB (RNDIS)";
    case NIC_WIFI:    return "Wi-Fi (Intel 3160)";
    default:            return "none";
    }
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
    switch (nic) {
    case NIC_WIFI:    return iwlwifi_link();
    case NIC_RTL8168: return rtl8168_link();
    case NIC_RTL8139: return rtl8139_link();
    case NIC_E1000:   return e1000_link();
    default:          return -1;
    }
}
