/* ginstal - installing ThreadOS onto this machine's disk, on the whole
 * screen
 *
 * The installer is the first thing anybody sees of the system, and what
 * is at stake is somebody else's disk. So it is drawn the way
 * docs/weave/canvas/Install1..5 draw it - try it or install it; where;
 * what will change; writing; done - and it spends most of its room
 * saying what it would write, where, and, just as important, what it
 * will not touch. Only then is there a button, and the button is a
 * word.
 *
 * The program holds no knowledge about any of it. It asks the kernel
 * what the disk looks like and asks the kernel to take one step at a
 * time; deciding what installing means is one place, and it is not
 * here. What the program owns is the part a screen is for: showing it,
 * asking, and moving the bar along.
 *
 * Three things are deliberate and would be easy to get wrong.
 *
 * The word. A button is a reflex, and reflexes are how disks get
 * written over; the console version asks for YES typed out and so does
 * this one - ERASE for the whole disk, because YES is what one says to
 * a question and ERASE is what one says to that.
 *
 * The steps, one per turn of the loop. The kernel could write all the
 * files in one call and the screen would freeze for the length of it -
 * Weft's package alone is 180 MB. Asking for one step per turn means
 * the cloth grows and the list under it says which step is being taken.
 *
 * The truth of the pictures. The bar of the disk "now" is the disk's
 * own table, partition by partition, and the bar "after" is what the
 * kernel's plan does to it: beside another system nothing but the EFI
 * partition gains anything - no partition is made, moved or resized -
 * and that is what it shows.
 *
 * The whole screen is the program's (win_full): the kiosk draws nothing
 * over it, so restarting and switching off are offered here - and not
 * while a disk is being written. With no memory for a buffer that
 * size it stays a window in the middle of the kiosk, at the smaller
 * measures, with the kiosk's own Restart above it.
 */

#include "udraw.h"
#include "ulocale.h"

/* --- the cloth's colours (Install*.dc.html): one ground, the night's -- */
#define C_BG        0x08090D
#define C_TEXT      0xECEDF2
#define C_SUB       0xB4B9C6     /* what is said under a heading */
#define C_QUIET     0x9AA0AE
#define C_DIM       0x8A90A0
#define C_FAINT     0x6A7080
#define C_CARD      0x14161B
#define C_CARD_ON   0x1A1C23
#define C_CARD_LINE 0x262A33
#define C_PANEL     0x111318
#define C_PANEL_LINE 0x22252E
#define C_BTN       0x20232B
#define C_BTN_LINE  0x2E323D
#define C_OFF_LINE  0x3A3F4C     /* a button that cannot be pressed yet */
#define C_RING_OFF  0x4A4F5C
#define C_PART      0x2A2D36     /* somebody's partition */
#define C_PART_ESP  0x3A3F4C     /* the EFI partition */
#define C_PART_TEXT 0xC9CDD8
#define C_FIELD     0x1B1D24
#define C_ACCENT    0x5B7CFA     /* indigo: the one thread */
#define C_ACCENT_TEXT 0x8FA5FF
#define C_DANGER    0xE5484D     /* madder */
#define C_DANGER_TEXT 0xFF8A8D
#define C_GOOD      0x46C27A     /* weld */
#define C_GOOD_TEXT 0x7AD69B
#define C_SAFFRON   0xF5A524
#define C_TEAL      0x2EC4C4
#define C_PINK      0xD152A6
#define C_ROW_ON    0x1B2140     /* indigo at 16 % over a card */

/* --- the measures ------------------------------------------------------
 *
 * Two sets. The design's own, on a screen as big as a laptop's; and a
 * smaller one for a screen of 800 x 600 - QEMU's, and an old
 * projector's - where the design's would not fit. M() picks. Each is a
 * plain number, because scripts/tests/t_ginstal.py reads them from here
 * to find what it reads on the screen. */
#define BIG_MIN_W 1000           /* the design's measures from this wide */
#define BIG_MIN_H 740            /* ... and this tall */

#define EDGE        32           /* the margin of the screen's corners */
#define EDGE_S      20
#define BRAND_TILE  22
#define BRAND_TILE_S 18
#define BRAND_Y     30
#define BRAND_Y_S   16
#define BRAND_PX    14
#define BRAND_PX_S  13

#define STEP_W      520          /* the four steps, across */
#define STEP_W_S    400
#define STEP_Y      30           /* the top of their knots */
#define STEP_Y_S    16
#define STEP_DOT    16
#define STEP_DOT_S  14
#define STEP_PX     12
#define STEP_PX_S   11

#define H1_PX       40           /* a screen's question */
#define H1_PX_S     26
#define H1_BASE     140          /* its baseline */
#define H1_BASE_S   92
#define SUB_PX      16
#define SUB_PX_S    13
#define SUB_BASE    176
#define SUB_BASE_S  116

#define BODY_PX     13
#define BODY_PX_S   12
#define BODY_LINE   20           /* from one line of a card to the next */
#define BODY_LINE_S 16
#define SMALL_PX    12
#define SMALL_PX_S  11

#define BTN_H       44           /* the buttons at the bottom */
#define BTN_H_S     36
#define BTN_BOTTOM  48           /* how far above the screen's edge */
#define BTN_BOTTOM_S 20
#define BTN_PX      15
#define BTN_PX_S    13
#define BTN_PAD     22           /* the text's room inside, each side */
#define BTN_PAD_S   16
#define BTN_GAP     12

#define WIDE        904          /* panels across the middle */

/* the first screen */
#define LOGO        96
#define LOGO_S      64
#define LOGO_Y      130
#define LOGO_Y_S    66
#define NAME_PX     52
#define NAME_PX_S   36
#define CHOICE_W    380          /* "Try it" and "Install", side by side */
#define CHOICE_W_S  340
#define CHOICE_Y    420
#define CHOICE_Y_S  252
#define CHOICE_GAP  28
#define CHOICE_GAP_S 20

/* where */
#define MODE_W      440
#define MODE_W_S    360
#define MODE_Y      216
#define MODE_Y_S    136
#define BAR_H       40           /* a bar of the disk */
#define BAR_H_S     30

/* what will change */
#define LIST_Y      216
#define LIST_Y_S    136
#define ITEM_H      44           /* from one item of a list to the next */
#define ITEM_H_S    34
#define FIELD_W     160
#define FIELD_W_S   140
#define FIELD_H     44
#define FIELD_H_S   36

/* writing */
#define PCT_PX      64
#define PCT_PX_S    44
#define PCT_BASE    150
#define PCT_BASE_S  98
#define LOOM_Y      214
#define LOOM_Y_S    140
#define LOOM_H      56
#define LOOM_H_S    40
#define LOG_Y       308
#define LOG_Y_S     204
#define LOG_ROW     26
#define LOG_ROW_S   22

static int big;                  /* the design's measures, not the small ones */
#define M(n) (big ? (n) : (n##_S))

/* --- where the program is in the business ----------------------------- */
#define S_START 0     /* try it, or install it */
#define S_WHERE 1     /* beside the other system, or the whole disk */
#define S_CHECK 2     /* everything that will change, and the word */
#define S_PASS  3     /* the kernel said no - waiting for a password */
#define S_WORK  4     /* writing, one step per turn */
#define S_DONE  5
#define S_FAIL  6

static int state = S_START;
static int win;
static int cw = 760, ch = 520;
static struct install_info side;  /* the look beside the other system */
static struct install_info whole; /* the look at the whole disk */
static struct install_info fresh; /* beside, ThreadOS's partition emptied */
static int chosen = -1;           /* INST_ALONGSIDE, INST_FRESH, INST_WHOLE,
                                     or none */
static int afresh;                /* beside, and start ThreadOS afresh */
static int disk = -1;             /* which one; -1 the one in use */
static int step;                  /* the next step to take */
static int failed_at = -1;
static int failed_swap;           /* ...because the swap file would not empty */
static int entry_made;            /* the last step put ThreadOS in the boot menu */
/* How far the step under way is, in thousandths (sys_install_progress),
   or -1: what the drawing thread last drew */
static volatile int part = -1;
static char typed[12];
static int tlen;
static char pass[USER_PASSWORD_MAX + 1];
static int plen;
static const char *note;          /* said in red under the field, or 0 */
static int we_authed;             /* we asked for the right, so we give it back */
static int polish;                /* the language this boot speaks */
static char version[48];
static uint32_t ram_kib;

static struct install_info *plan_of(int mode)
{
    return mode == INST_WHOLE ? &whole : mode == INST_FRESH ? &fresh : &side;
}

static const struct install_info *plan(void)
{
    return plan_of(chosen);
}

/* --- small things ------------------------------------------------------ */

static int num(char *d, uint32_t v)
{
    char tmp[12];
    int n = 0;
    do {
        tmp[n++] = (char)('0' + v % 10);
        v /= 10;
    } while (v && n < 11);
    for (int i = 0; i < n; i++)
        d[i] = tmp[n - 1 - i];
    d[n] = '\0';
    return n;
}

static int len(const char *s)
{
    int n = 0;
    while (s[n])
        n++;
    return n;
}

static int add(char *d, int at, const char *s)
{
    int i = 0;
    while (s[i])
        d[at++] = s[i++];
    d[at] = '\0';
    return at;
}

static int addnum(char *d, int at, uint32_t v)
{
    return at + num(d + at, v);
}

/* A size as a person reads one: 800 MB, 1.5 GB, 512 GB - in the
   decimal mark the settings ask for */
static int add_size_mib(char *d, int at, uint32_t mib)
{
    if (mib < 1000)
        return add(d, addnum(d, at, mib), " MB");
    uint32_t tenths = (uint32_t)((uint64_t)mib * 10 / 1024);
    if (tenths >= 1000)
        return add(d, addnum(d, at, tenths / 10), " GB");
    at = addnum(d, at, tenths / 10);
    d[at++] = ulocale_decimal_comma() ? ',' : '.';
    at = addnum(d, at, tenths % 10);
    return add(d, at, " GB");
}

