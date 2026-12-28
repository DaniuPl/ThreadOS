/* gterm - a terminal in a desktop window (ring 3)
 *
 * What was here before ran one command and drew what it printed. Every
 * command wiped out the one before it, the window was 240x150 whatever
 * the person did with it, there was no cursor, no history, no way back
 * to what had scrolled past and no way to change directory. It proved
 * that a program in ring 3 could start another one and read its output.
 * It was not a terminal.
 *
 * A terminal is a session. What has been run stays on the screen above
 * what is being typed, the prompt says where you are, the arrows go
 * back to what you typed before, and the window's size decides how much
 * of it you see - not a number written into the program.
 *
 * So this one keeps a ring of lines, echoes the prompt and the command
 * into it the way a real one does, appends the output as it is read,
 * and draws the tail of it above the line being edited. PgUp/PgDn walk
 * back through what has scrolled by. Left, right, Home and End move
 * inside the line, and typing inserts where the cursor is. 'cd' changes
 * the directory - and the prompt says so at once, which is the whole
 * point of a prompt.
 *
 * A command is started and its output captured with fork, dup2, exec
 * and pipe: the kernel has no call that does it in one go, so the
 * terminal builds even a whole pipeline out of those itself.
 */

#include "udraw.h"
#include "ulocale.h"
#include "uterm.h"

/* Drawn the way the desktop draws, in its theme: the terminal's ground
   is the theme's field - the surface things are typed into - its text
   DejaVu Sans Mono, the prompt in the theme's green. The letters sit
   on a grid of cells (ud_cells): a terminal's columns are a promise
   the font's own advances do not keep. */
#define CELL     8            /* a column */
#define TERM_PX  12           /* the letters' size */
#define TERM_BASE 12          /* the baseline, from a row's top */

/* The size the window opens with. From then on it is whatever the
   person pulled it to, and the desktop says so with WEV_SIZE. */
#define W0 400
#define H0 320

#define COLS_MAX 96           /* the widest line we keep */
#define ROWS_MAX 48
#define SCROLL   140          /* how many lines back you can look */
#define LINE_MAX 120
#define HIST_N   12
#define ROW_H    16
#define PAD      4
#define OUTFILE  "termout"

/* The screen buffer: a ring, because a terminal always throws the
   oldest line away and never the newest. Moving fourteen kilobytes up
   by one line on every newline would be the other way of doing it. */
/* A line holds COLS_MAX columns; a column is a character, and a
   character beyond ASCII (a Polish letter) is two bytes of UTF-8 */
#define LINE_BYTES (2 * COLS_MAX)


static int  term_win = -1;     /* the window, so the prompt can rename it */

/* Asking for the password: the next line typed is not a command but a
   password, and the command it is for waits here. Nothing else about
   the terminal changes - the same buffer, the same editing; only what
   is drawn and what is done with it. */

/* A program that is running RIGHT NOW.
 *
 * It used to be started and waited for, and the window did nothing at
 * all in the meantime: it could not be moved, could not be closed, and
 * showed nothing until the program had ended. Which meant that a
 * program that does not end - and 'spin' is one - took the terminal
 * with it.
 *
 * Now the terminal starts it, keeps drawing, and reads what it has
 * written so far on every pass. 'shown' is how much of that output has
 * already been put on the screen, so that reading again brings only
 * what is new. */
/* The way IN to the running program: the write end of the pipe that is
   its stdin. What is typed while it runs goes there, which is the
   whole difference between running a program and talking to one. -1
   when there is nobody to talk to. */

/* Selecting with the mouse.
 *
 * A selection is two places in the ring of lines - not two places on
 * the screen: what is selected stays selected when the view scrolls
 * under it. 'sel_line' is an index into the ring (0 = the oldest line
 * kept), 'sel_col' a column in that line.
 *
 * Letting the button go copies what is between them, the way it works
 * in a terminal that has had a mouse for forty years: selecting IS
 * copying, and there is nothing else to press. */
/* A session: everything above, once for each tab. Under Weave a window
   holds several (docs/weave/canvas/TermW.dc.html), each with its own
   lines, history, directory and running program; the code reads the
   one in front through S, by the names it always had. */
#define SESS_MAX 6
struct session {
    char s_lines[SCROLL][LINE_BYTES + 1];
    int s_line_len[SCROLL];
    char s_line_cmd[SCROLL];        /* the line is a command as it was typed */
    int s_first, s_count, s_view;
    char s_input[LINE_MAX];
    int s_ilen, s_icur;
    char s_hist[HIST_N][LINE_MAX];
    int s_hist_n, s_hist_pos;
    char s_prompt[48];
    int s_plen;
    int s_asking;
    char s_pending[LINE_MAX];
    int32_t s_running, s_helper;
    uint32_t s_shown;
    int s_in_fd;
    int s_sel_on, s_sel_drag, s_sel_line0, s_sel_col0, s_sel_line1, s_sel_col1;
    char cwd[128];                /* where it stands */
    char outfile[12];             /* what its program writes, in there */
    char what[LINE_MAX];          /* the command running */
    uint32_t started;             /* when it started, in ticks */
    int long_one;                 /* -1, or its place among the long ones */
};
static struct session sess[SESS_MAX];
static int nsess, cur_s;
static struct session *S = &sess[0];
#define lines     (S->s_lines)
#define line_len  (S->s_line_len)
#define line_cmd  (S->s_line_cmd)
#define first     (S->s_first)
#define count     (S->s_count)
#define view      (S->s_view)
#define input     (S->s_input)
#define ilen      (S->s_ilen)
#define icur      (S->s_icur)
#define hist      (S->s_hist)
#define hist_n    (S->s_hist_n)
#define hist_pos  (S->s_hist_pos)
#define prompt    (S->s_prompt)
#define plen      (S->s_plen)
#define asking    (S->s_asking)
#define pending   (S->s_pending)
#define running   (S->s_running)
#define helper    (S->s_helper)
#define shown     (S->s_shown)
#define in_fd     (S->s_in_fd)
#define sel_on    (S->s_sel_on)
#define sel_drag  (S->s_sel_drag)
#define sel_line0 (S->s_sel_line0)
#define sel_col0  (S->s_sel_col0)
#define sel_line1 (S->s_sel_line1)
#define sel_col1  (S->s_sel_col1)

static int  cw = W0, ch = H0;  /* the content area, as it is now */

/* Under Weave (docs/weave/canvas/TermW.dc.html): a larger window, the
   sessions as tabs along its top, the letters in JetBrains Mono at
   13.5/1.6, and on the right the commands that took a while */
#define WV_W 1100
#define WV_H 640
#define WV_W1 860
#define WV_H1 560
#define WV_TAB_H 40           /* the strip of tabs */
#define WV_TAB_IN 33          /* a tab, standing on the strip's foot */
#define WV_TAB_PX 12
#define WV_ASIDE_W 260
#define WV_PAD_X 20
#define WV_PAD_Y 16
#define WV_ROW_H 21
#define WV_TERM_PX 13
#define WV_TERM_BASE 15
#define WV_RUN_H 52           /* a command on the right */
#define WV_LONG_S 10          /* what "a while" is */
static int wv;                /* the style is Weave */
static int pad_x = PAD, pad_y = PAD, row_h = ROW_H, cell = CELL;
static int term_px = TERM_PX, term_base = TERM_BASE;
static int term_win_w;        /* the window, for the shuttle and notes */
static int  cols = 48, rows = 23;

/* --- small helpers ------------------------------------------------- */

