/* upkg.h - pkg's catalogue and its packages' archives (user64/pkg.c)
 *
 * packages.txt lies beside the packages it names, on the same server
 * (scripts/mkpkg.py makes it), a field a line:
 *
 *   ThreadOS packages 1
 *
 *   package python
 *   version 1                     a number: a larger one is newer
 *   label 3.15.3                  the version as people say it
 *   arch x86_64                   the machine its programs are for
 *   summary The Python programming language
 *   about CPython, the interpreter, and its standard library...
 *   licence PSF-2.0
 *   source https://www.python.org/
 *   size 44040192                 the bytes it takes on the disk
 *   depends zlib openssl          packages installed before it
 *   file python-3.15.3-1-x86_64.tpkg 12583012 SHA-256
 *
 *   signature R||S                in hex, the last line
 *
 * The signature is ECDSA P-256 over the SHA-256 of every byte before
 * its line, by the key that signs ThreadOS (user/usignkey.h), as
 * Market's market.txt is: the SHA-256 the catalogue gives each package
 * is then what a package fetched from beside it has to have. A field
 * it does not know is passed over, so that a newer catalogue still
 * reads.
 *
 * A package is a tar archive - POSIX ustar, as Python's tarfile writes
 * it - compressed with gzip. Inside are directories, files and
 * symbolic links, by their path from the root without the first '/',
 * each file with the time it was last changed (a program's cache made
 * from a file - Python's bytecode - is held against that time), and
 * every one of them under usr/: a package puts programs and their
 * files in /usr and nowhere else, so whatever it says, it cannot
 * replace /update.key, an account's settings or the kernel. A link
 * points at a name in its own directory (python3 -> python3.15), or
 * up and down again inside /usr (/usr/bin/java ->
 * ../lib/jvm/java-25/bin/java), and nowhere else: never further up than
 * /usr, never by a path from the root. Its ways up are taken from the
 * directory it is in, so that has to be the directory its path names
 * and not one a link leads to - pkg.c makes sure of that on the disk.
 *
 * Both come from the network - the archive is checked against the
 * catalogue's hash before it is read, the catalogue is read in full
 * before its signature is checked - so every length is checked against
 * the bytes there are; tests/fuzz/harness.c runs both on damaged input.
 *
 * Freestanding: no library calls.
 */

#ifndef UPKG_H
#define UPKG_H

#include <stdint.h>

#define PK_PACKAGES 64
#define PK_DEPENDS 8
#define PK_ID_MAX 31
#define PK_TEXT_MAX (64 * 1024)   /* the most of a catalogue read */
#define PK_PATH_MAX 255           /* ustar's: a prefix of 155 and 100 */

struct pk_package {
    char id[PK_ID_MAX + 1];
    uint32_t version;
    char label[24];
    char arch[16];
    char summary[128];
    char about[512];
    char licence[48];
    char source[160];
    uint64_t installed;             /* "size": bytes on the disk */
    char depends[PK_DEPENDS][PK_ID_MAX + 1];
    int ndepends;
    char file[64];
    uint32_t size;
    uint8_t sha[32];
    int has_file;
};

struct pk_catalogue {
    struct pk_package pkg[PK_PACKAGES];
    int count;
    uint32_t signed_len;            /* the bytes the signature covers */
    uint8_t sig[64];
    int has_sig;
};

static inline int pk_same(const char *s, int n, const char *w)
{
    int i = 0;
    for (; i < n && w[i]; i++)
        if (s[i] != w[i])
            return 0;
    return i == n && !w[i];
}

static inline int pk_len(const char *s)
{
    int n = 0;
    while (s[n])
        n++;
    return n;
}

static inline int pk_hex(char c)
{
    return c >= '0' && c <= '9' ? c - '0'
         : c >= 'a' && c <= 'f' ? c - 'a' + 10
         : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
}

static inline int pk_unhex(const char *s, int n, uint8_t *out, int bytes)
{
    if (n != 2 * bytes)
        return 0;
    for (int i = 0; i < bytes; i++) {
        int a = pk_hex(s[2 * i]), b = pk_hex(s[2 * i + 1]);
        if (a < 0 || b < 0)
            return 0;
        out[i] = (uint8_t)(a << 4 | b);
    }
    return 1;
}

/* A value into a field: cut where it fits, but never through a
   character of UTF-8; control characters become spaces, so that what
   a catalogue says cannot move a terminal's cursor */