static int add_size_bytes(char *d, int at, uint32_t bytes)
{
    uint32_t kib = bytes / 1024;
    if (kib < 1000)
        return add(d, addnum(d, at, kib ? kib : 1), " KB");
    uint32_t tenths = kib * 10 / 1024;
    at = addnum(d, at, tenths / 10);
    if (tenths < 1000) {
        d[at++] = ulocale_decimal_comma() ? ',' : '.';
        at = addnum(d, at, tenths % 10);
    }
    return add(d, at, " MB");
}

/* A rectangle with round corners, 'a' of 255 of its colour through */
static void rrect_a(int x, int y, int w, int h, int r, uint32_t c, int a)
{
    struct win_draw_cmd d = { UD_OP_RRECT, x, y, w, h, r, c, 0, a, 0, 0,
                              (const char *)0 };
    sys_win_draw(win, &d);
}

/* Text: localized (a fixed label) or as it is (a name, a size, a path) */
static int text_l(int x, int base, const char *s, uint32_t c, int font,
                  int px)
{
    return ud_text_l(win, x, base, s, c, font, px);
}

static int text_d(int x, int base, const char *s, uint32_t c, int font,
                  int px)
{
    return ud_text(win, x, base, s, c, font, px);
}

static void centre_l(int base, const char *s, uint32_t c, int font, int px)
{
    text_l((cw - ud_width_l(s, font, px)) / 2, base, s, c, font, px);
}

/* A line with a name or a number in it - "Disk AHCI, 800 MB" - is made
   here in one piece and drawn in one piece: the kernel's translations
   are of whole labels, and words drawn in two calls would sit where two
   calls put them, a fraction of a pixel off where one line puts them.
   So the few words such lines hold are in both languages here. */
static const char *L(const char *english, const char *polish_words)
{
    return polish ? polish_words : english;
}

static void centre_d(int base, const char *s, uint32_t c, int font, int px)
{
    text_d((cw - ud_width(s, font, px)) / 2, base, s, c, font, px);
}

/* --- what can be clicked, as it was drawn ------------------------------- */

#define H_TRY      1
#define H_INSTALL  2
#define H_LANG     3
#define H_RESTART  4
#define H_OFF      5
#define H_BACK     6
#define H_NEXT     7
#define H_BESIDE   8
#define H_WHOLE    9
#define H_DISK     10
#define H_GO       11
#define H_KEEP     12
#define H_AGAIN    13
#define H_GIVE_UP  14
#define H_FRESH    15

#define HOT_MAX 16
static struct { int x, y, w, h, id; } hot[HOT_MAX];
static int nhot;

static void hot_add(int x, int y, int w, int h, int id)
{
    if (nhot < HOT_MAX) {
        hot[nhot].x = x;
        hot[nhot].y = y;
        hot[nhot].w = w;
        hot[nhot].h = h;
        hot[nhot].id = id;
        nhot++;
    }
}

static int hot_at(int x, int y)
{
    for (int i = 0; i < nhot; i++)
        if (x >= hot[i].x && x < hot[i].x + hot[i].w &&
            y >= hot[i].y && y < hot[i].y + hot[i].h)
            return hot[i].id;
    return 0;
}

/* --- the pieces every screen after the first has ------------------------ */

/* The name of the business, top left: a tile of the thread's colour */
static void brand(void)
{
    int t = M(BRAND_TILE), x = M(EDGE), y = M(BRAND_Y);
    ud_round(win, x, y, t, t, t * 3 / 11, C_ACCENT);
    text_l(x + t + 10, ud_baseline(y, t, M(BRAND_PX)), "Install ThreadOS",
           C_TEXT, UD_BOLD, M(BRAND_PX));
}

/* Where - Check - Write - Done: knots on a thread, the ones behind and
   the one here filled */
static void stepper(int cur, int failed)
{
    static const char *const name[4] = { "Where", "Check", "Write", "Done" };
    int w = M(STEP_W), col = w / 4, x0 = (cw - w) / 2;
    int d = M(STEP_DOT), y = M(STEP_Y), px = M(STEP_PX);
    for (int i = 0; i < 4; i++) {
        int cx = x0 + col * i + col / 2;
        if (i > 0)
            ud_fill(win, cx - col, y + d / 2 - 1, col, 2,
                    i <= cur ? C_ACCENT : C_BTN_LINE);
    }
    for (int i = 0; i < 4; i++) {
        int cx = x0 + col * i + col / 2;
        uint32_t ring = i <= cur ? (failed && i == cur ? C_DANGER : C_ACCENT)
                                 : C_RING_OFF;
        ud_disc(win, cx - d / 2, y, d, ring);
        if (i > cur)
            ud_disc(win, cx - d / 2 + 2, y + 2, d - 4, C_BG);
        uint32_t fg = i == cur ? 0xFFFFFF : i < cur ? C_SUB : C_FAINT;
        int font = i == cur ? UD_BOLD : UD_SANS;
        int tw = ud_width_l(name[i], font, px);
        text_l(cx - tw / 2, ud_baseline(y + d + 6, px + 4, px), name[i], fg,
               font, px);
    }
}

/* The question a screen asks, and what is said under it */
static void heading(const char *h1, uint32_t c)
{
    centre_l(M(H1_BASE), h1, c, UD_BOLD, M(H1_PX));
}

/* The buttons at the bottom: one, or two side by side, in the middle.
   A button that cannot be pressed yet is there all the same, dashed -
   what it will do should be readable before it can be done. */
#define B_SECOND 0
#define B_GO     1
#define B_DANGER 2
#define B_NOT    3

struct button {
    const char *label;
    int id, kind;
};

static int button_w(const struct button *b)
{
    int font = b->kind == B_SECOND ? UD_SANS : UD_BOLD;
    return ud_width_l(b->label, font, M(BTN_PX)) + 2 * M(BTN_PAD) +
           (b->kind == B_SECOND ? 0 : 12);
}

static void bottom_buttons(const struct button *b, int n)
{
    int h = M(BTN_H), y = ch - M(BTN_BOTTOM) - h, total = 0;
    for (int i = 0; i < n; i++)
        total += button_w(&b[i]) + (i ? BTN_GAP : 0);
    int x = (cw - total) / 2;
    for (int i = 0; i < n; i++) {
        int w = button_w(&b[i]), r = h / 4;
        uint32_t fg = 0xFFFFFF;
        int font = UD_BOLD;
        switch (b[i].kind) {
        case B_SECOND:
            ud_round(win, x, y, w, h, r, C_BTN_LINE);
            ud_round(win, x + 1, y + 1, w - 2, h - 2, r - 1, C_BTN);
            fg = C_TEXT;
            font = UD_SANS;
            break;
        case B_GO:
            ud_round(win, x, y, w, h, r, C_ACCENT);
            break;
        case B_DANGER:
            ud_round(win, x, y, w, h, r, C_DANGER);
            break;
        default:
            ud_stitch(win, x + r, y, w - 2 * r, 0, C_OFF_LINE);
            ud_stitch(win, x + r, y + h - UD_STITCH_W, w - 2 * r, 0,
                      C_OFF_LINE);
            ud_stitch(win, x, y + r, h - 2 * r, 1, C_OFF_LINE);
            ud_stitch(win, x + w - UD_STITCH_W, y + r, h - 2 * r, 1,
                      C_OFF_LINE);
            fg = C_FAINT;
            break;
        }
        ud_text_mid_l(win, x, y, w, h, b[i].label, fg, font, M(BTN_PX));
        if (b[i].kind != B_NOT)
            hot_add(x, y, w, h, b[i].id);
        x += w + BTN_GAP;
    }
}

/* Warp: threads straight down, nothing woven across them yet - between
   the words along the top and those along the bottom, as a loom holds
   them between its beams, and not through either */
static void warp(int all)
{
    int top = big ? 76 : 56, bottom = ch - (big ? 76 : 48);
    static const int at[6] = { 180, 300, 420, 1020, 1140, 1260 };
    static const uint32_t dye[6] = { C_ACCENT, C_TEAL, C_PINK, C_SAFFRON,
                                     C_GOOD, C_ACCENT };
    static const int strength[6] = { 64, 46, 38, 38, 46, 64 };
    for (int i = 0; i < 6; i++) {
        if (!all && (i == 2 || i == 3))
            continue;
        ud_fill_a(win, cw * at[i] / 1440, top, 2, bottom - top, dye[i],
                  strength[i]);
    }
}

/* Cloth: the thread's colour with the weave over it - what ThreadOS's
   part of a disk looks like, as against somebody's plain grey */
static void woven(int x, int y, int w, int h)
{
    if (w <= 0 || h <= 0)
        return;
    ud_fill(win, x, y, w, h, C_ACCENT);
    for (int yy = y + 2; yy < y + h; yy += 6)
        ud_fill_a(win, x, yy, w, 2, 0xFFFFFF, 26);
    for (int xx = x + 2; xx < x + w; xx += 6)
        ud_fill_a(win, xx, y, xx + 2 <= x + w ? 2 : 1, h, 0x000000, 22);
}

/* --- the disk, as a bar ------------------------------------------------- */

#define SEG_MAX (INST_PARTS * 2 + 2)
struct seg {
    uint32_t start, size;          /* MiB */
    int part;                      /* which of part[], or -1 for free room */
};

static int is_esp(const struct install_part *p)
{
    const char *k = p->kind;
    return k[0] == 'E' && k[1] == 'F' && k[2] == 'I';
}

/* The partitions in the order they lie on the disk, with the room
   between them that is worth showing */
static int segments(const struct install_info *in, struct seg *s)
{
    int order[INST_PARTS], n = 0, ns = 0;
    for (int i = 0; i < (int)in->listed && i < INST_PARTS; i++)
        order[n++] = i;
    for (int i = 1; i < n; i++)
        for (int j = i; j > 0 &&
             in->part[order[j]].start_mib < in->part[order[j - 1]].start_mib;
             j--) {
            int t = order[j];
            order[j] = order[j - 1];
            order[j - 1] = t;
        }
    uint32_t at = 0, worth = in->disk_mib / 100 + 1;
    for (int i = 0; i < n && ns < SEG_MAX - 1; i++) {
        const struct install_part *p = &in->part[order[i]];
        if (p->start_mib > at + worth) {
            s[ns].start = at;
            s[ns].size = p->start_mib - at;
            s[ns++].part = -1;
        }
        s[ns].start = p->start_mib;
        s[ns].size = p->size_mib;
        s[ns++].part = order[i];
        if (p->start_mib + p->size_mib > at)
            at = p->start_mib + p->size_mib;
    }
    if (in->disk_mib > at + worth && ns < SEG_MAX) {
        s[ns].start = at;
        s[ns].size = in->disk_mib - at;
        s[ns++].part = -1;
    }
    return ns;
}

