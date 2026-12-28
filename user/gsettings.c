/* gsettings - the system's settings, a section at a time (ring 3)
 *
 * What was here before was the settings file drawn as a table: a row
 * per name, its value as text, a click to step a number and Enter to
 * write. Every setting was there and none of them was easy to find -
 * 'background 3' says nothing to a person who wants the green one.
 *
 * So the window is split the way settings are split everywhere else:
 * sections down the left, and on the right the one that is open, with
 * each setting shown as what it is. A choice out of a few is a row of
 * buttons with the current one lit; a colour is a swatch; something
 * on or off is a box to tick; text is a field. The figures the system
 * keeps about itself (the network, the memory, the version) are shown
 * in the same window, under About and Network, because that is where
 * people look for them.
 *
 * The program holds none of the values. It asks the kernel for them
 * (sys_cfg_get) every time it draws and writes a change the moment it
 * is made (sys_cfg_set), so the desktop follows at once and what is
 * shown is what the kernel has. Changing a setting needs admin: the
 * first change asks for the password, in the window, and the right is
 * given back as soon as that one change is written.
 */

#include "ugui.h"
#include "ulocale.h"
#include "pciinfo.h"
#include "ubt.h"
#include "uwifi.h"
#include "udevices.h"

/* Small enough to open in the cascade's third place on a 640x480
   screen, between the bar and the dock */
#define W0 500
#define H0 362

#define SIDE_W 150            /* the sections, down the left */
#define SIDE_Y0 44            /* the first section's top */
#define SIDE_H 21             /* fifteen of them have to fit in 362 */
#define ICON 16               /* a section's coloured square */
#define SIDE_TEXT_X 36        /* a section's name, right of its square */
#define PANE_X 170            /* the open section, right of them */
#define HEAD_BASE 32          /* its name, in bold */
#define PANE_Y0 52            /* the first setting's top */
#define ROW_H 54              /* a setting: its name, then its control */
#define CTRL_DY 22            /* the control, below the name */
#define CHIP_W 58             /* a button in a row of choices */
#define CHIP_H 24
#define CHIP_GAP 6
#define FIELD_W 200
#define SAVE_W 70
#define SW_W 38               /* a background, as a swatch */
#define SW_H 26
#define SW_GAP 7
#define DOT 16                /* a colour of the prompt */
#define DOT_GAP 4
#define SLIDER_W 220
#define INFO_H 24             /* a line of figures: a name and a value */
#define INFO_X 120            /* the value, right of the name */
#define NOTE_DY 14            /* the last line's baseline, from the bottom */
#define WIFI_HEAD_Y 130       /* Wi-Fi: Networks and Search, under the three
                                 lines of figures (PANE_Y0 + 3 * INFO_H + 6) */
#define WIFI_LIST_Y 164       /* ...the first network's row, on its card */
#define WIFI_ROW_H 24         /* ...and each one's height */
#define WV_WIFI_HEAD_Y 246    /* the same under Weave: below the figures'
                                 card (WV_PANE_Y0 + 3 * WV_INFO_H + 26) */
#define WV_WIFI_LIST_Y 286
#define WV_WIFI_ROW_H 40
#define WIFI_SHEET_W 340      /* joining one: the sheet in the window's middle */
#define WIFI_SHEET_H 240
#define WIFI_SHEET_FIELD_Y 98 /* ...its password field, from its top */
#define WIFI_SHEET_FIELD_H 32
#define WIFI_SHEET_SAY_Y 152  /* ...the line on how it goes */
#define WIFI_SHEET_BTN_W 96   /* ...and Cancel and Join at its foot */
#define WIFI_SHEET_BTN_H 30
#define WIFI_SHOW_W 52        /* Show, at the field's right end */
#define BT_ROW_H 18           /* Bluetooth: a device's row */
#define BT_RSSI_X 190         /* ...its signal, as heard in a search */
#define BT_PAIRED_X 256       /* ...where it says Paired or Connected,
                                 which must end inside the row */
#define BT_PICK_W 336         /* ...and its width, picked */
#define BT_ASK_H 40           /* Pair, or Yes and No, under the list */
#define BT_ASK_YES_X 110      /* Yes, after the number */
#define DEV_MAX 64            /* Devices: as many as are listed */
#define DEV_LIST_Y 108        /* the first device's row: under two lines
                                 of figures (pane_y0 + 2 * info_h + 8) */
#define DEV_ROW_H 20
#define DEV_STATE_W 120       /* its state, at the row's right end */
#define DEV_AMBER 0xFF9F0A    /* what needs a person: no driver, no firmware */
#define LOCK_WAY_W 84         /* Screen Lock: a way to unlock, as a chip */
#define LOCK_PIN_W 92         /* ...the PIN field */
#define LOCK_PW_W 140         /* ...and the password beside it */
#define PASS_W 300            /* the password panel */
#define PASS_H 96

/* Under Weave (docs/weave/canvas/Settings.dc.html, SettingsPro.dc.html):
   a larger window, the sections down a wider side with Find a setting
   over them, each section's name and its line, and its settings as rows
   on a card - the name at the left, what sets it at the right */
#define WV_W 1000
#define WV_H 660
#define WV_W1 860
#define WV_H1 600
#define WV_SIDE_W 260
#define WV_FIND_Y 14
#define WV_FIND_H 34
#define WV_SEC_Y0 58
#define WV_SEC_H 32
#define WV_SEC_GAP 2
#define WV_GROUP_GAP 12
#define WV_SEC_PX 13
#define WV_GLYPH 22
#define WV_CARD_X 296         /* the card, right of the side */
#define WV_CARD_PAD 16        /* its rows, inside it */
#define WV_RIGHT 36           /* the window's edge to the card's */
#define WV_HEAD_BASE 50       /* the section's name, 24 px */
#define WV_HEAD_PX 24
#define WV_SUB_BASE 72        /* the line under it, 13 px */
#define WV_PANE_Y0 112        /* the first row */
#define WV_INFO_H 36          /* a line of figures, as a row */
#define WV_LABEL_PX 13
#define WV_GROUP_PX 12        /* THEME, THREAD COLOUR */
#define WV_THEME_H 110        /* a theme's picture */
#define WV_DYE 34             /* a thread colour */

/* The clipboard's keys, Ctrl+Insert and Shift+Insert, as the kernel
   delivers them (kernel/include/keyboard.h) */
#define KEY_COPY  0x1A
#define KEY_PASTE 0x1B

/* In groups, the way a Mac lays them out: the radios and the network,
   sound, how the machine looks and locks, the pointer and the files,
   and the machine itself. Updates comes last because only the 64-bit
   system has it, so every other section is in the same place in both. */
#define SEC_WIFI    0
#define SEC_BT      1
#define SEC_NET     2
#define SEC_SOUND   3
#define SEC_GENERAL 4
#define SEC_LOOK    5
#define SEC_DESK    6
#define SEC_DISPLAY 7
#define SEC_LOCK    8
#define SEC_MOUSE   9
#define SEC_FILES   10
#define SEC_REGION  11
#define SEC_ABOUT   12
#define SEC_DEVICES 13
#define SEC_UPDATES 14
#define SEC_N       15

static const char *const sections[] = {
    "Wi-Fi", "Bluetooth", "Network", "Sound", "General", "Appearance",
    "Desktop & Dock", "Display", "Screen Lock", "Mouse", "Files", "Region",
    "About", "Devices", "Updates"
};
/* A line under the last of each group */
static int group_ends(int i)
{
    return i == SEC_NET || i == SEC_SOUND || i == SEC_LOCK ||
           i == SEC_REGION;
}
/* Each section's square, under the picture of it */
static const uint32_t section_colour[] = {
    0x0A84FF, 0x0A84FF, 0x0A84FF, 0xFF375F, 0x8E8E93, 0x3A3A3C, 0x5E5CE6,
    0x0A84FF, 0x3A3A3C, 0x8E8E93, 0x1E8CF0, 0x34A853, 0x8E8E93, 0x30B0C7,
    0xFF9500
};

static int win = -1;
static int cw = W0, ch = H0;

/* Where the open section is drawn: the classic layout's constants, or
   under Weave the design's (a wider sidebar, a heading and its line) */
static int pane_x = PANE_X, pane_y0 = PANE_Y0, pane_dy, info_h = INFO_H;

/* Weave's: a first pass draws nowhere and only learns where the rows
   are (wv_dry), so the card can be drawn under them before they are */
static int wv_dry;
static int wv_rows[48], wv_nrows;
static char wv_has_sub[48];      /* a row with a line of note under its name */
static int wv_row_h[48];
static int wv_row_now = -1;      /* the row a note may belong to */
static int wv_note_delta;        /* how far notes move to clear the card */
static int wv_top_y, wv_bot_y;
/* Find a setting: what is typed, whether it has the keys, and - while a
   section is tried against it - whether one of its rows matched */
static char wv_find[32];
static int wv_flen, wv_finding, wv_probe, wv_probe_hit;

/* A section's picture, white on its ICON-sized square at x, y - drawn
   with the window's own shapes, as the desktop draws the programs'.
   'bg' is the square's colour, for the holes. */
static void section_icon(int i, int x, int y, uint32_t bg)
{
    const uint32_t w = 0xFFFFFF;
    switch (i) {
    case SEC_WIFI:                      /* two arcs over a dot */
        ud_disc(win, x + 6, y + 10, 4, w);
        ud_clip(win, x + 1, y + 1, 14, 9);
        ud_ring(win, x + 4, y + 7, 8, 8, 4, w);
        ud_ring(win, x + 1, y + 4, 14, 14, 7, w);
        ud_ring(win, x + 2, y + 5, 12, 12, 6, w);
        ud_unclip(win);
        break;
    case SEC_BT:                        /* the rune */
        ud_line(win, x + 5, y + 5, x + 11, y + 10, 24, w);
        ud_line(win, x + 11, y + 10, x + 8, y + 13, 24, w);
        ud_line(win, x + 8, y + 13, x + 8, y + 2, 24, w);
        ud_line(win, x + 8, y + 2, x + 11, y + 5, 24, w);
        ud_line(win, x + 11, y + 5, x + 5, y + 10, 24, w);
        break;
    case SEC_NET:                       /* three machines, joined */
        ud_line(win, x + 8, y + 4, x + 4, y + 12, 20, w);
        ud_line(win, x + 8, y + 4, x + 12, y + 12, 20, w);
        ud_line(win, x + 4, y + 12, x + 12, y + 12, 20, w);
        ud_disc(win, x + 6, y + 2, 5, w);
        ud_disc(win, x + 2, y + 10, 5, w);
        ud_disc(win, x + 10, y + 10, 5, w);
        break;
    case SEC_SOUND:                     /* a loudspeaker, and its sound */
        ud_fill(win, x + 2, y + 6, 3, 4, w);
        for (int k = 0; k < 4; k++)
            ud_line(win, x + 5 + k, y + 6 - k, x + 5 + k, y + 9 + k, 16, w);
        ud_clip(win, x + 10, y + 1, 6, 14);
        ud_ring(win, x + 6, y + 5, 6, 6, 3, w);
        ud_ring(win, x + 4, y + 3, 10, 10, 5, w);
        ud_unclip(win);
        break;
    case SEC_GENERAL:                   /* a cogwheel */
        ud_line(win, x + 8, y + 2, x + 8, y + 14, 40, w);
        ud_line(win, x + 2, y + 8, x + 14, y + 8, 40, w);
        ud_line(win, x + 4, y + 4, x + 12, y + 12, 40, w);
        ud_line(win, x + 12, y + 4, x + 4, y + 12, 40, w);
        ud_disc(win, x + 3, y + 3, 11, w);
        ud_disc(win, x + 6, y + 6, 5, bg);
        break;
    case SEC_LOOK:                      /* light and dark, half and half */
        ud_ring(win, x + 2, y + 2, 12, 12, 6, w);
        ud_clip(win, x + 2, y + 2, 6, 12);
        ud_disc(win, x + 2, y + 2, 12, w);
        ud_unclip(win);
        break;
    case SEC_DESK:                      /* a screen with its dock */
        ud_round(win, x + 1, y + 2, 14, 12, 2, w);
        ud_round(win, x + 2, y + 3, 12, 10, 1, bg);
        ud_round(win, x + 4, y + 10, 8, 2, 1, w);
        break;
    case SEC_DISPLAY:                   /* a screen on its foot */
        ud_round(win, x + 1, y + 3, 14, 9, 2, w);
        ud_round(win, x + 2, y + 4, 12, 7, 1, bg);
        ud_fill(win, x + 7, y + 12, 2, 2, w);
        ud_fill(win, x + 4, y + 13, 8, 1, w);
        break;
    case SEC_LOCK:                      /* a padlock */
        ud_clip(win, x, y, 16, 8);
        ud_ring(win, x + 4, y + 2, 8, 12, 4, w);
        ud_ring(win, x + 5, y + 3, 6, 10, 3, w);
        ud_unclip(win);
        ud_round(win, x + 3, y + 7, 10, 7, 2, w);
        ud_disc(win, x + 7, y + 9, 2, bg);
        break;
    case SEC_MOUSE:                     /* a mouse, its button split */
        ud_ring(win, x + 4, y + 1, 8, 14, 4, w);
        ud_ring(win, x + 5, y + 2, 6, 12, 3, w);
        ud_line(win, x + 8, y + 2, x + 8, y + 6, 16, w);
        break;
    case SEC_FILES:                     /* a folder */
        ud_round(win, x + 2, y + 3, 6, 3, 1, w);
        ud_round(win, x + 2, y + 5, 12, 8, 1, w);
        break;
    case SEC_REGION:                    /* a globe */
        ud_ring(win, x + 2, y + 2, 12, 12, 6, w);
        ud_ring(win, x + 5, y + 2, 6, 12, 3, w);
        ud_line(win, x + 2, y + 8, x + 14, y + 8, 16, w);
        ud_line(win, x + 4, y + 5, x + 12, y + 5, 12, w);
        ud_line(win, x + 4, y + 11, x + 12, y + 11, 12, w);
        break;
    case SEC_ABOUT:                     /* information, in a ring */
        ud_ring(win, x + 1, y + 1, 14, 14, 7, w);
        ud_ring(win, x + 2, y + 2, 12, 12, 6, w);
        ud_disc(win, x + 7, y + 4, 2, w);
        ud_fill(win, x + 7, y + 7, 2, 5, w);
        break;
    case SEC_DEVICES:                   /* a chip on its pins */
        for (int k = 0; k < 3; k++) {
            ud_fill(win, x + 4 + 3 * k, y + 1, 2, 14, w);
            ud_fill(win, x + 1, y + 4 + 3 * k, 14, 2, w);
        }
        ud_round(win, x + 3, y + 3, 10, 10, 2, w);
        ud_round(win, x + 5, y + 5, 6, 6, 1, bg);
        break;
    default:                            /* Updates: down, into the tray */
        ud_line(win, x + 8, y + 2, x + 8, y + 10, 24, w);
        ud_line(win, x + 4, y + 7, x + 8, y + 11, 24, w);
        ud_line(win, x + 12, y + 7, x + 8, y + 11, 24, w);
        ud_line(win, x + 3, y + 13, x + 13, y + 13, 24, w);
        break;
    }
}
static int section = SEC_GENERAL;       /* where it opens */
static struct ud_look l;

/* --- the settings, as the kernel has them ---------------------------- */

/* Room for every setting there is: with sixteen, the seventeenth -
   the language - was never read, and Region showed no language chosen */
#define MAXCFG 32
static struct cfg_entry cfg[MAXCFG];
static int ncfg;

static int same(const char *a, const char *b)
{
    while (*a && *a == *b) {
        a++;
        b++;
    }
    return *a == *b;
}

static void copy(char *d, const char *s, int max)
{
    int i = 0;
    while (s[i] && i < max - 1) {
        d[i] = s[i];
        i++;
    }
    d[i] = 0;
}

static int len(const char *s)
{
    int n = 0;
    while (s[n])
        n++;
    return n;
}

static void load(void)
{
    ncfg = 0;
    while (ncfg < MAXCFG && sys_cfg_get((uint32_t)ncfg, &cfg[ncfg]) == 0)
        ncfg++;
}

static const char *setting(const char *name)
{
    for (int i = 0; i < ncfg; i++)
        if (same(cfg[i].name, name))
            return cfg[i].value;
    return "";
}

/* A number into text, appended where 'at' says; returns the new end */
static int put_num(char *out, int at, uint32_t v)
{
    char tmp[12];
    int n = 0;
    do {
        tmp[n++] = (char)('0' + v % 10);
        v /= 10;
    } while (v);
    while (n)
        out[at++] = tmp[--n];
    out[at] = 0;
    return at;
}

