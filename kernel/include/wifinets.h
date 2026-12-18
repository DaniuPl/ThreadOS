#ifndef THREADOS_WIFINETS_H
#define THREADOS_WIFINETS_H

#include <stdint.h>

/* The Wi-Fi networks joined before (kernel/wifinets.c), kept on the
   disk in .wifinets so that the next boot joins them by itself. A
   network is kept by its name with the key WPA2 derives from its
   password (the PMK), never the password itself. */

#define WIFINETS_MAX 8
#define WIFINETS_FILE ".wifinets"

/* Kept after a join: the key, or 0 for an open network. The one
   joined longest ago makes room when all the places are taken. */
void wifinet_remember(const char *ssid, const uint8_t *pmk);

/* -1 not known, 0 known and open, 1 known with its key (copied to pmk
   when pmk is not 0) */
int wifinet_key(const char *ssid, uint8_t *pmk);

/* 0 forgotten, -1 not known */
int wifinet_forget(const char *ssid);

/* How many are kept, and the name of the i-th (0 past the end) */
int wifinet_count(void);
int wifinet_name(int i, char out[33]);

#endif
