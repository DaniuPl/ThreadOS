/* gcamera - the camera in the lid
 *
 * A picture of whatever the camera sees, as it sees it, and a button
 * that keeps one: in the Gallery folder of the home, where the Gallery
 * shows it. The kernel's driver (kernel/uvc.c) does the USB; this asks
 * it for the newest frame thirty times a second (SYS64_CAMERA) and
 * shows it - uncompressed YUY2 turned into colours the BT.601 way, an
 * MJPEG frame through libjpeg-turbo (which knows the Huffman tables a
 * webcam leaves out).
 *
 * The camera sends pictures as large as the photos are to be: 1920x1080
 * where it has that, or the largest it has below it. So a photo is there
 * the moment it is asked for, with no other mode to wait for. The window
 * is a quarter of that across, and only that much is worked out for it:
 * libjpeg-turbo makes a picture at so many eighths of its size out of
 * as many of each block's numbers, for a fraction of the work.
 *
 * A photo is the frame itself, not the preview: an MJPEG frame is
 * saved as the JPEG it is, with the standard Huffman tables written
 * into it when the camera left them out, so any viewer can open it;
 * a YUY2 frame is saved as a PNG. Nothing is decoded twice or
 * compressed again on the way.
 *
 * While the window is open the camera is on, and the desktop shows a
 * green dot on the bar; closing the window - or the program ending in
 * any way - turns it off.
 *
 * Built against musl, for zlib and for memory given back.
 */

#include "uapi.h"
#include "udraw.h"
#include "ulocale.h"
#include "ucam.h"
#include "ujpegtab.h"

#include <setjmp.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <jpeglib.h>
#include <zlib.h>

#define W0 480
#define H0 400
#define PREVIEW_H 352         /* the picture; the strip below has the rest */
#define STRIP_H 48
#define SHUTTER_D 34          /* the round button, in the middle */
#define MODE_W 120            /* the mode, at the left, which changes it */
#define FRAME_MAX (4 * 1024 * 1024)     /* 1920x1080 of YUY2 is just under */
#define PHOTO_W 1920          /* what a photo is to be, when the camera can */
#define PHOTO_H 1080
#define NO_FRAME_TICKS 500    /* five seconds without one: a smaller mode */

static int win = -1;
static int cw = W0, ch = H0;
static struct ud_look l;
static struct cam_info info;
static int usable[CAM_MODES], nusable, pick;   /* the modes that stream */
static int open_mode = -1;
static const char *trouble;    /* why there is no picture, or 0 */
static char said[64];          /* "Saved Photo-1.jpg" */

static uint8_t *frame;         /* the newest frame, as the camera sent it */
static uint32_t frame_len, frame_seq, frame_cc;
static uint16_t frame_w, frame_h;
static uint32_t *view;         /* ... and in colours, as the window shows it */
static size_t view_room;       /* pixels there is memory for */
static int view_w, view_h;
static uint64_t opened_at;     /* when the mode was, in ticks */

#define FOURCC(a, b, c, d) ((uint32_t)(a) | (uint32_t)(b) << 8 | \
                            (uint32_t)(c) << 16 | (uint32_t)(d) << 24)

/* --- the camera ----------------------------------------------------------- */

/* Which modes stream (an isochronous alternate carries them), the
   largest first, MJPEG before YUY2 at the same size: it leaves the bus
   room for more. The one to start with is Full HD, or what comes
   nearest below it; a camera that has only larger ones, its smallest. */