/* How wide each is: by its share of the disk, but never so narrow it
   cannot be seen - a 100 MB EFI partition on a 512 GB disk is a part
   of the story, not a rounding error */
static void widths(const struct seg *s, int n, int total, int *w)
{
    int minw = big ? 18 : 14, avail = total - 3 * (n - 1);
    uint64_t sum = 0;
    for (int i = 0; i < n; i++)
        sum += s[i].size;
    if (!sum)
        sum = 1;
    int fixed = 0;
    uint64_t rest = 0;
    for (int i = 0; i < n; i++) {
        int share = (int)((uint64_t)s[i].size * (uint64_t)avail / sum);
        if (share < minw) {
            w[i] = minw;
            fixed += minw;
        } else {
            w[i] = 0;
            rest += s[i].size;
        }
    }
    int left = avail - fixed, given = 0, last = -1;
    for (int i = 0; i < n; i++)
        if (!w[i]) {
            w[i] = rest ? (int)((uint64_t)s[i].size * (uint64_t)left / rest)
                        : left;
            given += w[i];
            last = i;
        }
    if (last >= 0)
        w[last] += left - given;
}

static void part_name(const struct install_part *p, char *d)
{
    d[0] = '\0';
    add(d, 0, p->label[0] ? p->label : p->kind);
}

/* Words inside a segment, clipped to it */
static void seg_text(int x, int y, int w, int h, const char *s, uint32_t c,
                     int font)
{
    int px = M(SMALL_PX);
    ud_clip(win, x + 6, y, w - 12, h);
    text_d(x + 10, ud_baseline(y, h, px), s, c, font, px);
    ud_unclip(win);
}

/* NOW: the disk as its table says. AFTER: what the chosen way makes of
   it. 'after' 0 = now, 1 = after. */
static void disk_bar(const struct install_info *in, int x, int y, int total,
                     int after)
{
    struct seg s[SEG_MAX];
    int w[SEG_MAX], h = M(BAR_H);
    char a[64], b[48];

    if (after && chosen == INST_WHOLE) {
        uint32_t esp = whole.free_kib / 1024;
        struct seg two[2] = { { 0, esp, 0 }, { esp, whole.disk_mib - esp, 1 } };
        widths(two, 2, total, w);
        ud_round(win, x, y, w[0], h, 4, C_PART_ESP);
        ud_fill(win, x, y + h - 3, w[0], 3, C_DANGER);
        add_size_mib(b, add(b, 0, "EFI · "), esp);
        seg_text(x, y, w[0], h, b, C_PART_TEXT, UD_BOLD);
        int tx = x + w[0] + 3;
        woven(tx, y, w[1], h);
        add_size_mib(a, add(a, 0, "ThreadOS · TFS4 · "), whole.disk_mib - esp);
        /* the words on plain thread, not on the weave, where they would
           be lost in it */
        int lw = ud_width(a, UD_BOLD, M(SMALL_PX)) + 12;
        if (lw > w[1] - 8)
            lw = w[1] - 8;
        ud_round(win, tx + 4, y + 5, lw, h - 10, 5, C_ACCENT);
        seg_text(tx, y, w[1], h, a, 0xFFFFFF, UD_BOLD);
        return;
    }

    int n = segments(in, s);
    if (!n) {
        ud_stitch(win, x, y, total, 0, C_OFF_LINE);
        ud_stitch(win, x, y + h - UD_STITCH_W, total, 0, C_OFF_LINE);
        add_size_mib(b, add(b, 0, L("No partitions · ", "Brak partycji · ")),
                     in->disk_mib);
        seg_text(x, y, total, h, b, C_DIM, UD_SANS);
        return;
    }
    widths(s, n, total, w);
    for (int i = 0; i < n; i++) {
        if (s[i].part < 0) {               /* room nobody uses */
            ud_stitch(win, x, y, w[i], 0, C_OFF_LINE);
            ud_stitch(win, x, y + h - UD_STITCH_W, w[i], 0, C_OFF_LINE);
            ud_stitch(win, x, y, h, 1, C_OFF_LINE);
            ud_stitch(win, x + w[i] - UD_STITCH_W, y, h, 1, C_OFF_LINE);
            add_size_mib(b, add(b, 0, L("Free · ", "Wolne · ")), s[i].size);
            seg_text(x, y, w[i], h, b, C_DIM, UD_SANS);
        } else {
            const struct install_part *pt = &in->part[s[i].part];
            int esp = is_esp(pt);
            ud_round(win, x, y, w[i], h, 4, esp ? C_PART_ESP : C_PART);
            part_name(pt, a);
            int at = add(a, len(a), " · ");
            if (after && chosen == INST_FRESH &&
                s[i].part == (int)fresh.ours_index - 1) {
                /* ours from before: the same place, nothing left in it */
                ud_fill(win, x, y + h - 3, w[i], 3, C_DANGER);
                add(a, at, L("emptied", "wyczyszczona"));
                seg_text(x, y, w[i], h, a, C_DANGER_TEXT, UD_BOLD);
            } else if (after && esp) {
                ud_fill(win, x, y + h - 3, w[i], 3, C_ACCENT);
                seg_text(x, y, w[i], h, "EFI + ThreadOS", C_PART_TEXT, UD_BOLD);
            } else if (after) {
                add(a, at, L("untouched", "bez zmian"));
                seg_text(x, y, w[i], h, a, C_PART_TEXT, UD_SANS);
            } else {
                add_size_mib(a, at, s[i].size);
                seg_text(x, y, w[i], h, a, C_PART_TEXT, UD_SANS);
            }
        }
        x += w[i] + 3;
    }
}

/* --- the screens -------------------------------------------------------- */

static void icon_play(int x, int y, int s)
{
    int k = s * 16 / 44;
    ud_line(win, x + s * 15 / 44, y + s * 12 / 44, x + s * 15 / 44,
            y + s * 32 / 44, 2 * k, C_TEAL);
    ud_line(win, x + s * 15 / 44, y + s * 12 / 44, x + s * 31 / 44,
            y + s * 22 / 44, 2 * k, C_TEAL);
    ud_line(win, x + s * 15 / 44, y + s * 32 / 44, x + s * 31 / 44,
            y + s * 22 / 44, 2 * k, C_TEAL);
}

static void icon_down(int x, int y, int s)
{
    int k = s * 16 / 44, c = x + s / 2;
    ud_line(win, c, y + s * 11 / 44, c, y + s * 27 / 44, 2 * k, 0xFFFFFF);
    ud_line(win, c - s * 6 / 44, y + s * 21 / 44, c, y + s * 27 / 44, 2 * k,
            0xFFFFFF);
    ud_line(win, c + s * 6 / 44, y + s * 21 / 44, c, y + s * 27 / 44, 2 * k,
            0xFFFFFF);
    ud_line(win, x + s * 13 / 44, y + s * 32 / 44, x + s * 31 / 44,
            y + s * 32 / 44, 2 * k, 0xFFFFFF);
}

/* One of the two ways on the first screen */
static void choice(int x, int y, int w, int h, int install, const char *title,
                   const char *const *body, int lines)
{
    int pad = big ? 26 : 18, ic = big ? 44 : 36;
    if (install) {
        for (int g = 3; g >= 1; g--)
            rrect_a(x - 4 * g, y - 2 * g + 6, w + 8 * g, h + 8 * g,
                    18 + 4 * g, C_ACCENT, 9);
        ud_round(win, x, y, w, h, 18, C_ACCENT);
        ud_round(win, x + 2, y + 2, w - 4, h - 4, 16, C_CARD_ON);
        ud_round(win, x + pad, y + pad, ic, ic, 12, C_ACCENT);
        icon_down(x + pad, y + pad, ic);
    } else {
        ud_round(win, x, y, w, h, 18, C_CARD_LINE);
        ud_round(win, x + 2, y + 2, w - 4, h - 4, 16, C_CARD);
        ud_round(win, x + pad, y + pad, ic, ic, 12, C_BTN);
        icon_play(x + pad, y + pad, ic);
    }
    int tpx = big ? 22 : 17, bpx = big ? 14 : 12, line = big ? 21 : 17;
    int ty = y + pad + ic + (big ? 12 : 10);
    text_l(x + pad, ud_baseline(ty, tpx + 4, tpx), title, C_TEXT, UD_BOLD,
           tpx);
    ty += tpx + 4 + (big ? 12 : 8);
    for (int i = 0; i < lines; i++)
        text_l(x + pad, ud_baseline(ty + i * line, line, bpx), body[i],
               C_SUB, UD_SANS, bpx);
    hot_add(x, y, w, h, install ? H_INSTALL : H_TRY);
}

/* A chip at the top right: the language (which can be changed here,
   for this boot) and the keyboard (which there is one of) */
static int chip(int right, const char *label, int data, int id)
{
    int px = M(SMALL_PX), h = big ? 32 : 28, y = big ? 20 : 12;
    int w = (data ? ud_width(label, UD_SANS, px)
                  : ud_width_l(label, UD_SANS, px)) + 24;
    int x = right - w;
    ud_round(win, x, y, w, h, 8, C_BTN_LINE);
    ud_round(win, x + 1, y + 1, w - 2, h - 2, 7, C_CARD);
    if (data)
        text_d(x + 12, ud_baseline(y, h, px), label, C_PART_TEXT, UD_SANS, px);
    else
        text_l(x + 12, ud_baseline(y, h, px), label, C_PART_TEXT, UD_SANS,
               px);
    if (id)
        hot_add(x, y, w, h, id);
    return x;
}

