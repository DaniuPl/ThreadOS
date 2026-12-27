/* ggallery - the pictures in the Gallery folder
 *
 * A person's pictures are in one place, the Gallery folder in their
 * home, and the Camera saves into it too. This shows them as they
 * look rather than as names: a square for each, the picture shrunk to
 * fit it, the name under it. A click opens one over the whole window;
 * the arrow keys, or a click at either side of it, go to the one
 * before or after, and Back (or Backspace) returns to all of them.
 *
 * Every picture is read by the system's own decoders - PNG, GIF, WebP
 * and SVG, the ones the viewer and the browser use - and a JPEG by
 * libjpeg-turbo, because what is here comes off cameras and phones: it
 * takes pictures of any size and the progressive ones, and hands one
 * over at an eighth of its size for hardly more than reading it, which
 * is what a square needs of twelve megapixels. They are read into four
 * bytes a pixel, and shrunk by averaging every pixel that falls into a
 * pixel of the square: a nearest-neighbour thumbnail of a photograph
 * is noise. A picture is decoded once for its square, one per pass of
 * the loop, so the window is there at once and fills as it goes; the
 * folder is looked at again every two seconds, so a photo just taken
 * appears without asking.
 *
 * In the Weave style it is drawn as docs/weave/canvas/Media.dc.html
 * has it (the part under "--- Weave" below): the pictures, and those
 * in the folders one level down, in squares of one size under the day
 * they were taken - the camera's date in the Exif block (user/uexif.h),
 * or the file's - or the month or the folder; picked with a knot, and
 * moved to the Trash Files keeps.
 *
 * Started with the path of a picture - which is how Files opens a photo
 * off a memory card - it shows that one, among those in its folder.
 *
 * Built against musl: decoding a folder of pictures needs memory given
 * back, which the plain programs' allocator never does.
 */

#include "uapi.h"
#include "udraw.h"
#include "ulocale.h"
#include "upng.h"
#include "ugif.h"
#include "uwebp.h"
#include "usvg.h"
#include "uexif.h"

#include <math.h>
#include <setjmp.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <jpeglib.h>

#define W0 520
#define H0 380
#define PAD 12                /* round the grid */
#define HEAD_H 44             /* the name and the count, over the grid */
#define THUMB 104             /* a picture's square */
#define CELL_W 120            /* one picture: its square and its name */
#define CELL_H 132
#define NAME_Y 108            /* the name's row, from the square's top */
#define NAME_H 16
#define VIEW_BAR_H 32         /* one picture: Back, its name, which one */
#define BACK_W 64
#define PICS_MAX 200
#define FILE_MAX (24 * 1024 * 1024)
#define PIXELS_MAX (16 * 1024 * 1024)
#define JPEG_PIXELS_MAX 120000000L      /* one read at a part of its size */
#define RESCAN_TICKS 25       /* the folder again: 25 passes of 80 ms */

#define PATH_MAX_G 260       /* a picture's path inside the Gallery folder */

struct pic {
    char name[PATH_MAX_G];    /* "x.png", or "Trips/y.jpg" one folder down */
    uint32_t size;
    int state;                /* 0 not read yet, 1 shown, -1 cannot be */
    int tw, th;               /* the shrunk picture, inside the square */
    uint32_t *thumb;
    /* Weave's: when it was taken, as seconds since 1970 on the wall
       clock - from Exif (dated 2) or the file's own time (dated 1) */
    long long when;
    int dated;
    int picked;
    int stale;                /* its square was made for another size */
};

static struct pic pics[PICS_MAX];
static int npics;
static int win = -1;
static int cw = W0, ch = H0;
static int scroll;            /* how far the grid has moved up */
static int open_i = -1;       /* the picture shown on its own, or -1 */
static struct ud_look l;
static char gallery[512];     /* its full path */
static int elsewhere;         /* it is not the Gallery folder, but the one
                                 of a picture this was started with */
static char asked[PATH_MAX_G];    /* that picture's name */

/* The view of one picture, kept until the picture or the window
   changes: shrinking a photo again on every redraw would be slow */
static uint32_t *view;
static int view_of = -1, view_cw, view_ch, view_w, view_h;
static const char *view_why;

/* --- reading pictures ------------------------------------------------- */

static int ends_with(const char *s, const char *tail)
{
    size_t n = strlen(s), t = strlen(tail);
    if (n < t)
        return 0;
    for (size_t i = 0; i < t; i++) {
        char a = s[n - t + i];
        if (a >= 'A' && a <= 'Z')
            a = (char)(a - 'A' + 'a');
        if (a != tail[i])
            return 0;
    }
    return 1;
}

static int is_picture(const char *name)
{
    return ends_with(name, ".png") || ends_with(name, ".jpg") ||
           ends_with(name, ".jpeg") || ends_with(name, ".gif") ||
           ends_with(name, ".webp") || ends_with(name, ".svg");
}

static unsigned char *read_file(const char *name, uint32_t size,
                                uint32_t *got)
{
    if (!size || size > FILE_MAX)
        return 0;
    int fd = (int)sys_open(name, 0);
    if (fd < 0)
        return 0;
    unsigned char *d = malloc(size + 1);
    uint32_t have = 0;
    while (d && have < size) {
        int64_t n = sys_read(fd, d + have, size - have);
        if (n <= 0)
            break;
        have += (uint32_t)n;
    }
    sys_close(fd);
    if (d)
        d[have] = 0;          /* an SVG is text */
    *got = have;
    return d;
}

/* --- JPEG --- */

struct jpeg_work {
    struct jpeg_decompress_struct c;
    struct jpeg_error_mgr mgr;
    jmp_buf back;                /* where a picture that is broken goes */
    const unsigned char *d;
    uint32_t n;
    int across, down;            /* the box, as the picture lies */
    unsigned char *out;
    const char *why;
};

static void jpeg_gave_up(j_common_ptr c)
{
    longjmp(((struct jpeg_work *)c->client_data)->back, 1);
}

static void jpeg_quiet(j_common_ptr c, int level)
{
    (void)c;
    (void)level;
}

/* The picture as it was meant to be held: 'turn' is Exif's number for
   how the camera was (user/uexif.h) */
static unsigned char *upright(unsigned char *in, int turn, int *w, int *h)
{
    int sw = *w, sh = *h, ow = turn >= 5 ? sh : sw, oh = turn >= 5 ? sw : sh;
    uint32_t *out = malloc((size_t)ow * (size_t)oh * 4);
    const uint32_t *px = (const uint32_t *)(const void *)in;
    for (int y = 0; out && y < oh; y++)
        for (int x = 0; x < ow; x++) {
            int c = turn >= 5 ? y : x, r = turn >= 5 ? x : y;
            if (turn == 2 || turn == 3 || turn == 7 || turn == 8)
                c = sw - 1 - c;
            if (turn == 3 || turn == 4 || turn == 6 || turn == 7)
                r = sh - 1 - r;
            out[(long)y * ow + x] = px[(long)r * sw + c];
        }
    free(in);
    *w = ow;
    *h = oh;
    return (unsigned char *)out;
}

static void jpeg_run(struct jpeg_work *j)
{
    struct jpeg_decompress_struct *c = &j->c;

    jpeg_create_decompress(c);
    jpeg_mem_src(c, j->d, j->n);
    jpeg_read_header(c, TRUE);
    c->out_color_space = JCS_EXT_RGBA;
    /* at a half, a quarter or an eighth of its size when that is still
       no smaller than the box */
    c->scale_num = 1;
    for (c->scale_denom = 8;; c->scale_denom /= 2) {
        jpeg_calc_output_dimensions(c);
        if (c->scale_denom == 1 || ((int)c->output_width >= j->across &&
                                    (int)c->output_height >= j->down))
            break;
    }
    if ((long)c->image_width * c->image_height > JPEG_PIXELS_MAX ||
        (long)c->output_width * c->output_height > PIXELS_MAX) {
        j->why = "too large";
        jpeg_gave_up((j_common_ptr)c);
    }
    size_t row = (size_t)c->output_width * 4;
    j->out = malloc(row * c->output_height);
    if (!j->out)
        jpeg_gave_up((j_common_ptr)c);
    jpeg_start_decompress(c);
    while (c->output_scanline < c->output_height) {
        JSAMPROW to = j->out + row * c->output_scanline;
        jpeg_read_scanlines(c, &to, 1);
    }
}

