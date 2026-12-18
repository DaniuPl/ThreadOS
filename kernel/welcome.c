/* welcome.c - the first start, in five steps on the whole screen
 *
 * docs/weave/canvas/Welcome1, Welcome2, Welcome3, Styles and Welcome5
 * draw it: the language and the keyboard; a network; the profile with
 * its thread and light; the desktop's style; and what was chosen, each
 * with a way back to change it. Nothing is anybody's yet, so it is
 * drawn on the night's ground whatever the settings say, in Inter, and
 * in the thread chosen on the third step from then on.
 *
 * What is chosen takes effect as it is chosen where that can be seen -
 * the language changes every word on the screen at once, and the
 * keyboard what Right Alt types into the field under it - and is kept
 * only at the end, when the account is made: the settings are written
 * with the account's theme in one go (user_account_setup), so a
 * machine switched off halfway has chosen nothing.
 *
 * Every step can be walked with the keyboard alone: Tab from one thing
 * to the next, the arrows inside a choice, Enter for the step's main
 * button (or the button Tab came to), Escape back a step. A field takes
 * what is typed. The tests walk it that way, and a mouse is not needed
 * to start a machine.
 *
 * Two sets of measures: the design's, on a screen at least 1200 x 800,
 * and a smaller one for 800 x 600 - QEMU's, and an old projector's -
 * where the design's would not fit. M() picks. Each is a plain number,
 * because scripts/ptest.py reads them from here to find the headings.
 */

#include <stdint.h>
#include "include/welcome.h"
#include "include/video.h"
#include "include/gfx.h"
#include "include/uitext.h"
#include "include/look.h"
#include "include/string.h"
#include "include/config.h"
#include "include/locale.h"
#include "include/user.h"
#include "include/fonts.h"
#include "include/mark.h"
#include "include/keyboard.h"
#include "include/kbdmap.h"
#include "include/net.h"
#include "include/netdev.h"
#include "include/iwlwifi.h"
#include "include/wifi_info.h"
#include "include/rtc.h"
#include "include/desktop.h"
#include "include/printk.h"

/* --- the ground's colours (Welcome*.dc.html): the night's ----------- */
#define C_GROUND    0x0D0F15
#define C_TEXT      0xECEDF2
#define C_SUB       0xB4B9C6     /* what is said under a heading */
#define C_QUIET     0x9AA0AE
#define C_DIM       0x8A90A0
#define C_FAINT     0x6A7080
#define C_CARD      0x14161B
#define C_CARD_ON   0x1A1C23
#define C_CARD_LINE 0x262A33
#define C_LINE      0x2E323D
#define C_BTN       0x20232B
#define C_RING_OFF  0x4A4F5C
#define C_FIELD     0x1B1D24
#define C_FIELD_ON  0x20232B
#define C_DASH      0x3A3F4C
#define C_SEG_ON    0x2A2D36
#define C_BODY      0xC9CDD8
#define C_GOOD      0x46C27A
#define C_GOOD_TEXT 0x7AD69B
#define C_DANGER    0xE5484D
#define C_DANGER_TEXT 0xFF8A8D
#define C_TEAL      0x2EC4C4
#define C_PINK      0xD152A6
#define C_SAFFRON   0xF5A524

/* --- the measures: the design's, and _S for a small screen ---------- */
#define WZ_BIG_W 1200            /* the design's measures from this wide */
#define WZ_BIG_H 800             /* ... and this tall */

#define WZ_STEP_W 640            /* the five steps across the top */
#define WZ_STEP_W_S 500
#define WZ_STEP_Y 44             /* the top of their knots */
#define WZ_STEP_Y_S 18
#define WZ_STEP_DOT 16
#define WZ_STEP_DOT_S 14
#define WZ_STEP_PX 12
#define WZ_STEP_PX_S 11
#define WZ_STEP_BASE 36          /* their names' baseline, under the knots' top */
#define WZ_STEP_BASE_S 30

#define WZ_H1_PX 40              /* a step's heading */
#define WZ_H1_PX_S 26
#define WZ_H1_BASE 170           /* its baseline */
#define WZ_H1_BASE_S 96
#define WZ_SUB_PX 16             /* what is said under it */
#define WZ_SUB_PX_S 13
#define WZ_SUB_BASE 206
#define WZ_SUB_BASE_S 120
#define WZ_SUB_LINE 24
#define WZ_SUB_LINE_S 18
#define WZ_TOP 246               /* where the step's own things begin */
#define WZ_TOP_S 142

/* the first step: the mark, and a larger heading under it */
#define WZ_LOGO 84
#define WZ_LOGO_S 52
#define WZ_LOGO_Y 132
#define WZ_LOGO_Y_S 58
#define WZ_HERO_PX 48
#define WZ_HERO_PX_S 30
#define WZ_HERO_BASE 278
#define WZ_HERO_BASE_S 144
#define WZ_HERO_SUB 314
#define WZ_HERO_SUB_S 168
#define WZ_HERO_TOP 376
#define WZ_HERO_TOP_S 200

/* the last: the profile's knot over the heading */
#define WZ_AVATAR 76
#define WZ_AVATAR_S 48
#define WZ_AVATAR_Y 126
#define WZ_AVATAR_Y_S 56
#define WZ_DONE_BASE 254
#define WZ_DONE_BASE_S 136
#define WZ_DONE_SUB 288
#define WZ_DONE_SUB_S 158
#define WZ_DONE_TOP 320
#define WZ_DONE_TOP_S 176

#define WZ_BTN_H 44              /* the buttons at the bottom */
#define WZ_BTN_H_S 36
#define WZ_BTN_BOTTOM 56         /* how far above the screen's edge */
#define WZ_BTN_BOTTOM_S 18
#define WZ_BTN_PX 15
#define WZ_BTN_PX_S 13
#define WZ_BTN_GAP 12
#define WZ_BTN_GAP_S 10
#define WZ_BTN_PAD 28            /* the text's room inside, each side */
#define WZ_BTN_PAD_S 20
#define WZ_BTN_PAD2 22           /* ... in the quieter buttons */
#define WZ_BTN_PAD2_S 16

#define WZ_FIELD_H 40            /* a field, under its label */
#define WZ_FIELD_H_S 34
#define WZ_LABEL_DY 20           /* from the label's top to the field's */
#define WZ_LABEL_DY_S 18
#define WZ_LABEL_PX 13
#define WZ_LABEL_PX_S 12
#define WZ_TEXT_PX 15
#define WZ_TEXT_PX_S 13
#define WZ_SEG_H 36              /* a row of choices in a frame */
#define WZ_SEG_H_S 32
#define WZ_SEG_PX 13
#define WZ_SEG_PX_S 12
#define WZ_GAP 22                /* between the parts of a step */
#define WZ_GAP_S 12

/* language */
#define WZ_COL 720
#define WZ_COL_S 600
#define WZ_LANG_H 76
#define WZ_LANG_H_S 60
#define WZ_KBD_H 66
#define WZ_KBD_H_S 56

/* network */
#define WZ_NET_W 620
#define WZ_NET_W_S 560
#define WZ_NET_CABLE 52
#define WZ_NET_CABLE_S 40
#define WZ_NET_HEAD 40
#define WZ_NET_HEAD_S 30
#define WZ_NET_ROW 48
#define WZ_NET_ROW_S 36
#define WZ_NET_OPEN 66
#define WZ_NET_OPEN_S 56
#define WZ_NET_ROWS 6
#define WZ_NET_ROWS_S 4
#define WZ_ROW_PX 14             /* a network's name, the cable's line */
#define WZ_ROW_PX_S 13
#define WZ_NOTE_PX 13            /* what is said under a row or a field */
#define WZ_NOTE_PX_S 12
#define WZ_JOIN_H 38             /* the Join button in an opened row */
#define WZ_JOIN_H_S 32

/* you */
#define WZ_FORM_W 520
#define WZ_FORM_W_S 490
#define WZ_FORM_GAP 40
#define WZ_FORM_GAP_S 24
#define WZ_PREVIEW_W 400
#define WZ_PREVIEW_W_S 230
#define WZ_PREVIEW_H 420
#define WZ_PREVIEW_H_S 300
#define WZ_DYE 38
#define WZ_DYE_S 30
#define WZ_FIELD_GAP 16          /* between a row of fields and the next */
#define WZ_FIELD_GAP_S 12

/* style */
#define WZ_CARD_W 400
#define WZ_CARD_W_S 238
#define WZ_CARD_GAP 28
#define WZ_CARD_GAP_S 12
#define WZ_SHOT_H 220
#define WZ_SHOT_H_S 112
#define WZ_POINT_PX 13
#define WZ_POINT_PX_S 11
#define WZ_POINT_LINE 23
#define WZ_POINT_LINE_S 15

/* ready */
#define WZ_SUM_W 460
#define WZ_SUM_W_S 400
#define WZ_SUM_ROW 48
#define WZ_SUM_ROW_S 40
#define WZ_SUM_PAD 18            /* above the first row, below the last */
#define WZ_SUM_PAD_S 12
#define WZ_SUM_PX 14             /* what was chosen, in each row */
#define WZ_SUM_PX_S 13
#define WZ_KNOW_W 380
#define WZ_KNOW_W_S 330
#define WZ_KNOW_GAP 32
#define WZ_KNOW_GAP_S 14

static int big;                         /* the design's measures, this frame */
#define M(name) (big ? name : name##_S)

/* --- what is chosen ------------------------------------------------- */

enum { S_LANGUAGE, S_NETWORK, S_YOU, S_STYLE, S_READY, S_COUNT };

/* Fields, by the order Tab goes through them */
enum { F_TRY, F_NETPW, F_NAME, F_LOGIN, F_PASS, F_AGAIN };

/* What can have the keyboard: a kind, and which one of it */
enum { K_LANG = 1, K_KBD, K_FIELD, K_BTN, K_ROWS, K_DYE, K_THEME, K_STYLE,
       K_CHANGE };
#define FOCUS(kind, arg) (((kind) << 8) | (arg))

/* What a click or a key does */
enum { A_NONE, A_LANG, A_KBD, A_FIELD, A_BACK, A_SKIP, A_NEXT, A_ROW,
       A_JOIN, A_SCAN, A_DYE, A_THEME, A_STYLE, A_CHANGE, A_START };

