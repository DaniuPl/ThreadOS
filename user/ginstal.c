/* ginstal - installing ThreadOS onto this machine's disk, in a window
 *
 * Installing on a UEFI machine is three files written onto the EFI
 * partition that is already there, and that is a thing better SEEN
 * than typed. What is at stake is somebody else's disk, so the window
 * spends most of its space saying what it would write, where, and -
 * just as important - what it will not touch. Only then is there a
 * button.
 *
 * The program holds no knowledge about any of it. It asks the kernel
 * what the disk looks like and asks the kernel to take one step at a
 * time; deciding what installing means is one place, and it is not
 * here. What the window owns is the part a window is for: showing it,
 * asking, and moving the bar along.
 *
 * Two things are deliberate and would be easy to get wrong.
 *
 * The word. A button is a reflex, and reflexes are how disks get
 * written over; the console version asks for YES typed out and so does
 * this one. It is one word and it costs a second, and on the other
 * side of that second is a laptop somebody boots tomorrow.
 *
 * The steps, one per turn of the loop. The kernel could write all the
 * files in one call and the window would freeze for the length of it -
 * Weft's package alone is 180 MB.
 * Asking for one step per turn means the bar moves and the name under
 * it says which file is being written - and a person watching a disk
 * being written to has a right to see where it is.
 *
 * Nothing here depends on the processor mode: one source, both
 * kernels.
 */

#include "udraw.h"
#include "ulocale.h"

/* What a piece of text is: its colour comes from the theme, asked for
   every time the window is drawn, so a switch of the theme is followed
   at once. A heading is bold; a warning is the theme's red. */
#define C_TEXT  0
#define C_RED   1     /* a warning */
#define C_HEAD  3     /* a heading, in bold */
#define C_DIM   15    /* said quietly, still readable */
#define C_BLUE  C_HEAD

#define W0 440
#define H0 310

#define PAD    14     /* text starts here */
#define IND    26     /* a list under a heading, here */
#define COL_SIZE 300  /* a size, in a column of its own */

#define BTN_W  168
#define BTN_H  26

/* Every line of text sits on the same sixteen-pixel grid, from the top
   of the content down. Not for tidiness: text laid out by eye - one
   line at twenty, the next at fifty - is text that only a person can
   read. A grid is text a program can read too, and a test that reads
   the window the way a person does is worth more than one that asks
   the program whether it thinks it drew something. */
#define ROW_H  16
#define ROW_Y0 10
static int rowy(int r) { return ROW_Y0 + r * ROW_H; }

static struct ud_look L;

static uint32_t rgb_of(int c)
{
    switch (c) {
    case C_RED:  return L.danger;
    case C_HEAD: return L.accent;
    case C_DIM:  return L.dim;
    default:     return L.text;
    }
}

/* A line of text in the row whose top is y */
static void say(int win, int x, int y, const char *s, int c)
{
    ud_text(win, x, ud_baseline(y, ROW_H, UD_PX), s, c == C_HEAD ? L.text
            : rgb_of(c), c == C_HEAD ? UD_BOLD : UD_SANS, UD_PX);
}

static void say_l(int win, int x, int y, const char *s, int c)
{
    ud_text_l(win, x, ud_baseline(y, ROW_H, UD_PX), s,
              c == C_HEAD ? L.text : rgb_of(c),
              c == C_HEAD ? UD_BOLD : UD_SANS, UD_PX);
}

static const char *language_text(const char *english, const char *polish)
{
    return ulocale_language_polish() ? polish : english;
}

/* A field to type into, over the row whose top is y */
static void field(int win, int x, int y, int w, const char *s)
{
    ud_round(win, x, y - 3, w, ROW_H + 6, 6, L.field);
    ud_ring(win, x, y - 3, w, ROW_H + 6, 6, L.accent);
    int end = ud_text(win, x + 8, ud_baseline(y, ROW_H, UD_PX), s, L.text,
                      UD_SANS, UD_PX);
    ud_fill(win, end + 1, y + 1, 1, ROW_H - 2, L.text);     /* the caret */
}

