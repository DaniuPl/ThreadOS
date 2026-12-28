/* Translating PS/2 scancodes into characters (set 1)
 *
 * Split out of the keyboard driver, because it is the one part of it
 * that depends on nothing: neither on virtual consoles, nor on tasks,
 * nor on the processor. Thanks to that it is a plain state machine,
 * and the decision where a finished character goes stays with the
 * driver (kernel64/keyboard64.c).
 *
 * State has to live here, because one key press spreads over several
 * bytes: the 0xE0 prefix for extended keys, separate press and release
 * codes for the modifiers.
 */

#include "include/kbdmap.h"

#define SC_LSHIFT 0x2A
#define SC_RSHIFT 0x36
#define SC_CTRL   0x1D
#define SC_ALT    0x38
#define SC_TAB    0x0F
#define SC_F1     0x3B          /* F1..F12 lie consecutively from 0x3B */
#define SC_RELEASED 0x80
#define SC_EXTENDED 0xE0

/* The scancode -> ASCII map for the US layout (index = scancode) */
static const char keymap[128] = {
    0, 27, '1', '2', '3', '4', '5', '6', '7', '8', '9', '0', '-', '=', '\b',
    '\t', 'q', 'w', 'e', 'r', 't', 'y', 'u', 'i', 'o', 'p', '[', ']', '\n',
    0 /* ctrl */, 'a', 's', 'd', 'f', 'g', 'h', 'j', 'k', 'l', ';', '\'', '`',
    0 /* lshift */, '\\', 'z', 'x', 'c', 'v', 'b', 'n', 'm', ',', '.', '/',
    0 /* rshift */, '*', 0 /* alt */, ' ',
};

static const char keymap_shift[128] = {
    0, 27, '!', '@', '#', '$', '%', '^', '&', '*', '(', ')', '_', '+', '\b',
    '\t', 'Q', 'W', 'E', 'R', 'T', 'Y', 'U', 'I', 'O', 'P', '{', '}', '\n',
    0, 'A', 'S', 'D', 'F', 'G', 'H', 'J', 'K', 'L', ':', '"', '~',
    0, '|', 'Z', 'X', 'C', 'V', 'B', 'N', 'M', '<', '>', '?',
    0, '*', 0, ' ',
};

/* An extended scancode (after 0xE0) -> our control code */
/* Insert is the only extended key whose meaning depends on what is
   held down with it, so it is decided where the state is known. */
static char extended_key(uint8_t scancode);

static int shift_pressed;
static int ctrl_pressed;
static int alt_pressed;
static int altgr_pressed;              /* the right Alt, E0 38 */

/* --- Polish letters: AltGr and a letter -------------------------------
 *
 * The "Polish (programmer's)" layout - the US keys, and the nine Polish
 * letters on AltGr with the Latin letter nearest them: a c e l n o s,
 * x for ź and z for ż. Each is two bytes of UTF-8, which is what the
 * fonts and every text routine here read. */
static const struct { char key; uint8_t lo[2], up[2]; } polish[] = {
    { 'a', { 0xC4, 0x85 }, { 0xC4, 0x84 } },   /* ą Ą */
    { 'c', { 0xC4, 0x87 }, { 0xC4, 0x86 } },   /* ć Ć */
    { 'e', { 0xC4, 0x99 }, { 0xC4, 0x98 } },   /* ę Ę */
    { 'l', { 0xC5, 0x82 }, { 0xC5, 0x81 } },   /* ł Ł */
    { 'n', { 0xC5, 0x84 }, { 0xC5, 0x83 } },   /* ń Ń */
    { 'o', { 0xC3, 0xB3 }, { 0xC3, 0x93 } },   /* ó Ó */
    { 's', { 0xC5, 0x9B }, { 0xC5, 0x9A } },   /* ś Ś */
    { 'x', { 0xC5, 0xBA }, { 0xC5, 0xB9 } },   /* ź Ź */
    { 'z', { 0xC5, 0xBC }, { 0xC5, 0xBB } },   /* ż Ż */
};

/* Whether Right Alt makes the Polish letters (the 'keyboard' setting:
   pl, the programmer's layout every Polish keyboard is used with, or
   us, where Right Alt is only Alt). Set from the settings' thread and
   read by the keyboard's: a word, written whole. */