static int t_len(const char *s)
{
    int n = 0;
    while (s[n])
        n++;
    return n;
}

static int t_eq(const char *a, const char *b)
{
    while (*a && *a == *b) {
        a++;
        b++;
    }
    return *a == *b;
}

static int t_starts(const char *s, const char *p)
{
    while (*p)
        if (*s++ != *p++)
            return 0;
    return 1;
}

/* --- characters of more than one byte ---------------------------------- */

static int u_cont(char c) { return ((unsigned char)c & 0xC0) == 0x80; }

/* How many columns the first n bytes of s take */
static int u_cols(const char *s, int n)
{
    int c = 0;
    for (int i = 0; i < n && s[i]; i++)
        if (!u_cont(s[i]))
            c++;
    return c;
}

/* The byte where column col of s (n bytes) begins - n past the end */
static int u_byte(const char *s, int n, int col)
{
    for (int i = 0; i < n; i++)
        if (!u_cont(s[i]) && col-- == 0)
            return i;
    return n;
}

/* At most 'cols' whole characters of src into dst */
static void u_copy(char *dst, const char *src, int cols)
{
    int i = 0, c = 0;
    while (src[i]) {
        if (!u_cont(src[i]) && c++ == cols)
            break;
        dst[i] = src[i];
        i++;
    }
    dst[i] = 0;
}

static void t_copy(char *dst, const char *src, int max)
{
    int i = 0;
    while (src[i] && i < max - 1) {
        dst[i] = src[i];
        i++;
    }
    dst[i] = 0;
}

/* --- the ring of lines --------------------------------------------- */

static int at(int i) { return (first + i) % SCROLL; }

static void new_line(void)
{
    if (count == SCROLL) {         /* full - the oldest one goes */
        first = (first + 1) % SCROLL;
        count--;
    }
    int k = (first + count) % SCROLL;
    lines[k][0] = 0;
    line_len[k] = 0;
    line_cmd[k] = 0;
    count++;
}

static void put_char(char c)
{
    if (count == 0)
        new_line();
    if (c == '\r')
        return;
    if (c == '\n') {
        new_line();
        return;
    }
    if (c == '\t') {
        do
            put_char(' ');
        while (u_cols(lines[at(count - 1)], line_len[at(count - 1)]) % 8);
        return;
    }
    if ((unsigned char)c < 0x20 || c == 0x7F)
        c = '.';                   /* whatever it was, it is not text */

    int k = at(count - 1);
    /* Wrapping happens as the text arrives, at the width the window has
       then. Making the window wider afterwards does not re-flow what is
       already written - the same as in a terminal that has scrolled. A
       letter's second byte stays with its first. */
    if (!u_cont(c) && (u_cols(lines[k], line_len[k]) >= cols ||
                       line_len[k] >= LINE_BYTES - 4)) {
        new_line();
        k = at(count - 1);
    }
    if (line_len[k] >= LINE_BYTES)
        return;
    lines[k][line_len[k]++] = c;
    lines[k][line_len[k]] = 0;
}

static void put_str(const char *s)
{
    while (*s)
        put_char(*s++);
}

static void put_str_locale(const char *english, const char *polish)
{
    put_str(ulocale_language_polish() ? polish : english);
}

static void put_num(int32_t v)
{
    char buf[12];
    int n = 0;
    if (v < 0) {
        put_char('-');
        v = -v;
    }
    do {
        buf[n++] = (char)('0' + v % 10);
        v /= 10;
    } while (v);
    while (n)
        put_char(buf[--n]);
}

/* --- the one thing that depends on the processor mode --------------- */


/* Long mode: fork, dup2, exec, wait - the terminal builds the
   redirection itself, because the kernel has no call that does all of
   it in one go. */

static struct uterm_args pipe_args;

static void split(char *text)
{
    if (uterm_split_args(text, &pipe_args) < 0)
        pipe_args.argc = 0;
}

static void term_cwd(char *buf, int len)
{
    sys_getcwd(buf, (uint64_t)len);
}

/* Opens the output file from scratch: a shorter result must not leave
   the tail of a longer one behind it. */
static int out_file(void)
{
    sys_unlink(S->outfile);
    return (int)sys_open(S->outfile, O_CREATE | O_WRITE);
}

/* Starts the program and comes straight back with its pid. Whether
   there is such a program at all is not known yet: in long mode that
   answer comes from the child, as the exit code 127 of a failed exec.
   So it arrives later, where the exit code does. */
static int32_t start_one(char *cmd)
{
    int fd = -1;
    int32_t pid = uterm_start_one(cmd, S->outfile, (const char *)0, &fd);
    if (pid < 0)
        return -2;
    in_fd = fd;
    return (int32_t)pid;
}

/* 'a | b': the pipe belongs to the terminal, both its ends are handed
   to the children and BOTH are then closed here - otherwise the second
   program would wait for an end of data that never comes. */
static int32_t start_pipe(char *left, char *right)
{
    int fd[2];
    if (sys_pipe(fd) < 0)
        return -2;
    int out = out_file();
    if (out < 0) {
        sys_close(fd[0]);
        sys_close(fd[1]);
        return -2;
    }

    int64_t a = sys_fork();
    if (a == 0) {
        sys_close(fd[0]);
        sys_close(out);
        sys_dup2(fd[1], FD_STDOUT);
        sys_close(fd[1]);
        split(left);
        if (pipe_args.argc > 0)
            sys_exec(pipe_args.argv[0], pipe_args.argv);
        sys_exit(127);
    }
    int64_t b = sys_fork();
    if (b == 0) {
        sys_close(fd[1]);
        sys_dup2(fd[0], FD_STDIN);
        sys_close(fd[0]);
        sys_dup2(out, FD_STDOUT);
        sys_close(out);
        split(right);
        if (pipe_args.argc > 0)
            sys_exec(pipe_args.argv[0], pipe_args.argv);
        sys_exit(127);
    }
    sys_close(fd[0]);
    sys_close(fd[1]);
    sys_close(out);
    if (a < 0 || b < 0)
        return -2;

    /* The right-hand side is the one whose output is shown, so it is
       the one we watch. The left one is collected when it is over -
       by then it has nothing left to do. */
    helper = (int32_t)a;
    return (int32_t)b;
}


/* --- running a line ------------------------------------------------- */

static void refresh_prompt(void)
{
    char dir[32];
    dir[0] = 0;
    term_cwd(dir, (int)sizeof(dir));
    term_cwd(S->cwd, (int)sizeof(S->cwd));
    if (!dir[0]) {
        dir[0] = '/';
        dir[1] = 0;
    }
    int i = 0;
    while (dir[i] && i < (int)sizeof(prompt) - 3) {
        prompt[i] = dir[i];
        i++;
    }
    /* '#' for an admin and '>' for everybody else - so that what you
       are is on the screen and not something to remember */
    prompt[i++] = sys_level() == LEVEL_ADMIN ? '#' : '>';
    prompt[i++] = ' ';
    prompt[i] = 0;
    plen = i;

    /* And the window says where it is standing. Two terminals in two
       directories are two windows called "Terminal" otherwise - and it
       is the taskbar, which shows this name under the pointer, that
       has to tell them apart. */
    char t[48];
    int n = 0;
    const char *pre = "Terminal: ";
    for (int k = 0; pre[k]; k++)
        t[n++] = pre[k];
    for (int k = 0; dir[k] && n < (int)sizeof(t) - 1; k++)
        t[n++] = dir[k];
    t[n] = 0;
    if (term_win >= 0)
        win_title(term_win, t);
}