static int put_str(char *out, int at, const char *s)
{
    while (*s)
        out[at++] = *s++;
    out[at] = 0;
    return at;
}

static int put_ip(char *out, int at, uint32_t ip)
{
    for (int i = 3; i >= 0; i--) {
        at = put_num(out, at, (ip >> (8 * i)) & 0xFF);
        if (i)
            out[at++] = '.';
    }
    out[at] = 0;
    return at;
}

/* --- changing one ----------------------------------------------------- */

/* The password is asked for in the window; the change it is for waits
   here, copied, because the value may be a field that is still being
   typed into. */
static int asking;
static char pass[USER_PASSWORD_MAX + 1];
static int plen;
static char want_name[CFG_NAME_MAX], want_value[CFG_VAL_MAX];
/* 1 saved, 2 changed but there is no disk to keep it on, -1 refused
   (a wrong password), -2 refused (not a value it takes), 0 nothing */
static int said;

#define UPDATE_OUTPUT_MAX 2048
#define UPDATE_CHECK 0
#define UPDATE_INSTALL 1
#define UPDATE_ROLLBACK 2
static int update_allowed;
static int update_pid = -1;
static int update_fd = -1;
static int update_operation;
static int update_available;
static int update_auth_pending;
static char update_message[80] = "Check for signed releases from ThreadOS.";
static char update_output[UPDATE_OUTPUT_MAX];
static int update_output_len;

static int contains(const char *text, const char *part)
{
    if (!*part)
        return 1;
    for (; *text; text++) {
        int i = 0;
        while (part[i] && text[i] == part[i])
            i++;
        if (!part[i])
            return 1;
    }
    return 0;
}

static int starts_with(const char *text, const char *prefix)
{
    while (*prefix && *text == *prefix) {
        text++;
        prefix++;
    }
    return !*prefix;
}

static void update_start(int operation)
{
    int fd[2];
    if (update_pid >= 0)
        return;
    if (sys_pipe(fd) < 0) {
        copy(update_message, "Could not start the update process.",
             sizeof(update_message));
        update_available = 0;
        return;
    }

    int64_t pid = sys_fork();
    if (pid < 0) {
        sys_close(fd[0]);
        sys_close(fd[1]);
        copy(update_message, "Could not start the update process.",
             sizeof(update_message));
        update_available = 0;
        return;
    }
    if (pid == 0) {
        sys_close(fd[0]);
        if (sys_dup2(fd[1], 1) < 0 || sys_dup2(fd[1], 2) < 0)
            sys_exit(126);
        sys_close(fd[1]);
        if (operation == UPDATE_INSTALL) {
            char *const args[] = { "update", (char *)0 };
            sys_exec("update", args);
        } else if (operation == UPDATE_ROLLBACK) {
            char *const args[] = { "update", "rollback", (char *)0 };
            sys_exec("update", args);
        } else {
            char *const args[] = { "update", "check", (char *)0 };
            sys_exec("update", args);
        }
        sys_exit(127);
    }

    sys_close(fd[1]);
    update_fd = fd[0];
    update_pid = (int)pid;
    update_operation = operation;
    update_output_len = 0;
    update_output[0] = 0;
    update_available = 0;
    if (operation == UPDATE_INSTALL)
        copy(update_message, "Installing the signed update...",
             sizeof(update_message));
    else if (operation == UPDATE_ROLLBACK)
        copy(update_message, "Restoring the previous system...",
             sizeof(update_message));
    else
        copy(update_message, "Checking for signed updates...",
             sizeof(update_message));
}

static int update_poll(void)
{
    if (update_pid < 0)
        return 0;
    int code = 0;
    int rc = sys_trywait(update_pid, &code);
    if (rc == -3)
        return 0;
    if (rc != 0) {
        if (update_fd >= 0)
            sys_close(update_fd);
        update_fd = -1;
        update_pid = -1;
        update_operation = UPDATE_CHECK;
        copy(update_message, "Could not read the update process result.",
             sizeof(update_message));
        return 1;
    }

    int read_failed = 0;
    if (update_fd >= 0) {
        char chunk[256];
        for (;;) {
            int64_t n = sys_read(update_fd, chunk, sizeof(chunk));
            if (n < 0) {
                read_failed = 1;
                break;
            }
            if (!n)
                break;
            int room = UPDATE_OUTPUT_MAX - 1 - update_output_len;
            int take = n > room ? room : (int)n;
            for (int i = 0; i < take; i++)
                update_output[update_output_len++] = chunk[i];
            update_output[update_output_len] = 0;
            if (!room)
                break;
        }
        sys_close(update_fd);
    }
    update_fd = -1;
    update_pid = -1;

    if (read_failed) {
        copy(update_message, "Could not read the update process output.",
             sizeof(update_message));
    } else if (code == 0 && update_operation == UPDATE_INSTALL &&
        contains(update_output, "updated to release sequence")) {
        copy(update_message, "Installed. Restart to apply the update.",
             sizeof(update_message));
    } else if (code == 0 && update_operation == UPDATE_ROLLBACK &&
               contains(update_output, "the previous system was restored")) {
        copy(update_message, "Previous system restored. Restart to use it.",
             sizeof(update_message));
    } else if (code == 0 && contains(update_output, "a newer system is available")) {
        update_available = 1;
        copy(update_message, "A newer signed update is available.",
             sizeof(update_message));
    } else if (code == 0 && contains(update_output, "this system is up to date")) {
        copy(update_message, "This system is up to date.",
             sizeof(update_message));
    } else if (code == 0) {
        copy(update_message, "The update check completed.",
             sizeof(update_message));
    } else {
        const char *last = 0;
        for (int i = 0; i + 9 <= update_output_len; i++) {
            if (starts_with(update_output + i, "[update] "))
                last = update_output + i + 9;
        }
        if (last) {
            int n = 0;
            while (last[n] && last[n] != '\n' &&
                   n < (int)sizeof(update_message) - 1)
                n++;
            for (int i = 0; i < n; i++)
                update_message[i] = last[i];
            update_message[n] = 0;
        } else {
            copy(update_message, "The update failed. Try again later.",
                 sizeof(update_message));
        }
    }
    update_operation = UPDATE_CHECK;
    return 1;
}

static int outcome(int32_t rc, const char *name, const char *value)
{
    if (rc == 0)
        return 1;
    load();
    if (same(setting(name), value))
        return 2;
    return -2;
}

/* What became of a change, said on the serial port for the tests */
static void say_set(const char *name, const char *value)
{
    print("[settings] set ");
    print(name);
    print("=");
    print(value);
    print(said == 1 ? ": saved\n" : said == 2 ? ": until the machine stops\n"
                    : ": not changed\n");
}

static void apply(const char *name, const char *value)
{
    int32_t rc = sys_cfg_set(name, value);
    if (rc == -2) {               /* allowed for admin only: ask */
        copy(want_name, name, sizeof(want_name));
        copy(want_value, value, sizeof(want_value));
        asking = 1;
        plen = 0;
        said = 0;
        print("[settings] asks for the password\n");
        return;
    }
    said = outcome(rc, name, value);
    say_set(name, value);
    load();
}

static void try_password(void)
{
    int for_update = update_auth_pending;
    update_auth_pending = 0;
    pass[plen] = 0;
    asking = 0;
    if (!plen || sys_auth(pass) != 0) {
        said = plen ? -1 : 0;
    } else {
        if (for_update) {
            update_start(for_update);
        } else {
            said = outcome(sys_cfg_set(want_name, want_value), want_name,
                           want_value);
            say_set(want_name, want_value);
            sys_drop();
        }
    }
    for (int i = 0; i < plen; i++)
        pass[i] = 0;
    plen = 0;
    load();
}

/* --- the fields -------------------------------------------------------- */

#define F_NAME 0
#define F_RES  1
#define F_DNS  2
#define F_WALL 3
#define F_PIN  4                  /* the lock's: a new PIN */
#define F_LOCKPW 5                /* ...and one's own password, to change it */
#define F_WIFIPW 6                /* a network's password, to join it */
#define F_N    7
static const char *const field_setting[F_N] = {
    "name", "resolution", "dns", "wallpaper", (const char *)0, (const char *)0,
    (const char *)0
};
/* room for a WPA2 password (63) as well as a setting's value */
#define FIELD_MAX 64
static char fields[F_N][FIELD_MAX];
static int focus = -1;            /* the field that has the keys */

/* A field shows the setting until it is typed into */
static void fields_from_settings(void)
{
    for (int i = 0; i < F_N; i++)
        if (i != focus && field_setting[i])
            copy(fields[i], setting(field_setting[i]), CFG_VAL_MAX);
}

/* --- where a click lands --------------------------------------------- */

#define A_SECTION 1
#define A_SET     2               /* name = value */
#define A_FOCUS   3               /* a field */
#define A_SAVE    4               /* a field's Save */
#define A_VOLUME  5
#define A_BRIGHT  30
#define A_MUTE    6
#define A_BEEP    7
#define A_TOGGLE  8               /* name flips between 0 and 1 */
#define A_FIND    25              /* Weave: Find a setting takes the keys */
#define A_BT_SEARCH 12
#define A_WIFI_SEARCH 15
#define A_WIFI_PICK 17            /* a network in the list */
#define A_BT_PICK 20              /* a Bluetooth device in the list */
#define A_BT_PAIR 21
#define A_BT_YES 22               /* the numbers match */
#define A_BT_NO 23
#define A_BT_FORGET 24
#define A_WIFI_JOIN 18            /* ...joined, with the password typed */
#define A_WIFI_LEAVE 19
#define A_WIFI_CANCEL 26          /* ...the sheet put away */
#define A_WIFI_SHOW 27            /* ...its password in letters, or dots */
#define A_WIFI_FORGET 28          /* ...a saved one forgotten */
#define A_DEVICE 16               /* a device opened, or -1: the list */
#define A_UNLOCK_PICK 13          /* the way the lock opens, chosen */
#define A_UNLOCK_SAVE 14          /* ...and saved, with the password */
#define A_UPDATE_CHECK   9
#define A_UPDATE_INSTALL 10
#define A_UPDATE_ROLLBACK 11

struct hot {
    int x, y, w, h;
    int act, arg;
    const char *name, *value;
};

#define MAXHOT 64
static struct hot hots[MAXHOT];
static int nhot;

static void hot(int x, int y, int w, int h, int act, int arg,
                const char *name, const char *value)
{
    /* the first pass under Weave: how far down the section reaches */
    if (wv_dry && x >= pane_x - WV_CARD_PAD) {
        if (y < wv_top_y)
            wv_top_y = y;
        if (y + h > wv_bot_y)
            wv_bot_y = y + h;
    }
    if (nhot >= MAXHOT)
        return;
    struct hot *t = &hots[nhot++];
    t->x = x;
    t->y = y;
    t->w = w;
    t->h = h;
    t->act = act;
    t->arg = arg;
    t->name = name;
    t->value = value;
}

/* --- drawing pieces ---------------------------------------------------- */

static int weave(void);

static char wv_lower(char c)
{
    return c >= 'A' && c <= 'Z' ? (char)(c + 32) : c;
}

/* Under Weave, a row of the card: its top y, 'h' tall - remembered in
   the first pass (where the lines between rows go, how far the card
   reaches), and tried against Find a setting while a section is
   searched */
static void wv_row(int y, int h, const char *label)
{
    if (wv_probe && wv_flen && label) {
        for (int i = 0; label[i]; i++) {
            int k = 0;
            while (k < wv_flen && label[i + k] &&
                   wv_lower(label[i + k]) == wv_lower(wv_find[k]))
                k++;
            if (k == wv_flen)
                wv_probe_hit = 1;
        }
    }
    if (!wv_dry) {
        wv_row_now = -1;
        for (int i = 0; i < wv_nrows; i++)
            if (wv_rows[i] == y)
                wv_row_now = i;
        return;
    }
    wv_row_now = wv_nrows < 48 ? wv_nrows : -1;
    if (wv_nrows < 48) {
        wv_has_sub[wv_nrows] = 0;
        wv_row_h[wv_nrows] = h;
        wv_rows[wv_nrows++] = y;
    }
    if (y < wv_top_y)
        wv_top_y = y;
    if (y + h > wv_bot_y)
        wv_bot_y = y + h;
}

/* Where a control w wide stands: below its name, or under Weave at the
   card's right end, in the middle of its row */
static int ctrl_x(int w)
{
    return weave() ? cw - WV_RIGHT - WV_CARD_PAD - w : pane_x;
}

static int ctrl_y(int y)
{
    return weave() ? y - CTRL_DY + (ROW_H - CHIP_H) / 2 - 4 : y;
}

/* A setting's name, at the top of its row - under Weave, at the left of
   it, the control at the right */
static void row_name(int y, const char *text)
{
    if (weave()) {
        wv_row(y - 4, ROW_H, text);
        /* the name in the middle of the row - or above its note */
        int sub = wv_row_now >= 0 && wv_has_sub[wv_row_now];
        ud_text_l(win, pane_x, sub ? y - 4 + 22
                                   : ud_baseline(y - 4, ROW_H, WV_LABEL_PX),
                  text, l.text, UD_BOLD, WV_LABEL_PX);
        return;
    }
    ud_text_l(win, pane_x, ud_baseline(y, 18, UD_PX), text, l.text, UD_SANS,
              UD_PX);
}

/* Under Weave (ugui.h's ProtonUI v2) the controls are Weave's: a row of
   choices one strip of segments, the chosen one raised with the thread
   under it; a field's stitch; the boxes, the buttons and the sidebar's
   chosen row as the design draws them. Under the other styles nothing
   changes. */
static int weave(void)
{
    return pu_weave(&l);
}

/* The strip under a row of choices w wide at x, y (Weave only) */
static void strip(int x, int y, int w)
{
    if (!weave())
        return;
    struct pu_ink p;
    pu_ink_of(&l, &p);
    ud_round(win, x - 3, y - 3, w + 6, CHIP_H + 6, 9, p.field);
    ud_ring(win, x - 3, y - 3, w + 6, CHIP_H + 6, 9, p.raised_line);
}

/* A choice w wide: lit, or under Weave raised, when it is the one in
   force */
static void choice(int x, int y, int w, const char *text, int on)
{
    if (weave()) {
        struct pu_ink p;
        pu_ink_of(&l, &p);
        if (on) {
            ud_round(win, x, y, w, CHIP_H, 6, p.seg_on);
            ud_fill(win, x + 3, y + CHIP_H - 2, w - 6, 2, l.accent);
        }
        ud_text_mid_l(win, x, y, w, CHIP_H, text, on ? l.text : p.seg_ink,
                      on ? UD_BOLD : UD_SANS, UD_PX);
        return;
    }
    ud_round(win, x, y, w, CHIP_H, 8, on ? l.accent : l.row);
    ud_text_mid_l(win, x, y, w, CHIP_H, text, on ? l.on_accent : l.text,
                  UD_SANS, UD_PX);
}

/* One choice out of a few: lit when it is the one in force */
static void chip(int x, int y, const char *text, int on, const char *name,
                 const char *value)
{
    choice(x, y, CHIP_W, text, on);
    hot(x, y, CHIP_W, CHIP_H, A_SET, 0, name, value);
}

static void chips(int y, int n, const char *const *texts,
                  const char *const *values, const char *name)
{
    const char *now = setting(name);
    int w = n * CHIP_W + (n - 1) * CHIP_GAP, x = ctrl_x(w);
    y = ctrl_y(y);
    strip(x, y, w);
    for (int i = 0; i < n; i++)
        chip(x + i * (CHIP_W + CHIP_GAP), y, texts[i],
             same(now, values[i]), name, values[i]);
}

/* ...and one beside the main thing to do, quieter than it */
static void button2(int x, int y, int w, const char *text, int act, int arg)
{
    pu_draw_button(win, &l, x, y, w, CHIP_H, text, PU_SECONDARY, PU_TR);
    hot(x, y, w, CHIP_H, act, arg, (const char *)0, (const char *)0);
}

static void button(int x, int y, int w, const char *text, int act, int arg)
{
    if (weave())
        pu_draw_button(win, &l, x, y, w, CHIP_H, text, PU_PRIMARY, PU_TR);
    else {
        ud_round(win, x, y, w, CHIP_H, 8, l.accent);
        ud_text_mid_l(win, x, y, w, CHIP_H, text, l.on_accent, UD_SANS,
                      UD_PX);
    }
    hot(x, y, w, CHIP_H, act, arg, (const char *)0, (const char *)0);
}