static volatile int polish_keys = 1;

void kbdmap_set_polish(int on)
{
    polish_keys = on != 0;
}

int kbdmap_polish(char letter, int shift, char out[2])
{
    if (!polish_keys)
        return 0;
    if (letter >= 'A' && letter <= 'Z') {
        letter = (char)(letter - 'A' + 'a');
        shift = 1;
    }
    for (unsigned i = 0; i < sizeof(polish) / sizeof(polish[0]); i++)
        if (polish[i].key == letter) {
            const uint8_t *b = shift ? polish[i].up : polish[i].lo;
            out[0] = (char)b[0];
            out[1] = (char)b[1];
            return 1;
        }
    return 0;
}

static char more_byte;                 /* the second byte, still to come */
static uint8_t usb_mods;

void kbdmap_usb_mods(uint8_t mods)
{
    usb_mods = mods;
}

int kbdmap_mods(void)
{
    /* (the right Alt alone is AltGr: a letter's, not a modifier's) */
    return ((shift_pressed || (usb_mods & 0x22)) ? KBD_MOD_SHIFT : 0) |
           ((ctrl_pressed || (usb_mods & 0x11)) ? KBD_MOD_CTRL : 0) |
           ((alt_pressed || (usb_mods & 0x04)) ? KBD_MOD_ALT : 0);
}

static int more_waiting;

int kbdmap_more(char *out_char)
{
    if (!more_waiting)
        return 0;
    more_waiting = 0;
    *out_char = more_byte;
    return 1;
}

static char extended_key(uint8_t scancode)
{
    if (scancode == 0x52) {              /* Insert */
        if (ctrl_pressed)
            return KEY_COPY;
        if (shift_pressed)
            return KEY_PASTE;
        return 0;                        /* plain Insert: nothing yet */
    }
    /* Ctrl+Alt and an arrow changes the desktop - the arrow points
       where you are going. With Shift the window that has the focus
       comes along, because a window left behind is a window looked
       for. */
    if (scancode == 0x4B || scancode == 0x4D) {
        if (ctrl_pressed && alt_pressed) {
            if (scancode == 0x4B)
                return shift_pressed ? KEY_DESK_TAKE_PREV : KEY_DESK_PREV;
            return shift_pressed ? KEY_DESK_TAKE_NEXT : KEY_DESK_NEXT;
        }
    }
    /* Print Screen arrives as two extended pairs (E0 2A E0 37); the
       0x2A half is the shift the keyboard sends on its own and means
       nothing here, so the 0x37 is the whole of it. */
    if (scancode == 0x37)
        return KEY_SHOT;
    /* The key with a window on it, left or right: on this desktop, as
       on others, it opens the menu */
    if (scancode == 0x5B || scancode == 0x5C)
        return KEY_MENU;
    if (scancode == 0x30)
        return KEY_VOLUP;
    if (scancode == 0x2E)
        return KEY_VOLDOWN;
    if (scancode == 0x20)
        return KEY_MUTE;
    /* Ctrl+Alt+Delete is pressed by somebody who wants the machine's
       attention, not a file gone */
    if (scancode == 0x53)
        return ctrl_pressed && alt_pressed ? 0 : KEY_DELETE;

    switch (scancode) {
    case 0x48: return KEY_UP;
    case 0x50: return KEY_DOWN;
    case 0x4B: return KEY_LEFT;
    case 0x4D: return KEY_RIGHT;
    case 0x49: return KEY_PGUP;
    case 0x51: return KEY_PGDN;
    case 0x47: return KEY_HOME;
    case 0x4F: return KEY_END;
    default:   return 0;
    }
}

static int extended_next;               /* the previous byte was 0xE0 */

