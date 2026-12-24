/* gamedeps: the libraries Luanti brings, asked on ThreadOS
 * (scripts/tests/t_gamedeps.py).
 *
 * zstd, in which Luanti keeps and sends its map blocks; libzip, with
 * which it unpacks the mods and games it installs; libogg and
 * libvorbis's vorbisfile, which every sound of its games goes
 * through. Run in a directory holding the files t_gamedeps made: what
 * comes out goes to the output as lines "gamedeps: ...", files made
 * here as base64, and every answer is worked out there by other means.
 *
 *   zframes.zst  frames built by hand from zstd's format (RFC 8878):
 *                raw and RLE blocks, a skippable frame among them
 *   broken.zst   the same with its magic number wrong
 *   zdata.bin    data to compress at three levels and as a stream
 *   in.zip       a zip Python's zipfile wrote; cut.zip, half of it
 *   a.ogg b.ogg  Minetest Game's sounds; broken.ogg, one with its
 *                identification header spoiled
 */

#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <vorbis/vorbisfile.h>
#include <zip.h>
#include <zlib.h>
/* ZSTD_findDecompressedSize, which adds up every frame of a stream, is
   among the calls zstd keeps for programs linked with its own copy */
#define ZSTD_STATIC_LINKING_ONLY
#include <zstd.h>

static void say(const char *fmt, ...) __attribute__((format(printf, 1, 2)));

static void say(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    printf("gamedeps: ");
    vprintf(fmt, ap);
    printf("\n");
    fflush(stdout);
    va_end(ap);
}

static unsigned char *slurp(const char *path, size_t *len)
{
    FILE *f = fopen(path, "rb");
    if (!f)
        return NULL;
    size_t cap = 1 << 16, n = 0;
    unsigned char *buf = malloc(cap);
    for (;;) {
        if (n == cap) {
            cap *= 2;
            buf = realloc(buf, cap);
        }
        size_t got = fread(buf + n, 1, cap - n, f);
        if (got == 0)
            break;
        n += got;
    }
    fclose(f);
    *len = n;
    return buf;
}

static unsigned long crc(const void *p, size_t n)
{
    return crc32(crc32(0L, Z_NULL, 0), p, (uInt)n);
}

/* A file as base64, on one line, so that the test can take it apart */
static void base64(const char *what, const unsigned char *p, size_t n)
{
    static const char abc[] =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    printf("gamedeps: %s ", what);
    for (size_t i = 0; i < n; i += 3) {
        unsigned v = p[i] << 16 | (i + 1 < n ? p[i + 1] << 8 : 0) |
                     (i + 2 < n ? p[i + 2] : 0);
        putchar(abc[v >> 18 & 63]);
        putchar(abc[v >> 12 & 63]);
        putchar(i + 1 < n ? abc[v >> 6 & 63] : '=');
        putchar(i + 2 < n ? abc[v & 63] : '=');
    }
    printf("\n");
    fflush(stdout);
}

/* ---- zstd -------------------------------------------------------- */

static void zstd_frames(void)
{
    size_t n;
    unsigned char *in = slurp("zframes.zst", &n);
    if (!in) {
        say("zstd: no zframes.zst");
        return;
    }
    unsigned long long size = ZSTD_findDecompressedSize(in, n);
    unsigned char *out = malloc(size ? size : 1);
    size_t got = ZSTD_decompress(out, size, in, n);
    if (ZSTD_isError(got))
        say("zstd frames: %s", ZSTD_getErrorName(got));
    else
        say("zstd frames: %llu said, %zu bytes, crc %08lx", size, got,
            crc(out, got));
    free(out);
    free(in);

    in = slurp("broken.zst", &n);
    if (in) {
        char tmp[64];
        got = ZSTD_decompress(tmp, sizeof tmp, in, n);
        say("zstd broken: %s", ZSTD_isError(got) ? ZSTD_getErrorName(got)
                                                 : "taken");
        free(in);
    }
}

