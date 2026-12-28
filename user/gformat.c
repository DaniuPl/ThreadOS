/* gformat - a stick or a memory card made empty (ring 3)
 *
 * One window for a thing that cannot be taken back, so it says plainly
 * what will be gone before it asks: which stick, how large it is, and
 * the names of the volumes on it - all of them go, because a stick with
 * a Linux installer on it has three and shows a person one.
 *
 * Files opens it for the stick under the pointer (its number in the
 * arguments); started from the menu it lists what is plugged in. A
 * medium is known here by the number the kernel gave it when it was
 * plugged in, which no other gets: pull the stick out while the
 * question is up, push another one in, and the answer is about nothing.
 *
 * The kernel does the work (kernel/format.c) in one call that lasts as
 * long as the stick needs. A second process makes it, so the window
 * goes on being a window.
 */

#include "udraw.h"
#include "ugui.h"
#include "ulocale.h"

#define W0 420
#define H0 376
#define PAD 16
#define LIST_Y 36
#define LIST_ROWS 3
#define NAME_Y 150
#define KIND_Y 208
#define KIND_W 200
#define KIND_H 30
#define WARN_Y 272
#define FOOT_H 48
#define BTN_W 128
#define BTN_H 30

#define MEDIA_MAX 8
#define NAME_CHARS 11            /* both kinds hold as many */
#define GIB (1ull << 30)

struct medium {
    uint32_t id;
    uint64_t bytes;
    int is_card;
    char kind[16];               /* of its first volume; "" = nothing known */
    char name[24];
    char names[96];              /* every volume on it */
    char row[96];
};
static struct medium media[MEDIA_MAX];
static int nmedia;
static uint32_t chosen;          /* its id, or 0 */

static struct ug ui;
static struct ug_modal ask;
static int win, cw = W0, ch = H0;
static int i_list, i_name, i_kind, i_go, i_bar;
static char name[NAME_CHARS * 4 + 1];
static int kind;                 /* VOL_FAT32 or VOL_EXFAT */
static char warning[2][160], question[96], question_note[96];
static char said[128];
static int said_well;
static int worker;               /* the process at work, or 0 */
static int phase;

static int polish(void) { return ulocale_language_polish(); }

static void copy(char *d, const char *s, int cap)
{
    int n = 0;
    while (s[n] && n < cap - 1) {
        d[n] = s[n];
        n++;
    }
    /* (not half a letter) */
    while (s[n] && n && ((unsigned char)s[n] & 0xC0) == 0x80)
        n--;
    d[n] = '\0';
}

static void add(char *d, const char *s, int cap)
{
    int n = ug_len(d);
    copy(d + n, s, cap - n);
}

static int same(const char *a, const char *b)
{
    while (*a && *a == *b) {
        a++;
        b++;
    }
    return *a == *b;
}

/* As the stick's maker counts, whose number is printed on it */
static void add_size(char *d, uint64_t bytes, int cap)
{
    int gb = bytes >= 1000000000ull;
    uint64_t tenths = bytes / (gb ? 100000000ull : 100000ull);
    char t[24];
    int n = 0;
    uint64_t whole = tenths / 10;
    char rev[20];
    do {
        rev[n++] = (char)('0' + whole % 10);
        whole /= 10;
    } while (whole);
    int k = 0;
    while (n)
        t[k++] = rev[--n];
    if (tenths / 10 < 10 && tenths % 10) {
        t[k++] = polish() ? ',' : '.';
        t[k++] = (char)('0' + tenths % 10);
    }
    copy(t + k, gb ? " GB" : " MB", 4);
    add(d, t, cap);
}

static struct medium *medium_of(uint32_t id)
{
    for (int i = 0; i < nmedia; i++)
        if (id && media[i].id == id)
            return &media[i];
    return 0;
}

static const char *row_text(void *ctx, int i)
{
    (void)ctx;
    return i < nmedia ? media[i].row : "";
}

static const char *kind_text(void *ctx, int i)
{
    (void)ctx;
    return i == VOL_EXFAT ? "exFAT" : "FAT32";
}

