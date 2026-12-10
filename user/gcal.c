/* gcal - a calendar (ring 3)
 *
 * A month at a time, the week starting on Monday as it does here, today
 * on the accent - from the machine's own clock (the RTC), so it is the
 * day the bar says it is. The arrows, or Left and Right, go a month
 * back or forward; a click on the month's name, or Home, comes back to
 * today. A click on a day picks it and the line at the bottom says
 * which day of the week it falls on - which is, most of the time, what
 * a calendar is opened to find out.
 */

#include "udraw.h"
#include "ulocale.h"

static void weave_main(void);

#define W0 300
#define H0 336
#define PAD 14

#define HEAD_BASE 34          /* the month's name */
#define ARROW     28          /* the two arrows, round, at the right */
#define ARROW_Y   14
#define DAYS_Y    52          /* the names of the days */
#define GRID_Y    72          /* the first week */
#define CELL_W    38
#define CELL_H    36
#define FOOT_BASE 322         /* the line at the bottom */

static const char *const months_en[12] = {
    "January", "February", "March", "April", "May", "June", "July",
    "August", "September", "October", "November", "December"
};
static const char *const months_pl[12] = {
    "styczeń", "luty", "marzec", "kwiecień", "maj", "czerwiec", "lipiec",
    "sierpień", "wrzesień", "październik", "listopad", "grudzień"
};
static const char *const months_pl_genitive[12] = {
    "stycznia", "lutego", "marca", "kwietnia", "maja", "czerwca", "lipca",
    "sierpnia", "września", "października", "listopada", "grudnia"
};
static const char *const wdays_en[7] = {
    "Monday", "Tuesday", "Wednesday", "Thursday", "Friday", "Saturday",
    "Sunday"
};
static const char *const wdays_pl[7] = {
    "poniedziałek", "wtorek", "środa", "czwartek", "piątek", "sobota",
    "niedziela"
};
static const char *const wshort_en[7] = { "Mo", "Tu", "We", "Th", "Fr", "Sa",
                                          "Su" };
static const char *const wshort_pl[7] = { "Pn", "Wt", "Śr", "Cz", "Pt", "Sb",
                                          "Nd" };

static int year, month;       /* the month shown, month 1..12 */
static int ty, tm, td;        /* today */
static int picked;            /* a day of the month shown, or 0 */

static int leap(int y)
{
    return (y % 4 == 0 && y % 100 != 0) || y % 400 == 0;
}

static int month_days(int y, int m)
{
    static const int d[12] = { 31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30,
                               31 };
    return m == 2 && leap(y) ? 29 : d[m - 1];
}

/* The day of the week, 0 = Monday (Sakamoto's method, moved a day) */
static int weekday(int y, int m, int d)
{
    static const int t[12] = { 0, 3, 2, 5, 0, 3, 5, 1, 4, 6, 2, 4 };
    if (m < 3)
        y -= 1;
    int sun0 = (y + y / 4 - y / 100 + y / 400 + t[m - 1] + d) % 7;
    return (sun0 + 6) % 7;
}

static int put(char *d, const char *s)
{
    int n = 0;
    while (s[n]) {
        d[n] = s[n];
        n++;
    }
    d[n] = '\0';
    return n;
}

static int put_num(char *d, int v)
{
    char t[8];
    int n = 0, k = 0;
    do {
        t[n++] = (char)('0' + v % 10);
        v /= 10;
    } while (v);
    while (n)
        d[k++] = t[--n];
    d[k] = '\0';
    return k;
}

static int cell_x(int col) { return PAD + col * CELL_W; }
static int cell_y(int row) { return GRID_Y + row * CELL_H; }

static void today(void)
{
    struct utime t;
    sys_time(&t);
    ty = t.year;
    tm = t.month;
    td = t.day;
    year = ty;
    month = tm;
    picked = 0;
}

static void step(int by)
{
    month += by;
    while (month > 12) {
        month -= 12;
        year++;
    }
    while (month < 1) {
        month += 12;
        year--;
    }
    picked = 0;
}

static void draw(int win, int cw, int ch)
{
    int polish = ulocale_language_polish();
    ulocale_window_title(win, "Calendar", "Kalendarz");
    const char *const *months = polish ? months_pl : months_en;
    const char *const *wdays = polish ? wdays_pl : wdays_en;
    const char *const *wshort = polish ? wshort_pl : wshort_en;
    struct ud_look l;
    ud_look(&l);
    ud_fill(win, 0, 0, cw, ch, l.bg);

    char head[32];
    int n = put(head, months[month - 1]);
    head[n++] = ' ';
    put_num(head + n, year);
    ud_text(win, PAD, HEAD_BASE, head, l.text, UD_BOLD, 17);

    /* The two arrows, as chevrons on round buttons */
    for (int k = 0; k < 2; k++) {
        int x = cw - PAD - 2 * ARROW - 6 + k * (ARROW + 6);
        ud_disc(win, x, ARROW_Y, ARROW, l.row);
        int mx = x + ARROW / 2, my = ARROW_Y + ARROW / 2;
        int dx = k == 0 ? 3 : -3;
        ud_line(win, mx + dx, my - 6, mx - dx, my, 28, l.text);
        ud_line(win, mx - dx, my, mx + dx, my + 6, 28, l.text);
    }

    for (int c = 0; c < 7; c++)
        ud_text_mid(win, cell_x(c), DAYS_Y, CELL_W, 16, wshort[c],
                    c == 6 ? l.danger : l.dim, UD_SANS, 11);
    ud_fill(win, PAD, GRID_Y - 3, 7 * CELL_W, 1, l.line);

    int first = weekday(year, month, 1);
    int days = month_days(year, month);
    for (int d = 1; d <= days; d++) {
        int slot = first + d - 1;
        int x = cell_x(slot % 7), y = cell_y(slot / 7);
        int is_today = year == ty && month == tm && d == td;
        int disc = 30;
        int dx = x + (CELL_W - disc) / 2, dy = y + (CELL_H - disc) / 2;
        if (is_today)
            ud_disc(win, dx, dy, disc, l.accent);
        else if (d == picked)
            ud_disc(win, dx, dy, disc, l.row);
        if (d == picked && is_today)
            ud_ring(win, dx - 2, dy - 2, disc + 4, disc + 4, disc / 2 + 2,
                    l.accent);
        char s[4];
        put_num(s, d);
        uint32_t ink = is_today ? l.on_accent
                     : slot % 7 == 6 ? l.danger : l.text;
        ud_text_mid(win, x, y, CELL_W, CELL_H, s, ink,
                    is_today ? UD_BOLD : UD_SANS, 13);
    }

    /* The picked day, said in words */
    if (picked) {
        char line[48];
        int k = put(line, wdays[weekday(year, month, picked)]);
        k += put(line + k, ", ");
        k += put_num(line + k, picked);
        line[k++] = ' ';
        k += put(line + k, polish ? months_pl_genitive[month - 1]
                                   : months[month - 1]);
        line[k++] = ' ';
        put_num(line + k, year);
        ud_text(win, PAD, FOOT_BASE, line, l.text, UD_SANS, UD_PX);
    } else {
        ud_text_l(win, PAD, FOOT_BASE, "A click on a day says what day it is",
                  l.dim, UD_SANS, 11);
    }
}

static void click(int x, int y, int cw)
{
    for (int k = 0; k < 2; k++) {
        int ax = cw - PAD - 2 * ARROW - 6 + k * (ARROW + 6);
        if (x >= ax && x < ax + ARROW && y >= ARROW_Y && y < ARROW_Y + ARROW) {
            step(k == 0 ? -1 : 1);
            return;
        }
    }
    if (y < GRID_Y - 8 && x < cw / 2) {      /* the month's name: today */
        today();
        return;
    }
    if (x < PAD || x >= PAD + 7 * CELL_W || y < GRID_Y)
        return;
    int slot = (y - GRID_Y) / CELL_H * 7 + (x - PAD) / CELL_W;
    int d = slot - weekday(year, month, 1) + 1;
    if (d >= 1 && d <= month_days(year, month))
        picked = d;
}

static void classic_main(void)
{
    int win = (int)win_create(W0, H0, ulocale_language_polish()
                                        ? "Kalendarz" : "Calendar");
    if (win < 0)
        sys_exit(1);
    int cw = W0, ch = H0;
    today();
    draw(win, cw, ch);

    struct ud_look was;
    ud_look(&was);
    int language = ulocale_language_polish();
    int ticks = 0;
    for (;;) {
        int again = 0;
        int current_language = ulocale_language_polish();
        if (current_language != language) {
            language = current_language;
            again = 1;
        }
        struct win_event ev;
        while (win_poll(win, &ev) == 1) {
            if (ev.type == WEV_CLOSE)
                sys_exit(0);
            if (ev.type == WEV_SIZE) {
                cw = ev.x;
                ch = ev.y;
            } else if (ev.type == WEV_CLICK) {
                click(ev.x, ev.y, cw);
            } else if (ev.type == WEV_KEY) {
                char c = (char)ev.val;
                if (c == KEY_LEFT || c == KEY_PGUP)
                    step(-1);
                else if (c == KEY_RIGHT || c == KEY_PGDN)
                    step(1);
                else if (c == KEY_HOME)
                    today();
            }
            again = 1;
        }
        /* Past midnight today is another day */
        if (++ticks >= 50) {
            ticks = 0;
            struct utime t;
            sys_time(&t);
            if (t.day != td || t.month != tm || t.year != ty) {
                ty = t.year;
                tm = t.month;
                td = t.day;
                again = 1;
            }
        }
        struct ud_look now;
        ud_look(&now);
        if (now.dark != was.dark) {
            was = now;
            again = 1;
        }
        if (again)
            draw(win, cw, ch);
        sys_sleep(100);
    }
}

/* ====================================================================
 * Weave: Calendar.dc.html - the week by the hour, the month small at
 * the side, the calendars to show or hide. The events live in
 * ~/.calendar.ics, an iCalendar file (RFC 5545), so what another
 * calendar exported can be read here and what is written here can be
 * read there; the lines of an event this program does not understand
 * (a place, an alarm, a description) are kept and written back.
 * ==================================================================== */

