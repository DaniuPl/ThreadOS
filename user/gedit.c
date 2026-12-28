/* gedit - a text editor in a desktop window (ring 3)
 *
 * The system could write files - with 'write' from the shell, with
 * 'echo' and a '>' - but it could not CHANGE one. Everything that
 * makes a file was one line typed at a prompt, and a line typed at a
 * prompt cannot go back to what it said a moment ago. That is the
 * difference between a machine that stores text and a machine one can
 * work on.
 *
 * So: a page of white with black text on it, a caret that goes where
 * the arrows and the mouse say, Enter that splits a line and Backspace
 * that joins two, Ctrl+S to save and Ctrl+O to open. The clipboard is
 * the same one the rest of the desktop uses (Ctrl+Insert copies the
 * line the caret is on, Shift+Insert puts text in at the caret), so
 * text moves between the editor, the terminal and everything else
 * without either of them knowing about the other.
 *
 * The status line at the bottom is the whole of the interface: what
 * the file is called, whether it has been changed since it was saved,
 * where the caret is, and - when the editor needs a file name - the
 * question, typed into the same line. A dialogue box would be a second
 * window to move, focus and close, for one line of text.
 */

#include "uapi.h"
#include "ugui.h"
#include "ulocale.h"

/* Drawn the way the desktop draws, in its theme: the page is the
   theme's field, the text DejaVu Sans Mono on a grid of cells (ud_cells)
   - an editor's columns have to stay columns - with the line numbers in
   a margin of their own, and the status line along the bottom. */
#define CELL     8            /* a column */
#define TEXT_PX  12
#define TEXT_BASE 12          /* the baseline, from a row's top */
#define GUTTER   34           /* the line numbers' margin */

#define W0 440                /* the size the window opens with */
#define H0 320

#define MAXL 200              /* lines a file may have */
#define MAXC 96               /* and characters in a line */
#define ROW_H 16
#define PAD 4
#define TEXT_X 40             /* a line's first column: the margin and a gap */
#define STATUS_H 24
#define NAME_MAX 255

static char text[MAXL][MAXC + 1];
static int  llen[MAXL];
static int  nlines = 1;

static int  cy, cx;           /* the caret: which line, which column */
static int  top, hoff;        /* the first line and column shown */
/* Whether the page follows the caret.
 *
 * It always did, and for keys that is right: type anywhere in a long
 * file and the place you are typing has to be on the screen. The wheel
 * is the other thing - looking somewhere else without going there - so
 * it lets go, and the next key takes hold again. */
static int  follow_caret = 1;
static int  dirty;            /* changed since the last save */
/* Whether the person has already been told there is something to
   lose. Asking twice about the same thing is a program that does not
   believe the answer. */
static int  warned;

static char fname[NAME_MAX + 1];
static char note[80];         /* the last thing that happened */
static char old_title[NAME_MAX + 12];

static int  cw = W0, ch = H0; /* the content area, as the desktop says */

/* Asking for a file name: the status line becomes the question and
   what is typed goes into 'answer' until Enter. 0 = editing. */
#define ASK_NONE 0
#define ASK_SAVE 1
#define ASK_OPEN 2
#define ASK_FIND 3
static int  asking;
static char answer[NAME_MAX + 1];
static int  alen;
/* What was looked for last time. Ctrl+F and Enter on an empty line
   means "the same thing again", which is what a person expects after
   the first match is not the one they wanted. */
static char last_find[NAME_MAX + 1];

static int editor_x(void)
{
    return TEXT_X;
}

static int editor_top(void)
{
    return PAD;
}


static int rows(void)
{
    int height = ch - editor_top() - PAD - STATUS_H;
    return height > 0 ? height / ROW_H : 0;
}

static void ecopy(char *d, const char *s, int max)
{
    int i = 0;
    while (s[i] && i < max) {
        d[i] = s[i];
        i++;
    }
    d[i] = '\0';
}

static int text_equal(const char *a, const char *b)
{
    while (*a && *a == *b) {
        a++;
        b++;
    }
    return !*a && !*b;
}