/* (a function of its own, and jpeg_run() another, so that nothing in a
   register has to outlive the jump back) */
static __attribute__((noinline)) int jpeg_try(struct jpeg_work *j)
{
    if (setjmp(j->back))
        return -1;
    jpeg_run(j);
    return 0;
}

static int decode_jpeg(const unsigned char *d, uint32_t n, int bw, int bh,
                       unsigned char **rgba, int *w, int *h, const char **why)
{
    struct jpeg_work *j = calloc(1, sizeof(*j));
    int turn = exif_turn(d, n);

    if (!j)
        return -1;
    j->d = d;
    j->n = n;
    /* (a quarter turn is made afterwards: the box lies down as well) */
    j->across = turn >= 5 ? bh : bw;
    j->down = turn >= 5 ? bw : bh;
    j->c.err = jpeg_std_error(&j->mgr);
    j->c.client_data = j;
    j->mgr.error_exit = jpeg_gave_up;
    j->mgr.emit_message = jpeg_quiet;
    int r = jpeg_try(j);
    unsigned char *out = j->out;
    *w = (int)j->c.output_width;
    *h = (int)j->c.output_height;
    if (j->why)
        *why = j->why;
    jpeg_destroy_decompress(&j->c);
    free(j);
    if (r < 0) {
        free(out);
        return -1;
    }
    *rgba = turn > 1 ? upright(out, turn, w, h) : out;
    return *rgba ? 0 : -1;
}

/* A picture as four bytes a pixel, for a box of bw by bh (a JPEG larger
   than that may come out smaller than it is): 0 with a malloc'd 'rgba',
   or -1;
   and when 'ew' is given, the date in its Exif block there (the year
   0 when there is none) - the file is in memory once either way */
static int decode(const char *name, uint32_t size, int bw, int bh,
                  unsigned char **rgba, int *w, int *h, const char **why,
                  struct exif_when *ew)
{
    uint32_t n = 0;
    unsigned char *d = read_file(name, size, &n);
    *rgba = 0;
    *why = "it cannot be read";
    if (ew)
        ew->year = 0;
    if (!d)
        return -1;
    if (ew && exif_when(d, n, ew) < 0)
        ew->year = 0;
    int r = -1;
    if (png_sniff(d, n)) {
        int pw, ph;
        if (png_size(d, n, &pw, &ph) == 0 && pw > 0 && ph > 0 &&
            (long)pw * ph <= PIXELS_MAX) {
            unsigned int out_max = (unsigned int)pw * (unsigned int)ph * 4;
            unsigned int work_max = (unsigned int)png_work_size(pw, ph, n);
            unsigned char *out = malloc(out_max), *work = malloc(work_max);
            if (out && work &&
                png_decode(d, n, out, out_max, work, work_max, w, h, why) == 0) {
                *rgba = out;
                out = 0;
                r = 0;
            }
            free(out);
            free(work);
        } else {
            *why = "too large";
        }
    } else if (n > 3 && d[0] == 0xFF && d[1] == 0xD8) {
        r = decode_jpeg(d, n, bw, bh, rgba, w, h, why);
    } else if (n > 10 && d[0] == 'G' && d[1] == 'I' && d[2] == 'F') {
        int gw = d[6] | d[7] << 8, gh = d[8] | d[9] << 8;
        if (gw > 0 && gh > 0 && (long)gw * gh <= PIXELS_MAX) {
            unsigned int max = (unsigned int)gw * (unsigned int)gh * 4;
            unsigned char *out = malloc(max);
            if (out && gif_decode(d, n, out, max, w, h, why) == 0) {
                *rgba = out;
                r = 0;
            } else {
                free(out);
            }
        }
    } else if (webp_sniff(d, n)) {
        r = webp_decode(d, n, rgba, w, h, why);
    } else if (svg_sniff((const char *)d, n)) {
        /* Drawn at its own size, but no larger than a screen: an SVG
           may say it is ten thousand pixels across and be a small
           drawing all the same */
        int nw = 0, nh = 0, rw = 0, rh = 0;
        if (svg_size((const char *)d, n, &nw, &nh) == 0 &&
            (nw > 1024 || nh > 1024)) {
            rw = nw >= nh ? 1024 : nw * 1024 / nh;
            rh = nw >= nh ? nh * 1024 / nw : 1024;
        }
        r = svg_render((const char *)d, n, rw, rh, rgba, w, h, why);
        if (r == 0 && rw) {
            *w = rw;           /* (it says the natural size) */
            *h = rh;
        }
    } else {
        *why = "not a kind of picture I know";
    }
    free(d);
    if (r < 0) {
        free(*rgba);
        *rgba = 0;
    }
    return r;
}

/* The part sx, sy, sw by sh of a picture w wide, made tw by th: every
   pixel of the result the average of the ones under it (the nearest one
   where the result is the larger), laid on 'ground' where the picture
   is clear */
static uint32_t *resample(const unsigned char *rgba, int w, int sx, int sy,
                          int sw, int sh, int tw, int th, uint32_t ground)
{
    uint32_t *out = malloc((size_t)tw * (size_t)th * 4);
    if (!out)
        return 0;
    int gr = (int)(ground >> 16) & 0xFF, gg = (int)(ground >> 8) & 0xFF,
        gb = (int)ground & 0xFF;
    for (int y = 0; y < th; y++) {
        int y0 = sy + (int)((long)y * sh / th),
            y1 = sy + (int)((long)(y + 1) * sh / th);
        if (y1 <= y0)
            y1 = y0 + 1;
        for (int x = 0; x < tw; x++) {
            int x0 = sx + (int)((long)x * sw / tw),
                x1 = sx + (int)((long)(x + 1) * sw / tw);
            if (x1 <= x0)
                x1 = x0 + 1;
            long r = 0, g = 0, b = 0, a = 0, cnt = 0;
            for (int yy = y0; yy < y1; yy++) {
                const unsigned char *p = rgba + ((long)yy * w + x0) * 4;
                for (int xx = x0; xx < x1; xx++, p += 4) {
                    /* (colour weighted by its alpha, so a clear pixel's
                       colour - often black - does not darken the edge) */
                    r += p[0] * p[3];
                    g += p[1] * p[3];
                    b += p[2] * p[3];
                    a += p[3];
                    cnt++;
                }
            }
            int pr = a ? (int)(r / a) : 0, pg = a ? (int)(g / a) : 0,
                pb = a ? (int)(b / a) : 0;
            int pa = (int)(a / cnt);
            pr = (pr * pa + gr * (255 - pa)) / 255;
            pg = (pg * pa + gg * (255 - pa)) / 255;
            pb = (pb * pa + gb * (255 - pa)) / 255;
            out[(long)y * tw + x] = ((uint32_t)pr << 16) | ((uint32_t)pg << 8) |
                                    (uint32_t)pb;
        }
    }
    return out;
}

/* The picture shrunk into a box of bw by bh, keeping its shape and
   never made larger than it is */
static uint32_t *shrink(const unsigned char *rgba, int w, int h, int bw,
                        int bh, uint32_t ground, int *ow, int *oh)
{
    int tw = w, th = h;
    if (tw > bw) {
        th = (int)((long)th * bw / tw);
        tw = bw;
    }
    if (th > bh) {
        tw = (int)((long)tw * bh / th);
        th = bh;
    }
    if (tw < 1)
        tw = 1;
    if (th < 1)
        th = 1;
    uint32_t *out = resample(rgba, w, 0, 0, w, h, tw, th, ground);
    if (out) {
        *ow = tw;
        *oh = th;
    }
    return out;
}

/* The picture filling a box of bw by bh, its middle cut to the box's
   shape: Weave's squares are all the one size, whatever the picture */
static uint32_t *cover(const unsigned char *rgba, int w, int h, int bw,
                       int bh, uint32_t ground)
{
    int sx = 0, sy = 0, sw = w, sh = h;
    if ((long)w * bh > (long)h * bw) {
        sw = (int)((long)h * bw / bh);
        if (sw < 1)
            sw = 1;
        sx = (w - sw) / 2;
    } else {
        sh = (int)((long)w * bh / bw);
        if (sh < 1)
            sh = 1;
        sy = (h - sh) / 2;
    }
    return resample(rgba, w, sx, sy, sw, sh, bw, bh, ground);
}

