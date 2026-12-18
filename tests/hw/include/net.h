#ifndef HW_NET_H
#define HW_NET_H
#include <stdint.h>
void net_rx(const void *frame, uint16_t len);
/* The driver hands frames up with its card's number (kernel/include/net.h) */
#define NET_CARD_RTL8168 4
void net_rx_from(int card, const void *frame, uint16_t len);
#endif