/* What is plugged in: 1 when that is not what was */
static int look(void)
{
    static struct medium now[MEDIA_MAX];
    struct media_info v;
    int n = 0, differs;

    for (int i = 0; vol_media(i, &v, 0) == 1; i++) {
        struct medium *m = 0;
        if (!v.medium)
            continue;
        for (int k = 0; k < n; k++)
            if (now[k].id == v.medium)
                m = &now[k];
        if (m) {
            add(m->names, ", ", (int)sizeof(m->names));
            add(m->names, v.name, (int)sizeof(m->names));
            continue;
        }
        if (n == MEDIA_MAX)
            break;
        m = &now[n++];
        m->id = v.medium;
        m->bytes = v.medium_bytes;
        m->is_card = v.is_card != 0;
        copy(m->kind, v.kind, (int)sizeof(m->kind));
        copy(m->name, v.name, (int)sizeof(m->name));
        copy(m->names, v.name, (int)sizeof(m->names));
    }
    for (int k = 0; k < n; k++) {
        struct medium *m = &now[k];
        copy(m->row, m->name, (int)sizeof(m->row));
        add(m->row, " \xC2\xB7 ", (int)sizeof(m->row));
        add_size(m->row, m->bytes, (int)sizeof(m->row));
        add(m->row, " \xC2\xB7 ", (int)sizeof(m->row));
        add(m->row, m->is_card ? (polish() ? "karta" : "card")
                               : (polish() ? "pendrive" : "USB stick"),
            (int)sizeof(m->row));
        add(m->row, " \xC2\xB7 ", (int)sizeof(m->row));
        add(m->row, m->kind[0] ? m->kind
                               : polish() ? "nieznany format"
                                          : "unknown format",
            (int)sizeof(m->row));
    }
    differs = n != nmedia;
    for (int k = 0; k < n && !differs; k++)
        differs = now[k].id != media[k].id ||
                  !same(now[k].row, media[k].row) ||
                  !same(now[k].names, media[k].names);
    for (int k = 0; k < n; k++)
        media[k] = now[k];
    nmedia = n;
    return differs;
}

/* What the kernel will ask of a name, said while it is typed: why it
   cannot be, or 0. FAT keeps one in capitals, and only ASCII means the
   same letter on every computer that reads it. */
static const char *name_wrong(void)
{
    int units = 0;
    for (const unsigned char *p = (const unsigned char *)name; *p; p++) {
        if (*p >= 0x80 && kind == VOL_FAT32)
            return "FAT32 takes only the letters A-Z, digits and - _";
        for (const char *no = "\"*+,./:;<=>?[\\]|"; *no; no++)
            if (*p == (unsigned char)*no)
                return "No . , : ; / \\ | * ? \" < > [ ] + = in a name";
        if ((*p & 0xC0) != 0x80)
            units += *p >= 0xF0 ? 2 : 1;
    }
    return units > NAME_CHARS ? "At most 11 characters" :
           name[0] == ' ' ? "A name cannot start with a space" : 0;
}

/* The question's two parts, ready to be shown: what is there now */
static void words(void)
{
    const struct medium *m = medium_of(chosen);
    int pl = polish();

    warning[0][0] = warning[1][0] = '\0';
    if (!nmedia) {
        copy(warning[0], pl ? "Podłącz pendrive'a albo włóż kartę."
                            : "Plug in a USB stick or put in a card.",
             (int)sizeof(warning[0]));
        return;
    }
    if (!m) {
        copy(warning[0], pl ? "Wybierz, co sformatować."
                            : "Choose what to format.",
             (int)sizeof(warning[0]));
        return;
    }
    if (m->kind[0]) {
        copy(warning[0], pl ? "Zniknie wszystko, co tam jest: "
                            : "Everything on it will be gone: ",
             (int)sizeof(warning[0]));
        add(warning[0], m->names, (int)sizeof(warning[0]));
    } else {
        copy(warning[0],
             pl ? "Zniknie wszystko, co tam jest, także to, czego system nie zna."
                : "Everything on it will be gone, what the system cannot read too.",
             (int)sizeof(warning[0]));
    }
    copy(warning[1],
         kind == VOL_EXFAT
             ? (pl ? "exFAT: także pliki większe niż 4 GB."
                   : "exFAT: files over 4 GB too.")
             : (pl ? "FAT32: czyta go każde urządzenie; pliki do 4 GB."
                   : "FAT32: every device reads it; files up to 4 GB."),
         (int)sizeof(warning[1]));
}

/* FAT32 where it is what everything reads, exFAT where a FAT32 of that
   size is what some things do not: the line cards are sold by */
static int usual_kind(const struct medium *m)
{
    return m->bytes > 32 * GIB || m->bytes < 36ull << 20 ? VOL_EXFAT
                                                         : VOL_FAT32;
}

static void capitals(void)
{
    for (char *p = name; kind == VOL_FAT32 && *p; p++)
        if (*p >= 'a' && *p <= 'z')
            *p = (char)(*p - 'a' + 'A');
}