#define WV_W 1240
#define WV_H 720
#define WV_W1 940
#define WV_H1 600

#define WV_SIDE_W 248         /* the side: New event, the month, calendars */
#define WV_SIDE_PAD 16
#define WV_NEW_H 38
#define WV_NEW_PX 14
#define WV_MINI_Y 72          /* the small month's name, its band's top */
#define WV_MINI_PX 14
#define WV_MINI_DOW_Y 100     /* its days' letters */
#define WV_MINI_GRID_Y 122    /* its first week */
#define WV_MINI_CELL 26       /* a day's disc */
#define WV_MINI_ROW 30
#define WV_MINI_ARROW 20
#define WV_CALS_Y 312         /* the dashed line over Calendars */
#define WV_CALS_HEAD 30       /* Calendars: its baseline under the line */
#define WV_CAL_LIST_Y 342     /* the first calendar's row */
#define WV_CAL_ROW 26
#define WV_CAL_PX 13

#define WV_HEAD_H 54          /* the week's name, Today, Day/Week/Month */
#define WV_TITLE_PX 20
#define WV_BTN_H 30
#define WV_BTN_PX 13
#define WV_SEG_H 34
#define WV_DAYS_H 68          /* a day's name and number, its all-day line */
#define WV_DAYNAME_PX 12
#define WV_DAYNUM 28
#define WV_DAYNUM_PX 15
#define WV_DAYNUM_Y 8         /* under the head */
#define WV_ALLDAY_Y 40        /* the all-day chip, under the head */
#define WV_ALLDAY_H 20
#define WV_ALLDAY_PX 11
#define WV_GUTTER 56          /* the hours' column */
#define WV_HOUR_H 52
#define WV_HOUR_PX 11
#define WV_START_HOUR 8
#define WV_EV_PX 12           /* an event's title */
#define WV_EVT_PX 11          /* and its time */
#define WV_MONTH_DOW_H 28     /* Month: the days' names */
#define WV_MCHIP_H 18         /* Month: an event's line in a day */
#define WV_POP_W 280          /* the event, opened */
#define WV_POP_PAD 14
#define WV_POP_TITLE_PX 15
#define WV_POP_PX 12
#define WV_POP_CHIP_H 26
#define WV_POP_BTN_H 30

#define MAX_EV 400
#define MAX_CAL 8
#define TITLE_MAX 96
#define UID_MAX 96
#define CATS_MAX 96
#define TZP_MAX 64
#define EXTRA_MAX 1024
#define OTHER_MAX 8192
#define FILE_MAX (256 * 1024)
#define LINE_MAX 4096

struct event {
    int day;                  /* days since 1970-01-01 */
    int start;                /* minutes after midnight; -1 all day */
    int len;                  /* minutes - or, all day, days */
    int cal;
    int zulu;                 /* its times were written in UTC ('Z') */
    char title[TITLE_MAX];
    char uid[UID_MAX];
    char cats_rest[CATS_MAX]; /* categories after the first, as written */
    char tzp[TZP_MAX];        /* DTSTART's parameters (TZID=...) */
    char extra[EXTRA_MAX];    /* its other lines, unfolded, each with \n */
};

struct calendar {
    char name[32];
    int dye;                  /* UD_INDIGO.. */
    int hidden;
};

static struct event evs[MAX_EV];
static int nev;
static struct calendar cals[MAX_CAL];
static int ncal;
static char other[OTHER_MAX]; /* the calendar's lines that are not events */
static int other_n;
static int readonly;          /* the file holds more than can be kept */
static char ics_path[320];
static char filebuf[FILE_MAX];
static char line[LINE_MAX], raw[LINE_MAX];

static int wv_cw, wv_ch;
static int view = 1;          /* 0 Day, 1 Week, 2 Month */
static int shown;             /* the day the view is about */
static int today_d, now_min;
static int mini_y, mini_m;    /* the small month */
static int top_hour = WV_START_HOUR;
static int sel = -1;          /* the event opened */
static int fresh;             /* ... made just now: no title, and it goes */
static int last_cal;
static int dirty;
static int uid_count;

/* What was drawn where, for the clicks */
struct hit { int x, y, w, h, ev; };
static struct hit hits[MAX_EV];
static int nhits;
static int pop_x, pop_y, pop_h;
static int chip_x[MAX_CAL], chip_y[MAX_CAL], chip_w[MAX_CAL];
static int del_x, done_x, btn_y, btn_w;
static int today_x, today_w;
static int seg_x[4];

static const char *const view_names[3] = { "Day", "Week", "Month" };
static const char *const wd3_en[7] = { "Mon", "Tue", "Wed", "Thu", "Fri",
                                       "Sat", "Sun" };
static const char *const wd1_en[7] = { "M", "T", "W", "T", "F", "S", "S" };
static const char *const wd1_pl[7] = { "P", "W", "\xC5\x9A", "C", "P", "S",
                                       "N" };
static const int cal_dyes[6] = { UD_INDIGO, UD_MADDER, UD_WOAD, UD_SAFFRON,
                                 UD_COCHINEAL, UD_WELD };

#define DASH "\xE2\x80\x93"     /* an en dash, between two times */
#define DOT "\xC2\xB7"

/* --- days --------------------------------------------------------- */

/* Days since 1970-01-01 and back (Howard Hinnant's algorithms) */
static int days_from_civil(int y, int m, int d)
{
    y -= m <= 2;
    int era = (y >= 0 ? y : y - 399) / 400;
    int yoe = y - era * 400;
    int doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    int doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + doe - 719468;
}

static void civil_from_days(int z, int *y, int *m, int *d)
{
    z += 719468;
    int era = (z >= 0 ? z : z - 146096) / 146097;
    int doe = z - era * 146097;
    int yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    int doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    int mp = (5 * doy + 2) / 153;
    *d = doy - (153 * mp + 2) / 5 + 1;
    *m = mp + (mp < 10 ? 3 : -9);
    *y = yoe + era * 400 + (*m <= 2);
}

static int dow(int z) { return ((z % 7) + 10) % 7; }      /* 0 Monday */

/* --- text --------------------------------------------------------- */

static int slen(const char *s)
{
    int n = 0;
    while (s[n])
        n++;
    return n;
}

static void scopy(char *d, const char *s, int cap)
{
    int i = 0;
    while (s[i] && i < cap - 1) {
        d[i] = s[i];
        i++;
    }
    d[i] = '\0';
}

static void sapp(char *d, const char *s, int cap)
{
    int n = slen(d);
    scopy(d + n, s, cap - n);
}

static void sapp_num(char *d, int v, int cap)
{
    char t[16];
    if (v < 0) {
        sapp(d, "-", cap);
        v = -v;
    }
    put_num(t, v);
    sapp(d, t, cap);
}

static void sapp_2(char *d, int v, int cap)
{
    char t[3] = { (char)('0' + v / 10 % 10), (char)('0' + v % 10), 0 };
    sapp(d, t, cap);
}

static int ieq(const char *a, const char *b)    /* names: any case */
{
    for (;; a++, b++) {
        char x = *a, y = *b;
        if (x >= 'a' && x <= 'z')
            x = (char)(x - 32);
        if (y >= 'a' && y <= 'z')
            y = (char)(y - 32);
        if (x != y)
            return 0;
        if (!x)
            return 1;
    }
}

static void say(const char *a, const char *b)
{
    print("[calendar] ");
    print(a);
    print(b);
    print("\n");
}

/* "9:30" */
static void clock_text(char *d, int min, int cap)
{
    min = ((min % 1440) + 1440) % 1440;
    sapp_num(d, min / 60, cap);
    sapp(d, ":", cap);
    sapp_2(d, min % 60, cap);
}

/* "Thu 13 June" */
static void day_text(char *d, int z, int cap)
{
    int y, m, dd;
    civil_from_days(z, &y, &m, &dd);
    int pl = ulocale_language_polish();
    sapp(d, pl ? wshort_pl[dow(z)] : wd3_en[dow(z)], cap);
    sapp(d, " ", cap);
    sapp_num(d, dd, cap);
    sapp(d, " ", cap);
    sapp(d, pl ? months_pl_genitive[m - 1] : months_en[m - 1], cap);
}

/* --- the file ----------------------------------------------------- */

/* One logical line: a physical line and those folded under it (a line
   that starts with a space or a tab goes on the one before). -1 at the
   end, -2 when it is longer than we keep. */
static int next_line(const char *buf, int len, int *pos, char *out)
{
    int p = *pos, n = 0, over = 0;
    if (p >= len)
        return -1;
    while (p < len) {
        char c = buf[p];
        if (c == '\r' || c == '\n') {
            int q = p + (c == '\r' && p + 1 < len && buf[p + 1] == '\n'
                         ? 2 : 1);
            if (q < len && (buf[q] == ' ' || buf[q] == '\t')) {
                p = q + 1;
                continue;
            }
            p = q;
            break;
        }
        if (n < LINE_MAX - 1)
            out[n++] = c;
        else
            over = 1;
        p++;
    }
    out[n] = '\0';
    *pos = p;
    return over ? -2 : n;
}

/* NAME;PARAMS:VALUE - cut in place. The value, or 0 when there is no
   colon; *params is the text between the name and it, or 0. */
static char *ics_split(char *l, char **params)
{
    int i = 0;
    while (l[i] && l[i] != ';' && l[i] != ':')
        i++;
    *params = 0;
    if (!l[i])
        return 0;
    if (l[i] == ';') {
        l[i++] = '\0';
        *params = l + i;
        int quoted = 0;
        while (l[i] && (quoted || l[i] != ':')) {
            if (l[i] == '"')
                quoted = !quoted;
            i++;
        }
        if (!l[i])
            return 0;
    }
    l[i] = '\0';
    return l + i + 1;
}

static int digits(const char *v, int n, int *out)
{
    int x = 0;
    for (int i = 0; i < n; i++) {
        if (v[i] < '0' || v[i] > '9')
            return 0;
        x = x * 10 + (v[i] - '0');
    }
    *out = x;
    return 1;
}