static const char *const dye_key[6] = { "indigo", "woad", "weld", "saffron",
                                        "madder", "cochineal" };
static const char *const dye_name[6] = { "Indigo", "Woad", "Weld", "Saffron",
                                         "Madder", "Cochineal" };
static const uint32_t dye_rgb[6] = { DYE_INDIGO_N, DYE_WOAD_N, DYE_WELD_N,
                                     DYE_SAFFRON_N, DYE_MADDER_N,
                                     DYE_COCHINEAL_N };
static const char *const theme_key[3] = { "dark", "light", "sun" };
static const char *const theme_name[3] = { "Night", "Linen",
                                           "Follow the sun" };
static const char *const style_key[3] = { "mac", "windows", "weave" };
static const char *const style_name[3] = { "Bar and dock", "Taskbar",
                                           "Weave" };

static int step;
static int focus;
static int keyed;                 /* the keyboard moved in this step: show where */
static int lang;                  /* 0 English, 1 Polski */
static int kbd_pl;                /* Right Alt makes the Polish letters */
static int dye;
static int theme;
static int style;

static char try_text[64];
static char name[USER_DISPLAY_NAME_MAX + 1];
static char login[USER_NAME_MAX + 1];
static int login_mine;            /* typed, not made from the name */
static char pass[USER_PASSWORD_MAX + 1];
static char again[USER_PASSWORD_MAX + 1];
static int problem;               /* why Continue was refused on step 3 */
enum { P_NONE, P_NAME, P_LOGIN, P_SHORT, P_MATCH };

/* the network */
static struct wifi_info wi;
static int net_rows;              /* rows drawn: what the arrows move over */
static int net_sel = -1;          /* the row with the keyboard */
static int net_open = -1;         /* the row opened, with its password */
static char net_ssid[33];
static char net_pw[64];
static int join_go;               /* the desktop's thread asks the driver */
static int joining;
static char net_said[160];

static int start_go;              /* the desktop's thread makes the account */
static int failed;

/* --- hot places, as the last frame drew them ------------------------ */

struct hot {
    int x, y, w, h, act, arg;
};
#define MAX_HOT 48
static struct hot hots[MAX_HOT];
static int nhot;

static void hot(int x, int y, int w, int h, int act, int arg)
{
    if (nhot < MAX_HOT)
        hots[nhot++] = (struct hot){ x, y, w, h, act, arg };
}

/* --- small things ---------------------------------------------------- */

static const char *T(const char *s)
{
    return locale_text(s);
}

static int width(int font, int px, const char *s)
{
    return ui_font_width(font, px, s);
}

static void text(int font, int px, int x, int base, const char *s, uint32_t c)
{
    ui_font_text(font, px, x, base, s, c);
}

static void centred(int font, int px, int cx, int base, const char *s,
                    uint32_t c)
{
    text(font, px, cx - width(font, px, s) / 2, base, s, c);
}

/* dst gets src after what it has, never more than cap bytes in all */
static void cat(char *dst, int cap, const char *src)
{
    int n = (int)strlen(dst);
    while (*src && n < cap - 1)
        dst[n++] = *src++;
    dst[n] = 0;
}

static uint32_t accent(void)
{
    return dye_rgb[dye];
}

/* The accent as the design writes links: lighter, for text on a card */
static uint32_t link_colour(void)
{
    return gfx_mix(0xFFFFFF, accent(), 80);
}

/* s in lines no wider than w, from the baseline 'base' down by lh;
   centred in w, or from x. Measured only, when draw is 0. The number
   of lines. */
static int wrap(int font, int px, int x, int base, int w, int lh,
                const char *s, uint32_t c, int centre, int max, int draw)
{
    char line[192];
    int lines = 0;
    while (*s && lines < max) {
        int fit = 0, at = 0;
        for (;;) {
            int end = at;
            while (s[end] && s[end] != ' ')
                end++;
            if (end >= (int)sizeof(line))
                break;
            memcpy(line, s, (size_t)end);
            line[end] = 0;
            if (fit && width(font, px, line) > w)
                break;
            fit = end;
            if (!s[end])
                break;
            at = end + 1;
        }
        if (!fit)                  /* a word longer than the buffer */
            while (s[fit] && s[fit] != ' ' && fit < (int)sizeof(line) - 1)
                fit++;
        memcpy(line, s, (size_t)fit);
        line[fit] = 0;
        if (draw) {
            int lw = width(font, px, line);
            text(font, px, centre ? x + (w - lw) / 2 : x, base + lines * lh,
                 line, c);
        }
        lines++;
        s += fit;
        while (*s == ' ')
            s++;
    }
    return lines;
}

/* Where the keyboard is, when it has moved: a ring around it, lighter
   than the thread - what it rings is often the thread's own colour */
static void focus_ring(int x, int y, int w, int h, int r)
{
    if (!keyed)
        return;
    gfx_rring16((x - 4) * 16, (y - 4) * 16, (w + 8) * 16, (h + 8) * 16,
                (r + 4) * 16, 32, gfx_mix(0xFFFFFF, accent(), 150), 255);
}

static int focused(int kind, int arg)
{
    return focus == FOCUS(kind, arg);
}

/* A thread of the design's, faint over a ground of one colour: mixed
   with that ground first and laid down whole. A thread is many short
   pieces whose round ends overlap, and drawn see-through each overlap
   would show as a darker bead. Points in sixteenths. */
static void thread(int x0, int y0, int x1, int y1, int x2, int y2, int x3,
                   int y3, int thick, uint32_t c, int a, uint32_t under)
{
    gfx_thread_s(gfx_current(), x0, y0, x1, y1, x2, y2, x3, y3, thick,
                 gfx_mix(c, under, a), 255);
}

/* --- the parts every step has ----------------------------------------- */

/* The three threads of the design (its 1440 x 900), each two curves,
   along the bottom of whatever screen this is */
static const int16_t ground_threads[3][14] = {
    { -40, 820, 300, 720, 520, 900, 820, 760, 1120, 620, 1240, 600, 1500, 650 },
    { -40, 860, 260, 800, 560, 920, 860, 800, 1160, 680, 1260, 680, 1500, 720 },
    { -40, 780, 340, 690, 480, 860, 790, 730, 1100, 600, 1220, 570, 1500, 610 },
};

static void ground(int w, int h)
{
    gfx_fill(0, 0, w, h, C_GROUND, 255);
    const uint32_t col[3] = { accent(), C_TEAL, C_PINK };
    const int alpha[3] = { 115, 77, 64 };
    const int thick[3] = { 48, 32, 32 };
    for (int i = 0; i < 3; i++) {
        const int16_t *p = ground_threads[i];
        int X[7], Y[7];
        for (int k = 0; k < 7; k++) {
            X[k] = (int)((long)p[2 * k] * w * 16 / 1440);
            Y[k] = (int)((long)p[2 * k + 1] * h * 16 / 900);
        }
        thread(X[0], Y[0], X[1], Y[1], X[2], Y[2], X[3], Y[3], thick[i],
               col[i], alpha[i], C_GROUND);
        thread(X[3], Y[3], X[4], Y[4], X[5], Y[5], X[6], Y[6], thick[i],
               col[i], alpha[i], C_GROUND);
    }
}

static void draw_steps(int w)
{
    static const char *const names[S_COUNT] = { "Language", "Network", "You",
                                                "Style", "Ready" };
    int sw = M(WZ_STEP_W), col = sw / S_COUNT, x0 = (w - sw) / 2;
    int y = M(WZ_STEP_Y), d = M(WZ_STEP_DOT), px = M(WZ_STEP_PX);
    for (int i = 1; i < S_COUNT; i++) {
        int a = x0 + col * (i - 1) + col / 2, b = x0 + col * i + col / 2;
        gfx_fill(a, y + d / 2 - 1, b - a, 2, i <= step ? accent() : C_LINE,
                 255);
    }
    for (int i = 0; i < S_COUNT; i++) {
        int cx = x0 + col * i + col / 2;
        gfx_disc16(cx * 16, (y * 16) + d * 8, d * 8,
                   i <= step ? accent() : C_GROUND, 255);
        gfx_circle16(cx * 16, (y * 16) + d * 8, d * 8, 32,
                     i <= step ? accent() : C_RING_OFF, 255);
        uint32_t fg = i == step ? 0xFFFFFF : i < step ? C_SUB : C_FAINT;
        centred(i == step ? UI_BOLD : UI_SANS, px, cx, y + M(WZ_STEP_BASE),
                T(names[i]), fg);
    }
}

/* A step's heading and what is said under it; how much lower than
   planned the step's own things have to start, when that took a second
   line (a longer language, a narrower screen) */
static int heading(int w, int base, int px, const char *title,
                   const char *sub, int sub_base)
{
    centred(UI_BOLD, px, w / 2, base, T(title), C_TEXT);
    if (!sub)
        return 0;
    int sw = big ? 760 : 600;
    int lines = wrap(UI_SANS, M(WZ_SUB_PX), (w - sw) / 2, sub_base, sw,
                     M(WZ_SUB_LINE), T(sub), C_SUB, 1, 2, 1);
    return (lines - 1) * M(WZ_SUB_LINE);
}

/* The buttons along the bottom, centred together */
enum { B_PRIMARY, B_SECOND, B_TEXT };
struct button {
    const char *label;            /* as it is to be shown */
    int kind, act;
};