int kbdmap_feed(uint8_t scancode, char *out_char, int *fkey)
{
    if (scancode == SC_EXTENDED) {      /* the extended key prefix */
        extended_next = 1;
        return KBD_NOTHING;
    }
    if (extended_next) {
        extended_next = 0;
        if (scancode == 0x38) {            /* the right Alt: AltGr */
            altgr_pressed = 1;
            return KBD_NOTHING;
        }
        if (scancode == (0x38 | SC_RELEASED)) {
            altgr_pressed = 0;
            return KBD_NOTHING;
        }
        if (!(scancode & SC_RELEASED)) {
            char c = extended_key(scancode);
            if (c) {
                *out_char = c;
                return KBD_CHAR;
            }
        }
        return KBD_NOTHING;
    }

    if (scancode == SC_ALT) {
        alt_pressed = 1;
        return KBD_NOTHING;
    }
    if (scancode == (SC_ALT | SC_RELEASED)) {
        alt_pressed = 0;
        return KBD_NOTHING;
    }
    /* Alt+Tab. A character it is not, and it never reaches a program:
       the desktop switches windows on it. Without a desktop nobody
       reads the code and nothing happens - which is what should happen
       on a text console. */
    if (alt_pressed && scancode == SC_TAB) {
        *out_char = KEY_NEXTWIN;
        return KBD_CHAR;
    }
    /* Alt plus a function key. What that means is the caller's
       decision - we only report the key number, counted from zero. */
    if (alt_pressed && scancode >= SC_F1 && scancode < SC_F1 + 12) {
        *fkey = scancode - SC_F1;
        return KBD_FKEY;
    }
    if (scancode == SC_CTRL) {
        ctrl_pressed = 1;
        return KBD_NOTHING;
    }
    if (scancode == (SC_CTRL | SC_RELEASED)) {
        ctrl_pressed = 0;
        return KBD_NOTHING;
    }
    if (scancode == SC_LSHIFT || scancode == SC_RSHIFT) {
        shift_pressed = 1;
        return KBD_NOTHING;
    }
    if (scancode == (SC_LSHIFT | SC_RELEASED) ||
        scancode == (SC_RSHIFT | SC_RELEASED)) {
        shift_pressed = 0;
        return KBD_NOTHING;
    }
    if (scancode & SC_RELEASED)         /* a key release - ignore */
        return KBD_NOTHING;

    char c = shift_pressed ? keymap_shift[scancode] : keymap[scancode];
    /* AltGr and a letter that has a Polish one: two bytes, the first
       now and the second when the caller asks for more */
    char pl[2];
    if (altgr_pressed && !ctrl_pressed &&
        kbdmap_polish(keymap[scancode], shift_pressed, pl)) {
        more_byte = pl[1];
        more_waiting = 1;
        *out_char = pl[0];
        return KBD_CHAR;
    }
    if (ctrl_pressed && c == 'c')
        c = KEY_INTR;
    /* Ctrl+D: not a character but 'that is all I am going to type'.
       Whoever is reading turns it into the end of the input. */
    if (ctrl_pressed && c == 'd')
        c = KEY_EOF;
    if (!c)
        return KBD_NOTHING;

    /* Ctrl+S and Ctrl+O keep their own codes: a program that writes
       files has to be able to tell "save" from the letter s. */
    if (ctrl_pressed && c == 's')
        c = KEY_SAVE;
    if (ctrl_pressed && c == 'o')
        c = KEY_OPEN;
    if (ctrl_pressed && c == 'f')
        c = KEY_FIND;
    if (ctrl_pressed && c == 'z')
        c = KEY_UNDO;
    if (ctrl_pressed && c == ' ')
        c = KEY_SEARCH;
    if (ctrl_pressed && alt_pressed && c == 'l')
        c = KEY_LOCK;
    *out_char = c;
    return KBD_CHAR;
}

/* The same bytes as keys rather than characters: the key's HID usage
 * (USB HID Usage Tables, the keyboard page) - the number a USB keyboard
 * would have sent for it, so that a program hears one kind of key
 * whichever keyboard it was. Set 1, the 8042's translation of what the
 * keyboard sends; 0 = a key with no usage of its own. */
