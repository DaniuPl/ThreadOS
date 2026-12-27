/* Putting ThreadOS's parsers through damaged data
 *
 * The certificate and HTML parsers get their data straight off the
 * network, so they have to stand any rubbish at all. This program runs
 * them on the host - with the address and undefined-behaviour
 * sanitizers - on input given in a file or on stdin. The script
 * scripts/fuzz_parsers.py feeds it thousands of cases made by damaging
 * data that was correct.
 *
 * Usage: harness <x509|html|http|ecdsa|inflate|jpeg|cookie|gif|png|svg|webp|
 *                 brotli|woff|exif|sched|market|pkgcat|pkgtar> <file>
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "ux509.h"
#include "uecdsa.h"
#include "uhtml.h"
#include "uinflate.h"
#include "ujpeg.h"
#include "ucookie.h"
#include "ugif.h"
#include "upng.h"
#include "usvg.h"
#include "uwebp.h"
#include "uwoff2.h"
#include "uexif.h"
#include "usched.h"
#include "umarket.h"
#include "upkg.h"

#define MAX_INPUT (1 << 20)

/* The input goes into a buffer of exactly the length of the data. If
   it sat in a big static array, a read a few bytes past the end of the
   data would fit inside it and the sanitizer would notice nothing - and
   those are exactly the bugs we are here to catch. */
static unsigned char scratch[MAX_INPUT];

/* --- HTTP: taken out of uhttp.h, so as not to pull all of TLS in --- */

static int http_line_scan(const char *hdr, int hlen)
{
    int status = 0, found = 0;

    if (hlen > 12)
        status = (hdr[9] - '0') * 100 + (hdr[10] - '0') * 10 + (hdr[11] - '0');

    for (int p = 0; p < hlen;) {
        int q = p;
        while (q < hlen && hdr[q] != '\r')
            q++;
        if (q + 1 >= hlen)
            break;
        found++;
        p = q + 2;
    }
    return status + found;
}

static void run_x509(const unsigned char *data, size_t len)
{
    struct x509_cert c;
    if (x509_parse(&c, data, (uint32_t)len) < 0)
        return;

    /* Touch every field the rest of the system reads */
    volatile int sink = c.sig_alg + c.key_type + c.is_ca + c.ec_bits;
    (void)sink;
    x509_matches_host(&c, "threados.test");
    x509_matches_host(&c, "*.example.com");
    if (c.tbs && c.tbs_len)
        (void)c.tbs[c.tbs_len - 1];
    if (c.sig && c.sig_len)
        (void)c.sig[c.sig_len - 1];
    if (c.mod && c.mod_len)
        (void)c.mod[c.mod_len - 1];
    if (c.ec_point && c.ec_point_len)
        (void)c.ec_point[c.ec_point_len - 1];
}

static void run_html(const unsigned char *data, size_t len)
{
    struct html_doc d;
    int cap = (int)(len < MAX_INPUT / 2 ? len + 2 : MAX_INPUT);
    char *outbuf = malloc(cap);     /* to the byte as well, with nothing spare */

    memset(&d, 0, sizeof(d));
    d.src = (const char *)data;
    d.src_len = (int)len;
    d.text = outbuf;
    d.text_max = cap;

    html_extract(&d);
    html_layout(&d, 38);

    for (int i = 0; i < d.line_count; i++) {
        struct html_line *l = &d.lines[i];
        if (l->start < 0 || l->len < 0 || l->start + l->len > d.text_len) {
            fprintf(stderr, "a line outside the text: %d+%d > %d\n",
                    l->start, l->len, d.text_len);
            abort();
        }
        for (int k = 0; k < l->len; k++)
            (void)html_link_at(&d, l->start + k);
    }
    for (int i = 0; i < d.link_count; i++) {
        struct html_link *k = &d.links[i];
        if (k->start < 0 || k->end > d.text_len || k->start > k->end) {
            fprintf(stderr, "odnosnik poza tekstem: %d..%d (tekst %d)\n",
                    k->start, k->end, d.text_len);
            abort();
        }
    }
    free(outbuf);
}