static void buttons(int w, int h, const struct button *b, int n)
{
    int bh = M(WZ_BTN_H), px = M(WZ_BTN_PX), gap = M(WZ_BTN_GAP);
    int bw[4], total = 0;
    for (int i = 0; i < n; i++) {
        int pad = b[i].kind == B_PRIMARY ? M(WZ_BTN_PAD) : M(WZ_BTN_PAD2);
        if (b[i].kind == B_TEXT)
            pad = pad * 3 / 4;
        bw[i] = width(UI_BOLD, px, b[i].label) + 2 * pad;
        total += bw[i] + (i ? gap : 0);
    }
    int x = (w - total) / 2, y = h - M(WZ_BTN_BOTTOM) - bh;
    int r = big ? 11 : 9;
    for (int i = 0; i < n; i++) {
        int font = UI_SANS;
        uint32_t fg = C_TEXT;
        if (b[i].kind == B_PRIMARY) {
            gfx_rrect(x, y, bw[i], bh, r, accent(), 255);
            font = UI_BOLD;
            fg = 0xFFFFFF;
        } else if (b[i].kind == B_SECOND) {
            gfx_rrect(x, y, bw[i], bh, r, C_BTN, 255);
            gfx_rring16(x * 16, y * 16, bw[i] * 16, bh * 16, r * 16, 16,
                        C_LINE, 255);
        } else {
            fg = C_SUB;
        }
        int tw = width(font, px, b[i].label);
        text(font, px, x + (bw[i] - tw) / 2, ui_font_baseline_in(px, y, bh),
             b[i].label, fg);
        if (focused(K_BTN, b[i].act))
            focus_ring(x, y, bw[i], bh, r);
        hot(x, y, bw[i], bh, b[i].act, 0);
        x += bw[i] + gap;
    }
}

/* A field under its label: the top of the label at y; where the next
   thing can go */
static int field(int x, int y, int w, int fid, const char *label,
                 const char *value, int secret)
{
    int h = M(WZ_FIELD_H), lpx = M(WZ_LABEL_PX), tpx = M(WZ_TEXT_PX);
    int fy = y + M(WZ_LABEL_DY);
    int on = focused(K_FIELD, fid);
    if (label)
        text(UI_SANS, lpx, x, fy - 7, label, C_SUB);
    uint32_t bg = on ? C_FIELD_ON : C_FIELD;
    gfx_rrect(x, fy, w, h, 8, bg, 255);
    gfx_rrect(x, fy + h / 2, w, h - h / 2, 3, bg, 255);
    if (on)
        gfx_fill(x, fy + h - 2, w, 2, accent(), 255);
    else
        gfx_stitch(x + 2, fy + h - 2, w - 4, 2, 4, C_DASH, 255);

    int base = ui_font_baseline_in(tpx, fy, h), end = x + 12;
    if (secret) {
        int n = (int)strlen(value), room = (w - 30) / 10;
        if (n > room)
            n = room;
        for (int i = 0; i < n; i++)
            gfx_disc16((x + 16 + i * 10) * 16, (fy * 16) + h * 8, 3 * 16,
                       C_TEXT, 255);
        end = x + 12 + n * 10;
    } else if (value[0]) {
        const char *v = value;      /* the end of it, when all of it will not fit */
        while (*v && width(UI_SANS, tpx, v) > w - 28) {
            v++;
            while ((*v & 0xC0) == 0x80)
                v++;
        }
        int tw = width(UI_SANS, tpx, v);
        /* the name made from the profile's: typing replaces it */
        if (on && fid == F_LOGIN && !login_mine)
            gfx_rrect(x + 10, fy + 7, tw + 4, h - 14, 3, accent(), 110);
        text(UI_SANS, tpx, x + 12, base, v, C_TEXT);
        end = x + 13 + tw;
    }
    if (on)
        gfx_fill(end, fy + 9, 2, h - 18, C_TEXT, 255);
    hot(x, fy, w, h, A_FIELD, fid);
    return fy + h;
}

/* Choices in a frame, side by side; its width */
static int segment_w(const char *const *labels, int n)
{
    int px = M(WZ_SEG_PX), pad = big ? 14 : 11, w = 6;
    for (int i = 0; i < n; i++)
        w += width(UI_BOLD, px, labels[i]) + 2 * pad;
    return w;
}

static void segment(int x, int y, const char *const *labels, int n, int sel,
                    int act, int kind)
{
    int h = M(WZ_SEG_H), px = M(WZ_SEG_PX), pad = big ? 14 : 11;
    int w = segment_w(labels, n);
    gfx_rrect(x, y, w, h, 9, C_FIELD, 255);
    gfx_rring16(x * 16, y * 16, w * 16, h * 16, 9 * 16, 16, C_LINE, 255);
    if (focused(kind, 0))
        focus_ring(x, y, w, h, 9);
    int bx = x + 3;
    for (int i = 0; i < n; i++) {
        int bw = width(UI_BOLD, px, labels[i]) + 2 * pad;
        int on = i == sel, font = on ? UI_BOLD : UI_SANS;
        if (on) {
            gfx_rrect(bx, y + 3, bw, h - 6, 6, C_SEG_ON, 255);
            gfx_fill(bx + 4, y + h - 6, bw - 8, 2, accent(), 255);
        }
        text(font, px, bx + (bw - width(font, px, labels[i])) / 2,
             ui_font_baseline_in(px, y + 3, h - 6), labels[i],
             on ? 0xFFFFFF : C_SUB);
        hot(bx, y + 3, bw, h - 6, act, i);
        bx += bw;
    }
}

static void card(int x, int y, int w, int h, int r, uint32_t bg,
                 uint32_t line, int thick)
{
    gfx_rrect(x, y, w, h, r, bg, 255);
    gfx_rring16(x * 16, y * 16, w * 16, h * 16, r * 16, thick * 16, line, 255);
}

static void radio(int x, int y, int on)
{
    gfx_knot(x, y, 18, on ? 1 : 0, on ? accent() : C_RING_OFF, 255);
}

/* --- the network, as the drivers have it ------------------------------ */

/* 1 a cable with an address, 0 a cable and no address yet or none
   plugged in, -1 no card for a cable */
static int cable_state(const char **say)
{
    if (!netdev_present()) {
        *say = "Cable: no card for one in this machine";
        return -1;
    }
    /* The machine's own card, not the one in use: with Wi-Fi joined
       and the cable out, the network goes over the radio, and its
       link and address say nothing about a cable */
    if (netdev_primary_link() == 0) {
        *say = "Cable: nothing plugged in";
        return 0;
    }
    if (!netdev_on_primary() || !net_configured()) {
        *say = "Cable: plugged in, waiting for an address";
        return 0;
    }
    *say = "Cable: connected";
    return 1;
}

static int wifi_joined(void)
{
    return wi.link == IWLWIFI_LINK_UP && wi.joined[0];
}

static int bars_of(int rssi)
{
    return rssi >= -60 ? 4 : rssi >= -70 ? 3 : rssi >= -78 ? 2 : 1;
}

static void bars(int x, int bottom, int lit)
{
    for (int k = 0; k < 4; k++) {
        int bh = 4 + 3 * k;
        gfx_rrect(x + k * 5, bottom - bh, 3, bh, 1,
                  k < lit ? C_TEXT : C_LINE, 255);
    }
}

static const char *security_word(int sec)
{
    return sec == WIFI_SEC_WPA2 ? "WPA2" : sec == WIFI_SEC_WPA ? "WPA"
         : sec == WIFI_SEC_WEP ? "WEP" : "open";
}

static void net_close(void)
{
    net_open = -1;
    memset(net_pw, 0, sizeof(net_pw));
    if (focus == FOCUS(K_FIELD, F_NETPW) || focus == FOCUS(K_BTN, A_JOIN))
        focus = FOCUS(K_ROWS, 0);
}

static void net_pick(int i)
{
    if (i < 0 || i >= net_rows)
        return;
    net_sel = i;
    if (net_open == i)
        return;
    memset(net_pw, 0, sizeof(net_pw));
    net_open = i;
    memcpy(net_ssid, wi.net[i].ssid, sizeof(net_ssid));
    net_ssid[sizeof(net_ssid) - 1] = 0;
    net_said[0] = 0;
    joining = 0;
    focus = wi.net[i].security != WIFI_SEC_OPEN && wi.net[i].ssid[0]
                ? FOCUS(K_FIELD, F_NETPW) : FOCUS(K_BTN, A_JOIN);
    printk("[welcome] network %s\n", net_ssid[0] ? net_ssid : "(hidden)");
}

/* --- going from step to step ------------------------------------------ */

static void apply_language(void)
{
    (void)config_set_session("language", lang ? "pl" : "en");
}

static void apply_keyboard(void)
{
    kbdmap_set_polish(kbd_pl);
}

static void go(int s)
{
    if (s < 0 || s >= S_COUNT)
        return;
    step = s;
    keyed = 0;
    problem = P_NONE;
    failed = 0;
    switch (s) {
    case S_LANGUAGE: focus = FOCUS(K_LANG, 0); break;
    case S_NETWORK:  focus = FOCUS(K_BTN, A_NEXT); break;
    case S_YOU:      focus = FOCUS(K_FIELD, F_NAME); break;
    case S_STYLE:    focus = FOCUS(K_STYLE, 0); break;
    default:         focus = FOCUS(K_BTN, A_START); break;
    }
    printk("[welcome] step %d\n", s + 1);
}

/* Why the profile cannot be made as it is, or P_NONE */
static int profile_problem(void)
{
    int n = (int)strlen(name);
    while (n && name[n - 1] == ' ')
        name[--n] = 0;
    if (!n)
        return P_NAME;
    if (!login[0])
        return P_LOGIN;
    int p = (int)strlen(pass);
    if (p && p < USER_PASSWORD_MIN)
        return P_SHORT;
    if (strcmp(pass, again))
        return P_MATCH;
    return P_NONE;
}

static void next(void)
{
    if (step == S_YOU) {
        problem = profile_problem();
        if (problem != P_NONE) {
            focus = problem == P_NAME ? FOCUS(K_FIELD, F_NAME)
                  : problem == P_LOGIN ? FOCUS(K_FIELD, F_LOGIN)
                  : problem == P_SHORT ? FOCUS(K_FIELD, F_PASS)
                                       : FOCUS(K_FIELD, F_AGAIN);
            printk("[welcome] the profile is not ready (%d)\n", problem);
            return;
        }
    }
    if (step == S_READY)
        start_go = 1;
    else
        go(step + 1);
}