static const uint8_t usage_set1[0x59] = {
    [0x01] = 0x29, [0x02] = 0x1E, [0x03] = 0x1F, [0x04] = 0x20,
    [0x05] = 0x21, [0x06] = 0x22, [0x07] = 0x23, [0x08] = 0x24,
    [0x09] = 0x25, [0x0A] = 0x26, [0x0B] = 0x27, [0x0C] = 0x2D,
    [0x0D] = 0x2E, [0x0E] = 0x2A, [0x0F] = 0x2B, [0x10] = 0x14,
    [0x11] = 0x1A, [0x12] = 0x08, [0x13] = 0x15, [0x14] = 0x17,
    [0x15] = 0x1C, [0x16] = 0x18, [0x17] = 0x0C, [0x18] = 0x12,
    [0x19] = 0x13, [0x1A] = 0x2F, [0x1B] = 0x30, [0x1C] = 0x28,
    [0x1D] = 0xE0, [0x1E] = 0x04, [0x1F] = 0x16, [0x20] = 0x07,
    [0x21] = 0x09, [0x22] = 0x0A, [0x23] = 0x0B, [0x24] = 0x0D,
    [0x25] = 0x0E, [0x26] = 0x0F, [0x27] = 0x33, [0x28] = 0x34,
    [0x29] = 0x35, [0x2A] = 0xE1, [0x2B] = 0x31, [0x2C] = 0x1D,
    [0x2D] = 0x1B, [0x2E] = 0x06, [0x2F] = 0x19, [0x30] = 0x05,
    [0x31] = 0x11, [0x32] = 0x10, [0x33] = 0x36, [0x34] = 0x37,
    [0x35] = 0x38, [0x36] = 0xE5, [0x37] = 0x55, [0x38] = 0xE2,
    [0x39] = 0x2C, [0x3A] = 0x39, [0x3B] = 0x3A, [0x3C] = 0x3B,
    [0x3D] = 0x3C, [0x3E] = 0x3D, [0x3F] = 0x3E, [0x40] = 0x3F,
    [0x41] = 0x40, [0x42] = 0x41, [0x43] = 0x42, [0x44] = 0x43,
    [0x45] = 0x53, [0x46] = 0x47, [0x47] = 0x5F, [0x48] = 0x60,
    [0x49] = 0x61, [0x4A] = 0x56, [0x4B] = 0x5C, [0x4C] = 0x5D,
    [0x4D] = 0x5E, [0x4E] = 0x57, [0x4F] = 0x59, [0x50] = 0x5A,
    [0x51] = 0x5B, [0x52] = 0x62, [0x53] = 0x63, [0x56] = 0x64,
    [0x57] = 0x44, [0x58] = 0x45,
};

/* After 0xE0: the keys the original keyboard did not have */
static uint8_t usage_extended(uint8_t sc)
{
    switch (sc) {
    case 0x1C: return 0x58;      /* the keypad's Enter */
    case 0x1D: return 0xE4;      /* the right Ctrl */
    case 0x35: return 0x54;      /* the keypad's / */
    case 0x37: return 0x46;      /* Print Screen */
    case 0x38: return 0xE6;      /* the right Alt */
    case 0x47: return 0x4A;      /* Home */
    case 0x48: return 0x52;      /* the arrows... */
    case 0x4B: return 0x50;
    case 0x4D: return 0x4F;
    case 0x50: return 0x51;
    case 0x49: return 0x4B;      /* Page Up */
    case 0x4F: return 0x4D;      /* End */
    case 0x51: return 0x4E;      /* Page Down */
    case 0x52: return 0x49;      /* Insert */
    case 0x53: return 0x4C;      /* Delete */
    case 0x5B: return 0xE3;      /* the Windows keys */
    case 0x5C: return 0xE7;
    case 0x5D: return 0x65;      /* the menu key */
    default:   return 0;
    }
}

static int usage_extended_next;
static int usage_skip;

int kbdmap_usage(uint8_t scancode, int *down)
{
    /* Pause sends E1 1D 45 E1 9D C5, down and up at once and nothing
       when it is let go: no key a program holds, so all six bytes go */
    if (usage_skip) {
        usage_skip--;
        return 0;
    }
    if (scancode == 0xE1) {
        usage_skip = 2;
        return 0;
    }
    if (scancode == SC_EXTENDED) {
        usage_extended_next = 1;
        return 0;
    }
    *down = !(scancode & SC_RELEASED);
    uint8_t sc = scancode & ~SC_RELEASED;
    if (usage_extended_next) {
        usage_extended_next = 0;
        /* E0 2A and E0 36: the Shift a keyboard pretends to let go of
           round Print Screen and the arrows, not a key anybody touched */
        if (sc == 0x2A || sc == 0x36)
            return 0;
        return usage_extended(sc);
    }
    return sc < sizeof(usage_set1) ? usage_set1[sc] : 0;
}
