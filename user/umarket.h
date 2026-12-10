/* umarket.h - Market's catalogue: the apps there are, and how to check them
 *
 * market.txt lies beside the packages it names, on the same server
 * (scripts/mkmarket.py makes it), a field a line:
 *
 *   ThreadOS market 1
 *   featured loomflight
 *
 *   app strand
 *   name Strand
 *   name.pl Strand
 *   version 12                    the package's own (its manifest's)
 *   label 1.2                     the version as people say it
 *   section developers            games, work, pictures, developers
 *   dye 6A4FD6
 *   glyph S
 *   what Version control, history as threads
 *   what.pl Kontrola wersji, historia jako nici
 *   summary Version control, with your history drawn as threads
 *   by ThreadOS
 *   works works with git repositories
 *   about Each branch is a thread and each commit a knot on it...
 *   new Side threads for a branch you only want to look at
 *   uses network to push and pull  files, network, camera,
 *                                  microphone, location - and why
 *   licence MIT
 *   built 7c1e04a
 *   libraries libgit2, zlib
 *   source https://example.org/strand
 *   file strand.tapp 4404019 SHA-256
 *
 *   signature R||S                in hex, the last line
 *
 * The signature is ECDSA P-256 over the SHA-256 of every byte before
 * its line, by the key that signs ThreadOS (user/usignkey.h), as
 * update.txt's is: a catalogue changed on the way, or on the server,
 * is not believed, and the SHA-256 it gives each package is then what
 * a package fetched from beside it has to have. A field it does not
 * know is passed over, so that a newer catalogue still reads.
 *
 * It comes from the network, so every length is checked against the
 * bytes there are; tests/fuzz/harness.c runs it on damaged catalogues.
 *
 * Freestanding: no library calls.
 */

#ifndef UMARKET_H
#define UMARKET_H

#include <stdint.h>

#define MK_APPS 48
#define MK_NEWS 4
#define MK_TEXT_MAX (96 * 1024)   /* the most of a catalogue read */

enum { MK_OTHER, MK_GAMES, MK_WORK, MK_PICTURES, MK_DEVELOPERS };
enum { MK_FILES, MK_NETWORK, MK_CAMERA, MK_MICROPHONE, MK_LOCATION,
       MK_USES };

struct mk_app {
    char id[16];
    char name[32], name_pl[32];
    uint32_t version;
    char label[16];
    int section;
    uint32_t dye;
    char glyph[8];
    char what[96], what_pl[96];
    char summary[128];
    char by[32];
    char works[64];
    char about[640];
    char news[MK_NEWS][112];
    int nnews;
    unsigned uses;                  /* a bit for each MK_FILES... */
    char use_note[MK_USES][48];
    char licence[40];
    char built[24];
    char libraries[128];
    char source[160];
    char file[48];
    uint32_t size;
    uint8_t sha[32];
    int has_file;
};

struct mk_catalogue {
    struct mk_app app[MK_APPS];
    int count;
    char featured[16];
    uint32_t signed_len;            /* the bytes the signature covers */
    uint8_t sig[64];
    int has_sig;
};

static const char *const mk_sections[5] = {
    "other", "games", "work", "pictures", "developers"
};
static const char *const mk_uses[MK_USES] = {
    "files", "network", "camera", "microphone", "location"
};

static inline int mk_hex(char c)
{
    return c >= '0' && c <= '9' ? c - '0'
         : c >= 'a' && c <= 'f' ? c - 'a' + 10
         : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
}

static inline int mk_same(const char *s, int n, const char *w)
{
    int i = 0;
    for (; i < n && w[i]; i++)
        if (s[i] != w[i])
            return 0;
    return i == n && !w[i];
}

/* A value into a field: cut where it fits, but never through a
   character of UTF-8, which the lettering would draw as rubbish */
static inline void mk_copy(char *out, int cap, const char *s, int n)
{
    if (n > cap - 1) {
        n = cap - 1;
        while (n > 0 && ((unsigned char)s[n] & 0xC0) == 0x80)
            n--;
    }
    for (int i = 0; i < n; i++)
        out[i] = (s[i] == '\t' || (unsigned char)s[i] < 0x20) ? ' ' : s[i];
    out[n] = 0;
}

static inline int mk_unhex(const char *s, int n, uint8_t *out, int bytes)
{
    if (n != 2 * bytes)
        return 0;
    for (int i = 0; i < bytes; i++) {
        int a = mk_hex(s[2 * i]), b = mk_hex(s[2 * i + 1]);
        if (a < 0 || b < 0)
            return 0;
        out[i] = (uint8_t)(a << 4 | b);
    }
    return 1;
}