/* A field's surface: its ring, or under Weave its stitch */
static void field_ground(int x, int y, int w, int f)
{
    if (weave()) {
        pu_draw_field_ground(win, &l, x, y, w, CHIP_H,
                             focus == f ? PU_FOCUS : 0);
        return;
    }
    ud_round(win, x, y, w, CHIP_H, 6, l.field);
    ud_ring(win, x, y, w, CHIP_H, 6, focus == f ? l.accent : l.line);
}

static void field(int y, int f)
{
    int x = ctrl_x(FIELD_W + 8 + SAVE_W);
    y = ctrl_y(y);
    field_ground(x, y, FIELD_W, f);
    int end = ud_text(win, x + (weave() ? 10 : 8),
                      ud_baseline(y, CHIP_H, UD_PX), fields[f],
                      l.text, UD_SANS, UD_PX);
    if (focus == f)
        ud_fill(win, end + 1, y + 5, 1, CHIP_H - 10, l.text);
    hot(x, y, FIELD_W, CHIP_H, A_FOCUS, f, (const char *)0, (const char *)0);
    button(x + FIELD_W + 8, y, SAVE_W, "Save", A_SAVE, f);
}

/* A box ticked or not, at x, by */
static void tick_box(int x, int by, int on)
{
    if (weave()) {
        pu_draw_check(win, &l, x, by, on, 0);
        return;
    }
    int b = 16;
    if (on) {
        ud_round(win, x, by, b, b, 4, l.accent);
        ud_line(win, x + 4, by + 8, x + 7, by + 11, 28, l.on_accent);
        ud_line(win, x + 7, by + 11, x + 12, by + 5, 28, l.on_accent);
    } else {
        ud_round(win, x, by, b, b, 4, l.field);
        ud_ring(win, x, by, b, b, 4, l.line);
    }
}

static void check_box(int y, const char *text, int on, const char *name)
{
    if (weave()) {
        /* a row: what it does, and a switch at the right */
        wv_row(y - 4, CHIP_H + 8, text);
        ud_text_l(win, pane_x, ud_baseline(y - 4, CHIP_H + 8, WV_LABEL_PX),
                  text, l.text, UD_SANS, WV_LABEL_PX);
        int sx = ctrl_x(PU_SWITCH_W);
        pu_draw_switch(win, &l, sx, y + (CHIP_H - PU_SWITCH_H) / 2, on, 0);
        hot(pane_x, y - 4, cw - WV_RIGHT - WV_CARD_PAD - pane_x, CHIP_H + 8,
            A_TOGGLE, 0, name, (const char *)0);
        return;
    }
    int b = 16, by = y + (CHIP_H - b) / 2;
    tick_box(pane_x, by, on);
    int end = ud_text_l(win, pane_x + b + 8,
                        ud_baseline(y, CHIP_H, UD_PX), text, l.text, UD_SANS,
                        UD_PX);
    hot(pane_x, y, end - pane_x, CHIP_H, A_TOGGLE, 0, name, (const char *)0);
}

static void note(int y, const char *text)
{
    if (weave()) {
        /* a note inside its row's band is that row's line under its name,
           as the design has one */
        int r = wv_row_now;
        if (r >= 0 && r < wv_nrows && wv_row_h[r] == ROW_H &&
            y > wv_rows[r] && y < wv_rows[r] + ROW_H - 8) {
            if (wv_dry)
                wv_has_sub[r] = 1;
            else
                ud_text_l(win, pane_x, wv_rows[r] + 40, text, l.dim, UD_SANS,
                          12);
            return;
        }
        /* any other note stands under the card, not on its edge */
        if (!wv_dry && wv_bot_y > wv_top_y && y > wv_top_y) {
            if (y + wv_note_delta < wv_bot_y + 14)
                wv_note_delta = wv_bot_y + 14 - y;
            y += wv_note_delta;
        }
        ud_text_l(win, pane_x, ud_baseline(y, 16, 12), text, l.dim, UD_SANS,
                  12);
        return;
    }
    ud_text_l(win, pane_x, ud_baseline(y, 16, 11), text, l.dim, UD_SANS, 11);
}

/* A line of figures: what it is, and its value */
static void info(int i, const char *name, const char *value)
{
    int y = pane_y0 + i * info_h;
    if (weave()) {
        wv_row(y, info_h, name);
        int base = ud_baseline(y, info_h, WV_LABEL_PX);
        ud_text_l(win, pane_x, base, name, l.text, UD_SANS, WV_LABEL_PX);
        ud_text_right(win, cw - WV_RIGHT - WV_CARD_PAD, base, value, l.dim,
                      UD_SANS, WV_LABEL_PX);
        return;
    }
    int base = ud_baseline(y, info_h, UD_PX);
    ud_text_l(win, pane_x, base, name, l.dim, UD_SANS, UD_PX);
    ud_text(win, pane_x + INFO_X, base, value, l.text, UD_SANS, UD_PX);
}

/* ...and one whose value is a word of ours, to be translated, rather
   than a figure or a name the machine gave */
static void info_l(int i, const char *name, const char *value)
{
    int y = pane_y0 + i * info_h;
    if (weave()) {
        wv_row(y, info_h, name);
        int base = ud_baseline(y, info_h, WV_LABEL_PX);
        ud_text_l(win, pane_x, base, name, l.text, UD_SANS, WV_LABEL_PX);
        ud_text_right_l(win, cw - WV_RIGHT - WV_CARD_PAD, base, value, l.dim,
                        UD_SANS, WV_LABEL_PX);
        return;
    }
    int base = ud_baseline(y, info_h, UD_PX);
    ud_text_l(win, pane_x, base, name, l.dim, UD_SANS, UD_PX);
    ud_text_l(win, pane_x + INFO_X, base, value, l.text, UD_SANS, UD_PX);
}

/* --- the sections ------------------------------------------------------ */

/* The prompt's sixteen colours, the VGA text palette the shell uses */
static const uint32_t vga[16] = {
    0x000000, 0x0000AA, 0x00AA00, 0x00AAAA, 0xAA0000, 0xAA00AA, 0xAA5500,
    0xAAAAAA, 0x555555, 0x5555FF, 0x55FF55, 0x55FFFF, 0xFF5555, 0xFF55FF,
    0xFFFF55, 0xFFFFFF
};
static const char *const numbers[16] = {
    "0", "1", "2", "3", "4", "5", "6", "7", "8", "9", "10", "11", "12",
    "13", "14", "15"
};

static void draw_general(void)
{
    static const char *const motions[3] = { "Still", "Quick", "Slow" };
    static const char *const motion_values[3] = { "0", "1", "3" };

    int y = pane_y0;
    row_name(y, "Computer name");
    field(y + CTRL_DY, F_NAME);

    y += ROW_H;
    row_name(y, "Windows opening and closing");
    chips(y + CTRL_DY, 3, motions, motion_values, "motion");

    y += ROW_H;
    row_name(y, "Colour of the shell prompt");
    const char *now = setting("color");
    int dots_x = ctrl_x(16 * (DOT + DOT_GAP) - DOT_GAP);
    for (int i = 0; i < 16; i++) {
        int x = dots_x + i * (DOT + DOT_GAP), dy = ctrl_y(y + CTRL_DY) + 3;
        if (same(now, numbers[i]))
            ud_round(win, x - 3, dy - 3, DOT + 6, DOT + 6, 7, l.accent);
        ud_round(win, x, dy, DOT, DOT, 5, vga[i]);
        ud_ring(win, x, dy, DOT, DOT, 5, l.line);
        hot(x, dy, DOT, DOT, A_SET, 0, "color", numbers[i]);
    }
}

/* The backgrounds as the desktop draws them - the kernel's own pixels,
   only smaller. Drawn again when the theme changes, since the aurora
   is not the same in the two. */
#define BG_N 7
static uint32_t sw_px[BG_N][SW_W * SW_H];
static int sw_dark = -1;

static void blit(int x, int y, int w, int h, const uint32_t *px)
{
    int rows = 1024 / w;
    for (int j = 0; j < h; j += rows) {
        int n = h - j < rows ? h - j : rows;
        win_blit32(win, x, y + j, w, n, px + j * w);
    }
}

static void draw_look(void)
{
    static const char *const themes[2] = { "Dark", "Light" };
    static const char *const theme_values[2] = { "dark", "light" };
    static const char *const docks[3] = { "Small", "Medium", "Large" };
    static const char *const dock_values[3] = { "0", "1", "2" };

    int y = pane_y0;
    row_name(y, "Theme");
    chips(y + CTRL_DY, 2, themes, theme_values, "theme");

    y += ROW_H;
    row_name(y, "Background");
    if (sw_dark != (int)l.dark) {
        for (int i = 0; i < BG_N; i++)
            sys_bg_preview((uint32_t)i, l.dark, SW_W, SW_H, sw_px[i]);
        sw_dark = (int)l.dark;
    }
    const char *now = setting("background");
    for (int i = 0; i < BG_N; i++) {
        int x = pane_x + i * (SW_W + SW_GAP), sy = y + CTRL_DY;
        blit(x, sy, SW_W, SW_H, sw_px[i]);
        for (int k = 0; k < 3; k++)
            ud_ring(win, x - k, sy - k, SW_W + 2 * k, SW_H + 2 * k, 6 + k,
                    l.bg);
        if (same(now, numbers[i]))
            ud_ring(win, x - 2, sy - 2, SW_W + 4, SW_H + 4, 8, l.accent);
        hot(x, sy, SW_W, SW_H, A_SET, 0, "background", numbers[i]);
    }

    y += ROW_H;
    row_name(y, "Size of the dock");
    chips(y + CTRL_DY, 3, docks, dock_values, "dock");

    y += ROW_H;
    row_name(y, "Wallpaper file");
    field(y + CTRL_DY, F_WALL);

    note(y + ROW_H, "Paint's Wall button applies a drawing as wallpaper.");
    note(y + ROW_H + 14, "Wallpaper files are read from the system root.");
}

/* Where the dock stands, whether it magnifies, whether the bar stays -
   the way a Mac's "Desktop & Dock" has them */
static void draw_desk(void)
{
    static const char *const sides[3] = { "Left", "Bottom", "Right" };
    static const char *const side_values[3] = { "left", "bottom", "right" };
    static const char *const styles[3] = { "macOS", "Windows", "Weave" };
    static const char *const style_values[3] = { "mac", "windows", "weave" };
    int y = pane_y0;
    /* The whole desktop's way: a bar at the top and a dock, a taskbar
       along the bottom with Start, or ThreadOS's own - cloth and a
       thread, the loom along the bottom (docs/WEAVE.md) */
    row_name(y, "Interface style");
    const char *style = setting("layout");
    if (!style[0])
        style = "weave";
    int sx0 = ctrl_x(3 * LOCK_WAY_W + 2 * CHIP_GAP), sy0 = ctrl_y(y + CTRL_DY);
    strip(sx0, sy0, 3 * LOCK_WAY_W + 2 * CHIP_GAP);
    for (int i = 0; i < 3; i++) {
        int x = sx0 + i * (LOCK_WAY_W + CHIP_GAP);
        int on = same(style, style_values[i]);
        choice(x, sy0, LOCK_WAY_W, styles[i], on);
        hot(x, sy0, LOCK_WAY_W, CHIP_H, A_SET, 0, "layout",
            style_values[i]);
    }
    y += ROW_H;
    if (same(style, "weave")) {
        note(y, "In the Weave style the loom stands at the bottom:");
        note(y + 14, "the programs on their thread, the desktops as knots.");
        return;
    }
    if (same(style, "windows")) {
        /* The rest is the dock's, and the taskbar is not a dock: it
           stays at the bottom, the same size, and does not hide */
        note(y, "In the Windows style the taskbar stands at the bottom.");
        note(y + 14, "The dock's settings are for the macOS style.");
        return;
    }
    row_name(y, "Position on screen");
    const char *now = setting("dockpos");
    if (!now[0])
        now = "bottom";
    int px0 = ctrl_x(3 * CHIP_W + 2 * CHIP_GAP), py0 = ctrl_y(y + CTRL_DY);
    strip(px0, py0, 3 * CHIP_W + 2 * CHIP_GAP);
    for (int i = 0; i < 3; i++)
        chip(px0 + i * (CHIP_W + CHIP_GAP), py0, sides[i],
             same(now, side_values[i]), "dockpos", side_values[i]);
    y += ROW_H;
    check_box(y, "Hide the dock until the pointer reaches it",
              same(setting("dockhide"), "1"), "dockhide");
    y += CHIP_H + 8;
    check_box(y, "Magnify the icons under the pointer",
              same(setting("dockmag"), "1"), "dockmag");
    y += CHIP_H + 8;
    check_box(y, "Hide the menu bar when it is not used",
              same(setting("barhide"), "1"), "barhide");
    y += CHIP_H + 16;
    note(y, "The size of the dock is in Appearance.");
    note(y + 14, "With the bar hidden, the pointer at the top brings it.");
}

/* A knob on its track, its number after it; dim: it does nothing now */
static void slider(int y, int value, int dim, int action)
{
    int sy = ctrl_y(y + CTRL_DY), knob = 18;
    int vx = weave() ? ctrl_x(SLIDER_W + 48) : pane_x;
    int fill = value * (SLIDER_W - knob) / 100;
    if (weave()) {
        /* the thread spun as far as the value, the knot on it */
        struct pu_ink p;
        pu_ink_of(&l, &p);
        uint32_t c = dim ? l.dim : l.accent;
        int cy = sy + CHIP_H / 2;
        ud_stitch(win, vx, cy - 1, SLIDER_W, 0, p.stitch);
        if (fill > 0)
            ud_round(win, vx, cy - 2, fill + knob / 2, 4, 2, c);
        ud_disc(win, vx + fill, cy - knob / 2, knob, c);
        ud_disc(win, vx + fill + 4, cy - knob / 2 + 4, knob - 8,
                0xFFFFFF);
    } else {
        ud_round(win, pane_x, sy + CHIP_H / 2 - 3, SLIDER_W, 6, 3, l.row);
        if (fill > 0)
            ud_round(win, pane_x, sy + CHIP_H / 2 - 3, fill + knob / 2, 6, 3,
                     dim ? l.dim : l.accent);
        ud_disc(win, pane_x + fill, sy + (CHIP_H - knob) / 2, knob,
                l.dark ? 0xEDEDF0 : 0xFFFFFF);
        ud_op(win, UD_OP_RING, pane_x + fill, sy + (CHIP_H - knob) / 2, knob,
              knob, knob / 2, l.line, 0, 0, 0, (const char *)0);
    }
    hot(vx, sy, SLIDER_W, CHIP_H, action, 0, (const char *)0,
        (const char *)0);
    char pc[8];
    put_str(pc, put_num(pc, 0, (uint32_t)value), "%");
    ud_text(win, vx + SLIDER_W + 12, ud_baseline(sy, CHIP_H, UD_PX), pc,
            l.text, UD_SANS, UD_PX);
}

static int bright;                /* as drawn; -1 = no light of ours */

static void draw_display(void)
{
    static const char *const scales[5] = { "Auto", "100%", "125%", "150%",
                                           "200%" };
    static const char *const scale_values[5] = { "0", "100", "125", "150",
                                                 "200" };
    int y = pane_y0;
    bright = sys_backlight(-1);
    if (bright >= 0) {            /* a laptop; a monitor has a knob */
        row_name(y, "Brightness");
        slider(y, bright, 0, A_BRIGHT);
        y += ROW_H;
    }
    row_name(y, "Scale");
    chips(y + CTRL_DY, 5, scales, scale_values, "scale");

    y += ROW_H;
    row_name(y, "Resolution");
    field(y + CTRL_DY, F_RES);

    y += ROW_H;
    note(y, "Auto lets the panel decide from its pixels per inch.");
    note(y + 14, "'native' is the panel's own mode; or one like 1280x800.");
}

static struct snd_info snd;

