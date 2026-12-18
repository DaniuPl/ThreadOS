#ifndef THREADOS_BT_INFO_H
#define THREADOS_BT_INFO_H

#include <stdint.h>

/* What a program is told about Bluetooth (SYS64_BT). The same layout
   is in user/ubt.h, which is what programs include: a program cannot
   reach the kernel's headers, so the two have to be kept alike.
   Every device the kernel keeps (DEVICES_MAX in bt.c): Settings
   scrolls its list, and a crowded room is the one where the device
   wanted is somewhere down it. */
#define BT_INFO_DEVICES 64

struct bt_info {
    int32_t present;
    int32_t scanning;           /* a search is running right now */
    int32_t found;              /* devices heard in the last search */
    char why[96];               /* when there is no adapter */
    char address[18];
    char name[32];
    char version[40];
    char dev_addr[BT_INFO_DEVICES][18];
    char dev_name[BT_INFO_DEVICES][32];
    int32_t dev_rssi[BT_INFO_DEVICES];
    int32_t dev_paired[BT_INFO_DEVICES];  /* a link key is kept for it;
                                             2: and it is connected */
    int32_t pair_state;         /* BT_PAIR_*: 0 none, 1 connecting, 2 the
                                   number to confirm, 3 bonding, 4 paired,
                                   5 failed */
    uint32_t pair_number;       /* the six digits both devices show */
    char pair_name[32];
    char pair_why[96];
    /* What a device with no name says it is, for its row instead of
       its address: "Apple headphones", in the system's language */
    char dev_kind[BT_INFO_DEVICES][32];
    /* The rows from here on are devices paired that the last search
       did not hear (after a restart, before any search, every one):
       listed from what is kept on the disk, with no signal to show */
    int32_t kept_from;
};

#endif