static void act(int a, int arg)
{
    switch (a) {
    case A_LANG:
        lang = arg;
        apply_language();
        focus = FOCUS(K_LANG, 0);
        break;
    case A_KBD:
        kbd_pl = arg;
        apply_keyboard();
        focus = FOCUS(K_KBD, 0);
        break;
    case A_FIELD:
        focus = FOCUS(K_FIELD, arg);
        break;
    case A_BACK:
        go(step - 1);
        break;
    case A_SKIP:
        net_close();
        go(S_YOU);
        break;
    case A_NEXT:
    case A_START:
        next();
        break;
    case A_ROW:
        net_pick(arg);
        break;
    case A_JOIN:
        if (net_open >= 0 && net_ssid[0])
            join_go = 1;
        break;
    case A_SCAN:
        (void)iwlwifi_scan_start();
        break;
    case A_DYE:
        dye = arg;
        focus = FOCUS(K_DYE, 0);
        break;
    case A_THEME:
        theme = arg;
        focus = FOCUS(K_THEME, 0);
        break;
    case A_STYLE:
        style = arg;
        focus = FOCUS(K_STYLE, 0);
        break;
    case A_CHANGE:
        go(arg);
        break;
    }
}

/* --- step 1: the language and the keyboard ---------------------------- */

static void draw_language(int w)
{
    int lg = M(WZ_LOGO), ly = M(WZ_LOGO_Y), lx = (w - lg) / 2;
    gfx_rrect(lx, ly, lg, lg, lg * 22 / 84, accent(), 255);
    int md = lg * 2 / 3;
    mark_draw(gfx_current(), lx + (lg - md) / 2, ly + (lg - md) / 2, md,
              0xFFFFFF, 255);
    int drop = heading(w, M(WZ_HERO_BASE), M(WZ_HERO_PX),
                       "Welcome to ThreadOS",
                       "A few choices and your computer is yours. Each one can be changed later in Settings.",
                       M(WZ_HERO_SUB));

    int cw = M(WZ_COL), x0 = (w - cw) / 2, y = M(WZ_HERO_TOP) + drop;
    int gap = big ? 16 : 12, lw = (cw - gap) / 2, lh = M(WZ_LANG_H);
    /* each language in itself, whichever is chosen */
    static const char *const lname[2] = { "English", "Polski" };
    static const char *const sample[2] = { "Settings, Files, Shut down",
                                           "Ustawienia, Pliki, Wyłącz" };
    for (int i = 0; i < 2; i++) {
        int x = x0 + i * (lw + gap), on = lang == i;
        card(x, y, lw, lh, 14, on ? C_CARD_ON : C_CARD,
             on ? accent() : C_CARD_LINE, 2);
        radio(x + 20, y + (lh - 18) / 2, on);
        int npx = big ? 18 : 15, spx = big ? 13 : 12;
        int nb = y + lh / 2 - (big ? 2 : 1);
        text(UI_BOLD, npx, x + 52, nb, lname[i], C_TEXT);
        text(UI_SANS, spx, x + 52, nb + spx + 5, sample[i], C_QUIET);
        if (on && focused(K_LANG, 0))
            focus_ring(x, y, lw, lh, 14);
        hot(x, y, lw, lh, A_LANG, i);
    }

    y += lh + M(WZ_GAP);
    int kh = M(WZ_KBD_H);
    card(x0, y, cw, kh, 14, C_CARD, C_CARD_LINE, 1);
    const char *kl[2] = { "US", T("Polish (programmer's)") };
    int sw = segment_w(kl, 2), sx = x0 + cw - 16 - sw;
    int tpx = big ? 14 : 13, spx = big ? 12 : 11;
    text(UI_BOLD, tpx, x0 + 20, y + kh / 2 - 3, T("Keyboard"), C_TEXT);
    text(UI_SANS, spx, x0 + 20, y + kh / 2 + spx + 2,
         T(kbd_pl ? "Right Alt makes the Polish letters"
                  : "The keys as printed, and nothing on Right Alt"),
         C_QUIET);
    segment(sx, y + (kh - M(WZ_SEG_H)) / 2, kl, 2, kbd_pl, A_KBD, K_KBD);

    y += kh + M(WZ_GAP);
    field(x0, y, cw, F_TRY, T("Try it here"), try_text, 0);
}

/* --- step 2: a network ------------------------------------------------ */

static void draw_network(int w)
{
    int drop = heading(w, M(WZ_H1_BASE), M(WZ_H1_PX), "Connect to a network",
                       "For the clock, updates and Weft. Everything else works without one.",
                       M(WZ_SUB_BASE));
    iwlwifi_info_fill(&wi);

    /* What the driver said about the join asked for */
    if (joining && net_open >= 0) {
        if (wifi_joined() && !strcmp(wi.joined, net_ssid)) {
            joining = 0;
            printk("[welcome] joined %s\n", net_ssid);
            net_close();
        } else if (wi.link == IWLWIFI_LINK_DOWN && wi.join_error[0]) {
            joining = 0;
            memcpy(net_said, wi.join_error, sizeof(net_said));
            net_said[sizeof(net_said) - 1] = 0;
            printk("[welcome] not joined: %s\n", net_said);
        }
    }

    int nw = M(WZ_NET_W), x = (w - nw) / 2, y = M(WZ_TOP) + drop;
    int ch = M(WZ_NET_CABLE), hh = M(WZ_NET_HEAD), rh = M(WZ_NET_ROW);
    int n = wi.found < 0 ? 0 : wi.found;
    if (n > WIFI_INFO_NETS)
        n = WIFI_INFO_NETS;
    if (n > M(WZ_NET_ROWS))
        n = M(WZ_NET_ROWS);
    /* a card's own list, or what 'wifi test' recorded (which a
       machine with no card can still be shown) */
    if (!wi.ready && !wi.recorded)
        n = 0;
    net_rows = n;
    if (net_open >= n)
        net_close();
    if (net_sel >= n)
        net_sel = n - 1;

    int body = n ? n * rh : rh;
    int open_h = net_open >= 0 ? M(WZ_NET_OPEN) : 0;
    int said_h = net_open >= 0 && (joining || net_said[0]) ? 22 : 0;
    int total = ch + hh + body + open_h + said_h + 8;
    card(x, y, nw, total, 16, C_CARD, C_CARD_LINE, 1);

    /* the cable */
    const char *say;
    int cs = cable_state(&say);
    int tpx = M(WZ_ROW_PX);
    int cy = y + ch / 2;
    card(x + 18, cy - 5, 20, 11, 2, C_CARD, C_FAINT, 2);
    gfx_fill(x + 22, cy - 9, 2, 4, C_FAINT, 255);
    gfx_fill(x + 32, cy - 9, 2, 4, C_FAINT, 255);
    text(UI_SANS, tpx, x + 50, ui_font_baseline_in(tpx, y, ch), T(say),
         cs > 0 ? C_TEXT : C_QUIET);
    gfx_knot(x + nw - 30, cy - 4, 8, cs > 0 ? 2 : 0,
             cs > 0 ? C_GOOD : C_RING_OFF, 255);
    gfx_stitch(x + 1, y + ch, nw - 2, 1, 3, C_LINE, 255);

    /* the Wi-Fi card, and how its search goes */
    int hy = y + ch, hpx = big ? 12 : 11;
    int hb = ui_font_baseline_in(hpx, hy, hh);
    char head[64] = "";
    cat(head, sizeof(head), "Wi-Fi");
    if (wi.present && wi.card[0]) {
        cat(head, sizeof(head), " · ");
        cat(head, sizeof(head), wi.card);
    } else if (wi.recorded) {
        cat(head, sizeof(head), " · ");
        cat(head, sizeof(head), T("recorded networks"));
    }
    text(UI_BOLD, hpx, x + 18, hb, head, C_QUIET);
    if (wi.ready && wi.scanning) {
        const char *l = T("Looking");
        int lw = width(UI_SANS, hpx, l);
        text(UI_SANS, hpx, x + nw - 18 - lw, hb, l, C_DIM);
        gfx_circle16((x + nw - 30 - lw) * 16, (hb - 4) * 16, 6 * 16, 32,
                     C_LINE, 255);
        gfx_circle16((x + nw - 30 - lw) * 16, (hb - 4) * 16, 6 * 16, 32,
                     accent(), 140);
    } else if (wi.ready) {
        const char *l = T("Search again");
        int lw = width(UI_SANS, hpx, l);
        text(UI_SANS, hpx, x + nw - 18 - lw, hb, l, link_colour());
        hot(x + nw - 24 - lw, hy, lw + 12, hh, A_SCAN, 0);
    }

    int ry = hy + hh;
    if (!n) {
        const char *why = !wi.present && !wi.recorded
                        ? "No Wi-Fi card in this machine"
                        : !wi.ready ? (wi.error[0] ? wi.error : wi.state)
                        : wi.found < 0 ? "Looking for networks..."
                                       : "No networks nearby";
        text(UI_SANS, tpx, x + 18, ui_font_baseline_in(tpx, ry, rh),
             T(why), C_DIM);
        return;
    }
    for (int i = 0; i < n; i++) {
        const struct wifi_net *e = &wi.net[i];
        int rx = x + 8, rw = nw - 16;
        int is_open = net_open == i;
        int joined = wifi_joined() && e->ssid[0] && !strcmp(wi.joined, e->ssid);
        if (is_open)
            gfx_rrect(rx, ry, rw, rh + open_h + said_h, 10, C_FIELD, 255);
        else if (focused(K_ROWS, 0) && net_sel == i)
            gfx_rrect(rx, ry, rw, rh, 10, C_CARD_ON, 255);
        if (focused(K_ROWS, 0) && net_sel == i)
            focus_ring(rx, ry, rw, rh, 10);
        int mid = ry + rh / 2;
        if (joined)
            gfx_disc16((rx + 13) * 16, mid * 16, 3 * 16, C_GOOD, 255);
        bars(rx + 24, mid + 7, bars_of(e->rssi));
        int base = ui_font_baseline_in(tpx, ry, rh);
        const char *sec = T(security_word(e->security));
        int spx = big ? 12 : 11, secw = width(UI_SANS, spx, sec);
        text(UI_SANS, spx, rx + rw - 10 - secw, base, sec, C_DIM);
        int right = rx + rw - 10 - secw - 12;
        if (joined || (joining && is_open)) {
            const char *tag = T(joined ? "Connected" : "Joining...");
            int tgw = width(UI_BOLD, spx, tag);
            text(UI_BOLD, spx, right - tgw, base, tag,
                 joined ? C_GOOD_TEXT : link_colour());
            right -= tgw + 12;
        }
        int nx = rx + 54;
        if (e->ssid[0]) {
            char shown[40];
            int k = 0;
            while (e->ssid[k] && k < 32) {
                shown[k] = e->ssid[k];
                k++;
            }
            shown[k] = 0;
            while (k > 0 && width(joined ? UI_BOLD : UI_SANS, tpx, shown) >
                                right - nx)
                shown[--k] = 0;
            text(joined ? UI_BOLD : UI_SANS, tpx, nx, base, shown, C_TEXT);
        } else {
            text(UI_SANS, tpx, nx, base, T("Hidden network"), C_DIM);
        }
        hot(rx, ry, rw, rh, A_ROW, i);
        ry += rh;

        if (!is_open)
            continue;
        /* its password, under it */
        int oy = ry, oh = open_h, jpx = big ? 14 : 13;
        int jh = M(WZ_JOIN_H), jy = oy + oh - jh - 12;
        const char *join = T("Join");
        int jw = width(UI_BOLD, jpx, join) + 36;
        int jx = rx + rw - 10 - jw;
        if (!e->ssid[0]) {
            wrap(UI_SANS, M(WZ_NOTE_PX), nx, oy + 22, rw - 64, 17,
                 T("This network does not say its name; it cannot be joined by name yet."),
                 C_DIM, 0, 2, 1);
        } else {
            if (e->security == WIFI_SEC_OPEN) {
                wrap(UI_SANS, M(WZ_NOTE_PX), nx, oy + 22, jx - nx - 12, 17,
                     T("An open network: anyone nearby can see what goes over it."),
                     C_DIM, 0, 2, 1);
            } else {
                char label[80] = "";
                cat(label, sizeof(label), T("Password for"));
                cat(label, sizeof(label), " ");
                cat(label, sizeof(label), net_ssid);
                field(nx, oy + oh - jh - 12 - M(WZ_LABEL_DY) -
                          (M(WZ_FIELD_H) - jh), jx - nx - 12, F_NETPW,
                      label, net_pw, 1);
            }
            int on = !joining;
            gfx_rrect(jx, jy, jw, jh, 9, on ? accent() : C_BTN, 255);
            text(UI_BOLD, jpx, jx + 18, ui_font_baseline_in(jpx, jy, jh),
                 join, on ? 0xFFFFFF : C_DIM);
            if (focused(K_BTN, A_JOIN))
                focus_ring(jx, jy, jw, jh, 9);
            hot(jx, jy, jw, jh, A_JOIN, 0);
        }
        ry += oh;
        if (said_h) {
            int sp = M(WZ_NOTE_PX);
            char line[200] = "";
            if (joining) {
                cat(line, sizeof(line), T("Joining..."));
            } else {
                cat(line, sizeof(line), T("Not joined:"));
                cat(line, sizeof(line), " ");
                cat(line, sizeof(line), net_said);
            }
            while (strlen(line) > 4 && width(UI_SANS, sp, line) > rw - 64)
                line[strlen(line) - 1] = 0;
            text(UI_SANS, sp, nx, ry + 14, line,
                 joining ? link_colour() : C_DANGER_TEXT);
            ry += said_h;
        }
    }
}