static void run_http(const unsigned char *data, size_t len)
{
    volatile int r = http_line_scan((const char *)data, (int)len);
    (void)r;
}

static void run_ecdsa(const unsigned char *data, size_t len)
{
    /* The public key and the hash are fixed - it is the signature itself
       that gets damaged */
    static uint8_t pub[97];
    static uint8_t hash[48];
    for (int i = 0; i < 97; i++)
        pub[i] = (uint8_t)(i * 7 + 1);
    pub[0] = 0x04;
    for (int i = 0; i < 48; i++)
        hash[i] = (uint8_t)i;

    ecdsa_verify_der(&ec_p256, pub, 65, hash, 32, data, (uint32_t)len);
    ecdsa_verify_der(&ec_p384, pub, 97, hash, 48, data, (uint32_t)len);
}

/* The picture decoders. A picture arrives from the network exactly as
   a certificate does, so it gets the same treatment - and it is the
   one place where the input decides how much is written, which is the
   kind of arithmetic a corrupted file is best at breaking. */
static void run_inflate(const unsigned char *data, size_t len)
{
    unsigned char *out = malloc(1 << 20);
    if (!out)
        return;
    inflate_zlib(data, (unsigned)len, out, 1 << 20);
    inflate_raw(data, (unsigned)len, out, 1 << 20);
    free(out);
}

static void run_jpeg(const unsigned char *data, size_t len)
{
    unsigned char *mem = malloc(4 << 20);
    if (!mem)
        return;
    int w = 0, h = 0;
    const char *why = "?";
    if (jpeg_decode(data, (unsigned)len, mem, 4 << 20, &w, &h, &why) == 0) {
        /* Every pixel, because the planes are read through a
           calculation that a strange set of sampling factors could
           push outside them */
        volatile int sink = 0;
        for (int y = 0; y < h; y++)
            for (int x = 0; x < w; x++) {
                int r, g, b;
                jpeg_pixel(x, y, &r, &g, &b);
                sink += r + g + b;
            }
        (void)sink;
    }
    free(mem);
}

/* Set-Cookie headers, a line each, then the jar they make: what a page
   gets back, and the jar saved and read in again. A jar written and
   read back must write the same again - otherwise a cookie would
   change between two runs of the browser. */
static void run_cookie(const unsigned char *data, size_t len)
{
    static struct cookie_jar jar, again;
    static char line[2048], text[65536], text2[65536], hdr[8192];
    jar.n = 0;
    for (size_t p = 0; p < len;) {
        size_t e = p;
        while (e < len && data[e] != '\n')
            e++;
        size_t n = e - p < sizeof(line) - 1 ? e - p : sizeof(line) - 1;
        memcpy(line, data + p, n);
        line[n] = '\0';
        ck_set(&jar, line, "www.example.com", "/a/b?q=1", (int)(p & 1),
               1900000000);
        p = e + 1;
    }
    static const char *paths[] = { "/", "/a", "/a/b", "/a/bc", "/x?y" };
    for (int i = 0; i < 5; i++) {
        ck_header(&jar, "www.example.com", paths[i], 1, 1900000000, hdr,
                  sizeof(hdr));
        ck_header(&jar, "example.com", paths[i], 0, 1900000000, hdr,
                  sizeof(hdr));
    }
    int n = ck_save(&jar, text, sizeof(text));
    ck_load(&again, text, n);
    int n2 = ck_save(&again, text2, sizeof(text2));
    if (n != n2 || memcmp(text, text2, (size_t)n)) {
        fprintf(stderr, "the jar changed on the way through its file\n");
        abort();
    }
    /* And the input as a jar file of its own */
    ck_load(&again, (const char *)data, (int)len);
    ck_save(&again, text2, sizeof(text2));
}

static void run_gif(const unsigned char *data, size_t len)
{
    size_t max = (size_t)GIF_MAX_SIDE * 64 * 4;
    unsigned char *out = malloc(max);
    int w = 0, h = 0;
    const char *why = "";
    if (out)
        gif_decode(data, (unsigned)len, out, (unsigned)max, &w, &h, &why);
    free(out);
}

