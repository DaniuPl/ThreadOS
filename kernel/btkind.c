/*
 * What a Bluetooth device nearby is, when it does not say its name
 *
 * Phones, laptops and earbuds advertise with random addresses and, as
 * often as not, no name: a list of six addresses tells a person
 * nothing. What they do say is where the rest comes from: the
 * appearance (GAP's own word for what a device is), the company that
 * made it and what that company's data means, a service only one kind
 * of device has, or - for a classic device - its class of device. The
 * numbers are the Bluetooth SIG's assigned numbers (company
 * identifiers, appearance values, the class of device); what Apple's
 * and Microsoft's own data means is as their devices send it.
 *
 * No hardware, no allocation, nothing of the kernel's: the same source
 * is built into tests/fuzz/btkind_harness.c.
 */

#include "include/btkind.h"

void btkind_clear(struct bt_traits *t)
{
    t->appearance = 0;
    t->maker = 0xFFFF;
    t->maker_type = 0;
    t->service = 0;
}

/* The services worth a word, in the order they are worth it: a device
   that lists several is called by the first of them it has */
static const uint16_t services[] = {
    0x1812,                     /* HID: a keyboard, mouse or gamepad */
    0x180D,                     /* heart rate */
    0x1816,                     /* cycling speed and cadence */
    0x1814,                     /* running speed and cadence */
    0x181D,                     /* weight scale */
    0xFEAA,                     /* Eddystone: a beacon */
};

static int service_rank(uint16_t uuid)
{
    for (int i = 0; i < (int)(sizeof(services) / sizeof(services[0])); i++)
        if (services[i] == uuid)
            return i;
    return -1;
}

static void note_service(struct bt_traits *t, uint16_t uuid)
{
    int r = service_rank(uuid);
    if (r >= 0 && (!t->service || r < service_rank(t->service)))
        t->service = uuid;
}

void btkind_ad(struct bt_traits *t, const uint8_t *p, int len)
{
    for (int i = 0; i + 1 < len;) {
        int flen = p[i];
        if (flen < 1 || i + 1 + flen > len)
            break;
        uint8_t type = p[i + 1];
        const uint8_t *d = p + i + 2;
        int dl = flen - 1;

        if (type == 0x19 && dl >= 2) {                /* appearance */
            t->appearance = (uint16_t)(d[0] | (d[1] << 8));
        } else if (type == 0xFF && dl >= 2) {         /* manufacturer data */
            t->maker = (uint16_t)(d[0] | (d[1] << 8));
            t->maker_type = dl >= 3 ? d[2] : 0;
        } else if (type == 0x02 || type == 0x03) {    /* 16-bit services */
            for (int k = 0; k + 1 < dl; k += 2)
                note_service(t, (uint16_t)(d[k] | (d[k + 1] << 8)));
        } else if (type == 0x16 && dl >= 2) {         /* service data */
            note_service(t, (uint16_t)(d[0] | (d[1] << 8)));
        }
        i += 1 + flen;
    }
}

/* --- what it is ------------------------------------------------------ */

/* GAP's appearance: a category in the upper ten bits, the kind within
   it in the lower six */
static const char *by_appearance(uint16_t a)
{
    int cat = a >> 6, sub = a & 0x3F;
    switch (cat) {
    case 0x001: return "phone";
    case 0x002:
        return sub == 0x03 ? "laptop" : sub == 0x07 ? "tablet" : "computer";
    case 0x003: return "watch";
    case 0x004: return "clock";
    case 0x005: return "display";
    case 0x006: return "remote control";
    case 0x007: return "glasses";
    case 0x008: return "tag";
    case 0x009: return "keyring";
    case 0x00A: return "media player";
    case 0x00B: return "barcode scanner";
    case 0x00C: return "thermometer";
    case 0x00D: return "heart rate sensor";
    case 0x00E: return "blood pressure monitor";
    case 0x00F:
        switch (sub) {
        case 0x01: return "keyboard";
        case 0x02: return "mouse";
        case 0x03: return "joystick";
        case 0x04: return "gamepad";
        case 0x05: return "drawing tablet";
        case 0x07: return "pen";
        case 0x08: return "barcode scanner";
        default: return "input device";
        }
    case 0x010: return "glucose meter";
    case 0x011: return "running sensor";
    case 0x012: return "bike sensor";
    case 0x016:
    case 0x01F: return "light";
    case 0x021: return "speaker";
    case 0x025:
        return sub == 0x01 ? "earbuds" : sub == 0x02 ? "headset"
                                                     : "headphones";
    case 0x028:
        return sub == 0x01 ? "TV" : sub == 0x02 ? "monitor" : "display";
    case 0x029: return "hearing aid";
    case 0x02A: return "game console";
    case 0x031: return "pulse oximeter";
    case 0x032: return "weight scale";
    }
    return 0;
}