/* The same seven steps the kernel takes, in the same order. The paths
   are shown on the screen above the button anyway - a person who is
   told what will be written should see the same names move past while
   it is. */
static const char *STEP_NAME[INST_STEPS] = {
    "/EFI/ThreadOS",
    "/EFI/ThreadOS/BOOTX64.EFI",
    "/EFI/ThreadOS/threados64.bin",
    "/EFI/ThreadOS/initrd64.img",
    "/EFI/ThreadOS/apps",
    "/EFI/BOOT/BOOTX64.EFI",
    "boot menu entry (UEFI)"
};

/* Taking the whole disk adds three steps in front: a table, a
   filesystem on the EFI partition it makes, and one on ours. */
static const char *STEP_WHOLE[INST_STEPS_WHOLE] = {
    "partition table (GPT)",
    "EFI partition (FAT32)",
    "ThreadOS partition (TFS4)",
    "/EFI/ThreadOS",
    "/EFI/ThreadOS/BOOTX64.EFI",
    "/EFI/ThreadOS/threados64.bin",
    "/EFI/ThreadOS/initrd64.img",
    "/EFI/ThreadOS/apps",
    "/EFI/BOOT/BOOTX64.EFI",
    "boot menu entry (UEFI)"
};

/* Where the program is in the business. */
#define S_LOOK  0     /* showing what was found */
#define S_WORD  1     /* waiting for the word */
#define S_PASS  2     /* the kernel said no - waiting for a password */
#define S_WORK  3     /* writing, one step per turn */
#define S_DONE  4
#define S_FAIL  5

static struct install_info info;
static int state = S_LOOK;
static int step;                  /* the next step to take */
static int failed_at = -1;
static int failed_swap;           /* ...because the swap file would not empty */
static int entry_made;            /* the last step put ThreadOS in the boot menu */
static char typed[12];
static int tlen;
static char pass[USER_PASSWORD_MAX + 1];
static int plen;
static char note[56];

static const char *step_name(int n)
{
    if (info.mode == INST_WHOLE)
        return (n >= 0 && n < INST_STEPS_WHOLE) ? STEP_WHOLE[n]
                                                : STEP_WHOLE[0];
    return (n >= 0 && n < INST_STEPS) ? STEP_NAME[n] : STEP_NAME[0];
}

static int we_authed;             /* we asked for the right, so we give it back */
static int cw = W0, ch = H0;

static void ecopy(char *d, const char *s, int max)
{
    int i = 0;
    while (s[i] && i < max - 1) {
        d[i] = s[i];
        i++;
    }
    d[i] = '\0';
}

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

/* Text, a number, text - the shape of nearly every line here */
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

/* --- what the kernel said ------------------------------------------- */

static const char *problem_line(uint32_t why)
{
    switch (why) {
    case INST_NO_DISK:  return "There is no disk.";
    case INST_NO_FILES: return "There is nothing to install from.";
    case INST_NO_TABLE: return "The disk has no partition table.";
    case INST_NO_ESP:   return "There is no EFI partition.";
    case INST_NOT_FAT:  return "The EFI partition is not a FAT.";
    case INST_NO_ROOM:  return "The EFI partition has no room left.";
    default:            return "Nobody knows what is wrong.";
    }
}

/* A second line, because the first one says WHAT and a person standing
   in front of a machine that will not do something wants to know what
   to do about it. */
static const char *problem_hint(uint32_t why)
{
    switch (why) {
    case INST_NO_FILES:
        return "Boot the machine off a stick through threadboot (UEFI).";
    case INST_NO_TABLE:
        return "This is not the disk a UEFI machine boots from.";
    case INST_NO_ESP:
        return "This disk has no partition the firmware looks at.";
    case INST_NOT_FAT:
        return "An EFI partition has to be a FAT - this one is not.";
    case INST_NO_ROOM:
        return "Make room on the EFI partition and try again.";
    default:
        return "";
    }
}

/* --- drawing --------------------------------------------------------- */

/* One button in the middle, or two side by side. Two, because there
   are two ways of installing and a person has to be able to see both
   of them before choosing - a way that is reached by first refusing
   the other one is a way nobody finds. */
#define BTN_GAP 10