static void draw_sound(void)
{
    sys_snd_get(&snd);
    int y = pane_y0;
    if (!snd.present) {
        row_name(y, "No sound card was found in this machine.");
        note(y + 22, "The volume is kept for when there is one.");
        y += ROW_H;
    }
    row_name(y, "Volume");
    slider(y, (int)snd.volume, (int)snd.muted, A_VOLUME);

    y += ROW_H;
    if (weave()) {
        /* Mute, as a row with its switch */
        wv_row(y - 4, CHIP_H + 8, "Mute");
        ud_text_l(win, pane_x, ud_baseline(y - 4, CHIP_H + 8, WV_LABEL_PX),
                  "Mute", l.text, UD_SANS, WV_LABEL_PX);
        pu_draw_switch(win, &l, ctrl_x(PU_SWITCH_W),
                       y + (CHIP_H - PU_SWITCH_H) / 2, (int)snd.muted, 0);
        hot(pane_x, y - 4, cw - WV_RIGHT - WV_CARD_PAD - pane_x, CHIP_H + 8,
            A_MUTE, 0, (const char *)0, (const char *)0);
        y += ROW_H - 16;
        button(pane_x, y + 8, 110, "Play a tone", A_BEEP, 0);
        return;
    }
    int b = 16, by = y + (CHIP_H - b) / 2;
    tick_box(pane_x, by, (int)snd.muted);
    int end = ud_text_l(win, pane_x + b + 8,
                        ud_baseline(y, CHIP_H, UD_PX), "Mute", l.text,
                        UD_SANS, UD_PX);
    hot(pane_x, y, end - pane_x, CHIP_H, A_MUTE, 0, (const char *)0,
        (const char *)0);

    y += ROW_H - 16;
    button(pane_x, y, 110, "Play a tone", A_BEEP, 0);
}

static void draw_network(void)
{
    struct netinfo ni;
    char t[24];
    if (netinfo(&ni) != 0 || !ni.ip) {
        info(0, "Address", "none yet (DHCP has not answered)");
    } else {
        put_ip(t, 0, ni.ip);
        info(0, "Address", t);
        put_ip(t, 0, ni.mask);
        info(1, "Mask", t);
        put_ip(t, 0, ni.gw);
        info(2, "Gateway", t);
        put_ip(t, 0, ni.dns);
        info(3, "Name server", t);
    }
    int y = pane_y0 + 4 * info_h + 14;
    row_name(y, "Name server to use instead");
    field(y + CTRL_DY, F_DNS);
    note(y + CTRL_DY + CHIP_H + 4, "0.0.0.0 uses the one DHCP gives");
}

static void draw_files(void)
{
    int y = pane_y0;
    /* under Weave the box is a row of its own, its switch at the right */
    if (!weave())
        row_name(y, "In the file manager");
    else
        y -= CTRL_DY - 4;
    check_box(y + CTRL_DY, "Show system files (swap.sys, system.cfg, ...)",
              same(setting("hidden"), "1"), "hidden");
    note(y + CTRL_DY + CHIP_H + 4,
         "and names starting with a dot. They are hidden so that");
    note(y + CTRL_DY + CHIP_H + 18, "nobody throws them away by accident.");
}

static void draw_about(void)
{
    char t[48];
    int i = 0;
    struct sysinfo64 si;
    sys_sysinfo(&si);

    info(i++, "System", "ThreadOS");
    info(i++, "Kernel", "64-bit, long mode");
    /* The release number travels in the initrd (the update program
       reads it from there too) */
    char v[16];
    int64_t n = sys_initrd_read("version", v, sizeof(v) - 1);
    if (n > 0) {
        v[n] = 0;
        for (int k = 0; v[k]; k++)
            if (v[k] == '\n')
                v[k] = 0;
        info(i++, "Version", v);
    }
    put_str(t, put_num(t, 0, si.ram_kib), " KiB");
    info(i++, "Memory", t);
    put_str(t, put_num(t, 0, si.used_kib), " KiB");
    info(i++, "In use", t);
    uint32_t s = si.uptime_s;
    int at = 0;
    if (s >= 3600)
        at = put_str(t, put_num(t, 0, s / 3600), " h ");
    put_str(t, put_num(t, at, (s / 60) % 60), " min");
    info(i++, "Running for", t);
    /* Level 0 is admin (kernel/include/user.h) */
    info(i++, "Signed in as", sys_level() == 0 ? "admin" : "user");
    /* Most of the programs are linked with other people's libraries,
       and their licences (the LGPL's among them) ask that whoever
       receives the system is told so. The texts are in LICENSES.txt,
       in the initrd and at the root of the disc; its first line counts
       the components (scripts/mknotices.py), so only that is read. */
    static const char lead[] = "ThreadOS contains ";
    char lic[64];
    int64_t got = sys_initrd_read("LICENSES.txt", lic, sizeof(lic) - 1);
    if (got > (int64_t)sizeof(lead)) {
        lic[got] = 0;
        int k = 0;
        while (lead[k] && lic[k] == lead[k])
            k++;
        uint32_t parts = 0;
        while (!lead[k] && lic[k] >= '0' && lic[k] <= '9')
            parts = parts * 10 + (uint32_t)(lic[k++] - '0');
        if (parts) {
            put_str(t, put_num(t, 0, parts), " in LICENSES.txt");
            info(i++, "Licences", t);
        }
    }
}

static void draw_region(void)
{
    static const char *const dates[] = { "D/M/Y", "M/D/Y", "ISO" };
    static const char *const date_values[] = { "dmy", "mdy", "iso" };
    static const char *const times[] = { "24-hour", "12-hour" };
    static const char *const time_values[] = { "24h", "12h" };
    static const char *const numbers[] = { "1,234.5", "1 234,5" };
    static const char *const number_values[] = { "dot", "comma" };
    static const char *const languages[] = { "English", "Polski" };
    static const char *const language_values[] = { "en", "pl" };
    int y = pane_y0;

    row_name(y, "Date order");
    chips(y + CTRL_DY, 3, dates, date_values, "datefmt");
    y += ROW_H;
    row_name(y, "Time");
    chips(y + CTRL_DY, 2, times, time_values, "timefmt");
    y += ROW_H;
    row_name(y, "Numbers");
    chips(y + CTRL_DY, 2, numbers, number_values, "numfmt");
    y += ROW_H;
    row_name(y, "Language");
    chips(y + CTRL_DY, 2, languages, language_values, "language");
    note(y + ROW_H, "Clock, calculator and file sizes follow these formats.");
}

/* What wireless cards are called, for the ones a laptop of the last
   ten years is likely to have. Anything else is shown by its numbers. */
static const struct { uint16_t vendor, device; const char *name; } wifi_names[] = {
    { 0x8086, 0x08B1, "Intel Wireless 7260" },
    { 0x8086, 0x08B2, "Intel Wireless 7260" },
    { 0x8086, 0x08B3, "Intel Wireless 3160" },
    { 0x8086, 0x08B4, "Intel Wireless 3160" },
    { 0x8086, 0x095A, "Intel Wireless 7265" },
    { 0x8086, 0x095B, "Intel Wireless 7265" },
    { 0x8086, 0x3165, "Intel Wireless 3165" },
    { 0x8086, 0x24F3, "Intel Wireless 8260" },
    { 0x8086, 0x24FD, "Intel Wireless 8265" },
    { 0x8086, 0x2526, "Intel Wireless-AC 9260" },
    { 0x8086, 0x2723, "Intel Wi-Fi 6 AX200" },
    { 0x8086, 0x2725, "Intel Wi-Fi 6E AX210" },
    { 0x10EC, 0xB822, "Realtek RTL8822BE" },
    { 0x10EC, 0xC821, "Realtek RTL8821CE" },
    { 0x10EC, 0x8179, "Realtek RTL8188EE" },
    { 0x168C, 0x003E, "Qualcomm Atheros QCA6174" },
    { 0x168C, 0x0042, "Qualcomm Atheros QCA9377" },
    { 0x14E4, 0x43A0, "Broadcom BCM4360" },
    { 0x14E4, 0x43B1, "Broadcom BCM4352" },
};

static void put_hex4(char *out, int at, uint32_t v)
{
    for (int i = 0; i < 4; i++)
        out[at + i] = "0123456789abcdef"[(v >> (12 - 4 * i)) & 0xF];
    out[at + 4] = 0;
}

static struct wifi_info wfi;
/* The network being joined, as the sheet over the page asks for it: by
   its name rather than its place in the list, which the next scan may
   reorder under the sheet */
static int wifi_sheet;              /* the sheet is up */
static char wifi_ssid[33];
static int wifi_sec, wifi_rssi, wifi_hidden;
static int wifi_saved;              /* joined before: its key is kept */
static int wifi_sent;               /* Join pressed, the driver not done */
static int wifi_short;              /* Join pressed with too short a password */
static int wifi_show;               /* the password shown in letters */
static char wifi_said[160];         /* why the last Join did not join */
static int wifi_top;                /* the first network shown: the wheel */

static void wifi_forget_password(void)
{
    for (int i = 0; i < FIELD_MAX; i++)
        fields[F_WIFIPW][i] = 0;
}

static int wifi_secured(void)
{
    return !wifi_hidden && wifi_sec != WIFI_SEC_OPEN;
}

/* Network i of the list, asked about: the sheet comes up over the page */
static void wifi_open(int i)
{
    if (i < 0 || i >= WIFI_INFO_NETS)
        return;
    const struct wifi_net *w = &wfi.net[i];
    copy(wifi_ssid, w->ssid, sizeof(wifi_ssid));
    wifi_hidden = !w->ssid[0];
    wifi_sec = w->security & 3;
    wifi_rssi = w->rssi;
    wifi_saved = w->saved;
    wifi_sheet = 1;
    wifi_sent = wifi_short = wifi_show = 0;
    wifi_said[0] = 0;
    wifi_forget_password();
    focus = wifi_secured() ? F_WIFIPW : -1;
    print("[settings] wifi sheet ");
    print(wifi_hidden ? "(hidden)" : wifi_ssid);
    print("\n");
}

/* A saved network forgotten: its key gone from the disk, and the
   network left when it is the one joined */
static void wifi_forget(void)
{
    if (!wifi_sheet || !wifi_saved || wifi_sent)
        return;
    struct wifi_join j;
    for (int i = 0; i < (int)sizeof(j); i++)
        ((char *)&j)[i] = 0;
    copy(j.ssid, wifi_ssid, sizeof(j.ssid));
    int r = sys_wifi_forget(&j);
    print(r == 0 ? "[settings] wifi forgot " : "[settings] wifi not saved: ");
    print(wifi_ssid);
    print("\n");
    wifi_sheet = 0;
    wifi_forget_password();
    focus = -1;
}

static void wifi_close(void)
{
    wifi_sheet = 0;
    wifi_sent = 0;
    wifi_forget_password();
    focus = -1;
}

/* Join, with the password typed; the driver does it in its own time,
   and the sheet stays up to say how it went */
static void wifi_join(void)
{
    if (!wifi_sheet || wifi_hidden || wifi_sent)
        return;
    int n = len(fields[F_WIFIPW]);
    /* WPA's passphrase is 8 to 63 characters (802.11i, H.4): anything
       else cannot be right, and the driver need not be asked - but a
       saved network needs none typed: the driver has its key */
    if (wifi_sec >= WIFI_SEC_WPA && (n < 8 || n > 63) &&
        !(wifi_saved && n == 0)) {
        wifi_short = 1;
        wifi_said[0] = 0;
        return;
    }
    struct wifi_join j;
    copy(j.ssid, wifi_ssid, sizeof(j.ssid));
    copy(j.password, wifi_secured() ? fields[F_WIFIPW] : "",
         sizeof(j.password));
    sys_wifi_join(&j);
    for (int i = 0; i < (int)sizeof(j.password); i++)
        j.password[i] = 0;
    wifi_forget_password();
    wifi_sent = 1;
    wifi_short = 0;
    wifi_said[0] = 0;
    focus = -1;
}

/* While the sheet is up the keys are its own: the password, Enter to
   join, Escape - always the safe answer - to give up */
static void wifi_key(char c)
{
    char *f = fields[F_WIFIPW];
    int n = len(f);
    if (c == 27) {
        wifi_close();
    } else if (c == '\n' || c == '\r') {
        wifi_join();
    } else if (!wifi_secured() || wifi_sent) {
        return;
    } else if (c == '\b') {
        if (n > 0)
            f[n - 1] = 0;
        wifi_short = 0;
    } else if (c >= 0x20 && c < 0x7F && n < FIELD_MAX - 1) {
        f[n] = c;
        f[n + 1] = 0;
        wifi_short = 0;
        focus = F_WIFIPW;
    }
}

/* How strong, in four bars: the steps phones use, near enough */
static int wifi_lit(int rssi)
{
    return rssi >= -55 ? 4 : rssi >= -65 ? 3 : rssi >= -75 ? 2 : 1;
}

static void wifi_bars_in(int x, int y, int rssi, uint32_t on, uint32_t off)
{
    int lit = wifi_lit(rssi);
    for (int i = 0; i < 4; i++) {
        int h = 4 + 3 * i;
        ud_round(win, x + 5 * i, y + 15 - h, 3, h, 1, i < lit ? on : off);
    }
}

static void wifi_bars(int x, int y, int rssi)
{
    wifi_bars_in(x, y, rssi, l.text, l.line);
}

static const char *wifi_signal(int rssi)
{
    static const char *const words[4] = { "weak signal", "fair signal",
                                          "good signal", "strong signal" };
    return words[wifi_lit(rssi) - 1];
}

/* s cut to w pixels, with an ellipsis where it was cut */
static void wifi_fit(char *out, int max, const char *s, int font, int px,
                     int w)
{
    copy(out, s, max);
    int n = len(out);
    if (ud_width(out, font, px) <= w)
        return;
    while (n > 0) {
        n--;
        while (n > 0 && (out[n] & 0xC0) == 0x80)
            n--;                    /* not inside a UTF-8 letter */
        if (n + 4 > max)
            continue;
        out[n] = '.';
        out[n + 1] = '.';
        out[n + 2] = '.';
        out[n + 3] = 0;
        if (ud_width(out, font, px) <= w)
            return;
    }
}

/* The card a list stands on: Weave's, or the classic look's well */
static void wifi_card(int x, int y, int w, int h)
{
    if (weave()) {
        uint32_t card = l.dark ? 0x1F2229 : PU_L_CARD;
        uint32_t line = l.dark ? 0x2E323D : PU_L_CARD_LINE;
        ud_round(win, x, y, w, h, 12, line);
        ud_round(win, x + 1, y + 1, w - 2, h - 2, 11, card);
        return;
    }
    ud_round(win, x, y, w, h, 8, l.field);
    ud_ring(win, x, y, w, h, 8, l.line);
}

/* The Status line: whom the card is joined to, with Leave at the right
   end - its own row, so nothing else is written over it */
static void wifi_status(int i)
{
    int y = pane_y0 + i * info_h, wv = weave();
    int px = wv ? WV_LABEL_PX : UD_PX;
    int base = ud_baseline(y, info_h, px);
    if (wv)
        wv_row(y, info_h, "Status");
    ud_text_l(win, pane_x, base, "Status", wv ? l.text : l.dim, UD_SANS, px);
    int right = wv ? cw - WV_RIGHT - WV_CARD_PAD : cw - 12;
    const char *word, *name = (const char *)0;
    uint32_t knot = 0;
    if (wfi.link == WIFI_LINK_UP) {
        word = "Connected to";
        name = wfi.joined;
        knot = l.good;
    } else if (wfi.link != WIFI_LINK_DOWN) {
        word = "Joining";
        name = wfi.joined;
        knot = DEV_AMBER;
    } else if (!wfi.present) {
        word = "recorded networks ('wifi test')";
    } else if (wfi.ready) {
        word = "Not connected";
    } else {
        word = wfi.state;           /* the driver's own word for it */
    }
    if (wfi.link == WIFI_LINK_UP) {
        int bw = wv ? 80 : 60;
        right -= bw;
        button2(right, y + (info_h - CHIP_H) / 2, bw, "Leave", A_WIFI_LEAVE,
                0);
        right -= 12;
    }
    /* the words, then the name cut to what room is left */
    int x = wv ? 0 : pane_x + INFO_X;
    int ww = ud_width_l(word, UD_SANS, px);
    char fit[40];
    fit[0] = 0;
    if (name) {
        int room = right - (wv ? pane_x + 120 : x) - ww - 6 - (knot ? 14 : 0);
        wifi_fit(fit, sizeof(fit), name, UD_BOLD, px, room > 30 ? room : 30);
    }
    int total = (knot ? 14 : 0) + ww + (name ? 5 + ud_width(fit, UD_BOLD, px)
                                            : 0);
    if (wv)
        x = right - total;
    if (knot) {
        ud_disc(win, x, base - 8, 8, knot);
        x += 14;
    }
    /* the value as info() has it: dimmed on Weave's card, in the text's
       colour after the dimmed name of the classic look */
    uint32_t ink = wv ? l.dim : l.text;
    x = wfi.ready || !wfi.present || name
        ? ud_text_l(win, x, base, word, ink, UD_SANS, px)
        : ud_text(win, x, base, word, ink, UD_SANS, px);
    if (name)
        ud_text(win, x + 5, base, fit, l.text, UD_BOLD, px);
}

/* What is wrong, if anything: a line in bold and the machine's own
   words under it, wrapped - never more than the room kept for it */