/* --- the folder --------------------------------------------------------- */

static int by_name(const void *a, const void *b)
{
    return strcmp(((const struct pic *)a)->name, ((const struct pic *)b)->name);
}

/* Weave's: the window is drawn as docs/weave/canvas/Media.dc.html has
   it, with the folders one down and the days the pictures were taken */
static int weave;
static int tile_w = 150, tile_h = 132;    /* the size squares are made at */
static int nfolders;                      /* looked in at the last scan */
static uint32_t ground_now;               /* under a picture's clear parts */

static int add_pic(struct pic *fresh, int n, const char *dir,
                   const struct dirent64 *e)
{
    if (n >= PICS_MAX || !is_picture(e->name))
        return n;
    memset(&fresh[n], 0, sizeof(fresh[n]));
    int len = dir[0] ? snprintf(fresh[n].name, sizeof(fresh[n].name),
                                "%s/%s", dir, e->name)
                     : snprintf(fresh[n].name, sizeof(fresh[n].name), "%s",
                                e->name);
    if (len < 0 || len >= (int)sizeof(fresh[n].name))
        return n;             /* (a path cut short would open nothing) */
    fresh[n].size = e->size;
    return n + 1;
}

/* Seconds since 1970 for a date and time on the wall clock */
static long long wall_seconds(int y, int m, int d, int hh, int mm, int ss)
{
    y -= m <= 2;
    long long era = (y >= 0 ? y : y - 399) / 400;
    long long yoe = y - era * 400;
    long long doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    long long doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    long long days = era * 146097 + doe - 719468;
    return days * 86400 + hh * 3600 + mm * 60 + ss;
}

/* When a picture was taken: the Exif date in the first part of the file
   (where a JPEG and a PNG keep it), or else the file's own time, which
   the kernel keeps on the same wall clock as sys_time. A WebP keeps its
   Exif at the end; the whole file is read for its square, and the date
   is put right then. */
#define DATE_HEAD 16384
static void date_of(struct pic *p)
{
    struct stat64k st;
    p->dated = 1;
    p->when = sys_stat(p->name, &st) == 0 ? st.mtime : 0;
    int fd = (int)sys_open(p->name, 0);
    if (fd < 0)
        return;
    static unsigned char head[DATE_HEAD];
    uint32_t have = 0;
    while (have < sizeof(head)) {
        int64_t got = sys_read(fd, head + have, (uint32_t)sizeof(head) - have);
        if (got <= 0)
            break;
        have += (uint32_t)got;
    }
    sys_close(fd);
    struct exif_when w;
    if (exif_when(head, have, &w) == 0) {
        p->when = wall_seconds(w.year, w.month, w.day, w.hour, w.min, w.sec);
        p->dated = 2;
    }
}

/* The folder's pictures (and Weave's, the folders in it); a picture
   already shrunk keeps its square. 1 when the list changed. */
static int scan(void)
{
    if (sys_chdir(gallery) < 0)
        return 0;
    static struct pic fresh[PICS_MAX];
    static char dirs[16][NAME_MAX64 + 1];
    int n = 0, nd = 0;
    struct dirent64 e;
    struct stat64k st;
    /* (first, so that it is there however many the folder holds; it may
       be the one with a name too long for the listing below, too) */
    if (asked[0] && sys_stat(asked, &st) == 0) {
        memset(&fresh[0], 0, sizeof(fresh[0]));
        memcpy(fresh[0].name, asked, sizeof(asked));
        fresh[0].size = (uint32_t)st.size;
        n = 1;
    }
    for (int i = 0; n < PICS_MAX && sys_readdir(i, &e) == 0; i++) {
        if (e.is_dir) {
            /* (a folder whose name starts with a dot is kept out of
               sight on purpose) */
            if (weave && !elsewhere && e.name[0] != '.' && nd < 16)
                memcpy(dirs[nd++], e.name, sizeof(dirs[0]));
            continue;
        }
        if (strcmp(e.name, asked))
            n = add_pic(fresh, n, "", &e);
    }
    for (int k = 0; k < nd; k++) {
        char sub[sizeof(gallery) + NAME_MAX64 + 2];
        if (snprintf(sub, sizeof(sub), "%s/%s", gallery, dirs[k]) >=
                (int)sizeof(sub) ||
            sys_chdir(sub) < 0)
            continue;
        for (int i = 0; n < PICS_MAX && sys_readdir(i, &e) == 0; i++)
            if (!e.is_dir)
                n = add_pic(fresh, n, dirs[k], &e);
    }
    sys_chdir(gallery);
    nfolders = 1 + nd;
    qsort(fresh, (size_t)n, sizeof(fresh[0]), by_name);
    int changed = n != npics;
    for (int i = 0; i < n; i++) {
        for (int k = 0; k < npics; k++) {
            /* (one that could not be shown keeps that too, until the
               file changes: it is not read again every two seconds) */
            if ((pics[k].state || pics[k].dated) &&
                !strcmp(pics[k].name, fresh[i].name) &&
                pics[k].size == fresh[i].size) {
                fresh[i] = pics[k];
                pics[k].thumb = 0;    /* moved, not to be freed */
                break;
            }
        }
        if (weave && !fresh[i].dated)
            date_of(&fresh[i]);
        if (!changed && (strcmp(fresh[i].name, pics[i].name) ||
                         fresh[i].size != pics[i].size))
            changed = 1;
    }
    for (int k = 0; k < npics; k++)
        free(pics[k].thumb);
    memcpy(pics, fresh, sizeof(pics[0]) * (size_t)n);
    npics = n;
    if (changed) {
        view_of = -1;
        if (open_i >= npics)
            open_i = -1;
    }
    return changed;
}

/* One picture not shrunk yet, shrunk - or in Weave, one whose square
   was made for another size made again: 1 when there was one */
static int shrink_next(void)
{
    for (int pass = 0; pass < 2; pass++)
        for (int i = 0; i < npics; i++) {
            struct pic *p = &pics[i];
            if (pass == 0 ? p->state != 0 : !(p->state == 1 && p->stale))
                continue;
            unsigned char *rgba;
            int w, h;
            const char *why;
            struct exif_when ew;
            p->stale = 0;
            if (decode(p->name, p->size, weave ? tile_w : THUMB,
                       weave ? tile_h : THUMB, &rgba, &w, &h, &why,
                       weave ? &ew : 0) == 0) {
                uint32_t *t;
                int tw, th;
                if (weave) {
                    t = cover(rgba, w, h, tile_w, tile_h, ground_now);
                    tw = tile_w;
                    th = tile_h;
                } else {
                    t = shrink(rgba, w, h, THUMB, THUMB, l.field, &tw, &th);
                }
                free(rgba);
                if (t) {
                    free(p->thumb);
                    p->thumb = t;
                    p->tw = tw;
                    p->th = th;
                    p->state = 1;
                } else if (!p->thumb) {
                    p->state = -1;
                }
            } else {
                free(p->thumb);
                p->thumb = 0;
                p->state = -1;
            }
            if (weave && ew.year && p->dated < 2) {
                p->when = wall_seconds(ew.year, ew.month, ew.day, ew.hour,
                                       ew.min, ew.sec);
                p->dated = 2;
            }
            return 1;
        }
    return 0;
}

/* --- drawing ------------------------------------------------------------ */

/* Pixels into the window, rows y0 to y1 of a picture w wide placed at
   x, y: as many rows a call as fit in what one call takes (1024
   pixels), and a row at a time for a picture wider than that */
static void blit_rows(int x, int y, int w, int y0, int y1, const uint32_t *px)
{
    if (w <= 0)
        return;
    int step = 1024 / w;
    if (step < 1)
        step = 1;
    for (int r = y0; r < y1; r += step) {
        int n = y1 - r < step ? y1 - r : step;
        if (w <= 1024) {
            win_blit32(win, x, y + r, w, n, px + (long)r * w);
        } else {
            for (int k = 0; k < n; k++)
                for (int c = 0; c < w; c += 1024)
                    win_blit32(win, x + c, y + r + k, w - c < 1024 ? w - c : 1024,
                               1, px + (long)(r + k) * w + c);
        }
    }
}

static int columns(void)
{
    int c = (cw - 2 * PAD) / CELL_W;
    return c < 1 ? 1 : c;
}

