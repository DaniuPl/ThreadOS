#ifndef THREADOS_HIDIN_H
#define THREADOS_HIDIN_H

#include <stdint.h>
#include "hid.h"

/* What a HID device's reports do (kernel/hidin.c): keys go where PS/2
   keys go, a movement where the PS/2 mouse's goes. Every road a HID
   device comes by - a USB keyboard's boot report, a report a USB
   device described itself, a Bluetooth keyboard's or mouse's
   notification - ends here. */

#define HIDIN_DOWN 16

/* What a device's reports have said is down, per report id: a report
   says what IS pressed, so a key is new when the last report of the
   same id did not have it */
struct hidin {
    uint32_t down[HIDIN_DOWN];
    uint8_t down_id[HIDIN_DOWN];
    int ndown;
};

/* One key of the keyboard page (usage < 0xE0), pressed with these
   modifiers (the boot report's byte: Ctrl, Shift, Alt, GUI; left in
   the low four bits, right in the high) */
void hidin_key(uint8_t usage, uint8_t mods);

/* One report laid out by its device's descriptor */
void hidin_report(const struct hid_map *m, struct hidin *s,
                  const uint8_t *report, int len);

/* What a descriptor's reports can do: HIDIN_KEYS, HIDIN_POINTER */
#define HIDIN_KEYS    1
#define HIDIN_POINTER 2
int hidin_kinds(const struct hid_map *m);

#endif