/* Shows whatever the running program has written since the last look.
 *
 * The output goes to a file, so 'what is new' is simply 'what is past
 * the point we stopped at' - we seek there and read to the end. Called
 * on every pass of the main loop, so a program that prints as it goes
 * is seen printing as it goes, rather than all at once when it is
 * over.
 *
 * What does not fit in the ring of lines scrolls away, exactly as it
 * would in a terminal. */
static void show_new_output(void)
{
    char buf[256];
    for (;;) {
        int32_t n = uterm_read_new(S->outfile, &shown, buf, sizeof(buf));
        if (n <= 0)
            break;
        for (int32_t i = 0; i < n; i++)
            put_char(buf[i]);
        if (n < (int32_t)sizeof(buf))
            break;
    }
}

static void remember(const char *cmd)
{
    if (hist_n && t_eq(hist[(hist_n - 1) % HIST_N], cmd))
        return;                    /* the same as the last one */
    t_copy(hist[hist_n % HIST_N], cmd, LINE_MAX);
    hist_n++;
}

/* Runs what was waiting for the password, as an admin, and steps back
   down at once. One command, not a session - the right is given to the
   thing that was asked for and to nothing else. */
static void run_pending(void);
static void run_program(char *line);
static void watch_running(void);
static void close_session(int k);

static void run_line(void)
{
    char cmd[LINE_MAX];
    input[ilen] = 0;
    t_copy(cmd, input, sizeof(cmd));
    ilen = 0;
    icur = 0;
    input[0] = 0;              /* the line is gone, not merely 'empty' */
    view = 0;

    /* The password: never echoed, never remembered, never put on the
       screen - the line above shows stars and this one shows nothing */
    if (asking) {
        asking = 0;
        put_char('\n');
        if (sys_auth(cmd) != 0) {
            put_str_locale("sudo: wrong password\n", "sudo: błędne hasło\n");
            pending[0] = 0;
            return;
        }
        run_pending();
        sys_drop();
        refresh_prompt();
        return;
    }

    /* The command goes onto the screen with its prompt, the way it
       happened - so that what is above the cursor is a record of the
       session and not just a pile of output */
    put_str(prompt);
    if (count)
        line_cmd[at(count - 1)] = 1;
    put_str(cmd);
    put_char('\n');

    int i = 0;
    while (cmd[i] == ' ')
        i++;
    char *line = cmd + i;
    if (!*line)
        return;

    remember(line);
    hist_pos = hist_n;

    if (t_eq(line, "whoami")) {
        if (sys_level() == LEVEL_ADMIN)
            put_str_locale("admin - you can change the system\n",
                           "administrator — możesz zmieniać system\n");
        else
            put_str_locale("plain user - use 'sudo' to change the system\n",
                           "zwykły użytkownik — użyj 'sudo', aby zmieniać system\n");
        return;
    }
    if (t_eq(line, "sudo") || t_starts(line, "sudo ")) {
        const char *rest = line + 4;
        while (*rest == ' ')
            rest++;
        if (!*rest) {
            put_str_locale("sudo: which command?\n", "sudo: jakie polecenie?\n");
            return;
        }
        if (sys_level() == LEVEL_ADMIN) {   /* already, so no asking */
            t_copy(pending, rest, LINE_MAX);
            run_pending();
            return;
        }
        t_copy(pending, rest, LINE_MAX);
        asking = 1;
        put_str_locale("password: ", "hasło: ");
        return;
    }
    if (t_eq(line, "clear")) {
        first = 0;
        count = 0;
        return;
    }
    if (t_eq(line, "exit")) {
        if (nsess > 1) {
            close_session(cur_s);
            return;
        }
        sys_exit(0);
    }
    if (t_eq(line, "help")) {
        put_str_locale("built in: cd <dir>, clear, exit, help, whoami, "
                       "sudo <command>\n",
                       "wbudowane: cd <katalog>, clear, exit, help, whoami, "
                       "sudo <polecenie>\n");
        put_str_locale("lspci (also 'hardware') lists PCI devices; ifconfig "
                       "shows network settings\n",
                       "lspci (także 'hardware') pokazuje urządzenia PCI; "
                       "ifconfig wyświetla ustawienia sieci\n");
        put_str_locale("dmesg [text]: what the kernel said ('dmesg usb' - "
                       "only about USB)\n",
                       "dmesg [tekst]: komunikaty jądra ('dmesg usb' - "
                       "tylko o USB)\n");
        put_str_locale("commands: ls pwd cat head wc cp mv rm mkdir touch "
                       "echo ps kill free uptime date uname hostname set\n",
                       "polecenia: ls pwd cat head wc cp mv rm mkdir touch "
                       "echo ps kill free uptime date uname hostname set\n");
        put_str_locale("other commands run from disk or initrd; 'a | b' works\n",
                       "pozostałe polecenia uruchamiają się z dysku lub "
                       "initrd; działa 'a | b'\n");
        put_str_locale("arrows: history and moving in the line; "
                       "PgUp/PgDn: scrolling\n",
                       "strzałki: historia i edycja wiersza; "
                       "PgUp/PgDn: przewijanie\n");
        return;
    }
    if (t_eq(line, "cd") || t_starts(line, "cd ")) {
        const char *path = line + 2;
        while (*path == ' ')
            path++;
        if (!*path)
            path = "/";
        if (sys_chdir(path) < 0) {
            put_str_locale("cd: no such directory: ",
                           "cd: brak takiego katalogu: ");
            put_str(path);
            put_char('\n');
        } else {
            refresh_prompt();
        }
        return;
    }

    run_program(line);
}

/* The everyday commands - ls, ps, free and the rest - live in one
   program, 'core' (user/core.c): 'ls -l' typed here runs 'core ls -l'.
   The list is core's; a name not on it is a program of its own. */
static const char *const core_cmds[] = {
    "ls", "pwd", "cat", "head", "wc", "cp", "mv", "rm", "mkdir", "touch",
    "echo", "ps", "kill", "free", "uptime", "date", "uname", "hostname",
    "set"
};
static char routed[2][LINE_MAX + 8];

static char *route(char *cmd, int k)
{
    while (*cmd == ' ')
        cmd++;
    int n = 0;
    while (cmd[n] && cmd[n] != ' ')
        n++;
    for (int i = 0; i < (int)(sizeof(core_cmds) / sizeof(core_cmds[0])); i++) {
        const char *c = core_cmds[i];
        if (t_len(c) != n || !t_starts(cmd, c))
            continue;
        t_copy(routed[k], "core ", LINE_MAX + 8);
        t_copy(routed[k] + 5, cmd, LINE_MAX + 3);
        return routed[k];
    }
    return cmd;
}

/* Starts a program (or two joined by a pipe) and shows what it wrote.
   Kept apart from the line above it because 'sudo' runs a command that
   was typed a moment earlier, not the line that has just been read. */
static void run_program(char *line)
{
    /* 'a | b' - one pipe, which is what a person types */
    char *bar = (char *)0;
    for (char *s = line; *s; s++)
        if (*s == '|') {
            bar = s;
            break;
        }

    int32_t pid;
    helper = 0;
    shown = 0;
    if (bar) {
        *bar = 0;
        char *right = bar + 1;
        while (*right == ' ')
            right++;
        pid = start_pipe(route(line, 0), route(right, 1));
    } else {
        pid = start_one(route(line, 0));
    }

    if (pid == -1) {
        put_str_locale("no such program: ", "brak programu: ");
        put_str(line);
        put_char('\n');
        return;
    }
    if (pid < 0) {
        put_str_locale("could not start it\n", "nie udało się go uruchomić\n");
        return;
    }

    /* From here the terminal goes back to drawing. The program writes,
       we read what is new on every pass, and the end of it is noticed
       in the same place - see watch_running(). */
    running = pid;
    S->started = (uint32_t)sys_getticks();
    S->long_one = -1;
    if (bar)
        *bar = '|';
    t_copy(S->what, line, LINE_MAX);
}