static void zstd_levels(void)
{
    size_t n;
    unsigned char *in = slurp("zdata.bin", &n);
    if (!in) {
        say("zstd: no zdata.bin");
        return;
    }
    size_t bound = ZSTD_compressBound(n);
    unsigned char *z = malloc(bound), *back = malloc(n);
    static const int levels[] = { 1, 3, 19 };
    for (unsigned i = 0; i < sizeof levels / sizeof *levels; i++) {
        size_t zn = ZSTD_compress(z, bound, in, n, levels[i]);
        if (ZSTD_isError(zn)) {
            say("zstd level %d: %s", levels[i], ZSTD_getErrorName(zn));
            continue;
        }
        size_t bn = ZSTD_decompress(back, n, z, zn);
        say("zstd level %d: %zu to %zu, back %zu crc %08lx", levels[i], n, zn,
            ZSTD_isError(bn) ? 0 : bn, ZSTD_isError(bn) ? 0 : crc(back, bn));
    }

    /* As Luanti does it: a stream fed a piece at a time, read back
       into a buffer smaller than what comes out */
    ZSTD_CCtx *cc = ZSTD_createCCtx();
    ZSTD_CCtx_setParameter(cc, ZSTD_c_compressionLevel, 3);
    size_t zn = 0;
    for (size_t at = 0; at < n;) {
        size_t piece = n - at < 4096 ? n - at : 4096;
        ZSTD_inBuffer ib = { in + at, piece, 0 };
        ZSTD_EndDirective end = at + piece == n ? ZSTD_e_end : ZSTD_e_continue;
        size_t left;
        do {
            ZSTD_outBuffer ob = { z + zn, bound - zn, 0 };
            left = ZSTD_compressStream2(cc, &ob, &ib, end);
            zn += ob.pos;
        } while (!ZSTD_isError(left) && (end == ZSTD_e_end ? left != 0
                                                           : ib.pos < ib.size));
        at += piece;
    }
    ZSTD_freeCCtx(cc);
    ZSTD_DCtx *dc = ZSTD_createDCtx();
    ZSTD_inBuffer ib = { z, zn, 0 };
    size_t bn = 0, r = 1;
    while (ib.pos < ib.size && r != 0) {
        ZSTD_outBuffer ob = { back + bn, n - bn < 1000 ? n - bn : 1000, 0 };
        r = ZSTD_decompressStream(dc, &ob, &ib);
        if (ZSTD_isError(r))
            break;
        bn += ob.pos;
    }
    ZSTD_freeDCtx(dc);
    say("zstd stream: %zu to %zu, back %zu crc %08lx", n, zn, bn,
        crc(back, bn));

    /* One frame for the test to read itself: the first 2000 bytes */
    zn = ZSTD_compress(z, bound, in, n < 2000 ? n : 2000, 3);
    if (!ZSTD_isError(zn))
        base64("zstd frame", z, zn);
    free(z);
    free(back);
    free(in);
}

/* ---- libzip ------------------------------------------------------ */

static void zip_read(void)
{
    int err = 0;
    zip_t *za = zip_open("in.zip", ZIP_RDONLY, &err);
    if (!za) {
        zip_error_t ze;
        zip_error_init_with_code(&ze, err);
        say("zip in.zip: %s", zip_error_strerror(&ze));
        zip_error_fini(&ze);
        return;
    }
    zip_int64_t entries = zip_get_num_entries(za, 0);
    say("zip in.zip: %lld entries", (long long)entries);
    for (zip_int64_t i = 0; i < entries; i++) {
        zip_stat_t st;
        if (zip_stat_index(za, i, 0, &st) != 0) {
            say("zip entry %lld: %s", (long long)i, zip_strerror(za));
            continue;
        }
        /* read as Luanti's extractZipFile does: opened by index, read
           in pieces */
        unsigned long c = crc32(0L, Z_NULL, 0);
        zip_uint64_t total = 0;
        zip_file_t *zf = zip_fopen_index(za, i, 0);
        if (zf) {
            char buf[1500];
            zip_int64_t got;
            while ((got = zip_fread(zf, buf, sizeof buf)) > 0) {
                c = crc32(c, (const Bytef *)buf, (uInt)got);
                total += got;
            }
            zip_fclose(zf);
        }
        say("zip entry %lld name %s size %llu method %d crc %08x read %llu "
            "crc %08lx", (long long)i, st.name, (unsigned long long)st.size,
            st.comp_method, st.crc, (unsigned long long)total, c);
    }
    zip_close(za);

    za = zip_open("cut.zip", ZIP_RDONLY, &err);
    if (za) {
        say("zip cut.zip: taken");
        zip_close(za);
    } else {
        zip_error_t ze;
        zip_error_init_with_code(&ze, err);
        say("zip cut.zip: refused, %s", zip_error_strerror(&ze));
        zip_error_fini(&ze);
    }
}