static void draw_start(void)
{
    char line[96];
    warp(1);

    /* where the system runs from, and that nothing has been written */
    int px = M(SMALL_PX) + 1, e = M(EDGE), ty = big ? 26 : 14;
    ud_disc(win, e, ty + 6, 8, C_SAFFRON);
    text_l(e + 18, ud_baseline(ty, 20, px),
           "Running from the stick · nothing has been written to this computer",
           C_QUIET, UD_SANS, px);

    int right = chip(cw - e, polish ? "Polski" : "English", 1, H_LANG);
    chip(right - 8, "Keyboard: Polish (programmer's)", 0, 0);

    /* the mark, the name, the version */
    int lg = M(LOGO), lx = (cw - lg) / 2, ly = M(LOGO_Y);
    /* the glow under the tile: a few rings of the thread's colour, each
       fainter than the one inside it */
    for (int g = 3; g >= 1; g--) {
        int e = g * lg / 16;
        rrect_a(lx - e, ly - e, lg + 2 * e, lg + 2 * e, lg * 26 / 96 + e,
                C_ACCENT, 14);
    }
    ud_round(win, lx, ly, lg, lg, lg * 26 / 96, C_ACCENT);
    ud_mark(win, lx + lg / 6, ly + lg / 6, lg * 2 / 3, 0xFFFFFF);
    /* the name far enough below that the glow does not run under it */
    int npx = M(NAME_PX), nb = ly + lg + (big ? 34 : 28) + npx * 3 / 4;
    int nw = ud_width("ThreadOS", UD_BOLD, npx);
    text_d((cw - nw) / 2, nb, "ThreadOS", C_TEXT, UD_BOLD, npx);
    int vpx = big ? 13 : 12;
    int vw = ud_width(version, UD_MONO, vpx);
    text_d((cw - vw) / 2, nb + (big ? 34 : 26), version, C_DIM, UD_MONO, vpx);

    /* the two ways */
    static const char *const try_body[3] = {
        "Everything runs from the stick. Nothing on this",
        "computer changes, and what you make is gone",
        "when you switch off."
    };
    static const char *const inst_body[3] = {
        "Beside what is already there, or on the whole",
        "disk. You will see exactly what is written",
        "before anything is."
    };
    int cwid = M(CHOICE_W), gap = M(CHOICE_GAP);
    int chh = big ? 212 : 166, cy = M(CHOICE_Y);
    int cx = (cw - 2 * cwid - gap) / 2;
    choice(cx, cy, cwid, chh, 0, "Try it", try_body, 3);
    choice(cx + cwid + gap, cy, cwid, chh, 1, "Install on this computer",
           inst_body, 3);

    /* the machine, and the two ways out of here that are not ways in */
    int at = add(line, 0, L("Disk ", "Dysk "));
    at = add(line, at, side.disk_name[0] ? side.disk_name : "?");
    at = add_size_mib(line, add(line, at, ", "), side.disk_mib);
    at = add_size_mib(line, add(line, at, " · "), ram_kib / 1024);
    add(line, at, L(" of memory", " pamięci"));
    int bpx = M(SMALL_PX) + 1, gapx = 22;
    int w0 = ud_width(line, UD_SANS, bpx);
    int w1 = ud_width_l("Restart", UD_SANS, bpx);
    int w2 = ud_width_l("Switch off", UD_SANS, bpx);
    int x = (cw - (w0 + w1 + w2 + 2 * gapx)) / 2;
    int base = ch - (big ? 36 : 18) - 4;
    text_d(x, base, line, C_DIM, UD_SANS, bpx);
    x += w0 + gapx;
    text_l(x, base, "Restart", C_ACCENT_TEXT, UD_SANS, bpx);
    hot_add(x - 6, base - 16, w1 + 12, 24, H_RESTART);
    x += w1 + gapx;
    text_l(x, base, "Switch off", C_ACCENT_TEXT, UD_SANS, bpx);
    hot_add(x - 6, base - 16, w2 + 12, 24, H_OFF);
}

/* Why a way is not open, in the words of its card */
static const char *problem_line(uint32_t why)
{
    switch (why) {
    case INST_NO_DISK:   return "There is no disk.";
    case INST_NO_FILES:  return "There is nothing to install from.";
    case INST_NO_TABLE:  return "The disk has no partition table.";
    case INST_NO_ESP:    return "There is no EFI partition.";
    case INST_NOT_FAT:   return "The EFI partition is not a FAT.";
    case INST_NO_ROOM:   return "The EFI partition has no room left.";
    case INST_TOO_SMALL: return "The disk is too small for ThreadOS.";
    case INST_CARD:      return "ThreadOS does not start from an SD card.";
    default:             return "Nobody knows what is wrong.";
    }
}

static const char *problem_hint(uint32_t why)
{
    switch (why) {
    case INST_NO_FILES:
        return "Start the computer from the stick (UEFI).";
    case INST_NO_TABLE:
        return "There is no other system here to stand beside.";
    case INST_NO_ESP:
        return "Nothing here the firmware starts systems from.";
    case INST_NOT_FAT:
        return "An EFI partition has to be a FAT - this one is not.";
    case INST_NO_ROOM:
        return "Make room on the EFI partition and look again.";
    default:
        return "";
    }
}

/* One of the two ways of installing, as a card with a knot to pick it */
static void mode_card(int x, int y, int w, int h, int mode)
{
    const struct install_info *in = mode == INST_WHOLE ? &whole : &side;
    int on = chosen == mode ||
             (mode == INST_ALONGSIDE && chosen == INST_FRESH);
    int danger = mode == INST_WHOLE;
    uint32_t c = danger ? C_DANGER : C_ACCENT;
    int pad = big ? 20 : 14, ring = big ? 18 : 16;
    int tpx = big ? 18 : 15, bpx = M(BODY_PX), line = M(BODY_LINE);

    ud_round(win, x, y, w, h, 16, on ? c : C_CARD_LINE);
    ud_round(win, x + 2, y + 2, w - 4, h - 4, 14,
             on ? (danger ? 0x1E1215 : C_CARD_ON) : C_CARD);
    int rx = x + pad, ry = y + pad + 3;
    ud_disc(win, rx, ry, ring, on ? c : C_RING_OFF);
    ud_disc(win, rx + 2, ry + 2, ring - 4, on ? (danger ? 0x1E1215 : C_CARD_ON)
                                               : C_CARD);
    if (on)
        ud_disc(win, rx + (ring - 8) / 2, ry + (ring - 8) / 2, 8, c);

    int tx = rx + ring + 14, ty = y + pad;
    const char *title = danger ? "The whole disk" : "Beside the other system";
    text_l(tx, ud_baseline(ty, tpx + 4, tpx), title,
           danger && on ? C_DANGER_TEXT : in->ok ? C_TEXT : C_FAINT, UD_BOLD,
           tpx);
    ty += tpx + 4 + 6;

    if (!in->ok) {
        text_l(tx, ud_baseline(ty, line, bpx), problem_line(in->problem),
               C_DANGER_TEXT, UD_SANS, bpx);
        text_l(tx, ud_baseline(ty + line, line, bpx),
               problem_hint(in->problem), C_DIM, UD_SANS, bpx);
        return;                        /* not a way that can be picked */
    }
    static const char *const beside[3] = {
        "Onto the EFI partition that is already there.",
        "Nothing else on the disk changes; you choose",
        "the system each time the computer starts."
    };
    static const char *const all[3] = {
        "Everything on this disk is erased, the other",
        "system with it, and ThreadOS gets the whole",
        "disk."
    };
    const char *const *body = danger ? all : beside;
    for (int i = 0; i < 3; i++)
        text_l(tx, ud_baseline(ty + i * line, line, bpx), body[i], C_SUB,
               UD_SANS, bpx);
    hot_add(x, y, w, h, danger ? H_WHOLE : H_BESIDE);
}

/* "Disk AHCI, 800 MB", and which of several */
static void disk_line(int base, int px, int with_mode)
{
    char line[128];
    int at = 0;
    line[0] = '\0';
    if (with_mode)
        at = add(line, add(line, 0, chosen == INST_WHOLE
                                        ? L("The whole disk", "Cały dysk")
                                        : chosen == INST_FRESH
                                        ? L("ThreadOS afresh",
                                            "ThreadOS od nowa")
                                        : L("Beside the other system",
                                            "Obok innego systemu")),
                 " · ");
    at = add(line, at, L("Disk ", "Dysk "));
    at = add(line, at, side.disk_name);
    at = add_size_mib(line, add(line, at, ", "), side.disk_mib);
    if (side.disks > 1) {
        at = addnum(line, add(line, at, " · "), side.disk + 1);
        addnum(line, add(line, at, " / "), side.disks);
    }
    centre_d(base, line, C_SUB, UD_SANS, px);
    /* another disk: a chip after the line, when there is another */
    if (side.disks > 1 && !with_mode) {
        int w = ud_width(line, UD_SANS, px);
        int x = (cw + w) / 2 + 14, cpx = M(SMALL_PX);
        int bw = ud_width_l("Another disk", UD_SANS, cpx) + 24, bh = px + 12;
        ud_round(win, x, base - px - 3, bw, bh, 8, C_BTN_LINE);
        ud_round(win, x + 1, base - px - 2, bw - 2, bh - 2, 7, C_BTN);
        text_l(x + 12, ud_baseline(base - px - 3, bh, cpx), "Another disk",
               C_TEXT, UD_SANS, cpx);
        hot_add(x, base - px - 3, bw, bh, H_DISK);
    }
}

/* Under the cards, when this disk has a partition of ours from an
   earlier installation: beside the other system as the card says, and
   that partition emptied as well - the one way to see the Welcome
   again without taking the other system's disk. Installed beside, the
   old partition keeps its accounts, and the new system starts at their
   lock screen. Returns how tall it is, 0 when it is not there. */