/* A classic device's class: the major class in bits 8-12, the minor
   one above the two format bits */
static const char *by_class(uint32_t cod)
{
    int major = (int)(cod >> 8) & 0x1F, minor = (int)(cod >> 2) & 0x3F;
    switch (major) {
    case 0x01:
        return minor == 3 ? "laptop" : minor == 7 ? "tablet" : "computer";
    case 0x02: return "phone";
    case 0x03: return "network access point";
    case 0x04:
        switch (minor) {
        case 1: return "headset";
        case 2: return "hands-free kit";
        case 4: return "microphone";
        case 5:
        case 7:
        case 10: return "speaker";
        case 6: return "headphones";
        case 8: return "car audio";
        case 9: return "set-top box";
        case 12:
        case 13: return "camera";
        case 14: return "monitor";
        case 15: return "TV";
        case 18: return "toy";
        default: return "audio device";
        }
    case 0x05: {
        /* the upper two bits: keyboard, pointer, both; the lower four
           what else it is */
        int kp = minor >> 4, what = minor & 0x0F;
        if (kp == 3)
            return "keyboard and mouse";
        if (kp == 1)
            return "keyboard";
        if (kp == 2)
            return "mouse";
        switch (what) {
        case 1: return "joystick";
        case 2: return "gamepad";
        case 3: return "remote control";
        case 5: return "drawing tablet";
        default: return "input device";
        }
    }
    case 0x06:
        return cod & 0x80 ? "printer" : cod & 0x40 ? "scanner"
               : cod & 0x20 ? "camera" : "display";
    case 0x07:
        return minor == 1 ? "watch" : minor == 5 ? "glasses" : "wearable";
    case 0x08: return "toy";
    case 0x09: return "health device";
    }
    return 0;
}

static const struct {
    uint16_t id;
    const char *name;
} makers[] = {
    { 0x0001, "Nokia" },     { 0x0006, "Microsoft" }, { 0x0057, "Harman" },
    { 0x006B, "Polar" },     { 0x004C, "Apple" },     { 0x0075, "Samsung" },
    { 0x0087, "Garmin" },    { 0x009E, "Bose" },      { 0x00C4, "LG" },
    { 0x00CC, "Beats" },     { 0x00E0, "Google" },    { 0x012D, "Sony" },
    { 0x0171, "Amazon" },    { 0x01DA, "Logitech" },  { 0x01DD, "Philips" },
    { 0x022B, "Tesla" },     { 0x027D, "Huawei" },    { 0x02C5, "Lenovo" },
    { 0x038F, "Xiaomi" },    { 0x03FF, "Withings" },  { 0x041E, "Dell" },
    { 0x0494, "Sennheiser" }, { 0x0553, "Nintendo" }, { 0x058E, "Meta" },
    { 0x05A7, "Sonos" },     { 0x067C, "Tile" },      { 0x072F, "OnePlus" },
    { 0x079A, "Oppo" },      { 0x0837, "vivo" },      { 0x08A4, "Realme" },
    { 0x0CC2, "Anker" },     { 0x0CCB, "Nothing" },
};