static int grid_x0(void)
{
    return (cw - columns() * CELL_W) / 2;
}

static void draw_grid(void)
{
    ud_text_l(win, PAD, 28, "Gallery", l.text, UD_BOLD, 16);
    if (!npics) {
        ud_text_l(win, PAD, HEAD_H + 30, "No pictures yet.", l.text, UD_SANS,
                  UD_PX);
        ud_text_l(win, PAD, HEAD_H + 50,
                  "Put them in the Gallery folder in your home,", l.dim,
                  UD_SANS, UD_PX);
        ud_text_l(win, PAD, HEAD_H + 68, "or take some with the Camera.",
                  l.dim, UD_SANS, UD_PX);
        ud_text(win, PAD, HEAD_H + 96, gallery, l.dim, UD_SANS, 11);
        return;
    }
    char num[12];
    int k = 0, v = npics;
    char tmp[12];
    do {
        tmp[k++] = (char)('0' + v % 10);
        v /= 10;
    } while (v);
    int n = 0;
    while (k)
        num[n++] = tmp[--k];
    num[n] = 0;
    int nw = ud_width(num, UD_SANS, UD_PX);
    ud_text(win, cw - PAD - nw, 28, num, l.dim, UD_SANS, UD_PX);
    ud_text_right_l(win, cw - PAD - nw - 5, 28, "Pictures:", l.dim, UD_SANS,
                    UD_PX);

    int cols = columns(), x0 = grid_x0();
    int rows = (npics + cols - 1) / cols;
    int room = ch - HEAD_H;
    int most = rows * CELL_H - room;
    if (scroll > most)
        scroll = most;
    if (scroll < 0)
        scroll = 0;
    ud_clip(win, 0, HEAD_H, cw, room);
    for (int i = 0; i < npics; i++) {
        const struct pic *p = &pics[i];
        int x = x0 + (i % cols) * CELL_W + (CELL_W - THUMB) / 2;
        int y = HEAD_H + (i / cols) * CELL_H - scroll;
        if (y + CELL_H < HEAD_H || y > ch)
            continue;
        ud_round(win, x, y, THUMB, THUMB, 8, l.field);
        if (p->state == 1) {
            int tx = x + (THUMB - p->tw) / 2, ty = y + (THUMB - p->th) / 2;
            /* (rows above the grid's top are the header's) */
            int r0 = HEAD_H - ty > 0 ? HEAD_H - ty : 0;
            int r1 = ch - ty < p->th ? ch - ty : p->th;
            blit_rows(tx, ty, p->tw, r0, r1, p->thumb);
        } else if (p->state < 0) {
            ud_text_mid_l(win, x, y, THUMB, THUMB, "cannot be shown", l.dim,
                          UD_SANS, 11);
        }
        ud_clip(win, x0 + (i % cols) * CELL_W + 2, HEAD_H,
                CELL_W - 4, room);
        ud_text_mid(win, x0 + (i % cols) * CELL_W, y + NAME_Y, CELL_W,
                    NAME_H, p->name, l.text, UD_SANS, 11);
        ud_clip(win, 0, HEAD_H, cw, room);
    }
    ud_unclip(win);
}

static void draw_view(void)
{
    int vh = ch - VIEW_BAR_H;
    if (view_of != open_i || view_cw != cw || view_ch != ch) {
        free(view);
        view = 0;
        view_why = 0;
        unsigned char *rgba;
        int w, h;
        const char *why;
        const struct pic *p = &pics[open_i];
        if (decode(p->name, p->size, cw, vh, &rgba, &w, &h, &why, 0) == 0) {
            view = shrink(rgba, w, h, cw, vh, l.bg, &view_w, &view_h);
            free(rgba);
        } else {
            view_why = why;
        }
        view_of = open_i;
        view_cw = cw;
        view_ch = ch;
    }
    if (view) {
        int x = (cw - view_w) / 2, y = (vh - view_h) / 2;
        blit_rows(x, y, view_w, 0, view_h, view);
    } else {
        ud_text_mid_l(win, 0, 0, cw, vh, "This picture cannot be shown.",
                      l.dim, UD_SANS, UD_PX);
    }
    int by = ch - VIEW_BAR_H;
    ud_fill(win, 0, by, cw, VIEW_BAR_H, l.field);
    ud_round(win, 8, by + 4, BACK_W, VIEW_BAR_H - 8, 7, l.row);
    ud_text_mid_l(win, 8, by + 4, BACK_W, VIEW_BAR_H - 8, "Back", l.text,
                  UD_SANS, UD_PX);
    ud_text_mid(win, BACK_W + 16, by, cw - 2 * (BACK_W + 16), VIEW_BAR_H,
                pics[open_i].name, l.text, UD_SANS, UD_PX);
    char which[24];
    int n = 0, parts[2] = { open_i + 1, npics };
    for (int k = 0; k < 2; k++) {
        char tmp[12];
        int t = 0, v = parts[k];
        do {
            tmp[t++] = (char)('0' + v % 10);
            v /= 10;
        } while (v);
        while (t)
            which[n++] = tmp[--t];
        if (!k) {
            which[n++] = ' ';
            which[n++] = '/';
            which[n++] = ' ';
        }
    }
    which[n] = 0;
    ud_text_right(win, cw - 12, ud_baseline(by, VIEW_BAR_H, UD_PX), which,
                  l.dim, UD_SANS, UD_PX);
}

static void draw(void)
{
    ud_look(&l);
    ulocale_window_title(win, "Gallery", "Galeria");
    ud_fill(win, 0, 0, cw, ch, l.bg);
    if (open_i >= 0 && open_i < npics)
        draw_view();
    else
        draw_grid();
}

/* --- the pointer and the keys --------------------------------------------- */

static void go(int by)
{
    if (open_i < 0 || !npics)
        return;
    open_i = (open_i + by + npics) % npics;
}

static void click(int x, int y)
{
    if (open_i >= 0) {
        int by = ch - VIEW_BAR_H;
        if (y >= by) {
            if (x < 8 + BACK_W)
                open_i = -1;
        } else if (x < cw / 4) {
            go(-1);
        } else if (x >= cw - cw / 4) {
            go(1);
        }
        return;
    }
    if (y < HEAD_H)
        return;
    int cols = columns(), x0 = grid_x0();
    int col = (x - x0) / CELL_W, row = (y - HEAD_H + scroll) / CELL_H;
    if (x < x0 || col >= cols)
        return;
    int i = row * cols + col;
    if (i < npics)
        open_i = i;
}

static void key(int c)
{
    if (open_i < 0)
        return;
    if (c == KEY_LEFT)
        go(-1);
    else if (c == KEY_RIGHT)
        go(1);
    else if (c == '\b')
        open_i = -1;
}

/* --- Weave ----------------------------------------------------------------- */

/* docs/weave/canvas/Media.dc.html: a bar with Days, Months and Folders
   and how many there are, and under it the pictures in squares all of
   one size, under the name of the day (or month, or folder) they
   belong to. A knot in a square's corner picks it; picked ones go to
   the Trash together, into the Trash Files keeps. */
#define WV_W 860
#define WV_H 720
#define WV_W1 700             /* a smaller screen */
#define WV_H1 540
#define WV_BAR_H 46           /* Days, Months, Folders; how many, picked */
#define WV_BAR_PAD 14
#define WV_SEG_H 34           /* the three in their groove */
#define WV_SEG_BTN 26
#define WV_SEG_PX 13
#define WV_COUNT_PX 12
#define WV_BTN_H 28           /* Move to Trash; Back */
#define WV_NAME_PX 13         /* one picture's name over it */
#define WV_PAD 16             /* round the pictures */
#define WV_GAP 8              /* between two squares */
#define WV_TILE_MIN 150       /* narrower than this and a column goes */
#define WV_TILE_H 132
#define WV_TILE_R 8
#define WV_HEAD_PX 13         /* a day's name over its pictures */
#define WV_HEAD_H 18
#define WV_HEAD_GAP 10        /* the name to its pictures */
#define WV_GROUP_GAP 24       /* one day's pictures to the next day's name */
#define WV_KNOT 16            /* the knot that picks a picture */
#define WV_KNOT_IN 6          /* from the square's top right corner */
#define WV_KNOT_HIT 30        /* the corner a click picks it in */
#define WV_RING 3             /* a picked square's outline */
#define WV_RING_OFF 2         /* and the gap inside it */
#define WV_STEP 66            /* one notch of the wheel */