static int fresh_row(int x, int y, int w)
{
    if (!fresh.ok)
        return 0;
    int on = chosen == INST_FRESH, h = big ? 60 : 46, pad = big ? 18 : 12;
    int tpx = big ? 15 : 13, bpx = M(SMALL_PX), box = big ? 20 : 16;
    ud_round(win, x, y, w, h, 14, on ? C_DANGER : C_CARD_LINE);
    ud_round(win, x + 2, y + 2, w - 4, h - 4, 12, on ? 0x1E1215 : C_CARD);
    int bx = x + pad, by = y + (h - box) / 2;
    ud_round(win, bx, by, box, box, 5, on ? C_DANGER : C_RING_OFF);
    if (on) {
        /* a tick, as the done screen's, in sixteenths of a pixel */
        ud_line(win, bx + box * 5 / 20, by + box * 10 / 20,
                bx + box * 9 / 20, by + box * 14 / 20, 2 * 16, 0xFFFFFF);
        ud_line(win, bx + box * 9 / 20, by + box * 14 / 20,
                bx + box * 15 / 20, by + box * 6 / 20, 2 * 16, 0xFFFFFF);
    } else {
        ud_round(win, bx + 2, by + 2, box - 4, box - 4, 3, C_CARD);
    }
    int tx = bx + box + 14, top = y + (h - (tpx + 6 + bpx)) / 2;
    text_l(tx, top + tpx, "Start ThreadOS afresh",
           on ? C_DANGER_TEXT : C_TEXT, UD_BOLD, tpx);
    /* which partition, at the right: it is the one thing on the disk
       this changes beyond the card's way */
    char which[48];
    int at = add(which, 0, "ThreadOS · #");
    at = addnum(which, at, fresh.ours_index);
    add_size_mib(which, add(which, at, " · "), fresh.ours_mib);
    int ww = ud_width(which, UD_MONO, bpx);
    text_d(x + w - pad - ww, top + tpx, which, on ? C_DANGER_TEXT : C_DIM,
           UD_MONO, bpx);
    ud_clip(win, tx, y, x + w - pad - tx, h);
    text_l(tx, top + tpx + 6 + bpx,
           "Its partition is emptied: accounts, settings and files. It starts again at the Welcome.",
           on ? C_DANGER_TEXT : C_QUIET, UD_SANS, bpx);
    ud_unclip(win);
    hot_add(x, y, w, h, H_FRESH);
    return h;
}

static void draw_where(void)
{
    char line[96];
    brand();
    stepper(0, 0);
    heading("Where should ThreadOS go?", C_TEXT);
    disk_line(M(SUB_BASE), M(SUB_PX), 0);

    int mw = M(MODE_W), gap = big ? 24 : 16;
    if (2 * mw + gap > cw - 2 * M(EDGE))
        mw = (cw - 2 * M(EDGE) - gap) / 2;
    int mh = big ? 128 : 100, my = M(MODE_Y), mx = (cw - 2 * mw - gap) / 2;
    mode_card(mx, my, mw, mh, INST_ALONGSIDE);
    mode_card(mx + mw + gap, my, mw, mh, INST_WHOLE);

    /* the disk, now and after: one bar each, the same scale */
    int pw = WIDE < cw - 2 * M(EDGE) ? WIDE : cw - 2 * M(EDGE);
    int px = (cw - pw) / 2, py = my + mh + (big ? 30 : 14);
    int fr = fresh_row(px, my + mh + (big ? 12 : 10), pw);
    if (fr)
        py = my + mh + (big ? 12 : 10) + fr + (big ? 16 : 12);
    int pad = big ? 22 : 14, lpx = M(SMALL_PX), bh = M(BAR_H);
    int ph = 2 * pad + 2 * (lpx + 6 + bh) + (big ? 18 : 10) + M(BODY_LINE) + 6;
    ud_round(win, px, py, pw, ph, 16, C_PANEL_LINE);
    ud_round(win, px + 1, py + 1, pw - 2, ph - 2, 15, C_PANEL);
    int x = px + pad + 2, w = pw - 2 * pad - 4, y = py + pad;
    text_l(x, y + lpx, "NOW", C_DIM, UD_BOLD, lpx);
    y += lpx + 6;
    disk_bar(&side, x, y, w, 0);
    y += bh + (big ? 18 : 10);
    text_l(x, y + lpx, "AFTER", C_DIM, UD_BOLD, lpx);
    y += lpx + 6;
    int bpx = M(BODY_PX), base = y + bh + bpx + (big ? 14 : 10);
    if (chosen < 0) {
        ud_stitch(win, x, y, w, 0, C_OFF_LINE);
        ud_stitch(win, x, y + bh - UD_STITCH_W, w, 0, C_OFF_LINE);
        ud_clip(win, x + 6, y, w - 12, bh);
        text_l(x + 10, ud_baseline(y, bh, M(SMALL_PX)),
               "Pick one of the two ways above", C_FAINT, UD_SANS,
               M(SMALL_PX));
        ud_unclip(win);
    } else {
        disk_bar(&side, x, y, w, 1);
        if (chosen == INST_FRESH) {
            ud_disc(win, x, base - bpx / 2 - 3, 8, C_DANGER);
            text_l(x + 16, base,
                   "ThreadOS's partition is emptied; the other system still starts.",
                   C_DANGER_TEXT, UD_BOLD, bpx);
        } else if (chosen == INST_WHOLE) {
            /* the count only when there is a table to count in: a disk
               of one file system has no partitions, and "0" would say
               there is nothing to lose */
            int at = add(line, 0, L("Everything on this disk will be erased",
                                    "Wszystko na tym dysku zostanie usunięte"));
            if (side.parts)
                addnum(line, add(line, at, L(" - partitions: ",
                                             " — partycje: ")),
                       side.parts);
            ud_disc(win, x, base - bpx / 2 - 3, 8, C_DANGER);
            text_d(x + 16, base, line, C_DANGER_TEXT, UD_BOLD, bpx);
        } else {
            text_l(x, base,
                   "The EFI partition gets ThreadOS beside what it holds, so the other system still starts.",
                   C_QUIET, UD_SANS, bpx);
        }
    }

    struct button b[2] = {
        { "Back", H_BACK, B_SECOND },
        { "See what will be written", H_NEXT,
          chosen < 0 ? B_NOT : chosen == INST_ALONGSIDE ? B_GO : B_DANGER }
    };
    bottom_buttons(b, 2);
}

/* --- what will change --------------------------------------------------- */

struct item {
    const char *what;              /* a label, or ... */
    char what_d[40];               /* ... a name, when there is no label */
    const char *pre;               /* the line under it: words, then ... */
    char where[64];                /* ... a name, a path, a size */
    int red;
};

#define ITEMS 8
static struct item wr[ITEMS], kp[ITEMS];
static int nwr, nkp;

static struct item *new_item(struct item *list, int *n, const char *what,
                             const char *pre)
{
    if (*n >= ITEMS)
        return &list[ITEMS - 1];
    struct item *it = &list[(*n)++];
    it->what = what;
    it->what_d[0] = '\0';
    it->pre = pre;
    it->where[0] = '\0';
    it->red = 0;
    return it;
}

/* The lists of what will be written and what will not be touched, from
   the plan the kernel made - the same files, the same partitions */
static void make_lists(void)
{
    const struct install_info *in = plan();
    struct item *it;
    int at;
    nwr = nkp = 0;

    if (chosen == INST_WHOLE) {
        uint32_t esp = in->free_kib / 1024;
        it = new_item(wr, &nwr, "Everything on this disk is erased", 0);
        if (in->parts)
            addnum(it->where, add(it->where, 0, L("partitions: ", "partycje: ")),
                   in->parts);
        else
            add(it->where, 0, L("whatever file system it holds",
                                "z systemem plików, który na nim jest"));
        it->red = 1;
        it = new_item(wr, &nwr, "A new partition table (GPT)", 0);
        at = add(it->where, 0, in->disk_name);
        at = add(it->where, at, " · ");
        add_size_mib(it->where, at, in->disk_mib);
        it = new_item(wr, &nwr, "An EFI partition (FAT32)", 0);
        add_size_mib(it->where, 0, esp);
        it = new_item(wr, &nwr, "The ThreadOS partition (TFS4)", 0);
        add_size_mib(it->where, 0, in->disk_mib - esp);
    } else {
        if (chosen == INST_FRESH) {
            it = new_item(wr, &nwr, "ThreadOS's partition is emptied", 0);
            at = add(it->where, 0, "#");
            at = addnum(it->where, at, in->ours_index);
            at = add(it->where, at, " · ");
            at = add_size_mib(it->where, at, in->ours_mib);
            add(it->where, at, L(" · its accounts, settings and files",
                                 " · konta, ustawienia i pliki"));
            it->red = 1;
        }
        it = new_item(wr, &nwr, "threadboot, the loader", 0);
        at = add(it->where, 0, "#");
        at = addnum(it->where, at, in->esp_index);
        at = add(it->where, at, " /EFI/ThreadOS/BOOTX64.EFI · ");
        add_size_bytes(it->where, at, in->loader_size);
    }
    it = new_item(wr, &nwr, "The system: the kernel and the initrd", 0);
    at = add(it->where, 0, "/EFI/ThreadOS · ");
    add_size_bytes(it->where, at, in->kernel_size + in->initrd_size);
    if (in->apps_size) {
        if (in->apps) {
            it = new_item(wr, &nwr, "The application packages", 0);
            at = add(it->where, 0, "/EFI/ThreadOS/apps · ");
            add_size_bytes(it->where, at, in->apps_size);
        } else {
            it = new_item(wr, &nwr, "The application packages",
                          chosen == INST_WHOLE
                              ? "the packages do not fit - the disk is too small"
                              : "no room - left out");
        }
    }
    if (chosen != INST_WHOLE && in->fallback_free) {
        it = new_item(wr, &nwr, "The fallback loader", 0);
        add(it->where, 0, "/EFI/BOOT/BOOTX64.EFI");
    }
    new_item(wr, &nwr, "A boot entry, ThreadOS",
             chosen == INST_WHOLE ? "first in the firmware's boot menu"
                                  : "in the firmware's boot menu");

    if (chosen != INST_WHOLE) {
        int shown = 0;
        for (int i = 0; i < (int)in->listed && shown < 2; i++) {
            const struct install_part *p = &in->part[i];
            if (is_esp(p) || !p->size_mib ||
                (chosen == INST_FRESH && i == (int)in->ours_index - 1))
                continue;
            it = new_item(kp, &nkp, 0, "Not read, not moved, not resized");
            part_name(p, it->what_d);
            at = add(it->what_d, len(it->what_d), ", ");
            add_size_mib(it->what_d, at, p->size_mib);
            shown++;
        }
        new_item(kp, &nkp, "The files on the EFI partition",
                 "Every one stays as it is");
        if (!in->fallback_free) {
            it = new_item(kp, &nkp, 0, "Somebody else's - it stays");
            add(it->what_d, 0, "/EFI/BOOT/BOOTX64.EFI");
        }
    }
    if (in->disks > 1)
        new_item(kp, &nkp, "The other disks", "Only this one is written to");
    new_item(kp, &nkp, "The stick", "It stays as it is and can install again");
}