/* --- step 3: the profile ---------------------------------------------- */

static void draw_preview(int x, int y, int pw, int ph)
{
    int light = theme == 1;
    if (theme == 2) {                /* the sun's, as it is now */
        struct rtc_time now;
        rtc_read(&now);
        light = now.hour >= 7 && now.hour < 19;
    }
    uint32_t bg = light ? 0xE6E1D6 : C_GROUND, line = light ? 0xD3CCBE : C_LINE;
    uint32_t fg = light ? 0x1D1C1A : C_TEXT, dim = light ? 0x6B675F : C_QUIET;
    uint32_t fld = light ? 0xFAF8F4 : C_FIELD;
    card(x, y, pw, ph, 16, bg, line, 1);
    /* two threads across it, inside its edges */
    int X0 = (x + 3) * 16, X1 = (x + pw - 3) * 16;
#define PX(v) ((x * 16) + (v) * pw * 16 / 400)
#define PY(v) ((y * 16) + (v) * ph * 16 / 420)
    thread(X0, PY(300), PX(80), PY(250), PX(140), PY(340),
                 PX(220), PY(280), 48, accent(), 204, bg);
    thread(PX(220), PY(280), PX(300), PY(220), PX(340),
                 PY(220), X1, PY(240), 48, accent(), 204, bg);
    thread(X0, PY(330), PX(90), PY(290), PX(150), PY(360),
                 PX(230), PY(310), 24, C_PINK, 115, bg);
    thread(PX(230), PY(310), PX(310), PY(260), PX(340),
                 PY(260), X1, PY(270), 24, C_PINK, 115, bg);
#undef PX
#undef PY
    int cx = x + pw / 2;
    char date[24];
    desktop_date_short(date);
    struct rtc_time now;
    rtc_read(&now);
    char clock[6] = { (char)('0' + now.hour / 10), (char)('0' + now.hour % 10),
                      ':', (char)('0' + now.min / 10),
                      (char)('0' + now.min % 10), 0 };
    int dpx = big ? 13 : 11, cpx = big ? 56 : 34;
    centred(UI_SANS, dpx, cx, y + (big ? 57 : 36), date, dim);
    centred(UI_BOLD, cpx, cx, y + (big ? 57 : 36) + cpx + 4, clock, fg);

    int av = big ? 64 : 44, ay = y + ph - (big ? 40 : 24) - 36 - 12 - 20 - av;
    gfx_circle16(cx * 16, ay * 16 + av * 8, av * 8, 48, accent(), 255);
    gfx_disc16(cx * 16, ay * 16 + av * 8, av * 8 - 6 * 16, accent(), 255);
    char initial[2] = { name[0] ? name[0] : '?', 0 };
    if (initial[0] >= 'a' && initial[0] <= 'z')
        initial[0] = (char)(initial[0] - 'a' + 'A');
    int ipx = big ? 22 : 16;
    centred(UI_BOLD, ipx, cx, ui_font_baseline_in(ipx, ay, av), initial,
            0xFFFFFF);
    int npx = big ? 16 : 13;
    centred(UI_BOLD, npx, cx, ay + av + 12 + npx, name[0] ? name : "", fg);
    int fw = big ? 220 : 160, fh = big ? 36 : 30;
    int fx = cx - fw / 2, fy2 = ay + av + 12 + 20 + 12;
    gfx_rrect(fx, fy2, fw, fh, 8, fld, 255);
    gfx_fill(fx, fy2 + fh - 2, fw, 2, accent(), 255);
    int ppx = big ? 13 : 11;
    text(UI_SANS, ppx, fx + 12, ui_font_baseline_in(ppx, fy2, fh),
         T(pass[0] ? "Password" : "Signs in by itself"), dim);
}

static void draw_you(int w)
{
    int drop = heading(w, M(WZ_H1_BASE), M(WZ_H1_PX), "Make it yours",
                       "A profile keeps your files, settings and colour apart from anyone else's on this computer.",
                       M(WZ_SUB_BASE));
    int fw = M(WZ_FORM_W), pw = M(WZ_PREVIEW_W), gap = M(WZ_FORM_GAP);
    int x = (w - (fw + gap + pw)) / 2, y = M(WZ_TOP) + drop;
    int half = (fw - 14) / 2;

    int y2 = field(x, y, half, F_NAME, T("Profile name"), name, 0);
    field(x + half + 14, y, half, F_LOGIN, T("Login name"), login, 0);
    y = y2 + M(WZ_FIELD_GAP);
    y2 = field(x, y, half, F_PASS, T("Password (you can leave it empty)"),
               pass, 1);
    field(x + half + 14, y, half, F_AGAIN, T("Once more"), again, 1);
    y = y2 + M(WZ_FIELD_GAP);

    /* how the passwords stand, or why Continue was refused */
    const char *say;
    uint32_t c;
    if (problem != P_NONE) {
        say = problem == P_NAME ? "Give the profile a name."
            : problem == P_LOGIN ? "A login name is letters, digits, - and _."
            : problem == P_SHORT ? "A password has at least 6 characters, or none at all."
                                 : "The two passwords do not match.";
        c = C_DANGER_TEXT;
    } else if (!pass[0] && !again[0]) {
        say = "No password: ThreadOS signs you in by itself.";
        c = C_QUIET;
    } else if (!again[0]) {
        say = "Type the password once more.";
        c = C_QUIET;
    } else if (!strcmp(pass, again)) {
        say = "The two match";
        c = C_GOOD_TEXT;
    } else {
        say = "The two do not match";
        c = C_DANGER_TEXT;
    }
    int spx = M(WZ_NOTE_PX);
    gfx_disc16((x + 3) * 16, (y + 8) * 16, 3 * 16,
               c == C_GOOD_TEXT ? C_GOOD : c == C_DANGER_TEXT ? C_DANGER
                                                              : C_RING_OFF,
               255);
    text(UI_SANS, spx, x + 14, y + 12, T(say), c);
    y += big ? 30 : 24;
    gfx_stitch(x, y, fw, 1, 3, C_LINE, 255);
    y += big ? 16 : 12;

    /* the thread */
    int hpx = big ? 14 : 13;
    text(UI_BOLD, hpx, x, y + hpx, T("Your thread"), C_TEXT);
    y += hpx + (big ? 12 : 9);
    int d = M(WZ_DYE), slot = fw / 6, lpx = big ? 12 : 11;
    for (int i = 0; i < 6; i++) {
        int cx = x + slot * i + d / 2 + 2, on = dye == i;
        gfx_disc16(cx * 16, y * 16 + d * 8, d * 8 - 6 * 16, dye_rgb[i], 255);
        if (on)
            gfx_circle16(cx * 16, y * 16 + d * 8, d * 8, 48, 0xFFFFFF, 255);
        const char *dn = T(dye_name[i]);
        centred(on ? UI_BOLD : UI_SANS, lpx, cx, y + d + 6 + lpx, dn,
                on ? 0xFFFFFF : C_QUIET);
        if (on && focused(K_DYE, 0))
            focus_ring(cx - d / 2, y, d, d, d / 2);
        hot(cx - slot / 2 + 2, y, slot - 4, d + 8 + lpx, A_DYE, i);
    }
    y += d + 8 + lpx + (big ? 18 : 12);

    /* the light */
    const char *tl[3] = { T(theme_name[0]), T(theme_name[1]),
                          T(theme_name[2]) };
    int sh = M(WZ_SEG_H), sw = segment_w(tl, 3);
    text(UI_BOLD, hpx, x, ui_font_baseline_in(hpx, y, sh), T("The light"),
         C_TEXT);
    segment(x + fw - sw, y, tl, 3, theme, A_THEME, K_THEME);

    draw_preview(x + fw + gap, M(WZ_TOP) + drop, pw, M(WZ_PREVIEW_H));
}