static int btn_y(void) { return ch - BTN_H - 12; }

static int btn_x(int which, int of)
{
    if (of == 1)
        return (cw - BTN_W) / 2;
    int span = of * BTN_W + (of - 1) * BTN_GAP;
    return (cw - span) / 2 + which * (BTN_W + BTN_GAP);
}

static int nbuttons = 1;             /* how many the screen drawn last has */

static void one_button(int win, int which, int of, const char *label,
                       int colour)
{
    int x = btn_x(which, of);
    ud_round(win, x, btn_y(), BTN_W, BTN_H, 7,
             colour == C_RED ? L.danger : L.accent);
    ud_text_mid_l(win, x, btn_y(), BTN_W, BTN_H, label, L.on_accent,
                  UD_BOLD, UD_PX);
}

static void button(int win, const char *label, int colour)
{
    nbuttons = 1;
    one_button(win, 0, 1, label, colour);
}

static void buttons(int win, const char *left, int lcol,
                    const char *right, int rcol)
{
    nbuttons = 2;
    one_button(win, 0, 2, left, lcol);
    one_button(win, 1, 2, right, rcol);
}

/* Which button the click was on: 0 = none, 1 = the first, 2 = the
   second. */
static int in_button(int x, int y)
{
    if (y < btn_y() || y >= btn_y() + BTN_H)
        return 0;
    for (int i = 0; i < nbuttons; i++) {
        int bx = btn_x(i, nbuttons);
        if (x >= bx && x < bx + BTN_W)
            return i + 1;
    }
    return 0;
}

/* Which disk this is about, and - when the machine has more than one
   - that clicking the line changes it. A machine with several disks
   is a machine where saying which one is the whole question, and a
   choice that has to be guessed at is not a choice. */
#define DISK_ROW 2

static void disk_line(int win)
{
    char line[80];
    int at = add(line, 0, language_text("Disk ", "Dysk "));

    at = addnum(line, at, info.disk + 1);
    at = add(line, at, language_text(" of ", " z "));
    at = addnum(line, at, info.disks);
    at = add(line, at, ": ");
    at = add(line, at, info.disk_name);
    at = add(line, at, ", ");
    at = addnum(line, at, info.disk_mib);
    at = add(line, at, language_text(" MiB, partitions: ",
                                     " MiB, partycje: "));
    at = addnum(line, at, info.parts);
    say(win, PAD, rowy(DISK_ROW), line, C_TEXT);
    if (info.disks > 1)
        say_l(win, PAD, rowy(DISK_ROW + 1),
              "(a click on this line picks the next disk)", C_HEAD);
}

static void draw_plan(int win)
{
    char line[80];
    int at;

    say_l(win, PAD, rowy(0), "Installing ThreadOS onto this machine's disk",
          C_HEAD);

    disk_line(win);

    at = add(line, 0, language_text("EFI partition: #", "Partycja EFI: nr "));
    at = addnum(line, at, info.esp_index);
    at = add(line, at, ", ");
    at = add(line, at, info.kind);
    if (info.label[0]) {
        at = add(line, at, " ");
        at = add(line, at, info.label);
    }
    at = add(line, at, language_text(", free ", ", wolne "));
    at = addnum(line, at, info.free_kib);
    at = add(line, at, " KiB");
    say(win, PAD, rowy(4), line, C_TEXT);

    say_l(win, PAD, rowy(6), "Will write:", C_HEAD);

    const uint32_t size3[3] = {info.loader_size, info.kernel_size,
                               info.initrd_size};
    for (int i = 0; i < 3; i++) {
        say(win, IND, rowy(7 + i), STEP_NAME[1 + i], C_TEXT);
        int n = num(line, size3[i]);
        add(line, n, " B");
        /* The size is said quietly - the name is what matters. And
           the column sits on the same eight-pixel grid the glyphs do:
           a column at an odd offset can be read by an eye and not by
           a program. */
        say(win, COL_SIZE, rowy(7 + i), line, C_DIM);
    }

    /* The application packages, when the stick brought any, take the
       row under the initrd - their directory and what they come to -
       and move the fallback name one down. Where they do not fit the
       row says so: the system is whole without them, but a person who
       wanted the browser should not find out later. */
    int fb = 10;
    if (info.apps_size) {
        say(win, IND, rowy(10), STEP_NAME[4], info.apps ? C_TEXT : C_DIM);
        if (info.apps) {
            add(line, num(line, info.apps_size), " B");
            say(win, COL_SIZE, rowy(10), line, C_DIM);
        } else {
            say_l(win, COL_SIZE, rowy(10), "no room - left out", C_DIM);
        }
        fb = 11;
    }
    if (info.fallback_free) {
        say(win, IND, rowy(fb), STEP_NAME[5], C_TEXT);
        say_l(win, IND, rowy(fb + 1), "free - the machine will boot on its own",
              C_HEAD);
    } else {
        say(win, IND, rowy(fb), STEP_NAME[5], C_RED);
        say_l(win, IND, rowy(fb + 1), "somebody else's - not touching it",
              C_RED);
    }

    say_l(win, PAD, rowy(13),
          "I do NOT touch the partition table, other partitions", C_TEXT);
    say_l(win, PAD, rowy(14), "or any file that is there already.", C_TEXT);
    if (!info.fallback_free)
        say_l(win, PAD, rowy(15),
              "Then add an entry in the firmware - see above.", C_TEXT);
}