static int wifi_problem(const char **title, const char **detail,
                        uint32_t *colour)
{
    *detail = "";
    if (wfi.present && !wfi.ready && wfi.error[0]) {
        *title = "The card is not ready.";
        *detail = wfi.error;
        *colour = l.danger;
    } else if (wfi.join_error[0] && wfi.link == WIFI_LINK_DOWN &&
               !wifi_sheet) {
        *title = "Not joined";
        *detail = wfi.join_error;
        *colour = l.danger;
    } else if (wfi.crash[0] && wfi.link == WIFI_LINK_DOWN) {
        /* the card came back by itself; what brought it down is still
           worth seeing */
        *title = "The card restarted after its firmware crashed";
        *detail = wfi.crash;
        *colour = DEV_AMBER;
    } else {
        return 0;
    }
    return 1;
}

/* The card the driver has (the Intel Wireless 3160), what it is doing,
   and what the last scan heard - or what 'wifi test' read from its
   recorded frames on a machine with no card. 0 = not this page's
   business: no driver has a card.

   Three parts that never overlap: the figures on their card, a line
   with Networks and Search, and the networks on a card of their own -
   a row each, the strongest first. Choosing one brings up the sheet
   that asks for its password (draw_wifi_sheet). */
static int draw_wifi_driver(void)
{
    if (sys_wifi(WIFI_INFO, &wfi) != 0 || (!wfi.present && !wfi.recorded))
        return 0;
    int wv = weave();
    if (wfi.present)
        info(0, "Card", wfi.card);
    else
        info_l(0, "Card", "none in this machine");
    wifi_status(1);
    info(2, "Address", wfi.mac[0] ? wfi.mac : "-");
    /* Weave's first pass learns where the figures' card goes: the
       networks have a card of their own, drawn below */
    if (wv_dry)
        return 1;

    int px = wv ? WV_LABEL_PX : UD_PX;
    int x0 = wv ? WV_CARD_X : pane_x - 6;
    int x1 = wv ? cw - WV_RIGHT : cw - 10;
    int rx0 = pane_x, rx1 = wv ? x1 - WV_CARD_PAD : x1 - 8;
    int hy = wv ? WV_WIFI_HEAD_Y : WIFI_HEAD_Y;
    ud_text_l(win, wv ? WV_CARD_X : pane_x, ud_baseline(hy, CHIP_H, px),
              "Networks", wv ? l.dim : l.text, UD_BOLD, px);
    if (wfi.scanning) {
        ud_text_right_l(win, rx1, ud_baseline(hy, CHIP_H, px),
                        "Searching for networks...", l.dim, UD_SANS, px);
    } else if (wfi.ready) {
        int bw = wv ? 170 : 150;
        button2(rx1 - bw, hy, bw, "Search for networks", A_WIFI_SEARCH, 0);
    }

    /* Room for what is wrong under the list is kept first */
    const char *title, *detail;
    uint32_t colour = l.dim;
    int problem = wifi_problem(&title, &detail, &colour);
    int ly = wv ? WV_WIFI_LIST_Y : WIFI_LIST_Y;
    int rh = wv ? WV_WIFI_ROW_H : WIFI_ROW_H;
    int pad = wv ? 6 : 4;
    int foot = ch - (wv ? 20 : NOTE_DY + 2) - (problem ? 3 * 16 + 10 : 0);
    int fit_rows = (foot - pad - ly) / rh;
    if (fit_rows < 1)
        fit_rows = 1;
    int n = wfi.found < WIFI_INFO_NETS ? wfi.found : WIFI_INFO_NETS;
    if (wifi_top > n - fit_rows)
        wifi_top = n - fit_rows;
    if (wifi_top < 0)
        wifi_top = 0;
    int rows = n - wifi_top < fit_rows ? n - wifi_top : fit_rows;
    if (rows < 1)
        rows = 1;                   /* the empty list says why it is */
    wifi_card(x0, ly - pad, x1 - x0, rows * rh + 2 * pad);
    if (n <= 0) {
        const char *empty = wfi.scanning ? "Searching for networks..." :
                            wfi.found < 0 ? "Search to see the networks around."
                                          : "No networks found.";
        if (wfi.present && !wfi.ready)
            empty = "The card is not ready.";
        ud_text_l(win, rx0, ud_baseline(ly, rh, px), empty, l.dim, UD_SANS,
                  px);
    }
    static const char *const kind[4] = { "open", "WEP", "WPA", "WPA2" };
    uint32_t line = wv ? (l.dark ? 0x2E323D : PU_L_CARD_LINE) : l.line;
    for (int k = 0; n > 0 && k < rows; k++) {
        int i = wifi_top + k, y = ly + k * rh;
        const struct wifi_net *w = &wfi.net[i];
        int base = ud_baseline(y, rh, px);
        if (k)
            for (int d = 0; d < rx1 - rx0; d += 6)
                ud_fill(win, rx0 + d, y, 3, 1, line);
        int here = w->ssid[0] && wfi.link != WIFI_LINK_DOWN &&
                   same(w->ssid, wfi.joined);
        wifi_bars(rx0, y + (rh - 15) / 2, w->rssi);
        /* the right end: the protection, and whether it is joined */
        int sx = rx1 - ud_width_l(kind[w->security & 3], UD_SANS, px);
        ud_text_l(win, sx, base, kind[w->security & 3], l.dim, UD_SANS, px);
        if (here) {
            const char *tag = wfi.link == WIFI_LINK_UP ? "Connected"
                                                       : "Joining...";
            sx -= 16 + ud_width_l(tag, UD_BOLD, px);
            ud_text_l(win, sx, base, tag,
                      wfi.link == WIFI_LINK_UP ? l.good : DEV_AMBER,
                      UD_BOLD, px);
        } else if (w->saved && w->ssid[0]) {
            /* joined before: it is joined again by itself */
            sx -= 16 + ud_width_l("Remembered", UD_SANS, px);
            ud_text_l(win, sx, base, "Remembered", l.dim, UD_SANS, px);
        }
        char name[40];
        if (w->ssid[0]) {
            wifi_fit(name, sizeof(name), w->ssid, here ? UD_BOLD : UD_SANS,
                     px, sx - 16 - (rx0 + 28));
            ud_text(win, rx0 + 28, base, name, l.text,
                    here ? UD_BOLD : UD_SANS, px);
        } else {
            ud_text_l(win, rx0 + 28, base, "Hidden network", l.dim, UD_SANS,
                      px);
        }
        hot(x0, y, x1 - x0, rh, A_WIFI_PICK, i, (const char *)0,
            (const char *)0);
    }
    if (problem) {
        int y = ly + rows * rh + pad + 22;
        ud_disc(win, rx0, y - 9, 9, colour);
        ud_text_l(win, rx0 + 16, y, title, l.text, UD_BOLD, 12);
        pu_wrap(win, rx0 + 16, y + 16, rx1 - rx0 - 16, 16, 2, detail, l.dim,
                UD_SANS, 12);
    }
    return 1;
}

/* Joining one: a sheet in the middle of the window, over the page
   dimmed - the network, its password, and Cancel and Join, the safe
   answer on the left (docs/weave/canvas/Dialogs.dc.html). It is the one
   thing to answer while it is up: what is behind it takes no clicks. */
static void draw_wifi_sheet(void)
{
    /* what Join came to */
    if (wifi_sent) {
        if (wfi.link == WIFI_LINK_UP && same(wfi.joined, wifi_ssid)) {
            print("[settings] wifi joined ");
            print(wifi_ssid);
            print("\n");
            wifi_close();
            return;
        }
        if (wfi.join_error[0]) {
            copy(wifi_said, wfi.join_error, sizeof(wifi_said));
            wifi_sent = 0;
            focus = wifi_secured() ? F_WIFIPW : -1;
            print("[settings] wifi not joined: ");
            print(wifi_said);
            print("\n");
        }
    }
    int wv = weave();
    nhot = 0;
    ud_fill_a(win, 0, 0, cw, ch, 0x000000, l.dark ? 110 : 70);
    int sx = (cw - WIFI_SHEET_W) / 2, sy = (ch - WIFI_SHEET_H) / 2;
    uint32_t card = wv ? (l.dark ? PU_N_SHEET : PU_L_SHEET) : l.field;
    uint32_t line = wv ? (l.dark ? PU_N_SHEET_LINE : PU_L_SHEET_LINE) : l.line;
    ud_round(win, sx, sy, WIFI_SHEET_W, WIFI_SHEET_H, 14, card);
    ud_ring(win, sx, sy, WIFI_SHEET_W, WIFI_SHEET_H, 14, line);
    if (wv)
        ud_fill(win, sx + 14, sy, WIFI_SHEET_W - 28, 3, l.accent);

    /* the network: its strength on the accent, what is asked, its name */
    ud_disc(win, sx + 20, sy + 22, 40, l.accent);
    wifi_bars_in(sx + 31, sy + 34, wifi_rssi, l.on_accent,
                 pu_mix(l.on_accent, l.accent, 90));
    int tx = sx + 74, tw = WIFI_SHEET_W - 74 - 20;
    ud_text_l(win, tx, sy + 32, "Join a network", l.dim, UD_SANS, 12);
    if (wifi_hidden) {
        ud_text_l(win, tx, sy + 52, "Hidden network", l.text, UD_BOLD, 15);
    } else {
        char name[40];
        wifi_fit(name, sizeof(name), wifi_ssid, UD_BOLD, 15, tw);
        ud_text(win, tx, sy + 52, name, l.text, UD_BOLD, 15);
    }
    static const char *const kind[4] = { "open", "WEP", "WPA", "WPA2" };
    int x = ud_text_l(win, tx, sy + 70, kind[wifi_sec & 3], l.dim, UD_SANS,
                      12);
    x = ud_text(win, x, sy + 70, " \xC2\xB7 ", l.dim, UD_SANS, 12);
    ud_text_l(win, x, sy + 70, wifi_signal(wifi_rssi), l.dim, UD_SANS, 12);

    int fx = sx + 20, fw = WIFI_SHEET_W - 40, fy = sy + WIFI_SHEET_FIELD_Y;
    int fh = WIFI_SHEET_FIELD_H, say = sy + WIFI_SHEET_SAY_Y;
    if (wifi_secured()) {
        ud_text_l(win, fx, fy - 7, "Password", l.dim, UD_SANS, 12);
        int bad = wifi_short || wifi_said[0];
        if (wv) {
            pu_draw_field_ground(win, &l, fx, fy, fw, fh,
                                 (focus == F_WIFIPW ? PU_FOCUS : 0) |
                                 (bad ? PU_ERROR : 0));
        } else {
            ud_round(win, fx, fy, fw, fh, 6, l.bg);
            ud_ring(win, fx, fy, fw, fh, 6, bad ? l.danger : focus == F_WIFIPW
                                                  ? l.accent : l.line);
        }
        const char *pw = fields[F_WIFIPW];
        int cx = fx + 12, end = fx + fw - WIFI_SHOW_W - 6;
        if (wifi_show) {
            cx = ud_text(win, cx, ud_baseline(fy, fh, UD_PX), pw, l.text,
                         UD_SANS, UD_PX) + 2;
        } else {
            for (int i = 0; pw[i] && cx < end; i++, cx += 10)
                ud_disc(win, cx, fy + fh / 2 - 3, 6, l.text);
        }
        if (focus == F_WIFIPW && !wifi_sent)
            ud_fill(win, cx - 1, fy + 8, 1, fh - 16, l.text);
        struct pu_ink p;
        pu_ink_of(&l, &p);
        ud_text_mid_l(win, fx + fw - WIFI_SHOW_W, fy, WIFI_SHOW_W, fh,
                      wifi_show ? "Hide" : "Show", wv ? p.link : l.accent,
                      UD_SANS, 12);
        hot(fx, fy, fw - WIFI_SHOW_W, fh, A_FOCUS, F_WIFIPW,
            (const char *)0, (const char *)0);
        hot(fx + fw - WIFI_SHOW_W, fy, WIFI_SHOW_W, fh, A_WIFI_SHOW, 0,
            (const char *)0, (const char *)0);
    } else {
        say = fy - 7;
    }

    /* what is going on, or what went wrong */
    int sw = WIFI_SHEET_W - 40;
    if (wifi_sent) {
        ud_text_l(win, fx, say, "Joining...", l.accent, UD_BOLD, 12);
    } else if (wifi_said[0]) {
        ud_text_l(win, fx, say, "Not joined", l.danger, UD_BOLD, 12);
        pu_wrap(win, fx, say + 15, sw, 15, 2, wifi_said, l.dim, UD_SANS, 12);
    } else if (wifi_short) {
        ud_text_l(win, fx, say, "A WPA password is 8 to 63 characters.",
                  l.danger, UD_SANS, 12);
    } else if (wifi_hidden) {
        ud_text_l(win, fx, say, "This network does not say its name,",
                  l.dim, UD_SANS, 12);
        ud_text_l(win, fx, say + 16, "and joining one by a typed name is not",
                  l.dim, UD_SANS, 12);
        ud_text_l(win, fx, say + 32, "here yet.", l.dim, UD_SANS, 12);
    } else if (wifi_sec == WIFI_SEC_OPEN) {
        ud_text_l(win, fx, say, "An open network: anyone nearby can see",
                  l.dim, UD_SANS, 12);
        ud_text_l(win, fx, say + 16, "what is sent over it.", l.dim, UD_SANS,
                  12);
    } else if (wifi_saved && !fields[F_WIFIPW][0]) {
        ud_text_l(win, fx, say, "Remembered: Join needs no password.",
                  l.dim, UD_SANS, 12);
    } else {
        ud_text_l(win, fx, say, "Enter joins, Escape cancels.", l.dim,
                  UD_SANS, 12);
    }

    /* Cancel, the safe one, on the left; Join on the right */
    int by = sy + WIFI_SHEET_H - 16 - WIFI_SHEET_BTN_H;
    int jx = sx + WIFI_SHEET_W - 20 - WIFI_SHEET_BTN_W;
    int cx = wifi_hidden ? jx : jx - 10 - WIFI_SHEET_BTN_W;
    pu_draw_button(win, &l, cx, by, WIFI_SHEET_BTN_W, WIFI_SHEET_BTN_H,
                   "Cancel", PU_SECONDARY, PU_TR);
    hot(cx, by, WIFI_SHEET_BTN_W, WIFI_SHEET_BTN_H, A_WIFI_CANCEL, 0,
        (const char *)0, (const char *)0);
    /* a saved one can be forgotten: on the far left, away from Join */
    if (wifi_saved && !wifi_hidden) {
        int gx = sx + 20;
        pu_draw_button(win, &l, gx, by, WIFI_SHEET_BTN_W, WIFI_SHEET_BTN_H,
                       "Forget", PU_SECONDARY,
                       PU_TR | (wifi_sent ? PU_OFF : 0));
        if (!wifi_sent)
            hot(gx, by, WIFI_SHEET_BTN_W, WIFI_SHEET_BTN_H, A_WIFI_FORGET, 0,
                (const char *)0, (const char *)0);
    }
    if (!wifi_hidden) {
        pu_draw_button(win, &l, jx, by, WIFI_SHEET_BTN_W, WIFI_SHEET_BTN_H,
                       "Join", PU_PRIMARY, PU_TR | (wifi_sent ? PU_OFF : 0));
        if (!wifi_sent)
            hot(jx, by, WIFI_SHEET_BTN_W, WIFI_SHEET_BTN_H, A_WIFI_JOIN, 0,
                (const char *)0, (const char *)0);
    }
}

static void draw_wifi(void)
{
    if (draw_wifi_driver())
        return;
    /* A wireless card is a network controller of the "other" kind,
       class 02, subclass 80 - every one of them, whoever made it */
    struct pci_info p;
    int found = 0;
    for (int i = 0; sys_pci_info(i, &p) == 1 && i < 256; i++) {
        if (((p.class_code >> 24) & 0xFF) != 0x02 ||
            ((p.class_code >> 16) & 0xFF) != 0x80)
            continue;
        found = 1;
        break;
    }
    if (!found) {
        row_name(pane_y0, "No Wi-Fi card was found in this machine.");
        note(pane_y0 + 22, "A cable in the network port works (Network).");
        return;
    }
    const char *name = "A wireless network card";
    for (unsigned k = 0; k < sizeof(wifi_names) / sizeof(wifi_names[0]); k++)
        if (wifi_names[k].vendor == p.vendor &&
            wifi_names[k].device == p.device)
            name = wifi_names[k].name;
    char id[12];
    put_hex4(id, 0, p.vendor);
    id[4] = ':';
    put_hex4(id, 5, p.device);
    info(0, "Card", name);
    info(1, "PCI ID", id);
    info(2, "Status", "no driver for this card yet");
    int y = pane_y0 + 3 * info_h + 10;
    note(y, "Wi-Fi cannot be turned on until there is one: the card");
    note(y + 14, "needs its maker's firmware and a driver of its own.");
    note(y + 36, "Until then: the network port, or a USB network adapter.");
}