/* user/gfiles.c's Trash: ~/.Trash, and in it .index, one record for
   each thing there - its name there and the path it came from - for
   Files to put it back. Its NAME_LEN and PATH_LEN. */
#define TRASH_NAME 32
#define TRASH_PATH 64
#define TRASH_MAX 64
struct trash_record {
    char name[TRASH_NAME];
    char path[TRASH_PATH];
};

struct gk {
    uint32_t bg, dash, seg, segon, text, dim, btn;
};

static void gk_of(const struct ud_look *lk, struct gk *k)
{
    k->bg = lk->dark ? 0x1A1C23 : 0xFAF8F4;
    k->dash = lk->dark ? 0x2E323D : 0xDDD6C9;
    k->seg = lk->dark ? 0x17191F : 0xEFEBE3;
    k->segon = lk->dark ? 0x2A2D36 : 0xFCFBF8;
    k->text = lk->text;
    k->dim = lk->dark ? 0x9AA0AE : 0x6B675F;
    k->btn = lk->dark ? 0x22252E : 0xFCFBF8;
}

static const char *const by_names[3] = { "Days", "Months", "Folders" };
static const char *const by_serial[3] = { "Days", "Months", "Folders" };
static int wv_by;             /* 0 by day, 1 by month, 2 by folder */
static int seg_x[3], seg_w[3];
static int trash_x = -1, trash_w, back_w;
static char home[256];

static int order[PICS_MAX];   /* the pictures as they are drawn */
struct group {
    int first, count;
};
static struct group groups[PICS_MAX];
static int ngroups;

static const char *const months_en[12] = {
    "January", "February", "March", "April", "May", "June", "July",
    "August", "September", "October", "November", "December"
};
static const char *const months_pl[12] = {
    "Styczeń", "Luty", "Marzec", "Kwiecień", "Maj", "Czerwiec", "Lipiec",
    "Sierpień", "Wrzesień", "Październik", "Listopad", "Grudzień"
};
static const char *const months_pl_of[12] = {
    "stycznia", "lutego", "marca", "kwietnia", "maja", "czerwca", "lipca",
    "sierpnia", "września", "października", "listopada", "grudnia"
};
static const char *const wdays_en[7] = {
    "Monday", "Tuesday", "Wednesday", "Thursday", "Friday", "Saturday",
    "Sunday"
};
static const char *const wdays_pl[7] = {
    "Poniedziałek", "Wtorek", "Środa", "Czwartek", "Piątek", "Sobota",
    "Niedziela"
};

static long long day_of(long long t)
{
    return t >= 0 ? t / 86400 : (t - 86399) / 86400;
}

/* A day since 1970 as a date, and its weekday (0 Monday) */
static void wall_date(long long t, int *y, int *m, int *d, int *wd)
{
    long long days = day_of(t);
    *wd = (int)(((days % 7) + 7 + 3) % 7);     /* 1 Jan 1970: a Thursday */
    long long z = days + 719468, era = (z >= 0 ? z : z - 146096) / 146097;
    long long doe = z - era * 146097;
    long long yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    long long doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    long long mp = (5 * doy + 2) / 153;
    *d = (int)(doy - (153 * mp + 2) / 5 + 1);
    *m = (int)(mp < 10 ? mp + 3 : mp - 9);
    *y = (int)(yoe + era * 400 + (*m <= 2));
}

static int this_year(void)
{
    int y, m, d, wd;
    wall_date((long long)time(0), &y, &m, &d, &wd);
    return y;
}

static int folder_len(const char *name)
{
    const char *slash = strchr(name, '/');
    return slash ? (int)(slash - name) : 0;
}

static long long group_key(const struct pic *p)
{
    if (wv_by == 0)
        return day_of(p->when);
    int y, m, d, wd;
    wall_date(p->when, &y, &m, &d, &wd);
    return (long long)y * 12 + m;
}

static int same_group(const struct pic *a, const struct pic *b)
{
    if (wv_by == 2) {
        int fa = folder_len(a->name), fb = folder_len(b->name);
        return fa == fb && !strncmp(a->name, b->name, (size_t)fa);
    }
    return group_key(a) == group_key(b);
}

/* The newest first by day and month - the photographs just taken are
   the ones looked for - and by name in a folder, the top one first */
static int by_order(const void *a, const void *b)
{
    const struct pic *p = &pics[*(const int *)a], *q = &pics[*(const int *)b];
    if (wv_by == 2) {
        int fp = folder_len(p->name), fq = folder_len(q->name);
        if (!fp != !fq)
            return fp ? 1 : -1;
        return strcmp(p->name, q->name);
    }
    if (p->when != q->when)
        return p->when > q->when ? -1 : 1;
    return strcmp(p->name, q->name);
}

static void build_groups(void)
{
    for (int i = 0; i < npics; i++)
        order[i] = i;
    qsort(order, (size_t)npics, sizeof(order[0]), by_order);
    ngroups = 0;
    for (int i = 0; i < npics; i++) {
        if (!i || !same_group(&pics[order[i - 1]], &pics[order[i]])) {
            groups[ngroups].first = i;
            groups[ngroups].count = 0;
            ngroups++;
        }
        groups[ngroups - 1].count++;
    }
}

static void group_title(int g, char *t, size_t size)
{
    const struct pic *p = &pics[order[groups[g].first]];
    int pl = ulocale_language_polish();
    if (wv_by == 2) {
        int f = folder_len(p->name);
        if (!f && elsewhere)
            snprintf(t, size, "%s", strrchr(gallery, '/') + 1);
        else if (!f)
            snprintf(t, size, "%s", pl ? "Galeria" : "Gallery");
        else
            snprintf(t, size, "%.*s", f, p->name);
        return;
    }
    int y, m, d, wd;
    wall_date(p->when, &y, &m, &d, &wd);
    unsigned mi = (unsigned)(m - 1) % 12, wi = (unsigned)wd % 7;
    if (wv_by == 1) {
        snprintf(t, size, "%s %d", (pl ? months_pl : months_en)[mi], y);
        return;
    }
    int n = snprintf(t, size, "%s, %d %s", (pl ? wdays_pl : wdays_en)[wi], d,
                     (pl ? months_pl_of : months_en)[mi]);
    if (y != this_year() && n > 0 && (size_t)n < size)
        snprintf(t + n, size - (size_t)n, " %d", y);
}

static int wv_cols(void)
{
    int c = (cw - 2 * WV_PAD + WV_GAP) / (WV_TILE_MIN + WV_GAP);
    return c < 1 ? 1 : c;
}

static int wv_tile_w(void)
{
    int c = wv_cols();
    int w = (cw - 2 * WV_PAD - (c - 1) * WV_GAP) / c;
    return w < 40 ? 40 : w;
}

/* How far down group g's name is, from the top of everything under the
   bar, and how tall all of it is (g = ngroups) */
static int group_y(int g)
{
    int cols = wv_cols(), y = WV_PAD;
    for (int k = 0; k < g && k < ngroups; k++) {
        int rows = (groups[k].count + cols - 1) / cols;
        y += WV_HEAD_H + WV_HEAD_GAP + rows * (WV_TILE_H + WV_GAP) - WV_GAP +
             WV_GROUP_GAP;
    }
    return g >= ngroups && ngroups ? y - WV_GROUP_GAP + WV_PAD : y;
}

static int picked_count(void)
{
    int n = 0;
    for (int i = 0; i < npics; i++)
        n += pics[i].picked;
    return n;
}

/* a + (b - a) * f / 256, channel by channel */
static uint32_t blend(uint32_t a, uint32_t b, int f)
{
    uint32_t out = 0;
    for (int sh = 0; sh < 24; sh += 8) {
        int x = (int)((a >> sh) & 0xFF), y = (int)((b >> sh) & 0xFF);
        out |= (uint32_t)(x + (y - x) * f / 256) << sh;
    }
    return out;
}

static int cover_of(float d)
{
    if (d <= 0)
        return 0;
    if (d >= 1)
        return 256;
    return (int)(d * 256);
}

static void hdash(int x, int y, int w, uint32_t rgb)
{
    for (int i = 0; i < w; i += 7)
        ud_fill(win, x + i, y, w - i < 4 ? w - i : 4, 1, rgb);
}