/* The other way, which destroys things. The screen says what will be
   gone before it says what will be made - in that order, because that
   is the order in which a person needs to read it. */
static void draw_wipe(int win)
{
    char line[80];
    int at;

    say_l(win, PAD, rowy(0), "The whole disk for ThreadOS", C_RED);

    disk_line(win);

    say_l(win, PAD, rowy(5), "THIS WILL ERASE EVERYTHING ON THIS DISK:",
          C_RED);
    at = add(line, 0, language_text("the partition table, all ",
                                    "tablicę partycji, wszystkie "));
    at = addnum(line, at, info.parts);
    at = add(line, at, language_text(" partitions and what is on them.",
                                     " partycje i ich zawartość."));
    say(win, IND, rowy(6), line, C_TEXT);

    say_l(win, PAD, rowy(8), "I will make:", C_HEAD);
    say(win, IND, rowy(9), STEP_WHOLE[0], C_TEXT);
    at = add(line, 0, STEP_WHOLE[1]);
    at = add(line, at, ", ");
    at = addnum(line, at, info.free_kib / 1024);
    at = add(line, at, " MiB");
    say(win, IND, rowy(10), line, C_TEXT);
    say(win, IND, rowy(11), STEP_WHOLE[2], C_TEXT);
    say_l(win, IND, rowy(12), "and write the system onto it.", C_TEXT);
    if (info.apps_size && !info.apps)
        say_l(win, IND, rowy(13),
              "the packages do not fit - the disk is too small", C_DIM);

    say_l(win, PAD, rowy(14),
          "No other disk is touched - only this one.", C_TEXT);
}

static void draw_bar(int win, int done, int total)
{
    int x = PAD, y = ch - BTN_H - 34, w = cw - 2 * PAD, h = 10;
    ud_round(win, x, y, w, h, h / 2, L.row);
    if (total > 0 && done > 0) {
        int fill = w * done / total;
        if (fill > w)
            fill = w;
        if (fill < h)
            fill = h;
        ud_round(win, x, y, fill, h, h / 2, L.accent);
    }
}