/* "20300610", "20300610T090000", "20300610T090000Z" */
static int ics_when(const char *v, int *day, int *min, int *zulu)
{
    int y, m, d, hh, mm;
    if (!digits(v, 4, &y) || !digits(v + 4, 2, &m) || !digits(v + 6, 2, &d))
        return 0;
    if (m < 1 || m > 12 || d < 1 || d > 31)
        return 0;
    *day = days_from_civil(y, m, d);
    *min = -1;
    *zulu = 0;
    if (v[8] == 'T') {
        if (!digits(v + 9, 2, &hh) || !digits(v + 11, 2, &mm) || hh > 23 ||
            mm > 59)
            return 0;
        *min = hh * 60 + mm;
        *zulu = v[15] == 'Z';
    } else if (v[8]) {
        return 0;
    }
    return 1;
}

/* "PT1H30M", "P1D", "P2W", "-PT15M": minutes */
static int ics_duration(const char *v, int *mins)
{
    int sign = 1;
    if (*v == '+' || *v == '-')
        sign = *v++ == '-' ? -1 : 1;
    if (*v++ != 'P')
        return 0;
    int total = 0, t = 0, any = 0;
    while (*v) {
        if (*v == 'T') {
            t = 1;
            v++;
            continue;
        }
        int n = 0, nd = 0;
        while (*v >= '0' && *v <= '9' && nd < 7) {
            n = n * 10 + (*v++ - '0');
            nd++;
        }
        if (!nd)
            return 0;
        char u = *v++;
        if (u == 'W' && !t)
            total += n * 7 * 1440;
        else if (u == 'D' && !t)
            total += n * 1440;
        else if (u == 'H' && t)
            total += n * 60;
        else if (u == 'M' && t)
            total += n;
        else if (u == 'S' && t)
            total += n / 60;
        else
            return 0;
        any = 1;
    }
    if (!any)
        return 0;
    *mins = sign * total;
    return 1;
}

/* TEXT values: \\ \; \, \n are what a backslash may stand before.
   A new line in a title is shown, and kept, as a space. */
static void unescape(char *d, const char *s, int cap, int stop_at_comma)
{
    int n = 0;
    while (*s && n < cap - 1) {
        if (*s == ',' && stop_at_comma)
            break;
        if (*s == '\\' && s[1]) {
            s++;
            d[n++] = (*s == 'n' || *s == 'N') ? ' ' : *s;
            s++;
            continue;
        }
        d[n++] = *s++;
    }
    d[n] = '\0';
}

/* A property's parameters but VALUE=, which the value says again */
static void keep_params(char *d, const char *p)
{
    int n = 0;
    while (*p) {
        const char *q = p;
        int quoted = 0;
        while (*q && (quoted || *q != ';')) {
            if (*q == '"')
                quoted = !quoted;
            q++;
        }
        char name[7];
        int k = 0;
        while (k < 6 && p + k < q) {
            name[k] = p[k];
            k++;
        }
        name[k] = 0;
        if (!ieq(name, "VALUE=") && q - p < TZP_MAX - n - 2) {
            if (n)
                d[n++] = ';';
            while (p < q)
                d[n++] = *p++;
        }
        p = *q ? q + 1 : q;
    }
    d[n] = 0;
}

static int cal_index(const char *name)
{
    for (int i = 0; i < ncal; i++)
        if (ieq(cals[i].name, name))
            return i;
    if (ncal == MAX_CAL)
        return ncal - 1;
    scopy(cals[ncal].name, name, sizeof(cals[ncal].name));
    cals[ncal].dye = cal_dyes[ncal % 6];
    cals[ncal].hidden = 0;
    return ncal++;
}

static void keep(char *buf, int *n, int cap, const char *s)
{
    int k = slen(s);
    if (*n + k + 1 >= cap) {
        readonly = 1;              /* writing it back would lose some */
        return;
    }
    for (int i = 0; i < k; i++)
        buf[(*n)++] = s[i];
    buf[(*n)++] = '\n';
    buf[*n] = '\0';
}

static void load(void)
{
    int fd = (int)sys_open(ics_path, 0);
    nev = 0;
    ncal = 0;
    other_n = 0;
    other[0] = '\0';
    if (fd >= 0) {
        int len = 0;
        for (;;) {
            if (len == FILE_MAX) {
                readonly = 1;
                break;
            }
            int64_t got = sys_read(fd, filebuf + len, FILE_MAX - len);
            if (got <= 0)
                break;
            len += (int)got;
        }
        sys_close(fd);

        int pos = 0, state = 0, nest = 0;
        int end_day = 0, end_min = -1, have_end = 0, dur = 0, have_dur = 0;
        int have_start = 0, extra_n = 0;
        struct event *e = 0;
        for (;;) {
            int n = next_line(filebuf, len, &pos, line);
            if (n == -1)
                break;
            if (n == -2) {
                readonly = 1;
                continue;
            }
            if (!line[0])
                continue;
            scopy(raw, line, LINE_MAX);
            char *params;
            char *v = ics_split(line, &params);
            if (!v) {
                if (state)
                    keep(state == 2 && e ? e->extra : other,
                         state == 2 && e ? &extra_n : &other_n,
                         state == 2 && e ? EXTRA_MAX : OTHER_MAX, raw);
                continue;
            }
            if (state == 0) {
                if (ieq(line, "BEGIN") && ieq(v, "VCALENDAR"))
                    state = 1;
                continue;
            }
            if (state == 1) {
                if (nest) {
                    keep(other, &other_n, OTHER_MAX, raw);
                    if (ieq(line, "BEGIN"))
                        nest++;
                    else if (ieq(line, "END"))
                        nest--;
                } else if (ieq(line, "BEGIN") && ieq(v, "VEVENT")) {
                    state = 2;
                    e = nev < MAX_EV ? &evs[nev] : 0;
                    if (!e)
                        readonly = 1;
                    else {
                        e->title[0] = e->uid[0] = e->cats_rest[0] = 0;
                        e->tzp[0] = e->extra[0] = 0;
                        e->cal = -1;
                        e->zulu = 0;
                    }
                    have_start = have_end = have_dur = 0;
                    extra_n = 0;
                } else if (ieq(line, "BEGIN")) {
                    nest = 1;
                    keep(other, &other_n, OTHER_MAX, raw);
                } else if (ieq(line, "END") && ieq(v, "VCALENDAR")) {
                    state = 0;
                } else if (ieq(line, "VERSION") || ieq(line, "PRODID")) {
                    /* ours are written */
                } else if (ieq(line, "X-THREADOS-CALENDARS")) {
                    char name[32];
                    while (*v) {
                        unescape(name, v, sizeof(name), 1);
                        int hidden = name[0] == '-';
                        if (name[hidden])
                            cals[cal_index(name + hidden)].hidden = hidden;
                        while (*v && *v != ',')
                            v += *v == '\\' && v[1] ? 2 : 1;
                        if (*v == ',')
                            v++;
                    }
                } else {
                    keep(other, &other_n, OTHER_MAX, raw);
                }
                continue;
            }
            /* in an event */
            if (nest) {
                if (e)
                    keep(e->extra, &extra_n, EXTRA_MAX, raw);
                if (ieq(line, "BEGIN"))
                    nest++;
                else if (ieq(line, "END"))
                    nest--;
                continue;
            }
            if (ieq(line, "BEGIN")) {         /* an alarm, kept as it is */
                nest = 1;
                if (e)
                    keep(e->extra, &extra_n, EXTRA_MAX, raw);
                continue;
            }
            if (ieq(line, "END") && ieq(v, "VEVENT")) {
                state = 1;
                if (!e)
                    continue;
                if (!have_start) {
                    readonly = 1;          /* nothing to put it on */
                    continue;
                }
                if (e->start < 0) {
                    e->len = have_end ? end_day - e->day
                           : have_dur ? dur / 1440 : 1;
                    if (e->len < 1)
                        e->len = 1;
                } else {
                    e->len = have_end
                        ? (end_day - e->day) * 1440 + end_min - e->start
                        : have_dur ? dur : 0;
                    if (e->len < 0)
                        e->len = 0;
                }
                if (e->cal < 0)
                    e->cal = cal_index("Calendar");
                nev++;
                continue;
            }
            if (!e)
                continue;
            int zulu;
            if (ieq(line, "DTSTART") && ics_when(v, &e->day, &e->start,
                                                 &e->zulu)) {
                have_start = 1;
                e->tzp[0] = 0;
                /* VALUE=DATE says itself in the value; TZID is kept */
                if (params)
                    keep_params(e->tzp, params);
            } else if (ieq(line, "DTEND") && ics_when(v, &end_day, &end_min,
                                                      &zulu)) {
                have_end = 1;
                if (end_min < 0)
                    end_min = 0;
            } else if (ieq(line, "DURATION") && ics_duration(v, &dur)) {
                have_dur = 1;
            } else if (ieq(line, "SUMMARY")) {
                unescape(e->title, v, TITLE_MAX, 0);
            } else if (ieq(line, "UID")) {
                scopy(e->uid, v, UID_MAX);
            } else if (ieq(line, "CATEGORIES") && e->cal < 0) {
                char name[32];
                unescape(name, v, sizeof(name), 1);
                e->cal = cal_index(name[0] ? name : "Calendar");
                while (*v && *v != ',')
                    v += *v == '\\' && v[1] ? 2 : 1;
                scopy(e->cats_rest, *v == ',' ? v + 1 : v, CATS_MAX);
            } else {
                keep(e->extra, &extra_n, EXTRA_MAX, raw);
            }
        }
    }
    if (!ncal)
        cal_index("Home");
    print("[calendar] file ");
    print(ics_path);
    print(": ");
    print_dec((uint32_t)nev);
    print(" events, ");
    print_dec((uint32_t)ncal);
    print(" calendars");
    print(readonly ? ", kept as it is (more than it can hold)\n" : "\n");
}

/* Writing: lines no longer than 75 octets, the rest folded under them,
   never cutting a UTF-8 letter in two */