static const char *note_for_language(const char *text)
{
    if (!ulocale_language_polish())
        return text;
    if (text_equal(text, "there is nothing to undo"))
        return "Nie ma czego cofnąć";
    if (text_equal(text, "undone"))
        return "Cofnięto";
    if (text_equal(text, "it cannot be written"))
        return "Nie można zapisać pliku";
    if (text_equal(text, "saved"))
        return "Zapisano";
    if (text_equal(text, "there is no such file"))
        return "Nie ma takiego pliku";
    if (text_equal(text, "loaded"))
        return "Wczytano";
    if (text_equal(text, "there is nothing to look for"))
        return "Nie wpisano tekstu do wyszukania";
    if (text_equal(text, "not found"))
        return "Nie znaleziono";
    if (text_equal(text, "the line was copied"))
        return "Skopiowano wiersz";
    if (text_equal(text, "Ctrl+O opens, Ctrl+S saves, Ctrl+F finds, "
                         "Ctrl+Z undoes"))
        return "Ctrl+O otwiera, Ctrl+S zapisuje, Ctrl+F szuka, Ctrl+Z cofa";
    if (text_equal(text, "Unsaved changes! Ctrl+S will save, closing again "
                         "will not"))
        return "Niezapisane zmiany! Ctrl+S zapisuje, zamknięcie odrzuca";
    if (text_equal(text, "Save before changing files"))
        return "Zapisz plik przed przełączeniem";
    if (text_equal(text, "Project folder changed"))
        return "Zmieniono folder projektu";
    if (text_equal(text, "Project folder is not available"))
        return "Folder projektu jest niedostępny";
    if (text_equal(text, "Terminal opened at the project folder"))
        return "Terminal otwarto w folderze projektu";
    if (text_equal(text, "Terminal is already open"))
        return "Terminal jest już otwarty";
    if (text_equal(text, "Could not open the terminal"))
        return "Nie udało się otworzyć terminala";
    if (text_equal(text, "The project terminal ended"))
        return "Terminal projektu został zamknięty";
    if (text_equal(text, "No project file is open"))
        return "Nie otwarto pliku projektu";
    if (text_equal(text, "New file; save to create it"))
        return "Nowy plik — zapisz, aby go utworzyć";
    if (text_equal(text, "That file already exists"))
        return "Taki plik już istnieje";
    if (text_equal(text, "Choose a file from Project"))
        return "Wybierz plik z panelu Projekt";
    if (text_equal(text, "No compiler is bundled; Terminal opens in this project"))
        return "Brak kompilatora; Terminal otworzy się w tym projekcie";
    return text;
}

/* --- what is on the disk, for the panel that opens a file -----------
 *
 * Reading a directory is the one thing that looks different in the two
 * kernels: in long mode the answer is a structure, in the older one a
 * name and a length in the return value. Everything above it - the
 * list, the panel, the opening - is the same code.
 */
#define FILES_MAX 64
static char names[FILES_MAX][NAME_MAX + 1];
static int nfiles;
static struct ug editor_ui;
static struct ug_pick picker;
static char picked[NAME_MAX + 1];

static const char *file_row(void *ctx, int i)
{
    (void)ctx;
    return (i >= 0 && i < nfiles) ? names[i] : "";
}

static void reread_files(void)
{
    nfiles = 0;
    for (int i = 0; i < 128 && nfiles < FILES_MAX; i++) {
        struct dirent64 e;
        if (sys_readdir(i, &e) != 0)
            break;
        if (e.is_dir) {
            continue;
        }
        ecopy(names[nfiles], e.name, NAME_MAX);
        nfiles++;
    }
}


static int cols(void) { return (cw - editor_x() - PAD) / CELL; }

/* --- letters of more than one byte --------------------------------------
 *
 * The text is UTF-8: a Polish letter is two bytes and one column. The
 * caret and the lines keep byte offsets - that is what the file is -
 * and these turn them into columns and back, so the caret never stands
 * in the middle of a letter. */