/* One square: the picture (or the ground, before it is read), its
   corners rounded onto the window's background, the knot in its
   corner - white, filled with the thread when picked and else
   darkening what is under it - then put on the window in one go */
static uint32_t *tilebuf;
static size_t tilebuf_n;

static void draw_tile(const struct pic *p, int x, int y, int tw,
                      const struct gk *k)
{
    int th = WV_TILE_H;
    if (p->picked) {
        int o = WV_RING_OFF + WV_RING;
        ud_round(win, x - o, y - o, tw + 2 * o, th + 2 * o, WV_TILE_R + o,
                 l.accent);
        ud_round(win, x - WV_RING_OFF, y - WV_RING_OFF, tw + 2 * WV_RING_OFF,
                 th + 2 * WV_RING_OFF, WV_TILE_R + WV_RING_OFF, k->bg);
    }
    size_t need = (size_t)tw * (size_t)th;
    if (need > tilebuf_n) {
        free(tilebuf);
        tilebuf = malloc(need * 4);
        tilebuf_n = tilebuf ? need : 0;
        if (!tilebuf)
            return;
    }
    int ox = 0, oy = 0;
    int have = p->state == 1 && p->thumb;
    if (have) {
        ox = (p->tw - tw) / 2;           /* (made for another size: its */
        oy = (p->th - th) / 2;           /* middle, until made again) */
    }
    for (int yy = 0; yy < th; yy++)
        for (int xx = 0; xx < tw; xx++) {
            uint32_t c = k->seg;
            int sx = xx + ox, sy = yy + oy;
            if (have && sx >= 0 && sx < p->tw && sy >= 0 && sy < p->th)
                c = p->thumb[(long)sy * p->tw + sx];
            tilebuf[(long)yy * tw + xx] = c;
        }

    float kr = WV_KNOT / 2.0f;
    float kcx = (float)(tw - WV_KNOT_IN) - kr, kcy = (float)WV_KNOT_IN + kr;
    for (int yy = WV_KNOT_IN - 1; yy <= WV_KNOT_IN + WV_KNOT; yy++)
        for (int xx = tw - WV_KNOT_IN - WV_KNOT - 1; xx <= tw - WV_KNOT_IN;
             xx++) {
            if (xx < 0 || xx >= tw || yy < 0 || yy >= th)
                continue;
            float dx = (float)xx + 0.5f - kcx, dy = (float)yy + 0.5f - kcy;
            float dd = sqrtf(dx * dx + dy * dy);
            int outer = cover_of(kr + 0.5f - dd);
            int inner = cover_of(kr - 2 + 0.5f - dd);
            if (!outer)
                continue;
            uint32_t *c = &tilebuf[(long)yy * tw + xx];
            uint32_t fill = p->picked ? l.accent : blend(*c, 0, 38);
            uint32_t was = *c;
            *c = blend(was, 0xFFFFFF, outer);
            *c = blend(*c, fill, inner);
        }

    for (int corner = 0; corner < 4; corner++) {
        int right = corner & 1, bottom = corner >> 1;
        float cx = right ? (float)(tw - WV_TILE_R) : (float)WV_TILE_R;
        float cy = bottom ? (float)(th - WV_TILE_R) : (float)WV_TILE_R;
        for (int i = 0; i < WV_TILE_R; i++)
            for (int j = 0; j < WV_TILE_R; j++) {
                int xx = right ? tw - 1 - j : j, yy = bottom ? th - 1 - i : i;
                float dx = (float)xx + 0.5f - cx, dy = (float)yy + 0.5f - cy;
                int in = cover_of(WV_TILE_R + 0.5f - sqrtf(dx * dx + dy * dy));
                uint32_t *c = &tilebuf[(long)yy * tw + xx];
                *c = blend(k->bg, *c, in);
            }
    }

    int r0 = WV_BAR_H - y > 0 ? WV_BAR_H - y : 0;
    int r1 = ch - y < th ? ch - y : th;
    if (r1 > r0)
        blit_rows(x, y, tw, r0, r1, tilebuf);
    if (p->state < 0)
        ud_text_mid_l(win, x, y, tw, th, "cannot be shown", k->dim, UD_SANS,
                      11);
}

static void count_text(char *t, size_t size, int picked)
{
    int n = npics;
    if (ulocale_language_polish()) {
        const char *word = n == 1 ? "zdjęcie"
                           : n % 10 >= 2 && n % 10 <= 4 &&
                                     !(n % 100 >= 12 && n % 100 <= 14)
                               ? "zdjęcia"
                               : "zdjęć";
        int k = snprintf(t, size, "%d %s", n, word);
        if (picked && k > 0 && (size_t)k < size)
            snprintf(t + k, size - (size_t)k, " · zaznaczone: %d", picked);
        return;
    }
    int k = snprintf(t, size, "%d %s", n, n == 1 ? "picture" : "pictures");
    if (picked && k > 0 && (size_t)k < size)
        snprintf(t + k, size - (size_t)k, " · %d selected", picked);
}

static void wv_draw_bar(const struct gk *k)
{
    ud_unclip(win);
    ud_fill(win, 0, 0, cw, WV_BAR_H, k->bg);
    hdash(0, WV_BAR_H - 1, cw, k->dash);
    int sy = (WV_BAR_H - WV_SEG_H) / 2;
    if (open_i >= 0) {
        /* one picture: Back, its name, which one of how many */
        back_w = ud_width_l("Back", UD_SANS, WV_COUNT_PX) + 28;
        int by = (WV_BAR_H - WV_BTN_H) / 2;
        ud_round(win, WV_BAR_PAD, by, back_w, WV_BTN_H, 8, k->dash);
        ud_round(win, WV_BAR_PAD + 1, by + 1, back_w - 2, WV_BTN_H - 2, 7,
                 k->btn);
        ud_text_mid_l(win, WV_BAR_PAD, by, back_w, WV_BTN_H, "Back", k->text,
                      UD_SANS, WV_COUNT_PX);
        int at = 0;
        for (int i = 0; i < npics; i++)
            if (order[i] == open_i)
                at = i;
        char t[32];
        snprintf(t, sizeof(t), "%d / %d", at + 1, npics);
        int tw = ud_width(t, UD_SANS, WV_COUNT_PX);
        ud_text(win, cw - WV_BAR_PAD - tw, ud_baseline(0, WV_BAR_H, WV_COUNT_PX),
                t, k->dim, UD_SANS, WV_COUNT_PX);
        int room = cw - 2 * (WV_BAR_PAD + back_w + 16);
        ud_clip(win, WV_BAR_PAD + back_w + 16, 0, room, WV_BAR_H);
        ud_text_mid(win, WV_BAR_PAD + back_w + 16, 0, room, WV_BAR_H,
                    pics[open_i].name, k->text, UD_BOLD, WV_NAME_PX);
        ud_unclip(win);
        return;
    }
    int bw[3], total = 8;
    for (int i = 0; i < 3; i++) {
        bw[i] = ud_width_l(by_names[i], UD_BOLD, WV_SEG_PX) + 24;
        total += bw[i];
    }
    int sx = WV_BAR_PAD;
    ud_round(win, sx, sy, total, WV_SEG_H, 9, k->dash);
    ud_round(win, sx + 1, sy + 1, total - 2, WV_SEG_H - 2, 8, k->seg);
    int bx = sx + 4, btop = sy + (WV_SEG_H - WV_SEG_BTN) / 2;
    for (int i = 0; i < 3; i++) {
        seg_x[i] = bx;
        seg_w[i] = bw[i];
        if (i == wv_by) {
            ud_round(win, bx, btop, bw[i], WV_SEG_BTN, 6, k->segon);
            ud_fill(win, bx + 4, btop + WV_SEG_BTN - 2, bw[i] - 8, 2, l.accent);
        }
        ud_text_mid_l(win, bx, btop, bw[i], WV_SEG_BTN, by_names[i],
                      i == wv_by ? k->text : k->dim,
                      i == wv_by ? UD_BOLD : UD_SANS, WV_SEG_PX);
        bx += bw[i];
    }

    int right = cw - WV_BAR_PAD, picked = picked_count();
    trash_x = -1;
    if (picked && !elsewhere) {
        trash_w = ud_width_l("Move to Trash", UD_SANS, WV_COUNT_PX) + 24;
        trash_x = right - trash_w;
        int by = (WV_BAR_H - WV_BTN_H) / 2;
        ud_round(win, trash_x, by, trash_w, WV_BTN_H, 8, k->dash);
        ud_round(win, trash_x + 1, by + 1, trash_w - 2, WV_BTN_H - 2, 7,
                 k->btn);
        ud_text_mid_l(win, trash_x, by, trash_w, WV_BTN_H, "Move to Trash",
                      l.danger, UD_SANS, WV_COUNT_PX);
        right = trash_x - 12;
    }
    char t[96];
    count_text(t, sizeof(t), picked);
    ud_text_right(win, right, ud_baseline(0, WV_BAR_H, WV_COUNT_PX), t, k->dim,
                  UD_SANS, WV_COUNT_PX);
}

