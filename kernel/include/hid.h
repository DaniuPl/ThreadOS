#ifndef THREADOS_HID_H
#define THREADOS_HID_H

#include <stdint.h>

/* HID report descriptors (kernel/hid.c): where in a report each input
   value lies and what it means, which usages a report says are down,
   and the value it gives an axis. Enough for keys - keyboards, media
   keys - and for a mouse; not for joysticks. */

#define HID_FIELDS 32
#define HID_USAGES 16

#define HID_PAGE_DESKTOP  0x01
#define HID_PAGE_KEYBOARD 0x07
#define HID_PAGE_BUTTON   0x09
#define HID_PAGE_CONSUMER 0x0C

/* Generic desktop usages, as page << 16 | usage */
#define HID_DESKTOP_X     0x00010030u
#define HID_DESKTOP_Y     0x00010031u
#define HID_DESKTOP_WHEEL 0x00010038u

struct hid_field {
    uint8_t report_id;          /* 0 = the reports carry no id */
    uint8_t array;              /* each value names a usage (vs one per usage) */
    uint8_t relative;           /* a change since the last report (a mouse's
                                   movement), not a position */
    uint8_t size;               /* bits per value */
    uint8_t count;              /* how many values */
    uint16_t bit;               /* the first value's place, after the id byte */
    uint16_t page;
    uint16_t umin, umax;        /* the usages as a range (umax >= umin), */
    uint8_t nusages;            /* or as a list */
    uint16_t usages[HID_USAGES];
    uint16_t upage[HID_USAGES]; /* a usage's own page, when it gave one */
    int32_t lmin, lmax;
};

struct hid_map {
    int nfields;
    int ids;                    /* the reports start with an id byte */
    struct hid_field f[HID_FIELDS];
};

/* 0 = understood (possibly with no input fields at all), -1 = not a
   descriptor this parser can follow */
int hid_parse(const uint8_t *desc, int len, struct hid_map *m);

/* Does the map have any field with usages on this page? */
int hid_has_page(const struct hid_map *m, uint16_t page);

/* The usages a report says are down, as page << 16 | usage: buttons
   whose bit is set, and the usages an array names. Returns how many
   were written (at most max). */
int hid_pressed(const struct hid_map *m, const uint8_t *report, int len,
                uint32_t *out, int max);

/* The value a report gives one usage of a variable field - an axis, a
   wheel. 1 = this report carries it: *out has the value and, when
   'relative' is not null, *relative says whether it is a movement. */
int hid_value(const struct hid_map *m, const uint8_t *report, int len,
              uint32_t usage, int32_t *out, int *relative);

#endif