static int cont(char c) { return ((unsigned char)c & 0xC0) == 0x80; }

static int col_of(int l, int b)
{
    int n = 0;
    for (int i = 0; i < b && i < llen[l]; i++)
        if (!cont(text[l][i]))
            n++;
    return n;
}

static int byte_of(int l, int c)
{
    for (int i = 0; i < llen[l]; i++)
        if (!cont(text[l][i]) && c-- == 0)
            return i;
    return llen[l];
}


static void num(char *d, int v)      /* a small unsigned number */
{
    char tmp[8];
    int n = 0;
    if (v < 0)
        v = 0;
    do {
        tmp[n++] = (char)('0' + v % 10);
        v /= 10;
    } while (v && n < 7);
    for (int i = 0; i < n; i++)
        d[i] = tmp[n - 1 - i];
    d[n] = '\0';
}

/* --- the buffer ------------------------------------------------- */

/* How far back one can go; the log itself is described below, where
   the steps are written. */
#define UNDO_N 120
struct step {
    unsigned char kind;
    unsigned char with_prev;  /* one letter of two bytes: undone together */
    short line, col;
    char ch;
};
static struct step log[UNDO_N];
static int log_n;

static void clear_all(void)
{
    for (int i = 0; i < MAXL; i++)
        llen[i] = 0, text[i][0] = '\0';
    nlines = 1;
    cy = cx = top = hoff = 0;
    dirty = 0;
    warned = 0;
    log_n = 0;              /* another file, another history */
}

/* Taking it back.
 *
 * An editor without an undo is an editor one types in carefully, and
 * typing carefully is slower than typing and fixing. What is kept is
 * not the file but the CHANGES to it: a character put in, a character
 * taken out, a line split, two lines joined. Each of the four has an
 * obvious opposite, and doing the opposite in reverse order is the
 * whole of it - a hundred and twenty steps back cost two kilobytes,
 * where two hundred copies of the file would cost four megabytes.
 *
 * The oldest step is dropped when the log fills. A person who has
 * typed a hundred and twenty things since the mistake is not looking
 * for that mistake any more. */
#define U_INS   1     /* a character was put in at (line,col) */
#define U_DEL   2     /* a character was taken out of (line,col) */
#define U_SPLIT 3     /* the line was split at (line,col) */
#define U_JOIN  4     /* line+1 was joined onto line at col */

/* Set by whoever records the second byte of a letter */
static int join_next;

static void record(int kind, int line, int col, char ch)
{
    if (log_n == UNDO_N) {         /* drop the oldest */
        for (int i = 1; i < UNDO_N; i++)
            log[i - 1] = log[i];
        log_n--;
    }
    log[log_n].kind = (unsigned char)kind;
    log[log_n].line = (short)line;
    log[log_n].col = (short)col;
    log[log_n].ch = ch;
    log[log_n].with_prev = (unsigned char)join_next;
    join_next = 0;
    log_n++;
}

/* The two operations on lines, written once: the editing keys use
   them, and so does the undo, in the other direction. */
static void split_at(int line, int col)
{
    if (nlines >= MAXL || line < 0 || line >= nlines)
        return;
    for (int i = nlines; i > line + 1; i--) {
        ecopy(text[i], text[i - 1], MAXC);
        llen[i] = llen[i - 1];
    }
    nlines++;
    int rest = llen[line] - col;
    if (rest < 0)
        rest = 0;
    for (int i = 0; i < rest; i++)
        text[line + 1][i] = text[line][col + i];
    text[line + 1][rest] = '\0';
    llen[line + 1] = rest;
    text[line][col] = '\0';
    llen[line] = col;
}