static inline void pk_copy(char *out, int cap, const char *s, int n)
{
    if (n > cap - 1) {
        n = cap - 1;
        while (n > 0 && ((unsigned char)s[n] & 0xC0) == 0x80)
            n--;
    }
    for (int i = 0; i < n; i++)
        out[i] = ((unsigned char)s[i] < 0x20 || s[i] == 0x7F) ? ' ' : s[i];
    out[n] = 0;
}

/* Decimal, at most 19 digits: 0 when it is not one */
static inline uint64_t pk_number(const char *s, int n, int *ok)
{
    uint64_t v = 0;
    *ok = n > 0 && n <= 19;
    for (int i = 0; i < n && *ok; i++) {
        if (s[i] < '0' || s[i] > '9')
            *ok = 0;
        else
            v = v * 10 + (uint64_t)(s[i] - '0');
    }
    return *ok ? v : 0;
}

/* What a package may be called: lowercase letters and digits, and
   '-', '+', '.' after the first - as Debian's names go - which is also
   the name of its record on the disk, so never a way up or across */
static inline int pk_id_ok(const char *s, int n)
{
    if (n < 1 || n > PK_ID_MAX)
        return 0;
    for (int i = 0; i < n; i++) {
        char c = s[i];
        int letter = (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9');
        if (!letter && !(i && (c == '-' || c == '+' || c == '.')))
            return 0;
    }
    return 1;
}

/* A file on the server beside the catalogue: no folders, no way up */
static inline int pk_file_ok(const char *s, int n)
{
    if (n < 6 || n > 63 || s[0] == '.')
        return 0;
    for (int i = 0; i < n; i++)
        if (!((s[i] >= 'a' && s[i] <= 'z') || (s[i] >= 'A' && s[i] <= 'Z') ||
              (s[i] >= '0' && s[i] <= '9') || s[i] == '-' || s[i] == '_' ||
              s[i] == '.' || s[i] == '+'))
            return 0;
    return pk_same(s + n - 5, 5, ".tpkg");
}

static inline int pk_package_ok(const struct pk_package *p)
{
    return p->id[0] && p->version && p->arch[0] && p->has_file;
}

/* One "key value" line into the package it belongs to */
static inline void pk_field(struct pk_package *p, const char *k, int kn,
                            const char *v, int vn)
{
    int ok;
    if (pk_same(k, kn, "version")) {
        uint64_t n = pk_number(v, vn, &ok);
        p->version = ok && n <= 0xFFFFFFFFu ? (uint32_t)n : 0;
    } else if (pk_same(k, kn, "label"))
        pk_copy(p->label, sizeof(p->label), v, vn);
    else if (pk_same(k, kn, "arch"))
        pk_copy(p->arch, sizeof(p->arch), v, vn);
    else if (pk_same(k, kn, "summary"))
        pk_copy(p->summary, sizeof(p->summary), v, vn);
    else if (pk_same(k, kn, "about"))
        pk_copy(p->about, sizeof(p->about), v, vn);
    else if (pk_same(k, kn, "licence"))
        pk_copy(p->licence, sizeof(p->licence), v, vn);
    else if (pk_same(k, kn, "source"))
        pk_copy(p->source, sizeof(p->source), v, vn);
    else if (pk_same(k, kn, "size"))
        p->installed = pk_number(v, vn, &ok);
    else if (pk_same(k, kn, "depends")) {
        p->ndepends = 0;
        int at = 0;
        while (at < vn) {
            while (at < vn && v[at] == ' ')
                at++;
            int w = at;
            while (w < vn && v[w] != ' ')
                w++;
            if (w > at && pk_id_ok(v + at, w - at) &&
                p->ndepends < PK_DEPENDS)
                pk_copy(p->depends[p->ndepends++], PK_ID_MAX + 1, v + at,
                        w - at);
            at = w;
        }
    } else if (pk_same(k, kn, "file")) {
        /* "NAME SIZE SHA-256" */
        int w0 = 0;
        while (w0 < vn && v[w0] != ' ')
            w0++;
        int s0 = w0 + 1, s1 = s0;
        while (s1 < vn && v[s1] != ' ')
            s1++;
        p->has_file = 0;
        if (s0 >= vn || s1 >= vn || !pk_file_ok(v, w0))
            return;
        uint64_t size = pk_number(v + s0, s1 - s0, &ok);
        if (!ok || !size || size > 0xFFFFFFFFu ||
            !pk_unhex(v + s1 + 1, vn - s1 - 1, p->sha, 32))
            return;
        pk_copy(p->file, sizeof(p->file), v, w0);
        p->size = (uint32_t)size;
        p->has_file = 1;
    }
}

/* A catalogue: 0 read (its signature not checked yet: signed_len says
   which bytes it covers), -1 not a catalogue */
static inline int pk_parse(const char *t, uint32_t len, struct pk_catalogue *c)
{
    static const char head[] = "ThreadOS packages 1\n";
    c->count = 0;
    c->has_sig = 0;
    c->signed_len = 0;
    if (len > PK_TEXT_MAX || len < sizeof(head) - 1 ||
        !pk_same(t, sizeof(head) - 1, head))
        return -1;
    struct pk_package *cur = 0;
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
        if (pk_same(k, kn, "signature")) {
            /* the last line, and nothing after it but blank lines */
            for (uint32_t i = at; i < len; i++)
                if (t[i] != '\n' && t[i] != '\r' && t[i] != ' ')
                    return -1;
            if (!pk_unhex(v, vn, c->sig, 64))
                return -1;
            c->signed_len = start;
            c->has_sig = 1;
            break;
        }
        if (pk_same(k, kn, "package")) {
            if (cur && !pk_package_ok(cur))
                c->count--;               /* the one before was not whole */
            cur = 0;
            if (!pk_id_ok(v, vn) || c->count >= PK_PACKAGES)
                continue;
            int dup = 0;
            for (int i = 0; i < c->count; i++)
                dup |= pk_same(v, vn, c->pkg[i].id);
            if (dup)
                continue;
            cur = &c->pkg[c->count++];
            for (unsigned i = 0; i < sizeof(*cur); i++)
                ((char *)cur)[i] = 0;
            pk_copy(cur->id, sizeof(cur->id), v, vn);
            continue;
        }
        if (cur)
            pk_field(cur, k, kn, v, vn);
    }
    if (cur && !pk_package_ok(cur))
        c->count--;
    return 0;
}