static void list_card(int x, int y, int w, int h, int ih, const char *title,
                      uint32_t tc, const struct item *list, int n, int keep)
{
    int pad = big ? 22 : 14, left = big ? 46 : 34, hpx = M(SMALL_PX);
    int wpx = big ? 14 : 12, mpx = M(SMALL_PX);
    ud_round(win, x, y, w, h, 16, C_CARD_LINE);
    ud_round(win, x + 1, y + 1, w - 2, h - 2, 15, C_CARD);
    text_l(x + pad, y + pad + hpx - 2, title, tc, UD_BOLD, hpx);
    int top = y + pad + hpx + (big ? 14 : 10), dot = big ? 12 : 10;
    int lx = x + left - (left - pad) / 2 - 1;
    /* the thread through the items: solid for what is woven in, dashed
       for what is left alone */
    if (n > 1) {
        if (keep)
            ud_stitch(win, lx, top + dot / 2, (n - 1) * ih, 1, C_GOOD);
        else
            ud_fill(win, lx, top + dot / 2, 2, (n - 1) * ih, C_ACCENT);
    }
    for (int i = 0; i < n; i++) {
        const struct item *it = &list[i];
        int iy = top + i * ih, dx = lx + 1 - dot / 2;
        uint32_t c = it->red ? C_DANGER : keep ? C_GOOD : C_ACCENT;
        ud_disc(win, dx, iy, dot, c);
        if (keep)
            ud_disc(win, dx + 2, iy + 2, dot - 4, C_CARD);
        int tx = x + left;
        ud_clip(win, tx, iy - 4, x + w - pad - tx, ih);
        int base = iy + wpx - 2;
        if (it->what)
            text_l(tx, base, it->what, it->red ? C_DANGER_TEXT : C_TEXT,
                   UD_BOLD, wpx);
        else
            text_d(tx, base, it->what_d, C_TEXT, UD_BOLD, wpx);
        base += mpx + (big ? 7 : 5);
        int px = tx;
        if (it->pre)
            px = text_l(px, base, it->pre, it->red ? C_DANGER_TEXT : C_QUIET,
                        UD_SANS, mpx);
        if (it->where[0])
            text_d(px, base, it->where, it->red ? C_DANGER_TEXT : C_QUIET,
                   it->pre || it->red ? UD_SANS : UD_MONO, mpx);
        ud_unclip(win);
    }
}

static void field(int x, int y, int w, int h, const char *s, uint32_t line,
                  const char *hint)
{
    int px = big ? 18 : 15;
    ud_round(win, x, y, w, h, 8, C_FIELD);
    ud_fill(win, x + 4, y + h - 2, w - 8, 2, line);
    if (s[0]) {
        int tw = ud_width(s, UD_MONO, px);
        text_d(x + (w - tw) / 2, ud_baseline(y, h, px), s, C_TEXT, UD_MONO,
               px);
        ud_fill(win, x + (w + tw) / 2 + 2, y + h / 4, 2, h / 2, C_TEXT);
    } else {
        int tw = ud_width(hint, UD_MONO, px);
        text_d(x + (w - tw) / 2, ud_baseline(y, h, px), hint, C_RING_OFF,
               UD_MONO, px);
        ud_fill(win, x + (w - tw) / 2 - 3, y + h / 4, 2, h / 2, C_ACCENT);
    }
}

static const char *the_word(void)
{
    return chosen == INST_ALONGSIDE ? "YES" : "ERASE";
}

static int word_typed(void)
{
    const char *want = the_word();
    int i = 0;
    for (; want[i]; i++)
        if (typed[i] != want[i])
            return 0;
    return typed[i] == '\0';
}

static void draw_check(void)
{
    brand();
    stepper(1, 0);
    heading("This is everything that will change", C_TEXT);
    disk_line(M(SUB_BASE), M(SUB_PX), 1);

    int full = 924 < cw - 2 * M(EDGE) ? 924 : cw - 2 * M(EDGE);
    int gap = big ? 24 : 12, lw = (full - gap) * 5 / 9, rw = full - gap - lw;
    int x = (cw - full) / 2, y = M(LIST_Y), ih = M(ITEM_H);
    int rows = nwr > nkp ? nwr : nkp;
    int fh = M(FIELD_H), fw = M(FIELD_W), ph = fh + 2 * (big ? 18 : 12);
    int head = (big ? 22 : 14) * 2 + M(SMALL_PX) + (big ? 14 : 10) -
               (big ? 10 : 8);
    /* A laptop's 768 lines are fewer than the design's 900: the whole
       disk's seven items move closer together rather than run into the
       buttons */
    int room = ch - M(BTN_BOTTOM) - M(BTN_H) - (big ? 26 : 18) - y - ph -
               (big ? 26 : 12) - head - (big ? 26 : 18);
    if (rows && rows * ih > room)
        ih = room / rows > ITEM_H_S ? room / rows : ITEM_H_S;
    int h = head + rows * ih;
    list_card(x, y, lw, h, ih, "WILL BE WRITTEN", C_ACCENT_TEXT, wr, nwr, 0);
    list_card(x + lw + gap, y, rw, h, ih, "WILL NOT BE TOUCHED", C_GOOD_TEXT,
              kp, nkp, 1);

    /* the word, or - when the kernel said no - the password */
    int py = y + h + (big ? 26 : 12), pad = big ? 22 : 14;
    ud_round(win, x, py, full, ph, 16, C_PANEL_LINE);
    ud_round(win, x + 1, py + 1, full - 2, ph - 2, 15, C_PANEL);
    int lpx = big ? 14 : 12, spx = M(SMALL_PX);
    int top = py + (ph - (lpx + 8 + spx)) / 2;
    const char *title, *sub;
    uint32_t line;
    if (state == S_PASS) {
        title = "You have to be admin";
        sub = "The kernel refused the write. Give the admin password and press Enter.";
        char stars[24];
        int n = plen < 20 ? plen : 20;
        for (int i = 0; i < n; i++)
            stars[i] = '*';
        stars[n] = '\0';
        field(x + full - pad - fw, py + (ph - fh) / 2, fw, fh, stars,
              C_ACCENT, "");
    } else {
        int ok = word_typed();
        title = chosen == INST_WHOLE
                    ? "Type ERASE, in capitals, to erase the disk and install"
                    : chosen == INST_FRESH
                    ? "Type ERASE, in capitals, to empty ThreadOS's partition and install"
                    : "Type YES, in capitals, to install";
        sub = "A word instead of a click: clicks are how disks get written over.";
        line = ok ? C_GOOD : tlen ? C_SAFFRON : C_ACCENT;
        field(x + full - pad - fw, py + (ph - fh) / 2, fw, fh, typed, line,
              the_word());
    }
    text_l(x + pad, top + lpx, title, C_TEXT, UD_BOLD, lpx);
    text_l(x + pad, top + lpx + 8 + spx, sub, C_QUIET, UD_SANS, spx);
    if (note)
        centre_l(py + ph + (big ? 26 : 18), note, C_DANGER_TEXT, UD_BOLD,
                 M(BODY_PX));

    if (state == S_PASS) {
        struct button b[1] = { { "Give up", H_GIVE_UP, B_SECOND } };
        bottom_buttons(b, 1);
        return;
    }
    struct button b[2] = {
        { "Back", H_BACK, B_SECOND },
        { chosen == INST_ALONGSIDE ? "Install" : "Erase and install", H_GO,
          !word_typed() ? B_NOT : chosen == INST_ALONGSIDE ? B_GO : B_DANGER }
    };
    bottom_buttons(b, 2);
}

/* --- writing ------------------------------------------------------------ */

/* What each step is, in words; the kernel's own names for them are the
   paths, which the list of what will be written has already shown */
static const char *step_what(int n)
{
    static const char *const besides[INST_STEPS] = {
        "A directory for ThreadOS",
        "threadboot, the loader",
        "The kernel",
        "The initrd",
        "The application packages",
        "The fallback loader",
        "The boot entry"
    };
    static const char *const first[3] = {
        "The partition table (GPT)",
        "The EFI partition (FAT32)",
        "The ThreadOS partition (TFS4)"
    };
    if (chosen == INST_WHOLE) {
        if (n < 3)
            return first[n < 0 ? 0 : n];
        n -= 3;
    }
    if (chosen == INST_FRESH) {
        if (n == 0)
            return "The ThreadOS partition, emptied";
        n -= 1;
    }
    return besides[n >= 0 && n < INST_STEPS ? n : 0];
}

static void loom(int x, int y, int w, int h, int pct)
{
    ud_round(win, x, y, w, h, 10, C_PANEL);
    ud_clip(win, x + 3, y, w - 6, h);
    for (int xx = x + 3; xx < x + w - 3; xx += 6)
        ud_fill_a(win, xx, y, 2, h, C_ACCENT, 115);
    int fill = (w - 6) * pct / 100;
    woven(x + 3, y, fill, h);
    ud_unclip(win);
    if (pct > 0 && pct < 100) {
        int sx = x + 3 + fill;
        ud_fill_a(win, sx - 3, y - 4, 7, h + 8, 0xFFFFFF, 50);
        ud_fill(win, sx - 1, y - 4, 3, h + 8, 0xFFFFFF);
    }
}