/* --- commands that took a while (Weave) ---------------------------- */

/* A command running longer than WV_LONG_S seconds goes onto the list on
   the right and onto the shuttle, and a note tells Threads when it ends
   - even if Term is out of sight */
#define RUNS_MAX 6
#define RUN_GOING   0
#define RUN_DONE    1
#define RUN_STOPPED 2
static struct run {
    char cmd[40];
    int state, code;
    uint32_t started, ended;     /* ticks */
} runs[RUNS_MAX];
static int nruns;

static void say(const char *a, const char *b)
{
    print("[term] ");
    print(a);
    print(b);
    print("\n");
}

/* "1 min 12 s", "41 s" */
static void put_span(char *out, int cap, uint32_t secs)
{
    char d[12];
    int n = 0;
    if (secs >= 60) {
        uint32_t m = secs / 60;
        int k = 0;
        do d[k++] = (char)('0' + m % 10); while ((m /= 10) && k < 10);
        while (k && n < cap - 1) out[n++] = d[--k];
        for (const char *t = " min "; *t && n < cap - 1; t++) out[n++] = *t;
        secs %= 60;
    }
    int k = 0;
    do d[k++] = (char)('0' + secs % 10); while ((secs /= 10) && k < 10);
    while (k && n < cap - 1) out[n++] = d[--k];
    for (const char *t = " s"; *t && n < cap - 1; t++) out[n++] = *t;
    out[n] = 0;
}

static uint32_t secs_since(uint32_t ticks)
{
    return ((uint32_t)sys_getticks() - ticks) / 100;
}

/* Called for a running session: once it has run long enough, it is one
   of the long ones */
static void long_check(void)
{
    if (!wv || !running || S->long_one >= 0 ||
        secs_since(S->started) < WV_LONG_S)
        return;
    /* the newest first; the oldest finished one makes room */
    if (nruns == RUNS_MAX)
        nruns--;
    for (int i = nruns; i > 0; i--)
        runs[i] = runs[i - 1];
    for (int k = 0; k < SESS_MAX; k++)
        if (sess[k].long_one >= 0)
            sess[k].long_one++;
    nruns++;
    t_copy(runs[0].cmd, S->what, (int)sizeof(runs[0].cmd));
    runs[0].state = RUN_GOING;
    runs[0].started = S->started;
    runs[0].code = 0;
    S->long_one = 0;
    shuttle_set(term_win_w, SHUTTLE_CALL, (int)secs_since(S->started), 0,
                runs[0].cmd, "running in Term");
    say("long: ", runs[0].cmd);
}

/* ...and when it ends: how, after how long, on the list, and to Threads */
static void long_end(int code)
{
    if (S->long_one < 0 || S->long_one >= nruns)
        return;
    struct run *r = &runs[S->long_one];
    S->long_one = -1;
    r->ended = (uint32_t)sys_getticks();
    r->code = code;
    r->state = code ? RUN_STOPPED : RUN_DONE;
    char span[24], body[80];
    put_span(span, (int)sizeof(span), (r->ended - r->started) / 100);
    int n = 0;
    for (const char *t = r->cmd; *t && n < 60; t++)
        body[n++] = *t;
    /* a code below zero is a program stopped by a signal - Ctrl+C - and
       has no exit code of its own to show */
    const char *how = code < 0 ? " stopped" : code ? " stopped \xC2\xB7 exit "
                                                   : " done \xC2\xB7 ";
    for (const char *t = how; *t; t++)
        body[n++] = *t;
    if (code < 0) {
        body[n] = 0;
    } else if (code) {
        char d[12];
        int k = 0, v = code;
        do d[k++] = (char)('0' + v % 10); while ((v /= 10) && k < 10);
        while (k)
            body[n++] = d[--k];
        body[n] = 0;
    } else {
        for (const char *t = span; *t && n < 78; t++)
            body[n++] = *t;
        body[n] = 0;
    }
    shuttle_set(term_win_w, SHUTTLE_END, 0, 0, "", "");
    note_send(term_win_w, NOTE_NORMAL, "Term", body, "", "");
    say("ended: ", body);
}

/* Is the program still running, and what has it written? Called on
   every pass of the main loop, which is what makes the difference
   between a window that has frozen and a window that is waiting. */
static void watch_running(void)
{
    int code = 0;
    int32_t rc = sys_trywait(running, &code);

    /* Read AFTER asking whether it has ended: anything written between
       the two is then still caught by the final read below. */
    show_new_output();
    if (rc == -3)
        return;                    /* still going */

    show_new_output();             /* the last of it */
    running = 0;
    long_end(code == 127 ? 127 : code);
    if (in_fd >= 0) {
        sys_close(in_fd);          /* nobody left to talk to */
        in_fd = -1;
    }

    /* The other half of a pipe has nothing left to do once the right
       side is over; collecting it keeps the process table clean. */
    if (helper) {
        int hc = 0;
        for (int i = 0; i < 50 && sys_trywait(helper, &hc) == -3; i++)
            sys_sleep(10);
        helper = 0;
    }

    /* A program whose last line has no newline would leave the next
       prompt stuck to its output */
    if (count && line_len[at(count - 1)])
        put_char('\n');

    /* In long mode a failed exec can only come back as the child's
       exit code, so 'there is no such program' arrives here */
    if (code == 127) {
        put_str_locale("no such program\n", "brak takiego programu\n");
        return;
    }
    /* A code other than zero is not an error of ours, but it is
       something the person has to be able to see */
    if (code) {
        put_str("[code ");
        put_num(code);
        put_str("]\n");
    }
}

/* What was waiting for the password. It is echoed here rather than
   when it was typed, so that the record reads in the order things
   happened: the ask, then the command, then its output. */
static void run_pending(void)
{
    if (!pending[0])
        return;
    put_str(prompt);
    put_str("sudo ");
    put_str(pending);
    put_char('\n');
    run_program(pending);
    pending[0] = 0;
}

/* --- keys ----------------------------------------------------------- */

static void take_history(int which)
{
    if (which < 0 || which >= hist_n) {
        ilen = 0;
        icur = 0;
        input[0] = 0;
        return;
    }
    t_copy(input, hist[which % HIST_N], LINE_MAX);
    ilen = t_len(input);
    icur = ilen;
}

/* Tab: finish the word being typed from what is on the disk.
 *
 * A terminal where a file name has to be typed out in full, correctly,
 * every time is a terminal one types slowly at. This looks at the word
 * under the cursor and asks the directory: one match finishes the word,
 * several push it as far as they agree and then say what they were, and
 * none does nothing at all - which is the only honest answer.
 *
 * The names come from the working directory, which is where the shell
 * looks too, so what completes is what would have run. */
#define TERM_NAME_MAX NAME_MAX64

static int word_start(void)
{
    int i = icur;
    while (i > 0 && input[i - 1] != ' ')
        i--;
    return i;
}