/* --- step 4: the desktop's style -------------------------------------- */

/* What each style looks like, small: a box of the design's 372 x 220 */
static void style_shot(int s, int x, int y, int w, int h)
{
#define SX(v) (x + (v) * w / 372)
#define SY(v) (y + (v) * h / 220)
#define SW(v) ((v) * w / 372)
#define SH(v) ((v) * h / 220)
    if (s == 0) {
        gfx_rrect_grad(x, y, w, h, 8, 0x3B2A9A, 0xA33C78, 255);
        gfx_fill(x + 4, y, w - 8, SH(14), 0x1A1A20, 170);
        gfx_rrect(SX(8), y + (SH(14) - 6) / 2, 6, 6, 1, 0xF5F5F7, 255);
        int wx = SX(60), wy = SY(34), ww = SW(250), wh = SH(136);
        gfx_shadow(wx, wy, ww, wh, 7, 10, 110, 4);
        gfx_rrect(wx, wy, ww, wh, 7, 0x29292E, 255);
        gfx_rrect(wx, wy, ww, SH(16) + 7, 7, 0x34343B, 255);
        gfx_fill(wx, wy + SH(16), ww, 7, 0x29292E, 255);
        static const uint32_t lights[3] = { 0xFF5F57, 0xFEBC2E, 0x28C840 };
        for (int i = 0; i < 3; i++)
            gfx_disc16((wx + 9 + i * 9) * 16, (wy * 16) + SH(16) * 8, 3 * 16,
                       lights[i], 255);
        static const uint32_t tiles[5] = { 0x0A84FF, 0x30D158, 0xFF9F0A,
                                           0x8E8E93, 0xFF2D55 };
        int t = SW(18) < 10 ? 10 : SW(18), g = 5;
        int dw = 5 * t + 4 * g + 10, dx = x + (w - dw) / 2;
        int dy = y + h - SH(8) - t - 10;
        gfx_rrect(dx, dy, dw, t + 10, 8, 0xFFFFFF, 46);
        for (int i = 0; i < 5; i++)
            gfx_rrect(dx + 5 + i * (t + g), dy + 5, t, t, 4, tiles[i], 255);
    } else if (s == 1) {
        gfx_rrect_grad(x, y, w, h, 8, 0x10325A, 0x3A7CC0, 255);
        int wx = SX(60), wy = SY(24), ww = SW(260), wh = SH(140);
        gfx_shadow(wx, wy, ww, wh, 6, 10, 110, 4);
        gfx_rrect(wx, wy, ww, wh, 6, 0x2B2B2F, 255);
        gfx_fill(wx, wy, ww, SH(16), 0x34343B, 255);
        int bw = SW(18), bh = SH(16);
        gfx_fill(wx + ww - bw, wy, bw, bh, 0xC42B1C, 255);
        gfx_fill(wx + ww - 2 * bw + bw / 2 - 3, wy + bh / 2, 7, 1, 0xDDDDDD, 255);
        gfx_fill(wx + ww - 3 * bw + bw / 2 - 3, wy + bh / 2, 7, 1, 0xDDDDDD, 255);
        int th = SH(24) < 16 ? 16 : SH(24);
        gfx_fill(x + 2, y + h - th, w - 4, th, 0x202024, 235);
        static const uint32_t tiles[4] = { 0x4CC2FF, 0x8E8E93, 0xFFB900,
                                           0x0A84FF };
        int t = th - 10, tx = x + (w - (4 * t + 3 * 6)) / 2;
        for (int i = 0; i < 4; i++)
            gfx_rrect(tx + i * (t + 6), y + h - th + 5, t, t, 3, tiles[i], 255);
        gfx_rrect(x + w - 38, y + h - th / 2 - 2, 30, 4, 2, 0xCCCCCC, 255);
    } else {
        gfx_rrect(x, y, w, h, 8, C_GROUND, 255);
        thread((x + 2) * 16, SY(150) * 16, SX(80) * 16,
                     SY(120) * 16, SX(140) * 16, SY(190) * 16, SX(220) * 16,
                     SY(140) * 16, 32, accent(), 204, C_GROUND);
        thread(SX(220) * 16, SY(140) * 16, SX(300) * 16,
                     SY(90) * 16, SX(330) * 16, SY(90) * 16, (x + w - 2) * 16,
                     SY(110) * 16, 32, accent(), 204, C_GROUND);
        thread((x + 2) * 16, SY(165) * 16, SX(70) * 16,
                     SY(140) * 16, SX(150) * 16, SY(200) * 16, (x + w - 2) * 16,
                     SY(130) * 16, 24, C_PINK, 153, C_GROUND);
        int wx = SX(60), wy = SY(22), ww = SW(250), wh = SH(136);
        gfx_shadow(wx, wy, ww, wh, 7, 10, 115, 4);
        card(wx, wy, ww, wh, 7, 0x1A1C23, C_LINE, 1);
        gfx_fill(wx + 3, wy, ww - 6, 2, accent(), 255);
        gfx_fill(wx + 1, wy + 2, ww - 2, SH(15), 0x21242C, 255);
        int cw = 26, cx = wx + ww - cw - 5, cy = wy + 2 + (SH(15) - 9) / 2;
        gfx_rrect(cx, cy, cw, 9, 4, 0xFFFFFF, 18);
        for (int i = 0; i < 3; i++)
            gfx_circle16((cx + 5 + i * 8) * 16, cy * 16 + 72, 40, 16,
                         i == 2 ? 0xFF6B6F : C_SUB, 255);
        int pw = SW(92), py = y + h - SH(34) - 16;
        card(x + (w - pw) / 2, py, pw, 16, 8, 0x181A20, C_LINE, 1);
        gfx_disc16((x + (w - pw) / 2 + 9) * 16, (py + 8) * 16, 48, C_PINK, 255);
        gfx_fill(x + (w - pw) / 2 + 16, py + 7, pw - 24, 2, C_PINK, 255);
        int lh = SH(22) < 16 ? 16 : SH(22), ly = y + h - SH(7) - lh;
        card(x + 8, ly, w - 16, lh, 6, 0x181A20, C_LINE, 1);
        int t = lh - 8;
        gfx_rrect(x + 13, ly + 4, t, t, 4, accent(), 255);
        static const uint32_t tiles[4] = { 0x4A6BE0, 0x1FA3A3, 0xB23D8C,
                                           0xC77F0A };
        int tx = x + (w - (4 * (t - 2) + 3 * 4)) / 2;
        for (int i = 0; i < 4; i++)
            gfx_rrect(tx + i * (t + 2), ly + 5, t - 2, t - 2, 3, tiles[i], 255);
        gfx_fill(tx, ly + lh - 3, t - 2, 2, accent(), 255);
        gfx_rrect(x + w - 40, ly + lh / 2 - 2, 22, 4, 2, C_QUIET, 255);
    }
#undef SX
#undef SY
#undef SW
#undef SH
}

static const char *const style_points[3][3] = {
    { "A menu bar along the top, a dock below",
      "Window buttons as coloured lights on the left",
      "Glass that lets the wallpaper through" },
    { "Start, programs and windows along the bottom",
      "Minimise, maximise and close on the right",
      "Tray and clock in the bottom corner" },
    { "Opaque cloth, a coloured thread marks focus",
      "The loom along the bottom, the shuttle above it",
      "Fast on any machine: nothing is blurred" },
};

static void draw_style(int w)
{
    int drop = heading(w, M(WZ_H1_BASE), M(WZ_H1_PX),
                       "How should your desktop work?",
                       "Three styles, the same programs and files. Only the frame around them changes, and you can switch any time in Settings.",
                       M(WZ_SUB_BASE));
    int cw = M(WZ_CARD_W), gap = M(WZ_CARD_GAP);
    int x0 = (w - (3 * cw + 2 * gap)) / 2, y = M(WZ_TOP) + drop;
    int pad = big ? 14 : 10, shot = M(WZ_SHOT_H);
    int ppx = M(WZ_POINT_PX), pl = M(WZ_POINT_LINE);
    int npx = big ? 19 : 15, tpx = big ? 11 : 10;

    /* the cards as tall as the tallest */
    int lines = 0;
    for (int s = 0; s < 3; s++) {
        int n = 0;
        for (int k = 0; k < 3; k++)
            n += wrap(UI_SANS, ppx, 0, 0, cw - 2 * pad - 14, pl,
                      T(style_points[s][k]), 0, 0, 3, 0);
        if (n > lines)
            lines = n;
    }
    int ch = pad + shot + (big ? 16 : 10) + 24 + (big ? 12 : 8) +
             lines * pl + (big ? 18 : 12);

    for (int s = 0; s < 3; s++) {
        int x = x0 + s * (cw + gap), on = style == s;
        card(x, y, cw, ch, 16, on ? C_CARD_ON : C_CARD,
             on ? accent() : C_CARD_LINE, 2);
        style_shot(s, x + pad, y + pad, cw - 2 * pad, shot);
        int ry = y + pad + shot + (big ? 16 : 10);
        radio(x + pad, ry + 3, on);
        text(UI_BOLD, npx, x + pad + 28, ry + 3 + 9 + npx * 36 / 100,
             T(style_name[s]), C_TEXT);
        const char *tag = s == 2 ? "ThreadOS" : T("Familiar");
        int tgw = width(UI_BOLD, tpx, tag) + 16;
        int tgx = x + cw - pad - tgw;
        gfx_rrect(tgx, ry + 1, tgw, 22, 11, s == 2 ? accent() : C_BTN, 255);
        text(UI_BOLD, tpx, tgx + 8, ui_font_baseline_in(tpx, ry + 1, 22), tag,
             s == 2 ? 0xFFFFFF : C_QUIET);
        int py = ry + 24 + (big ? 12 : 8) + ppx;
        for (int k = 0; k < 3; k++) {
            gfx_disc16((x + pad + 4) * 16, (py - ppx * 35 / 100) * 16, 40,
                       C_SUB, 255);
            py += pl * wrap(UI_SANS, ppx, x + pad + 14, py,
                            cw - 2 * pad - 14, pl, T(style_points[s][k]),
                            C_SUB, 0, 3, 1);
        }
        if (on && focused(K_STYLE, 0))
            focus_ring(x, y, cw, ch, 16);
        hot(x, y, cw, ch, A_STYLE, s);
    }
}