void btkind_of(const struct bt_traits *t, uint32_t cod, const char **kind,
               const char **maker)
{
    const char *k = t->appearance ? by_appearance(t->appearance) : 0;
    if (!k && cod)
        k = by_class(cod);
    const char *m = 0;
    for (int i = 0; i < (int)(sizeof(makers) / sizeof(makers[0])); i++)
        if (makers[i].id == t->maker)
            m = makers[i].name;
    if (t->maker == 0x004C) {
        /* Apple's data is a chain of its own messages, the first one's
           type here: 0x07, proximity pairing, is AirPods and Beats in
           their case; 0x02 is iBeacon */
        if (!k && t->maker_type == 0x07)
            k = "headphones";
        if (!k && t->maker_type == 0x02)
            k = "beacon";
    } else if (t->maker == 0x0006) {
        /* Microsoft's company number with 0x01 is a Windows machine's
           Connected Devices beacon; with anything else (Swift Pair,
           0x03) it is somebody else's device asking Windows to pair,
           and says nothing of its maker */
        if (t->maker_type == 0x01) {
            if (!k)
                k = "computer";
            m = "Windows";
        } else {
            m = 0;
        }
    }
    if (!k && t->service) {
        switch (t->service) {
        case 0x1812: k = "input device"; break;
        case 0x180D: k = "heart rate sensor"; break;
        case 0x1816: k = "bike sensor"; break;
        case 0x1814: k = "running sensor"; break;
        case 0x181D: k = "weight scale"; break;
        case 0xFEAA: k = "beacon"; break;
        }
    }
    *kind = k;
    *maker = m;
}

/* --- in words --------------------------------------------------------- */

static int put(char *out, int at, int room, const char *s, int capital)
{
    for (int i = 0; s[i] && at < room - 1; i++, at++) {
        char c = s[i];
        if (capital && i == 0 && c >= 'a' && c <= 'z')
            c = (char)(c - 'a' + 'A');
        out[at] = c;
    }
    out[at] = 0;
    return at;
}

/* The templates are translated whole - their words, and the order the
   maker and the kind come in - and filled in here: {m} the maker, {k}
   the kind in the language's words, {K} the same with a capital */
int btkind_text(char *out, int room, const char *kind, const char *maker,
                const char *(*tr)(const char *))
{
    if (room < 1)
        return 0;
    out[0] = 0;
    if (!kind && !maker)
        return 0;
    const char *form = kind && maker ? "{m} {k}" : kind ? "{K}" : "{m} device";
    const char *k = kind ? (tr ? tr(kind) : kind) : "";
    if (tr)
        form = tr(form);
    int at = 0;
    for (int i = 0; form[i] && at < room - 1; i++) {
        if (form[i] == '{' && form[i + 1] && form[i + 2] == '}') {
            char c = form[i + 1];
            if (c == 'm' && maker)
                at = put(out, at, room, maker, 0);
            else if (c == 'k' || c == 'K')
                at = put(out, at, room, k, c == 'K');
            i += 2;
            continue;
        }
        out[at++] = form[i];
        out[at] = 0;
    }
    return at;
}

int btkind_name(char *out, int room, const uint8_t *src, int n)
{
    if (room < 1)
        return 0;
    int at = 0;
    for (int i = 0; i < n && src[i];) {
        uint8_t c = src[i];
        int len = c < 0x80 ? 1 : c >= 0xC2 && c <= 0xDF ? 2
                  : c >= 0xE0 && c <= 0xEF ? 3 : c >= 0xF0 && c <= 0xF4 ? 4 : 0;
        int whole = len > 0 && i + len <= n;
        for (int k = 1; whole && k < len; k++)
            if ((src[i + k] & 0xC0) != 0x80)
                whole = 0;
        /* the second byte that keeps a three- or four-byte one from
           being the long way round to a shorter one, a surrogate, or
           past U+10FFFF */
        if (whole && len == 3 &&
            ((c == 0xE0 && src[i + 1] < 0xA0) || (c == 0xED && src[i + 1] > 0x9F)))
            whole = 0;
        if (whole && len == 4 &&
            ((c == 0xF0 && src[i + 1] < 0x90) || (c == 0xF4 && src[i + 1] > 0x8F)))
            whole = 0;
        if (!whole || (len == 1 && (c < 0x20 || c == 0x7F))) {
            if (at + 1 > room - 1)
                break;
            out[at++] = '?';
            i++;
            continue;
        }
        if (at + len > room - 1)
            break;                       /* a character is not cut in two */
        for (int k = 0; k < len; k++)
            out[at++] = (char)src[i + k];
        i += len;
    }
    out[at] = 0;
    return at;
}
