/* uexif.h - when a photograph was taken, and which way up it is, from
 * its Exif block
 *
 * A camera writes the moment it took a picture into the picture: in
 * the Exif block (a small TIFF file inside the JPEG's APP1 segment, a
 * PNG's eXIf chunk or a WebP's EXIF chunk) as "YYYY:MM:DD HH:MM:SS",
 * the camera's own wall clock. A file's own time is when it was last
 * copied, which for a folder of photographs brought over from
 * somewhere else is one afternoon for all of them; the Gallery puts
 * pictures on the day they were taken, so it looks here first.
 *
 * The date is DateTimeOriginal in the Exif directory, then
 * DateTimeDigitized, then the first directory's DateTime (a program
 * that edited the picture). A camera held upright writes the picture
 * lying on its side as its sensor saw it, and the first directory's
 * Orientation says how to turn it. The data comes from any file someone put
 * in their pictures, so every offset is checked against the bytes
 * there are, and a directory pointing back at itself is not followed
 * round: tests/fuzz/harness.c runs this on damaged data, and holds
 * what it finds against Pillow's reading of the same files.
 *
 * Freestanding: no library calls, for the plain programs as well as
 * the musl ones.
 */

#ifndef UEXIF_H
#define UEXIF_H

struct exif_when {
    int year, month, day, hour, min, sec;
};

static inline unsigned exif_u16(const unsigned char *p, int big)
{
    return big ? (unsigned)(p[0] << 8 | p[1]) : (unsigned)(p[1] << 8 | p[0]);
}

static inline unsigned long exif_u32(const unsigned char *p, int big)
{
    return big ? (unsigned long)p[0] << 24 | (unsigned long)p[1] << 16 |
                 (unsigned long)p[2] << 8 | p[3]
               : (unsigned long)p[3] << 24 | (unsigned long)p[2] << 16 |
                 (unsigned long)p[1] << 8 | p[0];
}

/* Two digits at s, or -1 */
static inline int exif_two(const unsigned char *s)
{
    if (s[0] < '0' || s[0] > '9' || s[1] < '0' || s[1] > '9')
        return -1;
    return (s[0] - '0') * 10 + (s[1] - '0');
}

/* "YYYY:MM:DD HH:MM:SS" into *w: 0, or -1 for anything else - cameras
   with no clock set write "0000:00:00 00:00:00" or blanks */
static inline int exif_parse_when(const unsigned char *s, struct exif_when *w)
{
    static const char shape[] = "dddd:dd:dd dd:dd:dd";
    for (int i = 0; i < 19; i++) {
        if (shape[i] == 'd' ? (s[i] < '0' || s[i] > '9') : s[i] != shape[i])
            return -1;
    }
    w->year = exif_two(s) * 100 + exif_two(s + 2);
    w->month = exif_two(s + 5);
    w->day = exif_two(s + 8);
    w->hour = exif_two(s + 11);
    w->min = exif_two(s + 14);
    w->sec = exif_two(s + 17);
    if (w->year < 1 || w->month < 1 || w->month > 12 || w->day < 1 ||
        w->day > 31 || w->hour > 23 || w->min > 59 || w->sec > 60)
        return -1;
    return 0;
}

/* One directory at 'at' of the TIFF data t (n bytes): the date under
   tag 'want' into *w (0), the offset under tag 'link' into *linked
   when asked for, -1 when the date is not there */
static inline int exif_dir(const unsigned char *t, unsigned long n,
                           unsigned long at, int big, unsigned want,
                           struct exif_when *w, unsigned link,
                           unsigned long *linked)
{
    if (at < 8 || at + 2 > n)
        return -1;
    unsigned count = exif_u16(t + at, big);
    int found = -1;
    for (unsigned i = 0; i < count; i++) {
        unsigned long e = at + 2 + (unsigned long)i * 12;
        if (e + 12 > n)
            break;                   /* a directory cut short: what is there */
        unsigned tag = exif_u16(t + e, big), type = exif_u16(t + e + 2, big);
        unsigned long cnt = exif_u32(t + e + 4, big);
        if (link && tag == link && (type == 4 || type == 13) && cnt == 1 &&
            linked)
            *linked = exif_u32(t + e + 8, big);
        /* ASCII, the 19 characters and the zero after them; a value of
           more than four bytes is somewhere else, at the offset given */
        if (tag == want && found < 0 && type == 2 && cnt >= 19 && cnt <= 64) {
            unsigned long off = exif_u32(t + e + 8, big);
            if (off >= 8 && off <= n && n - off >= 19 &&
                exif_parse_when(t + off, w) == 0)
                found = 0;
        }
    }
    return found;
}

/* The date in a TIFF block (an Exif block without its "Exif\0\0") */
static inline int exif_tiff_when(const unsigned char *t, unsigned long n,
                                 struct exif_when *w)
{
    if (n < 8)
        return -1;
    int big;
    if (t[0] == 'I' && t[1] == 'I')
        big = 0;
    else if (t[0] == 'M' && t[1] == 'M')
        big = 1;
    else
        return -1;
    if (exif_u16(t + 2, big) != 42)
        return -1;
    unsigned long ifd0 = exif_u32(t + 4, big), sub = 0;
    struct exif_when dt;
    int have_dt = exif_dir(t, n, ifd0, big, 0x0132, &dt, 0x8769, &sub);
    /* (an Exif directory that is the first one again is a loop someone
       made; it is read once, which is all the date needs) */
    if (sub && sub != ifd0) {
        if (exif_dir(t, n, sub, big, 0x9003, w, 0, 0) == 0 ||
            exif_dir(t, n, sub, big, 0x9004, w, 0, 0) == 0)
            return 0;
    }
    if (have_dt == 0) {
        *w = dt;
        return 0;
    }
    return -1;
}