static char outbuf[4096];
static int out_n, out_fd;

static void out_flush(void)
{
    if (out_n)
        sys_write(out_fd, outbuf, (uint64_t)out_n);
    out_n = 0;
}

static void out_bytes(const char *s, int n)
{
    for (int i = 0; i < n; i++) {
        if (out_n == (int)sizeof(outbuf))
            out_flush();
        outbuf[out_n++] = s[i];
    }
}

static void out_line(const char *s)
{
    int n = slen(s), at = 0, room = 75;
    while (n - at > room) {
        int cut = at + room;
        while (cut > at + 1 && (s[cut] & 0xC0) == 0x80)
            cut--;
        out_bytes(s + at, cut - at);
        out_bytes("\r\n ", 3);
        at = cut;
        room = 74;
    }
    out_bytes(s + at, n - at);
    out_bytes("\r\n", 2);
}

static void escape(char *d, const char *s, int cap)
{
    int n = slen(d);
    while (*s && n < cap - 2) {
        if (*s == '\\' || *s == ';' || *s == ',')
            d[n++] = '\\';
        d[n++] = *s++;
    }
    d[n] = '\0';
}

static void put_stamp(char *d, int day, int min, int cap)
{
    int y, m, dd;
    civil_from_days(day, &y, &m, &dd);
    sapp_num(d, y, cap);
    sapp_2(d, m, cap);
    sapp_2(d, dd, cap);
    if (min >= 0) {
        sapp(d, "T", cap);
        sapp_2(d, min / 60, cap);
        sapp_2(d, min % 60, cap);
        sapp(d, "00", cap);
    }
}

static void put_dt(const char *prop, const struct event *e, int day,
                   int min)
{
    char l[160];
    scopy(l, prop, sizeof(l));
    if (min < 0) {
        sapp(l, ";VALUE=DATE:", sizeof(l));
    } else {
        if (e->tzp[0]) {
            sapp(l, ";", sizeof(l));
            sapp(l, e->tzp, sizeof(l));
        }
        sapp(l, ":", sizeof(l));
    }
    put_stamp(l, day, min, sizeof(l));
    if (min >= 0 && e->zulu)
        sapp(l, "Z", sizeof(l));
    out_line(l);
}

static void save(void)
{
    dirty = 0;
    if (readonly) {
        say("not saved: ", "the file holds more than this can keep");
        return;
    }
    out_fd = (int)sys_open(ics_path, O_WRITE | O_CREATE | O_TRUNC);
    if (out_fd < 0) {
        say("cannot write ", ics_path);
        return;
    }
    out_n = 0;
    static char l[LINE_MAX];
    out_line("BEGIN:VCALENDAR");
    out_line("VERSION:2.0");
    out_line("PRODID:-//ThreadOS//Calendar//EN");
    scopy(l, "X-THREADOS-CALENDARS:", LINE_MAX);
    for (int i = 0; i < ncal; i++) {
        if (i)
            sapp(l, ",", LINE_MAX);
        if (cals[i].hidden)
            sapp(l, "-", LINE_MAX);
        escape(l, cals[i].name, LINE_MAX);
    }
    out_line(l);
    for (int i = 0; i < other_n;) {        /* kept lines, as read */
        int k = 0;
        while (i < other_n && other[i] != '\n')
            l[k++] = other[i++];
        l[k] = '\0';
        i++;
        out_line(l);
    }
    for (int j = 0; j < nev; j++) {
        const struct event *e = &evs[j];
        out_line("BEGIN:VEVENT");
        scopy(l, "UID:", LINE_MAX);
        sapp(l, e->uid, LINE_MAX);
        out_line(l);
        if (e->start < 0) {
            put_dt("DTSTART", e, e->day, -1);
            put_dt("DTEND", e, e->day + e->len, -1);
        } else {
            int end = e->start + e->len;
            put_dt("DTSTART", e, e->day, e->start);
            put_dt("DTEND", e, e->day + end / 1440, end % 1440);
        }
        scopy(l, "SUMMARY:", LINE_MAX);
        escape(l, e->title, LINE_MAX);
        out_line(l);
        scopy(l, "CATEGORIES:", LINE_MAX);
        escape(l, cals[e->cal].name, LINE_MAX);
        if (e->cats_rest[0]) {
            sapp(l, ",", LINE_MAX);
            sapp(l, e->cats_rest, LINE_MAX);
        }
        out_line(l);
        for (int i = 0; e->extra[i];) {
            int k = 0;
            while (e->extra[i] && e->extra[i] != '\n')
                l[k++] = e->extra[i++];
            l[k] = '\0';
            if (e->extra[i])
                i++;
            out_line(l);
        }
        out_line("END:VEVENT");
    }
    out_line("END:VCALENDAR");
    out_flush();
    sys_close(out_fd);
    print("[calendar] saved ");
    print_dec((uint32_t)nev);
    print(" events\n");
}

/* --- what is shown ------------------------------------------------ */

static void clock_now(void)
{
    struct utime t;
    sys_time(&t);
    today_d = days_from_civil(t.year, t.month, t.day);
    now_min = t.hour * 60 + t.min;
}

static int first_shown(void)
{
    if (view == 0)
        return shown;
    if (view == 1)
        return shown - dow(shown);
    int y, m, d;
    civil_from_days(shown, &y, &m, &d);
    int first = days_from_civil(y, m, 1);
    return first - dow(first);
}

static int days_shown(void) { return view == 0 ? 1 : view == 1 ? 7 : 42; }

static void say_view(void)
{
    int y, m, d;
    civil_from_days(first_shown(), &y, &m, &d);
    char t[32] = "";
    sapp(t, view_names[view], sizeof(t));
    sapp(t, " ", sizeof(t));
    sapp_num(t, y, sizeof(t));
    sapp(t, "-", sizeof(t));
    sapp_2(t, m, sizeof(t));
    sapp(t, "-", sizeof(t));
    sapp_2(t, d, sizeof(t));
    say("view ", t);
}

static void show_day(int z)
{
    shown = z;
    int d;
    civil_from_days(z, &mini_y, &mini_m, &d);
}

static void step_view(int by)
{
    if (view == 0) {
        show_day(shown + by);
    } else if (view == 1) {
        show_day(shown + 7 * by);
    } else {
        int y, m, d;
        civil_from_days(shown, &y, &m, &d);
        m += by;
        if (m > 12) {
            m = 1;
            y++;
        } else if (m < 1) {
            m = 12;
            y--;
        }
        show_day(days_from_civil(y, m, 1));
    }
    say_view();
}

static int visible(const struct event *e) { return !cals[e->cal].hidden; }

/* An event is on day z: a timed one on the day it starts, an all-day
   one on each day it covers */
static int on_day(const struct event *e, int z)
{
    if (e->start < 0)
        return z >= e->day && z < e->day + e->len;
    return e->day == z;
}

/* --- drawing ------------------------------------------------------ */

struct wink {
    uint32_t bg, side, line, hour, dash, text, soft, dim, faint, other;
    uint32_t btn, seg, segon, pop;
};

static void wink_of(const struct ud_look *l, struct wink *k)
{
    k->bg = l->dark ? 0x1A1C23 : 0xFAF8F4;
    k->side = l->dark ? 0x16181E : 0xF6F3EC;
    k->line = l->dark ? 0x2E323D : 0xE3DDD1;
    k->hour = l->dark ? 0x23262E : 0xECE7DD;
    k->dash = l->dark ? 0x2E323D : 0xDDD6C9;
    k->text = l->text;
    k->soft = l->dark ? 0xC9CDD8 : 0x4A4740;
    k->dim = l->dark ? 0x9AA0AE : 0x6B675F;
    k->faint = l->dark ? 0x7D8392 : 0x8A857B;
    k->other = l->dark ? 0x555B68 : 0xB3AC9F;
    k->btn = l->dark ? 0x22252E : 0xFCFBF8;
    k->seg = l->dark ? 0x17191F : 0xEFEBE3;
    k->segon = l->dark ? 0x2A2D36 : 0xFCFBF8;
    k->pop = l->dark ? 0x22252E : 0xFFFFFF;
}

/* a + (b - a) * per/1000, channel by channel */
static uint32_t mix(uint32_t a, uint32_t b, int per)
{
    uint32_t out = 0;
    for (int sh = 0; sh < 24; sh += 8) {
        int x = (int)((a >> sh) & 0xFF), y = (int)((b >> sh) & 0xFF);
        out |= (uint32_t)(x + (y - x) * per / 1000) << sh;
    }
    return out;
}

static uint32_t tint_of(const struct ud_look *l, uint32_t under, int dye)
{
    return mix(under, l->dye[dye], l->dark ? 220 : dye == UD_SAFFRON
                                                   ? 140 : 120);
}

static uint32_t chip_ink(const struct ud_look *l, int dye)
{
    return l->dark ? mix(l->dye[dye], 0xFFFFFF, 300)
                   : mix(l->dye[dye], 0x000000, 450);
}

static void caps(int w, int x, int y, const char *s, uint32_t c, int px)
{
    char one[2] = { 0, 0 };
    for (const char *p = s; *p; p++) {
        one[0] = *p;
        ud_text(w, x, y, one, c, UD_BOLD, px);
        x += ud_width(one, UD_BOLD, px) + 1;
    }
}

static void dashes_h(int w, int x, int y, int len, uint32_t c)
{
    for (int i = 0; i < len; i += 6)
        ud_fill(w, x + i, y, len - i < 3 ? len - i : 3, 1, c);
}

static void dashes_v(int w, int x, int y, int len, uint32_t c)
{
    for (int i = 0; i < len; i += 6)
        ud_fill(w, x, y + i, 1, len - i < 3 ? len - i : 3, c);
}

static void chevron(int w, int x, int y, int left, uint32_t c)
{
    int mx = x + WV_MINI_ARROW / 2, my = y + WV_MINI_ARROW / 2;
    int dx = left ? 2 : -2;
    ud_line(w, mx + dx, my - 4, mx - dx, my, 22, c);
    ud_line(w, mx - dx, my, mx + dx, my + 4, 22, c);
}