/* --- Devices ------------------------------------------------------------

   The Device Manager: every device in the machine and what became of
   it, the ones that need something first - a person opens it to find
   out why something does not work, and that is the answer they are
   looking for. A row opens the device on its own: the numbers a driver
   is found by, where it sits, and what its driver said. */

static struct device_info devs[DEV_MAX];
static int ndevs;
static int dev_top;                     /* the first row shown */
static int dev_open = -1;               /* the device on its own, or -1 */

static void load_devices(void)
{
    struct device_info d;
    ndevs = 0;
    for (int i = 0; ndevs < DEV_MAX && i < 512 && sys_device(i, &d) == 1; i++)
        devs[ndevs++] = d;
    /* The most urgent first, and the bus's order within each kind:
       an insertion sort, because it keeps that order */
    for (int i = 1; i < ndevs; i++) {
        struct device_info t = devs[i];
        int j = i;
        while (j > 0 && devs[j - 1].state > t.state) {
            devs[j] = devs[j - 1];
            j--;
        }
        devs[j] = t;
    }
}

static const char *dev_state_text(int s)
{
    switch (s) {
    case DEV_FAILED:    return "Failed";
    case DEV_FIRMWARE:  return "Needs firmware";
    case DEV_NO_DRIVER: return "No driver";
    case DEV_SPARE:     return "Not in use";
    case DEV_STARTING:  return "Starting";
    case DEV_WORKING:   return "Working";
    default:            return "Part of the machine";
    }
}

static uint32_t dev_state_colour(int s)
{
    switch (s) {
    case DEV_FAILED:    return l.danger;
    case DEV_FIRMWARE:
    case DEV_NO_DRIVER: return DEV_AMBER;
    case DEV_STARTING:  return l.accent;
    case DEV_WORKING:   return l.good;
    default:            return l.line;
    }
}

static void put_id(char *out, const struct device_info *d)
{
    put_hex4(out, 0, d->vendor);
    out[4] = ':';
    put_hex4(out, 5, d->device);
    out[9] = 0;
}

static void put_where(char *out, const struct device_info *d)
{
    int n = put_str(out, 0, d->bus == DEV_BUS_PCI ? "PCI " :
                            d->bus == DEV_BUS_I2C ? "I2C address " :
                                                    "USB socket ");
    n = put_num(out, n, d->where[0]);
    if (d->bus == DEV_BUS_PCI) {
        out[n++] = ':';
        n = put_num(out, n, d->where[1]);
        out[n++] = '.';
        n = put_num(out, n, d->where[2]);
    }
}

static void draw_device(const struct device_info *d)
{
    char id[12], where[24];
    put_id(id, d);
    put_where(where, d);
    info(0, "Device", d->name);
    info(1, "Maker:model", id);
    info(2, "Where", where);
    if (d->driver[0])
        info(3, "Driver", d->driver);
    else
        info_l(3, "Driver", "none");
    int base = ud_baseline(pane_y0 + 4 * info_h, info_h, UD_PX);
    ud_text_l(win, pane_x, base, "Status", l.dim, UD_SANS, UD_PX);
    ud_text_l(win, pane_x + INFO_X, base, dev_state_text(d->state),
              dev_state_colour(d->state) == l.line ? l.text
                                                   : dev_state_colour(d->state),
              UD_SANS, UD_PX);
    int y = pane_y0 + 5 * info_h + 6;
    if (d->why[0]) {
        note(y, d->why);
        y += 18;
    }
    if (d->state == DEV_NO_DRIVER) {
        note(y, "ThreadOS has no driver for it yet. The numbers above");
        note(y + 14, "are what a driver would be found by.");
    } else if (d->state == DEV_FIRMWARE) {
        note(y, "Its driver is there; the maker's firmware is not.");
    }
    button(pane_x, ch - NOTE_DY - CHIP_H - 22, SAVE_W, "Back", A_DEVICE, -1);
}

static void draw_devices(void)
{
    if (dev_open >= ndevs)
        dev_open = -1;
    if (dev_open >= 0) {
        draw_device(&devs[dev_open]);
        return;
    }
    int need = 0;
    for (int i = 0; i < ndevs; i++)
        if (devs[i].state <= DEV_NO_DRIVER)
            need++;
    /* Two lines of figures, rather than "21 devices": a number
       before its noun takes three forms in Polish */
    char num[12], urgent[12];
    put_num(num, 0, (uint32_t)ndevs);
    put_num(urgent, 0, (uint32_t)need);
    info(0, "Devices", num);
    info(1, "Need attention", urgent);

    int rows = (ch - NOTE_DY - 22 - (DEV_LIST_Y + pane_dy)) / DEV_ROW_H;
    if (dev_top > ndevs - rows)
        dev_top = ndevs - rows;
    if (dev_top < 0)
        dev_top = 0;
    int w = cw - pane_x - 16;
    for (int k = 0; k < rows && dev_top + k < ndevs; k++) {
        const struct device_info *d = &devs[dev_top + k];
        int y = (DEV_LIST_Y + pane_dy) + k * DEV_ROW_H;
        int base = ud_baseline(y, DEV_ROW_H, UD_PX);
        ud_round(win, pane_x, y + (DEV_ROW_H - 8) / 2, 8, 8, 4,
                 dev_state_colour(d->state));
        ud_clip(win, pane_x + 14, y, w - 14 - DEV_STATE_W, DEV_ROW_H);
        ud_text(win, pane_x + 14, base, d->name,
                d->state == DEV_PLUMBING ? l.dim : l.text, UD_SANS, UD_PX);
        ud_unclip(win);
        ud_text_l(win, pane_x + w - DEV_STATE_W + 4, base,
                  dev_state_text(d->state), l.dim, UD_SANS, UD_PX);
        hot(pane_x, y, w, DEV_ROW_H, A_DEVICE, dev_top + k, (const char *)0,
            (const char *)0);
    }
    if (ndevs > rows)
        note((DEV_LIST_Y + pane_dy) + rows * DEV_ROW_H + 2,
             "The wheel shows the rest.");
}

static struct bt_info bti;
/* The device picked, by its address: the list is ordered by names and
   signal, and a search moves its rows while it goes - a row's number
   would point at somebody else */
static int bt_pick = -1;           /* its row in this drawing, or -1 */
static char bt_pick_addr[18];
/* The first device shown: a crowded room hears more than the rows
   below the figures hold, and the wheel moves through the rest */
static int bt_top;

static void draw_bluetooth(void)
{
    if (sys_bt(BT_INFO, &bti) != 0) {
        row_name(pane_y0, "Bluetooth is there in the 64-bit system only.");
        return;
    }
    if (!bti.present) {
        info(0, "Bluetooth", "no adapter");
        /* The reason is a sentence, longer than the value column */
        note(pane_y0 + info_h + 6, bti.why);
        note(pane_y0 + info_h + 24,
             "'hardware' in the terminal lists every USB device.");
        return;
    }
    info(0, "Bluetooth", "on");
    info(1, "Address", bti.address);
    info(2, "Name", bti.name[0] ? bti.name : "(none)");
    info(3, "Version", bti.version);
    int y = pane_y0 + 4 * info_h + 8;
    if (bti.scanning) {
        ud_text_l(win, pane_x, ud_baseline(y, CHIP_H, UD_PX),
                  "Searching for devices nearby...", l.dim, UD_SANS, UD_PX);
    } else {
        button(pane_x, y, 150, "Search for devices", A_BT_SEARCH, 0);
    }
    y += CHIP_H + 10;
    if (!bti.found && !bti.scanning) {
        note(y, "No devices found yet.");
        return;
    }
    bt_pick = -1;
    for (int i = 0; bt_pick_addr[0] && i < bti.found; i++)
        if (same(bti.dev_addr[i], bt_pick_addr))
            bt_pick = i;
    int end = ch - NOTE_DY - 14 - BT_ASK_H;
    int rows = (end - y - 1) / BT_ROW_H;
    if (rows < 1)
        rows = 1;
    /* kept in range here, as a search adds rows and takes them away */
    if (bt_top > bti.found - rows)
        bt_top = bti.found - rows;
    if (bt_top < 0)
        bt_top = 0;
    for (int i = bt_top; i < bti.found && i < bt_top + rows; i++) {
        char rssi[12];
        int v = bti.dev_rssi[i], at = 0;
        if (v < 0) {
            rssi[at++] = '-';
            v = -v;
        }
        put_str(rssi, put_num(rssi, at, (uint32_t)v), " dBm");
        int base = ud_baseline(y, BT_ROW_H, UD_PX);
        if (i == bt_pick)
            ud_ring(win, pane_x - 6, y, BT_PICK_W, BT_ROW_H, 4, l.accent);
        /* its name; else what it says it is; the address last, which
           tells nobody anything */
        ud_text(win, pane_x, base,
                bti.dev_name[i][0] ? bti.dev_name[i]
                : bti.dev_kind[i][0] ? bti.dev_kind[i] : bti.dev_addr[i],
                l.text, UD_SANS, UD_PX);
        /* one paired but not heard in the search has no signal to say */
        if (i < bti.kept_from)
            ud_text(win, pane_x + BT_RSSI_X, base, rssi, l.dim, UD_SANS,
                    UD_PX);
        if (bti.dev_paired[i] == 2)
            ud_text_l(win, pane_x + BT_PAIRED_X, base, "Connected", l.good,
                      UD_SANS, UD_PX);
        else if (bti.dev_paired[i])
            ud_text_l(win, pane_x + BT_PAIRED_X, base, "Paired", l.dim,
                      UD_SANS, UD_PX);
        hot(pane_x - 6, y, BT_PICK_W, BT_ROW_H, A_BT_PICK, i,
            (const char *)0, (const char *)0);
        y += BT_ROW_H;
    }
    /* Under the list: the pairing's question, or what can be done with
       the device picked; and a line on how it went */
    int jy = ch - NOTE_DY - 14 - BT_ASK_H + 6;
    char said[160];
    said[0] = 0;
    if (bti.pair_state == BT_PAIR_CONFIRM) {
        char six[8];
        for (int i = 5, v = (int)bti.pair_number; i >= 0; i--, v /= 10)
            six[i] = (char)('0' + v % 10);
        six[6] = 0;
        ud_text(win, pane_x, ud_baseline(jy, CHIP_H, UD_PX + 6), six, l.text,
                UD_BOLD, UD_PX + 6);
        button(pane_x + BT_ASK_YES_X, jy, 60, "Yes", A_BT_YES, 0);
        button(pane_x + BT_ASK_YES_X + 70, jy, 60, "No", A_BT_NO, 0);
        put_str(said, put_str(said, put_str(said, 0, "Does "),
                              bti.pair_name), " show this number?");
    } else if (bti.pair_state == BT_PAIR_CONNECTING ||
               bti.pair_state == BT_PAIR_BONDING) {
        put_str(said, put_str(said, put_str(said, 0, "Pairing with "),
                              bti.pair_name), "...");
    } else {
        if (bt_pick >= 0 && !bti.scanning) {
            if (bti.dev_paired[bt_pick])
                button(pane_x, jy, 80, "Forget", A_BT_FORGET, 0);
            else
                button(pane_x, jy, 80, "Pair", A_BT_PAIR, 0);
        }
        if (bti.pair_state == BT_PAIR_PAIRED)
            put_str(said, put_str(said, put_str(said, 0, "Paired with "),
                                  bti.pair_name), ".");
        else if (bti.pair_state == BT_PAIR_FAILED)
            put_str(said, put_str(said, 0, "Not paired: "), bti.pair_why);
    }
    if (said[0])
        note(ch - NOTE_DY - 14, said);
    else if (bti.found > rows)
        note(ch - NOTE_DY - 14, "The wheel shows the rest.");
}

/* How the lock opens is the account's own, kept with its password in
   the account file: read from the kernel, changed only with the
   password (USER_CTL_UNLOCK). What is picked waits for Save. */
static int unlock_mode, unlock_has_pin, unlock_pick = -1;
static int unlock_said;            /* 1 saved, -2 wrong password, -3 no PIN */

static void unlock_load(void)
{
    struct user_ctl c = { 0 };
    c.op = USER_CTL_UNLOCK_INFO;
    if (sys_user(&c) == 0) {
        unlock_mode = c.level;
        unlock_has_pin = c.index;
    }
    if (unlock_pick < 0)
        unlock_pick = unlock_mode;
}

static void unlock_save(void)
{
    struct user_ctl c = { 0 };
    c.op = USER_CTL_UNLOCK;
    c.level = unlock_pick;
    copy(c.password, fields[F_PIN], sizeof(c.password));
    copy(c.admin_password, fields[F_LOCKPW], sizeof(c.admin_password));
    int32_t rc = sys_user(&c);
    unlock_said = rc == 0 ? 1 : rc == -2 ? -2 : rc == -3 ? -3 : -1;
    for (int i = 0; i < (int)sizeof(c.password); i++)
        c.password[i] = c.admin_password[i] = 0;
    for (int i = 0; i < CFG_VAL_MAX; i++)
        fields[F_PIN][i] = fields[F_LOCKPW][i] = 0;
    focus = -1;
    unlock_load();
    if (rc == 0)
        unlock_pick = unlock_mode;
}

/* A field whose letters are not shown: a dot for each, or what it is
   for, dimmed, while it is empty */
static void secret_field(int x, int y, int w, int f, const char *empty)
{
    field_ground(x, y, w, f);
    int n = len(fields[f]), cx = x + 10;
    if (!n && focus != f)
        ud_text_l(win, x + 8, ud_baseline(y, CHIP_H, UD_PX), empty, l.dim,
                  UD_SANS, UD_PX);
    for (int i = 0; i < n && cx < x + w - 10; i++, cx += 9)
        ud_disc(win, cx, y + CHIP_H / 2, 3, l.text);
    if (focus == f)
        ud_fill(win, cx - 2, y + 5, 1, CHIP_H - 10, l.text);
    hot(x, y, w, CHIP_H, A_FOCUS, f, (const char *)0, (const char *)0);
}

static void draw_lockscreen(void)
{
    static const char *const offs[5] = { "Never", "1 min", "5 min", "10 min",
                                         "30 min" };
    static const char *const off_values[5] = { "0", "60", "300", "600",
                                               "1800" };
    int y = pane_y0;
    row_name(y, "Turn the screen off when inactive for");
    chips(y + CTRL_DY, 5, offs, off_values, "screenoff");

    y += ROW_H - 2;
    check_box(y, "Dim the screen before it turns off",
              same(setting("screendim"), "1"), "screendim");

    /* When the lock comes: never, as the screen goes dark, or a while
       after. 'lockafter' says it; a machine that only ever had the
       older 'lockoff' switch reads as "never" or "at once". */
    static const char *const after[5] = { "Never", "At once", "1 min",
                                          "5 min", "15 min" };
    static const char *const after_values[5] = { "never", "0", "60", "300",
                                                 "900" };
    const char *now = setting("lockafter");
    if (!now[0])
        now = same(setting("lockoff"), "1") ? "0" : "never";
    if (sys_lid() >= 0) {         /* a laptop */
        y += CHIP_H + 4;
        check_box(y, "Sleep when the lid closes",
                  same(setting("lidsleep"), "1"), "lidsleep");
    }
    y += CHIP_H + 10;
    row_name(y, "Lock the screen after it turns off");
    int ax0 = ctrl_x(5 * CHIP_W + 4 * CHIP_GAP), ay0 = ctrl_y(y + CTRL_DY);
    strip(ax0, ay0, 5 * CHIP_W + 4 * CHIP_GAP);
    for (int i = 0; i < 5; i++)
        chip(ax0 + i * (CHIP_W + CHIP_GAP), ay0, after[i],
             same(now, after_values[i]), "lockafter", after_values[i]);

    unlock_load();
    static const char *const ways[3] = { "Password", "PIN", "Swipe" };
    y += ROW_H - 2;
    row_name(y, "Unlock with");
    int wx0 = ctrl_x(3 * LOCK_WAY_W + 2 * CHIP_GAP);
    strip(wx0, ctrl_y(y + CTRL_DY), 3 * LOCK_WAY_W + 2 * CHIP_GAP);
    for (int i = 0; i < 3; i++) {
        int x = wx0 + i * (LOCK_WAY_W + CHIP_GAP), cy = ctrl_y(y + CTRL_DY);
        choice(x, cy, LOCK_WAY_W, ways[i], unlock_pick == i);
        hot(x, cy, LOCK_WAY_W, CHIP_H, A_UNLOCK_PICK, i, (const char *)0,
            (const char *)0);
    }

    y += ROW_H - 2;
    int fx0 = weave() ? ctrl_x(LOCK_PIN_W + LOCK_PW_W + 16 + SAVE_W) : pane_x;
    if (weave())
        wv_row(y - 4, CHIP_H + 8, (const char *)0);
    secret_field(fx0, y, LOCK_PIN_W, F_PIN,
                 unlock_has_pin ? "New PIN" : "PIN");
    secret_field(fx0 + LOCK_PIN_W + 8, y, LOCK_PW_W, F_LOCKPW,
                 "Your password");
    button(fx0 + LOCK_PIN_W + LOCK_PW_W + 16, y, SAVE_W, "Save",
           A_UNLOCK_SAVE, 0);

    y += CHIP_H + 6;
    if (unlock_said == 1)
        note(y, "Saved - the lock opens the new way");
    else if (unlock_said == -2)
        note(y, "NOT changed (wrong password)");
    else if (unlock_said == -3)
        note(y, "NOT changed: a PIN is 4 to 8 digits");
    else if (unlock_said == -1)
        note(y, "NOT changed");
    else if (unlock_pick == 2)
        note(y, "Swipe: anyone at the machine can open it");
    else
        note(y, unlock_has_pin ? "The PIN or the password opens the lock"
                               : "A PIN is 4 to 8 digits; the password still works");
    note(y + 14, "Ctrl+Alt+L locks the screen at once.");
}