static inline const struct pk_package *pk_find(const struct pk_catalogue *c,
                                               const char *id)
{
    for (int i = 0; i < c->count; i++)
        if (pk_same(id, pk_len(id), c->pkg[i].id))
            return &c->pkg[i];
    return 0;
}

/* --- the archive -------------------------------------------------- */

enum { PK_FILE = 1, PK_DIR, PK_LINK };

struct pk_entry {
    char path[PK_PATH_MAX + 1];     /* from the root, without the '/' */
    int type;
    uint32_t mode;                  /* the permission bits */
    uint64_t size;                  /* of a file */
    int64_t mtime;                  /* when it was last changed, seconds */
    const uint8_t *data;            /* a file's bytes, in the archive */
    char link[101];                 /* where a link points */
};

/* Octal in a field of n bytes, as tar writes numbers: spaces, digits,
   then a space or a zero. -1 when it is not (tar's base-256 for sizes
   past 8 GiB included: no package is that large). */
static inline int64_t pk_octal(const uint8_t *f, int n)
{
    int i = 0;
    while (i < n && f[i] == ' ')
        i++;
    int digits = 0;
    int64_t v = 0;
    for (; i < n && f[i] >= '0' && f[i] <= '7'; i++, digits++) {
        if (digits >= 21)
            return -1;
        v = v * 8 + (f[i] - '0');
    }
    if (!digits)
        return -1;
    for (; i < n; i++)
        if (f[i] != ' ' && f[i] != 0)
            return -1;
    return v;
}

/* A component of a path: not empty, not . or .., no control characters
   (a terminal would act on them when the path is shown) */
static inline int pk_part_ok(const char *s, int n)
{
    if (n < 1 || (n == 1 && s[0] == '.') ||
        (n == 2 && s[0] == '.' && s[1] == '.'))
        return 0;
    for (int i = 0; i < n; i++)
        if ((unsigned char)s[i] < 0x20 || s[i] == 0x7F || s[i] == '/' ||
            s[i] == '\\')
            return 0;
    return 1;
}

/* Where an entry may go: usr, or a path below it, one sound component
   after another - no '/' at the start, no way up */
static inline int pk_path_ok(const char *p)
{
    int n = pk_len(p);
    if (n < 3 || n > PK_PATH_MAX || !(p[0] == 'u' && p[1] == 's' &&
                                      p[2] == 'r' && (n == 3 || p[3] == '/')))
        return 0;
    int at = 0;
    while (at < n) {
        int w = at;
        while (w < n && p[w] != '/')
            w++;
        if (!pk_part_ok(p + at, w - at))
            return 0;
        at = w + 1;
        if (w == n - 1)                   /* a '/' at the end */
            return 0;
    }
    return 1;
}

/* Whether a link's target goes up ("../" in front): pkg.c then checks
   that no directory on the way to the link is a link itself */