static void check_mark(int w, int x, int y)
{
    ud_line(w, x + 4, y + 8, x + 7, y + 11, 24, 0xFFFFFF);
    ud_line(w, x + 7, y + 11, x + 12, y + 5, 24, 0xFFFFFF);
}

static void draw_side(int w, const struct ud_look *l, const struct wink *k)
{
    int ch = wv_ch;
    int pl = ulocale_language_polish();
    ud_fill(w, 0, 0, WV_SIDE_W - 1, ch, k->side);
    ud_fill(w, WV_SIDE_W - 1, 0, 1, ch, k->line);
    int bx = WV_SIDE_PAD, bw = WV_SIDE_W - 2 * WV_SIDE_PAD;
    ud_round(w, bx, WV_SIDE_PAD, bw, WV_NEW_H, 10, l->accent);
    ud_text_mid_l(w, bx, WV_SIDE_PAD, bw, WV_NEW_H, "New event", l->on_accent,
                  UD_BOLD, WV_NEW_PX);

    /* the small month */
    char t[48] = "";
    sapp(t, (pl ? months_pl : months_en)[mini_m - 1], sizeof(t));
    sapp(t, " ", sizeof(t));
    sapp_num(t, mini_y, sizeof(t));
    ud_text(w, bx, ud_baseline(WV_MINI_Y, WV_MINI_ARROW, WV_MINI_PX), t,
            k->text, UD_BOLD, WV_MINI_PX);
    chevron(w, bx + bw - 2 * WV_MINI_ARROW - 4, WV_MINI_Y, 1, k->dim);
    chevron(w, bx + bw - WV_MINI_ARROW, WV_MINI_Y, 0, k->dim);
    int cell = bw / 7;
    for (int c = 0; c < 7; c++)
        ud_text_mid(w, bx + c * cell, WV_MINI_DOW_Y, cell, 16,
                    (pl ? wd1_pl : wd1_en)[c], k->faint, UD_BOLD, 12);
    int first = days_from_civil(mini_y, mini_m, 1);
    int start = first - dow(first);
    int f0 = first_shown(), n = view == 2 ? 0 : days_shown();
    for (int r = 0; r < 6; r++)
        for (int c = 0; c < 7; c++) {
            int z = start + r * 7 + c, y, m, d;
            civil_from_days(z, &y, &m, &d);
            if (r && m != mini_m && z > first)
                continue;              /* no week of the next month alone */
            int x = bx + c * cell + (cell - WV_MINI_CELL) / 2;
            int yy = WV_MINI_GRID_Y + r * WV_MINI_ROW;
            uint32_t ink = m == mini_m ? k->text : k->other;
            int font = UD_SANS;
            if (z == today_d) {
                ud_disc(w, x, yy, WV_MINI_CELL, l->accent);
                ink = l->on_accent;
                font = UD_BOLD;
            } else if (z >= f0 && z < f0 + n && m == mini_m) {
                ud_disc(w, x, yy, WV_MINI_CELL, mix(k->side, l->accent, 120));
            }
            char s[4];
            put_num(s, d);
            ud_text_mid(w, x, yy, WV_MINI_CELL, WV_MINI_CELL, s, ink, font, 12);
        }

    dashes_h(w, bx, WV_CALS_Y, bw, k->dash);
    char head[32];
    scopy(head, pl ? "KALENDARZE" : "CALENDARS", sizeof(head));
    caps(w, bx, WV_CALS_Y + WV_CALS_HEAD - 12, head, k->dim, 11);
    for (int i = 0; i < ncal; i++) {
        int y = WV_CAL_LIST_Y + i * WV_CAL_ROW;
        if (y + WV_CAL_ROW > ch)
            break;
        uint32_t dye = l->dye[cals[i].dye];
        if (cals[i].hidden) {
            ud_round(w, bx, y + 5, 16, 16, 4, dye);
            ud_round(w, bx + 2, y + 7, 12, 12, 3, k->side);
        } else {
            ud_round(w, bx, y + 5, 16, 16, 4, dye);
            check_mark(w, bx, y + 5);
        }
        ud_text(w, bx + 26, ud_baseline(y, WV_CAL_ROW, WV_CAL_PX),
                cals[i].name, cals[i].hidden ? k->dim : k->text, UD_SANS,
                WV_CAL_PX);
    }
}

static void draw_head(int w, const struct ud_look *l, const struct wink *k)
{
    int x0 = WV_SIDE_W, cw = wv_cw;
    int pl = ulocale_language_polish();
    char t[64] = "";
    int y, m, d;
    civil_from_days(shown, &y, &m, &d);
    if (view == 0) {
        sapp(t, (pl ? wdays_pl : wdays_en)[dow(shown)], sizeof(t));
        sapp(t, " ", sizeof(t));
        sapp_num(t, d, sizeof(t));
        sapp(t, " ", sizeof(t));
        sapp(t, (pl ? months_pl_genitive : months_en)[m - 1], sizeof(t));
    } else if (view == 1) {
        int a = first_shown(), y2, m2, d2;
        civil_from_days(a, &y, &m, &d);
        civil_from_days(a + 6, &y2, &m2, &d2);
        sapp_num(t, d, sizeof(t));
        if (m != m2) {
            sapp(t, " ", sizeof(t));
            sapp(t, (pl ? months_pl_genitive : months_en)[m - 1], sizeof(t));
        }
        sapp(t, " " DASH " ", sizeof(t));
        sapp_num(t, d2, sizeof(t));
        sapp(t, " ", sizeof(t));
        sapp(t, (pl ? months_pl_genitive : months_en)[m2 - 1], sizeof(t));
    } else {
        sapp(t, (pl ? months_pl : months_en)[m - 1], sizeof(t));
        sapp(t, " ", sizeof(t));
        sapp_num(t, y, sizeof(t));
    }
    int tx = x0 + 18;
    ud_text(w, tx, ud_baseline(0, WV_HEAD_H, WV_TITLE_PX), t, k->text,
            UD_BOLD, WV_TITLE_PX);
    today_x = tx + ud_width(t, UD_BOLD, WV_TITLE_PX) + 12;
    today_w = ud_width_l("Today", UD_SANS, WV_BTN_PX) + 24;
    int by = (WV_HEAD_H - WV_BTN_H) / 2;
    ud_round(w, today_x, by, today_w, WV_BTN_H, 8, k->dash);
    ud_round(w, today_x + 1, by + 1, today_w - 2, WV_BTN_H - 2, 7, k->btn);
    ud_text_mid_l(w, today_x, by, today_w, WV_BTN_H, "Today", k->text,
                  UD_SANS, WV_BTN_PX);

    int total = 6;
    int bw[3];
    for (int i = 0; i < 3; i++) {
        bw[i] = ud_width_l(view_names[i], UD_BOLD, WV_BTN_PX) + 24;
        total += bw[i];
    }
    int sx = cw - 18 - total, sy = (WV_HEAD_H - WV_SEG_H) / 2;
    ud_round(w, sx, sy, total, WV_SEG_H, 9, k->dash);
    ud_round(w, sx + 1, sy + 1, total - 2, WV_SEG_H - 2, 8, k->seg);
    int bx = sx + 3;
    for (int i = 0; i < 3; i++) {
        seg_x[i] = bx;
        if (i == view) {
            ud_round(w, bx, sy + 3, bw[i], WV_SEG_H - 6, 6, k->segon);
            ud_fill(w, bx + 4, sy + WV_SEG_H - 5, bw[i] - 8, 2, l->accent);
        }
        ud_text_mid_l(w, bx, sy + 3, bw[i], WV_SEG_H - 6, view_names[i],
                      i == view ? k->text : k->soft,
                      i == view ? UD_BOLD : UD_SANS, WV_BTN_PX);
        bx += bw[i];
    }
    seg_x[3] = bx;
    ud_fill(w, x0, WV_HEAD_H - 1, cw - x0, 1, k->line);
}

static int col_x(int i, int nd)
{
    int gx0 = WV_SIDE_W + WV_GUTTER;
    return gx0 + i * ((wv_cw - gx0) / nd);
}

static void add_hit(int x, int y, int w, int h, int ev)
{
    if (nhits < MAX_EV) {
        hits[nhits].x = x;
        hits[nhits].y = y;
        hits[nhits].w = w;
        hits[nhits].h = h;
        hits[nhits].ev = ev;
        nhits++;
    }
}

/* A block: its dye along the top, its tint under; its title, and its
   time when there is room */
static void block(int w, const struct ud_look *l, const struct wink *k,
                  int x, int y, int bw, int bh, int top_clip, int ev,
                  uint32_t under)
{
    const struct event *e = &evs[ev];
    uint32_t dye = l->dye[cals[e->cal].dye];
    int vy = y < top_clip ? top_clip : y;
    ud_clip(w, x, vy, bw, y + 3 - vy);
    ud_round(w, x, y, bw, bh, 7, dye);
    ud_clip(w, x, y + 3 > vy ? y + 3 : vy, bw, y + bh - (y + 3 > vy ? y + 3
                                                                   : vy));
    ud_round(w, x, y, bw, bh, 7, tint_of(l, under, cals[e->cal].dye));
    ud_clip(w, x, vy, bw, y + bh - vy);
    if (ev == sel)
        ud_ring(w, x, y, bw, bh, 7, dye);
    const char *title = e->title[0] ? e->title : "";
    ud_text(w, x + 8, y + 3 + 4 + WV_EV_PX, title,
            l->dark ? k->text : 0x1D1C1A, UD_BOLD, WV_EV_PX);
    if (bh >= 38) {
        char t[32] = "";
        clock_text(t, e->start, sizeof(t));
        sapp(t, " " DASH " ", sizeof(t));
        clock_text(t, e->start + e->len, sizeof(t));
        ud_text(w, x + 8, y + 3 + 4 + WV_EV_PX + 15, t, k->soft, UD_SANS,
                WV_EVT_PX);
    }
    ud_unclip(w);
    add_hit(x, vy, bw, y + bh - vy, ev);
}