/* Joins line+1 onto line; returns where the seam is. */
static int join_at(int line)
{
    if (line < 0 || line + 1 >= nlines)
        return -1;
    int at = llen[line];
    for (int i = 0; i < llen[line + 1] && at + i < MAXC; i++)
        text[line][at + i] = text[line + 1][i];
    int total = at + llen[line + 1];
    llen[line] = total > MAXC ? MAXC : total;
    text[line][llen[line]] = '\0';
    for (int i = line + 1; i < nlines - 1; i++) {
        ecopy(text[i], text[i + 1], MAXC);
        llen[i] = llen[i + 1];
    }
    nlines--;
    if (nlines < 1)
        nlines = 1;
    return at;
}

static void insert_char(char c)
{
    if (llen[cy] >= MAXC)
        return;
    for (int i = llen[cy]; i > cx; i--)
        text[cy][i] = text[cy][i - 1];
    text[cy][cx] = c;
    llen[cy]++;
    text[cy][llen[cy]] = '\0';
    join_next = cont(c);          /* the rest of a letter goes with it */
    record(U_INS, cy, cx, c);
    cx++;
    dirty = 1;
}

/* Enter: what is to the right of the caret goes down with it. */
static void split_line(void)
{
    if (nlines >= MAXL)
        return;
    split_at(cy, cx);
    record(U_SPLIT, cy, cx, 0);
    cy++;
    cx = 0;
    dirty = 1;
}

/* Backspace at the start of a line joins it to the one above - which
   is the only way back from an Enter pressed by mistake. */
static void backspace(void)
{
    if (cx > 0) {
        /* A whole letter: its last byte back to its first */
        int first = 1;
        for (;;) {
            char gone = text[cy][cx - 1];
            for (int i = cx - 1; i < llen[cy]; i++)
                text[cy][i] = text[cy][i + 1];
            llen[cy]--;
            cx--;
            join_next = !first;
            record(U_DEL, cy, cx, gone);
            first = 0;
            if (!cont(gone) || cx == 0)
                break;
        }
        dirty = 1;
        return;
    }
    if (cy == 0)
        return;
    int up = cy - 1;
    int at = join_at(up);
    if (at < 0)
        return;
    record(U_JOIN, up, at, 0);
    cy = up;
    cx = at;
    dirty = 1;
}

/* Delete takes what is after the caret: Backspace from one letter on,
   or from the start of the next line. Where that line does not fit onto
   this one nothing moves, the caret included. */
static void delete_ahead(void)
{
    int y = cy, x = cx;
    if (cx < llen[cy]) {
        cx++;
        while (cx < llen[cy] && cont(text[cy][cx]))
            cx++;
    } else if (cy < nlines - 1) {
        cy++;
        cx = 0;
    } else {
        return;
    }
    backspace();
    cy = y;
    cx = x;
}

/* One step back: the opposite of the last thing done. */
static void undo_step(void);

static void undo_one(void)
{
    if (!log_n) {
        ecopy(note, "there is nothing to undo", sizeof(note) - 1);
        return;
    }
    int more;
    do {
        more = log[log_n - 1].with_prev;
        undo_step();
    } while (more && log_n);
}

static void undo_step(void)
{
    struct step st = log[--log_n];
    switch (st.kind) {
    case U_INS:                     /* it was put in - take it out */
        cy = st.line;
        cx = st.col;
        if (cy < nlines && cx < llen[cy]) {
            for (int i = cx; i < llen[cy]; i++)
                text[cy][i] = text[cy][i + 1];
            llen[cy]--;
        }
        break;
    case U_DEL:                     /* it was taken out - put it back */
        cy = st.line;
        cx = st.col;
        if (cy < nlines && llen[cy] < MAXC) {
            for (int i = llen[cy]; i > cx; i--)
                text[cy][i] = text[cy][i - 1];
            text[cy][cx] = st.ch;
            llen[cy]++;
            text[cy][llen[cy]] = '\0';
            cx++;
        }
        break;
    case U_SPLIT:                   /* it was split - join it back */
        join_at(st.line);
        cy = st.line;
        cx = st.col;
        break;
    case U_JOIN:                    /* it was joined - split it back */
        split_at(st.line, st.col);
        cy = st.line + 1;
        cx = 0;
        break;
    default:
        break;
    }
    dirty = 1;
    ecopy(note, "undone", sizeof(note) - 1);
}

