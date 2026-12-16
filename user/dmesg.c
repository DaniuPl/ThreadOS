/* dmesg - what the kernel said since it started
 *
 *   dmesg           all of it (the newest 64 KiB)
 *   dmesg <text>    only the lines that contain <text>, in any case:
 *                   "dmesg usb", "dmesg net"
 *
 * The kernel's messages go to the serial port, and to the screen only
 * until the loading picture covers it. A laptop has no serial port, so
 * on the machines where a driver most needs explaining - a mouse that
 * does not move, a network card that gets no address - there was
 * nowhere to read why. The kernel keeps a copy (SYS64_KLOG), and this
 * prints it into the terminal, where it can be scrolled and read.
 */

#include "uapi.h"

#define LINE_MAX 512

static char line[LINE_MAX];
static int line_len;

static char lower(char c)
{
    return (c >= 'A' && c <= 'Z') ? (char)(c - 'A' + 'a') : c;
}

static int contains(const char *s, int n, const char *want)
{
    if (!want || !*want)
        return 1;
    for (int i = 0; i < n; i++) {
        int j = 0;
        while (want[j] && i + j < n && lower(s[i + j]) == lower(want[j]))
            j++;
        if (!want[j])
            return 1;
    }
    return 0;
}

static void flush(const char *want)
{
    if (contains(line, line_len, want)) {
        sys_write(1, line, (uint64_t)line_len);
        sys_write(1, "\n", 1);
    }
    line_len = 0;
}

/* The log as it was when dmesg started: what dmesg itself prints goes
   into the log too, and is not to be read back */
static char log[65536];

void _start(int argc, char **argv)
{
    const char *want = argc > 1 ? argv[1] : (const char *)0;
    int64_t n = sys_klog(log, sizeof(log));
    if (n < 0) {
        print("dmesg: the kernel keeps no log\n");
        sys_exit(1);
    }
    int64_t i = 0;
    /* A full log has lost its oldest bytes, and its first line most
       likely began among them: only whole lines are printed */
    if (n == (int64_t)sizeof(log))
        while (i < n && log[i++] != '\n')
            ;
    for (; i < n; i++) {
        char c = log[i];
        if (c == '\n') {
            flush(want);
            continue;
        }
        /* A line longer than this is cut, not lost: the rest goes
           out as a line of its own */
        if (line_len == LINE_MAX)
            flush(want);
        if (c != '\r')
            line[line_len++] = c;
    }
    if (line_len)
        flush(want);
    sys_exit(0);
}