static void choose(uint32_t id)
{
    const struct medium *m = medium_of(id);
    chosen = m ? id : 0;
    said[0] = '\0';
    if (!m)
        return;
    kind = usual_kind(m);
    /* The name it has, unless that is only what stands in for one */
    if (m->kind[0] && !same(m->name, "USB") && !same(m->name, "SD"))
        copy(name, m->name, (int)sizeof(name));
    else
        name[0] = '\0';
    capitals();
}

static void lay_out(void)
{
    int had = ui.focus;
    pu_start(&ui, win, cw, ch, 0, 0);
    ui.focus = had;
    ug_label(&ui, PAD, LIST_Y - 24,
             polish() ? "Pendrive lub karta" : "Stick or card");
    i_list = pu_list(&ui, PAD, LIST_Y, cw - 2 * PAD, LIST_ROWS * pu_row(&ui),
                     row_text, 0, nmedia);
    for (int i = 0; i < nmedia; i++)
        if (media[i].id == chosen)
            pu_set_value(&ui, i_list, i);
    ug_label(&ui, PAD, NAME_Y - 22, polish() ? "Nazwa" : "Name");
    i_name = pu_field(&ui, PAD, NAME_Y, KIND_W, name, (int)sizeof(name));
    pu_field_error(&ui, i_name, name_wrong());
    ug_label(&ui, PAD, KIND_Y - 4, "Format");
    i_kind = pu_segments(&ui, PAD, KIND_Y + 18, KIND_W, KIND_H, kind_text, 0,
                         2, kind);
    i_bar = i_go = -1;
    if (worker) {
        i_bar = pu_progress(&ui, PAD, ch - FOOT_H + 6, cw - 2 * PAD, -1, 100);
        pu_set_phase(&ui, i_bar, phase);
        pu_enable(&ui, i_list, 0);
        pu_enable(&ui, i_name, 0);
        pu_enable(&ui, i_kind, 0);
        return;
    }
    i_go = pu_button(&ui, cw - PAD - BTN_W, ch - FOOT_H, BTN_W, BTN_H,
                     polish() ? "Formatuj" : "Format");
    pu_kind(&ui, i_go, PU_DANGER);
    pu_enable(&ui, i_go, chosen && !name_wrong());
}

static void draw(void)
{
    ulocale_window_title(win, "Format", "Formatowanie");
    lay_out();
    words();
    ud_hold(win, 1);
    ug_draw(&ui);
    const struct ud_look *l = &ui.look;
    ud_text(win, PAD, WARN_Y + 12, warning[0], chosen ? l->text : l->dim,
            UD_SANS, UD_PX);
    ud_text(win, PAD, WARN_Y + 32, warning[1], l->dim, UD_SANS, UD_PX);
    if (said[0])
        ud_text(win, PAD, ch - FOOT_H - (worker ? 8 : -20), said,
                worker || said_well ? l->text : l->danger, UD_SANS, UD_PX);
    ug_modal_draw(&ui, &ask);
    ud_hold(win, 0);
}

static void ask_first(void)
{
    const struct medium *m = medium_of(chosen);
    int pl = polish();
    if (!m || name_wrong())
        return;
    copy(question, pl ? "Sformatować " : "Format ", (int)sizeof(question));
    add(question, m->name, (int)sizeof(question));
    add(question, "?", (int)sizeof(question));
    copy(question_note, m->is_card ? (pl ? "Karta (" : "The card, ")
                                   : (pl ? "Pendrive (" : "The stick, "),
         (int)sizeof(question_note));
    add_size(question_note, m->bytes, (int)sizeof(question_note));
    add(question_note, pl ? ") straci wszystkie pliki. Tego nie da się cofnąć."
                          : ", loses every file on it. This cannot be undone.",
        (int)sizeof(question_note));
    pu_sheet(&ask, question, question_note, pl ? "Formatuj" : "Format",
             pl ? "Zostaw" : "Keep", 1);
}

static void begin(void)
{
    /* what the question was about, and nothing else */
    if (!medium_of(chosen)) {
        copy(said, polish() ? "Tego nośnika już nie ma."
                            : "It is not plugged in any more.",
             (int)sizeof(said));
        said_well = 0;
        return;
    }
    int64_t pid = sys_fork();
    if (pid == 0) {
        int r = vol_format(chosen, kind, name);
        sys_exit(r < 0 ? -r : 0);
    }
    if (pid < 0) {
        copy(said, "no room to start it", (int)sizeof(said));
        said_well = 0;
        return;
    }
    worker = (int)pid;
    phase = 0;
    copy(said, polish() ? "Formatuję. Nie wyjmuj teraz."
                        : "Formatting. Leave it plugged in.",
         (int)sizeof(said));
    print("[format] begun\n");
}