static void complete_word(void)
{
    int start = word_start();
    int len = icur - start;
    if (len < 0)
        return;

    char best[64];
    int best_len = 0, found = 0;

    for (int idx = 0;; idx++) {
        char name[TERM_NAME_MAX + 1];
        struct dirent64 e;
        if (sys_readdir(idx, &e) != 0)
            break;
        int n = 0;
        while (e.name[n] && n < TERM_NAME_MAX) {
            name[n] = e.name[n];
            n++;
        }
        name[n] = 0;
        int match = 1;
        for (int i = 0; i < len; i++)
            if (name[i] != input[start + i]) {
                match = 0;
                break;
            }
        if (!match)
            continue;

        found++;
        if (found == 1) {
            int n = 0;
            while (name[n] && n < (int)sizeof(best) - 1) {
                best[n] = name[n];
                n++;
            }
            best[n] = 0;
            best_len = n;
        } else {
            /* As far as they agree, and no further - anything more
               would be guessing which one was meant. */
            int n = 0;
            while (n < best_len && name[n] && best[n] == name[n])
                n++;
            best_len = n;
            best[n] = 0;
        }
    }

    if (!found)
        return;

    /* Several: say what they were, the way a shell does, and then let
       the person type one more letter. */
    if (found > 1) {
        put_str(prompt);
        input[ilen] = 0;
        put_str(input);
        put_char('\n');
        for (int idx = 0;; idx++) {
            char name[TERM_NAME_MAX + 1];
            struct dirent64 e;
            if (sys_readdir(idx, &e) != 0)
                break;
            int n = 0;
            while (e.name[n] && n < TERM_NAME_MAX) {
                name[n] = e.name[n];
                n++;
            }
            name[n] = 0;
            int match = 1;
            for (int i = 0; i < len; i++)
                if (name[i] != input[start + i]) {
                    match = 0;
                    break;
                }
            if (match) {
                put_str("  ");
                put_str(name);
            }
        }
        put_char('\n');
    }

    if (best_len <= len)
        return;                      /* nothing to add */

    /* Put the finished word in place of the piece that was typed */
    int tail = ilen - icur;
    if (start + best_len + tail >= LINE_MAX - 1)
        return;
    for (int i = tail - 1; i >= 0; i--)
        input[start + best_len + i] = input[icur + i];
    for (int i = 0; i < best_len; i++)
        input[start + i] = best[i];
    ilen = start + best_len + tail;
    icur = start + best_len;
    input[ilen] = 0;
}

static void on_key(char c)
{
    int text_rows = rows - 1;

    switch ((unsigned char)c) {
    case KEY_UP:
        if (hist_pos > 0 && hist_n) {
            hist_pos--;
            take_history(hist_pos);
        }
        return;
    case KEY_DOWN:
        if (hist_pos < hist_n) {
            hist_pos++;
            take_history(hist_pos);
        }
        return;
    case KEY_LEFT:                       /* over whole letters */
        if (icur > 0)
            icur--;
        while (icur > 0 && u_cont(input[icur]))
            icur--;
        return;
    case KEY_RIGHT:
        if (icur < ilen)
            icur++;
        while (icur < ilen && u_cont(input[icur]))
            icur++;
        return;
    case KEY_HOME:
        icur = 0;
        return;
    case KEY_END:
        icur = ilen;
        return;
    case KEY_PGUP:
        view += text_rows / 2 ? text_rows / 2 : 1;
        if (view > count - text_rows)
            view = count - text_rows;
        if (view < 0)
            view = 0;
        return;
    case KEY_PGDN:
        view -= text_rows / 2 ? text_rows / 2 : 1;
        if (view < 0)
            view = 0;
        return;
    }

    /* Tab finishes what is being typed. While a program runs the line
       is that program's input, and a tab in it is a tab. */
    if (c == '\t') {
        if (!running)
            complete_word();
        return;
    }

    /* Ctrl+C. The keyboard driver turns it into 0x03 and the desktop
       hands it to whoever has the focus, so it arrives here like any
       other key - and here it means the one thing it means everywhere:
       stop that. A program with no handler of its own dies on it. */
    if (c == 0x03) {
        if (running) {
            put_str("^C\n");
            sys_kill((int)running, SIGINT);
        }
        return;
    }
    if (c == '\n' || c == '\r') {
        /* While a program runs, a line is not a command - it is what
           the program is being told. It goes down the pipe and onto
           the screen, because a terminal shows what was typed into it
           whether a program is reading it or not. */
        if (running) {
            if (in_fd >= 0) {
                input[ilen] = 0;
                put_str(input);
                put_char('\n');
                input[ilen++] = '\n';
                sys_write(in_fd, input, (uint32_t)ilen);
            }
            ilen = 0;
            icur = 0;
            input[0] = 0;
            view = 0;
            return;
        }
        run_line();
        return;
    }
    /* The clipboard. Ctrl+Insert takes the line being typed, and
       Shift+Insert puts what is there into it - at the cursor, like
       any other typing. The text goes through the kernel, so the
       other end of it can be any other window. */
    if (c == 0x1A) {                    /* KEY_COPY */
        input[ilen] = 0;
        if (ilen)
            sys_clip_set(input, (uint32_t)ilen);
        return;
    }
    if (c == 0x1B) {                    /* KEY_PASTE */
        char got[CLIP_MAX + 1];
        int n = (int)sys_clip_get(got, sizeof(got));
        for (int i = 0; i < n && ilen < LINE_MAX - 1; i++) {
            char ch = got[i];
            if ((unsigned char)ch < 0x20 || ch == 0x7F)
                continue;               /* one line, so no newlines */
            for (int k = ilen; k > icur; k--)
                input[k] = input[k - 1];
            input[icur++] = ch;
            ilen++;
        }
        input[ilen] = 0;
        view = 0;
        return;
    }
    /* Ctrl+D: no more input. The pipe closes and whoever was reading
       sees the end of it - which for a shell means 'that is all'. */
    if (c == 0x04) {
        if (running && in_fd >= 0) {
            put_str("^D\n");
            sys_close(in_fd);
            in_fd = -1;
        }
        return;
    }
    if (c == '\b') {
        while (icur > 0) {               /* a whole letter, back to its start */
            char gone = input[icur - 1];
            for (int i = icur - 1; i < ilen - 1; i++)
                input[i] = input[i + 1];
            ilen--;
            icur--;
            input[ilen] = 0;
            if (!u_cont(gone))
                break;
        }
        return;
    }
    if (c == KEY_DELETE) {               /* the letter the cursor is on */
        int n = icur < ilen ? 1 : 0;
        while (icur + n < ilen && u_cont(input[icur + n]))
            n++;
        for (int i = icur; i + n <= ilen; i++)
            input[i] = input[i + n];
        ilen -= n;
        return;
    }
    if ((unsigned char)c >= 0x20 && ilen < LINE_MAX - 1) {
        /* Typing puts the character WHERE THE CURSOR IS, not at the end
           - otherwise moving the cursor would be a thing you can do and
           not a thing that means anything */
        for (int i = ilen; i > icur; i--)
            input[i] = input[i - 1];
        input[icur++] = c;
        ilen++;
        input[ilen] = 0;
        view = 0;
    }
}

/* --- drawing -------------------------------------------------------- */

/* --- selecting with the mouse --------------------------------------- */

/* The first line of the view: what the drawing starts from, and what a
   pointer position has to be measured against. */
static int view_first(int text_rows)
{
    int last = count - view;
    if (last < 0)
        last = 0;
    int from = last - text_rows;
    return from < 0 ? 0 : from;
}