static void draw_days(int w, const struct ud_look *l, const struct wink *k)
{
    int pl = ulocale_language_polish();
    int nd = days_shown(), f0 = first_shown();
    int gx0 = WV_SIDE_W + WV_GUTTER, colw = (wv_cw - gx0) / nd;
    int hy = WV_HEAD_H, gy0 = WV_HEAD_H + WV_DAYS_H, ch = wv_ch;
    int hours = (ch - gy0) / WV_HOUR_H + 1;

    for (int i = 0; i < nd; i++) {
        int z = f0 + i, cx = col_x(i, nd);
        int cwid = i == nd - 1 ? wv_cw - cx : colw;
        uint32_t under = z == today_d ? mix(k->bg, l->accent, 40)
                       : dow(z) >= 5 ? mix(k->bg, l->dark ? 0xFFFFFF : 0, 15)
                       : k->bg;
        if (under != k->bg)
            ud_fill(w, cx, gy0, cwid, ch - gy0, under);
        dashes_v(w, cx, hy, ch - hy, k->line);

        /* its name, its number */
        const char *name = view == 0 ? (pl ? wdays_pl : wdays_en)[dow(z)]
                                     : (pl ? wshort_pl : wd3_en)[dow(z)];
        int y, m, d;
        civil_from_days(z, &y, &m, &d);
        int base = ud_baseline(hy + WV_DAYNUM_Y, WV_DAYNUM, WV_DAYNUM_PX);
        ud_text(w, cx + 10, base, name, k->dim, UD_BOLD, WV_DAYNAME_PX);
        int nx = cx + 10 + ud_width(name, UD_BOLD, WV_DAYNAME_PX) + 6;
        char s[4];
        put_num(s, d);
        if (z == today_d)
            ud_disc(w, nx, hy + WV_DAYNUM_Y, WV_DAYNUM, l->accent);
        ud_text_mid(w, nx, hy + WV_DAYNUM_Y, WV_DAYNUM, WV_DAYNUM, s,
                    z == today_d ? l->on_accent : k->text, UD_BOLD,
                    WV_DAYNUM_PX);

        /* all day */
        int first = -1, more = 0;
        for (int j = 0; j < nev; j++)
            if (visible(&evs[j]) && evs[j].start < 0 && on_day(&evs[j], z)) {
                if (first < 0)
                    first = j;
                else
                    more++;
            }
        if (first >= 0) {
            int ax = cx + 10, ay = hy + WV_ALLDAY_Y, aw = cwid - 20;
            int dye = cals[evs[first].cal].dye;
            ud_round(w, ax, ay, aw, WV_ALLDAY_H, 5, tint_of(l, k->bg, dye));
            if (first == sel)
                ud_ring(w, ax, ay, aw, WV_ALLDAY_H, 5, l->dye[dye]);
            char t[TITLE_MAX + 16];
            scopy(t, evs[first].title, sizeof(t));
            if (more) {
                sapp(t, " +", sizeof(t));
                sapp_num(t, more, sizeof(t));
            }
            ud_clip(w, ax, ay, aw - 4, WV_ALLDAY_H);
            ud_text(w, ax + 6, ud_baseline(ay, WV_ALLDAY_H, WV_ALLDAY_PX), t,
                    chip_ink(l, dye), UD_BOLD, WV_ALLDAY_PX);
            ud_unclip(w);
            add_hit(ax, ay, aw, WV_ALLDAY_H, first);
        }
    }
    ud_fill(w, WV_SIDE_W, gy0 - 1, wv_cw - WV_SIDE_W, 1, k->line);

    /* the hours */
    for (int h = 0; h < hours; h++) {
        int y = gy0 + h * WV_HOUR_H;
        if (y >= ch)
            break;
        ud_fill(w, gx0, y, wv_cw - gx0, 1, k->hour);
        if (h && top_hour + h < 24) {
            char t[8] = "";
            sapp_num(t, top_hour + h, sizeof(t));
            sapp(t, ":00", sizeof(t));
            ud_text_right(w, gx0 - 8, y + 4, t, k->faint, UD_SANS,
                          WV_HOUR_PX);
        }
    }
    for (int i = 0; i < nd; i++)
        dashes_v(w, col_x(i, nd), gy0, ch - gy0, k->line);

    /* the events: side by side where they meet */
    for (int i = 0; i < nd; i++) {
        int z = f0 + i, cx = col_x(i, nd);
        int cwid = i == nd - 1 ? wv_cw - cx : colw;
        uint32_t under = z == today_d ? mix(k->bg, l->accent, 40)
                       : dow(z) >= 5 ? mix(k->bg, l->dark ? 0xFFFFFF : 0, 15)
                       : k->bg;
        static int idx[MAX_EV], lane[MAX_EV], lanes_of[MAX_EV];
        int n = 0;
        for (int j = 0; j < nev; j++)
            if (visible(&evs[j]) && evs[j].start >= 0 && on_day(&evs[j], z))
                idx[n++] = j;
        for (int a = 1; a < n; a++)              /* by start */
            for (int b = a; b > 0 && evs[idx[b]].start < evs[idx[b - 1]].start;
                 b--) {
                int t = idx[b];
                idx[b] = idx[b - 1];
                idx[b - 1] = t;
            }
        int lane_end[16], nl = 0, cluster = 0, cluster_end = -1;
        for (int a = 0; a < n; a++) {
            const struct event *e = &evs[idx[a]];
            int len = e->len < 30 ? 30 : e->len;
            if (e->start >= cluster_end) {       /* none before it meets it */
                for (int b = cluster; b < a; b++)
                    lanes_of[b] = nl;
                cluster = a;
                nl = 0;
            }
            int ln = 0;
            while (ln < nl && lane_end[ln] > e->start)
                ln++;
            if (ln == nl) {
                if (nl < 16)
                    nl++;
                else
                    ln = 15;
            }
            lane_end[ln] = e->start + len;
            lane[a] = ln;
            if (e->start + len > cluster_end)
                cluster_end = e->start + len;
        }
        for (int b = cluster; b < n; b++)
            lanes_of[b] = nl;
        for (int a = 0; a < n; a++) {
            const struct event *e = &evs[idx[a]];
            int nlanes = lanes_of[a] ? lanes_of[a] : 1;
            int lw = (cwid - 8) / nlanes;
            int x = cx + 4 + lane[a] * lw;
            int bw = lw - (nlanes > 1 ? 2 : 0);
            int len = e->len < 30 ? 30 : e->len;
            int y = gy0 + (e->start - top_hour * 60) * WV_HOUR_H / 60 + 2;
            int bh = len * WV_HOUR_H / 60 - 4;
            if (y + bh <= gy0 || y >= ch)
                continue;
            block(w, l, k, x, y, bw, bh, gy0, idx[a], under);
        }
    }

    /* now: a thread across today */
    if (today_d >= f0 && today_d < f0 + nd) {
        int i = today_d - f0, cx = col_x(i, nd);
        int cwid = i == nd - 1 ? wv_cw - cx : colw;
        int y = gy0 + (now_min - top_hour * 60) * WV_HOUR_H / 60;
        if (y >= gy0 && y < ch - 2) {
            ud_fill(w, cx, y, cwid, 2, l->accent);
            ud_disc(w, cx - 5, y - 4, 10, l->accent);
        }
    }
}

static void draw_month(int w, const struct ud_look *l, const struct wink *k)
{
    int pl = ulocale_language_polish();
    int x0 = WV_SIDE_W, colw = (wv_cw - x0) / 7;
    int hy = WV_HEAD_H, gy = WV_HEAD_H + WV_MONTH_DOW_H;
    int cell_h = (wv_ch - gy) / 6;
    int y0, m0, d0;
    civil_from_days(shown, &y0, &m0, &d0);
    int f0 = first_shown();
    for (int c = 0; c < 7; c++)
        ud_text(w, x0 + c * colw + 10, ud_baseline(hy, WV_MONTH_DOW_H,
                                                   WV_DAYNAME_PX),
                (pl ? wshort_pl : wd3_en)[c], k->dim, UD_BOLD, WV_DAYNAME_PX);
    ud_fill(w, x0, gy - 1, wv_cw - x0, 1, k->line);
    for (int r = 0; r < 6; r++)
        for (int c = 0; c < 7; c++) {
            int z = f0 + r * 7 + c, y, m, d;
            civil_from_days(z, &y, &m, &d);
            int x = x0 + c * colw, cy = gy + r * cell_h;
            int cwid = c == 6 ? wv_cw - x : colw;
            if (z == today_d)
                ud_fill(w, x, cy, cwid, cell_h, mix(k->bg, l->accent, 40));
            else if (c >= 5)
                ud_fill(w, x, cy, cwid, cell_h,
                        mix(k->bg, l->dark ? 0xFFFFFF : 0, 15));
            if (r)
                ud_fill(w, x, cy, cwid, 1, k->hour);
            if (c)
                dashes_v(w, x, cy, cell_h, k->line);
            char s[4];
            put_num(s, d);
            if (z == today_d) {
                ud_disc(w, x + 6, cy + 5, 24, l->accent);
                ud_text_mid(w, x + 6, cy + 5, 24, 24, s, l->on_accent, UD_BOLD,
                            12);
            } else {
                ud_text(w, x + 10, cy + 22, s, m == m0 ? k->text : k->other,
                        UD_SANS, 12);
            }
            int rows = (cell_h - 34) / WV_MCHIP_H, shown_n = 0, total = 0;
            for (int j = 0; j < nev; j++)
                total += visible(&evs[j]) && on_day(&evs[j], z);
            int limit = total > rows ? rows - 1 : rows;
            /* all-day ones first, then by the hour as they are kept */
            for (int pass = 0; pass < 2; pass++)
                for (int j = 0; j < nev; j++) {
                    const struct event *e = &evs[j];
                    if (!visible(e) || !on_day(e, z) ||
                        (pass == 0) != (e->start < 0) || shown_n >= limit)
                        continue;
                    int ey = cy + 32 + shown_n * WV_MCHIP_H;
                    int dye = cals[e->cal].dye;
                    ud_clip(w, x + 4, ey, cwid - 8, WV_MCHIP_H - 2);
                    if (e->start < 0) {
                        ud_round(w, x + 4, ey, cwid - 8, WV_MCHIP_H - 2, 4,
                                 tint_of(l, k->bg, dye));
                        ud_text(w, x + 10, ud_baseline(ey, WV_MCHIP_H - 2,
                                                       WV_ALLDAY_PX),
                                e->title, chip_ink(l, dye), UD_BOLD,
                                WV_ALLDAY_PX);
                    } else {
                        char t[TITLE_MAX + 16] = "";
                        clock_text(t, e->start, sizeof(t));
                        sapp(t, " ", sizeof(t));
                        sapp(t, e->title, sizeof(t));
                        ud_disc(w, x + 8, ey + 5, 6, l->dye[dye]);
                        ud_text(w, x + 18, ud_baseline(ey, WV_MCHIP_H - 2,
                                                       WV_ALLDAY_PX),
                                t, k->soft, UD_SANS, WV_ALLDAY_PX);
                    }
                    if (j == sel)
                        ud_ring(w, x + 4, ey, cwid - 8, WV_MCHIP_H - 2, 4,
                                l->dye[dye]);
                    ud_unclip(w);
                    add_hit(x + 4, ey, cwid - 8, WV_MCHIP_H - 2, j);
                    shown_n++;
                }
            if (total > shown_n) {
                char t[24] = "+";
                sapp_num(t, total - shown_n, sizeof(t));
                ud_text(w, x + 10, cy + 32 + shown_n * WV_MCHIP_H + 11, t,
                        k->dim, UD_SANS, WV_ALLDAY_PX);
                ud_text_l(w, x + 14 + ud_width(t, UD_SANS, WV_ALLDAY_PX),
                          cy + 32 + shown_n * WV_MCHIP_H + 11, "more", k->dim,
                          UD_SANS, WV_ALLDAY_PX);
            }
        }
}