static void draw_mouse(void)
{
    static const char *const speeds[5] = { "Slow", "Normal", "Fast", "Faster",
                                           "Fastest" };
    static const char *const speed_values[5] = { "50", "100", "150", "200",
                                                 "300" };
    int y = pane_y0;
    row_name(y, "Pointer speed");
    chips(y + CTRL_DY, 5, speeds, speed_values, "pointer");

    y += ROW_H;
    check_box(y, "Natural scrolling", same(setting("natural"), "1"),
              "natural");
    note(y + CHIP_H + 4, "The content follows the fingers, as on a phone;");
    note(y + CHIP_H + 18, "without it, the wheel moves the view.");
    note(y + CHIP_H + 40, "A touchpad moves the same pointer as a mouse.");
}

static void draw_updates(void)
{
    char version[32] = "unknown";
    int64_t n = sys_initrd_read("version", version, sizeof(version) - 1);
    if (n > 0) {
        version[n] = 0;
        for (int i = 0; version[i]; i++)
            if (version[i] == '\n')
                version[i] = 0;
    }
    info(0, "Installed version", version);
    button(pane_x, pane_y0 + info_h + 6, 152, "Check for updates",
           A_UPDATE_CHECK, 0);
    note(pane_y0 + info_h + 38, update_message);
    if (update_available && update_allowed) {
        button(pane_x, pane_y0 + info_h + 70, 130, "Install update",
               A_UPDATE_INSTALL, 0);
        note(pane_y0 + info_h + 102,
             "You will be asked for the admin password.");
        button(pane_x, pane_y0 + info_h + 140, 190,
               "Restore previous system", A_UPDATE_ROLLBACK, 0);
        note(pane_y0 + info_h + 172,
             "The previous system is kept after an update.");
    } else if (update_allowed) {
        button(pane_x, pane_y0 + info_h + 70, 190,
               "Restore previous system", A_UPDATE_ROLLBACK, 0);
        note(pane_y0 + info_h + 102,
             "Available after an update.");
    } else if (update_available) {
        note(pane_y0 + info_h + 70,
             "Boot the installed system to enable installation.");
    } else if (!update_allowed) {
        note(pane_y0 + info_h + 70,
             "Install only after booting the installed system.");
    }
}

/* --- the window -------------------------------------------------------- */


/* --- Weave ----------------------------------------------------------- */

/* Each section's dye and letter, and its line under its name, as the
   design has them */
static const uint32_t wv_dye_of[SEC_N] = {
    0x1FA3A3, 0x3B5BDB, 0x1FA3A3, 0xB23D8C, 0x4B505E, 0xC77F0A, 0x4B505E,
    0x2F9A5C, 0xC9302C, 0x4B505E, 0x3B5BDB, 0x2F9A5C, 0x4B505E, 0x6A4FD6,
    0x1FA3A3
};
static const char *const wv_glyph[SEC_N] = {
    "W", "B", "N", "S", "G", "A", "D", "D", "L", "M", "F", "R", "i", "V", "U"
};
static const char *const wv_sub[SEC_N] = {
    "Wireless networks: find one and join it.",
    "Phones, keyboards and headphones nearby.",
    "How this computer reaches the others.",
    "How loud, and whether at all.",
    "The computer's name, how windows move, the shell's prompt.",
    "Light, colour and grain.",
    "How the screen around your programs works.",
    "Scale and resolution.",
    "When the screen goes dark, and what opens it again.",
    "The pointer and the wheel.",
    "What the file manager shows.",
    "The language, and how dates, times and numbers are written.",
    "This computer, and this system.",
    "What is inside and attached, and what drives it.",
    "Every update is signed; ThreadOS checks the signature before it "
    "installs anything."
};

static void draw_section_of(int i);

/* Whether section i has what Find a setting asks for: in its name, or
   in the name of one of its rows - learnt by drawing it where nothing
   shows */
static int wv_matches(int i)
{
    if (!wv_flen)
        return 1;
    wv_probe = 1;
    wv_probe_hit = 0;
    wv_row(0, 0, sections[i]);
    if (!wv_probe_hit) {
        int keep = nhot;
        ud_clip(win, cw + 50, ch + 50, 1, 1);
        draw_section_of(i);
        ud_unclip(win);
        nhot = keep;
    }
    wv_probe = 0;
    return wv_probe_hit;
}

static void wv_draw_side(void)
{
    uint32_t side = l.dark ? 0x17191F : pu_mix(l.text, l.bg, 8);
    uint32_t dash = l.dark ? 0x3A3F4C : 0xCFC8BA;
    ud_fill(win, 0, 0, WV_SIDE_W, ch, side);
    ud_fill(win, WV_SIDE_W, 0, 1, ch, l.dark ? 0x262A33 : l.line);

    /* Find a setting */
    int fx = 10, fy = WV_FIND_Y, fw = WV_SIDE_W - 20;
    ud_round(win, fx, fy, fw, WV_FIND_H, 8, l.dark ? 0x121419 : l.field);
    for (int k = 0; k < fw - 12; k += 6)
        ud_fill(win, fx + 6 + k, fy + WV_FIND_H - 2, 3, 2,
                wv_finding ? l.accent : dash);
    ud_ring(win, fx + 10, fy + 10, 11, 11, 6, l.dim);
    ud_line(win, fx + 19, fy + 19, fx + 23, fy + 23, 32, l.dim);
    int tb = ud_baseline(fy, WV_FIND_H, WV_SEC_PX);
    if (wv_flen || wv_finding) {
        int end = ud_text(win, fx + 32, tb, wv_find, l.text, UD_SANS,
                          WV_SEC_PX);
        if (wv_finding)
            ud_fill(win, end + 1, fy + 9, 1, WV_FIND_H - 18, l.text);
    } else {
        ud_text_l(win, fx + 32, tb, "Find a setting", l.dim, UD_SANS,
                  WV_SEC_PX);
    }
    hot(fx, fy, fw, WV_FIND_H, A_FIND, 0, (const char *)0, (const char *)0);

    /* the sections, a dye and a letter each */
    int y = WV_SEC_Y0, shown = 0;
    for (int i = 0; i < SEC_N; i++) {
        if (!wv_matches(i))
            continue;
        shown++;
        int on = i == section;
        if (on)
            ud_round(win, 10, y, WV_SIDE_W - 20, WV_SEC_H, 8,
                     pu_mix(l.accent, side, 46));
        int gy = y + (WV_SEC_H - WV_GLYPH) / 2;
        ud_round(win, 20, gy, WV_GLYPH, WV_GLYPH, 6, wv_dye_of[i]);
        ud_text_mid(win, 20, gy, WV_GLYPH, WV_GLYPH, wv_glyph[i], 0xFFFFFF,
                    UD_BOLD, 11);
        uint32_t fg = on ? (l.dark ? 0xFFFFFF : l.text)
                         : (l.dark ? 0xC9CDD8 : l.text);
        ud_text_l(win, 20 + WV_GLYPH + 10, ud_baseline(y, WV_SEC_H, WV_SEC_PX),
                  sections[i], fg, on ? UD_BOLD : UD_SANS, WV_SEC_PX);
        /* a knot: here, or something waits (an update) */
        uint32_t knot = on ? l.accent
                      : (i == SEC_UPDATES && update_available) ? 0xF5A524 : 0;
        if (knot)
            ud_disc(win, WV_SIDE_W - 30, y + WV_SEC_H / 2 - 3, 6, knot);
        hot(10, y, WV_SIDE_W - 20, WV_SEC_H, A_SECTION, i, (const char *)0,
            (const char *)0);
        y += WV_SEC_H + WV_SEC_GAP;
        if (!wv_flen && group_ends(i))
            y += WV_GROUP_GAP;
    }
    if (!shown)
        ud_text_l(win, 20, WV_SEC_Y0 + 20, "No setting is called that",
                  l.dim, UD_SANS, 12);
}

/* The card the rows stand on, from where the first pass found them,
   with a stitched line between one row and the next */
static void wv_card(void)
{
    if (wv_bot_y <= wv_top_y)
        return;
    int x = WV_CARD_X, w = cw - WV_RIGHT - WV_CARD_X;
    int y = wv_top_y - 6, h = wv_bot_y - wv_top_y + 12;
    uint32_t card = l.dark ? 0x1F2229 : PU_L_CARD;
    uint32_t line = l.dark ? 0x2E323D : PU_L_CARD_LINE;
    ud_round(win, x, y, w, h, 12, line);
    ud_round(win, x + 1, y + 1, w - 2, h - 2, 11, card);
    for (int i = 1; i < wv_nrows; i++) {
        int ry = wv_rows[i];
        if (ry <= wv_rows[i - 1] + 4)
            continue;
        for (int k = 0; k < w - 2 * WV_CARD_PAD; k += 6)
            ud_fill(win, x + WV_CARD_PAD + k, ry, 3, 1, line);
    }
}

/* A group's name, small capitals with the letters set apart */
static void wv_group(int x, int y, const char *text)
{
    char one[2] = { 0, 0 };
    for (const char *p = text; *p; p++) {
        one[0] = *p;
        ud_text(win, x, y, one, l.dim, UD_BOLD, WV_GROUP_PX);
        x += ud_width(one, UD_BOLD, WV_GROUP_PX) + 1;
    }
}

/* Appearance, as Settings.dc.html draws it: the themes as pictures of
   themselves, the six threads to choose from, and the rest as rows */
static void draw_look_weave(void)
{
    int x0 = WV_CARD_X, w = cw - WV_RIGHT - WV_CARD_X, y = pane_y0 - 12;
    if (!wv_dry && !wv_probe) {
        wv_group(x0, y + 12, "THEME");
        static const char *const names[3] = { "Linen", "Night",
                                              "Follow the sun" };
        static const char *const values[3] = { "light", "dark", "sun" };
        const char *now = setting("theme");
        int cwid = (w - 2 * 16) / 3, ty = y + 24;
        for (int k = 0; k < 3; k++) {
            int cx = x0 + k * (cwid + 16);
            int on = same(now, values[k]) || (k == 1 && !now[0]);
            uint32_t card = l.dark ? 0x1F2229 : PU_L_CARD;
            uint32_t line = l.dark ? 0x2E323D : PU_L_CARD_LINE;
            int ch2 = 10 + WV_THEME_H + 10 + 18 + 8;
            ud_round(win, cx, ty, cwid, ch2, 12, on ? l.accent : line);
            ud_round(win, cx + (on ? 2 : 1), ty + (on ? 2 : 1),
                     cwid - (on ? 4 : 2), ch2 - (on ? 4 : 2), on ? 10 : 11, card);
            int px = cx + 10, py = ty + 10, pw = cwid - 20, ph = WV_THEME_H;
            if (k == 2) {
                ud_round(win, px, py, pw / 2 + 8, ph, 8, 0xE6E1D6);
                ud_fill(win, px + pw / 2, py, pw - pw / 2, ph, 0x0D0F15);
                ud_round(win, px + pw / 2, py, pw - pw / 2, ph, 8, 0x0D0F15);
                ud_fill(win, px + pw / 2, py, 8, ph, 0x0D0F15);
            } else {
                int light = k == 0;
                uint32_t ground = light ? 0xE6E1D6 : 0x0D0F15;
                uint32_t wbg = light ? 0xFAF8F4 : 0x1A1C23;
                uint32_t wline = light ? 0xD3CCBE : 0x2E323D;
                uint32_t sel = light ? (on ? l.accent : 0x3F5EE8)
                                     : (on ? l.accent : 0x5B7CFA);
                ud_round(win, px, py, pw, ph, 8, ground);
                int wx = px + 16, wy = py + 14, ww = pw - 56, wh = ph - 40;
                ud_round(win, wx, wy, ww, wh, 6, wline);
                ud_round(win, wx + 1, wy + 1, ww - 2, wh - 2, 5, wbg);
                ud_fill(win, wx + 3, wy + 1, ww - 6, 3, sel);
                ud_round(win, px + 30, py + ph - 18, pw - 60, 12, 4, wline);
                ud_round(win, px + 31, py + ph - 17, pw - 62, 10, 3,
                         light ? 0xFAF8F4 : 0x181A20);
            }
            int lb = ty + 10 + WV_THEME_H + 10 + 13, lx = px;
            if (on) {
                ud_disc(win, lx, lb - 8, 8, l.accent);
                lx += 16;
            }
            int end = ud_text_l(win, lx, lb, names[k], l.text,
                                on ? UD_BOLD : UD_SANS, WV_LABEL_PX);
            if (k == 2 && end + 40 < cx + cwid)
                ud_text_l(win, end, lb, " \xC2\xB7 Linen by day", l.dim, UD_SANS,
                          12);
            hot(cx, ty, cwid, ch2, A_SET, 0, "theme", values[k]);
        }
        y = ty + 10 + WV_THEME_H + 10 + 18 + 8 + 26;

        wv_group(x0, y + 12, "THREAD COLOUR");
        static const char *const dyes[6] = { "Indigo", "Woad", "Weld",
            "Saffron", "Madder", "Cochineal" };
        static const char *const dye_values[6] = { "indigo", "woad", "weld",
            "saffron", "madder", "cochineal" };
        static const int dye_ink[6] = { UD_INDIGO, UD_WOAD, UD_WELD,
            UD_SAFFRON, UD_MADDER, UD_COCHINEAL };
        const char *thread = setting("thread");
        if (!thread[0])
            thread = "indigo";
        int dx = x0, dy = y + 24;
        for (int k = 0; k < 6; k++) {
            int lw = ud_width_l(dyes[k], UD_SANS, 12);
            int cellw = lw > WV_DYE ? lw : WV_DYE;
            int cx = dx + (cellw - WV_DYE) / 2;
            int on = same(thread, dye_values[k]);
            if (on) {
                ud_disc(win, cx, dy, WV_DYE, l.dark ? 0xFFFFFF : l.text);
                ud_disc(win, cx + 3, dy + 3, WV_DYE - 6, l.bg);
            }
            ud_disc(win, cx + 6, dy + 6, WV_DYE - 12, l.dye[dye_ink[k]]);
            ud_text_mid_l(win, dx, dy + WV_DYE + 4, cellw, 16, dyes[k],
                          on ? (l.dark ? 0xFFFFFF : l.text) : l.dim, UD_SANS,
                          12);
            hot(dx, dy, cellw, WV_DYE + 20, A_SET, 0, "thread", dye_values[k]);
            dx += cellw + 16;
        }
        ud_text_l(win, dx + 12, dy + 13, "The one colour for focus: the",
                  l.dim, UD_SANS, WV_LABEL_PX);
        ud_text_l(win, dx + 12, dy + 32, "selvedge, the loom, the knot by",
                  l.dim, UD_SANS, WV_LABEL_PX);
        ud_text_l(win, dx + 12, dy + 51, "what you chose.", l.dim, UD_SANS,
                  WV_LABEL_PX);
    }
    /* the rows: on the card */
    int ry = pane_y0 + 330;
    row_name(ry, "Wallpaper file");
    field(ry + CTRL_DY, F_WALL);
    note(ry + ROW_H + 8, "Read from the system root; Paint's Wall button makes one.");
}

