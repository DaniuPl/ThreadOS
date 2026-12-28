/* What HID reports do: keys, media keys and a pointer
 *
 * A key is a key whichever road it came by - a USB keyboard's boot
 * report, a report a USB device described itself, a Bluetooth
 * keyboard's notification - and a movement is a movement. So every
 * road ends here, in one table of characters and one call into the
 * mouse: a program cannot tell which keyboard was pressed, and should
 * not have to. This was the USB keyboard driver's own until Bluetooth
 * keyboards needed exactly the same thing.
 */

#include <stdint.h>
#include "include/hidin.h"
#include "include/backlight.h"
#include "include/keyboard.h"
#include "include/kbdmap.h"
#include "include/mouse.h"

/* A HID usage code -> our character. The table covers what matters on
   a boot keyboard; the rest is ignored. */
static const char hid_map[0x40] = {
    0, 0, 0, 0, 'a', 'b', 'c', 'd', 'e', 'f', 'g', 'h', 'i', 'j', 'k', 'l',
    'm', 'n', 'o', 'p', 'q', 'r', 's', 't', 'u', 'v', 'w', 'x', 'y', 'z',
    '1', '2', '3', '4', '5', '6', '7', '8', '9', '0',
    '\n', 27, '\b', '\t', ' ', '-', '=', '[', ']', '\\', 0, ';', '\'',
    '`', ',', '.', '/', 0,
};

static const char hid_map_shift[0x40] = {
    0, 0, 0, 0, 'A', 'B', 'C', 'D', 'E', 'F', 'G', 'H', 'I', 'J', 'K', 'L',
    'M', 'N', 'O', 'P', 'Q', 'R', 'S', 'T', 'U', 'V', 'W', 'X', 'Y', 'Z',
    '!', '@', '#', '$', '%', '^', '&', '*', '(', ')',
    '\n', 27, '\b', '\t', ' ', '_', '+', '{', '}', '|', 0, ':', '"',
    '~', '<', '>', '?', 0,
};

/* Keys with no ASCII equivalent - the same codes as with PS/2
   (extended_key() in kernel/kbdmap.c), with the same ones held */
static char special_key(uint8_t usage, int shift, int ctrl, int alt)
{
    switch (usage) {
    case 0x46: return KEY_SHOT;      /* Print Screen */
    case 0x49: return ctrl ? KEY_COPY : shift ? KEY_PASTE : 0;  /* Insert */
    case 0x4A: return KEY_HOME;
    case 0x4B: return KEY_PGUP;
    case 0x4C: return ctrl && alt ? 0 : KEY_DELETE;
    case 0x4D: return KEY_END;
    case 0x4E: return KEY_PGDN;
    case 0x4F:
        if (ctrl && alt)
            return shift ? KEY_DESK_TAKE_NEXT : KEY_DESK_NEXT;
        return KEY_RIGHT;
    case 0x50:
        if (ctrl && alt)
            return shift ? KEY_DESK_TAKE_PREV : KEY_DESK_PREV;
        return KEY_LEFT;
    case 0x51: return KEY_DOWN;
    case 0x52: return KEY_UP;
    case 0x7F: return KEY_MUTE;      /* where a keyboard has them on its */
    case 0x80: return KEY_VOLUP;     /* own page rather than the media one */
    case 0x81: return KEY_VOLDOWN;
    default:   return 0;
    }
}

void hidin_key(uint8_t usage, uint8_t mods)
{
    int shift = (mods & 0x22) != 0;      /* the left or the right Shift */
    int ctrl  = (mods & 0x11) != 0;
    int alt   = (mods & 0x44) != 0;

    /* The right Alt alone is AltGr: a Polish letter, as on PS/2 */
    if ((mods & 0x40) && !(mods & 0x04) && !ctrl && usage < 0x40) {
        char pl[2];
        if (kbdmap_polish(hid_map[usage], shift, pl)) {
            keyboard_inject(pl[0]);
            keyboard_inject(pl[1]);
            return;
        }
    }

    /* Alt and F1..F12: a console, or with the desktop on a window that is
       closed - just as with PS/2 */
    if (alt && usage >= 0x3A && usage < 0x3A + 12) {
        keyboard_inject_fkey(usage - 0x3A);
        return;
    }
    if (alt && usage == 0x2B) {          /* Alt+Tab */
        keyboard_inject(KEY_NEXTWIN);
        return;
    }

    char c = usage < 0x40 ? (shift ? hid_map_shift[usage] : hid_map[usage])
                          : special_key(usage, shift, ctrl, alt);
    if (!c)
        return;
    /* The same Ctrl+letter keys the PS/2 path knows (kernel/kbdmap.c):
       a program cannot tell which keyboard was pressed, and should not
       have to */
    if (ctrl && c == 'c')
        c = KEY_INTR;
    else if (ctrl && c == 'd')
        c = KEY_EOF;
    else if (ctrl && c == 's')
        c = KEY_SAVE;
    else if (ctrl && c == 'o')
        c = KEY_OPEN;
    else if (ctrl && c == 'f')
        c = KEY_FIND;
    else if (ctrl && c == 'z')
        c = KEY_UNDO;
    else if (ctrl && c == ' ')
        c = KEY_SEARCH;
    else if (ctrl && alt && c == 'l')
        c = KEY_LOCK;
    keyboard_inject(c);
}