static void list_modes(void)
{
    nusable = 0;
    for (int k = 0; k < info.nmodes; k++) {
        const struct cam_mode_info *m = &info.modes[k];
        if (m->alt > 0 && m->w && m->h &&
            (m->fourcc == FOURCC('M', 'J', 'P', 'G') ||
             (m->fourcc == FOURCC('Y', 'U', 'Y', '2') &&
              (long)m->w * m->h * 2 <= FRAME_MAX)))
            usable[nusable++] = k;
    }
    for (int i = 1; i < nusable; i++) {
        int t = usable[i], j = i;
        const struct cam_mode_info *a = &info.modes[t];
        while (j > 0) {
            const struct cam_mode_info *b = &info.modes[usable[j - 1]];
            long sa = (long)a->w * a->h, sb = (long)b->w * b->h;
            int before = sa > sb || (sa == sb &&
                         a->fourcc == FOURCC('M', 'J', 'P', 'G') &&
                         b->fourcc != a->fourcc);
            if (!before)
                break;
            usable[j] = usable[j - 1];
            j--;
        }
        usable[j] = t;
    }
    for (pick = 0; pick < nusable - 1; pick++) {
        const struct cam_mode_info *m = &info.modes[usable[pick]];
        if (m->w <= PHOTO_W && m->h <= PHOTO_H)
            break;
    }
}

/* The chosen mode, and when it will not start - no room for it on the
   bus, or in memory - the next one down: a smaller picture is better
   than none */
static void start(void)
{
    if (open_mode >= 0)
        sys_camera(CAM_CLOSE, 0);
    open_mode = -1;
    frame_len = 0;
    frame_seq = 0;
    if (!nusable) {
        trouble = info.present ? "The camera has no mode to show."
                               : "There is no camera.";
        return;
    }
    int r;
    while ((r = sys_camera(CAM_OPEN, usable[pick])) < 0 && r != -6 &&
           pick < nusable - 1)
        pick++;
    if (r == -6)
        trouble = "Another program is using the camera.";
    else if (r == -2)
        trouble = "No room on the USB bus for the camera.";
    else if (r < 0)
        trouble = "The camera did not start.";
    else {
        trouble = 0;
        open_mode = usable[pick];
        opened_at = sys_ticks();
    }
}

static int clamp(int v)
{
    return v < 0 ? 0 : v > 255 ? 255 : v;
}

/* One pixel of the YUY2 frame: BT.601, limited range, in integers - as
   cameras mean it */
static uint32_t yuy2_pixel(int x, int y)
{
    const uint8_t *p = frame + ((long)y * frame_w + (x & ~1)) * 2;
    int c = p[(x & 1) * 2] - 16, d = p[1] - 128, e = p[3] - 128;
    int r = clamp((298 * c + 409 * e + 128) >> 8);
    int g = clamp((298 * c - 100 * d - 208 * e + 128) >> 8);
    int b = clamp((298 * c + 516 * d + 128) >> 8);
    return (uint32_t)r << 16 | (uint32_t)g << 8 | (uint32_t)b;
}

/* Memory for a view of w by h: 0 when there is none */
static int view_for(int w, int h)
{
    size_t need = (size_t)w * (size_t)h;
    if (need > view_room) {
        free(view);
        view = malloc(need * 4);
        view_room = view ? need : 0;
    }
    view_w = w;
    view_h = h;
    return view != 0;
}