/* A place in the window turned into a place in the ring of lines. */
static void where(int x, int y, int *line, int *col)
{
    int text_rows = rows - 1;
    int r = (y - pad_y) / row_h;
    if (r < 0)
        r = 0;
    if (r > text_rows - 1)
        r = text_rows - 1;
    int c = (x - pad_x + cell / 2) / cell;   /* rounded to the nearest gap */
    if (c < 0)
        c = 0;
    if (c > cols)
        c = cols;
    *line = view_first(text_rows) + r;
    *col = c;
}

/* Is 'a' before 'b'? A selection made upwards is the same selection as
   one made downwards - it is a range, and a range has no direction. */
static int before(int la, int ca, int lb, int cb)
{
    return la < lb || (la == lb && ca <= cb);
}

static void sel_range(int *la, int *ca, int *lb, int *cb)
{
    if (before(sel_line0, sel_col0, sel_line1, sel_col1)) {
        *la = sel_line0; *ca = sel_col0;
        *lb = sel_line1; *cb = sel_col1;
    } else {
        *la = sel_line1; *ca = sel_col1;
        *lb = sel_line0; *cb = sel_col0;
    }
}

/* Puts what is selected into the clipboard - the kernel's, so it can
   be pasted into any other window. */
static void sel_copy(void)
{
    if (!sel_on)
        return;
    int la, ca, lb, cb;
    sel_range(&la, &ca, &lb, &cb);
    if (la == lb && ca == cb)
        return;                        /* a click, not a selection */

    char out[CLIP_MAX];
    int n = 0;
    for (int i = la; i <= lb && i < count && n < CLIP_MAX; i++) {
        const char *src = lines[at(i)];
        int len = line_len[at(i)];
        int from = (i == la) ? u_byte(src, len, ca) : 0;
        int to = (i == lb) ? u_byte(src, len, cb) : len;
        for (int k = from; k < to && n < CLIP_MAX; k++)
            out[n++] = src[k];
        if (i != lb && n < CLIP_MAX)
            out[n++] = '\n';
    }
    if (n)
        sys_clip_set(out, (uint32_t)n);
}

static void measure(void)
{
    struct ud_look l;
    ud_look(&l);
    wv = l.style == UD_STYLE_WEAVE;
    if (wv) {
        pad_x = WV_PAD_X;
        pad_y = WV_TAB_H + WV_PAD_Y;
        row_h = WV_ROW_H;
        term_px = WV_TERM_PX;
        term_base = WV_TERM_BASE;
        cell = ud_width("M", UD_MONO, WV_TERM_PX);
        if (cell < 6)
            cell = 8;
    } else {
        pad_x = pad_y = PAD;
        row_h = ROW_H;
        cell = CELL;
        term_px = TERM_PX;
        term_base = TERM_BASE;
    }
    int text_w = cw - 2 * pad_x - (wv && cw >= 640 ? WV_ASIDE_W : 0);
    cols = text_w / cell;
    if (cols < 8)
        cols = 8;
    if (cols > COLS_MAX)
        cols = COLS_MAX;
    rows = (ch - pad_y - (wv ? WV_PAD_Y : PAD)) / row_h;
    if (rows < 2)
        rows = 2;
    if (rows > ROWS_MAX)
        rows = ROWS_MAX;
}

static uint32_t mixc(uint32_t a, uint32_t b, int alpha)
{
    uint32_t r = (((a >> 16) & 255) * (uint32_t)alpha + ((b >> 16) & 255) * (uint32_t)(255 - alpha)) / 255;
    uint32_t g = (((a >> 8) & 255) * (uint32_t)alpha + ((b >> 8) & 255) * (uint32_t)(255 - alpha)) / 255;
    uint32_t bl = ((a & 255) * (uint32_t)alpha + (b & 255) * (uint32_t)(255 - alpha)) / 255;
    return r << 16 | g << 8 | bl;
}

/* --- sessions -------------------------------------------------------- */

static void session_init(int k)
{
    struct session *x = &sess[k];
    char *b = (char *)x;
    for (unsigned i = 0; i < sizeof(*x); i++)
        b[i] = 0;
    x->s_in_fd = -1;
    x->long_one = -1;
    t_copy(x->outfile, "termout", (int)sizeof(x->outfile));
    if (k) {
        x->outfile[7] = (char)('0' + k);
        x->outfile[8] = 0;
    }
}

/* The session in front: its directory is the program's */
static void session_select(int k)
{
    cur_s = k;
    S = &sess[k];
    if (S->cwd[0])
        sys_chdir(S->cwd);
}

static void session_add(void)
{
    if (nsess >= SESS_MAX)
        return;
    char here[128];
    here[0] = 0;
    sys_getcwd(here, sizeof(here));
    session_init(nsess);
    t_copy(sess[nsess].cwd, here, (int)sizeof(sess[nsess].cwd));
    session_select(nsess++);
    refresh_prompt();
    say("tab ", S->cwd);
}

static void close_session(int k)
{
    if (nsess <= 1 || k < 0 || k >= nsess)
        return;
    say("closed ", sess[k].cwd);
    /* byte by byte: there is no memcpy without a C library */
    for (int i = k; i < nsess - 1; i++) {
        char *d = (char *)&sess[i];
        const char *f = (const char *)&sess[i + 1];
        for (unsigned b = 0; b < sizeof(sess[i]); b++)
            d[b] = f[b];
    }
    nsess--;
    session_select(cur_s >= nsess ? nsess - 1 : cur_s);
    refresh_prompt();
}

/* --- Weave ----------------------------------------------------------- */

static uint32_t tab_dye(const struct ud_look *l, int k)
{
    static const int order[6] = { UD_INDIGO, UD_SAFFRON, UD_WELD, UD_WOAD,
                                  UD_COCHINEAL, UD_MADDER };
    return k == 0 ? l->accent : l->dye[order[k % 6]];
}

/* A session's name: where it stands, the home as ~ */
static void tab_name(const struct session *x, char *out, int cap)
{
    const char *d = x->cwd[0] ? x->cwd : "/";
    int n = 0;
    if (t_starts(d, "/home/")) {
        const char *rest = d + 6;
        while (*rest && *rest != '/')
            rest++;
        out[n++] = '~';
        d = rest;
    }
    for (; *d && n < cap - 1; d++)
        out[n++] = *d;
    out[n] = 0;
}

static struct { int x, w; } tabs_at[SESS_MAX + 1];

static void draw_tabs(int w, const struct ud_look *l, uint32_t ground,
                      uint32_t strip, uint32_t dim)
{
    ud_fill(w, 0, 0, cw, WV_TAB_H, strip);
    int x = 10, ty = WV_TAB_H - WV_TAB_IN;
    for (int k = 0; k < nsess; k++) {
        char name[40];
        tab_name(&sess[k], name, (int)sizeof(name));
        int on = k == cur_s;
        int tw = 14 + 8 + 8 + ud_width(name, UD_MONO, WV_TAB_PX) + 14;
        if (on) {
            ud_round(w, x, ty, tw, WV_TAB_IN + 8, 8, ground);
            ud_fill(w, x + 4, ty, tw - 8, 2, tab_dye(l, k));
        }
        ud_disc(w, x + 14, ty + WV_TAB_IN / 2 - 4, 8, tab_dye(l, k));
        ud_text(w, x + 14 + 8 + 8, ud_baseline(ty, WV_TAB_IN, WV_TAB_PX), name,
                on ? l->text : dim, UD_MONO, WV_TAB_PX);
        if (sess[k].s_running && !on)
            ud_disc(w, x + tw - 10, ty + 6, 5, l->dye[UD_SAFFRON]);
        tabs_at[k].x = x;
        tabs_at[k].w = tw;
        x += tw + 2;
    }
    /* + : a new session */
    tabs_at[nsess].x = x + 2;
    tabs_at[nsess].w = 30;
    ud_text_mid(w, x + 2, ty, 30, WV_TAB_IN, "+", dim, UD_BOLD, 18);
}