static void ended(int code)
{
    static const struct { int code; const char *en, *pl; } why[] = {
        { 2, "It is not plugged in any more.", "Tego nośnika już nie ma." },
        { 5, "It could not be written. Try again, or another stick.",
          "Nie dało się zapisać. Spróbuj ponownie albo z innym." },
        { 16, "Something else is using it. Try again.",
          "Coś innego z niego korzysta. Spróbuj ponownie." },
        { 22, "It cannot have that name.", "Nie może mieć takiej nazwy." },
        { 28, "It is not large enough for that format.",
          "Jest za mały na ten format." },
        { 30, "It is write-protected. Look for a LOCK switch.",
          "Jest zabezpieczony przed zapisem. Sprawdź suwak LOCK." },
    };
    worker = 0;
    said_well = code == 0;
    copy(said, polish() ? "Nie udało się." : "It did not work.",
         (int)sizeof(said));
    if (!code)
        copy(said, polish() ? "Gotowe. Można go używać i wyjąć."
                            : "Done. It is empty, and can be used or taken out.",
             (int)sizeof(said));
    for (unsigned i = 0; i < sizeof(why) / sizeof(why[0]); i++)
        if (code == why[i].code)
            copy(said, polish() ? why[i].pl : why[i].en, (int)sizeof(said));
    print("[format] ");
    print(code ? "failed: " : "done");
    if (code)
        print(said);
    print("\n");
}

static uint32_t number(const char *s)
{
    uint32_t v = 0;
    while (*s >= '0' && *s <= '9')
        v = v * 10 + (uint32_t)(*s++ - '0');
    return v;
}

void _start(int argc, char **argv)
{
    win = (int)win_create(W0, H0, polish() ? "Formatowanie" : "Format");
    if (win < 0)
        sys_exit(1);
    ui.focus = -1;
    look();
    /* The one it was started for; or the only one there is */
    if (argc > 1)
        choose(number(argv[1]));
    else if (nmedia == 1)
        choose(media[0].id);
    draw();
    print("[format] about ");
    print(chosen ? medium_of(chosen)->name : "nothing yet");
    print("\n");

    int ticks = 0, language = polish();
    for (;;) {
        struct win_event ev;
        int again = 0, which;

        while (win_poll(win, &ev) == 1) {
            again = 1;
            if (ev.type == WEV_SIZE) {
                cw = ev.x;
                ch = ev.y;
            }
            if (ask.on) {
                int what = ug_modal_event(&ui, &ask, &ev);
                if (what == UG_CLOSED)
                    sys_exit(0);
                if (what == UG_PRESSED && ask.answer == 1)
                    begin();
                continue;
            }
            int what = ug_event(&ui, &ev, &which);
            /* (closed meanwhile, the work goes on to its end: a stick
               half formatted is of use to nobody) */
            if (what == UG_CLOSED)
                sys_exit(0);
            if (worker)
                continue;
            if (what == UG_CHANGED && which == i_list) {
                int r = pu_value(&ui, i_list);
                if (r >= 0 && r < nmedia)
                    choose(media[r].id);
            } else if (what == UG_CHANGED && which == i_kind) {
                kind = pu_value(&ui, i_kind) == VOL_EXFAT ? VOL_EXFAT
                                                          : VOL_FAT32;
                capitals();
            } else if (what == UG_TYPED && which == i_name) {
                capitals();
                said[0] = '\0';
            } else if ((what == UG_PRESSED && which == i_go) ||
                       (what == UG_ENTER && which == i_name)) {
                ask_first();
            }
        }
        if (worker) {
            phase = (phase + 40) % 1000;
            again = 1;
            int code = 1, r = sys_trywait(worker, &code);
            if (r != -3) {                 /* (not running any more) */
                ended(r == 0 ? code : 1);
                /* The same medium has another number now, like one just
                   plugged in */
                look();
                chosen = nmedia == 1 ? media[0].id : 0;
            }
        } else if (++ticks >= 5) {
            ticks = 0;
            if (look()) {
                again = 1;
                if (chosen && !medium_of(chosen)) {
                    /* Pulled out: the question goes with it */
                    chosen = 0;
                    ask.on = 0;
                    print("[format] it was taken out\n");
                }
                if (!chosen && nmedia == 1 && !said[0])
                    choose(media[0].id);
            }
        }
        if (polish() != language) {
            language = polish();
            look();
            again = 1;
        }
        if (again)
            draw();
        sys_sleep(100);
    }
}