/* An SVG drawn at its own size and at a size of its own choosing:
   the parser, the paths, the strokes and the fills all go through it */
static void run_svg(const unsigned char *data, size_t len)
{
    unsigned char *px = 0;
    int w = 0, h = 0;
    const char *why = "";
    if (svg_render((const char *)data, (unsigned)len, 64, 48, &px, &w, &h,
                   &why) == 0)
        free(px);
    if (w > 0 && h > 0 && w <= 512 && h <= 512 &&
        svg_render((const char *)data, (unsigned)len, 0, 0, &px, &w, &h,
                   &why) == 0)
        free(px);
}

static void run_webp(const unsigned char *data, size_t len)
{
    unsigned char *px = 0;
    int w = 0, h = 0;
    const char *why = "";
    if (webp_decode(data, len, &px, &w, &h, &why) == 0)
        free(px);
}

static void run_brotli(const unsigned char *data, size_t len)
{
    static unsigned char out[4 << 20];
    brotli_decode(data, (uint32_t)len, out, sizeof(out));
}

/* WOFF and WOFF2, unpacked into an sfnt the way the browser does */
static void run_woff(const unsigned char *data, size_t len)
{
    unsigned char *sfnt = 0;
    uint32_t n = 0;
    if (woff2_unpack(data, (uint32_t)len, &sfnt, &n) == 0)
        free(sfnt);
    uint32_t size = woff_sfnt_size(data, (uint32_t)len);
    if (size) {
        unsigned char *out = malloc(size);
        if (out) {
            woff_unpack(data, (uint32_t)len, out, size);
            free(out);
        }
    }
}

/* Not a fuzz target either: the pixels decoded, "w h" and then RGBA in
   hex, for scripts/fuzz_parsers.py to hold against Pillow's */
static void run_gifpixels(const unsigned char *data, size_t len)
{
    size_t max = 1 << 22;
    unsigned char *out = malloc(max);
    int w = 0, h = 0;
    const char *why = "";
    if (out && gif_decode(data, (unsigned)len, out, (unsigned)max, &w, &h,
                          &why) == 0) {
        printf("%d %d\n", w, h);
        for (long i = 0; i < (long)w * h * 4; i++)
            printf("%02x", out[i]);
        printf("\n");
    } else {
        printf("error %s\n", why);
    }
    free(out);
}

/* A picture's Exif date (user/uexif.h): the Gallery reads it from
   any file put among a person's pictures */
static void run_exif(const unsigned char *data, size_t len)
{
    struct exif_when w;
    exif_when(data, len, &w);
    exif_turn(data, len);
}

/* Not a fuzz target: the date found and which way up a JPEG is, for
   scripts/fuzz_parsers.py to hold against what Pillow reads from the
   same file */
static void run_exifwhen(const unsigned char *data, size_t len)
{
    struct exif_when w;
    if (exif_when(data, len, &w) == 0)
        printf("%04d:%02d:%02d %02d:%02d:%02d\n", w.year, w.month, w.day,
               w.hour, w.min, w.sec);
    else
        printf("none\n");
    printf("%d\n", exif_turn(data, len));
}

/* A person's schedule (user/usched.h): the kernel's desktop reads it
   each minute, and ~/.schedule-ran beside it. The first eight bytes
   are a minute to work the tasks' times out from. */
static void run_sched(const unsigned char *data, size_t len)
{
    struct sched_task t[SCHED_MAX];
    unsigned ids[SCHED_MAX];
    long long mins[SCHED_MAX], now = 0;
    char line[SCHED_CMD + 32];
    int bad;
    for (size_t i = 0; i < 8 && i < len; i++)
        now = now << 8 | data[i];
    int n = sched_parse((const char *)data, (int)len, t, SCHED_MAX, &bad);
    for (int k = 0; k < n; k++) {
        sched_format(&t[k], line, (int)sizeof(line));
        (void)sched_id(&t[k]);
        (void)sched_prev(&t[k], now % (1LL << 40));
        (void)sched_next(&t[k], now % (1LL << 40));
    }
    sched_parse_ran((const char *)data, (int)len, ids, mins, SCHED_MAX);
}