static void insert_text(const char *s, int n)
{
    for (int i = 0; i < n; i++) {
        if (s[i] == '\n')
            split_line();
        else if (s[i] >= 0x20 && s[i] < 0x7F)
            insert_char(s[i]);
    }
}

/* --- the file ---------------------------------------------------- */

/* What the window is called: the program, and the file it holds. Three
   editors open on three files are three windows called "Editor"
   otherwise - and the taskbar shows the same name under the pointer,
   so this is the difference between finding a window and hunting for
   it. */
static int  winid = -1;

static void retitle(void)
{
    char t[NAME_MAX + 12];
    int p = 0;
    const char *pre = ulocale_language_polish() ? "Edytor" : "Editor";
    for (int i = 0; pre[i]; i++)
        t[p++] = pre[i];
    if (fname[0]) {
        t[p++] = ':';
        t[p++] = ' ';
        for (int i = 0; fname[i] && p < (int)sizeof(t) - 1; i++)
            t[p++] = fname[i];
    }
    t[p] = '\0';
    if (winid >= 0 && !text_equal(t, old_title)) {
        win_title(winid, t);
        ecopy(old_title, t, sizeof(old_title));
    }
}

static void save_to(const char *name)
{
    retitle();
    int fd = (int)sys_open(name, O_WRITE | O_CREATE | O_TRUNC);
    if (fd < 0) {
        ecopy(note, "it cannot be written", sizeof(note) - 1);
        return;
    }
    for (int i = 0; i < nlines; i++) {
        if (llen[i])
            sys_write(fd, text[i], (uint32_t)llen[i]);
        sys_write(fd, "\n", 1);
    }
    sys_close(fd);
    ecopy(fname, name, NAME_MAX);
    dirty = 0;
    warned = 0;
    ecopy(note, "saved", sizeof(note) - 1);
    retitle();
}

static void load_from(const char *name)
{
    int fd = (int)sys_open(name, O_READ);
    if (fd < 0) {
        ecopy(note, "there is no such file", sizeof(note) - 1);
        return;
    }
    clear_all();
    char chunk[256];
    int n;
    while ((n = (int)sys_read(fd, chunk, sizeof(chunk))) > 0) {
        for (int i = 0; i < n; i++) {
            char c = chunk[i];
            if (c == '\n') {
                if (nlines < MAXL) {
                    nlines++;
                    cy = nlines - 1;
                    cx = 0;
                }
            } else if (c >= 0x20 && c < 0x7F && llen[cy] < MAXC) {
                text[cy][llen[cy]++] = c;
                text[cy][llen[cy]] = '\0';
                cx = llen[cy];
            }
        }
    }
    sys_close(fd);
    /* A file that ends with a newline has no line after it - the last
       one is where the text stops, not where the file does. */
    if (nlines > 1 && llen[nlines - 1] == 0)
        nlines--;
    cy = cx = top = hoff = 0;
    dirty = 0;
    ecopy(fname, name, NAME_MAX);
    ecopy(note, "loaded", sizeof(note) - 1);
    retitle();
}

/* Looks for the text from just after the caret, and goes round the end
   of the file back to where it started: a search that stops at the
   bottom is a search one has to think about, and thinking about the
   search is not what the search is for. */
static int find_from(const char *what, int line, int col)
{
    int n = 0;
    while (what[n])
        n++;
    if (!n)
        return 0;

    for (int step = 0; step <= nlines; step++) {
        int l = (line + step) % nlines;
        int start = step ? 0 : col;
        for (int c = start; c + n <= llen[l]; c++) {
            int k = 0;
            while (k < n && text[l][c + k] == what[k])
                k++;
            if (k == n) {
                cy = l;
                cx = c;
                return 1;
            }
        }
    }
    return 0;
}