static void draw(int win)
{
    char line[80];

    ud_look(&L);
    ud_fill(win, 0, 0, cw, ch, L.bg);

    if (state == S_LOOK && !info.ok) {
        say_l(win, PAD, rowy(0), "Installing ThreadOS", C_HEAD);
        say_l(win, PAD, rowy(2), problem_line(info.problem), C_RED);
        say_l(win, PAD, rowy(3), problem_hint(info.problem), C_TEXT);
        if (info.problem == INST_NO_ROOM) {
            int at = add(line, 0, language_text("free ", "wolne "));
            at = addnum(line, at, info.free_kib);
            at = add(line, at, language_text(" KiB, needs ",
                                             " KiB, wymagane "));
            at = addnum(line, at, info.need_kib);
            at = add(line, at, " KiB");
            say(win, PAD, rowy(5), line, C_TEXT);
        }
        /* There may be no way to install BESIDE a system and still a
           way to install instead of one. Offering it here is the
           difference between a machine that cannot be installed on
           and one that can, if somebody means it. */
        if (info.can_wipe && info.mode != INST_WHOLE) {
            say_l(win, PAD, rowy(7),
                  "The whole disk can be taken instead - that erases", C_TEXT);
            say_l(win, PAD, rowy(8), "everything on it.", C_TEXT);
            buttons(win, "Look again", C_BLUE,
                    "Whole disk", C_RED);
        } else {
            button(win, "Look again", C_BLUE);
        }
        return;
    }

    if (state == S_LOOK && info.mode == INST_WHOLE) {
        draw_wipe(win);
        buttons(win, "Back", C_BLUE, "Erase and install", C_RED);
        return;
    }

    if (state == S_LOOK) {
        draw_plan(win);
        if (info.can_wipe)
            buttons(win, "Install beside", C_BLUE, "Whole disk", C_RED);
        else
            button(win, "Install", C_BLUE);
        return;
    }

    if (state == S_WORD) {
        int wipe = info.mode == INST_WHOLE;
        say_l(win, PAD, rowy(0), "Are you sure?", wipe ? C_RED : C_HEAD);
        if (wipe) {
            say_l(win, PAD, rowy(2),
                  "I am about to erase this WHOLE disk and remake it.",
                  C_TEXT);
            say_l(win, PAD, rowy(3), "This cannot be undone.", C_RED);
            say_l(win, PAD, rowy(5),
                  "Type ERASE (in capitals) and press Enter:", C_TEXT);
        } else {
            say_l(win, PAD, rowy(2),
                  "I am about to write files onto this machine's EFI partition.",
                  C_TEXT);
            say_l(win, PAD, rowy(3), "Nothing else on the disk changes.",
                  C_TEXT);
            say_l(win, PAD, rowy(5),
                  "Type YES (in capitals) and press Enter:", C_TEXT);
        }
        field(win, PAD, rowy(7), 140, typed);
        if (note[0])
            say_l(win, PAD, rowy(9), note, C_RED);
        button(win, "Do not install", C_BLUE);
        return;
    }

    if (state == S_PASS) {
        char stars[24];
        int n = plen < 20 ? plen : 20;
        say_l(win, PAD, rowy(0), "You have to be admin", C_HEAD);
        say_l(win, PAD, rowy(2),
              "The kernel refused the write. Give the admin password", C_TEXT);
        say_l(win, PAD, rowy(3), "and press Enter:", C_TEXT);
        for (int i = 0; i < n; i++)
            stars[i] = '*';
        stars[n] = '\0';
        field(win, PAD, rowy(5), 180, stars);
        if (note[0])
            say_l(win, PAD, rowy(7), note, C_RED);
        button(win, "Give up", C_BLUE);
        return;
    }

    if (state == S_WORK) {
        int at = add(line, 0, language_text("step ", "krok "));
        at = addnum(line, at, (uint32_t)step + 1);
        at = add(line, at, language_text(" of ", " z "));
        at = addnum(line, at, info.steps);
        say_l(win, PAD, rowy(0), "Writing...", C_HEAD);
        say(win, PAD, rowy(2), line, C_TEXT);
        say(win, PAD, rowy(3), step_name(step), C_TEXT);
        say_l(win, PAD, rowy(5), "Do not switch the machine off.", C_RED);
        draw_bar(win, step, (int)info.steps);
        return;
    }

    if (state == S_DONE) {
        say_l(win, PAD, rowy(0), "Done", C_HEAD);
        if (entry_made) {
            say_l(win, PAD, rowy(2),
                  "ThreadOS is in this machine's boot menu.", C_TEXT);
            say_l(win, PAD, rowy(3), info.mode == INST_WHOLE
                    ? "It starts first. Pull the stick out and restart."
                    : "Restart and choose it in the firmware's boot menu.",
                  C_TEXT);
        } else if (info.fallback_free) {
            say_l(win, PAD, rowy(2),
                  "This machine will boot ThreadOS off the disk.", C_TEXT);
            say_l(win, PAD, rowy(3),
                  "You can pull the stick out and restart.", C_TEXT);
        } else {
            say_l(win, PAD, rowy(2), "The files are on the EFI partition.",
                  C_TEXT);
            say_l(win, PAD, rowy(3),
                  "Add an entry in the firmware pointing at:", C_TEXT);
            say(win, PAD, rowy(4), STEP_NAME[1], C_HEAD);
            say_l(win, PAD, rowy(5),
                  "- or, from the disc: \"Add the installed ThreadOS\".",
                  C_TEXT);
        }
        say_l(win, PAD, rowy(6), "Nothing of anybody else's was touched.",
              C_TEXT);
        draw_bar(win, (int)info.steps, (int)info.steps);
        button(win, "Close", C_BLUE);
        return;
    }

    /* S_FAIL */
    say_l(win, PAD, rowy(0), "It did not work", C_RED);
    if (failed_swap) {
        /* Not a broken disk, and not something a retry mends: memory
           has to be freed first, and saying how is the whole help */
        say_l(win, PAD, rowy(2),
              "Programs' memory lies in this disk's swap file,", C_TEXT);
        say_l(win, PAD, rowy(3),
              "and there is not enough free RAM to take it back.", C_TEXT);
        say_l(win, PAD, rowy(5),
              "Close a program or restart, then try again.", C_TEXT);
        say_l(win, PAD, rowy(6), "Nothing was written.", C_TEXT);
        draw_bar(win, failed_at, (int)info.steps);
        button(win, "Look again", C_BLUE);
        return;
    }
    say_l(win, PAD, rowy(2), "I stopped at:", C_TEXT);
    say(win, PAD, rowy(3), step_name(failed_at), C_TEXT);
    say_l(win, PAD, rowy(5), "Nothing beyond what is above was", C_TEXT);
    say_l(win, PAD, rowy(6),
          "written - and nothing of anybody else's was touched.", C_TEXT);
    draw_bar(win, failed_at, (int)info.steps);
    button(win, "Look again", C_BLUE);
}