/* Not a fuzz target: a schedule whose first line is the minute "now",
   each task as the file keeps it, its number, when it was last due and
   when it is next - for scripts/fuzz_parsers.py to hold against
   Python's datetime - then how many lines were not tasks */
static void run_schedwhen(const unsigned char *data, size_t len)
{
    const char *s = (const char *)data;
    long long now = 0;
    size_t i = 0;
    for (; i < len && s[i] >= '0' && s[i] <= '9'; i++)
        now = now * 10 + (s[i] - '0');
    while (i < len && s[i] != '\n')
        i++;
    if (i < len)
        i++;
    static struct sched_task t[SCHED_MAX];
    char line[SCHED_CMD + 32];
    int bad;
    int n = sched_parse(s + i, (int)(len - i), t, SCHED_MAX, &bad);
    for (int k = 0; k < n; k++) {
        sched_format(&t[k], line, (int)sizeof(line));
        printf("%s\t%08x\t%lld\t%lld\n", line, sched_id(&t[k]),
               sched_prev(&t[k], now), sched_next(&t[k], now));
    }
    printf("bad %d\n", bad);
}

/* Market's catalogue (user/umarket.h): it comes off the network, and
   is read in full before its signature is checked */
static void run_market(const unsigned char *data, size_t len)
{
    static struct mk_catalogue c;
    if (mk_parse((const char *)data, (uint32_t)len, &c) != 0)
        return;
    (void)mk_find(&c, c.featured);
    for (int i = 0; i < c.count; i++)
        (void)mk_find(&c, c.app[i].id);
}

/* Not a fuzz target: what the catalogue says, a field a line, for
   scripts/fuzz_parsers.py to hold against its own reading of the
   format */
static void run_marketdump(const unsigned char *data, size_t len)
{
    static struct mk_catalogue c;
    if (mk_parse((const char *)data, (uint32_t)len, &c) != 0) {
        printf("not a catalogue\n");
        return;
    }
    printf("featured %s\nsigned %u %d\n", c.featured, c.signed_len,
           c.has_sig);
    if (c.has_sig) {
        printf("sig ");
        for (int i = 0; i < 64; i++)
            printf("%02x", c.sig[i]);
        printf("\n");
    }
    for (int i = 0; i < c.count; i++) {
        const struct mk_app *a = &c.app[i];
        printf("app %s\nname %s\nname.pl %s\nversion %u\nlabel %s\n"
               "section %s\ndye %06x\nglyph %s\nwhat %s\nwhat.pl %s\n"
               "summary %s\nby %s\nworks %s\nabout %s\n",
               a->id, a->name, a->name_pl, a->version, a->label,
               mk_sections[a->section], a->dye, a->glyph, a->what,
               a->what_pl, a->summary, a->by, a->works, a->about);
        for (int k = 0; k < a->nnews; k++)
            printf("new %s\n", a->news[k]);
        for (int u = 0; u < MK_USES; u++)
            if (a->uses >> u & 1)
                printf("uses %s %s\n", mk_uses[u], a->use_note[u]);
        printf("licence %s\nbuilt %s\nlibraries %s\nsource %s\n"
               "file %s %u ", a->licence, a->built, a->libraries, a->source,
               a->file, a->size);
        for (int k = 0; k < 32; k++)
            printf("%02x", a->sha[k]);
        printf("\n");
    }
}

/* pkg's catalogue (user/upkg.h): off the network, and read in full
   before its signature is checked, as Market's is */
static void run_pkgcat(const unsigned char *data, size_t len)
{
    static struct pk_catalogue c;
    if (pk_parse((const char *)data, (uint32_t)len, &c) != 0)
        return;
    for (int i = 0; i < c.count; i++) {
        (void)pk_find(&c, c.pkg[i].id);
        for (int k = 0; k < c.pkg[i].ndepends; k++)
            (void)pk_find(&c, c.pkg[i].depends[k]);
    }
}