struct jpeg_work {
    struct jpeg_decompress_struct c;
    struct jpeg_error_mgr mgr;
    jmp_buf back;              /* where a frame that is broken goes */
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

/* The frame at the largest number of eighths of its size that fits in
   'across' by 'down' - no more than eight: a camera's picture is not
   made larger than it is */
static void jpeg_run(struct jpeg_work *j, int across, int down)
{
    struct jpeg_decompress_struct *c = &j->c;
    jpeg_create_decompress(c);
    jpeg_mem_src(c, frame, frame_len);
    jpeg_read_header(c, TRUE);
    c->out_color_space = JCS_EXT_BGRX;
    c->scale_denom = 8;
    for (c->scale_num = 8; c->scale_num > 0; c->scale_num--) {
        jpeg_calc_output_dimensions(c);
        if (c->scale_num == 1 || ((int)c->output_width <= across &&
                                  (int)c->output_height <= down))
            break;
    }
    if (!view_for((int)c->output_width, (int)c->output_height))
        jpeg_gave_up((j_common_ptr)c);
    jpeg_start_decompress(c);
    while (c->output_scanline < c->output_height) {
        JSAMPROW to = (JSAMPROW)(view + (size_t)c->output_scanline *
                                            c->output_width);
        jpeg_read_scanlines(c, &to, 1);
    }
    /* (what the frame says of itself: a photo of it will be that) */
    frame_w = (uint16_t)c->image_width;
    frame_h = (uint16_t)c->image_height;
}

/* (a function of its own, and jpeg_run() another, so that nothing in a
   register has to outlive the jump back) */
static __attribute__((noinline)) int jpeg_try(struct jpeg_work *j, int across,
                                              int down)
{
    if (setjmp(j->back))
        return -1;
    jpeg_run(j, across, down);
    return 0;
}

/* The newest frame into colours, as large as the window shows it: 1 when
   it could be */
static int decode(void)
{
    int across = cw, down = ch - STRIP_H;
    if (across < 1 || down < 1)
        return 0;
    if (frame_cc == FOURCC('Y', 'U', 'Y', '2')) {
        int w = frame_w, h = frame_h, n = 1;
        if (frame_len != (uint32_t)w * h * 2)
            return 0;
        /* every n-th pixel, n the least that fits */
        while (w / n > across || h / n > down)
            n++;
        if (w / n < 1 || h / n < 1 || !view_for(w / n, h / n))
            return 0;
        for (int y = 0; y < view_h; y++)
            for (int x = 0; x < view_w; x++)
                view[(long)y * view_w + x] = yuy2_pixel(x * n, y * n);
        return 1;
    }
    static struct jpeg_work j;
    memset(&j, 0, sizeof(j));
    j.c.err = jpeg_std_error(&j.mgr);
    j.c.client_data = &j;
    j.mgr.error_exit = jpeg_gave_up;
    j.mgr.emit_message = jpeg_quiet;
    int r = jpeg_try(&j, across, down);
    jpeg_destroy_decompress(&j.c);
    if (r < 0)
        return 0;
    /* a window smaller than an eighth of the picture */
    int n = 1;
    while (view_w / n > across || view_h / n > down)
        n++;
    int w = view_w / n, h = view_h / n;
    for (int y = 0; n > 1 && y < h; y++)
        for (int x = 0; x < w; x++)
            view[(long)y * w + x] = view[(long)y * n * view_w + x * n];
    view_w = w;
    view_h = h;
    /* the fourth byte is not a colour */
    for (long i = 0; i < (long)w * h; i++)
        view[i] &= 0xFFFFFF;
    return w > 0 && h > 0;
}

/* --- keeping one ------------------------------------------------------------ */

/* All of it: a write takes at most a page at a time */
static int write_all(int fd, const uint8_t *p, uint32_t n)
{
    while (n) {
        int64_t w = sys_write(fd, p, n);
        if (w <= 0)
            return -1;
        p += w;
        n -= (uint32_t)w;
    }
    return 0;
}

static int write_file(const char *name, const uint8_t *a, uint32_t na,
                      const uint8_t *b, uint32_t nb, const uint8_t *c,
                      uint32_t nc)
{
    int fd = (int)sys_open(name, O_WRITE | O_CREATE | O_TRUNC);
    if (fd < 0)
        return -1;
    int ok = write_all(fd, a, na) == 0 && write_all(fd, b, nb) == 0 &&
             write_all(fd, c, nc) == 0;
    sys_close(fd);
    return ok ? 0 : -1;
}

/* The JPEG's DHT, as the standard has the tables (ujpegtab.h's), for a
   frame that left them out */
static uint32_t make_dht(uint8_t *o)
{
    uint32_t n = 4;
    o[0] = 0xFF;
    o[1] = 0xC4;
    for (int t = 0; t < 4; t++) {
        o[n++] = (uint8_t)((t >> 1) << 4 | (t & 1));   /* class, id */
        int total = 0;
        for (int i = 0; i < 16; i++) {
            o[n++] = jpg_k_bits[t][i];
            total += jpg_k_bits[t][i];
        }
        const unsigned char *v = t < 2 ? jpg_k_dc_vals :
                                 t == 2 ? jpg_k_ac0_vals : jpg_k_ac1_vals;
        for (int i = 0; i < total; i++)
            o[n++] = v[i];
    }
    o[2] = (uint8_t)((n - 2) >> 8);
    o[3] = (uint8_t)(n - 2);
    return n;
}

static void put32be(uint8_t *o, uint32_t v)
{
    o[0] = (uint8_t)(v >> 24);
    o[1] = (uint8_t)(v >> 16);
    o[2] = (uint8_t)(v >> 8);
    o[3] = (uint8_t)v;
}

/* A piece of a PNG: its length, its name, what is in it, the CRC of the
   last two. 'o' has room for the first two before 'n' bytes, and for
   the last after them. */
static int png_piece(int fd, uint8_t *o, const char *kind, uint32_t n)
{
    put32be(o, n);
    memcpy(o + 4, kind, 4);
    put32be(o + 8 + n, (uint32_t)crc32(0, o + 4, (uInt)n + 4));
    return write_all(fd, o, n + 12);
}

/* A row at a time, packed into pieces of 64 KB: a 1920x1080 picture is
   six megabytes before that */
#define PNG_PIECE 65536

static int save_png(const char *name)
{
    int w = frame_w, h = frame_h, ok = 0;
    uint8_t *row = malloc(1 + (size_t)w * 3), *out = malloc(PNG_PIECE + 12);
    z_stream z;
    memset(&z, 0, sizeof(z));
    int fd = row && out && deflateInit(&z, 6) == Z_OK
                 ? (int)sys_open(name, O_WRITE | O_CREATE | O_TRUNC) : -1;
    if (fd >= 0) {
        static const uint8_t sig[8] = { 0x89, 'P', 'N', 'G', 13, 10, 26, 10 };
        put32be(out + 8, (uint32_t)w);
        put32be(out + 12, (uint32_t)h);
        out[16] = 8;                            /* bits a channel */
        out[17] = 2;                            /* RGB */
        out[18] = out[19] = out[20] = 0;
        ok = write_all(fd, sig, 8) == 0 && png_piece(fd, out, "IHDR", 13) == 0;
        z.next_out = out + 8;
        z.avail_out = PNG_PIECE;
        for (int y = 0; ok && y < h; y++) {
            uint8_t *o = row;
            *o++ = 0;                           /* no filter */
            for (int x = 0; x < w; x++) {
                uint32_t p = yuy2_pixel(x, y);
                *o++ = (uint8_t)(p >> 16);
                *o++ = (uint8_t)(p >> 8);
                *o++ = (uint8_t)p;
            }
            z.next_in = row;
            z.avail_in = (uInt)(o - row);
            int last = y == h - 1, r;
            do {
                r = deflate(&z, last ? Z_FINISH : Z_NO_FLUSH);
                if (!z.avail_out || r == Z_STREAM_END) {
                    ok = png_piece(fd, out, "IDAT",
                                   PNG_PIECE - z.avail_out) == 0;
                    z.next_out = out + 8;
                    z.avail_out = PNG_PIECE;
                }
            } while (ok && (z.avail_in || (last && r == Z_OK)));
        }
        ok = ok && png_piece(fd, out, "IEND", 0) == 0;
        sys_close(fd);
    }
    deflateEnd(&z);
    free(row);
    free(out);
    return ok ? 0 : -1;
}

static int save_jpeg(const char *name)
{
    /* Where the scan begins, and whether a DHT came before it */
    uint32_t sos = 0;
    int dht = 0;
    for (uint32_t i = 2; i + 4 <= frame_len;) {
        if (frame[i] != 0xFF)
            break;
        uint8_t m = frame[i + 1];
        if (m == 0xC4)
            dht = 1;
        if (m == 0xDA) {
            sos = i;
            break;
        }
        i += 2 + ((uint32_t)frame[i + 2] << 8 | frame[i + 3]);
    }
    if (!sos)
        return -1;
    if (dht)
        return write_file(name, frame, frame_len, 0, 0, 0, 0);
    static uint8_t table[512];
    uint32_t n = make_dht(table);
    return write_file(name, frame, sos, table, n, frame + sos,
                      frame_len - sos);
}

static void shutter(void)
{
    if (!frame_len) {
        strcpy(said, "No picture yet");
        return;
    }
    char home[200];
    if (sys_getcwd(home, sizeof(home) - 40) < 0)
        strcpy(home, "/");
    size_t n = strlen(home);
    if (n && home[n - 1] != '/')
        home[n++] = '/';
    strcpy(home + n, "Gallery");
    sys_mkdir(home);
    n = strlen(home);
    home[n++] = '/';
    const char *ext = frame_cc == FOURCC('Y', 'U', 'Y', '2') ? ".png"
                                                              : ".jpg";
    /* The first number not taken */
    for (int k = 1; k < 10000; k++) {
        char *p = home + n;
        strcpy(p, "Photo-");
        p += 6;
        char digits[8];
        int d = 0, v = k;
        do {
            digits[d++] = (char)('0' + v % 10);
            v /= 10;
        } while (v);
        while (d)
            *p++ = digits[--d];
        /* a number is taken whichever kind of picture has it: the
           photos are counted together */
        int taken = 0;
        static const char *const kinds[2] = { ".jpg", ".png" };
        for (int t = 0; t < 2 && !taken; t++) {
            strcpy(p, kinds[t]);
            int fd = (int)sys_open(home, O_READ);
            if (fd >= 0) {
                sys_close(fd);
                taken = 1;
            }
        }
        if (taken)
            continue;
        strcpy(p, ext);
        int r = frame_cc == FOURCC('Y', 'U', 'Y', '2') ? save_png(home)
                                                        : save_jpeg(home);
        strcpy(said, r == 0 ? "Saved " : "Could not save ");
        strncat(said, home + n, sizeof(said) - strlen(said) - 1);
        return;
    }
}

/* --- drawing ---------------------------------------------------------------- */

/* The view, in the middle of the black. A blit takes 1024 pixels at a
   time: rows of it, or pieces of a wider row. */
static void draw_preview(int have)
{
    int ph = ch - STRIP_H;
    ud_fill(win, 0, 0, cw, ph, 0x000000);
    if (trouble) {
        ud_text_mid_l(win, 0, 0, cw, ph, trouble, 0xC8C8C8, UD_SANS, UD_PX);
        return;
    }
    if (!have) {
        ud_text_mid_l(win, 0, 0, cw, ph, "Starting the camera...", 0xC8C8C8,
                      UD_SANS, UD_PX);
        return;
    }
    int x = (cw - view_w) / 2, y = (ph - view_h) / 2;
    int rows = view_w <= 1024 ? 1024 / view_w : 1;
    for (int r = 0; r < view_h; r += rows) {
        const uint32_t *px = view + (long)r * view_w;
        int n = view_h - r < rows ? view_h - r : rows;
        for (int c = 0; c < view_w; c += 1024)
            win_blit32(win, x + c, y + r,
                       view_w - c < 1024 ? view_w - c : 1024, n, px + c);
    }
}

static void draw_strip(void)
{
    int y = ch - STRIP_H;
    ud_fill(win, 0, y, cw, STRIP_H, l.bg);
    /* the mode, which a click changes */
    if (open_mode >= 0) {
        const struct cam_mode_info *m = &info.modes[open_mode];
        char t[32];
        int n = 0;
        for (int i = 0; i < 4; i++)
            t[n++] = (char)(m->fourcc >> (8 * i));
        t[n++] = ' ';
        int parts[2] = { m->w, m->h };
        for (int k = 0; k < 2; k++) {
            char d[8];
            int dn = 0, v = parts[k];
            do {
                d[dn++] = (char)('0' + v % 10);
                v /= 10;
            } while (v);
            while (dn)
                t[n++] = d[--dn];
            if (!k)
                t[n++] = 'x';
        }
        t[n] = 0;
        ud_round(win, 8, y + 10, MODE_W, STRIP_H - 20, 8, l.row);
        ud_text_mid(win, 8, y + 10, MODE_W, STRIP_H - 20, t, l.text, UD_SANS,
                    UD_PX);
    }
    /* the shutter */
    int sx = (cw - SHUTTER_D) / 2, sy = y + (STRIP_H - SHUTTER_D) / 2;
    ud_round(win, sx, sy, SHUTTER_D, SHUTTER_D, SHUTTER_D / 2, l.text);
    ud_round(win, sx + 3, sy + 3, SHUTTER_D - 6, SHUTTER_D - 6,
             SHUTTER_D / 2 - 3, l.bg);
    ud_round(win, sx + 5, sy + 5, SHUTTER_D - 10, SHUTTER_D - 10,
             SHUTTER_D / 2 - 5, open_mode >= 0 ? l.text : l.dim);
    if (said[0])
        ud_text_right(win, cw - 10, ud_baseline(y, STRIP_H, 11), said, l.dim,
                      UD_SANS, 11);
}

/* --- the program ---------------------------------------------------------- */

static void click(int x, int y)
{
    int sy = ch - STRIP_H;
    if (y < sy)
        return;
    if (x >= 8 && x < 8 + MODE_W && nusable > 1) {
        pick = (pick + 1) % nusable;
        start();
        said[0] = 0;
        return;
    }
    if (x >= (cw - SHUTTER_D) / 2 && x < (cw + SHUTTER_D) / 2)
        shutter();
}

int main(void)
{
    win = (int)win_create(W0, H0, "Camera");
    if (win < 0 || win_truecolour(win) < 0)
        return 1;
    ulocale_window_title(win, "Camera", "Aparat");
    ud_look(&l);
    frame = malloc(FRAME_MAX);
    if (!frame)
        return 1;
    sys_camera(CAM_INFO, (int64_t)(uintptr_t)&info);
    list_modes();
    start();
    draw_preview(0);
    draw_strip();

    int have = 0;
    for (;;) {
        struct win_event ev;
        int again = 0;
        while (win_poll(win, &ev) == 1) {
            if (ev.type == WEV_CLOSE) {
                sys_camera(CAM_CLOSE, 0);
                return 0;
            }
            if (ev.type == WEV_SIZE) {
                cw = ev.x;
                ch = ev.y;
            } else if (ev.type == WEV_CLICK) {
                click(ev.x, ev.y);
            } else if (ev.type == WEV_KEY && ev.val == ' ') {
                shutter();
            }
            again = 1;
        }
        if (open_mode >= 0) {
            struct cam_frame f;
            memset(&f, 0, sizeof(f));
            f.buf = (uint64_t)(uintptr_t)frame;
            f.cap = FRAME_MAX;
            f.seq = frame_seq;
            int n = sys_camera(CAM_FRAME, (int64_t)(uintptr_t)&f);
            if (n > 0) {
                frame_len = (uint32_t)n;
                frame_seq = f.seq;
                frame_cc = f.fourcc;
                frame_w = f.w;
                frame_h = f.h;
                if (decode()) {
                    have = 1;
                    draw_preview(1);
                }
            } else if (!frame_len && pick < nusable - 1 &&
                       sys_ticks() - opened_at > NO_FRAME_TICKS) {
                /* It started and sends nothing that arrives whole: what
                   a smaller picture needs of the bus may still get
                   through */
                pick++;
                start();
                again = 1;
            }
        }
        if (again) {
            /* (the window may have another size: the view is made for it) */
            have = have && frame_len && decode();
            ud_look(&l);
            draw_preview(have);
            draw_strip();
        }
        sys_sleep(30);
    }
}