static void draw_work(int failed)
{
    char line[48];
    const struct install_info *in = plan();
    int total = (int)in->steps, done = failed ? failed_at : step;
    /* the step under way counts with the part of it that is done */
    int now_part = !failed && part > 0 && done < total ? part : 0;
    int pct = total ? (done * 1000 + now_part) / (total * 10) : 0;

    brand();
    stepper(failed ? 2 : state == S_DONE ? 3 : 2, failed);

    if (failed) {
        heading("It did not work", C_DANGER_TEXT);
    } else {
        int ppx = M(PCT_PX), spx = ppx * 5 / 8;
        line[0] = '\0';
        addnum(line, 0, (uint32_t)pct);
        int w = ud_width(line, UD_BOLD, ppx) + ud_width(" %", UD_BOLD, spx);
        int x = text_d((cw - w) / 2, M(PCT_BASE), line, C_TEXT, UD_BOLD, ppx);
        text_d(x, M(PCT_BASE), " %", C_DIM, UD_BOLD, spx);
    }
    char of[96];
    int at = add(of, 0, failed ? L("Stopped at step ", "Zatrzymano na kroku ")
                               : L("Weaving ThreadOS onto the disk · step ",
                                   "Tkanie ThreadOS na dysku · krok "));
    at = addnum(of, at, (uint32_t)(done < total ? done + 1 : total));
    addnum(of, add(of, at, " / "), (uint32_t)total);
    if (!failed_swap)
        centre_d(M(SUB_BASE) + (failed ? 0 : 6), of, C_SUB, UD_SANS,
                 M(SUB_PX));

    int lw = WIDE < cw - 2 * M(EDGE) ? WIDE : cw - 2 * M(EDGE);
    loom((cw - lw) / 2, M(LOOM_Y), lw, M(LOOM_H), pct);

    /* the steps, on a thread: the ones done, the one now, the next */
    int gw = big ? 560 : 480, gx = (cw - gw) / 2 + 28, gy = M(LOG_Y);
    int row = M(LOG_ROW), dot = big ? 14 : 12, wpx = big ? 14 : 12;
    int mpx = M(SMALL_PX);
    if (failed && failed_swap) {
        /* Not a broken disk, and not something a retry mends: memory
           has to be freed first, and saying how is the whole help */
        static const char *const why[4] = {
            "Programs' memory lies in this disk's swap file,",
            "and there is not enough free RAM to take it back.",
            "Close a program or restart, then try again.",
            "Nothing was written."
        };
        for (int i = 0; i < 4; i++)
            centre_l(gy + i * row + wpx, why[i], i == 3 ? C_TEXT : C_SUB,
                     UD_SANS, wpx);
    } else {
        int lx = gx - 28 + dot / 2;
        if (total > 1) {
            int mid = done < total ? done : total - 1;
            ud_fill(win, lx, gy + dot / 2, 2, mid * row, C_ACCENT);
            ud_fill(win, lx, gy + dot / 2 + mid * row, 2,
                    (total - 1 - mid) * row, C_BTN_LINE);
        }
        for (int i = 0; i < total; i++) {
            int iy = gy + i * row;
            int now = i == done, past = i < done, bad = failed && now;
            uint32_t ring = bad ? C_DANGER : past || now ? C_ACCENT : C_RING_OFF;
            ud_disc(win, lx + 1 - dot / 2, iy, dot, ring);
            ud_disc(win, lx + 3 - dot / 2, iy + 2, dot - 4,
                    past ? C_ACCENT : now ? (bad ? C_DANGER : 0xFFFFFF) : C_BG);
            int base = iy + dot - 2;
            text_l(gx, base, step_what(i), now || past ? C_TEXT : C_FAINT,
                   now ? UD_BOLD : UD_SANS, wpx);
            const char *meta = past ? "done" : now ? (bad ? "failed" : "writing")
                                                   : "next";
            uint32_t mc = bad ? C_DANGER_TEXT : now ? C_ACCENT_TEXT : C_FAINT;
            /* and, for a step that says how far it is, how far: the
               format of a laptop's partition is minutes of 'writing'.
               One piece, as every line with a number in it (L) */
            if (now && !bad && part >= 0) {
                char how[24];
                addnum(how, add(how, 0, L("writing ", "zapis ")),
                       (uint32_t)(part / 10));
                add(how, len(how), "%");
                text_d(gx + gw - 28 - ud_width(how, UD_MONO, mpx), base, how,
                       mc, UD_MONO, mpx);
                continue;
            }
            text_l(gx + gw - 28 - ud_width_l(meta, UD_MONO, mpx), base, meta,
                   mc, UD_MONO, mpx);
        }
    }

    if (failed) {
        if (!failed_swap)
            centre_l(gy + total * row + (big ? 20 : 14),
                     "Nothing beyond the steps above was written - and nothing of anybody else's was touched.",
                     C_SUB, UD_SANS, M(BODY_PX));
        struct button b[1] = { { "Look again", H_AGAIN, B_GO } };
        bottom_buttons(b, 1);
        return;
    }
    int bpx = big ? 14 : 12, base = ch - M(BTN_BOTTOM) - (big ? 14 : 4);
    int w = ud_width_l("Do not switch the computer off or pull the stick out.",
                       UD_BOLD, bpx);
    ud_disc(win, (cw - w) / 2 - 18, base - bpx / 2 - 3, 8, C_DANGER);
    text_l((cw - w) / 2, base,
           "Do not switch the computer off or pull the stick out.",
           C_DANGER_TEXT, UD_BOLD, bpx);
}

/* --- done ---------------------------------------------------------------- */

static void draw_done(void)
{
    const struct install_info *in = plan();
    int wipe = chosen == INST_WHOLE;
    warp(0);
    /* the warp, now woven: two threads across */
    int y0 = ch * 700 / 900, y1 = ch * 740 / 900;
    ud_thread(win, -20, y0, cw * 300 / 1440, y0 - ch * 60 / 900,
              cw * 520 / 1440, y0 + ch * 60 / 900, cw / 2, y0, 48,
              C_ACCENT, 180);
    ud_thread(win, cw / 2, y0, cw * 940 / 1440, y0 - ch * 60 / 900,
              cw * 1160 / 1440, y0 - ch * 80 / 900, cw + 20, y0 - ch * 20 / 900,
              48, C_ACCENT, 180);
    ud_thread(win, -20, y1, cw * 300 / 1440, y1 - ch * 40 / 900,
              cw * 540 / 1440, y1 + ch * 60 / 900, cw / 2, y1, 32, C_PINK,
              115);
    ud_thread(win, cw / 2, y1, cw * 960 / 1440, y1 - ch * 40 / 900,
              cw * 1180 / 1440, y1 - ch * 60 / 900, cw + 20, y1 - ch * 20 / 900,
              32, C_PINK, 115);

    brand();
    stepper(3, 0);

    int d = big ? 80 : 56, cx = cw / 2, top = big ? 118 : 74;
    for (int g = 2; g >= 1; g--) {
        int e = g * d / 8;
        rrect_a(cx - d / 2 - e, top - e, d + 2 * e, d + 2 * e, d / 2 + e,
                C_GOOD, 18);
    }
    ud_disc(win, cx - d / 2, top, d, C_GOOD);
    /* a tick, a sixteenth of the circle thick (ud_line counts in
       sixteenths of a pixel) */
    ud_line(win, cx - d * 14 / 80, top + d / 2, cx - d * 4 / 80,
            top + d / 2 + d * 10 / 80, d, 0xFFFFFF);
    ud_line(win, cx - d * 4 / 80, top + d / 2 + d * 10 / 80,
            cx + d * 15 / 80, top + d / 2 - d * 11 / 80, d, 0xFFFFFF);

    int hpx = big ? 40 : 26, hb = top + d + (big ? 18 : 12) + hpx * 3 / 4;
    centre_l(hb, "ThreadOS is on this computer", C_TEXT, UD_BOLD, hpx);
    int spx = M(SUB_PX), sb = hb + (big ? 36 : 26);
    const char *a, *b = 0;
    if (entry_made) {
        a = wipe ? "It starts first. Pull the stick out and restart."
                 : "It is in the boot menu, beside the other system.";
        if (!wipe)
            b = "Pull the stick out and restart.";
    } else if (in->fallback_free) {
        a = "This computer will start it from the disk.";
        b = "Pull the stick out and restart.";
    } else {
        a = "The files are on the EFI partition. Add an entry in the firmware";
        b = "pointing at /EFI/ThreadOS/BOOTX64.EFI.";
    }
    centre_l(sb, a, C_SUB, UD_SANS, spx);
    if (b)
        centre_l(sb + spx + 8, b, C_SUB, UD_SANS, spx);

    /* the boot menu, as the firmware will show it */
    int mw = big ? 520 : 440, rh = big ? 48 : 38, mx = (cw - mw) / 2;
    int other = !wipe && in->parts > 1;
    int rows = 1 + (other || (wipe && in->disks > 1));
    int my = sb + spx + 8 + (big ? 30 : 18);
    int mh = 16 + rows * rh;
    ud_round(win, mx, my, mw, mh, 16, C_CARD_LINE);
    ud_round(win, mx + 1, my + 1, mw - 2, mh - 2, 15, C_CARD);
    int ry = my + 8, rpx = big ? 15 : 13, tpx = M(SMALL_PX);
    ud_round(win, mx + 8, ry, mw - 16, rh, 10, C_ROW_ON);
    ud_disc(win, mx + 22, ry + rh / 2 - 3, 6, C_ACCENT);
    ud_round(win, mx + 36, ry + (rh - 22) / 2, 22, 22, 6, C_ACCENT);
    text_d(mx + 70, ud_baseline(ry, rh, rpx), "ThreadOS", C_TEXT, UD_BOLD, rpx);
    const char *where = !entry_made ? (in->fallback_free ? "starts from the disk"
                                                         : "add it in the firmware")
                        : wipe ? "starts first" : "in the boot menu";
    int ww = ud_width_l(where, UD_SANS, tpx);
    text_l(mx + mw - 22 - ww, ud_baseline(ry, rh, tpx), where, C_ACCENT_TEXT,
           UD_SANS, tpx);
    if (rows > 1) {
        ry += rh;
        ud_round(win, mx + 36, ry + (rh - 22) / 2, 22, 22, 6, C_PART_ESP);
        const char *who = wipe ? "The other disks" : "Another system";
        text_l(mx + 70, ud_baseline(ry, rh, rpx), who, C_PART_TEXT, UD_SANS,
               rpx);
        ww = ud_width_l("untouched", UD_SANS, tpx);
        text_l(mx + mw - 22 - ww, ud_baseline(ry, rh, tpx), "untouched",
               C_DIM, UD_SANS, tpx);
    }
    centre_l(my + mh + (big ? 28 : 20),
             wipe ? "No other disk was written to - only this one."
                  : "Nothing of anybody else's was touched.",
             C_DIM, UD_SANS, M(BODY_PX));

    struct button bt[2] = {
        { "Keep trying it", H_KEEP, B_SECOND },
        { "Restart now", H_RESTART, B_GO }
    };
    bottom_buttons(bt, 2);
}

