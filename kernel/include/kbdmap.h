#ifndef THREADOS_KBDMAP_H
#define THREADOS_KBDMAP_H

#include <stdint.h>
#include "keyboard.h"

/* Translating PS/2 scancodes (set 1) into characters
 *
 * A pure state machine: it takes byte after byte and says what came
 * out. It knows nothing about consoles, tasks or the desktop: the
 * decision WHERE a character goes belongs to the caller.
 *
 * The state (Shift, Ctrl, Alt held down, the extended-key prefix) sits
 * inside, because it spreads over several consecutive bytes.
 */

#define KBD_NOTHING  0      /* a prefix, a modifier or a key release */
#define KBD_CHAR     1      /* an ASCII character or a KEY_* control code */
#define KBD_FKEY     2      /* Alt + a function key (the number in *fkey) */

/* Feeds one byte from the driver. Returns one of the constants above. */
int kbdmap_feed(uint8_t scancode, char *out_char, int *fkey);

/* A key may give more than one byte: a Polish letter (AltGr and a, c,
   e, l, n, o, s, x, z - the layout every Polish keyboard is used with)
   is two bytes of UTF-8. After KBD_CHAR the caller asks for the rest;
   1 = one more in *out_char. */
int kbdmap_more(char *out_char);

/* The modifiers held down now, on either keyboard: KBD_MOD_* together.
   A click says what was held with it - Ctrl and a link is a new tab. */
#define KBD_MOD_SHIFT 1
#define KBD_MOD_CTRL  2
#define KBD_MOD_ALT   4
int kbdmap_mods(void);

/* The same byte as a key rather than a character: its HID usage (the
   USB HID Usage Tables' keyboard page - what a USB keyboard sends for
   it), and in *down whether it went down or came up. 0 = a prefix, or
   a key that has no usage. It keeps its own state, apart from
   kbdmap_feed's: both are given every byte. */
int kbdmap_usage(uint8_t scancode, int *down);

/* What the USB keyboard's last report held (its modifier byte) */
void kbdmap_usb_mods(uint8_t mods);

/* The two bytes of UTF-8 for AltGr and an ASCII letter, or 0 when that
   letter has none. Shared with the USB keyboard. */
int kbdmap_polish(char letter, int shift, char out[2]);
/* Off (the 'keyboard' setting us), Right Alt makes nothing of its own
   and kbdmap_polish says 0 for every letter */
void kbdmap_set_polish(int on);

#endif