static void wv_draw_grid(const struct gk *k)
{
    int room = ch - WV_BAR_H;
    if (!npics) {
        int y = WV_BAR_H + room / 2 - 40;
        ud_text_mid_l(win, 0, y, cw, 24, "No pictures yet.", k->text, UD_BOLD,
                      15);
        ud_text_mid_l(win, 0, y + 30, cw, 20,
                      "Put them in the Gallery folder in your home,", k->dim,
                      UD_SANS, WV_HEAD_PX);
        ud_text_mid_l(win, 0, y + 50, cw, 20, "or take some with the Camera.",
                      k->dim, UD_SANS, WV_HEAD_PX);
        return;
    }
    int most = group_y(ngroups) - room;
    if (scroll > most)
        scroll = most;
    if (scroll < 0)
        scroll = 0;
    int cols = wv_cols(), tw = wv_tile_w();
    ud_clip(win, 0, WV_BAR_H, cw, room);
    for (int g = 0; g < ngroups; g++) {
        int y = WV_BAR_H + group_y(g) - scroll;
        if (y > ch)
            break;
        char t[96];
        group_title(g, t, sizeof(t));
        ud_text(win, WV_PAD, ud_baseline(y, WV_HEAD_H, WV_HEAD_PX), t, k->text,
                UD_BOLD, WV_HEAD_PX);
        y += WV_HEAD_H + WV_HEAD_GAP;
        for (int j = 0; j < groups[g].count; j++) {
            int x = WV_PAD + (j % cols) * (tw + WV_GAP);
            int ty = y + (j / cols) * (WV_TILE_H + WV_GAP);
            if (ty + WV_TILE_H + WV_RING_OFF + WV_RING < WV_BAR_H || ty > ch)
                continue;
            draw_tile(&pics[order[groups[g].first + j]], x, ty, tw, k);
        }
    }
    ud_unclip(win);
}

static void wv_draw_view(const struct gk *k)
{
    int vw = cw - 2 * WV_PAD, vh = ch - WV_BAR_H - 2 * WV_PAD;
    if (view_of != open_i || view_cw != cw || view_ch != ch) {
        free(view);
        view = 0;
        unsigned char *rgba;
        int w, h;
        const char *why;
        const struct pic *p = &pics[open_i];
        if (vw > 0 && vh > 0 &&
            decode(p->name, p->size, vw, vh, &rgba, &w, &h, &why, 0) == 0) {
            view = shrink(rgba, w, h, vw, vh, k->bg, &view_w, &view_h);
            free(rgba);
        }
        view_of = open_i;
        view_cw = cw;
        view_ch = ch;
    }
    if (view)
        blit_rows((cw - view_w) / 2, WV_BAR_H + WV_PAD + (vh - view_h) / 2,
                  view_w, 0, view_h, view);
    else
        ud_text_mid_l(win, 0, WV_BAR_H, cw, ch - WV_BAR_H,
                      "This picture cannot be shown.", k->dim, UD_SANS,
                      WV_HEAD_PX);
}

static void wv_draw(void)
{
    ud_look(&l);
    ulocale_window_title(win, "Gallery", "Galeria");
    struct gk k;
    gk_of(&l, &k);
    build_groups();
    ud_hold(win, 1);
    ud_unclip(win);
    ud_fill(win, 0, 0, cw, ch, k.bg);
    if (open_i >= 0 && open_i < npics)
        wv_draw_view(&k);
    else
        wv_draw_grid(&k);
    wv_draw_bar(&k);
    ud_hold(win, 0);
}

/* The squares are made again for a new size of window, or a new
   ground under their clear parts */
static void wv_refit(void)
{
    struct gk k;
    ud_look(&l);
    gk_of(&l, &k);
    int tw = wv_tile_w();
    if (tw == tile_w && k.seg == ground_now)
        return;
    tile_w = tw;
    ground_now = k.seg;
    for (int i = 0; i < npics; i++)
        if (pics[i].state == 1)
            pics[i].stale = 1;
}

static void say(const char *fmt, ...)
{
    char line[256];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(line, sizeof(line), fmt, ap);
    va_end(ap);
    print(line);
}

static void wv_go(int by)
{
    if (open_i < 0 || !npics)
        return;
    build_groups();
    int at = 0;
    for (int i = 0; i < npics; i++)
        if (order[i] == open_i)
            at = i;
    open_i = order[(at + by + npics) % npics];
    say("[gallery] open %s\n", pics[open_i].name);
}

/* A name for 'base' that nothing in the Trash (the current folder) has
   yet: base, then base-2, base-3.. before its extension, as Files
   names them; 0 when none fits a record */
static int trash_name(char *out, const char *base)
{
    for (int k = 1; k < 100; k++) {
        int len;
        if (k == 1) {
            len = snprintf(out, TRASH_NAME, "%s", base);
        } else {
            const char *dot = strrchr(base, '.');
            int stem = dot && dot != base ? (int)(dot - base) : (int)strlen(base);
            len = snprintf(out, TRASH_NAME, "%.*s-%d%s", stem, base, k,
                           base + stem);
        }
        if (len < 0 || len >= TRASH_NAME)
            return 0;
        int taken = 0;
        struct dirent64 e;
        for (int i = 0; !taken && sys_readdir(i, &e) == 0; i++)
            taken = !strcmp(e.name, out);
        if (!taken)
            return 1;
    }
    return 0;
}

static void wv_said_scan(void);

/* The picked pictures into the Trash, each with its record, so Files
   can put them back where they were */
static void move_to_trash(void)
{
    char trash[300], index[320];
    snprintf(trash, sizeof(trash), "%s.Trash", home);
    snprintf(index, sizeof(index), "%s/.index", trash);
    if (sys_chdir(trash) < 0) {
        sys_mkdir(trash);
        if (sys_chdir(trash) < 0) {
            print("[gallery] there is no Trash\n");
            sys_chdir(gallery);
            return;
        }
    }
    static struct trash_record rec[TRASH_MAX];
    int n = 0;
    int fd = (int)sys_open(index, O_READ);
    if (fd >= 0) {
        int bytes = 0;
        while (bytes < (int)sizeof(rec)) {
            int64_t got = sys_read(fd, (char *)rec + bytes,
                                   (uint32_t)(sizeof(rec) - (size_t)bytes));
            if (got <= 0)
                break;
            bytes += (int)got;
        }
        sys_close(fd);
        /* (only whole records that Files would take as such) */
        for (int i = 0; i < bytes / (int)sizeof(rec[0]); i++)
            if (!rec[i].name[TRASH_NAME - 1] && !rec[i].path[TRASH_PATH - 1] &&
                rec[i].name[0] && rec[i].path[0] == '/')
                rec[n++] = rec[i];
    }
    int was = n, moved = 0, kept = 0;
    static char undo_from[TRASH_MAX][TRASH_PATH];
    for (int i = 0; i < npics; i++) {
        if (!pics[i].picked)
            continue;
        const char *slash = strrchr(pics[i].name, '/');
        const char *base = slash ? slash + 1 : pics[i].name;
        char from[400], to[400], name[TRASH_NAME];
        int flen = snprintf(from, sizeof(from), "%s/%s", gallery, pics[i].name);
        if (n >= TRASH_MAX || flen < 0 || flen >= TRASH_PATH ||
            !trash_name(name, base)) {
            kept++;
            continue;
        }
        snprintf(to, sizeof(to), "%s/%s", trash, name);
        if (sys_rename(from, to) < 0) {
            kept++;
            continue;
        }
        memset(&rec[n], 0, sizeof(rec[n]));
        memcpy(rec[n].name, name, strlen(name));
        memcpy(rec[n].path, from, strlen(from));
        memcpy(undo_from[n], from, strlen(from) + 1);
        n++;
        moved++;
    }
    fd = (int)sys_open(index, O_WRITE | O_CREATE | O_TRUNC);
    int bytes = n * (int)sizeof(rec[0]);
    if (fd < 0 || (bytes && sys_write(fd, rec, (uint32_t)bytes) != bytes)) {
        /* a picture in the Trash with no record could not be put back:
           they go back to the Gallery now instead */
        for (int i = was; i < n; i++) {
            char to[400];
            snprintf(to, sizeof(to), "%s/%s", trash, rec[i].name);
            sys_rename(to, undo_from[i]);
        }
        kept += moved;
        moved = 0;
    }
    if (fd >= 0)
        sys_close(fd);
    sys_chdir(gallery);
    char line[96];
    snprintf(line, sizeof(line), "[gallery] moved %d to Trash, kept %d\n",
             moved, kept);
    print(line);
    for (int i = 0; i < npics; i++)
        pics[i].picked = 0;
    scan();
    wv_said_scan();
}