static void draw(void)
{
    big = cw >= BIG_MIN_W && ch >= BIG_MIN_H;
    nhot = 0;
    ud_hold(win, 1);
    ud_fill(win, 0, 0, cw, ch, C_BG);
    switch (state) {
    case S_START: draw_start(); break;
    case S_WHERE: draw_where(); break;
    case S_CHECK:
    case S_PASS:  draw_check(); break;
    case S_WORK:  draw_work(0); break;
    case S_DONE:  draw_done(); break;
    default:      draw_work(1); break;
    }
    ud_hold(win, 0);
}

/* --- doing it ----------------------------------------------------------- */

/* Both ways, looked at afresh - the beside one last but for the one
   chosen, because the kernel's plan is the last look's */
static void look_both(void)
{
    sys_install_look(INST_WHOLE, disk, &whole);
    sys_install_look(INST_FRESH, disk, &fresh);
    sys_install_look(INST_ALONGSIDE, disk, &side);
    disk = (int)side.disk;
    if (!fresh.ok)
        afresh = 0;
    if ((chosen == INST_ALONGSIDE || chosen == INST_FRESH) && !side.ok)
        chosen = -1;
    if (chosen == INST_WHOLE && !whole.ok)
        chosen = -1;
    if (chosen < 0 && side.ok)
        chosen = INST_ALONGSIDE;
    if (chosen == INST_ALONGSIDE || chosen == INST_FRESH)
        chosen = afresh ? INST_FRESH : INST_ALONGSIDE;
}

static void forget_word(void)
{
    tlen = 0;
    typed[0] = '\0';
    note = 0;
}

static void to_where(void)
{
    look_both();
    forget_word();
    failed_at = -1;
    failed_swap = 0;
    state = S_WHERE;
}

/* The plan the kernel carries out is the one it was last asked about:
   asked again for the way chosen, right before the first step */
static void begin(void)
{
    struct install_info *in = plan_of(chosen);
    sys_install_look(chosen, disk, in);
    if (!in->ok) {
        state = S_WHERE;
        return;
    }
    step = 0;
    entry_made = 0;
    state = S_WORK;
}

/* A step can be minutes long - the one that formats ThreadOS's
   partition, on a laptop's disk - and a program inside a system call
   draws nothing. So the step goes to a thread of its own, and this
   one, whose window it is (only the thread that made a window may
   draw in it), draws each time the kernel says the step has moved on
   (sys_install_progress). The kernel lets the step's thread do what
   the program may: the kiosk and a password are the program's, not
   one thread's. */
static volatile int stepping, step_rc, step_n;

static void run_step(void *arg)
{
    (void)arg;
    step_rc = sys_install_step(step_n);
    __atomic_store_n(&stepping, 0, __ATOMIC_SEQ_CST);
    sys_exit(0);
}

static int step_drawn(int n)
{
    part = -1;
    step_n = n;
    __atomic_store_n(&stepping, 1, __ATOMIC_SEQ_CST);
    if (sys_thread(run_step, 0) < 0) {
        __atomic_store_n(&stepping, 0, __ATOMIC_SEQ_CST);
        return sys_install_step(n);
    }
    while (__atomic_load_n(&stepping, __ATOMIC_SEQ_CST)) {
        int p = sys_install_progress();
        if (p >= 0 && (part < 0 || p / 10 != part / 10)) {
            part = p;
            draw();
        }
        sys_sleep(50);
    }
    part = -1;
    return step_rc;
}

/* One step, and what its answer means. Failing is one thing; being
   told no is another, and the answer to the second is a password
   rather than a retry. */
static void one_step(void)
{
    int rc = step_drawn(step);
    if (rc == -2) {
        plen = 0;
        pass[0] = '\0';
        note = 0;
        state = S_PASS;
        return;
    }
    if (rc < 0) {
        failed_at = step;
        failed_swap = rc == INST_SWAP_FULL;
        state = S_FAIL;
        return;
    }
    if (step == (int)plan()->steps - 1)
        entry_made = rc == 0;
    step++;
    if (step >= (int)plan()->steps)
        state = S_DONE;
}

static void forget_password(void)
{
    for (int i = 0; i < (int)sizeof(pass); i++)
        pass[i] = 0;
    plen = 0;
}

static void try_password(void)
{
    pass[plen] = '\0';
    if (!plen) {
        note = "an empty password";
        return;
    }
    if (sys_auth(pass) != 0) {
        forget_password();
        note = "wrong password";
        return;
    }
    forget_password();
    note = 0;
    we_authed = 1;
    state = S_WORK;              /* carry on from the step that was refused */
}

static void leave(void)
{
    if (we_authed)
        sys_drop();
    sys_exit(0);
}

static void press(int id)
{
    switch (id) {
    case H_TRY:
    case H_KEEP:
        /* The desktop instead, from the stick - only a right we asked
           for is a right to give back */
        if (sys_kiosk(KIOSK_LEAVE, 0) == 0)
            leave();
        break;
    case H_INSTALL:
        to_where();
        break;
    case H_LANG:
        if (sys_kiosk(KIOSK_LANGUAGE, !polish) == 0)
            polish = !polish;
        break;
    case H_RESTART:
        sys_kiosk(KIOSK_RESTART, 0);
        break;
    case H_OFF:
        sys_kiosk(KIOSK_OFF, 0);
        break;
    case H_BACK:
        if (state == S_WHERE)
            state = S_START;
        else
            to_where();
        break;
    case H_BESIDE:
        chosen = afresh ? INST_FRESH : INST_ALONGSIDE;
        break;
    case H_FRESH:
        /* the row is the beside way's: ticking it picks that card */
        if (fresh.ok) {
            afresh = !(chosen == INST_FRESH);
            chosen = afresh ? INST_FRESH : INST_ALONGSIDE;
        }
        break;
    case H_WHOLE:
        chosen = INST_WHOLE;
        break;
    case H_DISK:
        disk = (int)((side.disk + 1) % (side.disks ? side.disks : 1));
        chosen = -1;
        look_both();
        break;
    case H_NEXT:
        if (chosen >= 0) {
            forget_word();
            make_lists();
            state = S_CHECK;
        }
        break;
    case H_GO:
        if (word_typed())
            begin();
        break;
    case H_AGAIN:
        to_where();
        break;
    case H_GIVE_UP:
        forget_password();
        to_where();
        break;
    }
}

static void key(char c)
{
    if (state == S_CHECK) {
        if (c == '\n' || c == '\r') {
            if (word_typed()) {
                begin();
            } else {
                forget_word();
                note = chosen == INST_ALONGSIDE ? "that is not the word YES"
                                                : "that is not the word ERASE";
            }
        } else if (c == 27) {
            to_where();
        } else if (c == '\b') {
            if (tlen)
                typed[--tlen] = '\0';
            note = 0;
        } else if (c >= 0x20 && c < 0x7F && tlen < (int)sizeof(typed) - 1) {
            typed[tlen++] = c;
            typed[tlen] = '\0';
            note = 0;
        }
    } else if (state == S_PASS) {
        if (c == '\n' || c == '\r')
            try_password();
        else if (c == '\b') {
            if (plen)
                pass[--plen] = 0;
        } else if (c == 27) {
            forget_password();
            to_where();
        } else if (c >= 0x20 && c < 0x7F && plen < (int)sizeof(pass) - 1) {
            pass[plen++] = c;
        }
    } else if (state == S_WHERE) {
        if (c == '\n' || c == '\r')
            press(H_NEXT);
        else if (c == 27)
            state = S_START;
    } else if (state == S_START) {
        if (c == '\n' || c == '\r')
            press(H_INSTALL);
    }
}

void _start(void)
{
    win = (int)win_create(cw, ch, "Installation");
    if (win < 0)
        sys_exit(1);
    ulocale_window_title(win, "Installation", "Instalacja");
    /* In colours while the window is small, and only then the whole
       screen. Both want a run of frames - the screen's is four times
       the window's - and on a machine whose memory programs have
       filled, the larger may not be found: asked the other way round
       the window got the screen in palette bytes, the colours were
       refused at the first thing drawn, and every call after that
       drew nothing on a blank screen. This way a screen that cannot
       be had leaves the window as it is, in the kiosk's frame, drawn. */
    win_truecolour(win);
    /* the whole screen: the size comes back as WEV_SIZE */
    win_full(win, 1);

    polish = ulocale_language_polish();
    int64_t n = sys_initrd_read("version", version, sizeof(version) - 1);
    if (n < 0)
        n = 0;
    version[n] = '\0';
    while (n > 0 && (version[n - 1] == '\n' || version[n - 1] == '\r'))
        version[--n] = '\0';
    struct machstat ms;
    if (sys_machstat(&ms) == 0)
        ram_kib = ms.ram_kib;

    look_both();
    draw();

    for (;;) {
        struct win_event ev;
        int again = 0;

        while (win_poll(win, &ev) == 1) {
            again = 1;
            if (ev.type == WEV_CLOSE) {
                /* Not in the middle of writing. A program that goes
                   away halfway through leaves a file half on the disk,
                   and the two seconds the desktop waits are not enough
                   to finish - so we say we are staying and keep going. */
                if (state == S_WORK) {
                    win_keep(win);
                    continue;
                }
                leave();
            }
            if (ev.type == WEV_SIZE) {
                cw = ev.x;
                ch = ev.y;
                continue;
            }
            if (ev.type == WEV_CLICK) {
                int id = hot_at(ev.x, ev.y);
                if (id)
                    press(id);
                continue;
            }
            if (ev.type == WEV_KEY)
                key((char)ev.val);
        }

        /* One step per turn of the loop, so that the cloth grows and
           the list says which step is being taken */
        if (state == S_WORK) {
            draw();
            one_step();
            again = 1;
        }

        if (again)
            draw();
        sys_sleep(60);
    }
}