static inline uint32_t mk_number(const char *s, int n, int *ok)
{
    uint32_t v = 0;
    *ok = n > 0 && n <= 9;
    for (int i = 0; i < n && *ok; i++) {
        if (s[i] < '0' || s[i] > '9')
            *ok = 0;
        else
            v = v * 10 + (uint32_t)(s[i] - '0');
    }
    return v;
}

/* The name a package goes by: what a package's own id may be
   (lowercase letters, digits, '-'), and what a file on the server may
   be called (those, '.', '_', capitals) - never a way up or across the
   server's folders */
static inline int mk_id_ok(const char *s, int n)
{
    if (n < 1 || n > 15)
        return 0;
    for (int i = 0; i < n; i++)
        if (!((s[i] >= 'a' && s[i] <= 'z') || (s[i] >= '0' && s[i] <= '9') ||
              s[i] == '-'))
            return 0;
    return 1;
}

static inline int mk_file_ok(const char *s, int n)
{
    if (n < 6 || n > 47 || s[0] == '.')
        return 0;
    for (int i = 0; i < n; i++)
        if (!((s[i] >= 'a' && s[i] <= 'z') || (s[i] >= 'A' && s[i] <= 'Z') ||
              (s[i] >= '0' && s[i] <= '9') || s[i] == '-' || s[i] == '_' ||
              s[i] == '.'))
            return 0;
    return mk_same(s + n - 5, 5, ".tapp");
}

static inline int mk_app_ok(const struct mk_app *a)
{
    return a->id[0] && a->name[0] && a->version && a->has_file;
}

/* One "key value" line into the app it belongs to */
static inline void mk_field(struct mk_app *a, const char *k, int kn,
                            const char *v, int vn)
{
    int ok;
    if (mk_same(k, kn, "name"))
        mk_copy(a->name, sizeof(a->name), v, vn);
    else if (mk_same(k, kn, "name.pl"))
        mk_copy(a->name_pl, sizeof(a->name_pl), v, vn);
    else if (mk_same(k, kn, "version")) {
        uint32_t n = mk_number(v, vn, &ok);
        a->version = ok ? n : 0;
    } else if (mk_same(k, kn, "label"))
        mk_copy(a->label, sizeof(a->label), v, vn);
    else if (mk_same(k, kn, "section")) {
        a->section = MK_OTHER;
        for (int i = 1; i < 5; i++)
            if (mk_same(v, vn, mk_sections[i]))
                a->section = i;
    } else if (mk_same(k, kn, "dye")) {
        uint8_t rgb[3];
        if (mk_unhex(v, vn, rgb, 3))
            a->dye = (uint32_t)rgb[0] << 16 | (uint32_t)rgb[1] << 8 | rgb[2];
    } else if (mk_same(k, kn, "glyph"))
        mk_copy(a->glyph, sizeof(a->glyph), v, vn);
    else if (mk_same(k, kn, "what"))
        mk_copy(a->what, sizeof(a->what), v, vn);
    else if (mk_same(k, kn, "what.pl"))
        mk_copy(a->what_pl, sizeof(a->what_pl), v, vn);
    else if (mk_same(k, kn, "summary"))
        mk_copy(a->summary, sizeof(a->summary), v, vn);
    else if (mk_same(k, kn, "by"))
        mk_copy(a->by, sizeof(a->by), v, vn);
    else if (mk_same(k, kn, "works"))
        mk_copy(a->works, sizeof(a->works), v, vn);
    else if (mk_same(k, kn, "about"))
        mk_copy(a->about, sizeof(a->about), v, vn);
    else if (mk_same(k, kn, "new")) {
        if (a->nnews < MK_NEWS)
            mk_copy(a->news[a->nnews++], sizeof(a->news[0]), v, vn);
    } else if (mk_same(k, kn, "uses")) {
        int w = 0;
        while (w < vn && v[w] != ' ')
            w++;
        for (int i = 0; i < MK_USES; i++)
            if (mk_same(v, w, mk_uses[i])) {
                a->uses |= 1u << i;
                int at = w < vn ? w + 1 : w;
                mk_copy(a->use_note[i], sizeof(a->use_note[0]), v + at,
                        vn - at);
            }
    } else if (mk_same(k, kn, "licence"))
        mk_copy(a->licence, sizeof(a->licence), v, vn);
    else if (mk_same(k, kn, "built"))
        mk_copy(a->built, sizeof(a->built), v, vn);
    else if (mk_same(k, kn, "libraries"))
        mk_copy(a->libraries, sizeof(a->libraries), v, vn);
    else if (mk_same(k, kn, "source"))
        mk_copy(a->source, sizeof(a->source), v, vn);
    else if (mk_same(k, kn, "file")) {
        /* "NAME SIZE SHA-256" */
        int w0 = 0;
        while (w0 < vn && v[w0] != ' ')
            w0++;
        int s0 = w0 + 1, s1 = s0;
        while (s1 < vn && v[s1] != ' ')
            s1++;
        a->has_file = 0;
        if (s0 >= vn || s1 >= vn || !mk_file_ok(v, w0))
            return;
        uint32_t size = mk_number(v + s0, s1 - s0, &ok);
        if (!ok || !size || !mk_unhex(v + s1 + 1, vn - s1 - 1, a->sha, 32))
            return;
        mk_copy(a->file, sizeof(a->file), v, w0);
        a->size = size;
        a->has_file = 1;
    }
}