static void draw_section_of(int i)
{
    switch (i) {
    case SEC_WIFI:    draw_wifi(); break;
    case SEC_BT:      draw_bluetooth(); break;
    case SEC_NET:     draw_network(); break;
    case SEC_SOUND:   draw_sound(); break;
    case SEC_GENERAL: draw_general(); break;
    case SEC_LOOK:    if (weave()) draw_look_weave(); else draw_look(); break;
    case SEC_DESK:    draw_desk(); break;
    case SEC_DISPLAY: draw_display(); break;
    case SEC_LOCK:    draw_lockscreen(); break;
    case SEC_MOUSE:   draw_mouse(); break;
    case SEC_FILES:   draw_files(); break;
    case SEC_REGION:  draw_region(); break;
    case SEC_DEVICES: draw_devices(); break;
    case SEC_UPDATES: draw_updates(); break;
    default:          draw_about(); break;
    }
}

static void draw(void)
{
    ud_look(&l);
    load();
    fields_from_settings();
    nhot = 0;
    ulocale_window_title(win, "Settings", "Ustawienia");

    int wv = weave();
    pane_x = wv ? WV_CARD_X + WV_CARD_PAD : PANE_X;
    pane_y0 = wv ? WV_PANE_Y0 : PANE_Y0;
    pane_dy = pane_y0 - PANE_Y0;
    info_h = wv ? WV_INFO_H : INFO_H;

    /* Asked of the kernel before the window is cleared: the compositor
       shows the window as it is at any moment, and what is slow between
       the clearing and the drawing is seen as a blank - the Devices
       page blinked once a second */
    if (section == SEC_DEVICES)
        load_devices();

    /* One background for both halves, a line between them: the window
       stays the theme's window colour, which is how other programs and
       the desktop's tests tell a window's body from its title bar */
    ud_fill(win, 0, 0, cw, ch, l.bg);
    if (wv) {
        wv_draw_side();
        ud_text_l(win, WV_CARD_X, WV_HEAD_BASE, sections[section], l.text,
                  UD_BOLD, WV_HEAD_PX);
        ud_text_l(win, WV_CARD_X, WV_SUB_BASE, wv_sub[section], l.dim,
                  UD_SANS, WV_LABEL_PX);
        /* where the rows are, from a first pass that draws nowhere; the
           card under them; then the rows */
        int keep = nhot;
        wv_dry = 1;
        wv_nrows = 0;
        wv_top_y = 1 << 30;
        wv_bot_y = -1;
        ud_clip(win, cw + 50, ch + 50, 1, 1);
        draw_section_of(section);
        ud_unclip(win);
        wv_dry = 0;
        nhot = keep;
        wv_note_delta = 0;
        wv_card();
        draw_section_of(section);
    } else {
        ud_fill(win, SIDE_W, 12, 1, ch - 24, l.line);
        ud_text_l(win, 16, HEAD_BASE, "Settings", l.text, UD_BOLD, 16);
        for (int i = 0; i < SEC_N; i++) {
            int y = SIDE_Y0 + i * SIDE_H;
            if (i == section)
                ud_round(win, 6, y + 1, SIDE_W - 12, SIDE_H - 2, 6, l.accent);
            /* The square with its picture, the way a Mac marks each one */
            int iy = y + (SIDE_H - ICON) / 2;
            ud_round(win, 12, iy, ICON, ICON, 4, section_colour[i]);
            section_icon(i, 12, iy, section_colour[i]);
            ud_text_l(win, SIDE_TEXT_X, ud_baseline(y, SIDE_H, UD_PX),
                      sections[i], i == section ? l.on_accent : l.text,
                      UD_SANS, UD_PX);
            if (group_ends(i) && i < SEC_N - 1)
                ud_fill(win, 14, y + SIDE_H, SIDE_W - 28, 1, l.line);
            hot(0, y, SIDE_W, SIDE_H, A_SECTION, i, (const char *)0,
                (const char *)0);
        }
        ud_text_l(win, pane_x, HEAD_BASE, sections[section], l.text, UD_BOLD,
                  16);
        draw_section_of(section);
    }

    /* What became of the last change - always in the same place, so it
       is not looked for */
    int nb = ch - NOTE_DY;
    if (said == 1)
        ud_text_l(win, pane_x, nb, "Saved", l.good, UD_BOLD, UD_PX);
    else if (said == 2)
        ud_text_l(win, pane_x, nb,
                  "Changed until the machine stops (no disk)", l.dim, UD_BOLD,
                  UD_PX);
    else if (said == -1)
        ud_text_l(win, pane_x, nb, "NOT changed (wrong password)", l.danger,
                  UD_BOLD, UD_PX);
    else if (said == -2)
        ud_text_l(win, pane_x, nb, "NOT changed (not a value it takes)",
                  l.danger, UD_BOLD, UD_PX);

    if (wifi_sheet && section == SEC_WIFI)
        draw_wifi_sheet();

    if (asking) {
        /* The password: dots, not what was typed - the person needs to
           see that the keys arrive, and nothing more */
        int px = pane_x + (cw - pane_x - PASS_W) / 2 - 10;
        int py = (ch - PASS_H) / 2;
        ud_fill_a(win, 0, 0, cw, ch, 0x000000, l.dark ? 110 : 70);
        ud_round(win, px, py, PASS_W, PASS_H, 10, l.field);
        ud_ring(win, px, py, PASS_W, PASS_H, 10, l.line);
        const char *password_message = "Changing settings needs admin";
        if (update_auth_pending == UPDATE_ROLLBACK)
            password_message = "Restoring the previous system needs admin";
        else if (update_auth_pending == UPDATE_INSTALL)
            password_message = "Installing an update needs admin";
        ud_text_l(win, px + 14, py + 24, password_message,
                  l.text, UD_BOLD, UD_PX);
        ud_round(win, px + 14, py + 36, PASS_W - 28, CHIP_H, 6, l.bg);
        ud_ring(win, px + 14, py + 36, PASS_W - 28, CHIP_H, 6, l.accent);
        int x = ud_text_l(win, px + 22,
                          ud_baseline(py + 36, CHIP_H, UD_PX), "Password:",
                          l.dim, UD_SANS, UD_PX) + 8;
        for (int i = 0; i < plen && x < px + PASS_W - 24; i++, x += 9)
            ud_disc(win, x, py + 45, 6, l.text);
        ud_text_l(win, px + 14, py + PASS_H - 14,
                  "Enter confirms, Escape gives up", l.dim, UD_SANS, 11);
    }
}

static void click(int x, int y)
{
    for (int i = nhot - 1; i >= 0; i--) {
        struct hot *t = &hots[i];
        if (x < t->x || x >= t->x + t->w || y < t->y || y >= t->y + t->h)
            continue;
        if (t->act != A_FOCUS)
            focus = -1;
        if (t->act != A_FIND)
            wv_finding = 0;
        switch (t->act) {
        case A_SECTION:
            if (section != t->arg)
                said = 0;
            section = t->arg;
            dev_open = -1;
            print("[settings] at ");
            print(sections[section]);
            print("\n");
            break;
        case A_FIND:
            wv_finding = 1;
            break;
        case A_SET:
            apply(t->name, t->value);
            break;
        case A_TOGGLE:
            apply(t->name, same(setting(t->name), "1") ? "0" : "1");
            break;
        case A_FOCUS:
            focus = t->arg;
            break;
        case A_SAVE:
            apply(field_setting[t->arg], fields[t->arg]);
            break;
        case A_VOLUME: {
            int v = (x - t->x - 9) * 100 / (SLIDER_W - 18);
            sys_snd_set(v < 0 ? 0 : v > 100 ? 100 : v, 0);
            break;
        }
        case A_BRIGHT: {
            int v = (x - t->x - 9) * 100 / (SLIDER_W - 18);
            sys_backlight(v < 0 ? 0 : v > 100 ? 100 : v);
            break;
        }
        case A_MUTE:
            sys_snd_set(-1, snd.muted ? 0 : 1);
            break;
        case A_BEEP:
            sys_snd_beep(440, 200);
            break;
        case A_BT_SEARCH:
            sys_bt(BT_SEARCH, (struct bt_info *)0);
            break;
        case A_BT_PICK:
            bt_pick = t->arg;
            copy(bt_pick_addr, bti.dev_addr[t->arg], sizeof(bt_pick_addr));
            break;
        case A_BT_PAIR:
            sys_bt_arg(BT_PAIR, (int64_t)(uintptr_t)bt_pick_addr);
            break;
        case A_BT_YES:
        case A_BT_NO:
            sys_bt_arg(BT_ANSWER, t->act == A_BT_YES);
            break;
        case A_BT_FORGET:
            sys_bt_arg(BT_FORGET, (int64_t)(uintptr_t)bt_pick_addr);
            break;
        case A_WIFI_SEARCH:
            sys_wifi(WIFI_SEARCH, (struct wifi_info *)0);
            break;
        case A_WIFI_PICK:
            wifi_open(t->arg);
            break;
        case A_WIFI_JOIN:
            wifi_join();
            break;
        case A_WIFI_CANCEL:
            wifi_close();
            break;
        case A_WIFI_FORGET:
            wifi_forget();
            break;
        case A_WIFI_SHOW:
            wifi_show = !wifi_show;
            focus = F_WIFIPW;           /* the typing goes on */
            break;
        case A_WIFI_LEAVE:
            sys_wifi(WIFI_LEAVE, (struct wifi_info *)0);
            break;
        case A_DEVICE:
            dev_open = t->arg;
            break;
        case A_UNLOCK_PICK:
            unlock_pick = t->arg;
            unlock_said = 0;
            break;
        case A_UNLOCK_SAVE:
            unlock_save();
            break;
        case A_UPDATE_CHECK:
            update_start(UPDATE_CHECK);
            break;
        case A_UPDATE_INSTALL:
            if (update_allowed && update_available) {
                if (sys_level() == LEVEL_ADMIN) {
                    update_start(UPDATE_INSTALL);
                } else {
                    update_auth_pending = UPDATE_INSTALL;
                    asking = 1;
                    plen = 0;
                    said = 0;
                }
            }
            break;
        case A_UPDATE_ROLLBACK:
            if (update_allowed) {
                if (sys_level() == LEVEL_ADMIN) {
                    update_start(UPDATE_ROLLBACK);
                } else {
                    update_auth_pending = UPDATE_ROLLBACK;
                    asking = 1;
                    plen = 0;
                    said = 0;
                }
            }
            break;
        }
        return;
    }
    focus = -1;
    wv_finding = 0;
}

static void key(char c)
{
    if (wifi_sheet && section == SEC_WIFI) {
        wifi_key(c);
        return;
    }
    if (wv_finding) {
        /* Find a setting: the sections narrow as it is typed; Enter
           opens the first that is left, Escape lets it go */
        if (c == '\n' || c == '\r') {
            wv_finding = 0;
            for (int i = 0; i < SEC_N; i++)
                if (wv_matches(i)) {
                    section = i;
                    dev_open = -1;
                    said = 0;
                    print("[settings] at ");
                    print(sections[i]);
                    print("\n");
                    break;
                }
        } else if (c == KEY_PASTE) {
            wv_finding = 0;
            wv_flen = 0;
            wv_find[0] = 0;
        } else if (c == '\b') {
            if (wv_flen)
                wv_find[--wv_flen] = 0;
        } else if (c >= 0x20 && c < 0x7F && wv_flen < (int)sizeof(wv_find) - 1) {
            wv_find[wv_flen++] = c;
            wv_find[wv_flen] = 0;
        }
        if (wv_flen) {
            print("[settings] find ");
            print(wv_find);
            print(":");
            for (int i = 0; i < SEC_N; i++)
                if (wv_matches(i)) {
                    print(" ");
                    print(sections[i]);
                }
            print("\n");
        }
        return;
    }
    if (asking) {
        /* Everything typed now is the password */
        if (c == '\n' || c == '\r') {
            try_password();
        } else if (c == KEY_PASTE) {       /* Escape, the same code */
            asking = 0;
            plen = 0;
            update_auth_pending = 0;
        } else if (c == '\b') {
            if (plen > 0)
                pass[--plen] = 0;
        } else if (c >= 0x20 && c < 0x7F && plen < (int)sizeof(pass) - 1) {
            pass[plen++] = c;
        }
        return;
    }
    if (focus >= 0) {
        char *f = fields[focus];
        int n = len(f);
        /* a setting's value fits the configuration; a password, 63 */
        int room = focus == F_WIFIPW ? FIELD_MAX : CFG_VAL_MAX;
        if (c == '\n' || c == '\r') {
            int was = focus;
            focus = -1;
            if (!field_setting[was])
                unlock_save();         /* the lock's two: Enter is Save */
            else
                apply(field_setting[was], fields[was]);
        } else if (c == KEY_COPY) {
            if (n && field_setting[focus])   /* never a secret */
                sys_clip_set(f, (uint32_t)n);
        } else if (c == KEY_PASTE) {
            char got[CLIP_MAX + 1];
            int k = (int)sys_clip_get(got, sizeof(got));
            for (int i = 0; i < k && n < room - 1; i++)
                if (got[i] >= 0x20 && got[i] < 0x7F)
                    f[n++] = got[i];
            f[n] = 0;
        } else if (c == '\b') {
            if (n > 0)
                f[n - 1] = 0;
        } else if (c >= 0x20 && c < 0x7F && n < room - 1) {
            f[n] = c;
            f[n + 1] = 0;
        }
        return;
    }
    /* No field: the arrows walk the sections */
    if (c == (char)KEY_DOWN && section < SEC_N - 1) {
        section++;
        said = 0;
    } else if (c == (char)KEY_UP && section > 0) {
        section--;
        said = 0;
    }
}

void _start(int argc, char **argv)
{
    /* `gsettings --section NAME` opens at that section - Find opens a
       setting so - by the name its list shows */
    for (int i = 1; i + 1 < argc; i++) {
        if (!same(argv[i], "--section"))
            continue;
        for (int k = 0; k < SEC_N; k++)
            if (same(argv[i + 1], sections[k])) {
                section = k;
                print("[settings] opened at ");
                print(sections[k]);
                print("\n");
            }
    }
    update_allowed = sys_update_allowed() == 1;
    const char *title = ulocale_language_polish() ? "Ustawienia" : "Settings";
    /* Under Weave the design's window: the wider side, the heading and
       the card need the room */
    ud_look(&l);
    if (pu_weave(&l)) {
        static const int sz[2][2] = { { WV_W, WV_H }, { WV_W1, WV_H1 } };
        for (int i = 0; i < 2 && win < 0; i++) {
            win = (int)win_create(sz[i][0], sz[i][1], title);
            cw = sz[i][0];
            ch = sz[i][1];
        }
        if (win >= 0) {
            print("[settings] weave ");
            print_dec((uint32_t)cw);
            print(" ");
            print_dec((uint32_t)ch);
            print("\n");
        }
    }
    if (win < 0) {
        win = (int)win_create(W0, H0, title);
        cw = W0;
        ch = H0;
    }
    if (win < 0)
        sys_exit(1);
    load();
    draw();

    int ticks = 0;
    for (;;) {
        struct win_event ev;
        int again = 0;
        while (win_poll(win, &ev) == 1) {
            again = 1;
            if (ev.type == WEV_CLOSE)
                sys_exit(0);
            if (ev.type == WEV_SIZE) {
                cw = ev.x;
                ch = ev.y;
            } else if (ev.type == WEV_CLICK) {
                if (!asking)
                    click(ev.x, ev.y);
            } else if (ev.type == WEV_KEY) {
                key((char)ev.val);
            } else if (ev.type == WEV_SCROLL && section == SEC_DEVICES &&
                       dev_open < 0) {
                dev_top -= ev.val;      /* draw_devices() keeps it in range */
            } else if (ev.type == WEV_SCROLL && section == SEC_BT) {
                bt_top -= ev.val;       /* and draw_bluetooth() this */
            } else if (ev.type == WEV_SCROLL && section == SEC_WIFI &&
                       !wifi_sheet) {
                wifi_top -= ev.val;     /* and draw_wifi_driver() this */
            }
        }
        if (update_poll())
            again = 1;
        /* The figures move by themselves (the uptime, the memory, the
           address once DHCP answers) and a setting may be changed from
           the shell: a redraw a second keeps them true */
        if (++ticks >= 12) {
            ticks = 0;
            again = 1;
        }
        if (again)
            draw();
        sys_sleep(80);
    }
}
