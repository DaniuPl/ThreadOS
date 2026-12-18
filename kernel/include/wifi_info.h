#ifndef THREADOS_WIFI_INFO_H
#define THREADOS_WIFI_INFO_H

#include <stdint.h>

/* What a program is told about Wi-Fi (SYS64_WIFI). The same layout is
   in user/uwifi.h, which is what programs include: a program cannot
   reach the kernel's headers, so the two have to be kept alike. */
#define WIFI_INFO_NETS 16

#define WIFI_SEC_OPEN 0
#define WIFI_SEC_WEP  1
#define WIFI_SEC_WPA  2
#define WIFI_SEC_WPA2 3

/* SYS64_WIFI WIFI_JOIN's argument */
struct wifi_join {
    char ssid[33];
    char password[64];
};

struct wifi_net {
    char ssid[33];              /* "" when the network hides its name */
    char bssid[18];
    int8_t rssi;                /* dBm */
    uint8_t channel;
    uint8_t security;           /* WIFI_SEC_* */
    uint8_t saved;              /* joined before: kept, joined by itself */
};

struct wifi_info {
    int32_t present;            /* the driver has a card */
    int32_t ready;              /* ...up, and able to scan */
    int32_t scanning;           /* a scan is running right now */
    int32_t found;              /* networks in the last scan; -1 = none yet */
    int32_t recorded;           /* the list is 'wifi test's recorded frames */
    char card[40];
    char state[32];
    char mac[18];
    char error[96];
    struct wifi_net net[WIFI_INFO_NETS];   /* the loudest first */
    int32_t link;               /* 0 not joined, 1 joining, 2 keys, 3 joined */
    char joined[33];            /* the network joined or being joined */
    char join_error[160];       /* why the last join did not happen */
    char crash[160];            /* the firmware's last crash, after which
                                   the card was started again */
};

#endif