/* A catalogue: 0 read (its signature not checked yet - mk_digest gives
   what to check it against), -1 not a catalogue */
static inline int mk_parse(const char *t, uint32_t len, struct mk_catalogue *c)
{
    static const char head[] = "ThreadOS market 1\n";
    c->count = 0;
    c->featured[0] = 0;
    c->has_sig = 0;
    c->signed_len = 0;
    if (len > MK_TEXT_MAX || len < sizeof(head) - 1 ||
        !mk_same(t, sizeof(head) - 1, head))
        return -1;
    struct mk_app *cur = 0;
    uint32_t at = sizeof(head) - 1;
    while (at < len) {
        uint32_t start = at, end = at;
        while (end < len && t[end] != '\n')
            end++;
        at = end < len ? end + 1 : end;
        uint32_t e = end;
        if (e > start && t[e - 1] == '\r')
            e--;
        const char *k = t + start;
        int kn = 0;
        while (start + (uint32_t)kn < e && k[kn] != ' ')
            kn++;
        const char *v = k + kn + (start + (uint32_t)kn < e ? 1 : 0);
        int vn = (int)(t + e - v);
        if (vn < 0)
            vn = 0;
        if (mk_same(k, kn, "signature")) {
            /* the last line, and nothing after it but blank lines */
            for (uint32_t i = at; i < len; i++)
                if (t[i] != '\n' && t[i] != '\r' && t[i] != ' ')
                    return -1;
            if (!mk_unhex(v, vn, c->sig, 64))
                return -1;
            c->signed_len = start;
            c->has_sig = 1;
            break;
        }
        if (mk_same(k, kn, "featured")) {
            if (mk_id_ok(v, vn))
                mk_copy(c->featured, sizeof(c->featured), v, vn);
            continue;
        }
        if (mk_same(k, kn, "app")) {
            if (cur && !mk_app_ok(cur))
                c->count--;               /* the one before was not whole */
            cur = 0;
            if (!mk_id_ok(v, vn) || c->count >= MK_APPS)
                continue;
            int dup = 0;
            for (int i = 0; i < c->count; i++)
                dup |= mk_same(v, vn, c->app[i].id);
            if (dup)
                continue;
            cur = &c->app[c->count++];
            for (unsigned i = 0; i < sizeof(*cur); i++)
                ((char *)cur)[i] = 0;
            mk_copy(cur->id, sizeof(cur->id), v, vn);
            cur->dye = 0x3F5EE8;
            continue;
        }
        if (cur && kn)
            mk_field(cur, k, kn, v, vn);
    }
    if (cur && !mk_app_ok(cur))
        c->count--;
    for (int i = 0; i < c->count; i++) {
        struct mk_app *a = &c->app[i];
        if (!a->glyph[0]) {
            int n = 1;              /* the name's first character, whole */
            while (n < 4 && ((unsigned char)a->name[n] & 0xC0) == 0x80)
                n++;
            mk_copy(a->glyph, sizeof(a->glyph), a->name, n);
        }
    }
    return 0;
}

static inline const struct mk_app *mk_find(const struct mk_catalogue *c,
                                           const char *id)
{
    for (int i = 0; i < c->count; i++) {
        const char *a = c->app[i].id, *b = id;
        while (*a && *a == *b) {
            a++;
            b++;
        }
        if (!*a && !*b)
            return &c->app[i];
    }
    return 0;
}

#endif