/* The next Exif block of a JPEG, looking from '*from' on (2, past the
   first marker, for the first): 1 with where its TIFF data is and how
   much of it there is, or 0 */
static inline int exif_in_jpeg(const unsigned char *d, unsigned long n,
                               unsigned long *from, unsigned long *at,
                               unsigned long *size)
{
    /* the segments up to the picture's data */
    unsigned long p = *from;
    while (p + 4 <= n) {
        if (d[p] != 0xFF)
            return 0;
        unsigned m = d[p + 1];
        if (m == 0xFF) {
            p++;                     /* fill bytes before a marker */
            continue;
        }
        if (m == 0xD9 || m == 0xDA)
            return 0;                /* the end, or the picture's data */
        if (m == 0x01 || (m >= 0xD0 && m <= 0xD7)) {
            p += 2;                  /* markers with no length */
            continue;
        }
        unsigned long len = (unsigned long)(d[p + 2] << 8 | d[p + 3]);
        if (len < 2)
            return 0;
        unsigned long body = p + 4, have = n - body;
        if (have > len - 2)
            have = len - 2;
        p += 2 + len;
        if (m == 0xE1 && have >= 6 && d[body] == 'E' && d[body + 1] == 'x' &&
            d[body + 2] == 'i' && d[body + 3] == 'f' && !d[body + 4] &&
            !d[body + 5]) {
            *from = p;
            *at = body + 6;
            *size = have - 6;
            return 1;
        }
    }
    return 0;
}

/* How a JPEG is to be turned to stand upright, as Exif numbers it: 1 as
   it is, 3 upside down, 6 a quarter clockwise, 8 the other way, 2 4 5 7
   the same seen in a mirror. 1 when it does not say. */
static inline int exif_turn(const unsigned char *d, unsigned long n)
{
    unsigned long from = 2, at, size;
    if (n < 4 || d[0] != 0xFF || d[1] != 0xD8 ||
        !exif_in_jpeg(d, n, &from, &at, &size) || size < 8)
        return 1;
    const unsigned char *t = d + at;
    int big = t[0] == 'M' && t[1] == 'M';
    if ((!big && (t[0] != 'I' || t[1] != 'I')) || exif_u16(t + 2, big) != 42)
        return 1;
    unsigned long dir = exif_u32(t + 4, big);
    if (dir < 8 || dir > size || size - dir < 2)
        return 1;
    unsigned count = exif_u16(t + dir, big);
    for (unsigned i = 0; i < count; i++) {
        unsigned long e = dir + 2 + (unsigned long)i * 12;
        if (e + 12 > size)
            break;
        if (exif_u16(t + e, big) == 0x0112 && exif_u16(t + e + 2, big) == 3) {
            unsigned v = exif_u16(t + e + 8, big);
            return v >= 1 && v <= 8 ? (int)v : 1;
        }
    }
    return 1;
}

/* The date in a picture file, or as much of one as was read: a JPEG,
   a PNG or a WebP. 0 with *w filled, or -1. */
static inline int exif_when(const unsigned char *d, unsigned long n,
                            struct exif_when *w)
{
    static const unsigned char png_sig[8] = { 0x89, 'P', 'N', 'G',
                                              '\r', '\n', 0x1A, '\n' };
    if (n >= 4 && d[0] == 0xFF && d[1] == 0xD8) {
        unsigned long from = 2, at, size;
        while (exif_in_jpeg(d, n, &from, &at, &size))
            if (exif_tiff_when(d + at, size, w) == 0)
                return 0;
        return -1;
    }
    if (n >= 8) {
        int sig = 1;
        for (int i = 0; i < 8; i++)
            if (d[i] != png_sig[i])
                sig = 0;
        if (sig) {
            /* PNG: chunks, length and kind, up to the end */
            unsigned long p = 8;
            while (p + 8 <= n) {
                unsigned long len = exif_u32(d + p, 1);
                const unsigned char *k = d + p + 4;
                if (len > 0x7FFFFFFFUL)
                    return -1;
                unsigned long body = p + 8, have = n - body;
                if (have > len)
                    have = len;
                if (k[0] == 'e' && k[1] == 'X' && k[2] == 'I' && k[3] == 'f')
                    return exif_tiff_when(d + body, have, w);
                if (k[0] == 'I' && k[1] == 'E' && k[2] == 'N' && k[3] == 'D')
                    return -1;
                if (len > n - body || n - body - len < 4)
                    return -1;
                p = body + len + 4;  /* and the chunk's CRC */
            }
            return -1;
        }
    }
    if (n >= 12 && d[0] == 'R' && d[1] == 'I' && d[2] == 'F' && d[3] == 'F' &&
        d[8] == 'W' && d[9] == 'E' && d[10] == 'B' && d[11] == 'P') {
        /* WebP: RIFF chunks, each padded to an even length */
        unsigned long p = 12;
        while (p + 8 <= n) {
            unsigned long len = exif_u32(d + p + 4, 0);
            const unsigned char *k = d + p;
            unsigned long body = p + 8, have = n - body;
            if (have > len)
                have = len;
            if (k[0] == 'E' && k[1] == 'X' && k[2] == 'I' && k[3] == 'F') {
                /* (some writers keep the JPEG's "Exif\0\0" in front) */
                if (have >= 6 && d[body] == 'E' && d[body + 1] == 'x' &&
                    d[body + 4] == 0 && d[body + 5] == 0)
                    return exif_tiff_when(d + body + 6, have - 6, w);
                return exif_tiff_when(d + body, have, w);
            }
            if (len > n - body)
                return -1;
            p = body + len + (len & 1);
        }
    }
    return -1;
}

#endif