static void say_picked(void)
{
    say("[gallery] picked %d\n", picked_count());
}

static void wv_click(int x, int y)
{
    if (open_i >= 0) {
        if (y < WV_BAR_H) {
            if (x >= WV_BAR_PAD && x < WV_BAR_PAD + back_w) {
                open_i = -1;
                print("[gallery] back\n");
            }
        } else if (x < cw / 4) {
            wv_go(-1);
        } else if (x >= cw - cw / 4) {
            wv_go(1);
        }
        return;
    }
    if (y < WV_BAR_H) {
        for (int i = 0; i < 3; i++)
            if (x >= seg_x[i] && x < seg_x[i] + seg_w[i] && i != wv_by) {
                wv_by = i;
                scroll = 0;
                build_groups();
                say("[gallery] by %s: %d groups\n", by_serial[i], ngroups);
            }
        if (trash_x >= 0 && x >= trash_x && x < trash_x + trash_w)
            move_to_trash();
        return;
    }
    build_groups();
    int cols = wv_cols(), tw = wv_tile_w();
    for (int g = 0; g < ngroups; g++) {
        int top = WV_BAR_H + group_y(g) - scroll + WV_HEAD_H + WV_HEAD_GAP;
        for (int j = 0; j < groups[g].count; j++) {
            int tx = WV_PAD + (j % cols) * (tw + WV_GAP);
            int ty = top + (j / cols) * (WV_TILE_H + WV_GAP);
            if (x < tx || x >= tx + tw || y < ty || y >= ty + WV_TILE_H)
                continue;
            struct pic *p = &pics[order[groups[g].first + j]];
            /* the knot picks; once one is picked, the whole square does,
               as picking several is what is going on */
            if ((x >= tx + tw - WV_KNOT_HIT && y < ty + WV_KNOT_HIT) ||
                picked_count()) {
                p->picked = !p->picked;
                say_picked();
            } else {
                open_i = order[groups[g].first + j];
                say("[gallery] open %s\n", p->name);
            }
            return;
        }
    }
}

static void wv_key(int c)
{
    if (open_i >= 0) {
        if (c == KEY_LEFT)
            wv_go(-1);
        else if (c == KEY_RIGHT)
            wv_go(1);
        else if (c == '\b' || c == 27) {
            open_i = -1;
            print("[gallery] back\n");
        }
        return;
    }
    int room = ch - WV_BAR_H;
    if (c == KEY_UP)
        scroll -= WV_STEP;
    else if (c == KEY_DOWN)
        scroll += WV_STEP;
    else if (c == KEY_PGUP)
        scroll -= room - WV_STEP;
    else if (c == KEY_PGDN)
        scroll += room - WV_STEP;
    else if (c == KEY_HOME)
        scroll = 0;
    else if (c == KEY_END)
        scroll = 1 << 30;
    else if (c == 27 && picked_count()) {
        for (int i = 0; i < npics; i++)
            pics[i].picked = 0;
        say_picked();
    } else if (c == '\b' && picked_count() && !elsewhere) {
        move_to_trash();
    }
}

static void wv_said_scan(void)
{
    int exif = 0;
    for (int i = 0; i < npics; i++)
        exif += pics[i].dated == 2;
    char line[128];
    snprintf(line, sizeof(line),
             "[gallery] %d pictures in %d folders, %d dated by Exif\n", npics,
             nfolders, exif);
    print(line);
}

/* The folder and the name of a picture given as a whole path */
static void look_at(const char *path)
{
    const char *slash = strrchr(path, '/');
    size_t dir = (size_t)(slash - path);
    if (!slash[1] || strlen(slash + 1) >= sizeof(asked) ||
        dir >= sizeof(gallery))
        return;
    memcpy(gallery, path, dir);
    gallery[dir] = 0;
    if (!dir)
        strcpy(gallery, "/");
    strcpy(asked, slash + 1);
    elsewhere = 1;
}

int main(int argc, char **argv)
{
    ud_look(&l);
    if (l.style == UD_STYLE_WEAVE) {
        static const int sz[2][2] = { { WV_W, WV_H }, { WV_W1, WV_H1 } };
        for (int i = 0; i < 2 && win < 0; i++) {
            win = (int)win_create(sz[i][0], sz[i][1], "Gallery");
            cw = sz[i][0];
            ch = sz[i][1];
        }
        weave = win >= 0;
    }
    if (win < 0) {
        win = (int)win_create(W0, H0, "Gallery");
        cw = W0;
        ch = H0;
    }
    if (win < 0 || win_truecolour(win) < 0)
        return 1;
    ulocale_window_title(win, "Gallery", "Galeria");
    if (weave) {
        say("[gallery] weave %d %d\n", cw, ch);
        wv_refit();
    }

    /* The folder is in the home this program started in; made the
       first time, so there is always somewhere to put pictures */
    if (sys_getcwd(home, sizeof(home) - 10) < 0)
        strcpy(home, "/");
    size_t n = strlen(home);
    if (n && home[n - 1] != '/')
        home[n++] = '/';
    home[n] = 0;
    snprintf(gallery, sizeof(gallery), "%sGallery", home);
    if (sys_chdir(gallery) < 0)
        sys_mkdir(gallery);
    if (argc > 1 && argv[1][0] == '/')
        look_at(argv[1]);
    scan();
    for (int i = 0; elsewhere && i < npics; i++)
        if (!strcmp(pics[i].name, asked)) {
            open_i = i;
            say("[gallery] open %s\n", asked);
        }
    if (weave)
        wv_said_scan();
    if (weave)
        wv_draw();
    else
        draw();

    int ticks = 0, busy = 0;
    for (;;) {
        struct win_event ev;
        int again = 0;
        while (win_poll(win, &ev) == 1) {
            again = 1;
            if (ev.type == WEV_CLOSE)
                return 0;
            if (ev.type == WEV_SIZE) {
                cw = ev.x;
                ch = ev.y;
                if (weave)
                    wv_refit();
            } else if (ev.type == WEV_LOOK && weave) {
                wv_refit();
            } else if (ev.type == WEV_CLICK) {
                if (weave)
                    wv_click(ev.x, ev.y);
                else
                    click(ev.x, ev.y);
            } else if (ev.type == WEV_KEY) {
                if (weave)
                    wv_key(ev.val);
                else
                    key(ev.val);
            } else if (ev.type == WEV_SCROLL && open_i < 0) {
                scroll -= ev.val * (weave ? WV_STEP : CELL_H / 2);
            }
        }
        if (open_i < 0 && shrink_next()) {
            again = 1;
            busy = 1;
        } else if (busy && open_i < 0) {
            /* every square made: what a test waits for */
            busy = 0;
            if (weave)
                say("[gallery] all %d shown\n", npics);
        }
        if (++ticks >= RESCAN_TICKS) {
            ticks = 0;
            if (scan()) {
                again = 1;
                if (weave)
                    wv_said_scan();
            }
        }
        if (again) {
            if (weave)
                wv_draw();
            else
                draw();
        }
        sys_sleep(again ? 10 : 80);
    }
}
