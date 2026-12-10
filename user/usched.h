/* usched.h - a person's schedule: programs started at a time of day
 *
 * ~/.schedule holds one task a line, a time and then the command the
 * desktop starts then, in the session of the person signed in:
 *
 *   daily 02:00 gmend --copy
 *   weekly mon 09:30 gmarket --updates
 *   hourly :15 gnotes
 *
 * '#' starts a comment line. The times are the machine's clock (the
 * RTC keeps local time). The desktop (kernel/desktop.c) reads the file
 * each minute, 'schedule' (user/schedule.c) lists and edits it, and a
 * program that wants to be started on its own - Mend's copy at night -
 * adds its line with the same functions.
 *
 * A machine that was off when a task was due starts it once when it is
 * next on, as anacron does: a copy at night that a laptop shut in its
 * bag missed is made in the morning instead of not at all. So the
 * desktop remembers when each task last ran, in ~/.schedule-ran, under
 * a number made from the task's own line.
 *
 * The kernel parses this file, which its owner writes, so every length
 * is checked against the bytes there are; tests/fuzz/harness.c runs it
 * on damaged files and holds its times against Python's datetime.
 *
 * Freestanding: no library calls, for the kernel as well as programs.
 */

#ifndef USCHED_H
#define USCHED_H

#define SCHED_CMD 96          /* a command, with its words, at most */
#define SCHED_MAX 32          /* tasks a schedule may hold */
#define SCHED_FILE_MAX 4096   /* bytes of ~/.schedule read */

enum { SCHED_HOURLY = 1, SCHED_DAILY, SCHED_WEEKLY };

struct sched_task {
    int kind;
    int wday;                 /* weekly: 0 Monday ... 6 Sunday */
    int hour, min;
    char cmd[SCHED_CMD];
};

static const char *const sched_wdays[7] = {
    "mon", "tue", "wed", "thu", "fri", "sat", "sun"
};

static inline int sched_word_is(const char *s, int n, const char *w)
{
    int i = 0;
    for (; i < n && w[i]; i++)
        if (s[i] != w[i])
            return 0;
    return i == n && !w[i];
}

static inline int sched_two(const char *s, int n, int at)
{
    if (at + 2 > n || s[at] < '0' || s[at] > '9' || s[at + 1] < '0' ||
        s[at + 1] > '9')
        return -1;
    return (s[at] - '0') * 10 + s[at + 1] - '0';
}

/* One line, without its newline: 1 a task, 0 nothing (blank or a
   comment), -1 not a task */
static inline int sched_parse_line(const char *s, int n, struct sched_task *t)
{
    int i = 0;
    while (i < n && (s[i] == ' ' || s[i] == '\t' || s[i] == '\r'))
        i++;
    if (i == n || s[i] == '#')
        return 0;
    while (n > i && (s[n - 1] == ' ' || s[n - 1] == '\t' || s[n - 1] == '\r'))
        n--;
    int w0 = i;
    while (i < n && s[i] != ' ' && s[i] != '\t')
        i++;
    int wl = i - w0;
    t->wday = 0;
    if (sched_word_is(s + w0, wl, "hourly"))
        t->kind = SCHED_HOURLY;
    else if (sched_word_is(s + w0, wl, "daily"))
        t->kind = SCHED_DAILY;
    else if (sched_word_is(s + w0, wl, "weekly"))
        t->kind = SCHED_WEEKLY;
    else
        return -1;
    while (i < n && (s[i] == ' ' || s[i] == '\t'))
        i++;
    if (t->kind == SCHED_WEEKLY) {
        int d0 = i;
        while (i < n && s[i] != ' ' && s[i] != '\t')
            i++;
        t->wday = -1;
        for (int d = 0; d < 7; d++)
            if (sched_word_is(s + d0, i - d0, sched_wdays[d]))
                t->wday = d;
        if (t->wday < 0)
            return -1;
        while (i < n && (s[i] == ' ' || s[i] == '\t'))
            i++;
    }
    /* the time: "HH:MM", or ":MM" for a task each hour */
    if (t->kind == SCHED_HOURLY) {
        if (i >= n || s[i] != ':')
            return -1;
        t->hour = 0;
        t->min = sched_two(s, n, i + 1);
        i += 3;
    } else {
        t->hour = sched_two(s, n, i);
        if (i + 2 >= n || s[i + 2] != ':')
            return -1;
        t->min = sched_two(s, n, i + 3);
        i += 5;
    }
    if (t->hour < 0 || t->hour > 23 || t->min < 0 || t->min > 59)
        return -1;
    if (i >= n || (s[i] != ' ' && s[i] != '\t'))
        return -1;
    while (i < n && (s[i] == ' ' || s[i] == '\t'))
        i++;
    /* the command: printable, and short enough for the desktop to start
       it as it is (no part of it cut off) */
    int c = 0;
    for (; i < n; i++) {
        unsigned char ch = (unsigned char)s[i];
        if (ch == '\t')
            ch = ' ';
        if (ch < 0x20 || ch > 0x7E || c >= SCHED_CMD - 1)
            return -1;
        t->cmd[c++] = (char)ch;
    }
    t->cmd[c] = 0;
    return c ? 1 : -1;
}

/* A whole file: the tasks in it, up to max; *bad counts the lines that
   were not tasks, so that 'schedule' can say which */
static inline int sched_parse(const char *buf, int n, struct sched_task *out,
                              int max, int *bad)
{
    int count = 0, i = 0;
    if (bad)
        *bad = 0;
    while (i < n) {
        int start = i;
        while (i < n && buf[i] != '\n')
            i++;
        struct sched_task t;
        int r = sched_parse_line(buf + start, i - start, &t);
        if (r > 0 && count < max)
            out[count++] = t;
        else if (r < 0 && bad)
            (*bad)++;
        i++;
    }
    return count;
}