/* On the right: the commands that took a while, and what that means */
static void draw_runs(int w, const struct ud_look *l, uint32_t dim)
{
    int x0 = cw - WV_ASIDE_W;
    uint32_t side = l->dark ? 0x121419 : 0xF6F3EC;
    uint32_t card = l->dark ? 0x1A1C23 : 0xFCFBF8;
    uint32_t line = l->dark ? 0x2E323D : 0xE3DDD1;
    ud_fill(w, x0, WV_TAB_H, WV_ASIDE_W, ch - WV_TAB_H, side);
    ud_fill(w, x0, WV_TAB_H, 1, ch - WV_TAB_H, l->dark ? 0x22252E : line);
    int x = x0 + 14, y = WV_TAB_H + 14;
    const char *head = "COMMANDS THAT TOOK A WHILE";
    char one[2] = { 0, 0 };
    int hx = x;
    for (const char *p = head; *p; p++) {
        one[0] = *p;
        ud_text(w, hx, y + 11, one, dim, UD_BOLD, 11);
        hx += ud_width(one, UD_BOLD, 11) + 1;
    }
    y += 24;
    for (int i = 0; i < nruns && y + WV_RUN_H < ch - 70; i++) {
        const struct run *r = &runs[i];
        ud_round(w, x, y, WV_ASIDE_W - 28, WV_RUN_H, 10, line);
        ud_round(w, x + 1, y + 1, WV_ASIDE_W - 30, WV_RUN_H - 2, 9, card);
        ud_text(w, x + 12, y + 20, r->cmd, l->text, UD_MONO, 12);
        uint32_t c = r->state == RUN_GOING ? l->dye[UD_SAFFRON]
                   : r->state == RUN_DONE ? l->dye[UD_WELD] : l->dye[UD_MADDER];
        char what[48], span[24];
        int n = 0;
        const char *word = r->state == RUN_GOING ? "running \xC2\xB7 "
                         : r->state == RUN_DONE ? "done \xC2\xB7 "
                         : r->code < 0 ? "stopped" : "stopped \xC2\xB7 exit ";
        for (const char *t = word; *t; t++)
            what[n++] = *t;
        if (r->state == RUN_STOPPED && r->code < 0) {
            what[n] = 0;
        } else if (r->state == RUN_STOPPED) {
            char d[12];
            int k = 0, v = r->code;
            do d[k++] = (char)('0' + v % 10); while ((v /= 10) && k < 10);
            while (k)
                what[n++] = d[--k];
            what[n] = 0;
        } else {
            uint32_t secs = r->state == RUN_GOING ? secs_since(r->started)
                                                  : (r->ended - r->started) / 100;
            put_span(span, (int)sizeof(span), secs);
            for (const char *t = span; *t && n < 46; t++)
                what[n++] = *t;
            what[n] = 0;
        }
        ud_disc(w, x + 12, y + 33, 7, c);
        ud_text(w, x + 12 + 13, y + 40, what, c, UD_SANS, 11);
        y += WV_RUN_H + 10;
    }
    if (!nruns) {
        ud_text(w, x, y + 12, "None yet", dim, UD_SANS, 12);
        y += 28;
    }
    static const char *const why[4] = {
        "A command running longer than ten", "seconds goes to the shuttle, and",
        "tells Threads when it ends - even", "if Term is out of sight."
    };
    for (int k = 0; k < 4; k++)
        ud_text(w, x, y + 14 + k * 17, why[k], dim, UD_SANS, 11);
}

static void draw_classic(int w);

static void draw(int w)
{
    if (!wv) {
        draw_classic(w);
        return;
    }
    struct ud_look l;
    ud_look(&l);
    uint32_t ground = l.dark ? 0x0F1116 : l.field;
    uint32_t strip = l.dark ? 0x1B1D24 : 0xEDE8DE;
    uint32_t ink = l.dark ? 0xC9CDD8 : l.text;
    uint32_t bright = l.dark ? 0xECEDF2 : l.text;
    uint32_t dim = l.dark ? 0x8A90A0 : l.dim;
    uint32_t dye = tab_dye(&l, cur_s);
    char buf[LINE_BYTES + 1];
    int text_rows = rows - 1;

    ud_hold(w, 1);
    ud_fill(w, 0, 0, cw, ch, ground);
    draw_tabs(w, &l, ground, strip, dim);

    int last = count - view;
    if (last < 0)
        last = 0;
    int from = last - text_rows;
    if (from < 0)
        from = 0;
    int la = 0, ca = 0, lb = 0, cb = 0;
    if (sel_on)
        sel_range(&la, &ca, &lb, &cb);
    int y = pad_y;
    for (int i = from; i < last; i++) {
        if (sel_on && i >= la && i <= lb) {
            int len = u_cols(lines[at(i)], line_len[at(i)]);
            int f = (i == la) ? ca : 0;
            int t = (i == lb) ? cb : len;
            if (f > len) f = len;
            if (t > len) t = len;
            if (t > f)
                ud_round(w, pad_x + f * cell, y, (t - f) * cell, row_h, 3,
                         mixc(l.accent, ground, 90));
        }
        u_copy(buf, lines[at(i)], cols);
        /* what was typed bright, what came back plainer */
        int cmdline = line_cmd[at(i)];
        ud_cells(w, pad_x, y + term_base, cell, buf, cmdline ? bright : ink,
                 UD_MONO, term_px);
        y += row_h;
    }

    int iy = pad_y + text_rows * row_h;
    const char *lead = asking ? (ulocale_language_polish() ? "hasło: "
                                                           : "password: ")
                              : prompt;
    int leadn = asking ? u_cols(lead, t_len(lead)) : plen;
    ud_cells(w, pad_x, iy + term_base, cell, lead, bright, UD_MONO, term_px);
    int room = cols - leadn;
    if (room < 4)
        room = 4;
    int icol = u_cols(input, icur);
    int off = icol >= room ? icol - room + 1 : 0;
    u_copy(buf, input + u_byte(input, ilen, off), room);
    if (asking) {
        int n = 0;
        for (int i = 0; buf[i]; i++)
            if (!u_cont(buf[i]))
                buf[n++] = '*';
        buf[n] = 0;
    }
    ud_cells(w, pad_x + leadn * cell, iy + term_base, cell, buf, bright,
             UD_MONO, term_px);
    /* the cursor: a block in the session's dye */
    if (!running) {
        int cx = pad_x + (leadn + icol - off) * cell;
        ud_fill(w, cx, iy + 2, cell + 1, row_h - 4, dye);
        if (icur < ilen) {
            char ch1[5] = { 0 };
            int k = 0, b = icur;
            ch1[k++] = input[b++];
            while (b < ilen && u_cont(input[b]) && k < 4)
                ch1[k++] = input[b++];
            ud_cells(w, cx, iy + term_base, cell, ch1, ground, UD_MONO,
                     term_px);
        }
    }
    if (view && cols > 24) {
        const char *say1 = "^ scrolled back";
        int n = u_cols(say1, t_len(say1));
        int mx = pad_x + (cols - n) * cell;
        ud_round(w, mx - 6, pad_y, n * cell + 12, row_h, 6, strip);
        ud_cells(w, mx, pad_y + term_base, cell, say1, dye, UD_MONO, term_px);
    }
    if (cw >= 640)
        draw_runs(w, &l, dim);
    ud_hold(w, 0);
}