/* Not a fuzz target: what the catalogue says, for scripts/fuzz_parsers.py
   to hold against its reading of the format */
static void run_pkgcatdump(const unsigned char *data, size_t len)
{
    static struct pk_catalogue c;
    if (pk_parse((const char *)data, (uint32_t)len, &c) != 0) {
        printf("not a catalogue\n");
        return;
    }
    printf("signed %u %d\n", c.signed_len, c.has_sig);
    if (c.has_sig) {
        printf("sig ");
        for (int i = 0; i < 64; i++)
            printf("%02x", c.sig[i]);
        printf("\n");
    }
    for (int i = 0; i < c.count; i++) {
        const struct pk_package *p = &c.pkg[i];
        printf("package %s\nversion %u\nlabel %s\narch %s\nsummary %s\n"
               "about %s\nlicence %s\nsource %s\nsize %llu\ndepends",
               p->id, p->version, p->label, p->arch, p->summary, p->about,
               p->licence, p->source, (unsigned long long)p->installed);
        for (int k = 0; k < p->ndepends; k++)
            printf(" %s", p->depends[k]);
        printf("\nfile %s %u ", p->file, p->size);
        for (int k = 0; k < 32; k++)
            printf("%02x", p->sha[k]);
        printf("\n");
    }
}

/* A package's archive, after gzip (pkg.c unpacks it whole first): the
   entries are walked and every byte of a file's data is read, as the
   unpacking writes them */
static void run_pkgtar(const unsigned char *data, size_t len)
{
    static struct pk_entry e;
    uint64_t at = 0;
    unsigned sum = 0;
    while (pk_tar_next(data, len, &at, &e) == 1)
        for (uint64_t i = 0; i < e.size; i++)
            sum += e.data[i];
    if (sum == 0xFFFFFFFFu)
        printf("!\n");
}

/* Not a fuzz target: the archive's entries as pkg reads them, each
   file's data by its FNV-1a, for scripts/fuzz_parsers.py to hold
   against Python's tarfile */
static void run_pkgtardump(const unsigned char *data, size_t len)
{
    static struct pk_entry e;
    static const char *kinds[] = {"?", "file", "dir", "link"};
    uint64_t at = 0;
    int r;
    while ((r = pk_tar_next(data, len, &at, &e)) == 1) {
        uint64_t h = 0xcbf29ce484222325ull;
        for (uint64_t i = 0; i < e.size; i++)
            h = (h ^ e.data[i]) * 0x100000001b3ull;
        printf("%s %03o %llu %lld %016llx %s", kinds[e.type], e.mode,
               (unsigned long long)e.size, (long long)e.mtime,
               (unsigned long long)h, e.path);
        if (e.type == PK_LINK)
            printf(" -> %s", e.link);
        printf("\n");
    }
    printf(r == 0 ? "end\n" : "refused\n");
}

/* A PNG into a buffer as large as its header asks, within reason */
static int png_run(const unsigned char *data, size_t len, unsigned char **px,
                   int *w, int *h, const char **why)
{
    int pw = 0, ph = 0;
    *px = 0;
    *why = "not a PNG";
    if (png_size(data, (unsigned)len, &pw, &ph) < 0 || pw <= 0 || ph <= 0 ||
        (long)pw * ph > (1 << 20))
        return -1;
    unsigned out_max = (unsigned)pw * (unsigned)ph * 4;
    unsigned work_max = (unsigned)png_work_size(pw, ph, (unsigned)len);
    unsigned char *out = malloc(out_max), *work = malloc(work_max);
    int r = -1;
    if (out && work)
        r = png_decode(data, (unsigned)len, out, out_max, work, work_max, w, h,
                       why);
    free(work);
    if (r < 0) {
        free(out);
        return -1;
    }
    *px = out;
    return 0;
}

static void run_png(const unsigned char *data, size_t len)
{
    unsigned char *px;
    int w, h;
    const char *why;
    if (png_run(data, len, &px, &w, &h, &why) == 0)
        free(px);
}