/* The event opened: its title as it is typed, when it is, which
   calendar, Delete and Done */
static void draw_pop(int w, const struct ud_look *l, const struct wink *k)
{
    pop_h = 0;
    if (sel < 0)
        return;
    int a = -1;
    for (int i = 0; i < nhits; i++)
        if (hits[i].ev == sel) {
            a = i;
            break;
        }
    if (a < 0)
        return;
    const struct event *e = &evs[sel];
    int pw = WV_POP_W, in = WV_POP_PAD;
    int x = hits[a].x + hits[a].w + 8;
    if (x + pw > wv_cw - 8)
        x = hits[a].x - 8 - pw;
    if (x < WV_SIDE_W + 8)
        x = WV_SIDE_W + 8;
    /* the calendars as chips, in rows */
    int rows = 1, rx = 0;
    for (int i = 0; i < ncal; i++) {
        int cwid = 16 + 6 + ud_width(cals[i].name, UD_SANS, WV_POP_PX) + 12;
        if (rx && rx + cwid > pw - 2 * in) {
            rows++;
            rx = 0;
        }
        chip_w[i] = cwid;
        rx += cwid;
    }
    int ph = 3 + in + 22 + 20 + 10 + rows * WV_POP_CHIP_H + 10 + WV_POP_BTN_H
             + in;
    int y = hits[a].y;
    if (y + ph > wv_ch - 8)
        y = wv_ch - 8 - ph;
    if (y < WV_HEAD_H + 8)
        y = WV_HEAD_H + 8;
    pop_x = x;
    pop_y = y;
    pop_h = ph;
    uint32_t dye = l->dye[cals[e->cal].dye];
    ud_round(w, x - 1, y + 2, pw + 2, ph + 2, 13,
             mix(k->bg, 0x000000, l->dark ? 400 : 90));
    ud_round(w, x - 1, y - 1, pw + 2, ph + 2, 13, k->line);
    ud_round(w, x, y, pw, ph, 12, k->pop);
    ud_clip(w, x, y, pw, 3);
    ud_round(w, x, y, pw, ph, 12, dye);
    ud_unclip(w);

    int ty = y + 3 + in;
    ud_clip(w, x + in, ty, pw - 2 * in, 22);
    if (e->title[0])
        ud_text(w, x + in, ty + 16, e->title, k->text, UD_BOLD,
                WV_POP_TITLE_PX);
    else
        ud_text_l(w, x + in, ty + 16, "Title", k->faint, UD_BOLD,
                  WV_POP_TITLE_PX);
    int cx = x + in + (e->title[0] ? ud_width(e->title, UD_BOLD,
                                              WV_POP_TITLE_PX) + 1 : 0);
    ud_fill(w, cx, ty + 2, 2, 18, l->accent);
    ud_unclip(w);

    char t[64] = "";
    day_text(t, e->day, sizeof(t));
    sapp(t, " " DOT " ", sizeof(t));
    if (e->start < 0) {
        ud_text(w, x + in, ty + 22 + 15, t, k->dim, UD_SANS, WV_POP_PX);
        ud_text_l(w, x + in + ud_width(t, UD_SANS, WV_POP_PX), ty + 22 + 15,
                  "all day", k->dim, UD_SANS, WV_POP_PX);
    } else {
        clock_text(t, e->start, sizeof(t));
        sapp(t, " " DASH " ", sizeof(t));
        clock_text(t, e->start + e->len, sizeof(t));
        ud_text(w, x + in, ty + 22 + 15, t, k->dim, UD_SANS, WV_POP_PX);
    }

    int cy = ty + 22 + 20 + 10;
    rx = 0;
    for (int i = 0; i < ncal; i++) {
        if (rx && rx + chip_w[i] > pw - 2 * in) {
            cy += WV_POP_CHIP_H;
            rx = 0;
        }
        chip_x[i] = x + in + rx;
        chip_y[i] = cy;
        uint32_t cd = l->dye[cals[i].dye];
        ud_round(w, chip_x[i], cy + 5, 16, 16, 4, cd);
        if (i == e->cal)
            check_mark(w, chip_x[i], cy + 5);
        else
            ud_round(w, chip_x[i] + 2, cy + 7, 12, 12, 3, k->pop);
        ud_text(w, chip_x[i] + 22, ud_baseline(cy, WV_POP_CHIP_H, WV_POP_PX),
                cals[i].name, i == e->cal ? k->text : k->dim,
                i == e->cal ? UD_BOLD : UD_SANS, WV_POP_PX);
        rx += chip_w[i];
    }

    btn_y = y + ph - in - WV_POP_BTN_H;
    btn_w = (pw - 2 * in - 10) / 2;
    del_x = x + in;
    done_x = del_x + btn_w + 10;
    uint32_t madder = l->dye[UD_MADDER];
    ud_round(w, del_x, btn_y, btn_w, WV_POP_BTN_H, 8, mix(k->pop, madder,
                                                          500));
    ud_round(w, del_x + 1, btn_y + 1, btn_w - 2, WV_POP_BTN_H - 2, 7, k->pop);
    ud_text_mid_l(w, del_x, btn_y, btn_w, WV_POP_BTN_H, "Delete", madder,
                  UD_BOLD, WV_BTN_PX);
    ud_round(w, done_x, btn_y, btn_w, WV_POP_BTN_H, 8, l->accent);
    ud_text_mid_l(w, done_x, btn_y, btn_w, WV_POP_BTN_H, "Done", l->on_accent,
                  UD_BOLD, WV_BTN_PX);
}

static void weave_draw(int w)
{
    struct ud_look l;
    ud_look(&l);
    struct wink k;
    wink_of(&l, &k);
    ulocale_window_title(w, "Calendar", "Kalendarz");
    ud_hold(w, 1);
    ud_fill(w, 0, 0, wv_cw, wv_ch, k.bg);
    nhits = 0;
    draw_side(w, &l, &k);
    draw_head(w, &l, &k);
    if (view == 2)
        draw_month(w, &l, &k);
    else
        draw_days(w, &l, &k);
    draw_pop(w, &l, &k);
    ud_hold(w, 0);
}

/* --- changing things ---------------------------------------------- */

static void remove_event(int i)
{
    for (int j = i; j < nev - 1; j++) {
        uint8_t *d = (uint8_t *)&evs[j];
        const uint8_t *s = (const uint8_t *)&evs[j + 1];
        for (unsigned b = 0; b < sizeof(struct event); b++)
            d[b] = s[b];
    }
    nev--;
}

/* Done with the event opened: one made just now and left without a
   title was not wanted */
static void close_event(void)
{
    if (sel < 0)
        return;
    if (fresh && !evs[sel].title[0]) {
        remove_event(sel);
    } else {
        say("kept ", evs[sel].title);
    }
    sel = -1;
    fresh = 0;
    save();
}

static int cal_for_new(void)
{
    if (last_cal < ncal && !cals[last_cal].hidden)
        return last_cal;
    for (int i = 0; i < ncal; i++)
        if (!cals[i].hidden)
            return i;
    cals[0].hidden = 0;
    return 0;
}

static void new_event(int day, int start, int len)
{
    if (nev == MAX_EV || readonly)
        return;
    struct event *e = &evs[nev];
    e->day = day;
    e->start = start;
    e->len = len;
    e->cal = cal_for_new();
    e->zulu = 0;
    e->title[0] = e->cats_rest[0] = e->tzp[0] = 0;
    /* DTSTAMP, which every event must have: when it was made */
    scopy(e->extra, "DTSTAMP:", EXTRA_MAX);
    put_stamp(e->extra, today_d, now_min, EXTRA_MAX);
    sapp(e->extra, "Z\n", EXTRA_MAX);
    e->uid[0] = 0;
    sapp(e->uid, "threados-", UID_MAX);
    sapp_num(e->uid, day, UID_MAX);
    sapp(e->uid, "-", UID_MAX);
    sapp_num(e->uid, (int)(sys_ticks() & 0x7FFFFFFF), UID_MAX);
    sapp(e->uid, "-", UID_MAX);
    sapp_num(e->uid, ++uid_count, UID_MAX);
    sel = nev++;
    fresh = 1;
    char t[48] = "";
    put_stamp(t, day, start, sizeof(t));
    say("new ", t);
}