static inline int pk_target_up(const char *t)
{
    return t[0] == '.' && t[1] == '.' && t[2] == '/';
}

/* Where the link at path may point: some ways up - no further than
   usr - and then sound names, at least one. "usr/bin/java" is in
   usr/bin, one below usr: one way up at most */
static inline int pk_target_ok(const char *path, const char *t)
{
    int depth = 0;
    for (const char *p = path; *p; p++)
        if (*p == '/')
            depth++;
    int n = pk_len(t), at = 0, ups = 0;
    while (pk_target_up(t + at)) {
        at += 3;
        ups++;
    }
    if (ups > depth - 1 || at == n)
        return 0;
    while (at <= n) {
        int w = at;
        while (w < n && t[w] != '/')
            w++;
        if (!pk_part_ok(t + at, w - at))
            return 0;
        at = w + 1;
    }
    return 1;
}

/* A string field of a header, which ends at a zero or at its end */
static inline int pk_field_len(const uint8_t *f, int n)
{
    int i = 0;
    while (i < n && f[i])
        i++;
    return i;
}

/* The next entry of the archive t[0..len), from *at: 1 with *e filled
   in and *at moved past it, 0 at the archive's end, -1 when it is not
   an archive pk can unpack - a header that does not add up, a kind of
   entry other than a directory, a file or a link (hard links, devices,
   long-name and pax records), a path or a link it may not write, a
   file's bytes past the end */
static inline int pk_tar_next(const uint8_t *t, uint64_t len, uint64_t *at,
                              struct pk_entry *e)
{
    if (*at > len || len - *at < 512)
        return *at == len ? 0 : -1;
    const uint8_t *h = t + *at;
    int zero = 1;
    for (int i = 0; i < 512 && zero; i++)
        zero = !h[i];
    if (zero)
        return 0;                         /* the end: a block of zeros */

    uint32_t sum = 0;
    int32_t ssum = 0;
    for (int i = 0; i < 512; i++) {
        uint8_t b = (i >= 148 && i < 156) ? ' ' : h[i];
        sum += b;
        ssum += (int8_t)b;
    }
    int64_t want = pk_octal(h + 148, 8);
    if (want < 0 || ((uint32_t)want != sum && want != ssum))
        return -1;
    if (!(h[257] == 'u' && h[258] == 's' && h[259] == 't' && h[260] == 'a' &&
          h[261] == 'r'))
        return -1;

    int64_t mode = pk_octal(h + 100, 8), size = pk_octal(h + 124, 12);
    int64_t mtime = pk_octal(h + 136, 12);
    if (mode < 0 || size < 0 || mtime < 0)
        return -1;
    char kind = (char)h[156];
    e->type = (kind == '0' || kind == 0) ? PK_FILE
            : kind == '5' ? PK_DIR : kind == '2' ? PK_LINK : 0;
    if (!e->type)
        return -1;

    /* prefix '/' name, without a "./" in front or a '/' behind */
    int pn = pk_field_len(h + 345, 155), nn = pk_field_len(h, 100), o = 0;
    char whole[155 + 1 + 100 + 1];
    for (int i = 0; i < pn; i++)
        whole[o++] = (char)h[345 + i];
    if (pn)
        whole[o++] = '/';
    for (int i = 0; i < nn; i++)
        whole[o++] = (char)h[i];
    whole[o] = 0;
    const char *p = whole;
    while (p[0] == '.' && p[1] == '/')
        p += 2;
    int plen = pk_len(p);
    if (e->type == PK_DIR && plen && p[plen - 1] == '/')
        plen--;
    if (plen > PK_PATH_MAX)
        return -1;
    for (int i = 0; i < plen; i++)
        e->path[i] = p[i];
    e->path[plen] = 0;
    if (!pk_path_ok(e->path))
        return -1;

    e->mode = (uint32_t)mode & 0777;
    e->mtime = mtime;
    e->size = 0;
    e->data = 0;
    e->link[0] = 0;
    uint64_t body = 0;
    if (e->type == PK_FILE) {
        body = (uint64_t)size;
        if (len - *at - 512 < body)
            return -1;
        e->size = body;
        e->data = h + 512;
    } else if (e->type == PK_LINK) {
        int ln = pk_field_len(h + 157, 100);
        for (int i = 0; i < ln; i++)
            e->link[i] = (char)h[157 + i];
        e->link[ln] = 0;
        if (!pk_target_ok(e->path, e->link))
            return -1;
    }
    uint64_t blocks = (body + 511) / 512 * 512;
    if (len - *at - 512 < blocks)
        return -1;
    *at += 512 + blocks;
    return 1;
}

#endif