static void find_answer(const char *what)
{
    if (!what[0]) {
        ecopy(note, "there is nothing to look for", sizeof(note) - 1);
        return;
    }
    ecopy(last_find, what, NAME_MAX);
    if (find_from(what, cy, cx + 1)) {
        char n[8];
        num(n, cy + 1);
        int p = 0;
        const char *pre = "found on line ";
        for (int i = 0; pre[i]; i++)
            note[p++] = pre[i];
        for (int i = 0; n[i]; i++)
            note[p++] = n[i];
        note[p] = '\0';
    } else {
        ecopy(note, "not found", sizeof(note) - 1);
    }
}

/* --- drawing ------------------------------------------------------ */

static void scroll_to_caret(void)
{
    if (!follow_caret)
        return;
    int r = rows(), c = cols();
    if (cy < top)
        top = cy;
    if (cy >= top + r)
        top = cy - r + 1;
    if (top < 0)
        top = 0;
    int col = col_of(cy, cx);           /* hoff is in columns */
    if (col < hoff)
        hoff = col;
    if (col >= hoff + c)
        hoff = col - c + 1;
    if (hoff < 0)
        hoff = 0;
}


static void draw(int win)
{
    int r = rows(), c = cols();
    scroll_to_caret();

    struct ud_look lk;
    ud_look(&lk);
    ud_fill(win, 0, 0, cw, ch, lk.field);
    ud_fill(win, 0, 0, GUTTER, ch - STATUS_H, lk.bg);
    ud_fill(win, GUTTER, 0, 1, ch - STATUS_H, lk.line);

    char shown[MAXC + 1];
    for (int i = 0; i < r; i++) {
        int l = top + i;
        if (l >= nlines)
            break;
        int y = editor_top() + i * ROW_H;
        /* The line's number, set against the margin's edge - the one
           the caret is on in the text's own colour, the rest quieter */
        char no[8];
        num(no, l + 1);
        int gutter_right = GUTTER - 6;
        ud_text_right(win, gutter_right, y + TEXT_BASE, no,
                      l == cy ? lk.text : lk.dim, UD_SANS, 11);
        /* From column hoff, c columns of it - whole letters */
        int b = byte_of(l, hoff), n = 0, letters = 0;
        while (b < llen[l]) {
            if (!cont(text[l][b]) && letters++ == c)
                break;
            shown[n++] = text[l][b++];
        }
        shown[n] = '\0';
        if (n) {
            ud_cells(win, TEXT_X, y + TEXT_BASE, CELL, shown, lk.text,
                     UD_MONO, TEXT_PX);
        }
    }

    /* The caret: a hair BETWEEN two characters, where the next one
       will go. A block would cover the letter it stands on, and a bar
       inside the cell would eat its first column - both of them hide
       the very thing a person is looking at while they type. */
    int caret_x = editor_x() + (col_of(cy, cx) - hoff) * CELL - 1;
    ud_fill(win, caret_x, editor_top() + (cy - top) * ROW_H + 1, 1, ROW_H - 3,
            lk.accent);


    /* The status line: what the file is, whether it has been changed,
       where the caret is - or the question, when one is being asked. */
    ud_fill(win, 0, ch - STATUS_H, cw, STATUS_H, lk.row);
    ud_fill(win, 0, ch - STATUS_H, cw, 1, lk.line);
    char line[80];
    int p = 0;
    if (asking) {
        const char *q = asking == ASK_SAVE ? "Save as: "
                      : asking == ASK_OPEN ? "Open: "
                                           : "Find: ";
        for (int i = 0; q[i]; i++)
            line[p++] = q[i];
        /* (the end of a long one, where the typing is) */
        for (int i = alen > 60 ? alen - 60 : 0; i < alen; i++)
            line[p++] = answer[i];
        line[p++] = '_';
    } else {
        const char *nm = fname[0] ? fname : "(no name)";
        for (int i = 0; nm[i] && p < 40; i++)
            line[p++] = nm[i];
        if (dirty)
            line[p++] = '*';
        line[p++] = ' ';
        line[p++] = 'L';
        char n[8];
        num(n, cy + 1);
        for (int i = 0; n[i]; i++)
            line[p++] = n[i];
        line[p++] = ' ';
        line[p++] = 'C';
        num(n, col_of(cy, cx) + 1);
        for (int i = 0; n[i]; i++)
            line[p++] = n[i];
        if (note[0]) {
            line[p++] = ' ';
            line[p++] = '-';
            line[p++] = ' ';
            const char *shown_note = note_for_language(note);
            for (int i = 0; shown_note[i] && p < 70; i++)
                line[p++] = shown_note[i];
        }
    }
    line[p] = '\0';
    ud_text(win, 10, ud_baseline(ch - STATUS_H, STATUS_H, 11), line,
            asking ? lk.accent : lk.text, asking ? UD_BOLD : UD_SANS, 11);

    /* Last, over everything: the panel that opens a file. A list one
       can scroll the text under is not a question. */
    editor_ui.win = win;
    editor_ui.w = cw;
    editor_ui.h = ch;
    ug_pick_draw(&editor_ui, &picker);
}