static int in(int x, int y, int rx, int ry, int rw, int rh)
{
    return x >= rx && x < rx + rw && y >= ry && y < ry + rh;
}

static void weave_click(int x, int y)
{
    if (sel >= 0 && pop_h) {
        if (in(x, y, pop_x, pop_y, WV_POP_W, pop_h)) {
            if (in(x, y, del_x, btn_y, btn_w, WV_POP_BTN_H)) {
                say("deleted ", evs[sel].title);
                remove_event(sel);
                sel = -1;
                fresh = 0;
                save();
            } else if (in(x, y, done_x, btn_y, btn_w, WV_POP_BTN_H)) {
                close_event();
            } else {
                for (int i = 0; i < ncal; i++)
                    if (in(x, y, chip_x[i], chip_y[i], chip_w[i],
                           WV_POP_CHIP_H)) {
                        evs[sel].cal = i;
                        last_cal = i;
                        dirty = 1;
                        say("calendar ", cals[i].name);
                    }
            }
            return;
        }
        close_event();
    }
    int bx = WV_SIDE_PAD, bw = WV_SIDE_W - 2 * WV_SIDE_PAD;
    if (x < WV_SIDE_W) {
        if (in(x, y, bx, WV_SIDE_PAD, bw, WV_NEW_H)) {
            /* today when it is shown, else the first day that is */
            int f0 = first_shown(), nd = days_shown();
            int day = today_d >= f0 && today_d < f0 + nd ? today_d
                    : view == 2 ? shown : f0;
            int start = day == today_d ? (now_min / 60 + 1) * 60 : 9 * 60;
            if (start > 23 * 60)
                start = 23 * 60;
            if (view == 2) {
                view = 0;
                show_day(day);
            }
            new_event(day, start, 60);
            if (start / 60 < top_hour || start / 60 >= top_hour + 8)
                top_hour = start / 60 > 2 ? start / 60 - 2 : 0;
            return;
        }
        if (in(x, y, bx + bw - 2 * WV_MINI_ARROW - 4, WV_MINI_Y,
               2 * WV_MINI_ARROW + 4, WV_MINI_ARROW)) {
            int by = x >= bx + bw - WV_MINI_ARROW ? 1 : -1;
            mini_m += by;
            if (mini_m > 12) {
                mini_m = 1;
                mini_y++;
            } else if (mini_m < 1) {
                mini_m = 12;
                mini_y--;
            }
            return;
        }
        int cell = bw / 7;
        if (y >= WV_MINI_GRID_Y && y < WV_MINI_GRID_Y + 6 * WV_MINI_ROW &&
            x >= bx && x < bx + 7 * cell) {
            int first = days_from_civil(mini_y, mini_m, 1);
            int z = first - dow(first) + (y - WV_MINI_GRID_Y) / WV_MINI_ROW * 7
                    + (x - bx) / cell;
            show_day(z);
            say_view();
            return;
        }
        if (y >= WV_CAL_LIST_Y && y < WV_CAL_LIST_Y + ncal * WV_CAL_ROW) {
            int i = (y - WV_CAL_LIST_Y) / WV_CAL_ROW;
            cals[i].hidden = !cals[i].hidden;
            say(cals[i].hidden ? "hid " : "showed ", cals[i].name);
            save();
        }
        return;
    }
    if (y < WV_HEAD_H) {
        int by = (WV_HEAD_H - WV_BTN_H) / 2;
        if (in(x, y, today_x, by, today_w, WV_BTN_H)) {
            show_day(today_d);
            say_view();
            return;
        }
        for (int i = 0; i < 3; i++)
            if (x >= seg_x[i] && x < seg_x[i + 1] && i != view) {
                view = i;
                say_view();
            }
        return;
    }
    for (int i = nhits - 1; i >= 0; i--)
        if (in(x, y, hits[i].x, hits[i].y, hits[i].w, hits[i].h)) {
            sel = hits[i].ev;
            fresh = 0;
            say("opened ", evs[sel].title);
            return;
        }
    if (view == 2) {
        int colw = (wv_cw - WV_SIDE_W) / 7;
        int gy = WV_HEAD_H + WV_MONTH_DOW_H, cell_h = (wv_ch - gy) / 6;
        if (y < gy)
            return;
        int c = (x - WV_SIDE_W) / colw, r = (y - gy) / cell_h;
        if (c > 6)
            c = 6;
        int z = first_shown() + r * 7 + c;
        view = 0;
        show_day(z);
        say_view();
        return;
    }
    int nd = days_shown();
    int gx0 = WV_SIDE_W + WV_GUTTER, colw = (wv_cw - gx0) / nd;
    if (x < gx0)
        return;
    int i = (x - gx0) / colw;
    if (i >= nd)
        i = nd - 1;
    int z = first_shown() + i;
    int gy0 = WV_HEAD_H + WV_DAYS_H;
    if (y >= WV_HEAD_H + WV_ALLDAY_Y - 4 && y < gy0) {
        new_event(z, -1, 1);
        return;
    }
    if (y >= gy0) {
        int m = top_hour * 60 + (y - gy0) * 60 / WV_HOUR_H;
        m -= m % 30;
        if (m > 23 * 60 + 30)
            m = 23 * 60 + 30;
        new_event(z, m, 60);
    }
}

static void weave_key(int c, int mods)
{
    if (sel >= 0) {
        struct event *e = &evs[sel];
        int n = slen(e->title);
        if (c == '\n' || c == '\r' || c == 27) {
            close_event();
        } else if (c == '\b' || c == 127) {
            while (n > 0 && (e->title[n - 1] & 0xC0) == 0x80)
                n--;                             /* a letter, not a byte */
            if (n > 0)
                e->title[n - 1] = 0;
            dirty = 1;
        } else if (c == KEY_UP || c == KEY_DOWN) {
            int by = c == KEY_UP ? -30 : 30;
            if (e->start < 0) {
                /* all day: nothing to move by the hour */
            } else if (mods & WEV_MOD_SHIFT) {
                e->len += by;
                if (e->len < 30)
                    e->len = 30;
            } else {
                e->start += by;
                if (e->start < 0) {
                    e->start += 1440;
                    e->day--;
                } else if (e->start >= 1440) {
                    e->start -= 1440;
                    e->day++;
                }
            }
            dirty = 1;
        } else if (c == KEY_LEFT || c == KEY_RIGHT) {
            e->day += c == KEY_LEFT ? -1 : 1;
            dirty = 1;
        } else if ((unsigned char)c >= 32 && n < TITLE_MAX - 1) {
            e->title[n] = (char)c;
            e->title[n + 1] = 0;
            dirty = 1;
        }
        if (sel >= 0) {
            int f0 = first_shown();
            if (evs[sel].day < f0 || evs[sel].day >= f0 + days_shown())
                show_day(evs[sel].day);
        }
        return;
    }
    if (c == KEY_LEFT || c == KEY_PGUP)
        step_view(-1);
    else if (c == KEY_RIGHT || c == KEY_PGDN)
        step_view(1);
    else if (c == KEY_HOME) {
        show_day(today_d);
        say_view();
    } else if (c == KEY_UP && top_hour > 0)
        top_hour--;
    else if (c == KEY_DOWN && top_hour < 23)
        top_hour++;
}

static void weave_main(void)
{
    static const int sz[2][2] = { { WV_W, WV_H }, { WV_W1, WV_H1 } };
    int w = -1;
    for (int i = 0; i < 2 && w < 0; i++) {
        w = (int)win_create(sz[i][0], sz[i][1],
                            ulocale_language_polish() ? "Kalendarz"
                                                      : "Calendar");
        wv_cw = sz[i][0];
        wv_ch = sz[i][1];
    }
    if (w < 0)
        return;
    print("[calendar] weave ");
    print_dec((uint32_t)wv_cw);
    print(" ");
    print_dec((uint32_t)wv_ch);
    print("\n");

    /* the file is in the home the program started in */
    char cwd[256];
    if (sys_getcwd(cwd, sizeof(cwd)) < 0 || !cwd[0])
        scopy(cwd, "/", sizeof(cwd));
    scopy(ics_path, cwd, sizeof(ics_path));
    if (ics_path[slen(ics_path) - 1] != '/')
        sapp(ics_path, "/", sizeof(ics_path));
    sapp(ics_path, ".calendar.ics", sizeof(ics_path));
    load();
    clock_now();
    show_day(today_d);
    if (now_min / 60 < top_hour)
        top_hour = now_min / 60;
    say_view();
    weave_draw(w);

    int last_min = now_min;
    for (;;) {
        int again = 0;
        struct win_event ev;
        while (win_poll(w, &ev) == 1) {
            if (ev.type == WEV_CLOSE) {
                if (sel >= 0)
                    close_event();
                else if (dirty)
                    save();
                sys_exit(0);
            }
            if (ev.type == WEV_SIZE) {
                wv_cw = ev.x;
                wv_ch = ev.y;
            } else if (ev.type == WEV_CLICK) {
                weave_click(ev.x, ev.y);
            } else if (ev.type == WEV_KEY) {
                weave_key((char)ev.val, ev.x);
            } else if (ev.type == WEV_SCROLL && ev.x >= WV_SIDE_W &&
                       view != 2) {
                top_hour -= (int)(int32_t)ev.val;
                int fit = (wv_ch - WV_HEAD_H - WV_DAYS_H) / WV_HOUR_H;
                if (top_hour > 24 - fit)
                    top_hour = 24 - fit;
                if (top_hour < 0)
                    top_hour = 0;
            }
            again = 1;
        }
        clock_now();
        if (now_min != last_min) {
            last_min = now_min;
            again = 1;
        }
        if (again)
            weave_draw(w);
        sys_sleep(100);
    }
}

void _start(void)
{
    struct ud_look l;
    ud_look(&l);
    if (l.style == UD_STYLE_WEAVE)
        weave_main();          /* back only when its window cannot be had */
    classic_main();
}