static void draw_classic(int w)
{
    char buf[LINE_BYTES + 1];
    int text_rows = rows - 1;
    struct ud_look l;
    ud_look(&l);

    ud_fill(w, 0, 0, cw, ch, l.field);

    int last = count - view;
    if (last < 0)
        last = 0;
    int from = last - text_rows;
    if (from < 0)
        from = 0;

    int la = 0, ca = 0, lb = 0, cb = 0;
    if (sel_on)
        sel_range(&la, &ca, &lb, &cb);

    int y = PAD;
    for (int i = from; i < last; i++) {
        /* What is selected gets a field behind it, drawn before the
           text, which is drawn over it */
        if (sel_on && i >= la && i <= lb) {
            int len = u_cols(lines[at(i)], line_len[at(i)]);
            int f = (i == la) ? ca : 0;
            int t = (i == lb) ? cb : len;
            if (f > len) f = len;
            if (t > len) t = len;
            if (t > f)
                ud_round(w, PAD + f * CELL, y, (t - f) * CELL, ROW_H, 3,
                         l.accent);
        }
        u_copy(buf, lines[at(i)], cols);
        ud_cells(w, PAD, y + TERM_BASE, CELL, buf, l.text, UD_MONO, TERM_PX);
        y += ROW_H;
    }

    /* The line being edited always sits at the bottom, whether or not
       there is enough above it to fill the window */
    int iy = PAD + text_rows * ROW_H;
    /* While a password is being typed the line says so instead of
       saying where you are: what is being asked for matters more than
       which directory it happens in. */
    const char *lead = asking
                           ? (ulocale_language_polish() ? "hasło: "
                                                         : "password: ")
                           : prompt;
    int leadn = asking ? u_cols(lead, t_len(lead)) : plen;
    ud_cells(w, PAD, iy + TERM_BASE, CELL, lead, l.good, UD_MONO, TERM_PX);

    /* A line longer than the window slides under the cursor, so the
       cursor is always somewhere a person can see it */
    int room = cols - leadn;
    if (room < 4)
        room = 4;
    int icol = u_cols(input, icur);     /* the cursor's column */
    int off = icol >= room ? icol - room + 1 : 0;
    u_copy(buf, input + u_byte(input, ilen, off), room);
    /* A password is typed in the same line as everything else and shown
       in none of it: stars are what a person needs - that the keys are
       arriving - and all they need. One for each letter. */
    if (asking) {
        int n = 0;
        for (int i = 0; buf[i]; i++)
            if (!u_cont(buf[i]))
                buf[n++] = '*';
        buf[n] = 0;
    }
    ud_cells(w, PAD + leadn * CELL, iy + TERM_BASE, CELL, buf, l.text,
             UD_MONO, TERM_PX);

    /* The cursor: a line under the character it stands on, below where
       any letter reaches. It does not blink - a blinking cursor is a
       nicety, and one that is on half the time is one that can be
       photographed absent. */
    ud_fill(w, PAD + (leadn + icol - off) * CELL, iy + ROW_H - 2, CELL, 2,
            l.accent);

    /* Scrolled up, the last thing on the screen is not the last thing
       that happened - and that has to be said, or the terminal looks
       stuck */
    /* A program is running: say so, and say how to stop it. Without
       this the terminal looks the same whether it is waiting for a
       command or waiting for a program, which are not the same thing
       to be looking at. */
    const char *say = running ? (ulocale_language_polish()
                                     ? "uruchomiono... ^C"
                                     : "running... ^C")
                      : view ? (ulocale_language_polish()
                                    ? "^ przewinięto w górę"
                                    : "^ scrolled back")
                             : (const char *)0;
    if (say && cols > 24) {
        /* On a field of its own, on the grid like the rest: drawn
           straight onto the line underneath, the two texts would share
           the same pixels */
        int n = u_cols(say, t_len(say));
        int mx = PAD + (cols - n) * CELL;
        ud_round(w, mx - 4, PAD, n * CELL + 8, ROW_H, 5, l.row);
        ud_cells(w, mx, PAD + TERM_BASE, CELL, say, l.accent, UD_MONO,
                 TERM_PX);
    }
}

void _start(void)
{
    session_init(0);
    nsess = 1;
    struct ud_look l0;
    ud_look(&l0);
    int w = -1;
    if (l0.style == UD_STYLE_WEAVE) {
        static const int sz[2][2] = { { WV_W, WV_H }, { WV_W1, WV_H1 } };
        for (int i = 0; i < 2 && w < 0; i++) {
            w = (int)win_create(sz[i][0], sz[i][1], "Terminal");
            cw = sz[i][0];
            ch = sz[i][1];
        }
    }
    if (w < 0) {
        w = (int)win_create(W0, H0, "Terminal");
        cw = W0;
        ch = H0;
    }
    term_win = w;
    term_win_w = w;
    if (w < 0)
        sys_exit(1);

    measure();
    if (wv)
        say("weave", "");
    refresh_prompt();
    put_str_locale("ThreadOS terminal - type 'help' to see what it can do.\n",
                   "Terminal ThreadOS — wpisz 'help', aby zobaczyć polecenia.\n");

    for (;;) {
        struct win_event ev;
        while (win_poll(w, &ev) == 1) {
            if (ev.type == WEV_CLOSE)
                sys_exit(0);
            if (wv && ev.type == WEV_CLICK && ev.y < WV_TAB_H) {
                /* a tab chooses its session; + makes one */
                for (int k = 0; k <= nsess; k++)
                    if (ev.x >= tabs_at[k].x &&
                        ev.x < tabs_at[k].x + tabs_at[k].w) {
                        if (k == nsess)
                            session_add();
                        else if (k != cur_s) {
                            session_select(k);
                            refresh_prompt();
                            say("chose ", S->cwd);
                        }
                        break;
                    }
            } else if (wv && (ev.type == WEV_PRESS || ev.type == WEV_DRAG ||
                              ev.type == WEV_RELEASE) && ev.y < WV_TAB_H &&
                       !sel_drag) {
                /* the tabs are not text to select */
            } else if (ev.type == WEV_LOOK) {
                measure();
            } else if (ev.type == WEV_PRESS) {
                where(ev.x, ev.y, &sel_line0, &sel_col0);
                sel_line1 = sel_line0;
                sel_col1 = sel_col0;
                sel_on = 1;
                sel_drag = 1;
            } else if (ev.type == WEV_DRAG) {
                if (sel_drag)
                    where(ev.x, ev.y, &sel_line1, &sel_col1);
            } else if (ev.type == WEV_RELEASE) {
                if (sel_drag) {
                    where(ev.x, ev.y, &sel_line1, &sel_col1);
                    sel_drag = 0;
                    /* Selecting is copying - there is no second key to
                       press, and never was in a terminal */
                    sel_copy();
                    if (sel_line0 == sel_line1 && sel_col0 == sel_col1)
                        sel_on = 0;     /* a click clears it instead */
                }
            } else if (ev.type == WEV_SIZE) {
                cw = ev.x;
                ch = ev.y;
                measure();
            } else if (ev.type == WEV_KEY) {
                on_key((char)ev.val);
            }
        }

        /* every session's program, the ones behind too */
        int front = cur_s;
        for (int k = 0; k < nsess; k++) {
            if (!sess[k].s_running)
                continue;
            if (k != front)
                session_select(k);
            watch_running();
            long_check();
        }
        if (cur_s != front)
            session_select(front);

        draw(w);
        sys_sleep(50);
    }
}
