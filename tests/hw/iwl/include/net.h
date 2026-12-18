/* The network stack, for the model: what the driver hands up is kept */
#ifndef HW_IWL_NET_H
#define HW_IWL_NET_H
#include <stdint.h>
void net_rx(const uint8_t *frame, uint16_t len);
/* The driver hands frames up with its card's number (kernel/include/net.h) */
#define NET_CARD_WIFI 6
void net_rx_from(int card, const uint8_t *frame, uint16_t len);
#endif