/* A task as its line, the form the file keeps: the length written, or
   -1 when it does not fit */
static inline int sched_format(const struct sched_task *t, char *out, int cap)
{
    int n = 0;
    const char *kind = t->kind == SCHED_HOURLY ? "hourly"
                     : t->kind == SCHED_WEEKLY ? "weekly" : "daily";
    for (int i = 0; kind[i]; i++)
        if (n < cap)
            out[n++] = kind[i];
    if (n < cap)
        out[n++] = ' ';
    if (t->kind == SCHED_WEEKLY && t->wday >= 0 && t->wday < 7) {
        for (int i = 0; i < 3; i++)
            if (n < cap)
                out[n++] = sched_wdays[t->wday][i];
        if (n < cap)
            out[n++] = ' ';
    }
    if (t->kind != SCHED_HOURLY) {
        if (n + 2 <= cap) {
            out[n++] = (char)('0' + t->hour / 10);
            out[n++] = (char)('0' + t->hour % 10);
        }
    }
    if (n + 4 <= cap) {
        out[n++] = ':';
        out[n++] = (char)('0' + t->min / 10);
        out[n++] = (char)('0' + t->min % 10);
        out[n++] = ' ';
    }
    for (int i = 0; t->cmd[i]; i++)
        if (n < cap)
            out[n++] = t->cmd[i];
    if (n >= cap)
        return -1;
    out[n] = 0;
    return n;
}

/* The number a task's last run is kept under: its line, hashed
   (FNV-1a), so that a task changed in any way is a new task */
static inline unsigned sched_id(const struct sched_task *t)
{
    char line[SCHED_CMD + 32];
    int n = sched_format(t, line, (int)sizeof(line));
    unsigned h = 2166136261u;
    for (int i = 0; i < n; i++) {
        h ^= (unsigned char)line[i];
        h *= 16777619u;
    }
    return h;
}

/* --- time, in minutes since 1970 ----------------------------------- */

/* Days from 1970-01-01 to a date of the proleptic Gregorian calendar
   (Howard Hinnant's days_from_civil) */
static inline long long sched_days(int y, int m, int d)
{
    y -= m <= 2;
    long long era = (y >= 0 ? y : y - 399) / 400;
    long long yoe = y - era * 400;
    long long doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    long long doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + doe - 719468;
}

static inline long long sched_minute(int y, int mo, int d, int h, int mi)
{
    return (sched_days(y, mo, d) * 24 + h) * 60 + mi;
}

/* 0 Monday ... 6 Sunday, of a day counted from 1970 (a Thursday) */
static inline int sched_wday_of(long long day)
{
    long long w = (day + 3) % 7;
    return (int)(w < 0 ? w + 7 : w);
}

/* When the task was last due, at or before minute 'now' */
static inline long long sched_prev(const struct sched_task *t, long long now)
{
    long long day = now >= 0 ? now / 1440 : -((-now + 1439) / 1440);
    long long in_day = now - day * 1440;
    if (t->kind == SCHED_HOURLY) {
        long long hour = now >= 0 ? now / 60 : -((-now + 59) / 60);
        long long at = hour * 60 + t->min;
        return at <= now ? at : at - 60;
    }
    long long at = (long long)t->hour * 60 + t->min;
    if (t->kind == SCHED_DAILY)
        return day * 1440 + (at <= in_day ? at : at - 1440);
    int back = sched_wday_of(day) - t->wday;
    if (back < 0)
        back += 7;
    long long due = (day - back) * 1440 + at;
    return due <= now ? due : due - 7 * 1440;
}

/* When it is next due, after minute 'now' */
static inline long long sched_next(const struct sched_task *t, long long now)
{
    long long step = t->kind == SCHED_HOURLY ? 60
                   : t->kind == SCHED_DAILY ? 1440 : 7 * 1440;
    return sched_prev(t, now) + step;
}

/* --- ~/.schedule-ran: "ID MINUTE" a line, ID in hex ----------------- */

static inline int sched_parse_ran(const char *buf, int n, unsigned *ids,
                                  long long *mins, int max)
{
    int count = 0, i = 0;
    while (i < n && count < max) {
        unsigned id = 0;
        int digits = 0;
        for (; i < n && digits < 8; i++, digits++) {
            char c = buf[i];
            int v = c >= '0' && c <= '9' ? c - '0'
                  : c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1;
            if (v < 0)
                break;
            id = id << 4 | (unsigned)v;
        }
        long long m = 0;
        int ok = digits == 8 && i < n && buf[i] == ' ';
        int mdigits = 0;
        if (ok)
            for (i++; i < n && buf[i] >= '0' && buf[i] <= '9' && mdigits < 12;
                 i++, mdigits++)
                m = m * 10 + (buf[i] - '0');
        ok = ok && mdigits > 0 && (i == n || buf[i] == '\n');
        if (ok) {
            ids[count] = id;
            mins[count] = m;
            count++;
        }
        while (i < n && buf[i] != '\n')
            i++;
        i++;
    }
    return count;
}

static inline int sched_format_ran(unsigned id, long long m, char *out,
                                   int cap)
{
    char tmp[32];
    int n = 0, k = 0;
    if (cap < 24)
        return -1;
    for (int s = 28; s >= 0; s -= 4)
        out[n++] = "0123456789abcdef"[(id >> s) & 15];
    out[n++] = ' ';
    if (m < 0)
        m = 0;
    do {
        tmp[k++] = (char)('0' + m % 10);
        m /= 10;
    } while (m && k < 20);
    while (k)
        out[n++] = tmp[--k];
    out[n++] = '\n';
    out[n] = 0;
    return n;
}

#endif