/* --- keys --------------------------------------------------------- */

static void ask_key(char c)
{
    if (c == '\n') {
        int which = asking;
        asking = ASK_NONE;
        answer[alen] = '\0';
        if (which == ASK_FIND) {
            /* Nothing typed means "the same as last time" - which is
               how a search is repeated everywhere else. */
            find_answer(alen ? answer : last_find);
        } else if (alen) {
            if (which == ASK_SAVE)
                save_to(answer);
            else
                load_from(answer);
        }
        alen = 0;
        return;
    }
    if (c == '\b') {
        if (alen)
            alen--;
        return;
    }
    if (c >= 0x20 && c < 0x7F && alen < NAME_MAX)
        answer[alen++] = c;
}

static void edit_key(char c)
{
    note[0] = '\0';               /* anything typed answers the last note */
    switch (c) {
    case KEY_SAVE:
        if (fname[0])
            save_to(fname);       /* a file that has a name just gets saved */
        else {
            asking = ASK_SAVE;
            alen = 0;
        }
        return;
    case KEY_OPEN:
        /* A list of what is there, instead of a name typed from
           memory. Typing still works - the line under the list is the
           same line the question used to be. */
        reread_files();
        ug_pick_open(&picker, ulocale_language_polish()
                                  ? "Otwórz plik:" : "Open a file:",
                     file_row, (void *)0, nfiles, picked, (int)sizeof(picked));
        return;
    case KEY_FIND:
        asking = ASK_FIND;
        alen = 0;
        return;
    case KEY_UNDO:
        undo_one();
        return;
    case KEY_UP: {
        int col = col_of(cy, cx);       /* the same column, a line up */
        if (cy > 0)
            cy--;
        cx = byte_of(cy, col);
        return;
    }
    case KEY_DOWN: {
        int col = col_of(cy, cx);
        if (cy < nlines - 1)
            cy++;
        cx = byte_of(cy, col);
        return;
    }
    case KEY_LEFT:
        if (cx > 0) {
            cx--;
            while (cx > 0 && cont(text[cy][cx]))
                cx--;
        } else if (cy > 0) {
            cx = llen[--cy];
        }
        return;
    case KEY_RIGHT:
        if (cx < llen[cy]) {
            cx++;
            while (cx < llen[cy] && cont(text[cy][cx]))
                cx++;
        } else if (cy < nlines - 1) {
            cy++;
            cx = 0;
        }
        return;
    case KEY_HOME:
        cx = 0;
        return;
    case KEY_END:
        cx = llen[cy];
        return;
    case KEY_PGUP: {
        int col = col_of(cy, cx);
        cy -= rows();
        if (cy < 0)
            cy = 0;
        cx = byte_of(cy, col);
        return;
    }
    case KEY_PGDN: {
        int col = col_of(cy, cx);
        cy += rows();
        if (cy > nlines - 1)
            cy = nlines - 1;
        cx = byte_of(cy, col);
        return;
    }
    case 0x1A: {                  /* Ctrl+Insert - the line the caret is on */
        sys_clip_set(text[cy], (uint32_t)llen[cy]);
        ecopy(note, "the line was copied", sizeof(note) - 1);
        return;
    }
    case 0x1B: {                  /* Shift+Insert */
        char got[512];
        int n = (int)sys_clip_get(got, sizeof(got));
        if (n > 0)
            insert_text(got, n);
        return;
    }
    case '\n':
        split_line();
        return;
    case '\t':
        return;
    case '\b':
        backspace();
        return;
    case KEY_DELETE:
        delete_ahead();
        return;
    default:
        /* printable, and the bytes of a letter beyond ASCII */
        if ((unsigned char)c >= 0x20 && c != 0x7F)
            insert_char(c);
        return;
    }
}