/* --- step 5: what was chosen ------------------------------------------ */

static void summary_value(int row, char *out, int cap)
{
    out[0] = 0;
    switch (row) {
    case 0:
        cat(out, cap, lang ? "Polski" : "English");
        cat(out, cap, " · ");
        cat(out, cap, kbd_pl ? T("Polish (programmer's)") : "US");
        break;
    case 1: {
        const char *say;
        if (wifi_joined())
            cat(out, cap, wi.joined);
        else if (cable_state(&say) > 0)
            cat(out, cap, T("Cable"));
        else
            cat(out, cap, T("Not connected"));
        break;
    }
    case 2:
        cat(out, cap, name);
        cat(out, cap, " (");
        cat(out, cap, login);
        cat(out, cap, "), ");
        cat(out, cap, T(pass[0] ? "with a password" : "no password"));
        break;
    case 3:
        cat(out, cap, T(dye_name[dye]));
        cat(out, cap, " · ");
        cat(out, cap, T(theme_name[theme]));
        break;
    default:
        cat(out, cap, T(style_name[style]));
        break;
    }
}

static void draw_ready(int w, int h)
{
    int av = M(WZ_AVATAR), ay = M(WZ_AVATAR_Y), cx = w / 2;
    gfx_circle16(cx * 16, ay * 16 + av * 8, av * 8, 48, accent(), 255);
    gfx_disc16(cx * 16, ay * 16 + av * 8, av * 8 - 7 * 16, accent(), 255);
    char initial[2] = { name[0] ? name[0] : '?', 0 };
    if (initial[0] >= 'a' && initial[0] <= 'z')
        initial[0] = (char)(initial[0] - 'a' + 'A');
    int ipx = big ? 26 : 18;
    centred(UI_BOLD, ipx, cx, ui_font_baseline_in(ipx, ay, av), initial,
            0xFFFFFF);

    /* "All set," translated, and the name after it as it was typed */
    char hello[80] = "";
    cat(hello, sizeof(hello), T("All set,"));
    cat(hello, sizeof(hello), " ");
    cat(hello, sizeof(hello), name);
    centred(UI_BOLD, M(WZ_H1_PX), cx, M(WZ_DONE_BASE), hello, C_TEXT);
    centred(UI_SANS, M(WZ_SUB_PX), cx, M(WZ_DONE_SUB),
            T("Here is what you chose. Everything can be changed later in Settings."),
            C_SUB);

    int sw = M(WZ_SUM_W), kw = M(WZ_KNOW_W), kg = M(WZ_KNOW_GAP);
    int x = (w - (sw + kg + kw)) / 2, y = M(WZ_DONE_TOP);
    int rh = M(WZ_SUM_ROW), pad = M(WZ_SUM_PAD);
    int sh = 2 * pad + 5 * rh;
    card(x, y, sw, sh, 16, C_CARD, C_CARD_LINE, 1);
    gfx_fill(x + 24, y + pad + rh / 2, 2, 4 * rh, accent(), 255);
    static const char *const what[5] = { "Language and keyboard", "Network",
                                         "Profile", "Thread and light",
                                         "Desktop style" };
    static const int target[5] = { S_LANGUAGE, S_NETWORK, S_YOU, S_YOU,
                                   S_STYLE };
    int wpx = big ? 12 : 11, vpx = M(WZ_SUM_PX), cpx = big ? 13 : 12;
    const char *change = T("Change");
    int chw = width(UI_SANS, cpx, change);
    for (int i = 0; i < 5; i++) {
        int ry = y + pad + i * rh, mid = ry + rh / 2;
        gfx_disc16((x + 25) * 16, mid * 16, 6 * 16, C_CARD, 255);
        gfx_disc16((x + 25) * 16, mid * 16, 4 * 16, accent(), 255);
        text(UI_SANS, wpx, x + 44, mid - 3, T(what[i]), C_DIM);
        char v[96];
        summary_value(i, v, sizeof(v));
        int room = sw - 44 - 22 - chw - 16;
        int n = (int)strlen(v);
        while (n > 4 && width(UI_BOLD, vpx, v) > room)
            v[--n] = 0;
        text(UI_BOLD, vpx, x + 44, mid + vpx + 1, v, C_TEXT);
        int lx = x + sw - 22 - chw;
        text(UI_SANS, cpx, lx, mid + cpx / 3, change, link_colour());
        if (focused(K_CHANGE, i))
            focus_ring(lx - 4, mid - cpx, chw + 8, cpx + 8, 4);
        hot(lx - 8, ry + 4, chw + 16, rh - 8, A_CHANGE, target[i]);
    }

    /* good to know */
    static const char *const know[3][2] = {
        { "Camera and microphone always show.",
          "While either is on, the desktop says so, and no program can hide it." },
        { "Updates are signed.",
          "ThreadOS checks the signature before it installs anything." },
        { "", "" },
    };
    static const char *const start_from[3][2] = {
        { "Everything starts from the dock.",
          "Programs along the bottom; menus in the bar at the top." },
        { "Everything starts from Start.",
          "The button at the left of the taskbar." },
        { "Everything starts from the spool.",
          "The button at the left of the loom." },
    };
    int kx = x + sw + kg, ky = y, bpx = big ? 13 : 12;
    int lh = big ? 20 : 17, tw2 = kw - 2 * 16 - 30;
    for (int i = 0; i < 3; i++) {
        const char *title = i < 2 ? know[i][0] : start_from[style][0];
        const char *body = i < 2 ? know[i][1] : start_from[style][1];
        int tl = wrap(UI_BOLD, bpx, 0, 0, tw2, lh, T(title), 0, 0, 2, 0);
        int bl = wrap(UI_SANS, bpx, 0, 0, tw2, lh, T(body), 0, 0, 4, 0);
        int ch = 2 * (big ? 16 : 12) + (tl + bl) * lh - (lh - bpx);
        card(kx, ky, kw, ch, 14, C_CARD, C_CARD_LINE, 1);
        int ix = kx + 16, iy = ky + (big ? 16 : 12);
        if (i == 0) {
            gfx_disc16((ix + 4) * 16, (iy + 6) * 16, 72, C_GOOD, 255);
            gfx_disc16((ix + 15) * 16, (iy + 6) * 16, 72, C_SAFFRON, 255);
        } else if (i == 1) {
            gfx_line16((ix + 3) * 16, (iy + 7) * 16, (ix + 8) * 16,
                       (iy + 12) * 16, 36, C_GOOD, 255);
            gfx_line16((ix + 8) * 16, (iy + 12) * 16, (ix + 17) * 16,
                       (iy + 2) * 16, 36, C_GOOD, 255);
        } else {
            gfx_rrect(ix, iy, 16, 16, 5, accent(), 255);
        }
        int tx2 = ix + 30, b = iy + bpx;
        wrap(UI_BOLD, bpx, tx2, b, tw2, lh, T(title), C_TEXT, 0, 2, 1);
        wrap(UI_SANS, bpx, tx2, b + tl * lh, tw2, lh, T(body), C_BODY, 0, 4, 1);
        ky += ch + 12;
    }

    if (failed) {
        int fpx = big ? 14 : 12;
        centred(UI_SANS, fpx, cx, h - M(WZ_BTN_BOTTOM) - M(WZ_BTN_H) - 16,
                T("The profile could not be made: the disk did not take it."),
                C_DANGER_TEXT);
    }
}

/* --- the account, made by the desktop's thread ------------------------ */

static int finish(void)
{
    start_go = 0;
    /* in force for this boot now, and written with the account's theme
       in one go: the settings file is written whole */
    (void)config_set_session("thread", dye_key[dye]);
    (void)config_set_session("layout", style_key[style]);
    (void)config_set_session("keyboard", kbd_pl ? "pl" : "us");
    (void)config_set_session("language", lang ? "pl" : "en");
    if (user_account_setup(login, name, pass, theme_key[theme]) < 0) {
        failed = 1;
        printk("[welcome] the profile could not be made\n");
        return 0;
    }
    memset(pass, 0, sizeof(pass));
    memset(again, 0, sizeof(again));
    memset(net_pw, 0, sizeof(net_pw));
    printk("[welcome] made %s: language %s, keyboard %s, thread %s, "
           "light %s, style %s\n", login, lang ? "pl" : "en",
           kbd_pl ? "pl" : "us", dye_key[dye], theme_key[theme],
           style_key[style]);
    return 1;
}

/* --- what the desktop calls ------------------------------------------- */

static int index_of(const char *v, const char *const *keys, int n)
{
    for (int i = 0; v && i < n; i++)
        if (!strcmp(v, keys[i]))
            return i;
    return 0;
}

void welcome_begin(void)
{
    const char *l = config_get("language");
    lang = l && !strcmp(l, "pl");
    const char *k = config_get("keyboard");
    kbd_pl = !(k && !strcmp(k, "us"));
    dye = index_of(config_get("thread"), dye_key, 6);
    theme = index_of(config_get("theme"), theme_key, 3);
    style = index_of(config_get("layout"), style_key, 3);
    memset(try_text, 0, sizeof(try_text));
    memset(name, 0, sizeof(name));
    memset(login, 0, sizeof(login));
    memset(pass, 0, sizeof(pass));
    memset(again, 0, sizeof(again));
    memset(net_pw, 0, sizeof(net_pw));
    login_mine = 0;
    net_open = -1;
    net_sel = -1;
    joining = 0;
    join_go = 0;
    start_go = 0;
    net_said[0] = 0;
    go(S_LANGUAGE);
}