/* --- doing it -------------------------------------------------------- */

static void look(int mode, int disk)
{
    sys_install_look(mode, disk, &info);
    state = S_LOOK;
    step = 0;
    failed_at = -1;
    failed_swap = 0;
    tlen = 0;
    typed[0] = '\0';
    note[0] = '\0';
}

/* One step, and what its answer means. Failing is one thing; being
   told no is another, and the answer to the second is a password
   rather than a retry. */
static void one_step(void)
{
    int rc = sys_install_step(step);
    if (rc == -2) {
        plen = 0;
        pass[0] = '\0';
        ecopy(note, "", sizeof(note));
        state = S_PASS;
        return;
    }
    if (rc < 0) {
        failed_at = step;
        failed_swap = rc == INST_SWAP_FULL;
        state = S_FAIL;
        return;
    }
    if (step == (int)info.steps - 1)
        entry_made = rc == 0;
    step++;
    if (step >= (int)info.steps)
        state = S_DONE;
}

static void try_password(void)
{
    pass[plen] = '\0';
    if (!plen) {
        ecopy(note, "an empty password", sizeof(note));
        return;
    }
    if (sys_auth(pass) != 0) {
        for (int i = 0; i < plen; i++)
            pass[i] = 0;
        plen = 0;
        ecopy(note, "wrong password", sizeof(note));
        return;
    }
    for (int i = 0; i < plen; i++)
        pass[i] = 0;
    plen = 0;
    note[0] = '\0';
    we_authed = 1;
    state = S_WORK;              /* carry on from the step that was refused */
}

