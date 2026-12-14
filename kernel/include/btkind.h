#ifndef THREADOS_BTKIND_H
#define THREADOS_BTKIND_H

#include <stdint.h>

/* What a Bluetooth device nearby is, when it does not say its name
   (kernel/btkind.c): from what it advertises - its appearance, the
   maker in its manufacturer data, a service of note - or from its class
   of device. The bytes are the device's, and are read, never trusted. */

struct bt_traits {
    uint16_t appearance;        /* GAP's appearance; 0: none said */
    uint16_t maker;             /* manufacturer data's company; 0xFFFF: none */
    uint8_t maker_type;         /* the byte after it: what the maker means */
    uint16_t service;           /* a 16-bit service of note; 0: none */
};

void btkind_clear(struct bt_traits *t);

/* Advertising data (or an extended inquiry result): length, type and
   data, over and over; names are left to the caller */
void btkind_ad(struct bt_traits *t, const uint8_t *ad, int len);

/* What it is, in a lowercase English word ("headphones"), and whose
   ("Apple"), from the traits or a classic device's class (cod, 0:
   none); either may come back 0 */
void btkind_of(const struct bt_traits *t, uint32_t cod, const char **kind,
               const char **maker);

/* The two as a label for a person - "Apple headphones", "Headphones",
   "Samsung device" - in the words tr gives (kernel/locale.c's
   locale_text; 0: English). The length written; 0 when there is
   nothing to say. */
int btkind_text(char *out, int room, const char *kind, const char *maker,
                const char *(*tr)(const char *));

/* A name as the device sent it, made fit to show: whole UTF-8
   characters as they are, a broken or cut-off one and every control
   character as '?', up to the first zero byte. The length written. */
int btkind_name(char *out, int room, const uint8_t *src, int n);

#endif