static void zip_write(void)
{
    /* text the test makes too: lines that repeat with a number, which
       Deflate shrinks */
    static char text[3000];
    size_t tn = 0;
    for (int i = 0; tn + 40 < sizeof text; i++)
        tn += (size_t)snprintf(text + tn, sizeof text - tn,
                               "line %d of the readme, written here\n", i);
    static unsigned char raw[256];
    for (int i = 0; i < 256; i++)
        raw[i] = (unsigned char)i;

    int err = 0;
    remove("out.zip");
    zip_t *za = zip_open("out.zip", ZIP_CREATE | ZIP_EXCL, &err);
    if (!za) {
        say("zip out.zip: cannot make it (%d)", err);
        return;
    }
    zip_source_t *s1 = zip_source_buffer(za, text, tn, 0);
    zip_int64_t i1 = zip_file_add(za, "readme.txt", s1, ZIP_FL_ENC_UTF_8);
    zip_set_file_compression(za, i1, ZIP_CM_DEFLATE, 9);
    zip_source_t *s2 = zip_source_buffer(za, raw, sizeof raw, 0);
    zip_int64_t i2 = zip_file_add(za, "sub/raw.bin", s2, ZIP_FL_ENC_UTF_8);
    zip_set_file_compression(za, i2, ZIP_CM_STORE, 0);
    zip_dir_add(za, "empty", ZIP_FL_ENC_UTF_8);
    if (zip_close(za) != 0) {
        say("zip out.zip: %s", zip_strerror(za));
        zip_discard(za);
        return;
    }
    size_t n;
    unsigned char *z = slurp("out.zip", &n);
    if (z) {
        base64("zip out.zip", z, n);
        free(z);
    }
}

/* ---- Ogg Vorbis -------------------------------------------------- */

static void ogg(const char *path)
{
    OggVorbis_File vf;
    int r = ov_fopen(path, &vf);
    if (r != 0) {
        say("ogg %s: refused, %d", path, r);
        return;
    }
    vorbis_info *vi = ov_info(&vf, -1);
    long long total = ov_pcm_total(&vf, -1);
    int channels = vi->channels;
    long rate = vi->rate;

    /* 16-bit little-endian signed, as Luanti hands it to OpenAL */
    char buf[4096];
    int section;
    long got;
    long long frames = 0;
    unsigned long c = crc32(0L, Z_NULL, 0);
    int peak = 0;
    /* the loudness of each 4096 frames: the mean of |sample| */
    static long long env[4096];
    int nenv = 0;
    long long acc = 0, in_block = 0;
    while ((got = ov_read(&vf, buf, sizeof buf, 0, 2, 1, &section)) > 0) {
        c = crc32(c, (const Bytef *)buf, (uInt)got);
        for (long o = 0; o + 1 < got; o += 2) {
            int v = (int16_t)((unsigned char)buf[o] |
                              (unsigned char)buf[o + 1] << 8);
            int a = v < 0 ? -v : v;
            if (a > peak)
                peak = a;
            acc += a;
            if (++in_block == 4096L * channels) {
                if (nenv < 4096)
                    env[nenv++] = acc / in_block;
                acc = in_block = 0;
            }
        }
        frames += got / (2 * channels);
    }
    ov_clear(&vf);
    say("ogg %s: channels %d rate %ld frames %lld read %lld peak %d crc %08lx",
        path, channels, rate, total, frames, peak, c);
    printf("gamedeps: ogg %s loudness", path);
    for (int i = 0; i < nenv; i++)
        printf(" %lld", env[i]);
    printf("\n");
    fflush(stdout);
}

int main(void)
{
    say("zstd %s, libzip %s, %s", ZSTD_versionString(), zip_libzip_version(),
        vorbis_version_string());
    zstd_frames();
    zstd_levels();
    zip_read();
    zip_write();
    ogg("a.ogg");
    ogg("b.ogg");
    ogg("broken.ogg");
    say("done");
    return 0;
}