void _start(void)
{
    int win = (int)win_create(W0, H0, "Installation");
    if (win < 0)
        sys_exit(1);
    ulocale_window_title(win, "Installation", "Instalacja");

    look(INST_ALONGSIDE, -1);
    draw(win);

    for (;;) {
        struct win_event ev;
        int again = 0;

        while (win_poll(win, &ev) == 1) {
            again = 1;
            if (ev.type == WEV_CLOSE) {
                /* Not in the middle of writing. A window that vanishes
                   halfway through leaves a file half on the disk, and
                   the two seconds the desktop waits are not enough to
                   finish - so we say we are staying and keep going. */
                if (state == S_WORK) {
                    win_keep(win);
                    continue;
                }
                if (we_authed)
                    sys_drop();
                sys_exit(0);
            }
            if (ev.type == WEV_SIZE) {
                cw = ev.x;
                ch = ev.y;
                continue;
            }
            if (ev.type == WEV_CLICK) {
                /* The disk line, when there is more than one disk to
                   choose between. Before the buttons, because it is
                   inside the text and a button is not. */
                if (state == S_LOOK && info.disks > 1 &&
                    ev.y >= rowy(DISK_ROW) && ev.y < rowy(DISK_ROW) + 8) {
                    look((int)info.mode,
                         (int)((info.disk + 1) % info.disks));
                    again = 1;
                    continue;
                }
                int b = in_button(ev.x, ev.y);
                if (!b)
                    continue;
                if (state == S_LOOK) {
                    /* The second button always means the other way of
                       doing it: from the ordinary plan it goes to the
                       whole disk, and from the whole disk back. */
                    if (info.mode == INST_WHOLE) {
                        if (b == 1)
                            look(INST_ALONGSIDE, (int)info.disk);
                        else
                            state = S_WORD;
                    } else if (b == 2) {
                        look(INST_WHOLE, (int)info.disk);
                    } else if (info.ok) {
                        state = S_WORD;
                    } else {
                        look(INST_ALONGSIDE, -1);
                    }
                    tlen = 0;
                    typed[0] = '\0';
                    note[0] = '\0';
                } else if (state == S_FAIL) {
                    look(INST_ALONGSIDE, -1);
                } else if (state == S_WORD) {
                    look((int)info.mode, (int)info.disk);           /* "Do not install" / "Back" */
                } else if (state == S_PASS) {
                    for (int i = 0; i < plen; i++)
                        pass[i] = 0;
                    plen = 0;
                    look(INST_ALONGSIDE, -1);
                } else if (state == S_DONE) {
                    /* Only a right we asked for is a right to give
                       back: somebody who was an admin before this
                       program started still is one after it. */
                    if (we_authed)
                        sys_drop();
                    sys_exit(0);
                }
                continue;
            }
            if (ev.type == WEV_KEY) {
                char c = (char)ev.val;
                if (state == S_WORD) {
                    if (c == '\n' || c == '\r') {
                        /* A different word for the way that destroys
                           things: YES is what one says to a question,
                           ERASE is what one says to this. */
                        const char *want = info.mode == INST_WHOLE
                                           ? "ERASE" : "YES";
                        int same = 1, i = 0;
                        typed[tlen] = '\0';
                        for (; want[i]; i++)
                            if (typed[i] != want[i])
                                same = 0;
                        if (typed[i])
                            same = 0;
                        if (same) {
                            note[0] = '\0';
                            state = S_WORK;
                        } else {
                            ecopy(note, info.mode == INST_WHOLE
                                        ? "that is not the word ERASE"
                                        : "that is not the word YES",
                                  sizeof(note));
                            tlen = 0;
                            typed[0] = '\0';
                        }
                    } else if (c == '\b') {
                        if (tlen)
                            typed[--tlen] = '\0';
                    } else if (c >= 0x20 && c < 0x7F &&
                               tlen < (int)sizeof(typed) - 1) {
                        typed[tlen++] = c;
                        typed[tlen] = '\0';
                    }
                } else if (state == S_PASS) {
                    if (c == '\n' || c == '\r')
                        try_password();
                    else if (c == '\b') {
                        if (plen)
                            pass[--plen] = 0;
                    } else if (c >= 0x20 && c < 0x7F &&
                               plen < (int)sizeof(pass) - 1) {
                        pass[plen++] = c;
                    }
                }
                continue;
            }
        }

        /* One step per turn of the loop, so that the bar moves and the
           name under it is the file actually being written */
        if (state == S_WORK) {
            draw(win);
            one_step();
            again = 1;
        }

        if (again)
            draw(win);
        sys_sleep(60);
    }
}