/* Not a fuzz target: as gifpixels, for PNGs */
static void run_pngpixels(const unsigned char *data, size_t len)
{
    unsigned char *px;
    int w = 0, h = 0;
    const char *why = "";
    if (png_run(data, len, &px, &w, &h, &why) == 0) {
        printf("%d %d\n", w, h);
        for (long i = 0; i < (long)w * h * 4; i++)
            printf("%02x", px[i]);
        printf("\n");
        free(px);
    } else {
        printf("error %s\n", why);
    }
}

/* Not a fuzz target: a date a line in, the seconds since 1970 the
   cookie rules make of it out - for scripts/fuzz_parsers.py to hold
   against Python's own calendar */
static void run_cookiedate(const unsigned char *data, size_t len)
{
    for (size_t p = 0; p < len;) {
        size_t e = p;
        while (e < len && data[e] != '\n')
            e++;
        printf("%lld\n", (long long)ck_date((const char *)data + p,
                                            (int)(e - p)));
        p = e + 1;
    }
}

int main(int argc, char **argv)
{
    if (argc < 3) {
        fprintf(stderr,
                "usage: %s <x509|html|http|ecdsa|inflate|jpeg|cookie> "
                "<file>\n",
                argv[0]);
        return 2;
    }

    FILE *f = strcmp(argv[2], "-") ? fopen(argv[2], "rb") : stdin;
    if (!f) {
        perror(argv[2]);
        return 2;
    }
    size_t len = fread(scratch, 1, sizeof(scratch), f);
    if (f != stdin)
        fclose(f);

    unsigned char *input = malloc(len ? len : 1);
    if (!input)
        return 2;
    memcpy(input, scratch, len);

    if (!strcmp(argv[1], "x509"))
        run_x509(input, len);
    else if (!strcmp(argv[1], "html"))
        run_html(input, len);
    else if (!strcmp(argv[1], "http"))
        run_http(input, len);
    else if (!strcmp(argv[1], "ecdsa"))
        run_ecdsa(input, len);
    else if (!strcmp(argv[1], "inflate"))
        run_inflate(input, len);
    else if (!strcmp(argv[1], "jpeg"))
        run_jpeg(input, len);
    else if (!strcmp(argv[1], "cookie"))
        run_cookie(input, len);
    else if (!strcmp(argv[1], "cookiedate"))
        run_cookiedate(input, len);
    else if (!strcmp(argv[1], "gif"))
        run_gif(input, len);
    else if (!strcmp(argv[1], "gifpixels"))
        run_gifpixels(input, len);
    else if (!strcmp(argv[1], "png"))
        run_png(input, len);
    else if (!strcmp(argv[1], "pngpixels"))
        run_pngpixels(input, len);
    else if (!strcmp(argv[1], "svg"))
        run_svg(input, len);
    else if (!strcmp(argv[1], "webp"))
        run_webp(input, len);
    else if (!strcmp(argv[1], "brotli"))
        run_brotli(input, len);
    else if (!strcmp(argv[1], "woff"))
        run_woff(input, len);
    else if (!strcmp(argv[1], "exif"))
        run_exif(input, len);
    else if (!strcmp(argv[1], "exifwhen"))
        run_exifwhen(input, len);
    else if (!strcmp(argv[1], "sched"))
        run_sched(input, len);
    else if (!strcmp(argv[1], "schedwhen"))
        run_schedwhen(input, len);
    else if (!strcmp(argv[1], "market"))
        run_market(input, len);
    else if (!strcmp(argv[1], "marketdump"))
        run_marketdump(input, len);
    else if (!strcmp(argv[1], "pkgcat"))
        run_pkgcat(input, len);
    else if (!strcmp(argv[1], "pkgcatdump"))
        run_pkgcatdump(input, len);
    else if (!strcmp(argv[1], "pkgtar"))
        run_pkgtar(input, len);
    else if (!strcmp(argv[1], "pkgtardump"))
        run_pkgtardump(input, len);
    else {
        fprintf(stderr, "no such parser: %s\n", argv[1]);
        free(input);
        return 2;
    }

    free(input);
    return 0;
}