void hidin_report(const struct hid_map *m, struct hidin *s,
                  const uint8_t *report, int len)
{
    uint32_t now[HIDIN_DOWN];
    int n = hid_pressed(m, report, len, now, HIDIN_DOWN);
    /* Each report id is a report of its own - the media keys' says
       nothing about the system keys' - so what is down is kept per id */
    uint8_t id = m->ids && len > 0 ? report[0] : 0;
    uint8_t mods = 0;
    int keyboard = 0;
    for (int i = 0; i < m->nfields; i++)
        if (m->f[i].report_id == id && m->f[i].page == HID_PAGE_KEYBOARD)
            keyboard = 1;
    for (int i = 0; i < n; i++)
        if (now[i] >> 16 == HID_PAGE_KEYBOARD &&
            (now[i] & 0xFFFF) >= 0xE0 && (now[i] & 0xFFFF) <= 0xE7)
            mods |= (uint8_t)(1 << ((now[i] & 0xFFFF) - 0xE0));
    /* Shift held on this keyboard is Shift held, for whoever asks
       (a Shift+click) - but only a report that carries the keyboard's
       modifiers may say so: the media keys' report has none of them
       and would let go of a Shift still held */
    if (keyboard)
        kbdmap_usb_mods(mods);
    /* As keys first, then as characters (the order PS/2 gives them in):
       what went down, then what came up - this id's keys that are not
       in this report any more */
    for (int i = 0; i < n; i++) {
        if (now[i] >> 16 != HID_PAGE_KEYBOARD)
            continue;
        int seen = 0;
        for (int j = 0; j < s->ndown; j++)
            if (s->down[j] == now[i] && s->down_id[j] == id)
                seen = 1;
        if (!seen && (now[i] & 0xFFFF) > 3 && (now[i] & 0xFFFF) <= 0xE7)
            keyboard_raw(now[i] & 0xFFFF, 1);
    }
    for (int j = 0; j < s->ndown; j++) {
        if (s->down_id[j] != id || s->down[j] >> 16 != HID_PAGE_KEYBOARD)
            continue;
        int still = 0;
        for (int i = 0; i < n; i++)
            if (now[i] == s->down[j])
                still = 1;
        if (!still && (s->down[j] & 0xFFFF) > 3 &&
            (s->down[j] & 0xFFFF) <= 0xE7)
            keyboard_raw(s->down[j] & 0xFFFF, 0);
    }
    for (int i = 0; i < n; i++) {
        int seen = 0;
        for (int j = 0; j < s->ndown; j++)
            if (s->down[j] == now[i] && s->down_id[j] == id)
                seen = 1;
        if (seen)
            continue;
        uint16_t page = (uint16_t)(now[i] >> 16), usage = (uint16_t)now[i];
        if (page == HID_PAGE_CONSUMER) {
            /* HID Usage Tables, 15: the consumer page */
            if (usage == 0xE9)
                keyboard_inject(KEY_VOLUP);
            else if (usage == 0xEA)
                keyboard_inject(KEY_VOLDOWN);
            else if (usage == 0xE2)
                keyboard_inject(KEY_MUTE);
            else if (usage == 0x6F || usage == 0x70)
                backlight_step(usage == 0x6F);
        } else if (page == HID_PAGE_KEYBOARD) {
            if (usage == 0xE3 || usage == 0xE7)
                keyboard_inject(KEY_MENU);
            else if (usage < 0xE0)
                hidin_key((uint8_t)usage, mods);
        }
    }
    /* This id's keys are now exactly these; the other ids' stay */
    int k = 0;
    for (int j = 0; j < s->ndown; j++)
        if (s->down_id[j] != id) {
            s->down[k] = s->down[j];
            s->down_id[k++] = s->down_id[j];
        }
    for (int i = 0; i < n && k < HIDIN_DOWN; i++) {
        s->down[k] = now[i];
        s->down_id[k++] = id;
    }
    s->ndown = k;

    /* A mouse: its movement since the last report, and the buttons
       held - the buttons are usages 1, 2, 3 of the button page, which
       hid_pressed already gave as "down". An absolute X and Y (a
       tablet, a touch screen) is not a movement and is left alone. */
    int32_t dx = 0, dy = 0, wheel = 0;
    int rel_x = 0, rel_y = 0, rel_w = 0;
    int has_x = hid_value(m, report, len, HID_DESKTOP_X, &dx, &rel_x);
    int has_y = hid_value(m, report, len, HID_DESKTOP_Y, &dy, &rel_y);
    if (!(has_x && rel_x) && !(has_y && rel_y))
        return;
    if (!rel_x)
        dx = 0;
    if (!rel_y)
        dy = 0;
    if (!hid_value(m, report, len, HID_DESKTOP_WHEEL, &wheel, &rel_w) ||
        !rel_w)
        wheel = 0;
    int buttons = 0;
    for (int i = 0; i < n; i++)
        if (now[i] >> 16 == HID_PAGE_BUTTON && (now[i] & 0xFFFF) >= 1 &&
            (now[i] & 0xFFFF) <= 3)
            buttons |= 1 << ((now[i] & 0xFFFF) - 1);
    mouse_inject(dx, dy, buttons, wheel);
}

int hidin_kinds(const struct hid_map *m)
{
    int kinds = 0;
    if (hid_has_page(m, HID_PAGE_KEYBOARD) || hid_has_page(m, HID_PAGE_CONSUMER))
        kinds |= HIDIN_KEYS;
    for (int i = 0; i < m->nfields; i++) {
        const struct hid_field *f = &m->f[i];
        if (f->array || !f->relative)
            continue;
        if (f->page == HID_PAGE_DESKTOP &&
            ((f->umin <= 0x30 && f->umax >= 0x30 && f->umax) ||
             (f->nusages && f->usages[0] == 0x30)))
            kinds |= HIDIN_POINTER;
        for (int k = 0; k < f->nusages; k++)
            if (f->usages[k] == 0x30 &&
                (f->upage[k] ? f->upage[k] : f->page) == HID_PAGE_DESKTOP)
                kinds |= HIDIN_POINTER;
    }
    return kinds;
}
