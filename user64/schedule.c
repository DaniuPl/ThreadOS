/* schedule - the programs the desktop starts at a time of day
 *
 *   schedule                          the tasks, and when each runs next
 *   schedule add daily 02:00 CMD...   a task (also: weekly mon 09:30 CMD,
 *                                     hourly :15 CMD)
 *   schedule remove N                 the task numbered N in the list
 *
 * The tasks are ~/.schedule's lines (user/usched.h), which the desktop
 * reads each minute; this only reads and edits that file, keeping its
 * comments and anything else in it as they were. A line that is not a
 * task is named, so that a typing mistake does not go unseen - the
 * desktop passes such a line over in silence.
 *
 * Built against musl: the file is written whole, then put in place.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include "uapi.h"
#include "usched.h"

static char path[96], text[SCHED_FILE_MAX + 1];
static int len;

static const char *const wday_names[7] = {
    "Mon", "Tue", "Wed", "Thu", "Fri", "Sat", "Sun"
};
static const char *const month_names[12] = {
    "Jan", "Feb", "Mar", "Apr", "May", "Jun", "Jul", "Aug", "Sep", "Oct",
    "Nov", "Dec"
};

static int home_file(void)
{
    struct user_ctl c;
    memset(&c, 0, sizeof(c));
    c.op = USER_CTL_WHOAMI;
    if (sys_user(&c) != 0 || !c.name[0] || !c.index) {
        fprintf(stderr, "schedule: nobody is signed in with a home to "
                "keep a schedule in\n");
        return -1;
    }
    snprintf(path, sizeof(path), "/home/%s/.schedule", c.name);
    FILE *f = fopen(path, "rb");
    len = 0;
    if (f) {
        len = (int)fread(text, 1, SCHED_FILE_MAX, f);
        fclose(f);
    }
    text[len] = 0;
    return 0;
}

static int save(void)
{
    char tmp[112];
    snprintf(tmp, sizeof(tmp), "%s.new", path);
    FILE *f = fopen(tmp, "wb");
    if (!f || fwrite(text, 1, (size_t)len, f) != (size_t)len) {
        if (f)
            fclose(f);
        fprintf(stderr, "schedule: could not write %s\n", tmp);
        return 1;
    }
    fclose(f);
    if (rename(tmp, path) != 0) {
        fprintf(stderr, "schedule: could not put %s in place\n", path);
        return 1;
    }
    return 0;
}

/* minutes since 1970 on the machine's clock, as the desktop counts them */
static long long now_minute(void)
{
    return (long long)time(0) / 60;
}

static void when_text(long long m, char *out, int cap)
{
    long long day = m / 1440;
    /* back from days to a date: civil_from_days */
    long long z = day + 719468;
    long long era = (z >= 0 ? z : z - 146096) / 146097;
    long long doe = z - era * 146097;
    long long yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    long long doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    long long mp = (5 * doy + 2) / 153;
    int d = (int)(doy - (153 * mp + 2) / 5 + 1);
    int mo = (int)(mp < 10 ? mp + 3 : mp - 9);
    snprintf(out, (size_t)cap, "%s %d %s %02d:%02d",
             wday_names[sched_wday_of(day)], d, month_names[mo - 1],
             (int)(m % 1440 / 60), (int)(m % 60));
}

static int list(void)
{
    int i = 0, number = 0, line = 0;
    long long now = now_minute();
    while (i < len) {
        int start = i;
        while (i < len && text[i] != '\n')
            i++;
        line++;
        struct sched_task t;
        int r = sched_parse_line(text + start, i - start, &t);
        if (r > 0) {
            char form[SCHED_CMD + 32], next[40];
            sched_format(&t, form, (int)sizeof(form));
            when_text(sched_next(&t, now), next, (int)sizeof(next));
            printf("%2d  %-40s next %s\n", ++number, form, next);
        } else if (r < 0) {
            printf("    line %d is not a task: \"%.*s\"\n", line,
                   i - start > 60 ? 60 : i - start, text + start);
        }
        i++;
    }
    if (!number)
        printf("nothing is scheduled (schedule add daily 02:00 PROGRAM)\n");
    return 0;
}

static int add(int argc, char **argv)
{
    char line[SCHED_CMD + 64];
    int n = 0;
    for (int a = 2; a < argc && n < (int)sizeof(line) - 1; a++)
        n += snprintf(line + n, sizeof(line) - (size_t)n, "%s%s",
                      a > 2 ? " " : "", argv[a]);
    struct sched_task t;
    if (n >= (int)sizeof(line) - 1 || sched_parse_line(line, n, &t) <= 0) {
        fprintf(stderr, "schedule: not a task - daily HH:MM CMD, weekly "
                "mon HH:MM CMD or hourly :MM CMD\n");
        return 2;
    }
    struct sched_task have[SCHED_MAX];
    int count = sched_parse(text, len, have, SCHED_MAX, 0);
    for (int k = 0; k < count; k++)
        if (sched_id(&have[k]) == sched_id(&t)) {
            printf("already scheduled\n");
            return 0;
        }
    if (count >= SCHED_MAX) {
        fprintf(stderr, "schedule: %d tasks is all a schedule holds\n",
                SCHED_MAX);
        return 1;
    }
    char form[SCHED_CMD + 32];
    int fl = sched_format(&t, form, (int)sizeof(form));
    if (len + fl + 2 > SCHED_FILE_MAX) {
        fprintf(stderr, "schedule: the file is full\n");
        return 1;
    }
    if (len && text[len - 1] != '\n')
        text[len++] = '\n';
    memcpy(text + len, form, (size_t)fl);
    len += fl;
    text[len++] = '\n';
    text[len] = 0;
    if (save())
        return 1;
    char next[40];
    when_text(sched_next(&t, now_minute()), next, (int)sizeof(next));
    printf("scheduled: %s - first %s\n", form, next);
    return 0;
}

static int remove_task(const char *which)
{
    int want = atoi(which), number = 0, i = 0;
    while (i < len) {
        int start = i;
        while (i < len && text[i] != '\n')
            i++;
        int end = i < len ? i + 1 : i;
        struct sched_task t;
        if (sched_parse_line(text + start, i - start, &t) > 0 &&
            ++number == want) {
            char form[SCHED_CMD + 32];
            sched_format(&t, form, (int)sizeof(form));
            memmove(text + start, text + end, (size_t)(len - end));
            len -= end - start;
            text[len] = 0;
            if (save())
                return 1;
            printf("removed: %s\n", form);
            return 0;
        }
        i = end;
    }
    fprintf(stderr, "schedule: there is no task %s\n", which);
    return 1;
}

int main(int argc, char **argv)
{
    if (home_file() != 0)
        return 1;
    if (argc < 2)
        return list();
    if (!strcmp(argv[1], "add") && argc >= 5)
        return add(argc, argv);
    if (!strcmp(argv[1], "remove") && argc == 3)
        return remove_task(argv[2]);
    fprintf(stderr, "usage: schedule | schedule add daily HH:MM CMD | "
            "schedule remove N\n");
    return 2;
}