void _start(int argc, char **argv)
{
    int win = (int)win_create(W0, H0,
                              ulocale_language_polish() ? "Edytor" : "Editor");
    if (win < 0)
        sys_exit(1);
    winid = win;

    clear_all();
    ecopy(note, "Ctrl+O opens, Ctrl+S saves, Ctrl+F finds, "
                "Ctrl+Z undoes", sizeof(note) - 1);
    /* Started with a name - 'gedit notatka' - it opens that file at
       once. Making a person type the name a second time, in the
       program they have just told which file they mean, is the sort of
       thing that makes an editor a chore. */
    if (argc > 1 && argv && argv[1] && argv[1][0])
        load_from(argv[1]);
    draw(win);

    int language = ulocale_language_polish();
    for (;;) {
        struct win_event ev;
        int drew = 0;
        int current_language = ulocale_language_polish();
        if (current_language != language) {
            language = current_language;
            drew = 1;
        }
        while (win_poll(win, &ev) == 1) {
            if (picker.on) {
                editor_ui.win = win;
                editor_ui.w = cw;
                editor_ui.h = ch;
                int what = ug_pick_event(&editor_ui, &picker, &ev);
                if (what == UG_CLOSED)
                    sys_exit(0);
                if (what == UG_PRESSED && picker.answer && picked[0]) {
                    load_from(picked);
                }
                drew = 0;
                draw(win);
                continue;
            }
            if (ev.type == WEV_CLOSE) {
                /* A file with changes in it is not something to lose
                   because a window was closed. The first request is
                   declined and turned into a question; the second one
                   is an answer to that question. */
                if (dirty && !warned) {
                    win_keep(win);
                    warned = 1;
                    ecopy(note, "Unsaved changes! Ctrl+S will save, "
                                "closing again will not",
                          sizeof(note) - 1);
                    drew = 1;
                    continue;
                }
                sys_exit(0);
            }
            if (ev.type == WEV_SIZE) {
                cw = ev.x;
                ch = ev.y;
            } else if (ev.type == WEV_SCROLL) {
                /* The page moves and the caret does not: looking
                   somewhere else in a file is not the same as putting
                   the caret there, and a person who scrolls and then
                   types expects to be typing where they were. */
                follow_caret = 0;
                top -= ev.val * 3;
                if (top > nlines - 1)
                    top = nlines - 1;
                if (top < 0)
                    top = 0;
            } else if (ev.type == WEV_KEY) {
                char c = (char)ev.val;
                if (asking)
                    ask_key(c);
                else {
                    follow_caret = 1; /* a key means "where I am" again */
                    edit_key(c);
                }
            } else if (ev.type == WEV_CLICK) {
                follow_caret = 1;     /* putting the caret somewhere */
                /* The caret goes where the pointer is - the nearest
                   place there is text, not the empty page past it. */
                int l = top + (ev.y - PAD) / ROW_H;
                if (l < 0)
                    l = 0;
                if (l > nlines - 1)
                    l = nlines - 1;
                cy = l;
                int col = hoff + (ev.x - TEXT_X + CELL / 2) / CELL;
                if (col < 0)
                    col = 0;
                cx = byte_of(cy, col);
            }
            drew = 1;
        }
        if (drew)
            draw(win);
        sys_sleep(40);
    }
}