int welcome_draw(void)
{
    int w = video_w(), h = video_h();
    big = w >= WZ_BIG_W && h >= WZ_BIG_H;
    if (start_go && finish())
        return 1;
    if (join_go) {
        join_go = 0;
        if (iwlwifi_join_start(net_ssid, net_pw) == 0) {
            joining = 1;
            net_said[0] = 0;
        } else {
            const char *why = iwlwifi_join_error();
            memcpy(net_said, why && why[0] ? why : "no Wi-Fi card is ready",
                   sizeof(net_said) - 1);
            net_said[sizeof(net_said) - 1] = 0;
        }
        memset(net_pw, 0, sizeof(net_pw));
    }

    int inter = fonts_inter();
    fonts_use_inter(1);
    nhot = 0;
    ground(w, h);
    draw_steps(w);

    struct button b[3];
    int n = 0;
    switch (step) {
    case S_LANGUAGE:
        draw_language(w);
        b[n++] = (struct button){ T("Continue"), B_PRIMARY, A_NEXT };
        break;
    case S_NETWORK:
        draw_network(w);
        b[n++] = (struct button){ T("Back"), B_SECOND, A_BACK };
        b[n++] = (struct button){ T("Skip for now"), B_TEXT, A_SKIP };
        b[n++] = (struct button){ T("Continue"), B_PRIMARY, A_NEXT };
        break;
    case S_YOU:
        draw_you(w);
        b[n++] = (struct button){ T("Back"), B_SECOND, A_BACK };
        b[n++] = (struct button){ T("Continue"), B_PRIMARY, A_NEXT };
        break;
    case S_STYLE: {
        static char label[64];
        label[0] = 0;
        cat(label, sizeof(label), T("Continue with"));
        cat(label, sizeof(label), " ");
        cat(label, sizeof(label), T(style_name[style]));
        draw_style(w);
        b[n++] = (struct button){ T("Back"), B_SECOND, A_BACK };
        b[n++] = (struct button){ label, B_PRIMARY, A_NEXT };
        break;
    }
    default:
        draw_ready(w, h);
        b[n++] = (struct button){ T("Back"), B_SECOND, A_BACK };
        b[n++] = (struct button){ T("Start ThreadOS"), B_PRIMARY, A_START };
        break;
    }
    buttons(w, h, b, n);
    fonts_use_inter(inter);
    return 0;
}

void welcome_press(int x, int y)
{
    /* the last match wins: what is drawn later lies on top */
    for (int i = nhot - 1; i >= 0; i--) {
        const struct hot *t = &hots[i];
        if (x >= t->x && x < t->x + t->w && y >= t->y && y < t->y + t->h) {
            keyed = 0;
            act(t->act, t->arg);
            return;
        }
    }
}

/* The things Tab goes through on this step, in order */
static int focus_list(int *out)
{
    int n = 0;
    switch (step) {
    case S_LANGUAGE:
        out[n++] = FOCUS(K_LANG, 0);
        out[n++] = FOCUS(K_KBD, 0);
        out[n++] = FOCUS(K_FIELD, F_TRY);
        out[n++] = FOCUS(K_BTN, A_NEXT);
        break;
    case S_NETWORK:
        if (net_rows)
            out[n++] = FOCUS(K_ROWS, 0);
        if (net_open >= 0 && net_ssid[0]) {
            if (wi.net[net_open].security != WIFI_SEC_OPEN)
                out[n++] = FOCUS(K_FIELD, F_NETPW);
            out[n++] = FOCUS(K_BTN, A_JOIN);
        }
        out[n++] = FOCUS(K_BTN, A_BACK);
        out[n++] = FOCUS(K_BTN, A_SKIP);
        out[n++] = FOCUS(K_BTN, A_NEXT);
        break;
    case S_YOU:
        out[n++] = FOCUS(K_FIELD, F_NAME);
        out[n++] = FOCUS(K_FIELD, F_LOGIN);
        out[n++] = FOCUS(K_FIELD, F_PASS);
        out[n++] = FOCUS(K_FIELD, F_AGAIN);
        out[n++] = FOCUS(K_DYE, 0);
        out[n++] = FOCUS(K_THEME, 0);
        out[n++] = FOCUS(K_BTN, A_BACK);
        out[n++] = FOCUS(K_BTN, A_NEXT);
        break;
    case S_STYLE:
        out[n++] = FOCUS(K_STYLE, 0);
        out[n++] = FOCUS(K_BTN, A_BACK);
        out[n++] = FOCUS(K_BTN, A_NEXT);
        break;
    default:
        for (int i = 0; i < 5; i++)
            out[n++] = FOCUS(K_CHANGE, i);
        out[n++] = FOCUS(K_BTN, A_BACK);
        out[n++] = FOCUS(K_BTN, A_START);
        break;
    }
    return n;
}

static void tab(void)
{
    int list[12], n = focus_list(list), at = -1;
    for (int i = 0; i < n; i++)
        if (list[i] == focus)
            at = i;
    focus = list[(at + 1) % n];
    keyed = 1;
}

static int clamp(int v, int lo, int hi)
{
    return v < lo ? lo : v > hi ? hi : v;
}

static void arrow(int kind, int arg, char c)
{
    int d = c == KEY_LEFT || c == KEY_UP ? -1 : 1;
    keyed = 1;
    if (step == S_NETWORK && (c == KEY_UP || c == KEY_DOWN) && net_rows) {
        net_sel = clamp(net_sel < 0 ? 0 : net_sel + (kind == K_ROWS ? d : 0),
                        0, net_rows - 1);
        focus = FOCUS(K_ROWS, 0);
        return;
    }
    switch (kind) {
    case K_LANG:  act(A_LANG, clamp(lang + d, 0, 1)); break;
    case K_KBD:   act(A_KBD, clamp(kbd_pl + d, 0, 1)); break;
    case K_DYE:   act(A_DYE, clamp(dye + d, 0, 5)); break;
    case K_THEME: act(A_THEME, clamp(theme + d, 0, 2)); break;
    case K_STYLE: act(A_STYLE, clamp(style + d, 0, 2)); break;
    case K_CHANGE:
        focus = FOCUS(K_CHANGE, clamp(arg + d, 0, 4));
        break;
    }
    keyed = 1;
}

/* The profile's name made into a login name, while none has been typed */
static void derive_login(void)
{
    if (login_mine)
        return;
    int n = 0;
    for (const char *p = name; *p && n < USER_NAME_MAX; p++) {
        char c = *p;
        if (c >= 'A' && c <= 'Z')
            c = (char)(c - 'A' + 'a');
        if ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_' ||
            c == '-')
            login[n++] = c;
    }
    login[n] = 0;
}

static void edit(int fid, char c)
{
    char *buf;
    int cap;
    switch (fid) {
    case F_TRY:   buf = try_text; cap = sizeof(try_text) - 1; break;
    case F_NETPW: buf = net_pw; cap = 63; break;
    case F_NAME:  buf = name; cap = USER_DISPLAY_NAME_MAX; break;
    case F_LOGIN: buf = login; cap = USER_NAME_MAX; break;
    case F_PASS:  buf = pass; cap = USER_PASSWORD_MAX; break;
    default:      buf = again; cap = USER_PASSWORD_MAX; break;
    }
    unsigned char u = (unsigned char)c;
    int n = (int)strlen(buf);
    if (c == '\b') {
        if (fid == F_LOGIN && !login_mine) {
            login_mine = 1;          /* a suggestion goes whole */
            n = 0;
        } else if (n) {
            n--;
            while (n && ((unsigned char)buf[n] & 0xC0) == 0x80)
                n--;
        }
        buf[n] = 0;
    } else {
        int ok = u >= 0x20 && u != 0x7F;
        if (fid != F_TRY && u > 0x7E)
            ok = 0;                  /* names and passwords are ASCII */
        if (fid == F_NAME && u == ' ' && !n)
            ok = 0;
        if (fid == F_LOGIN)
            ok = (u >= 'a' && u <= 'z') || (u >= 'A' && u <= 'Z') ||
                 (u >= '0' && u <= '9') || u == '_' || u == '-';
        if (!ok)
            return;
        if (fid == F_LOGIN && !login_mine) {
            login_mine = 1;          /* typing over the suggestion */
            n = 0;
        }
        if (n >= cap)
            return;
        buf[n++] = c;
        buf[n] = 0;
    }
    if (fid == F_NAME)
        derive_login();
    if (fid == F_NETPW)
        net_said[0] = 0;
    problem = P_NONE;
}

static void enter(int kind, int arg)
{
    switch (kind) {
    case K_BTN:
        act(arg, 0);
        return;
    case K_ROWS:
        if (net_sel >= 0)
            net_pick(net_sel);
        return;
    case K_CHANGE: {
        static const int target[5] = { S_LANGUAGE, S_NETWORK, S_YOU, S_YOU,
                                       S_STYLE };
        go(target[arg]);
        return;
    }
    case K_FIELD:
        if (arg == F_NETPW) {
            act(A_JOIN, 0);
            return;
        }
        if (arg == F_NAME || arg == F_LOGIN || arg == F_PASS) {
            focus = FOCUS(K_FIELD, arg + 1);
            return;
        }
        break;
    }
    next();
}

void welcome_key(char c)
{
    if (start_go)
        return;                      /* the account is being made */
    int kind = focus >> 8, arg = focus & 0xFF;
    if (c == '\t') {
        tab();
        return;
    }
    if (c == 27) {
        if (step == S_NETWORK && net_open >= 0)
            net_close();
        else if (step > S_LANGUAGE)
            go(step - 1);
        return;
    }
    if (c == KEY_LEFT || c == KEY_RIGHT || c == KEY_UP || c == KEY_DOWN) {
        if (kind != K_FIELD || c == KEY_UP || c == KEY_DOWN)
            arrow(kind, arg, c);
        return;
    }
    if (c == '\n' || c == '\r') {
        enter(kind, arg);
        return;
    }
    if (kind == K_FIELD) {
        edit(arg, c);
        return;
    }
    if (c == ' ' && (kind == K_BTN || kind == K_ROWS || kind == K_CHANGE))
        enter(kind, arg);
}
