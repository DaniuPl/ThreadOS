/* The ThreadOS graphical desktop - a simple compositor
 *
 * It runs as a kernel thread: in a loop it redraws the whole frame
 * into the drawing buffer (background -> bar -> windows -> dock ->
 * cursor), hands it to the screen and gives up the CPU for ~30 ms.
 * Only the rows that changed cross over to the screen (see video.c),
 * so a frame that is drawn again identically costs the bus nothing.
 *
 * What it looks like is in kernel/include/look.h: a menu bar of glass
 * along the top, windows with round corners on soft shadows and their
 * three buttons as coloured lights, and a dock at the bottom that
 * starts programs and holds the open windows. The soft edges are
 * kernel/gfx.c's, the letters kernel/uitext.c's, and the background,
 * unless a picture is chosen, kernel/aurora.c's.
 */

#include <stdint.h>
#include "include/bootsplash.h"
#include "include/desktop.h"
#include "include/prog.h"
#include "include/video.h"
#include "include/vga.h"
#include "include/mouse.h"
#include "include/task.h"
#include "include/heap.h"
#include "include/string.h"
#include "include/font8x8.h"
#include "include/uitext.h"
#include "include/gfx.h"
#include "include/look.h"
#include "include/aurora.h"
#include "include/acpi.h"
#include "include/io.h"
#include "include/keyboard.h"
#include "include/kbdmap.h"
#include "include/exec.h"
#include "include/fs.h"
#include "include/io.h"
#include "include/config.h"
#include "include/locale.h"
#include "include/initrd.h"
#include "include/rtc.h"
#include "include/printk.h"
#include "include/pmm.h"
#include "include/pit.h"
#include "include/user.h"
#include "include/smp.h"
#include "include/backlight.h"
#include "include/suspend.h"
#include "include/hda.h"
#include "include/sound.h"
#include "include/spinlock.h"
#include "include/bt.h"
#include "include/net.h"
#include "include/netdev.h"
#include "include/iwlwifi.h"
#include "include/uvc.h"
#include "include/mark.h"
#include "include/fonts.h"
#include "include/weave.h"
#include "include/power.h"
#include "include/welcome.h"
#include "../user/usched.h"
#include "../kernel64/task64.h"
#define desktop_uid task64_uid
#define desktop_kill_uid task64_kill_uid

/* Palette indices.
 *
 * The desktop itself now draws in real colours. The palette is still
 * set, for two reasons: every program draws its window in palette
 * indices, and those indices have meant these colours since the first
 * window was opened - and on a screen of two hundred and fifty six
 * colours, which this machine falls back to when there is no
 * framebuffer, the palette is all there is.
 */
#define COL_BLACK  0
#define COL_TITLE  3      /* the accent (blue) */
#define COL_WHITE  4
#define COL_DESK   6      /* the desktop background */
#define COL_BAR    7      /* light grey */
#define COL_WIN    8      /* the window background (grey) */
#define COL_TBBTN  9      /* dark grey */
#define COL_ICON   10     /* orange */
#define COL_LINE     11   /* the line between one surface and the next */
#define COL_WIN_HI   12   /* a lighter surface */
#define COL_TITLE_OFF 13  /* a window without focus, in 256 colours */
#define COL_TBBTN_OFF 14  /* a quiet grey */
#define COL_DIM      15   /* text without weight */
#define COL_ICON_LO  16

/* The background in 256 colours: sixteen bands darkening towards the
   floor, sixteen entries. On a screen of real colours the slope is
   smooth and these are not used. */
#define COL_DESK0    20
#define COL_DESK_N   16

/* The colours in use: one of the two sets in look.h */
static const struct look look_dark = LOOK_OF(DARK);
static const struct look look_light = LOOK_OF(LIGHT);
static struct look L = LOOK_OF(DARK);
/* Weave's two (kernel/include/look.h): Night and Linen */
static const struct look look_night = LOOK_OF(NIGHT);
static const struct look look_linen = LOOK_OF(LINEN);

/* The programs the dock starts: what each is called, what it runs and
 * which of the pictures below it wears.
 *
 * The list of them used to be this array and nothing else - programs
 * decided when the kernel was built. It is now a file on the disk (see
 * icons_read_list), and this array is what a machine without that
 * file gets. */
#define ICON_MAX 12
struct icon {
    const char *label;
    const char *app;
    int art;                   /* which picture */
    char store[2][24];         /* room for a label and a name read from
                                  the disk - the built-in ones point at
                                  their own literals */
};
/* The browser is the litehtml one (apps/browser), in the initrd as
   "web"; gweb, the older one in C, is still there to be run by name.
   Where the system has WebKit (apps64.img), the Web tile starts its
   browser instead (desktop_spawn_app). */
#define WEB_APP "web"
#define WEBKIT_APP "weft"
#define ART_N      28
#define ART_LETTER 14
#define ART_TRASH  15
/* Pictures drawn later than the letter and the waste bin come after
   them: desktop.icons names pictures by number, and a number a file
   already uses keeps its meaning */
#define ART_CODE   16
#define ART_USERS  17
#define ART_IMAGE  18
#define ART_GALLERY 19
#define ART_CAMERA 20
#define ART_RECORDER 21
#define ART_FIND   22
#define ART_NOTES  23
#define ART_MEND   24
#define ART_SKEIN  25
#define ART_MARKET 26
#define ART_FORMAT 27
/* The time is on the bar, so the clock is not in the dock; it and the
   demonstration program stay in the menu, with everything else */
static struct icon icons[ICON_MAX] = {
    {"Files", "gfiles", 2, {{0}}},
    {"Monitor", "gmon", 3, {{0}}},
    {"Term", "gterm", 4, {{0}}},
    {"Web", WEB_APP, 5, {{0}}},
    {"Settings", "gsettings", 6, {{0}}},
    {"Editor", "gedit", 7, {{0}}},
    {"Tasks", "gtasks", 8, {{0}}},
    {"Code", "gcode", ART_CODE, {{0}}},
};
static int icon_n = 8;         /* how many of them there are */

static int work_top(void);

struct desktop_item {
    char name[32];
    uint32_t size;
    int is_dir;
    int dir_index;
    int x, y;
};

#define DESKTOP_ITEM_MAX 32
static struct desktop_item desktop_items[DESKTOP_ITEM_MAX];
static int desktop_item_n;
static int desktop_selected = -1;
static int desktop_last = -1;
static int desktop_drag_icon = -1;
static uint32_t desktop_last_click;
static char desktop_owner[32];
static int desktop_shortcut_pos[3][2] = {
    { -1, -1 }, { -1, -1 }, { -1, -1 }
};

static int desktop_home_path(char *out, int cap)
{
    const char *name = user_current_name();
    if (!name || !name[0])
        name = "guest";
    int p = 0;
    const char *prefix = "/home/";
    while (*prefix && p < cap - 1)
        out[p++] = *prefix++;
    while (*name && p < cap - 1)
        out[p++] = *name++;
    out[p] = '\0';
    return p < cap - 1;
}

static int path_append(char *out, int cap, const char *path,
                       const char *name)
{
    int p = 0;
    while (*path && p < cap - 1)
        out[p++] = *path++;
    if (p == 0 || out[p - 1] != '/') {
        if (p >= cap - 1)
            return 0;
        out[p++] = '/';
    }
    while (*name && p < cap - 1)
        out[p++] = *name++;
    if (*name)
        return 0;
    out[p] = '\0';
    return 1;
}

static int desktop_read_items(void)
{
    /* a name as long as a directory may hold: a shorter buffer here
       was overrun by a file on the Desktop with a long name */
    char home[64], path[80], name[FS_NAME_LEN + 1];
    const char *owner = user_current_name();
    uint64_t size;
    int is_dir, dir;
    if (!owner || !owner[0])
        owner = "guest";
    int owner_changed = strcmp(desktop_owner, owner) != 0;
    if (owner_changed) {
        for (int i = 0; i < 3; i++)
            desktop_shortcut_pos[i][0] = desktop_shortcut_pos[i][1] = -1;
        desktop_item_n = 0;
        desktop_drag_icon = -1;
        int i = 0;
        while (owner[i] && i < (int)sizeof(desktop_owner) - 1) {
            desktop_owner[i] = owner[i];
            i++;
        }
        desktop_owner[i] = '\0';
        desktop_selected = desktop_last = -1;
    }
    struct desktop_item previous[DESKTOP_ITEM_MAX];
    int previous_n = desktop_item_n;
    for (int i = 0; i < previous_n; i++)
        previous[i] = desktop_items[i];
    desktop_item_n = 0;
    if (!desktop_home_path(home, sizeof(home)) ||
        !path_append(path, sizeof(path), home, "Desktop") ||
        fs_chdir(FS_ROOT, path, &dir) < 0)
        return owner_changed;
    for (int i = 0; i < 128 && desktop_item_n < DESKTOP_ITEM_MAX; i++) {
        if (!fs_readdir(dir, i, name, &size, &is_dir))
            break;
        if (name[0] == '.')
            continue;
        struct desktop_item *item = &desktop_items[desktop_item_n++];
        int n = 0;
        while (name[n] && n < (int)sizeof(item->name) - 1) {
            item->name[n] = name[n];
            n++;
        }
        item->name[n] = '\0';
        item->size = size;
        item->is_dir = is_dir;
        item->dir_index = i;
        int cols = video_w() / 88;
        if (cols < 1)
            cols = 1;
        if (cols > 6)
            cols = 6;
        int icon_index = desktop_item_n + 2;
        item->x = 10 + (icon_index % cols) * 88;
        item->y = work_top() + 8 + (icon_index / cols) * 72;
        for (int old = 0; old < previous_n; old++) {
            if (!strcmp(item->name, previous[old].name)) {
                item->x = previous[old].x;
                item->y = previous[old].y;
                break;
            }
        }
    }
    return owner_changed;
}

/* The programs that come with the system, by the name they run under:
   the picture each wears and what a person calls it - for a program
   that is not in the dock, say one started from the menu */
static const struct { const char *app, *label; int art; } known_apps[] = {
    { "guiapp", "App", 0 }, { "gclock", "Clock", 1 },
    { "gfiles", "Files", 2 }, { "gmon", "Monitor", 3 },
    { "gterm", "Term", 4 }, { WEB_APP, "Web", 5 },
    { "gsettings", "Settings", 6 }, { "gedit", "Editor", 7 },
    { "gtasks", "Tasks", 8 }, { "gmikser", "Mixer", 9 },
    { "gappear", "Appearance", 10 }, { "gcalc", "Calculator", 11 },
    { "gcal", "Calendar", 12 }, { "gpaint", "Paint", 13 },
    { "gcode", "Code", ART_CODE }, { "gusers", "Accounts", ART_USERS },
    { "ggallery", "Gallery", ART_GALLERY },
    { "gcamera", "Camera", ART_CAMERA },
    { "grecord", "Recorder", ART_RECORDER },
    /* ProtonUI v2's catalogue: the palette is the Weave design's swatch */
    { "gswatch", "Swatch", 10 },
    /* one field for everything on the machine */
    { "gfind", "Find", ART_FIND },
    { "gnotes", "Notes", ART_NOTES },
    /* the backup, on a stick */
    { "gmend", "Mend", ART_MEND },
    /* the music player */
    { "gskein", "Skein", ART_SKEIN },
    /* the apps made for ThreadOS */
    { "gmarket", "Market", ART_MARKET },
    /* a stick or a card made empty */
    { "gformat", "Format", ART_FORMAT },
};
#define KNOWN_N ((int)(sizeof(known_apps) / sizeof(known_apps[0])))

/* Where the program is in known_apps[], or -1 */
static int known_of_app(const char *app)
{
    for (int k = 0; k < KNOWN_N; k++)
        if (!strcmp(app, known_apps[k].app))
            return k;
    return -1;
}

/* Programs that are not started from the menu or the search - another
   program opens them, or a person who knows the name - but whose window
   still wants its own picture in the dock rather than a letter */
static const struct { const char *app, *label; int art; } other_apps[] = {
    { "gimg", "Picture", ART_IMAGE },
    { "gweb", "Browser", 5 },          /* the older browser: a globe too */
};
#define OTHER_N ((int)(sizeof(other_apps) / sizeof(other_apps[0])))

static int other_of_app(const char *app)
{
    for (int k = 0; k < OTHER_N; k++)
        if (!strcmp(app, other_apps[k].app))
            return k;
    return -1;
}

/* The package whose program this is, or none: a package names the
   program that starts it, and what it is called and wears */
static const struct package *package_of_app(const char *app)
{
    for (int i = 0; i < package_count(); i++)
        if (!strcmp(package_at(i)->exec, app))
            return package_at(i);
    return (const struct package *)0;
}

static int package_art(const struct package *p)
{
    return p->art >= 0 && p->art < ART_N ? p->art : ART_LETTER;
}

static const char *package_label(const struct package *p)
{
    return locale_is_polish() && p->name_pl[0] ? p->name_pl : p->name;
}

/* A program nobody gave a picture wears its first letter */
static int art_of_app(const char *app)
{
    int k = known_of_app(app);
    if (k >= 0)
        return known_apps[k].art;
    k = other_of_app(app);
    if (k >= 0)
        return other_apps[k].art;
    const struct package *p = package_of_app(app);
    return p ? package_art(p) : ART_LETTER;
}

static const char *label_of_app(const char *app)
{
    int k = known_of_app(app);
    if (k >= 0)
        return known_apps[k].label;
    k = other_of_app(app);
    if (k >= 0)
        return other_apps[k].label;
    const struct package *p = package_of_app(app);
    return p ? package_label(p) : app;
}

#define ICON_N icon_n

static int icon_of_app(const char *app)
{
    for (int k = 0; k < ICON_N; k++) {
        const char *a = icons[k].app, *b = app;
        while (*a && *a == *b) {
            a++;
            b++;
        }
        if (*a == *b)
            return k;
    }
    return -1;
}

/* Which picture belongs to which running program.
 *
 * A window knows the process that owns it and nothing else - not what
 * was clicked to start it. So the desktop remembers, when it launches
 * something, which icon it came from; the window created a moment
 * later by that process takes the same picture. Nothing else can
 * connect the two: the compositor sees a pid, and the dock's tiles are the
 * only place where a program has a face.
 */
#define LAUNCH_MAX 16
static struct { int pid; int icon; int art; } launched[LAUNCH_MAX];
static int launch_next;

/* 'icon' is the dock's tile it came from, or -1 when it came from the
   menu; 'art' is the picture either way */
static void remember_launch(int pid, int icon, int art)
{
    if (pid < 0)
        return;
    launched[launch_next].pid = pid;
    launched[launch_next].icon = icon;
    launched[launch_next].art = art;
    launch_next = (launch_next + 1) % LAUNCH_MAX;
}

/* When each program was last started from the dock: its tile hops
   for a moment, which is how a click that takes a second to show a
   window is seen to have been heard */
#define HOP_FRAMES 16
static uint32_t hop_at[ICON_MAX];
static int hop_set[ICON_MAX];

/* The tile a program was started from, or -1 */
static int icon_of_pid(int pid)
{
    for (int i = 0; i < LAUNCH_MAX; i++)
        if (launched[i].pid == pid)
            return launched[i].icon;
    return -1;
}

/* The picture a program was started with, or -1 */
static int art_of_pid(int pid)
{
    for (int i = 0; i < LAUNCH_MAX; i++)
        if (launched[i].pid == pid)
            return launched[i].art;
    return -1;
}

/* The file that says which programs the dock starts: one line each,
 *
 *     program  label  picture-number
 *
 * and nothing else. Lines that do not parse are passed over, an empty
 * or missing file leaves the built-in dock (icons[] above) - a dock
 * with nothing in it would be a machine with nothing to click, and that
 * is not something a broken line should be able to do.
 *
 * It is plain text on purpose, like everything else the system keeps:
 * it can be read with 'cat' and written in the text editor, or with the
 * kernel shell's 'write'. It is read when the desktop starts, before
 * anybody has signed in, so it is one of the files every account may
 * read (can_read() in kernel/fs.c).
 *
 * Writing it is another matter. A tile starts its program for whoever
 * clicks it, an administrator included, so the list is the system's
 * own: the filesystem lets only an administrator write it
 * (system_file() in kernel/fs.c), and a list on the disk that somebody
 * else owns - from before that rule, or put there by another machine -
 * is not believed. For the same reason a line names a program and not
 * a path: a path could lead into the root, where any account may leave
 * a file.
 */
#define ICON_LIST_FILE "desktop.icons"
#define ICON_LIST_MAX 512

/* UID 0 owns the machine's own files and is the first administrator,
   who cannot be removed or made a plain user */
static int uid_is_admin(int uid)
{
    char name[USER_NAME_MAX + 1];
    int id, level;
    if (uid == 0)
        return 1;
    for (int i = 0;
         user_account_info(i, name, sizeof(name), &id, &level) == 0; i++)
        if (id == uid)
            return level == USER_ADMIN;
    return 0;
}

static int icons_read_list(void)
{
    if (!fs_ready())
        return 0;

    int slot = fs_open(FS_ROOT, ICON_LIST_FILE, 0);
    if (slot < 0)
        return 0;
    int owner = fs_owner(slot);
    if (!uid_is_admin(owner)) {
        printk("[desktop] '%s' belongs to uid %d, not to an "
               "administrator: passed over\n", ICON_LIST_FILE, owner);
        return 0;
    }

    char buf[ICON_LIST_MAX];
    int n = fs_read_at(slot, 0, buf, sizeof(buf) - 1);
    if (n <= 0)
        return 0;
    buf[n] = 0;

    int count = 0;
    int i = 0;
    while (i < n && count < ICON_MAX) {
        int start = i;
        while (i < n && buf[i] != '\n')
            i++;
        int end = i;
        if (i < n)
            i++;
        if (end > start && buf[end - 1] == '\r')
            end--;

        /* Three words: the program, what to call it, which picture */
        char *word[3];
        int nw = 0;
        int k = start;
        while (k < end && nw < 3) {
            while (k < end && buf[k] == ' ')
                k++;
            if (k >= end)
                break;
            word[nw++] = &buf[k];
            while (k < end && buf[k] != ' ')
                k++;
            if (k < end)
                buf[k++] = 0;
        }
        buf[end] = 0;
        if (nw < 3 || word[0][0] == '#')
            continue;                  /* a comment, or not three words */
        int path = 0;
        for (const char *p = word[0]; *p; p++)
            path |= *p == '/';
        if (path)
            continue;                  /* a program, not a way to one */

        int art = 0;
        for (const char *p = word[2]; *p >= '0' && *p <= '9'; p++)
            art = art * 10 + (*p - '0');
        if (art >= ART_N)
            art = ART_LETTER;

        struct icon *ic = &icons[count];
        int j = 0;
        for (; word[1][j] && j < (int)sizeof(ic->store[0]) - 1; j++)
            ic->store[0][j] = word[1][j];
        ic->store[0][j] = 0;
        j = 0;
        for (; word[0][j] && j < (int)sizeof(ic->store[1]) - 1; j++)
            ic->store[1][j] = word[0][j];
        ic->store[1][j] = 0;

        ic->label = ic->store[0];
        ic->app = ic->store[1];
        ic->art = art;
        count++;
    }

    if (!count) {
        /* Said, because from the outside a list that was read and
           passed over looks just like one that was never read */
        printk("[desktop] nothing usable in '%s': the built-in dock "
               "stays\n", ICON_LIST_FILE);
        return 0;
    }
    icon_n = count;
    printk("[desktop] icons from the file '%s': %d\n", ICON_LIST_FILE, count);
    return 1;
}

/* A package installed while the desktop runs (kernel/install.c): its
   tile is added here, by the desktop's own thread, between frames -
   not by the program that installed it, in the middle of one */
static volatile int packages_changed;

void desktop_packages_changed(void)
{
    packages_changed = 1;
}

/* The application packages that ask for a tile of their own (their
   manifest's "dock yes") get one after the dock's own, in the order the
   loader brought them, while there is room - unless their program has
   one already, say because desktop.icons names it */
static void icons_add_packages(void)
{
    for (int i = 0; i < package_count() && icon_n < ICON_MAX; i++) {
        const struct package *p = package_at(i);
        if (!p->dock || icon_of_app(p->exec) >= 0)
            continue;
        struct icon *ic = &icons[icon_n];
        int j = 0;
        for (const char *c = package_label(p);
             *c && j < (int)sizeof(ic->store[0]) - 1; c++)
            ic->store[0][j++] = *c;
        ic->store[0][j] = 0;
        j = 0;
        for (const char *c = p->exec;
             *c && j < (int)sizeof(ic->store[1]) - 1; c++)
            ic->store[1][j++] = *c;
        ic->store[1][j] = 0;
        ic->label = ic->store[0];
        ic->app = ic->store[1];
        ic->art = package_art(p);
        icon_n++;
        printk("[desktop] a tile for the package %s: %s\n", p->id,
               ic->label);
    }
}

#define COL_RED    1      /* the close button */

/* An event for an application (layout matching struct win_event in user64/usys64.h) */
struct wevent {
    int32_t type;          /* 0 = none, 1 = a mouse click */
    int32_t x, y;          /* coordinates relative to the content area */
    int32_t val;           /* the button mask */
};
#define WEV_NONE  0
/* A click: 'val' is the buttons in its low bits, and from bit 8 on the
   modifiers held with it (KBD_MOD_*): Ctrl and a link is a new tab */
#define WEV_CLICK 1
#define WEV_KEY   2
/* The window is being closed - the application is being ASKED to end.
   The compositor does not drop it from under a running process: first
   it says so, and only insists if nothing happens. */
#define WEV_CLOSE 3
/* The content area has a new size; x and y carry it. Sent once, when
   the drag ends - not on every frame of it. */
#define WEV_SIZE  4

/* Dragging inside a window's content: the button went down, the
   pointer moved with it held, the button came up. x and y are in the
   content's own coordinates, as with a click.
 *
 * A click alone says WHERE something happened; these three say what
 * happened BETWEEN two places, which is what selecting text is. The
 * compositor knows nothing about selections - it reports the pointer,
 * and what that means is the application's business. */
#define WEV_PRESS   5
#define WEV_DRAG    6
#define WEV_RELEASE 7
/* The wheel turned over the window - two fingers on a touchpad, most
   of the time. 'val' is how many notches and which way: positive is
   away from the person, which on a screen means towards the top of
   the document. x and y say where the pointer was, because a list and
   the panel beside it are two things to scroll and only the pointer
   says which one was meant. */
#define WEV_SCROLL  8
/* The right button, or the middle one, clicked in the content. Not a
   WEV_CLICK: a program that knows only clicks must not take it for the
   left button. What it offers there - a menu, a link in a new window -
   is its own; val says which button (2 right, 4 middle). */
#define WEV_ALTCLICK 9
/* The look changed - light or dark: a program that asks for its
   colours (UI_LOOK) draws itself again in them */
#define WEV_LOOK    10
#define WEV_MEDIA   11          /* play (1) or pause (2), from the island */
/* A note the program sent (SYS64_NOTE) was answered: x its number,
   val 0 opened, or 1 or 2 the action clicked */
#define WEV_NOTE    12
/* The window's theme bar (SYS64_WIN_THEMEBAR) was clicked: val 0 the
   dark theme (Night), 1 the light one (Linen) */
#define WEV_THEME   13
/* The phone's (kernelarm64/winmob.c, user64/usys64.h): back, for a
   window that takes it, and two fingers' pinch. The PC sends neither:
   its back is the program's own button, its zoom the keys'. */
#define WEV_BACK    14
#define WEV_PINCH   15
/* A program's own input, for a window that asked for it (SYS64_WIN_INPUT,
   WIN_INPUT_* below) - a game's: it has to hear a key let go, and the
   pointer move with no button down, and a view turned by the hand has
   no screen edge to stop at.
   WEV_KEYDOWN, WEV_KEYUP: val the key's HID usage, x the modifiers held.
   WEV_MOVE: x, y where the pointer is in the content.
   WEV_BUTTON: val the button (1 left, 2 right, 4 middle), with
   WEV_BUTTON_DOWN when it went down, and the modifiers from bit 8; x, y
   where. WEV_MOTION: x, y how far the hand moved the pointer the window
   holds. WEV_FOCUS: val 1 the window has the keys now, 0 no more.
   WEV_LEAVE: the pointer is no longer over the window. */
#define WEV_KEYDOWN 16
#define WEV_KEYUP   17
#define WEV_MOVE    18
#define WEV_BUTTON  19
#define WEV_MOTION  20
#define WEV_FOCUS   21
#define WEV_LEAVE   22
#define WEV_BUTTON_DOWN 0x80
#define WIN_INPUT_KEYS    1
#define WIN_INPUT_POINTER 2
#define WIN_INPUT_CAPTURE 4
/* A frame can bring a window a key down, its character and a key up,
   the pointer's move, a button and a drag at once: eight was a queue
   for clicks and characters */
#define WEV_QLEN  64

struct window {
    int x, y, w, h;
    /* As long as a program may ask for (SYS64_WIN_TITLE takes 63): a
       file manager names the folder it shows, and a home's folders are
       longer than the 23 letters this used to hold. What does not fit
       the title bar is cut with an ellipsis where it is drawn. */
    char title[64];
    int used;
    int owner;             /* the owning process's pid; -1 = a kernel window */
    uint8_t *content;      /* the application's content buffer (NULL = a kernel window) */
    /* What one pixel of that buffer means. A window starts holding
       palette indices, one byte each - which is what every program
       here drew in while the screen had two hundred and fifty six
       colours. A program that has better colours to show than that
       asks for the other kind, and then a pixel is four bytes of
       0x00RRGGBB. The compositor does not care which: it composes one
       with a row copy and the other a pixel at a time. */
    int truecolour;
    /* What the program's drawing is held to (WD_CLIP), in its content's
       coordinates: a box that hides what overflows it, in a web page */
    int clip, clx, cly, clw, clh;
    uint32_t content_bytes;   /* what was taken for it, so it can go back */
    int cw, ch;            /* dimensions of the content area */
    /* ... and of the buffer, which is the panel's pixels: at a scale of
       one and a half a 300-pixel-wide window keeps 450 of them, so that
       what the program draws is drawn at the size it is shown at */
    int pcw, pch;
    int cramped;           /* no memory yet for the size it should have */
    int z;                 /* drawing order (higher = on top) */
    /* Which desktop the window belongs to. A window is only ever on
       one of them - it is not hidden on the others, it is not THERE. */
    int desk;
    int minimized;         /* is it minimised (hidden, visible on the bar) */
    /* Maximised: the window fills the room between the bar and the dock. The
       geometry it came from is kept here, because restoring it has to
       put the window back exactly where it was - not somewhere
       reasonable. */
    int maxed;
    int rx, ry, rw, rh;
    /* Full screen, as the green light makes it on a Mac: the whole
       screen, the bar and the dock out of the way until the pointer
       reaches the edge they stand at. A full window is maxed too, so
       the way back is maximising's. */
    int full;
    /* Full screen as a program asks for it (a page's video): not the
       green light's, which keeps the window's title bar - its frame and
       title bar lie just beyond the screen's edges, the content is all
       of the screen, and nothing is drawn round it. Full too. */
    int bare;
    /* The application has been asked to close and has not yet ended.
       'closing' counts down the frames it has left; when it runs out we
       stop asking - an application that does not answer must not hold
       the screen forever. */
    int closing;
    /* When the program last looked at its events (pit_ticks), and the
       longest it has lately gone between two looks - a long gap is
       forgotten an eighth with every look after it */
    uint32_t looked, look_gap;
    /* A window on its way: opening, going down into the dock or coming
       back out of it (ANIM_*), since frame 'anim_at'. What it means for
       the window happens at once - a minimised window is minimised the
       moment the light is clicked; the animation is only what the eye
       is shown of it. */
    int anim;
    uint32_t anim_at;
    /* The picture of the program the window belongs to, worked out from
       the program's name when the window was made - for a window whose
       program was not started from the dock or the menu, which would
       otherwise wear a letter. -1 = none known. */
    int art;
    /* The theme bar (SYS64_WIN_THEMEBAR): the system's two themes in
       the title bar, for a program started with --theme-bar to show
       itself in either; theme_on 0 dark, 1 light. The desktop draws it
       and moves it when clicked, so the program need only hear which. */
    int theme_bar, theme_on;
    int input;             /* WIN_INPUT_*: what of its own input it hears */
    struct wevent evq[WEV_QLEN];  /* the event queue for the application */
    int ev_head, ev_tail;
};

/* How many frames the desktop draws in a second (see "The beat"):
   everything below that is counted in frames is a time, and is written
   as one */
#define FRAME_HZ 50

/* How long an application has to end after being asked: two seconds -
   long enough for a program that is doing something else, short enough
   that a hung one does not hold the screen. */
#define CLOSE_FRAMES (2 * FRAME_HZ)
/* ...and as long again as it has lately gone between two looks at its
   events, up to ten seconds more. A game drawing in software on a busy
   machine looks once a frame, and a frame there can take three
   seconds: two would take it away in the middle of one, its world
   unsaved. A program that looked often and then stopped is still
   taken away after two. */
#define CLOSE_MORE_MAX (10 * FRAME_HZ)

/* How many application windows the compositor holds at once. */
#define MAX_WIN 12
static struct window wins[MAX_WIN];

/* Drag state: the window index and the grab (the cursor's offset
   within the window) */
static int resize_content(struct window *w);
static void toggle_max(int i);
static void toggle_full(int i);
static void close_window(int i);
static void snap_window(int i, int where);

/* Frames since the desktop started - the compositor's own clock, and
   the only one it needs: everything here happens in frames. */
static uint32_t frames;
static uint32_t bar_until;

static int drag_idx = -1;
static int desktop_drag_dx, desktop_drag_dy;
static int desktop_drag_start_x, desktop_drag_start_y;
static int desktop_drag_moved;
static int resize_idx = -1;
/* A drag INSIDE a window's content: the slot whose application is
   being dragged in, or -1. Kept apart from drag_idx, which moves the
   window itself - here the window stays put and the application is
   told where the pointer goes. */
static int content_drag = -1;
/* The window holding the pointer (WIN_INPUT_CAPTURE), or -1: the
   pointer is not drawn, and what the hand does is that window's */
static int captured = -1;
static int drag_dx, drag_dy;
/* A press on a maximised window's bar: it becomes a drag - and the
   window its own size again - only once the pointer really moves.
   Undone on the press itself, the second click of a double click
   found the window already somewhere else, under the pointer, instead
   of putting it back where it was. 1 = waiting to see; the press was
   at (unmax_mx, unmax_my). */
static int unmax_pending;
static int unmax_mx, unmax_my;
static int prev_pressed;    /* the previous left-button state - to detect a click */
/* Where the pointer was on the last pass. Drawing needs it for one
   thing only: the entry the cursor is over is drawn differently, which
   is what tells a list from a menu. */
static int mouse_x, mouse_y;
static int focus_idx = -1;  /* the window with keyboard focus */

/* The launch menu hangs under the mark at the left end of the bar.
   Right-clicking the desktop uses the separate context menu below. */
static int menu_open;
/* The entry chosen with the keys (programs first, then the system's),
   or -1 when the pointer is what chooses; and one chosen with Enter,
   which the desktop's thread acts on - the keys arrive in an interrupt */
static volatile int menu_sel = -1;
static volatile int menu_go = -1;
/* The loudness keys: what was pressed, for the desktop's thread -
   writing the setting is not an interrupt's work - and until when the
   island says how loud it is now */
/* Bumped by whatever changes what the screen shows from outside the
   desktop's own loop - a program's window, a notification, a key - so
   that a frame with nothing new in it need not be drawn (see the main
   loop). From system calls on any core and from the keyboard's
   interrupt, hence atomic. */
static volatile uint32_t scene_seq;
static void scene_changed(void)
{
    __atomic_add_fetch(&scene_seq, 1, __ATOMIC_RELAXED);
}

static volatile int vol_steps;      /* up minus down, since the last frame */
static volatile int vol_mutes;      /* Mute presses, since the last frame */
static int isl_light;               /* the island tells of brightness, not sound */
static uint32_t vol_until;
static int menu_px, menu_py;
/* The menu hangs from the mark on the bar: the bar stays and the mark
   is lit while it is open, and the mark and the Windows key close it.
   Said here and not read off menu_py == MENU_Y - a menu too long for
   the screen is moved up to the bar (menu_at), and was then taken for
   one opened somewhere else. */
static int menu_bar;
static int context_open;
static int context_px, context_py;
static int context_h(void) { return 2 * MENU_PAD + 3 * MENU_ROW; }
static const char *const context_items[] = {
    "New Folder", "New Text File", "Refresh"
};
/* The installer is deliberately NOT here. It takes the whole screen
   and everything else has to be out of reach while it runs, so it is
   started as a kiosk ('install') and not as one more window among
   somebody's other windows. */
static const char *menu_items[] = {"guiapp", "gclock", "gfiles", "gusers", WEB_APP,
                                  "gedit", "gtasks", "gmikser", "gappear",
                                  "gcalc", "gcal", "gpaint", "ggallery",
                                  "gcamera", "grecord", "gcode", "gswatch",
                                  "gfind", "gnotes", "gmend", "gskein",
                                  "gmarket", "gformat"};

/* Under a line at the bottom of the same menu: not programs but what is
   done to the session and to the machine. The three that end something
   ask first - the dots say they will, as they have on desktops for
   forty years; locking and sleeping end nothing, so they are simply
   done. */
enum { SESS_ABOUT, SESS_LOCK, SESS_SLEEP, SESS_LOGOUT, SESS_RESTART,
       SESS_SHUTDOWN, SESS_N };
static const char *const session_items[SESS_N] = {"About ThreadOS",
                                                  "Lock Screen", "Sleep",
                                                  "Log Out...",
                                                  "Restart...", "Shut Down..."};

/* --- The kiosk -----------------------------------------------------
 *
 * One program, the whole screen, and no way to anything else. This is
 * what an installer is: while a machine is being installed onto,
 * having a dock and a menu and somebody's other windows within reach
 * is not a convenience, it is a way to click something else by
 * mistake in the middle of writing to a disk.
 *
 * So in this mode the compositor draws no bar, no dock, no menu and
 * no other window, starts exactly one program and puts it in the
 * middle of an empty screen. The only thing the environment itself
 * offers is a way out of it: restarting the machine, which is what one
 * does after installing anyway.
 */
static int kiosk;
static const char *kiosk_app;
static int kiosk_launches;         /* how many times we have started it */
static int kiosk_wait;             /* frames before starting it again */
static int kiosk_gave_up;
static volatile int kiosk_leave_req;   /* KIOSK_LEAVE asked, for the next frame */
static int kiosk_tried;                /* the desktop came out of a kiosk */

#define KIOSK_BTN_W 152
#define KIOSK_BTN_H 20
#define KIOSK_TRIES 3

static int kiosk_btn_x(void) { return video_w() - KIOSK_BTN_W - 8; }
static int kiosk_btn_y(void) { return 8; }
static int kiosk_pid = -1;

/* Whether the kiosk's program has the whole screen (desktop_win_full).
   Then the screen is the program's, edge to edge - the kiosk's name for
   it and its Restart would be drawn over the program's own, and the
   program offers restarting itself (KIOSK_RESTART), except while it is
   writing a disk, which is exactly when a button that restarts the
   machine should not be there. */
static int kiosk_bare(void)
{
    for (int i = 0; i < MAX_WIN; i++)
        if (wins[i].used && wins[i].content && wins[i].bare &&
            wins[i].owner == kiosk_pid)
            return 1;
    return 0;
}
#define MENU_N ((int)(sizeof(menu_items) / sizeof(menu_items[0])))

/* Virtual desktops.
 *
 * Four of them, and a window belongs to exactly one. It is the oldest
 * answer there is to a screen that has run out of room: instead of a
 * dozen windows in one heap, four small heaps that are switched
 * between - and switching costs nothing, because nothing is drawn,
 * moved or resized. A window on another desktop keeps running and
 * keeps drawing into its own buffer; it is simply not on the screen.
 *
 * Which one is showing is drawn on the right of the menu bar, because
 * that is where a thing that is always true belongs - a person has to
 * be able to see WHERE they are without pressing anything. */
#define DESK_N 4
static int cur_desk;

/* --- the right-hand end of the bar ------------------------------------
 *
 * From the right: the clock, the four desktops, how much of the memory
 * is in use, and "show the desktop". Each has a fixed place - the
 * clock a fixed width - so nothing on the bar moves because a digit
 * changed. */
static int clock_x(void) { return video_w() - BAR_RIGHT - BAR_CLOCK_W; }
static int desk_x0(void) { return clock_x() - BAR_ITEM_GAP - DESK_N * DESK_CELL; }
static int load_x(void)  { return desk_x0() - BAR_ITEM_GAP - LOAD_W; }
static int show_x(void)  { return load_x() - BAR_ITEM_GAP - SHOW_W; }
/* The network and Bluetooth: an icon each, left of 'show the desktop' */
static int net_x(void)   { return show_x() - BAR_ITEM_GAP - STAT_W; }
static int bt_x(void)    { return net_x() - BAR_ITEM_GAP - STAT_W; }
static int cam_x(void)   { return bt_x() - BAR_ITEM_GAP - CAM_DOT_W; }
static int mic_x(void)   { return cam_x() - CAM_DOT_W; }
/* Which card hangs from the bar, if one does (draw_status_card) */
#define STAT_NONE 0
#define STAT_NET  1
#define STAT_BT   2
static int stat_open;
static volatile int bt_searching;
static int stat_scan_x, stat_scan_y;   /* the Search button, as drawn */
static int status_card_click(int mx, int my);
static int cat(char *d, int at, const char *s);
/* The mark at the left end: what opens the menu */
static int logo_w(void)
{
    return BAR_NAME_X - 4;
}

/* --- the dock -------------------------------------------------------------
 *
 * One row of tiles on glass, in the middle of the bottom edge: first
 * the programs it starts, then - after a thin line - one tile for each
 * window on this desktop. It is exactly as wide as what is in it, and
 * when that would be wider than the screen the tiles get smaller
 * rather than the dock running off the edge, where they would be drawn
 * nowhere and clickable nowhere.
 *
 * Everything that draws the dock or looks for a tile under the pointer
 * asks dock_geom(), so a tile is clickable exactly where it is drawn.
 */
#define DOCK_SLOTS (ICON_MAX + MAX_WIN)
#define TB_START   200             /* dock_hit: the taskbar's Start button */
static int taskbar_tray_click(int mx, int my);
#define DOCK_SIDE_BOTTOM 0
#define DOCK_SIDE_LEFT   1
#define DOCK_SIDE_RIGHT  2

struct dock {
    int x, y, w, h;       /* the glass */
    int tile;             /* the side of one tile, before magnification */
    int ty;               /* a bottom dock's tiles' top edge, before it */
    int n_l, n_w;         /* programs, windows */
    int side;             /* DOCK_SIDE_* */
    /* Each tile as it is drawn and clicked: its top left and its side.
       Magnified tiles are larger, and push the others along. */
    int kx[DOCK_SLOTS], ky[DOCK_SLOTS], ks[DOCK_SLOTS];
};

static int win_count(void);

/* The size the setting asks for */
static int dock_want(void)
{
    uint32_t s = config_get_num("dock", 1);
    return s == 0 ? DOCK_TILE_S : s == 2 ? DOCK_TILE_L : DOCK_TILE_M;
}

/* Where the dock stands and whether it magnifies - read with the other
   settings once a second (idle_settings), not on every geometry */
static int dock_side = DOCK_SIDE_BOTTOM;
/* The Windows style ('layout windows'): the dock is a taskbar along the
   bottom, there is no bar at the top, and a window's buttons are at the
   right end of its title bar. 0 = the Mac style everything was. */
static int ui_win;
/* Weave ('layout weave', docs/WEAVE.md): ThreadOS's own look. It stands
   where the Windows style stands - nothing at the top, the loom along
   the bottom in place of the taskbar, a window's buttons at the right -
   so ui_win is on with it and only the drawing differs: opaque cloth
   with the grain, and the window in front marked by one thread. */
static int ui_weave;
/* The title bar's height, the selvedge's in it, and the windows'
   corners: Weave's are its own */
#define TH (ui_weave ? WEAVE_TITLE_H : TITLE_H)
#define WR (ui_weave ? WEAVE_WIN_R : WIN_R)
/* Weave's loom view, the spool's launcher (draw_loom_view) */
static volatile int loom_view;
static volatile int lv_row, lv_col = -1;    /* chosen by the keys, or -1 */
static volatile int lv_go;                  /* Enter: start it, in the frame */
static void loom_view_click(int mx, int my);
static int loom_view_key(char c);
static void lv_take(void);
/* The theme in use: 1 dark (Night under Weave), 0 light (Linen) */
static int theme_dark = 1;
static int dock_magnify;
static int dock_autohide;      /* out of the way until the pointer comes */
static int bar_autohide;
/* How far magnification has come in, 0..256: it grows when the pointer
   reaches the dock and shrinks when it leaves, over a few frames */
static int dock_mag_level;
static int dock_moved;                 /* its side or size changed: relayout */
static int dock_size;                  /* as the windows were last laid out */
/* Over a full-screen window: the bar and the dock come out when the
   pointer reaches their edge, and stay while it is on them */
static int bar_peek, dock_peek;

#define DOCK_MAG_REACH 3      /* tiles either side of the pointer that grow */

/* The taskbar: one strip along the bottom, its buttons in the middle -
   Start first, then the programs, then the windows - each TB_SLOT wide
   with its picture in the middle of it */
static int tb_start_x;
static int tb_prog_x;                  /* where the first program's slot is */

/* The strip the windows keep clear of: the taskbar, or Weave's loom,
   which stands clear of the screen's edges */
static int tb_bar_h(void) { return ui_weave ? LOOM_H : TB_H; }
static int tb_top(void)
{
    return video_h() - tb_bar_h() - (ui_weave ? LOOM_GAP : 0);
}
static int tb_slot(void) { return ui_weave ? LOOM_ICON + LOOM_ICON_GAP : TB_SLOT; }
/* the right end of what is on it: the tray and the clock end there */
static int tb_right(void) { return video_w() - (ui_weave ? LOOM_SIDE : 0); }

static int here(int i);
static int launch_icon_of(const struct window *w);
static int in_rect(int x, int y, int rx, int ry, int rw, int rh);

/* Weave's loom, from its ends inwards (docs/weave/canvas/Main.dc.html):
   at the left the spool, then the field that finds anything; at the
   right the clock, the tray before it, the desktops' knots before that;
   the programs in the middle of what is left */
static int loom_left(void)   { return LOOM_SIDE + 1 + LOOM_PAD; }
static int loom_right(void)  { return video_w() - LOOM_SIDE - 1 - LOOM_PAD; }
static int loom_clock_x(void) { return loom_right() - LOOM_CLOCK_W; }
static int loom_battery(void)
{
    struct power_battery b;
    return power_battery(&b) && b.present;
}
static int loom_tray_x(void)
{
    return loom_clock_x() - LOOM_SPACE - 4 - 2 * LOOM_GLYPH - LOOM_TRAY_GAP -
           (loom_battery() ? LOOM_TRAY_GAP + LOOM_BATT_W : 0);
}
static int loom_net_x(void) { return loom_tray_x() + 4; }
static int loom_vol_x(void) { return loom_net_x() + LOOM_GLYPH + LOOM_TRAY_GAP; }
#define LOOM_KNOTS_W (DESK_N * LOOM_KNOT_D + (DESK_N - 1) * LOOM_KNOT_GAP + 8)
static int loom_knot_x(int i)
{
    return loom_tray_x() - LOOM_SPACE - LOOM_KNOTS_W + 4 +
           i * (LOOM_KNOT_D + LOOM_KNOT_GAP);
}
static int loom_find_x(void) { return loom_left() + LOOM_SPOOL + LOOM_SPACE; }
/* The field, or on a narrow screen the button it folds into: whatever
   leaves the programs their room at full size */
static int loom_find_w(int n)
{
    int room = loom_knot_x(0) - 4 - LOOM_SPACE - loom_find_x() - LOOM_SPACE;
    int need = n * (LOOM_ICON + LOOM_ICON_GAP) - LOOM_ICON_GAP + 8;
    return room - LOOM_FIND_W >= need ? LOOM_FIND_W : LOOM_FIND_H;
}

/* Weave: the windows that have a place of their own on the loom - those
   no program on it started; a window that one of them did is shown by
   that program's thread */
static int loom_own_win(int i)
{
    return here(i) && launch_icon_of(&wins[i]) < 0;
}
static int loom_wins(void)
{
    int n = 0;
    for (int i = 0; i < MAX_WIN; i++)
        n += loom_own_win(i);
    return n;
}
static int loom_win_at(int j)
{
    for (int i = 0; i < MAX_WIN; i++)
        if (loom_own_win(i) && j-- == 0)
            return i;
    return -1;
}
/* A window's tile number, as dock_hit() gives it: 100 and its place
   among the windows here */
static int tile_of_win(int wi)
{
    int t = 0;
    for (int i = 0; i < wi; i++)
        t += here(i);
    return 100 + t;
}

static void taskbar_geom(struct dock *d)
{
    if (ui_weave)
        d->n_w = loom_wins();
    int n = d->n_l + d->n_w;
    if (n > DOCK_SLOTS)
        n = DOCK_SLOTS;
    d->side = DOCK_SIDE_BOTTOM;
    if (ui_weave) {
        d->x = LOOM_SIDE;
        d->w = video_w() - 2 * LOOM_SIDE;
        d->h = LOOM_H;
        d->y = tb_top();
        tb_start_x = loom_left();
        /* the programs, centred in what the ends leave them; smaller
           when even that is not enough */
        int x0 = loom_find_x() + loom_find_w(n) + LOOM_SPACE;
        int x1 = loom_knot_x(0) - 4 - LOOM_SPACE;
        int s = LOOM_ICON, slot = LOOM_ICON + LOOM_ICON_GAP;
        if (n && n * slot - LOOM_ICON_GAP > x1 - x0) {
            slot = (x1 - x0 + LOOM_ICON_GAP) / n;
            s = slot - LOOM_ICON_GAP;
            if (s < LOOM_ICON_MIN)
                s = LOOM_ICON_MIN;
        }
        int block = n ? n * slot - (slot - s) : 0;
        tb_prog_x = x0 + (x1 - x0 - block) / 2;
        if (tb_prog_x < x0)
            tb_prog_x = x0;
        d->tile = s;
        d->ty = d->y + LOOM_ICON_Y + (LOOM_ICON - s) / 2;
        for (int k = 0; k < n; k++) {
            d->kx[k] = tb_prog_x + k * slot;
            d->ky[k] = d->ty;
            d->ks[k] = s;
        }
        return;
    }
    d->x = 0;
    d->w = video_w();
    d->h = TB_H;
    d->y = video_h() - TB_H;
    d->tile = TB_ICON;
    d->ty = d->y + (TB_H - TB_ICON) / 2;
    int x0 = (video_w() - (n + 1) * TB_SLOT) / 2;
    tb_start_x = x0;
    tb_prog_x = x0 + TB_SLOT;
    for (int k = 0; k < n; k++) {
        d->kx[k] = x0 + (k + 1) * TB_SLOT + (TB_SLOT - TB_ICON) / 2;
        d->ky[k] = d->ty;
        d->ks[k] = TB_ICON;
    }
}

static void dock_geom(struct dock *d)
{
    int want = dock_want();
    d->n_l = icon_n;
    d->n_w = win_count();
    if (ui_win) {
        taskbar_geom(d);
        return;
    }
    d->side = dock_side;
    int vert = d->side != DOCK_SIDE_BOTTOM;
    int n = d->n_l + d->n_w;
    if (n > DOCK_SLOTS)
        n = DOCK_SLOTS;
    int fixed = 2 * DOCK_PAD + (n > 0 ? (n - 1) * DOCK_GAP : 0) +
                (d->n_l && d->n_w ? DOCK_SEP - DOCK_GAP : 0);
    int room = (vert ? video_h() - BAR_H : video_w()) - 2 * DOCK_MARGIN;
    int t = want;
    if (n && fixed + n * t > room)
        t = (room - fixed) / n;
    if (t < DOCK_TILE_MIN)
        t = DOCK_TILE_MIN;
    d->tile = t;

    /* Along the dock: each tile's place before magnification, then its
       size with it - largest under the pointer, falling off over
       DOCK_MAG_REACH tiles either side - and the places again with the
       sizes the tiles now have */
    int at[DOCK_SLOTS];
    int pos = DOCK_PAD;
    for (int k = 0; k < n; k++) {
        if (d->n_l && k == d->n_l)
            pos += DOCK_SEP - DOCK_GAP;
        at[k] = pos;
        pos += t + DOCK_GAP;
    }
    int base = fixed + n * t;
    int start = vert ? BAR_H + (video_h() - BAR_H - base) / 2
                     : (video_w() - base) / 2;
    int p = vert ? mouse_y : mouse_x;
    int big = t * 7 / 4;
    for (int k = 0; k < n; k++) {
        int s = t;
        if (dock_mag_level) {
            int dist = p - (start + at[k] + t / 2);
            if (dist < 0)
                dist = -dist;
            int reach = DOCK_MAG_REACH * (t + DOCK_GAP);
            if (dist < reach) {
                int f = 256 - (dist * dist * 256) / (reach * reach);
                s = t + (big - t) * f / 256 * dock_mag_level / 256;
            }
        }
        d->ks[k] = s;
    }
    /* The glass: as long as its tiles, its thickness the setting's */
    int length = fixed;
    for (int k = 0; k < n; k++)
        length += d->ks[k];
    int thick = want + 2 * DOCK_PAD;
    int lo = vert ? BAR_H + (video_h() - BAR_H - length) / 2
                  : (video_w() - length) / 2;
    if (!vert) {
        d->w = length;
        d->h = thick;
        d->x = lo;
        d->y = video_h() - DOCK_BOTTOM - d->h;
    } else {
        d->w = thick;
        d->h = length;
        d->x = d->side == DOCK_SIDE_LEFT ? DOCK_BOTTOM
                                         : video_w() - DOCK_BOTTOM - thick;
        d->y = lo;
    }
    d->ty = d->y + DOCK_PAD + (want - t) / 2;
    /* The tiles: one after another along the glass, standing on the
       edge nearest the screen's - a magnified tile grows away from it */
    int along = lo + DOCK_PAD;
    int edge = DOCK_PAD + (want - t) / 2 + t;  /* the far side, unmagnified */
    for (int k = 0; k < n; k++) {
        if (d->n_l && k == d->n_l)
            along += DOCK_SEP - DOCK_GAP;
        int s = d->ks[k];
        if (!vert) {
            d->kx[k] = along;
            d->ky[k] = d->y + edge - s;
        } else if (d->side == DOCK_SIDE_LEFT) {
            d->kx[k] = d->x + DOCK_PAD + (want - t) / 2;
            d->ky[k] = along;
        } else {
            d->kx[k] = d->x + edge - s;
            d->ky[k] = along;
        }
        along += s + DOCK_GAP;
    }
}

/* Which tile is under the point: 0.. for the programs, 100.. for the
   windows (counted among those on this desktop), -1 for none. A tile
   takes clicks over the dock's whole thickness - and over a magnified
   tile's whole size - and half the gap on either side: a tile that has
   to be hit to the pixel is a tile that gets missed. */
static int dock_shown(void);

static int dock_hit(int mx, int my)
{
    if (!dock_shown())
        return -1;
    struct dock d;
    dock_geom(&d);
    int n = d.n_l + d.n_w;
    if (ui_weave) {
        if (my < d.y || my >= d.y + d.h)
            return -1;
        if (in_rect(mx, my, tb_start_x, d.y, LOOM_SPOOL, d.h))
            return TB_START;
        for (int k = 0; k < n && k < DOCK_SLOTS; k++)
            if (mx >= d.kx[k] - LOOM_ICON_GAP / 2 &&
                mx < d.kx[k] + d.ks[k] + LOOM_ICON_GAP / 2)
                return k < d.n_l ? k : tile_of_win(loom_win_at(k - d.n_l));
        return -1;
    }
    if (ui_win) {                  /* a whole slot takes the click */
        if (my < d.y || my >= d.y + d.h)
            return -1;
        if (mx >= tb_start_x && mx < tb_start_x + tb_slot())
            return TB_START;
        if (mx < tb_prog_x)
            return -1;
        int k = (mx - tb_prog_x) / tb_slot();
        if (k < 0 || k >= n || k >= DOCK_SLOTS)
            return -1;
        return k < d.n_l ? k : 100 + (k - d.n_l);
    }
    for (int k = 0; k < n && k < DOCK_SLOTS; k++) {
        int x0 = d.kx[k], y0 = d.ky[k], s = d.ks[k];
        int in;
        if (d.side == DOCK_SIDE_BOTTOM)
            in = mx >= x0 - DOCK_GAP / 2 && mx < x0 + s + DOCK_GAP / 2 &&
                 my >= (y0 < d.y ? y0 : d.y) && my < d.y + d.h;
        else if (d.side == DOCK_SIDE_LEFT)
            in = my >= y0 - DOCK_GAP / 2 && my < y0 + s + DOCK_GAP / 2 &&
                 mx >= d.x && mx < (x0 + s > d.x + d.w ? x0 + s : d.x + d.w);
        else
            in = my >= y0 - DOCK_GAP / 2 && my < y0 + s + DOCK_GAP / 2 &&
                 mx >= (x0 < d.x ? x0 : d.x) && mx < d.x + d.w;
        if (in)
            return k < d.n_l ? k : 100 + (k - d.n_l);
    }
    return -1;
}

/* Where windows may be put: under the bar, clear of the dock. A
   maximised window fills exactly this, and so do the halves a window
   snaps to - the bar and the dock are how a person reaches everything
   else, so a window that covered them would be one there was no way
   out of. Every other window stays inside it as well, opened, moved or
   resized: the dock is drawn above them all, and what a window has
   under it can be neither seen nor clicked. */
static int work_top(void) { return ui_win ? 0 : BAR_H; }
static int work_bottom(void)
{
    if (ui_win)
        return dock_autohide ? video_h()
                             : tb_top() - (ui_weave ? LOOM_GAP : 0);
    if (dock_side != DOCK_SIDE_BOTTOM || dock_autohide)
        return video_h();
    struct dock d;
    dock_geom(&d);
    return d.y - DOCK_BOTTOM;
}
static int work_left(void)
{
    if (ui_win || dock_side != DOCK_SIDE_LEFT || dock_autohide)
        return 0;
    struct dock d;
    dock_geom(&d);
    return d.x + d.w + DOCK_BOTTOM;
}
static int work_right(void)
{
    if (ui_win || dock_side != DOCK_SIDE_RIGHT || dock_autohide)
        return video_w();
    struct dock d;
    dock_geom(&d);
    return d.x - DOCK_BOTTOM;
}

/* A window that is being moved, no further than its room. One larger
   than that keeps its top left corner, where its title bar is. */
static void keep_in_room(struct window *w)
{
    if (w->x > work_right() - w->w)
        w->x = work_right() - w->w;
    if (w->x < work_left())
        w->x = work_left();
    if (w->y > work_bottom() - w->h)
        w->y = work_bottom() - w->h;
    if (w->y < work_top())
        w->y = work_top();
}

/* The programs stand in one column while the menu fits between the bar
   and the dock (or above the taskbar), and in two when it would not: a
   menu taller than the screen hides what is at its foot - Shut Down. */
static int menu_cols(void)
{
    int one = 2 * MENU_PAD + MENU_N * MENU_ROW + MENU_SEP + SESS_N * SESS_ROW;
    return one <= work_bottom() - work_top() ? 1 : 2;
}

static int menu_per_col(void)
{
    int c = menu_cols();
    return (MENU_N + c - 1) / c;
}

static int menu_w(void)
{
    return MENU_W * menu_cols();
}

static int menu_h(void)
{
    return 2 * MENU_PAD + menu_per_col() * MENU_ROW + MENU_SEP +
           SESS_N * SESS_ROW;
}

static int menu_item_x(int i)
{
    return menu_px + (i / menu_per_col()) * MENU_W;
}

static int menu_item_y(int i)
{
    return menu_py + MENU_PAD + (i % menu_per_col()) * MENU_ROW;
}

static int session_item_y(int i)
{
    return menu_py + MENU_PAD + menu_per_col() * MENU_ROW + MENU_SEP +
           i * SESS_ROW;
}

/* --- The right button on a dock tile -----------------------------------
 *
 * What a tile does on a click is one thing - start the program, bring
 * the window up. What else can be done with it is said by a small menu
 * over the tile: a window's tile can show it, put it away into the dock
 * or close it; a program's tile can start another one. */
static int tmenu = -1;                 /* the tile (as dock_hit()), or -1 */
static const char *const tmenu_win[] = { "Show", "Minimise", "Full Screen",
                                          "Close" };
static const char *const tmenu_app[] = { "Open" };

static int tmenu_n(int t) { return t >= 100 ? 4 : 1; }
static const char *tmenu_item(int t, int i)
{
    return t >= 100 ? tmenu_win[i] : tmenu_app[i];
}
static int tmenu_h(int t) { return 2 * MENU_PAD + tmenu_n(t) * MENU_ROW; }
static int tmenu_x(int t);
static int tmenu_y(int t);
static void tile_action(int t, int i);

/* Puts the menu somewhere it fits: never off the right-hand edge,
   never over the dock. Where it hangs from is written before the menu
   is said to be open: a key opens it on whichever core took the
   interrupt, and a frame drawn in between must not see an open menu
   that the bar does not know to be its own. */
static void menu_at(int x, int y, int from_bar)
{
    int hgt = menu_h();
    if (x + menu_w() > video_w())
        x = video_w() - menu_w();
    if (x < 0)
        x = 0;
    if (y + hgt > work_bottom())
        y = work_bottom() - hgt;
    if (y < work_top())
        y = work_top();
    menu_px = x;
    menu_py = y;
    menu_bar = from_bar;
    menu_open = 1;
}

/* The menu hung from the mark on the bar - or, in the Windows style,
   standing on the taskbar over its Start button */
static void menu_from_bar(void)
{
    if (ui_win)
        menu_at(tb_start_x, tb_top() - 8 - menu_h(), 1);
    else
        menu_at(6, MENU_Y, 1);
}

static int menu_on_bar(void)
{
    return menu_open && menu_bar;
}

static void context_at(int x, int y)
{
    int hgt = context_h();
    if (x + MENU_W > video_w())
        x = video_w() - MENU_W;
    if (x < 0)
        x = 0;
    if (y + hgt > work_bottom())
        y = work_bottom() - hgt;
    if (y < work_top())
        y = work_top();
    context_px = x;
    context_py = y;
    context_open = 1;
    menu_open = 0;
    menu_sel = -1;
}

static int here(int i);

/* The window that has the screen to itself, or -1: the one listening,
   when it is full and in sight */
static int full_win(void)
{
    if (focus_idx < 0 || !here(focus_idx))
        return -1;
    const struct window *w = &wins[focus_idx];
    return w->full && !w->minimized ? focus_idx : -1;
}

/* The bar stays, as a Mac's menu bar does, unless 'barhide' asks it to
   go after three seconds nobody uses it - or a window has the screen,
   and then only the pointer at the top brings it */
static int bar_visible(void)
{
    if (ui_win)
        return 0;                  /* the taskbar is the bar */
    if (full_win() >= 0)
        return mouse_y < 3 || bar_peek || menu_on_bar();
    return !bar_autohide || frames <= bar_until || mouse_y < 3 ||
           menu_on_bar();
}

/* How much of the machine is in use.
 *
 * A number would say "4128 KiB", which is a thing to read; a capsule
 * filled to a third is a thing to SEE. The exact figures - how much
 * memory, of how much, and how many tasks are behind it - are one
 * hover away, so the bar stays quiet until it is asked. */

/* "Show the desktop": everything out of the way, and then everything
   back. The second click is the whole of the idea - a button that only
   hides windows is a button that costs you your work arrangement, and
   nobody presses it twice. So which windows were hidden BY IT is
   remembered, and only those come back; a window minimised by hand
   stays minimised, because that was somebody's decision. */
static unsigned hidden_by_show;   /* a bit per window slot */

/* The reading itself, refreshed about once a second - memory does not
   change fast enough to be worth a fresh count sixty times a second,
   and every count walks the task list under a lock. */
static int load_percent;
static int load_used_mib, load_ram_mib, load_tasks;
static int load_wait;

static void load_refresh(void)
{
    if (--load_wait > 0)
        return;
    load_wait = FRAME_HZ;              /* once a second */

    uint32_t ram_kib = pmm_ram_kib();
    uint32_t used_kib = pmm_used_frames() * 4;
    if (used_kib > ram_kib)
        used_kib = ram_kib;
    load_percent = ram_kib ? (int)((used_kib * 100) / ram_kib) : 0;
    load_used_mib = (int)(used_kib / 1024);
    load_ram_mib = (int)(ram_kib / 1024);
    load_tasks = task_count();
}

/* Is this window on the desktop being shown? Everything that draws a
   window, counts one or looks for one under the cursor asks here -
   that one question is the whole of what a virtual desktop is. */
static int here(int i)
{
    return wins[i].used && wins[i].desk == cur_desk;
}

static int win_count(void)
{
    int n = 0;
    for (int i = 0; i < MAX_WIN; i++)
        if (here(i))
            n++;
    return n;
}

/* The dock's tile a window's program was started from, or -1 */
static int launch_icon_of(const struct window *w)
{
    return w->owner >= 0 ? icon_of_pid(w->owner) : -1;
}

/* The picture a window wears in the dock: its program's, the plain
   window for the kernel's own, and a letter for anything started some
   other way - from a shell, say */
static int launch_art_of(const struct window *w)
{
    if (w->owner < 0)
        return 0;
    int art = art_of_pid(w->owner);
    if (art >= 0)
        return art;
    return w->art >= 0 ? w->art : ART_LETTER;
}

/* The picture of the program running as 'pid', by its name */
static int art_of_running(int pid)
{
    char name[24];
    if (!task_name_of(pid, name, sizeof(name)))
        return -1;
    int k = art_of_app(name);
    return k == ART_LETTER ? -1 : k;
}

/* Is anything started from this tile still running - on any desktop?
   That is what the dot under it says. */
static int launcher_running(int k)
{
    for (int i = 0; i < MAX_WIN; i++)
        if (wins[i].used && launch_icon_of(&wins[i]) == k)
            return 1;
    return 0;
}

static int z_top;           /* the highest Z order handed out */

/* Brings a window to the top (the highest Z) */
static void raise_win(int i)
{
    wins[i].z = ++z_top;
}

/* Fills out[] with the slots of used windows in Z order (from the
   bottom); returns their count */
static int zorder(int *out)
{
    int n = 0;
    for (int i = 0; i < MAX_WIN; i++)
        if (here(i))
            out[n++] = i;
    for (int a = 1; a < n; a++) {     /* insertion sort by z */
        int key = out[a], b = a - 1;
        while (b >= 0 && wins[out[b]].z > wins[key].z) {
            out[b + 1] = out[b];
            b--;
        }
        out[b + 1] = key;
    }
    return n;
}

/* Puts an event into a window's queue (protected - called from the
   compositor, the keyboard IRQ and indirectly from a syscall) */
static void win_enqueue(struct window *w, int type, int x, int y, int val)
{
    if (!w->content)
        return;
    uint32_t flags = irq_save();
    int next = (w->ev_head + 1) % WEV_QLEN;
    if (next != w->ev_tail) {
        w->evq[w->ev_head] = (struct wevent){type, x, y, val};
        w->ev_head = next;
    }
    irq_restore(flags);
}

/* The same, for an event that says where the pointer is (WEV_MOVE: a
   newer one replaces one not yet read) or how far it went (WEV_MOTION:
   added to one not yet read). A program that reads late is owed where
   the pointer is and the sum of the movement, not a queue full of steps
   that pushes its keys out. */
static void win_enqueue_merge(struct window *w, int type, int x, int y,
                              int add)
{
    if (!w->content)
        return;
    uint32_t flags = irq_save();
    if (w->ev_head != w->ev_tail) {
        struct wevent *last = &w->evq[(w->ev_head + WEV_QLEN - 1) % WEV_QLEN];
        if (last->type == type) {
            last->x = add ? last->x + x : x;
            last->y = add ? last->y + y : y;
            irq_restore(flags);
            return;
        }
    }
    irq_restore(flags);
    win_enqueue(w, type, x, y, 0);
}

#define GRIP_SZ  10         /* the resize grip (bottom right corner) */
#define BTN_W 44
#define BTN_H 18
#define WIN_MIN_W 60
#define WIN_MIN_H 40

static int in_rect(int x, int y, int rx, int ry, int rw, int rh)
{
    return x >= rx && x < rx + rw && y >= ry && y < ry + rh;
}

/* The three lights on the left of the title bar: close, minimise,
   zoom - in that order, as everywhere they are lights. k = 0, 1, 2. */
/* In the Windows style the three are buttons at the right end of the
   title bar: close the last, zoom left of it, minimise left of that */
static int light_x(const struct window *w, int k)
{
    if (ui_weave) {
        /* in the capsule, from the right: close, maximise, minimise */
        int n = k == 0 ? 1 : k == 2 ? 2 : 3;
        return w->x + w->w - WEAVE_CAP_RIGHT - WEAVE_CAP_PAD -
               n * WEAVE_BTN - (n - 1) * WEAVE_BTN_GAP;
    }
    if (ui_win)
        return w->x + w->w - WB_W * (k == 0 ? 1 : k == 2 ? 2 : 3);
    return w->x + LIGHT_X + k * LIGHT_STEP;
}
static int light_y(const struct window *w)
{
    if (ui_weave)
        return w->y + SELVEDGE_H + (WEAVE_BAR_H - WEAVE_BTN) / 2;
    if (ui_win)
        return w->y;
    return w->y + (TH - LIGHT_D) / 2 + 1;
}
/* Is the point on light k? The square around it is a little larger
   than the light: eleven pixels is a small thing to aim at. A Windows
   button is the whole height of the bar; Weave's round one is its
   square. */
static int on_light(const struct window *w, int k, int x, int y)
{
    if (ui_weave)
        return in_rect(x, y, light_x(w, k), light_y(w), WEAVE_BTN, WEAVE_BTN);
    if (ui_win)
        return in_rect(x, y, light_x(w, k), w->y, WB_W, TH);
    int pad = (LIGHT_HIT - LIGHT_D) / 2;
    return in_rect(x, y, light_x(w, k) - pad, light_y(w) - pad,
                   LIGHT_HIT, LIGHT_HIT);
}
static int grip_x(const struct window *w)  { return w->x + w->w - GRIP_SZ; }
static int grip_y(const struct window *w)  { return w->y + w->h - GRIP_SZ; }
/* Every window may be resized. An application window costs more than a
   kernel one - its content buffer has to be made anew - so that is done
   once, when the drag ends, and not on every frame of it. */
static int resizable(const struct window *w) { (void)w; return 1; }
/* A logical coordinate in the panel's own pixels (kernel/video.c): the
   few things here that keep pixels of their own - the background, the
   bar's glass, the dock - keep them at the panel's size */
static int P(int v)
{
    return (int)((long)v * video_k() / 16);
}

/* An 8x12 cursor arrow: set bits = cursor pixels.
   The highest bit (0x80) is the leftmost column. */
static const uint8_t cursor_bmp[12] = {
    0x80, 0xC0, 0xE0, 0xF0, 0xF8, 0xFC,
    0xFE, 0xFF, 0xF8, 0xD8, 0x88, 0x18,
};

/* The same arrow as a shape, for a panel at a scale: its corners in
   sixteenths of a logical pixel from the tip. Filled white - each panel
   pixel by how much of it the shape covers, sampled four by four - and
   outlined in black with round joints. */
static const int16_t arrow16[][2] = {
    {0, 0}, {0, 232}, {60, 180}, {100, 264}, {134, 250}, {94, 166},
    {164, 166}
};
#define ARROW_N ((int)(sizeof(arrow16) / sizeof(arrow16[0])))

static int in_arrow(int x, int y)       /* in sixteenths, from the tip */
{
    int in = 0;
    for (int i = 0, j = ARROW_N - 1; i < ARROW_N; j = i++) {
        int xi = arrow16[i][0], yi = arrow16[i][1];
        int xj = arrow16[j][0], yj = arrow16[j][1];
        if ((yi > y) != (yj > y) &&
            x < (xj - xi) * (y - yi) / (yj - yi) + xi)
            in = !in;
    }
    return in;
}

static void draw_arrow(int mx, int my)
{
    int k = video_k();
    int ox = P(mx), oy = P(my);              /* the tip, in panel pixels */
    int w = 176 * k / 256 + 2, h = 272 * k / 256 + 2;
    for (int py = 0; py < h; py++)
        for (int px = 0; px < w; px++) {
            int n = 0;
            for (int sy = 0; sy < 4; sy++)
                for (int sx = 0; sx < 4; sx++)
                    /* the sample, in logical sixteenths */
                    n += in_arrow((px * 64 + sx * 16 + 8) * 4 / k,
                                  (py * 64 + sy * 16 + 8) * 4 / k);
            if (n)
                gfx_pblend_s((const struct gfx_surface *)0, ox + px, oy + py,
                             0xFFFFFF, n * 255 / 16);
        }
    for (int i = 0, j = ARROW_N - 1; i < ARROW_N; j = i++)
        gfx_line16(mx * 16 + arrow16[j][0], my * 16 + arrow16[j][1],
                   mx * 16 + arrow16[i][0], my * 16 + arrow16[i][1], 18,
                   0x000000, 255);
}

static void draw_cursor(int mx, int my)
{
    if (captured >= 0)
        return;
    if (video_k() != 16) {
        draw_arrow(mx, my);
        return;
    }
    for (int row = 0; row < 12; row++) {
        for (int col = 0; col < 8; col++) {
            if (!(cursor_bmp[row] & (0x80 >> col)))
                continue;
            /* A black outline (neighbouring pixels) for visibility on any
               background, with a white middle on top */
            video_putpixel(mx + col - 1, my + row, COL_BLACK);
            video_putpixel(mx + col + 1, my + row, COL_BLACK);
            video_putpixel(mx + col, my + row - 1, COL_BLACK);
            video_putpixel(mx + col, my + row + 1, COL_BLACK);
        }
    }
    for (int row = 0; row < 12; row++)
        for (int col = 0; col < 8; col++)
            if (cursor_bmp[row] & (0x80 >> col))
                video_putpixel(mx + col, my + row, COL_WHITE);
}

/* --- Where a window's pixels live -----------------------------------
 *
 * Not on the kernel's heap. A window's content buffer is the largest
 * single thing this system allocates: at a laptop's own resolution a
 * maximised window in colours is eight megabytes, which is the whole
 * heap - and the heap is a first-fit list shared with every small
 * allocation the kernel makes. Putting the biggest and the smallest
 * objects in one list is how a list gets fragmented.
 *
 * So these come whole pages at a time, straight from the frame
 * allocator. That is also what makes the size a question of the panel
 * rather than of a number written here: a screen twice as large asks
 * for twice the frames and gets them, or does not and the window keeps
 * the size it had. */
static int anim_let_go(int again);

static uint8_t *win_buf_alloc(uint32_t bytes)
{
    uint32_t addr = pmm_alloc_contiguous((bytes + 4095) / 4096);
    /* What a window shows goes before how prettily it comes up */
    if (!addr && anim_let_go(0))
        addr = pmm_alloc_contiguous((bytes + 4095) / 4096);
    return addr ? (uint8_t *)(uintptr_t)addr : (uint8_t *)0;
}

static void win_buf_free(uint8_t *p, uint32_t bytes)
{
    if (!p)
        return;
    uint32_t addr = (uint32_t)(uintptr_t)p;
    for (uint32_t n = (bytes + 4095) / 4096; n; n--, addr += 4096)
        pmm_free_frame(addr);
}

/* --- Drawing into an application's content buffer -------------------
 *
 * The colour below is whatever the window's own pixels are: an index
 * for an ordinary window, 0x00RRGGBB for a true-colour one. Every
 * caller in this file passes an index, and the two entry points that
 * applications reach translate one into the other, so the shape of the
 * drawing code does not change with the format. */


/* A block of the buffer's own pixels, clipped to it */
static void buf_prect(struct window *w, int x0, int y0, int x1, int y1,
                      uint32_t c)
{
    if (x0 < 0) x0 = 0;
    if (y0 < 0) y0 = 0;
    if (x1 > w->pcw) x1 = w->pcw;
    if (y1 > w->pch) y1 = w->pch;
    for (int y = y0; y < y1; y++)
        for (int x = x0; x < x1; x++) {
            if (w->truecolour)
                ((uint32_t *)w->content)[y * w->pcw + x] = c;
            else
                w->content[y * w->pcw + x] = (uint8_t)c;
        }
}

static void buf_px(struct window *w, int x, int y, uint32_t c)
{
    if (x < 0 || x >= w->cw || y < 0 || y >= w->ch)
        return;
    if (video_k() != 16) {               /* a logical pixel is a block */
        buf_prect(w, P(x), P(y), P(x + 1), P(y + 1), c);
        return;
    }
    if (w->truecolour)
        ((uint32_t *)w->content)[y * w->cw + x] = c;
    else
        w->content[y * w->cw + x] = (uint8_t)c;
}

/* The buffer for a content area of cw x ch: the panel's pixels, rounded
   up so that the area is covered wherever on the screen it falls */
static int PC(int v)
{
    return (int)(((long)v * video_k() + 15) / 16);
}

/* An index means one thing to an ordinary window and another to a
   true-colour one, and every caller inside the compositor speaks
   indices - so this is where the two meet. */
static uint32_t buf_colour(const struct window *w, uint8_t idx)
{
    return w->truecolour ? video_palette_rgb(idx) : idx;
}

static void buf_rect(struct window *w, int x, int y, int rw, int rh,
                     uint32_t c)
{
    if (video_k() != 16) {
        if (x < 0) { rw += x; x = 0; }
        if (y < 0) { rh += y; y = 0; }
        if (rw <= 0 || rh <= 0)
            return;
        int x1 = x + rw >= w->cw ? w->pcw : P(x + rw);
        int y1 = y + rh >= w->ch ? w->pch : P(y + rh);
        buf_prect(w, P(x), P(y), x1, y1, c);
        return;
    }
    for (int j = 0; j < rh; j++)
        for (int i = 0; i < rw; i++)
            buf_px(w, x + i, y + j, c);
}

static void buf_char(struct window *w, int x, int y, char ch, uint32_t c)
{
    if (ch < 0x20 || ch > 0x7E)
        return;
    const uint8_t *g = font8x8[ch - 0x20];
    for (int row = 0; row < 8; row++)
        for (int col = 0; col < 8; col++)
            if (g[row] & (1 << col))
                buf_px(w, x + col, y + row, c);
}

static void buf_text(struct window *w, int x, int y, const char *s, uint32_t c)
{
    for (int i = 0; s[i]; i++)
        buf_char(w, x + i * 8, y, s[i], c);
}

/* --- The pictures ----------------------------------------------------------
 *
 * A word under a coloured square is a label, not an icon - it says
 * nothing until it is read. A picture is recognised before it is read,
 * which is the whole reason icons exist. Each of these is one idea on
 * a tile of its own colour: a window, a clock face, a folder, bars of
 * a chart, a prompt, a globe, a cogwheel, a page, a list, sliders.
 *
 * They are drawn from shapes rather than kept as pixels, so they come
 * out sharp at any size - the dock's, which is a setting, and the
 * menu's. Positions are given on a grid of 320 across the tile (tenths
 * of a thirty-second of it), which is what D() turns into the
 * sixteenths of a pixel kernel/gfx.c draws in.
 *
 * A drawn picture is kept (see art_get), because the shapes in one cost
 * a few thousand pixels of arithmetic and the dock is drawn thirty
 * times a second.
 */

/* The twelve hours and the eight points of the compass, as
   thousandths: x = sin, y = -cos, counted clockwise from the top */
static const int16_t sin12[12] = { 0, 500, 866, 1000, 866, 500,
                                   0, -500, -866, -1000, -866, -500 };
static const int16_t cos12[12] = { 1000, 866, 500, 0, -500, -866,
                                   -1000, -866, -500, 0, 500, 866 };
static const int16_t sin8[8] = { 0, 707, 1000, 707, 0, -707, -1000, -707 };
static const int16_t cos8[8] = { 1000, 707, 0, -707, -1000, -707, 0, 707 };

/* A hill in a picture: a triangle from its top (ax, ay) down to a base
   'half' to either side at 'by', in the 320ths of a tile draw_art
   counts in - filled a row at a time, its slopes smoothed by a line */
static void art_hill(int x, int y, int s, int ax, int ay, int half, int by,
                     uint32_t c)
{
    int top = y + ay * s / 320, base = y + by * s / 320;
    int cx = x + ax * s / 320, hw = half * s / 320;
    for (int r = top; r < base; r++) {
        int w = (r - top) * hw / (base - top > 0 ? base - top : 1);
        gfx_fill(cx - w, r, 2 * w + 1, 1, c, 255);
    }
    gfx_line16(cx * 16, top * 16, (cx - hw) * 16, base * 16, s * 6 / 20, c,
               255);
    gfx_line16(cx * 16, top * 16, (cx + hw) * 16, base * 16, s * 6 / 20, c,
               255);
}

/* Weave draws every picture as its own icons (kernel/weave.c): which of
   them stands for which of the pictures above, by the design's names */
static const char *const weave_art[ART_N] = {
    0, "clock", "files", "monitor", "term", "weft", "settings", "editor",
    "tasks", "mixer", "swatch", "calculator", "calendar", "paint", 0,
    "trash", "code", "accounts", "gallery", "gallery", "camera", "recorder",
    "find", "notes", "mend", "skein", "market", "format",
};

static void draw_art(int art, int x, int y, int s, char letter)
{
    if (ui_weave) {
        const char *name = art >= 0 && art < ART_N ? weave_art[art] : 0;
        weave_icon_draw(gfx_current(), name ? weave_icon_find(name) : -1,
                        x, y, s, letter);
        return;
    }
    int X = x * 16, Y = y * 16;
#define D(v) ((v) * s / 20)
#define PX(v) (X + D(v))
#define PY(v) (Y + D(v))
    static const uint32_t grad[ART_N][2] = {
        { 0x64D2FF, 0x0A84FF },   /* App */
        { 0x48484A, 0x1C1C1E },   /* Clock */
        { 0x8FD8FF, 0x2F8EF0 },   /* Files */
        { 0x3A3A3C, 0x111113 },   /* Monitor */
        { 0x3A3A3C, 0x141416 },   /* Term */
        { 0x64D2FF, 0x0A6CFF },   /* Web */
        { 0xAEAEB2, 0x636366 },   /* Settings */
        { 0xFFD60A, 0xFF9F0A },   /* Editor */
        { 0xFF6B8A, 0xFF2D55 },   /* Tasks */
        { 0xDA8FFF, 0x8944E0 },   /* Mixer */
        { 0xFFB340, 0xFF375F },   /* Appearance */
        { 0x636366, 0x2C2C2E },   /* Calculator */
        { 0xFFFFFF, 0xE5E5EA },   /* Calendar */
        { 0x5AC8FA, 0x34C759 },   /* Paint */
        { 0x8E8E93, 0x48484A },   /* anything else: a letter */
        { 0x9A9AA0, 0x5A5A60 },   /* Trash */
        { 0x3A3A52, 0x16162A },   /* Code */
        { 0x8FA3C8, 0x4E6290 },   /* Accounts */
        { 0x7FD3FF, 0x2D8CEB },   /* Picture */
        { 0xFFC46B, 0xFF7A45 },   /* Gallery */
        { 0x8E8E93, 0x3A3A3C },   /* Camera */
        { 0x3A3A3C, 0x1C1C1E },   /* Recorder */
        { 0x6E8BFF, 0x3F5EE8 },   /* Find */
        { 0xFFC14D, 0xD9860B },   /* Notes */
        { 0x4CC27E, 0x1E8A4C },   /* Mend */
        { 0xE06BB8, 0xB23D8C },   /* Skein */
        { 0xE0609A, 0xC2366F },   /* Market */
        { 0x9B86F0, 0x6A4FD6 },   /* Format */
    };
    if (art < 0 || art >= ART_N)
        art = ART_LETTER;
    gfx_fill_grad(x, y, s, s, grad[art][0], grad[art][1], 255);
    /* a little light along the top edge, as on glass */
    gfx_fill(x, y, s, 1, 0xFFFFFF, 60);

    switch (art) {
    case 0:                                       /* a window */
        gfx_rrect16(PX(70), PY(85), D(180), D(150), D(25), 0xFFFFFF, 245);
        gfx_line16(PX(78), PY(128), PX(242), PY(128), D(8), 0xBCD3EE, 255);
        gfx_disc16(PX(97), PY(106), D(11), 0xFF5F57, 255);
        gfx_disc16(PX(126), PY(106), D(11), 0xFEBC2E, 255);
        gfx_disc16(PX(155), PY(106), D(11), 0x28C840, 255);
        break;
    case 1:                                       /* a clock face at ten past ten */
        gfx_disc16(PX(160), PY(160), D(118), 0xFFFFFF, 255);
        for (int k = 0; k < 12; k++)
            gfx_disc16(PX(160) + D(96 * sin12[k] / 1000),
                       PY(160) - D(96 * cos12[k] / 1000), D(7),
                       0x8E8E93, 255);
        gfx_line16(PX(160), PY(160), PX(117), PY(135), D(18), 0x1C1C1E, 255);
        gfx_line16(PX(160), PY(160), PX(225), PY(122), D(13), 0x1C1C1E, 255);
        gfx_line16(PX(160), PY(160), PX(160), PY(245), D(6), 0xFF3B30, 255);
        gfx_disc16(PX(160), PY(160), D(10), 0xFF3B30, 255);
        break;
    case 2:                                       /* a folder */
        gfx_rrect16(PX(55), PY(80), D(95), D(50), D(15), 0xCDE9FF, 255);
        gfx_rrect16(PX(55), PY(95), D(210), D(150), D(20), 0xCDE9FF, 255);
        gfx_rrect16(PX(55), PY(122), D(210), D(123), D(20), 0xFFFFFF, 255);
        break;
    case 3:                                       /* bars of a chart */
        for (int k = 0; k < 4; k++) {
            static const int hgt[4] = { 80, 140, 100, 170 };
            gfx_rrect16(PX(70 + 45 * k), PY(245 - hgt[k]), D(34), D(hgt[k]),
                        D(8), 0x30D158, 255);
        }
        break;
    case 4:                                       /* a prompt */
        gfx_line16(PX(88), PY(108), PX(136), PY(150), D(22), 0xFFFFFF, 255);
        gfx_line16(PX(136), PY(150), PX(88), PY(192), D(22), 0xFFFFFF, 255);
        gfx_line16(PX(152), PY(200), PX(228), PY(200), D(22), 0x30D158, 255);
        break;
    case 5:                                       /* a globe */
        gfx_circle16(PX(160), PY(160), D(105), D(15), 0xFFFFFF, 255);
        gfx_rring16(PX(115), PY(55), D(90), D(210), D(45), D(15),
                    0xFFFFFF, 255);
        gfx_line16(PX(58), PY(160), PX(262), PY(160), D(14), 0xFFFFFF, 255);
        gfx_line16(PX(76), PY(106), PX(244), PY(106), D(12), 0xFFFFFF, 220);
        gfx_line16(PX(76), PY(214), PX(244), PY(214), D(12), 0xFFFFFF, 220);
        break;
    case 6:                                       /* a cogwheel */
        for (int k = 0; k < 8; k++)
            gfx_line16(PX(160) + D(62 * sin8[k] / 1000),
                       PY(160) - D(62 * cos8[k] / 1000),
                       PX(160) + D(98 * sin8[k] / 1000),
                       PY(160) - D(98 * cos8[k] / 1000), D(42),
                       0xEDEDF0, 255);
        gfx_disc16(PX(160), PY(160), D(80), 0xEDEDF0, 255);
        gfx_disc16(PX(160), PY(160), D(32), 0x8A8A90, 255);
        break;
    case 7:                                       /* a page with writing */
        gfx_rrect16(PX(85), PY(55), D(150), D(210), D(18), 0xFFFFFF, 255);
        for (int k = 0; k < 4; k++)
            gfx_line16(PX(112), PY(105 + 35 * k),
                       PX(k == 3 ? 170 : 208), PY(105 + 35 * k), D(12),
                       0xC7C7CC, 255);
        break;
    case 8:                                       /* a list, one row done */
        for (int k = 0; k < 3; k++) {
            gfx_circle16(PX(95), PY(100 + 60 * k), D(22), D(14), 0xFFFFFF, 255);
            gfx_line16(PX(140), PY(100 + 60 * k), PX(240), PY(100 + 60 * k),
                       D(16), 0xFFFFFF, 255);
        }
        gfx_disc16(PX(95), PY(100), D(11), 0xFFFFFF, 255);
        break;
    case 9:                                       /* sliders */
        for (int k = 0; k < 3; k++) {
            static const int knob[3] = { 185, 110, 205 };
            gfx_line16(PX(100 + 60 * k), PY(70), PX(100 + 60 * k), PY(250),
                       D(12), 0xFFFFFF, 140);
            gfx_disc16(PX(100 + 60 * k), PY(knob[k]), D(24), 0xFFFFFF, 255);
        }
        break;
    case 10:                                      /* day and night */
        gfx_disc16(PX(160), PY(160), D(96), 0xFFFFFF, 255);
        gfx_disc16(PX(205), PY(125), D(76), 0xFF6A50, 255);
        gfx_circle16(PX(160), PY(160), D(96), D(14), 0xFFFFFF, 255);
        break;
    case 11:                                      /* keys */
        for (int k = 0; k < 9; k++) {
            int cx = 100 + 60 * (k % 3), cy = 100 + 60 * (k / 3);
            gfx_disc16(PX(cx), PY(cy), D(22),
                       k % 3 == 2 ? 0xFF9F0A : 0xFFFFFF, 255);
        }
        break;
    case 12: {                                    /* a page of the month */
        gfx_rrect16(PX(0), PY(0), D(320), D(90), D(60), 0xFF3B30, 255);
        gfx_fill(x, y + s * 45 / 320, s, s * 45 / 320, 0xFF3B30, 255);
        char t[3] = { '1', '7', 0 };
        int px = s * 8 / 20;
        int tw = ui_font_width(UI_BOLD, px, t);
        ui_font_text(UI_BOLD, px, x + (s - tw) / 2,
                     y + s * 245 / 320, t, 0x1C1C1E);
        break;
    }
    case 13:                                      /* blots of paint */
        gfx_disc16(PX(110), PY(120), D(46), 0xFF3B30, 255);
        gfx_disc16(PX(205), PY(110), D(40), 0xFFCC00, 255);
        gfx_disc16(PX(150), PY(205), D(44), 0x0A84FF, 255);
        gfx_line16(PX(220), PY(250), PX(260), PY(180), D(18), 0xFFFFFF, 255);
        break;
    case ART_TRASH:
        gfx_rrect16(PX(85), PY(86), D(150), D(178), D(18), 0xFFFFFF, 235);
        gfx_rrect16(PX(72), PY(70), D(176), D(20), D(8), 0xFFFFFF, 255);
        gfx_rrect16(PX(125), PY(48), D(70), D(16), D(8), 0xFFFFFF, 255);
        for (int k = 0; k < 3; k++)
            gfx_line16(PX(125 + 35 * k), PY(116), PX(125 + 35 * k),
                       PY(225), D(8), 0x77777D, 200);
        break;
    case ART_SKEIN:                               /* a coil of yarn, a note */
        gfx_circle16(PX(150), PY(170), D(84), D(18), 0xFFFFFF, 255);
        gfx_line16(PX(96), PY(128), PX(204), PY(212), D(12), 0xFFFFFF, 200);
        gfx_line16(PX(90), PY(176), PX(176), PY(244), D(12), 0xFFFFFF, 200);
        gfx_line16(PX(124), PY(100), PX(226), PY(180), D(12), 0xFFFFFF, 200);
        gfx_line16(PX(228), PY(108), PX(272), PY(60), D(12), 0xFFFFFF, 255);
        break;
    case ART_MARKET:                              /* a bag, and its handle */
        gfx_rrect16(PX(78), PY(118), D(164), D(140), D(20), 0xFFFFFF, 245);
        gfx_circle16(PX(160), PY(118), D(44), D(14), 0xFFFFFF, 255);
        gfx_disc16(PX(126), PY(160), D(9), 0xC2366F, 255);
        gfx_disc16(PX(194), PY(160), D(9), 0xC2366F, 255);
        break;
    case ART_FORMAT:                              /* a stick, plug upwards */
        gfx_rrect16(PX(124), PY(62), D(72), D(76), D(8), 0xE4DEFB, 255);
        gfx_rrect16(PX(104), PY(126), D(112), D(136), D(24), 0xFFFFFF, 250);
        gfx_line16(PX(138), PY(202), PX(182), PY(202), D(12), 0x6A4FD6, 255);
        break;
    case ART_MEND:                                /* a needle and its thread */
        gfx_line16(PX(90), PY(230), PX(220), PY(100), D(18), 0xFFFFFF, 255);
        gfx_circle16(PX(222), PY(98), D(16), D(8), 0xFFFFFF, 255);
        gfx_line16(PX(232), PY(88), PX(250), PY(140), D(8), 0xE8F5EC, 230);
        gfx_line16(PX(250), PY(140), PX(150), PY(220), D(8), 0xE8F5EC, 230);
        break;
    case ART_NOTES:                               /* a page and its lines */
        gfx_rrect16(PX(80), PY(60), D(160), D(200), D(18), 0xFFFFFF, 245);
        for (int k = 0; k < 4; k++)
            gfx_line16(PX(108), PY(112 + 34 * k), PX(212 - (k == 3) * 40),
                       PY(112 + 34 * k), D(10), 0xD9A441, 255);
        break;
    case ART_FIND:                                /* a magnifying glass */
        gfx_circle16(PX(142), PY(142), D(66), D(22), 0xFFFFFF, 255);
        gfx_line16(PX(192), PY(192), PX(248), PY(248), D(28), 0xFFFFFF, 255);
        break;
    case ART_CODE:                                /* </> on a dark ground */
        gfx_line16(PX(118), PY(108), PX(70), PY(160), D(20), 0x64D2FF, 255);
        gfx_line16(PX(70), PY(160), PX(118), PY(212), D(20), 0x64D2FF, 255);
        gfx_line16(PX(202), PY(108), PX(250), PY(160), D(20), 0x64D2FF, 255);
        gfx_line16(PX(250), PY(160), PX(202), PY(212), D(20), 0x64D2FF, 255);
        gfx_line16(PX(180), PY(88), PX(140), PY(232), D(18), 0xFFFFFF, 255);
        break;
    case ART_USERS:                               /* two people, one behind */
        gfx_disc16(PX(208), PY(112), D(36), 0xFFFFFF, 150);
        gfx_rrect16(PX(152), PY(160), D(112), D(80), D(40), 0xFFFFFF, 150);
        gfx_disc16(PX(132), PY(124), D(46), 0xFFFFFF, 255);
        gfx_rrect16(PX(60), PY(184), D(144), D(84), D(42), 0xFFFFFF, 255);
        break;
    case ART_IMAGE:                               /* a photograph: sun, hills */
        gfx_rrect16(PX(50), PY(70), D(220), D(180), D(22), 0xFFFFFF, 255);
        gfx_rrect16(PX(66), PY(86), D(188), D(148), D(12), 0xBFE6FF, 255);
        gfx_disc16(PX(205), PY(125), D(20), 0xFFCC00, 255);
        art_hill(x, y, s, 132, 138, 62, 234, 0x34C759);
        art_hill(x, y, s, 204, 170, 50, 234, 0x2A9D4A);
        break;
    case ART_GALLERY:                             /* prints in a pile */
        /* the one behind, tipped: a thick line is a turned rectangle */
        gfx_line16(PX(92), PY(118), PX(236), PY(86), D(128), 0xFFFFFF, 140);
        gfx_rrect16(PX(56), PY(92), D(196), D(160), D(18), 0xFFFFFF, 255);
        gfx_rrect16(PX(70), PY(106), D(168), D(132), D(10), 0xFFE2B8, 255);
        gfx_disc16(PX(196), PY(140), D(18), 0xFF5E3A, 255);
        art_hill(x, y, s, 122, 168, 56, 238, 0xFF9F0A);
        break;
    case ART_RECORDER:                            /* a sound wave, and the dot */
        for (int k = 0; k < 9; k++) {
            static const int hgt[9] = { 30, 70, 120, 60, 150, 90, 40, 110, 50 };
            gfx_line16(PX(64 + k * 24), PY(160 - hgt[k] / 2), PX(64 + k * 24),
                       PY(160 + hgt[k] / 2), D(12), 0xFFFFFF, 230);
        }
        gfx_disc16(PX(160), PY(250), D(26), 0xFF3B30, 255);
        break;
    case ART_CAMERA:                              /* a camera: body, lens */
        gfx_rrect16(PX(44), PY(96), D(232), D(152), D(28), 0xFFFFFF, 255);
        gfx_rrect16(PX(112), PY(72), D(80), D(40), D(12), 0xFFFFFF, 255);
        gfx_disc16(PX(160), PY(172), D(58), 0x2C2C2E, 255);
        gfx_disc16(PX(160), PY(172), D(38), 0x5AC8FA, 255);
        gfx_disc16(PX(146), PY(158), D(10), 0xFFFFFF, 200);
        gfx_disc16(PX(236), PY(124), D(10), 0x30D158, 255);
        break;
    default: {                                    /* the first letter */
        char t[2] = { letter, 0 };
        int px = s * 11 / 20;
        int tw = ui_font_width(UI_BOLD, px, t);
        ui_font_text(UI_BOLD, px, x + (s - tw) / 2,
                     ui_font_baseline_in(px, y, s), t, 0xFFFFFF);
        break;
    }
    }
#undef D
#undef PX
#undef PY
}

/* The pictures drawn so far, at the sizes they were asked for. The
   room for them comes from the frame allocator the first time; when it
   is full, everything is forgotten and drawn again - simpler than
   choosing what to throw away, and with a dozen programs at two sizes
   it does not happen. */
#define ART_CACHE 32
#define ART_POOL_PAGES 64
static struct { int art, s; char letter; uint32_t *px; } art_cache[ART_CACHE];
static int art_cached;
static uint32_t *art_pool;
static uint32_t art_pool_used;           /* in pixels */

/* Kept at the panel's size: a picture drawn small and enlarged on its
   way to the screen would be the one soft thing on it */
static uint32_t art_pool_px;
static int art_pool_k;                   /* the scale it was sized for */

static const uint32_t *art_get(int art, int s, char letter)
{
    if (art != ART_LETTER)
        letter = 0;
    int ls = s;
    s = P(s);
    for (int i = 0; i < art_cached; i++)
        if (art_cache[i].art == art && art_cache[i].s == s &&
            art_cache[i].letter == letter)
            return art_cache[i].px;
    if (art_pool && art_pool_k != video_k()) {
        /* Drawn for another scale: all of it is the wrong size now */
        win_buf_free((uint8_t *)art_pool, art_pool_px * 4u);
        art_pool = (uint32_t *)0;
        art_cached = 0;
        art_pool_used = 0;
    }
    if (!art_pool) {
        art_pool_k = video_k();
        uint32_t pages = (uint32_t)(ART_POOL_PAGES * video_k() * video_k() / 256);
        uint32_t a = pmm_alloc_contiguous(pages);
        if (!a)
            return (const uint32_t *)0;
        art_pool = (uint32_t *)(uintptr_t)a;
        art_pool_px = pages * 1024u;
    }
    uint32_t need = (uint32_t)(s * s);
    if (art_cached == ART_CACHE || art_pool_used + need > art_pool_px) {
        art_cached = 0;
        art_pool_used = 0;
        if (need > art_pool_px)
            return (const uint32_t *)0;
    }
    uint32_t *px = art_pool + art_pool_used;
    struct gfx_surface surf = { px, s, s, s, video_k() };
    gfx_target(&surf);
    draw_art(art, 0, 0, ls, letter);
    gfx_target((const struct gfx_surface *)0);
    art_cache[art_cached].art = art;
    art_cache[art_cached].s = s;
    art_cache[art_cached].letter = letter;
    art_cache[art_cached].px = px;
    art_cached++;
    art_pool_used += need;
    return px;
}

/* A tile: the picture with round corners, the way the dock and the
   menu show it. 'a' below 255 is a tile that is there and not there -
   a window that is minimised. */
static void draw_tile(int art, int x, int y, int s, char letter, int a)
{
    const uint32_t *px = art_get(art, s, letter);
    int r = ui_weave ? (s * WEAVE_ICON_R + 50) / 100 : s * 9 / 40;
    if (px && video_k() != 16) {
        int ps = P(s);
        gfx_pblit_round_s(gfx_current(), P(x), P(y), ps, ps, P(r), px, ps, a);
    } else if (px) {
        gfx_blit_round(x, y, s, s, r, px, s, a);
    } else {                      /* no room to keep it: draw it here */
        gfx_rrect(x, y, s, s, r, 0x8E8E93, a);
    }
}


/* A text cut to a width, with an ellipsis where it was cut */
static const char *fit_text(const char *s, int font, int px, int maxw,
                            char *out, int cap)
{
    if (ui_font_width(font, px, s) <= maxw)
        return s;
    int n = 0;
    while (s[n] && n < cap - 4)
        n++;
    while (n > 0) {
        /* back to the start of a character, never into the middle */
        n--;
        while (n > 0 && ((uint8_t)s[n] & 0xC0) == 0x80)
            n--;
        memcpy(out, s, (uint32_t)n);
        out[n] = (char)0xE2;
        out[n + 1] = (char)0x80;
        out[n + 2] = (char)0xA6;
        out[n + 3] = 0;
        if (ui_font_width(font, px, out) <= maxw)
            return out;
    }
    return "";
}

static void desktop_icon_default_rect(int index, int *x, int *y)
{
    int cols = video_w() / 88;
    if (cols < 1)
        cols = 1;
    if (cols > 6)
        cols = 6;
    *x = 10 + (index % cols) * 88;
    *y = work_top() + 8 + (index / cols) * 72;
}

static int desktop_icon_rect(int index, int *x, int *y)
{
    if (index < 3) {
        if (desktop_shortcut_pos[index][0] < 0 ||
            desktop_shortcut_pos[index][1] < 0)
            desktop_icon_default_rect(index, &desktop_shortcut_pos[index][0],
                                     &desktop_shortcut_pos[index][1]);
        *x = desktop_shortcut_pos[index][0];
        *y = desktop_shortcut_pos[index][1];
    } else {
        *x = desktop_items[index - 3].x;
        *y = desktop_items[index - 3].y;
    }
    return *y + 68 <= work_bottom() - 2;
}

static void desktop_icon_move(int index, int x, int y)
{
    int max_x = video_w() - 76;
    int max_y = work_bottom() - 70;
    if (max_x < 0)
        max_x = 0;
    if (max_y < BAR_H + 2)
        max_y = BAR_H + 2;
    if (x < 0)
        x = 0;
    if (x > max_x)
        x = max_x;
    if (y < BAR_H + 2)
        y = BAR_H + 2;
    if (y > max_y)
        y = max_y;
    if (index < 3) {
        desktop_shortcut_pos[index][0] = x;
        desktop_shortcut_pos[index][1] = y;
    } else if (index - 3 < desktop_item_n) {
        desktop_items[index - 3].x = x;
        desktop_items[index - 3].y = y;
    }
}

#define DESKTOP_LAYOUT_MAGIC 0x4449434Fu
#define DESKTOP_LAYOUT_VERSION 1u
#define DESKTOP_LAYOUT_ITEMS (DESKTOP_ITEM_MAX + 3)

struct desktop_layout_entry {
    uint32_t kind;
    uint32_t index;
    int32_t x, y;
    char name[32];
};

struct desktop_layout_file {
    uint32_t magic;
    uint32_t version;
    uint32_t count;
    struct desktop_layout_entry item[DESKTOP_LAYOUT_ITEMS];
};

static int desktop_layout_path(char *path, int cap)
{
    char home[64];
    return desktop_home_path(home, sizeof(home)) &&
           path_append(path, cap, home, ".desktop-icons");
}

static void desktop_layout_load(void)
{
    struct desktop_layout_file layout;
    char path[80];
    if (!fs_ready() || !desktop_layout_path(path, sizeof(path)))
        return;
    int slot = fs_open(FS_ROOT, path, 0);
    if (slot < 0 || fs_size(slot) != (int)sizeof(layout) ||
        fs_read_at(slot, 0, &layout, sizeof(layout)) != (int)sizeof(layout) ||
        layout.magic != DESKTOP_LAYOUT_MAGIC ||
        layout.version != DESKTOP_LAYOUT_VERSION ||
        layout.count > DESKTOP_LAYOUT_ITEMS)
        return;
    for (uint32_t i = 0; i < layout.count; i++) {
        const struct desktop_layout_entry *entry = &layout.item[i];
        if (entry->kind == 0) {
            if (entry->index < 3)
                desktop_icon_move((int)entry->index, entry->x, entry->y);
        } else if (entry->kind == 1) {
            int terminated = 0;
            for (int k = 0; k < (int)sizeof(entry->name); k++)
                if (!entry->name[k]) {
                    terminated = 1;
                    break;
                }
            if (!terminated)
                continue;
            for (int j = 0; j < desktop_item_n; j++) {
                if (!strcmp(entry->name, desktop_items[j].name)) {
                    desktop_icon_move(j + 3, entry->x, entry->y);
                    break;
                }
            }
        }
    }
}

static void desktop_layout_save(void)
{
    struct desktop_layout_file layout = { 0 };
    char path[80];
    if (!fs_ready() || !desktop_layout_path(path, sizeof(path)))
        return;
    layout.magic = DESKTOP_LAYOUT_MAGIC;
    layout.version = DESKTOP_LAYOUT_VERSION;
    for (int i = 0; i < 3; i++) {
        int x, y;
        desktop_icon_rect(i, &x, &y);
        struct desktop_layout_entry *entry = &layout.item[layout.count++];
        entry->kind = 0;
        entry->index = (uint32_t)i;
        entry->x = x;
        entry->y = y;
    }
    for (int i = 0; i < desktop_item_n; i++) {
        struct desktop_layout_entry *entry = &layout.item[layout.count++];
        entry->kind = 1;
        entry->x = desktop_items[i].x;
        entry->y = desktop_items[i].y;
        memcpy(entry->name, desktop_items[i].name,
               (uint32_t)strlen(desktop_items[i].name) + 1);
    }
    int slot = fs_open(FS_ROOT, path, 1);
    if (slot < 0 || fs_truncate(slot) < 0 ||
        fs_write_at(slot, 0, &layout, sizeof(layout)) != (int)sizeof(layout))
        printk("[desktop] could not save desktop icon positions\n");
}

static int desktop_icon_at(int mx, int my)
{
    int count = 3 + desktop_item_n;
    for (int i = 0; i < count; i++) {
        int x, y;
        if (desktop_icon_rect(i, &x, &y) &&
            in_rect(mx, my, x, y, 76, 68))
            return i;
    }
    return -1;
}

static void draw_desktop_icons(void)
{
    int count = 3 + desktop_item_n;
    for (int i = 0; i < count; i++) {
        int x, y;
        if (!desktop_icon_rect(i, &x, &y))
            continue;
        int selected = desktop_selected == i;
        if (selected)
            gfx_rrect(x, y, 76, 68, 7, L.accent, 45);
        int art;
        char letter;
        const char *label;
        if (i == 0) {
            art = 2;
            letter = 'H';
            label = "Home";
        } else if (i == 1) {
            art = 2;
            letter = 'F';
            label = "Files";
        } else if (i == 2) {
            art = ART_TRASH;
            letter = 'T';
            label = "Trash";
        } else {
            struct desktop_item *item = &desktop_items[i - 3];
            art = item->is_dir ? 2 : 7;
            letter = item->name[0];
            label = item->name;
        }
        draw_tile(art, x + 18, y + 2, 40, letter, 255);
        char cut[32];
        if (i < 3)
            label = locale_text(label);
        const char *visible = fit_text(label, UI_SANS, 10, 74, cut,
                                       sizeof(cut));
        int tw = ui_font_width(UI_SANS, 10, visible);
        ui_font_text(UI_SANS, 10, x + (76 - tw) / 2,
                     ui_font_baseline_in(10, y + 43, 20), visible,
                     selected ? L.accent_text : L.bar_text);
    }
}

/* What was under a window's four corners before it was drawn - so the
   corners can be made round after its content is in (see
   gfx_round_save) */
/* (room for the rounder of the two styles' corners) */
static uint32_t corner_keep[4 * WEAVE_WIN_R * WEAVE_WIN_R];

/* The Windows style's three: a line, a square (two, overlapping, while
   the window is maximised) and a cross; the one under the pointer lit,
   the cross on red */
static void draw_win_buttons(const struct window *win, int focused)
{
    uint32_t ink = focused ? L.title_text : L.title_dim;
    int y = win->y;
    if (ui_weave) {
        /* one capsule for the three, a shade lighter than the bar; the
           buttons round in it, close the only madder one */
        int by = light_y(win);
        int cx0 = light_x(win, 1) - WEAVE_CAP_PAD;
        int cw = 3 * WEAVE_BTN + 2 * WEAVE_BTN_GAP + 2 * WEAVE_CAP_PAD;
        int ch = WEAVE_BTN + 2 * WEAVE_CAP_PAD;
        uint32_t lift = theme_dark ? 0xFFFFFF : 0x000000;
        gfx_rrect(cx0, by - WEAVE_CAP_PAD, cw, ch, ch / 2, lift,
                  focused ? 13 : 8);
        uint32_t madder = theme_dark ? DYE_MADDER_N : DYE_MADDER_L;
        for (int k = 0; k < 3; k++) {
            int bx = light_x(win, k);
            int over = on_light(win, k, mouse_x, mouse_y);
            int mx = bx * 16 + WEAVE_BTN * 8, my = by * 16 + WEAVE_BTN * 8;
            uint32_t c = focused ? WEAVE_BTN_INK : WEAVE_BTN_DIM;
            if (k == 0 && over) {
                gfx_disc16(mx, my, WEAVE_BTN * 8, madder, 255);
                c = 0xFFFFFF;
            } else if (k == 0 && focused) {
                gfx_disc16(mx, my, WEAVE_BTN * 8, madder, 41);
                c = WEAVE_CLOSE_INK;
            } else if (over) {
                gfx_disc16(mx, my, WEAVE_BTN * 8, lift, 20);
            }
            /* the design's glyphs: 12 pixels on a grid of 24, strokes
               of 2.4 (close 2.6) */
            if (k == 0) {
                gfx_line16(mx - 40, my - 40, mx + 40, my + 40, 21, c, 255);
                gfx_line16(mx - 40, my + 40, mx + 40, my - 40, 21, c, 255);
            } else if (k == 1) {
                gfx_line16(mx - 48, my, mx + 48, my, 19, c, 255);
            } else {
                gfx_rring16(mx - 48, my - 48, 96, 96, 16, 19, c, 255);
            }
        }
        return;
    }
    for (int k = 0; k < 3; k++) {
        int x = light_x(win, k);
        int over = in_rect(mouse_x, mouse_y, x, y, WB_W, TH);
        if (over)
            gfx_fill(x, y, WB_W, TH, k == 0 ? 0xE81123 : L.title_text,
                     k == 0 ? 255 : 40);
        uint32_t c = over && k == 0 ? 0xFFFFFF : ink;
        int cx = x + WB_W / 2, cy = y + TH / 2;
        if (k == 0) {
            gfx_line16((cx - 4) * 16, (cy - 4) * 16, (cx + 4) * 16,
                       (cy + 4) * 16, 18, c, 255);
            gfx_line16((cx - 4) * 16, (cy + 4) * 16, (cx + 4) * 16,
                       (cy - 4) * 16, 18, c, 255);
        } else if (k == 1) {
            gfx_fill(cx - 5, cy, 10, 1, c, 255);
        } else if (win->maxed) {
            gfx_rring16((cx - 3) * 16, (cy - 5) * 16, 8 * 16, 8 * 16, 16, 16,
                        c, 255);
            gfx_fill(cx - 5, cy - 3, 8, 8, focused ? L.title_bg : L.title_off,
                     255);
            gfx_rring16((cx - 5) * 16, (cy - 3) * 16, 8 * 16, 8 * 16, 16, 16,
                        c, 255);
        } else {
            gfx_rring16((cx - 5) * 16, (cy - 5) * 16, 10 * 16, 10 * 16, 16,
                        16, c, 255);
        }
    }
}

static void draw_lights(const struct window *win, int focused)
{
    if (ui_win) {
        draw_win_buttons(win, focused);
        return;
    }
    static const uint32_t on[3] = { LIGHT_CLOSE, LIGHT_MIN, LIGHT_ZOOM };
    int ly = light_y(win);
    /* The signs on them only while the pointer is over them: three
       coloured dots are calm, three dots with symbols are a toolbar */
    int near = in_rect(mouse_x, mouse_y, light_x(win, 0) - 3, ly - 3,
                       2 * LIGHT_STEP + LIGHT_D + 6, LIGHT_D + 6);
    for (int k = 0; k < 3; k++) {
        int cx = light_x(win, k) * 16 + LIGHT_D * 8;
        int cy = ly * 16 + LIGHT_D * 8;
        gfx_disc16(cx, cy, LIGHT_D * 8, focused || near ? on[k] : L.light_off,
                   255);
        gfx_circle16(cx, cy, LIGHT_D * 8, 12, 0x000000, 40);
        if (!near)
            continue;
        int d = LIGHT_D * 4 - 10;                 /* the sign's half size */
        if (k == 0) {
            gfx_line16(cx - d, cy - d, cx + d, cy + d, 22, 0x4D0000, 210);
            gfx_line16(cx - d, cy + d, cx + d, cy - d, 22, 0x4D0000, 210);
        } else if (k == 1) {
            gfx_line16(cx - d - 4, cy, cx + d + 4, cy, 22, 0x5A3A00, 210);
        } else {
            gfx_line16(cx - d - 4, cy, cx + d + 4, cy, 22, 0x003A00, 210);
            gfx_line16(cx, cy - d - 4, cx, cy + d + 4, 22, 0x003A00, 210);
        }
    }
}

/* Where the screen's grain is counted from in what draw_body draws on:
   nothing on the screen, the window's place on it in a picture of the
   window - so that the picture's last frame on the way is the window
   at rest to the pixel */
static int grain_ox, grain_oy;

/* The theme bar's words: the themes by their names in the style the
   desktop is in - Weave's two are Night and Linen */
static const char *tseg_word(int k)
{
    if (ui_weave)
        return k ? "Linen" : "Night";
    return k ? "Light" : "Dark";
}

/* The theme bar (SYS64_WIN_THEMEBAR), laid out: the group, the size of
   its words, and where each word's part begins - xs[k] to xs[k + 1] is
   word k. 0 when there is none, or when the window is too narrow to
   have it beside its name: the program then hears no choice, rather
   than one drawn over its name. */
#define TSEG_N 2
struct tseg_at {
    int x, y, w, h, px, xs[TSEG_N + 1];
};
static int tseg_layout(const struct window *win, struct tseg_at *g)
{
    if (!win->theme_bar || kiosk)
        return 0;
    int pad = ui_weave ? TSEG_PAD : TSEG_PAD_SMALL;
    int side = ui_weave ? TSEG_WORD_PAD : TSEG_WORD_SMALL;
    g->px = ui_weave ? TSEG_PX : TSEG_PX_SMALL;
    g->h = ui_weave ? TSEG_H : TSEG_H_SMALL;
    int bar = ui_weave ? win->y + SELVEDGE_H : win->y;
    g->y = bar + ((ui_weave ? WEAVE_BAR_H : TH) - g->h) / 2;
    int right = ui_weave ? light_x(win, 1) - WEAVE_CAP_PAD - TSEG_GAP
              : ui_win  ? light_x(win, 1) - TSEG_GAP
                        : win->x + win->w - 8;
    int part[TSEG_N], sum = 0;
    for (int k = 0; k < TSEG_N; k++) {
        part[k] = ui_font_width(UI_BOLD, g->px, tseg_word(k)) + 2 * side;
        sum += part[k];
    }
    g->w = sum + 2 * pad;
    g->x = right - g->w;
    int left = ui_weave ? win->x + WEAVE_BAR_LEFT + WEAVE_TITLE_ICON + 48
             : ui_win  ? win->x + 48
                       : light_x(win, 2) + LIGHT_D + 48;
    if (g->x < left)
        return 0;
    g->xs[0] = g->x + pad;
    for (int k = 0; k < TSEG_N; k++)
        g->xs[k + 1] = g->xs[k] + part[k];
    return 1;
}

/* Which of the theme bar's words is under the point, or -1 */
static int tseg_hit(const struct window *win, int mx, int my)
{
    struct tseg_at g;
    if (!tseg_layout(win, &g) || my < g.y || my >= g.y + g.h)
        return -1;
    for (int k = 0; k < TSEG_N; k++)
        if (mx >= g.xs[k] && mx < g.xs[k + 1])
            return k;
    return -1;
}

/* Swatch.dc.html's: a well a shade darker than the bar with a line
   round it, the chosen word on a raised piece of it in the bold white -
   the others quieter - and on a window without the focus all of them
   as quiet as its title */
static void draw_tseg(const struct window *win, const struct tseg_at *g,
                      int focused)
{
    int night = theme_dark;
    int r = ui_weave ? TSEG_R : g->h / 2;
    int pad = g->xs[0] - g->x;
    gfx_rrect(g->x, g->y, g->w, g->h, r, night ? NIGHT_TSEG_BG : LINEN_TSEG_BG,
              255);
    gfx_rring16(g->x * 16, g->y * 16, g->w * 16, g->h * 16, r * 16, 16,
                night ? NIGHT_TSEG_LINE : LINEN_TSEG_LINE, 255);
    int base = ui_font_baseline_in(g->px, g->y, g->h);
    for (int k = 0; k < TSEG_N; k++) {
        int on = k == win->theme_on;
        if (on)
            gfx_rrect(g->xs[k], g->y + pad, g->xs[k + 1] - g->xs[k],
                      g->h - 2 * pad, ui_weave ? TSEG_ON_R : r - pad,
                      night ? NIGHT_TSEG_ON : LINEN_TSEG_ON, 255);
        uint32_t ink = !focused ? L.title_dim
                     : on ? (night ? NIGHT_TSEG_ON_INK : LINEN_TSEG_ON_INK)
                          : (night ? NIGHT_TSEG_INK : LINEN_TSEG_INK);
        int tw = ui_font_width(UI_BOLD, g->px, tseg_word(k));
        ui_font_text(UI_BOLD, g->px,
                     g->xs[k] + (g->xs[k + 1] - g->xs[k] - tw) / 2, base,
                     tseg_word(k), ink);
    }
}

/* Weave's title bar (docs/weave/canvas/Main.dc.html): the selvedge
   along the top - the person's thread colour on the window in front,
   the window's own colour on the others - then the bar, cloth with the
   grain, and in it the program's icon, its name in the bold and, a
   shade quieter, what the title says after it ("Files: /home" is Files
   and /home). The buttons are draw_lights'. */
static void weave_bar(const struct window *win, int focused)
{
    int x = win->x, y = win->y, w = win->w;
    int bar = y + SELVEDGE_H;
    gfx_fill(x, y, w, SELVEDGE_H, focused && !kiosk ? L.accent : L.win_bg,
             255);
    gfx_grain_s(gfx_current(), x, bar, w, WEAVE_BAR_H, grain_ox, grain_oy,
                theme_dark ? 0xFFFFFF : 0x000000, GRAIN_INK);

    int from = launch_icon_of(win);
    char letter = from >= 0 ? icons[from].label[0] : win->title[0];
    int ix = x + WEAVE_BAR_LEFT;
    draw_tile(launch_art_of(win), ix, bar + (WEAVE_BAR_H - WEAVE_TITLE_ICON) / 2,
              WEAVE_TITLE_ICON, letter, focused ? 255 : 110);

    /* the name, and what follows it */
    char name[sizeof(win->title)];
    const char *rest = "";
    int n = 0;
    while (win->title[n] && n < (int)sizeof(name) - 1) {
        const char *t = win->title + n;
        if ((t[0] == ':' && t[1] == ' ') || (t[0] == ' ' && t[1] == '-' &&
                                             t[2] == ' ')) {
            rest = t + (t[0] == ':' ? 2 : 3);
            break;
        }
        name[n] = win->title[n];
        n++;
    }
    name[n] = '\0';
    int left = ix + WEAVE_TITLE_ICON + WEAVE_TITLE_GAP;
    int right = (kiosk ? x + w : light_x(win, 1) - WEAVE_CAP_PAD) - 8;
    struct tseg_at g;
    if (tseg_layout(win, &g)) {
        draw_tseg(win, &g, focused);
        right = g.x - TSEG_GAP;
    }
    int base = ui_font_baseline_in(WEAVE_TITLE_PX, bar, WEAVE_BAR_H);
    char cut[sizeof(win->title) + 4];
    const char *t = fit_text(name, UI_BOLD, WEAVE_TITLE_PX,
                             right > left ? right - left : 0, cut, sizeof(cut));
    int end = ui_font_text(UI_BOLD, WEAVE_TITLE_PX, left, base, t,
                           focused ? L.title_text : L.title_dim);
    if (rest[0] && end + WEAVE_TITLE_GAP < right) {
        t = fit_text(rest, UI_SANS, WEAVE_TITLE_PX,
                     right - end - WEAVE_TITLE_GAP, cut, sizeof(cut));
        ui_font_text(UI_SANS, WEAVE_TITLE_PX, end + WEAVE_TITLE_GAP, base, t,
                     focused ? L.bar_dim : L.title_dim);
    }
}

/* Everything a window is but its shadow and its round corners, at
   win->x, win->y. 'off' says it goes into a picture of its own rather
   than onto the screen - the content then goes through gfx too. */
static void draw_body(const struct window *win, int focused, int off)
{
    int x = win->x, y = win->y, w = win->w, h = win->h;

    /* The title bar and the body. The bar is a shade apart from the
       body when the window has the focus and almost the body's own
       colour when it has not - with the lights, that is the whole of
       how focus is shown. */
    gfx_fill(x, y, w, TH + 1, focused ? L.title_bg : L.title_off, 255);
    if (ui_weave) {
        weave_bar(win, focused);
        gfx_fill(x, y + TH, w, 1, L.win_line, 255);
        gfx_fill(x, y + TH + 1, w, h - TH - 1, L.win_bg, 255);
        if (!kiosk)
            draw_lights(win, focused);
        goto content;
    }
    gfx_fill(x, y + TH, w, 1, L.win_line, 150);
    gfx_fill(x, y + TH + 1, w, h - TH - 1, L.win_bg, 255);

    /* The title in the middle of the bar, in bold - and kept clear of
       the lights, so a long one is cut short rather than run under
       them */
    int left = kiosk || ui_win ? x + 10 : light_x(win, 2) + LIGHT_D + 8;
    int right = ui_win && !kiosk ? light_x(win, 1) - 8 : x + w - 8;
    struct tseg_at g;
    if (tseg_layout(win, &g)) {
        draw_tseg(win, &g, focused);
        right = g.x - TSEG_GAP;
    }
    int room = right - left;
    char cut[sizeof(win->title) + 4];
    const char *t = fit_text(win->title, UI_BOLD, TITLE_PX,
                             room > 0 ? room : 0, cut, sizeof(cut));
    int tw = ui_font_width(UI_BOLD, TITLE_PX, t);
    /* centred on a Mac, from the left on Windows */
    int tx = ui_win && !kiosk ? left : x + (w - tw) / 2;
    if (tx + tw > right)          /* off the middle, clear of the choice */
        tx = right - tw;
    if (tx < left)
        tx = left;
    ui_font_text(UI_BOLD, TITLE_PX, tx,
                 ui_font_baseline_in(TITLE_PX, y, TH), t,
                 focused ? L.title_text : L.title_dim);

    /* Not in the kiosk. There is nothing to minimise the window to,
       nowhere for it to grow into and nothing behind it to close it
       back to - three buttons that would all be lies. */
    if (!kiosk)
        draw_lights(win, focused);

    /* The grip: two short strokes the way the corner is pulled. A hint,
       not a handle to be modelled - and an application's content covers
       it, as it always did. */
    if (!kiosk && resizable(win) && h > TH + 8) {  /* (not a bare bar) */
        int gx = (x + w - 3) * 16, gy = (y + h - 3) * 16;
        for (int d = 3; d <= 7; d += 4)
            gfx_line16(gx, gy - d * 16, gx - d * 16, gy, 14, L.win_line, 255);
    }

content:

    /* An application window: compose its content buffer into the work
       area. A true-colour window goes a row at a time - its pixels are
       already what the framebuffer wants - and that is the faster of
       the two, not the slower. */
    if (win->content) {
        int bx = x + 1;
        int by = y + TH + 1;
        int pw = win->pcw;
        if (off && video_k() != 16) {
            /* Into a picture at the panel's size: the buffer one for
               one, from where the content area begins in it */
            const struct gfx_surface *pic = gfx_current();
            int px0 = P(bx), py0 = P(by);
            int w1 = P(bx + win->cw) - px0, h1 = P(by + win->ch) - py0;
            if (w1 > pw) w1 = pw;
            if (h1 > win->pch) h1 = win->pch;
            const uint32_t *rgb = (const uint32_t *)win->content;
            for (int j = 0; j < h1; j++)
                for (int i = 0; i < w1; i++) {
                    long at = (long)j * pw + i;
                    gfx_pblend_s(pic, px0 + i, py0 + j, win->truecolour ? rgb[at]
                                 : video_palette_rgb(win->content[at]), 255);
                }
        } else if (off) {
            /* Into a picture of logical pixels: each one the buffer's
               pixel at its corner */
            const uint32_t *rgb = (const uint32_t *)win->content;
            for (int j = 0; j < win->ch; j++)
                for (int i = 0; i < win->cw; i++) {
                    long at = (long)P(j) * pw + P(i);
                    gfx_put(bx + i, by + j, win->truecolour ? rgb[at]
                            : video_palette_rgb(win->content[at]));
                }
        } else if (video_k() != 16) {
            /* The buffer is the panel's pixels already: one for one,
               from where the content area begins on the panel */
            int px0 = P(bx), py0 = P(by);
            int w1 = P(bx + win->cw) - px0, h1 = P(by + win->ch) - py0;
            if (w1 > pw) w1 = pw;
            if (h1 > win->pch) h1 = win->pch;
            if (win->truecolour) {
                video_pblit_rgb(px0, py0, w1, h1,
                                (const uint32_t *)win->content, pw);
            } else {
                for (int j = 0; j < h1; j++)
                    for (int i = 0; i < w1; i++)
                        video_pputpixel_rgb(px0 + i, py0 + j,
                            video_palette_rgb(win->content[(long)j * pw + i]));
            }
        } else if (win->truecolour) {
            video_blit_rgb(bx, by, win->cw, win->ch,
                           (const uint32_t *)win->content, win->cw);
        } else {
            for (int j = 0; j < win->ch; j++)
                for (int i = 0; i < win->cw; i++)
                    video_putpixel(bx + i, by + j,
                                   win->content[j * win->cw + i]);
        }
    }
}

/* --- Windows on their way ---------------------------------------------------
 *
 * A window that appears out of nowhere, or vanishes into the dock
 * without a trace, makes the eye search for where it went. So for a
 * few frames it is shown on its way: opening, it grows the last tenth
 * of its size as it comes up out of nothing; minimised, it shrinks into
 * its tile in the dock and fades; brought back, it comes out of the
 * tile the same way.
 *
 * The window is drawn once into a picture of its own and the picture
 * drawn at the size of the moment - which costs a window's worth of
 * memory, so a window too large for the picture just appears, as all
 * of them used to.
 */
#define ANIM_NONE    0
#define ANIM_OPEN    1
#define ANIM_MIN     2
#define ANIM_RESTORE 3
#define ANIM_FRAMES  10             /* a fifth of a second at 50 frames */
#define ANIM_PX      (640 * 480)    /* the largest window that is animated */

static uint32_t *anim_px;
static int anim_tried;
static int anim_k;                   /* the scale the picture is sized for */
static uint32_t anim_room;           /* in the panel's pixels */
static volatile int anim_drawing;    /* it is in use this very moment */

/* The picture's memory given back: it is a megabyte and more, wanted for
   a fifth of a second at a time. again: the next window on its way may
   ask for another - not where there was no memory for a window, which
   would soon stand there again. 1 = something was given back. */
static int anim_let_go(int again)
{
    if (!anim_px || anim_drawing)
        return 0;
    win_buf_free((uint8_t *)anim_px, anim_room * 4u);
    anim_px = (uint32_t *)0;
    anim_tried = !again;
    return 1;
}

/* How long a way takes: the 'motion' setting - 0 is none at all (for
   whoever would rather the screen stayed still), 1 the usual, and more
   is that many times slower, slow enough to watch every frame */
static uint32_t anim_frames = ANIM_FRAMES;

static void anim_start(int i, int kind)
{
    if (kiosk)                     /* one window, which goes nowhere */
        return;
    uint32_t m = config_get_num("motion", 1);
    if (m == 0)
        return;
    anim_frames = ANIM_FRAMES * (m > 10 ? 10 : m);
    wins[i].anim = kind;
    wins[i].anim_at = frames;
}

/* How far along, 0..256 - easing out: quick at first, settling at the
   end, the way a thing that is thrown and caught moves */
static int anim_progress(const struct window *win)
{
    uint32_t age = frames - win->anim_at;
    if (age >= anim_frames)
        return 256;
    int u = 256 - (int)(age * 256 / anim_frames);
    return 256 - u * u / 256 * u / 256;
}

static int lerp(int a, int b, int p)
{
    return a + (b - a) * p / 256;
}

/* Where the window's tile in the dock is: (x, y) and its side. 0 when
   the window has none - it is on another desktop. */
static int win_tile(const struct window *win, int *x, int *y, int *t)
{
    struct dock d;
    dock_geom(&d);
    int j = 0;
    for (int i = 0; i < MAX_WIN; i++) {
        if (!here(i))
            continue;
        if (&wins[i] == win) {
            int k = d.n_l + j < DOCK_SLOTS ? d.n_l + j : DOCK_SLOTS - 1;
            *x = d.kx[k];
            *y = d.ky[k];
            *t = d.ks[k];
            return 1;
        }
        j++;
    }
    return 0;
}

/* Draws the window as it is on its way; 0 when it cannot be (and then
   it is drawn, or not, as if it were not moving) */
static int draw_animated(const struct window *win, int focused)
{
    /* The picture is the panel's pixels, so that the window on its way
       is as sharp as the window at rest - and the last frame of the way
       is the window itself, pixel for pixel */
    if (anim_k != video_k()) {
        anim_let_go(1);
        anim_tried = 0;
    }
    if (!anim_px && !anim_tried) {
        anim_tried = 1;
        anim_k = video_k();
        anim_room = (uint32_t)((long)ANIM_PX * anim_k * anim_k / 256);
        uint32_t a = pmm_alloc_contiguous((anim_room * 4 + 4095) / 4096);
        anim_px = (uint32_t *)(uintptr_t)a;
    }
    if (!anim_px || (uint32_t)(P(win->w) * P(win->h)) > anim_room)
        return 0;

    int p = anim_progress(win);
    int x = win->x, y = win->y, w = win->w, h = win->h;
    /* from (x0, y0, w0, h0, a0) to (x1, ...) */
    int x0 = x, y0 = y, w0 = w, h0 = h, a0 = 255;
    int x1 = x, y1 = y, w1 = w, h1 = h, a1 = 255;
    int tx, ty, t;
    if (win->anim == ANIM_OPEN) {
        w0 = w * 9 / 10;
        h0 = h * 9 / 10;
        x0 = x + (w - w0) / 2;
        y0 = y + (h - h0) / 2;
        a0 = 0;
    } else if (win_tile(win, &tx, &ty, &t)) {
        /* the tile keeps the window's proportions, its middle on the
           tile's middle */
        int sw = w > h ? t : t * w / h, sh = w > h ? t * h / w : t;
        int sx = tx + (t - sw) / 2, sy = ty + (t - sh) / 2;
        if (win->anim == ANIM_MIN) {
            x1 = sx; y1 = sy; w1 = sw; h1 = sh; a1 = 0;
        } else {
            x0 = sx; y0 = sy; w0 = sw; h0 = sh; a0 = 0;
        }
    } else {
        return 0;
    }
    int cx = lerp(x0, x1, p), cy = lerp(y0, y1, p);
    int cw = lerp(w0, w1, p), ch = lerp(h0, h1, p), a = lerp(a0, a1, p);
    if (cw < 2 || ch < 2 || a <= 0)
        return 1;

    /* The window at its own size, into the picture */
    struct window at0 = *win;
    at0.x = 0;
    at0.y = 0;
    int pw = P(w), ph = P(h);
    anim_drawing = 1;
    struct gfx_surface s = { anim_px, pw, ph, pw, video_k() };
    gfx_target(&s);
    grain_ox = P(x);
    grain_oy = P(y);
    draw_body(&at0, focused, 1);
    grain_ox = grain_oy = 0;
    gfx_target((const struct gfx_surface *)0);

    int r = WR * cw / w;
    gfx_shadow(cx, cy, cw, ch, r, SHADOW_S,
               (focused ? L.shadow_a : L.shadow_a * 3 / 5) * a / 255,
               SHADOW_DY);
    gfx_blit_scaled(cx, cy, cw, ch, r, anim_px, pw, ph, pw, a);
    anim_drawing = 0;
    return 1;
}

/* The windows whose way is over stop being on it */
static void anim_settle(void)
{
    for (int i = 0; i < MAX_WIN; i++)
        if (wins[i].anim && frames - wins[i].anim_at >= anim_frames)
            wins[i].anim = ANIM_NONE;
}

static void draw_window(const struct window *win)
{
    int focused = focus_idx >= 0 && win == &wins[focus_idx];
    if (win->anim && draw_animated(win, focused))
        return;
    if (win->minimized)            /* minimised - visible only in the dock */
        return;

    if (win->bare) {               /* the content, edge to edge, and no
                                      more: corners and a shadow would
                                      only eat the screen's corners */
        draw_body(win, focused, 0);
        return;
    }
    int x = win->x, y = win->y, w = win->w, h = win->h;

    /* The shadow first, under everything: deeper under the window that
       is listening, which is how the eye finds it without reading */
    if (ui_weave)                      /* cloth stands further off */
        gfx_shadow(x, y, w, h, WR, focused ? WEAVE_SHADOW_S : SHADOW_S,
                   focused ? L.shadow_a : L.shadow_a * 3 / 5,
                   focused ? WEAVE_SHADOW_DY : SHADOW_DY);
    else
        gfx_shadow(x, y, w, h, WR, SHADOW_S,
                   focused ? L.shadow_a : L.shadow_a * 3 / 5, SHADOW_DY);
    gfx_round_save(x, y, w, h, WR, corner_keep);

    draw_body(win, focused, 0);

    /* Round corners - the content's too - and one soft line round the
       whole, which is what says where a light window ends on a light
       background */
    gfx_round_apply(x, y, w, h, WR, corner_keep);
    gfx_rring16(x * 16, y * 16, w * 16, h * 16, WR * 16, 16, L.win_line,
                ui_weave ? 255 : focused ? 220 : 170);
    /* the selvedge is the window's edge there, whole: over the line,
       between the corners */
    if (ui_weave && focused && !kiosk)
        gfx_fill(x + WR, y, w - 2 * WR, SELVEDGE_H, L.accent, 255);
}

/* Over a full-screen window the bar, when it comes out, would cover the
   window's title bar and with it the only way out of full screen: on a
   Mac the title bar slides down under the bar, and so it does here - a
   copy of it, drawn right below */
static void draw_full_title(void)
{
    int fw = full_win();
    if (fw < 0 || !bar_peek || wins[fw].bare)
        return;                        /* (a program's own full screen is
                                          left the program's way) */
    static struct window strip;
    strip = wins[fw];
    strip.y = BAR_H;
    strip.h = TH + 1;
    strip.content = (void *)0;              /* the bar alone, no body */
    gfx_shadow(strip.x, strip.y, strip.w, strip.h, 0, SHADOW_S,
               L.shadow_a, SHADOW_DY);
    draw_body(&strip, 1, 0);
}

/* Is the point on a window's title bar (the drag handle) */
static int on_titlebar(const struct window *win, int x, int y)
{
    return x >= win->x && x < win->x + win->w &&
           y >= win->y && y < win->y + TH;
}

/* Goes to another desktop. Nothing moves and nothing is redrawn by
   hand: the next frame simply asks here(i) about other windows.
   Whatever the hand was in the middle of ends - a drag that carried
   on across a switch would drop a window on a desktop nobody was
   looking at. */
static void desk_switch(int d)
{
    if (d < 0 || d >= DESK_N || d == cur_desk)
        return;
    cur_desk = d;
    drag_idx = -1;
    resize_idx = -1;
    content_drag = -1;
    desktop_drag_icon = -1;
    desktop_selected = desktop_last = -1;
    menu_open = 0;

    /* The focus goes to the topmost window that is there, so that
       typing after a switch lands somewhere a person can see. */
    focus_idx = -1;
    int ord[MAX_WIN];
    int n = zorder(ord);
    for (int k = n - 1; k >= 0; k--)
        if (!wins[ord[k]].minimized && wins[ord[k]].content) {
            focus_idx = ord[k];
            break;
        }
}

/* Takes the window that has the focus along. Moving it out of sight
   and staying behind would be a way of losing a window, so we follow
   it - which is also what the hand expects, having pushed it. */
static void desk_take(int d)
{
    if (d < 0 || d >= DESK_N || d == cur_desk)
        return;
    if (focus_idx >= 0 && wins[focus_idx].used)
        wins[focus_idx].desk = d;
    desk_switch(d);
}

static void toggle_show_desktop(void)
{
    if (hidden_by_show) {                 /* bring back what it hid */
        for (int i = 0; i < MAX_WIN; i++)
            if (hidden_by_show & (1u << i)) {
                if (wins[i].used) {
                    wins[i].minimized = 0;
                    anim_start(i, ANIM_RESTORE);
                }
            }
        hidden_by_show = 0;
        return;
    }
    for (int i = 0; i < MAX_WIN; i++) {
        if (!here(i) || wins[i].minimized)
            continue;
        wins[i].minimized = 1;
        anim_start(i, ANIM_MIN);
        hidden_by_show |= 1u << i;
        if (focus_idx == i)
            focus_idx = -1;
    }
}


/* Which window is under that point, or -1. Asked from the top of the
   pile down, because that is the one a person sees there. The top bar
   and the desktop below it are DRAWN under the windows, so what is
   drawn under them must not take their clicks either. */
static int window_at(int x, int y)
{
    int ord[MAX_WIN];
    int n = zorder(ord);
    for (int k = n - 1; k >= 0; k--) {
        struct window *w = &wins[ord[k]];
        if (!w->minimized && in_rect(x, y, w->x, w->y, w->w, w->h))
            return ord[k];
    }
    return -1;
}

/* Snapping a window to an edge of the screen.
 *
 * A window pulled against the left edge takes the left half, against
 * the right edge the right half, against the top the whole screen.
 * It is the fastest way there is to put two things side by side, and
 * it costs nothing to learn: the window goes where it was pushed.
 *
 * While the button is still down the place the window WOULD take is
 * drawn as an outline. A window that jumps somewhere on release,
 * unannounced, is a window that got away - the outline is the
 * question, and letting go is the answer.
 *
 * The decision is made from the WINDOW's position, not the pointer's:
 * the pointer can be at the very edge while the window is still short
 * of it (a drag is clamped so a window never leaves the screen), and
 * what a person is aiming with is the window. The pointer only says
 * which edge was meant, so that a window wide enough to touch both
 * sides at once does not snap wherever it happens to be let go. */
#define SNAP_NONE  0
#define SNAP_LEFT  1
#define SNAP_RIGHT 2
#define SNAP_FULL  3
#define SNAP_EDGE  8              /* how near the edge counts as at it */
static int snap_hint;             /* where the dragged window would land */

/* What the window would become. The halves fill the space between the
   bar and the dock, as a maximised window does. */
static void snap_geom(int where, int *x, int *y, int *w, int *h)
{
    int l = work_left(), r = work_right();
    *x = l;
    *y = work_top();
    *w = r - l;
    *h = work_bottom() - work_top();
    if (where == SNAP_LEFT)
        *w = (r - l) / 2;
    else if (where == SNAP_RIGHT) {
        *x = l + (r - l) / 2;
        *w = r - *x;
    }
}

static int snap_where(int i, int mx, int my)
{
    const struct window *win = &wins[i];
    int sw = video_w(), sh = video_h();

    if (mx < sw / 4 && win->x <= work_left() + SNAP_EDGE)
        return SNAP_LEFT;
    if (mx > sw - sw / 4 && win->x + win->w >= work_right() - SNAP_EDGE)
        return SNAP_RIGHT;
    /* The top comes last, so that a corner gives a half - two windows
       side by side is what somebody dragging into a corner wants, and
       the whole screen is one button away anyway. */
    if (my < sh / 4 && win->y <= work_top() + SNAP_EDGE)
        return SNAP_FULL;
    return SNAP_NONE;
}

/* Mouse handling: clicks (close, buttons) and window dragging.
   Clicks take precedence over dragging; both are counted on the
   left-button press edge, so that one click = one action. */
static int prev_right;      /* the previous right-button state */
static int prev_alt;        /* the right and middle ones, for windows */


/* Two clicks on the same title bar, close together in time, are one
   gesture: fill the screen, or give the window its size back. Every
   system does this, and a person who has used one tries it here within
   the first minute.
 *
 * "Close together" is six tenths of a second - by the clock, not in
 * frames, since a busy machine draws fewer of them and the hand is no
 * slower for it. That is the value every system settles near: shorter
 * and a hand misses it on a machine that is busy, longer and two
 * separate clicks (which is how a window is raised, then raised again)
 * start counting as one gesture. */
#define DOUBLE_TICKS 60
static uint32_t last_title_click;
static int last_title_win = -1;

/* The search and the notifications (below): what the input asks of them */
static volatile int search_open;
static volatile int locked;            /* the lock screen (below) is up */
static int lock_out;                   /* it was a log out, not a lock */
/* How this lock opens (USER_UNLOCK_*), taken from the account when it
   comes; a swipe in progress - how far up, from where - and a key that
   asked for the same */
static int lock_mode;
static int swipe_from = -1, swipe_dy;
static volatile int swipe_go;
/* The question before logging out, restarting or shutting down: which
   of session_items[] is being asked about, or -1. The answer is acted
   on by the desktop's own thread (ask_go) - a key arrives in an
   interrupt, and turning the machine off is not an interrupt's work. */
static volatile int ask = -1;
static volatile int ask_go;
static int ask_h(void) { return ask == 0 ? ABOUT_H : ASK_H; }  /* 0: About */
static int ask_x(void) { return (video_w() - ASK_W) / 2; }
static int ask_y(void) { return (video_h() - ask_h()) / 2; }
static int ask_btn_y(void) { return ask_y() + ask_h() - ASK_PAD - ASK_BTN_H; }
/* The one that does it is on the right, where the eye ends up; Cancel
   is next to it */
static int ask_do_x(void) { return ask_x() + ASK_W - ASK_PAD - ASK_BTN_W; }
static int ask_no_x(void) { return ask_do_x() - ASK_BTN_GAP - ASK_BTN_W; }
static void search_click(int mx, int my);
static void search_close(void);
static int search_key(char c);
static int island_press(int mx, int my);
static int island_wheel(int mx, int my, int notches);
static void island_pointer(int mx, int my, int pressed);
static int threads_open;
static void threads_show(const char *from);
static int threads_click(int mx, int my);
static int threads_key(char c);
static int desktop_spawn_app(const char *command);
static int setup_mode;

/* A program's window brought up if it is open - on this desktop or not
   - and the program started if it is not: a second calendar is not
   what a click on the date asks for */
static void open_or_raise(const char *app)
{
    char name[24];
    for (int i = 0; i < MAX_WIN; i++) {
        struct window *w = &wins[i];
        if (!w->used || !w->content || w->owner < 0 ||
            !task_name_of(w->owner, name, sizeof(name)) || strcmp(name, app))
            continue;
        if (w->desk != cur_desk)
            desk_switch(w->desk);
        if (w->minimized)
            anim_start(i, ANIM_RESTORE);
        w->minimized = 0;
        focus_idx = i;
        raise_win(i);
        return;
    }
    int from = icon_of_app(app);
    remember_launch(desktop_spawn_app(app), from,
                    from >= 0 ? icons[from].art : art_of_app(app));
}

static void command_append(char *out, int cap, int *used, const char *text)
{
    while (*text && *used < cap - 1)
        out[(*used)++] = *text++;
    out[*used] = '\0';
}

static void command_number(char *out, int cap, int *used, int value)
{
    char digits[12];
    int n = 0;
    unsigned v = (unsigned)value;
    do {
        digits[n++] = (char)('0' + v % 10);
        v /= 10;
    } while (v && n < (int)sizeof(digits));
    while (n && *used < cap - 1)
        out[(*used)++] = digits[--n];
    out[*used] = '\0';
}

static void desktop_launch_files(const char *command)
{
    int from = icon_of_app("gfiles");
    remember_launch(exec_spawn(command), from,
                    from >= 0 ? icons[from].art : art_of_app("gfiles"));
}

/* Programs the desktop starts with a flag of their own. --theme-bar
   gives the window the system's theme bar (SYS64_WIN_THEMEBAR): Swatch
   shows ProtonUI v2's controls in either theme, and a person who
   started it from the loom or the menu should find the two themes in
   its title bar. */
static const struct { const char *app, *flags; } launch_flags[] = {
    { "gswatch", "--theme-bar" },
};
#define LAUNCH_FLAGS_N ((int)(sizeof(launch_flags) / sizeof(launch_flags[0])))

static int desktop_spawn_app(const char *command)
{
    for (int k = 0; k < LAUNCH_FLAGS_N; k++) {
        if (strcmp(command, launch_flags[k].app))
            continue;
        char line[64];
        int n = 0;
        line[0] = '\0';
        command_append(line, sizeof(line), &n, command);
        command_append(line, sizeof(line), &n, " ");
        command_append(line, sizeof(line), &n, launch_flags[k].flags);
        return exec_spawn(line);
    }
    if (!strcmp(command, "gfiles")) {
        char home[64], line[96];
        if (!desktop_home_path(home, sizeof(home)))
            return exec_spawn(command);
        int n = 0;
        line[0] = '\0';
        command_append(line, sizeof(line), &n, "gfiles --home ");
        command_append(line, sizeof(line), &n, home);
        command_append(line, sizeof(line), &n, " /");
        return exec_spawn(line);
    }
    /* The browser is WebKit's (weft) where the system has it - the
       loader brought apps64.img (kernel/initrd.c) - and litehtml's
       otherwise */
    if (!strcmp(command, WEB_APP) && prog_exists(WEBKIT_APP))
        return exec_spawn(WEBKIT_APP);
    return exec_spawn(command);
}

/* --- the schedule: programs started at a time of day ----------------
 *
 * ~/.schedule (user/usched.h) names programs to start at a time - Mend
 * puts its copy at night there - and they are started here, in the
 * session of the person signed in, as though they had been clicked.
 * When each last ran is kept in ~/.schedule-ran, so that a task the
 * machine was off for is started once when it is next on. Only a file
 * of the person's own (or the system's) is read: a schedule somebody
 * else could write would start programs as this person. */

static char sched_who[32];               /* whose ran-file is loaded */
static unsigned sched_ran_id[SCHED_MAX];
static long long sched_ran_min[SCHED_MAX];
static int sched_ran_n;
static long long sched_seen = -1;        /* the minute last looked at */
static int sched_warned;                 /* said once that it is not theirs */

static int account_uid_of(const char *who)
{
    char name[32];
    int id, level;
    for (int i = 0;
         user_account_info(i, name, sizeof(name), &id, &level) == 0; i++)
        if (!strcmp(name, who))
            return id;
    return -1;
}

/* A file of the home read whole into buf (up to cap - 1 bytes and a
   zero): its length, or -1 - and -2 when it is somebody else's */
static int sched_read(const char *file, int uid, char *buf, int cap)
{
    char home[64], path[96];
    if (!desktop_home_path(home, sizeof(home)) ||
        !path_append(path, sizeof(path), home, file))
        return -1;
    int slot = fs_open(FS_ROOT, path, 0);
    if (slot < 0)
        return -1;
    int owner = fs_owner(slot);
    if (owner != 0 && owner != uid)
        return -2;
    int n = fs_read_at(slot, 0, buf, (uint32_t)cap - 1);
    if (n < 0)
        return -1;
    buf[n] = 0;
    return n;
}

static void sched_save_ran(int uid)
{
    char home[64], path[96], buf[SCHED_MAX * 24];
    int n = 0;
    for (int k = 0; k < sched_ran_n; k++) {
        int w = sched_format_ran(sched_ran_id[k], sched_ran_min[k], buf + n,
                                 (int)sizeof(buf) - n);
        if (w < 0)
            break;
        n += w;
    }
    if (!desktop_home_path(home, sizeof(home)) ||
        !path_append(path, sizeof(path), home, ".schedule-ran"))
        return;
    int slot = fs_open(FS_ROOT, path, 1);
    if (slot < 0 || fs_truncate(slot) < 0 ||
        fs_write_at(slot, 0, buf, (uint32_t)n) != n) {
        printk("[schedule] could not keep when the tasks ran\n");
        return;
    }
    if (uid > 0)
        fs_set_owner(slot, uid);
}

static void schedule_step(void)
{
    const char *who = user_current_name();
    if (!fs_ready() || setup_mode || !who || !who[0])
        return;
    struct rtc_time r;
    rtc_read(&r);
    if (r.month < 1 || r.month > 12 || r.day < 1 || r.day > 31)
        return;
    long long now = sched_minute(r.year, r.month, r.day, r.hour, r.min);
    int same = !strcmp(who, sched_who);
    if (same && now == sched_seen)
        return;                          /* once a minute is enough */
    int uid = account_uid_of(who);
    if (uid < 0)
        return;
    if (!same) {
        /* somebody else signed in: their own record of what ran */
        static char ran[SCHED_MAX * 24 + 1];
        int n = sched_read(".schedule-ran", uid, ran, sizeof(ran));
        sched_ran_n = n > 0 ? sched_parse_ran(ran, n, sched_ran_id,
                                              sched_ran_min, SCHED_MAX) : 0;
        int i = 0;
        for (; who[i] && i < (int)sizeof(sched_who) - 1; i++)
            sched_who[i] = who[i];
        sched_who[i] = 0;
        sched_warned = 0;
    }
    sched_seen = now;

    static char text[SCHED_FILE_MAX + 1];
    static struct sched_task task[SCHED_MAX];
    int n = sched_read(".schedule", uid, text, sizeof(text));
    if (n == -2) {
        if (!sched_warned)
            printk("[schedule] ~/.schedule is not %s's own: passed over\n",
                   who);
        sched_warned = 1;
        return;
    }
    sched_warned = 0;
    int count = n > 0 ? sched_parse(text, n, task, SCHED_MAX, 0) : 0;

    /* the record, for the tasks there are now: a task taken out of the
       file is forgotten, one put in is due from now on */
    unsigned ids[SCHED_MAX];
    long long mins[SCHED_MAX];
    int kept = 0, changed = 0;
    for (int t = 0; t < count; t++) {
        unsigned id = sched_id(&task[t]);
        long long due = sched_prev(&task[t], now), ran = -1;
        int dup = 0;
        for (int k = 0; k < kept; k++)
            dup |= ids[k] == id;
        if (dup)
            continue;                    /* the same line twice: once */
        for (int k = 0; k < sched_ran_n; k++)
            if (sched_ran_id[k] == id)
                ran = sched_ran_min[k];
        if (ran < 0) {
            ran = due == now ? due - 1 : now;
            changed = 1;
        }
        if (ran < due) {
            char prog[16];
            int p = 0;
            while (task[t].cmd[p] && task[t].cmd[p] != ' ' &&
                   p < (int)sizeof(prog) - 1) {
                prog[p] = task[t].cmd[p];
                p++;
            }
            prog[p] = 0;
            int from = icon_of_app(prog);
            int pid = desktop_spawn_app(task[t].cmd);
            printk("[schedule] %s '%s'%s\n", pid >= 0 ? "started" : "could not start",
                   task[t].cmd, due < now ? " (missed while off)" : "");
            if (pid >= 0)
                remember_launch(pid, from,
                                from >= 0 ? icons[from].art : art_of_app(prog));
            ran = now;
            changed = 1;
        }
        ids[kept] = id;
        mins[kept] = ran;
        kept++;
    }
    if (kept != sched_ran_n)
        changed = 1;
    sched_ran_n = kept;
    for (int k = 0; k < kept; k++) {
        sched_ran_id[k] = ids[k];
        sched_ran_min[k] = mins[k];
    }
    if (changed)
        sched_save_ran(uid);
}

static void desktop_open_icon(int index)
{
    char home[64], path[80], command[128];
    /* A machine started from the stick with no disk of ThreadOS's has
       no home, no Desktop and no Trash: say so, rather than open Files
       on an empty root or open nothing at all */
    if (!fs_ready()) {
        desktop_notify(locale_text("Nowhere to keep files"),
                       locale_text("No disk with ThreadOS on it"));
        return;
    }
    user_current_home();
    if (!desktop_home_path(home, sizeof(home)))
        return;
    if (index == 0) {
        memcpy(path, home, (uint32_t)(strlen(home) + 1));
        command[0] = '\0';
        int n = 0;
        command_append(command, sizeof(command), &n, "gfiles ");
        command_append(command, sizeof(command), &n, path);
        desktop_launch_files(command);
    } else if (index == 1) {
        if (!path_append(path, sizeof(path), home, "Desktop"))
            return;
        command[0] = '\0';
        int n = 0;
        command_append(command, sizeof(command), &n, "gfiles ");
        command_append(command, sizeof(command), &n, path);
        desktop_launch_files(command);
    } else if (index == 2) {
        if (!path_append(path, sizeof(path), home, ".Trash"))
            return;
        command[0] = '\0';
        int n = 0;
        command_append(command, sizeof(command), &n, "gfiles ");
        command_append(command, sizeof(command), &n, path);
        desktop_launch_files(command);
    } else if (index - 3 < desktop_item_n) {
        if (!path_append(path, sizeof(path), home, "Desktop"))
            return;
        command[0] = '\0';
        int n = 0;
        command_append(command, sizeof(command), &n, "gfiles --open-index ");
        command_number(command, sizeof(command), &n,
                       desktop_items[index - 3].dir_index);
        command_append(command, sizeof(command), &n, " ");
        command_append(command, sizeof(command), &n, path);
        desktop_launch_files(command);
    }
}

static void desktop_context_action(int action)
{
    if (action == 2) {
        desktop_read_items();
        desktop_selected = -1;
        context_open = 0;
        return;
    }
    char home[64], path[80], command[128];
    if (!desktop_home_path(home, sizeof(home)) ||
        !path_append(path, sizeof(path), home, "Desktop"))
        return;
    command[0] = '\0';
    int n = 0;
    command_append(command, sizeof(command), &n,
                   action == 0 ? "gfiles --new-folder "
                               : "gfiles --new-file ");
    command_append(command, sizeof(command), &n, path);
    context_open = 0;
    desktop_launch_files(command);
}

/* Asleep until somebody comes back (kernel/power.c). It is the firmware
   that says the power button was pressed or the lid opened: a machine
   that does not hear from it could be left with no way to wake it, so
   that one stays awake and says why. */
static void session_sleep(void)
{
    if (power_ready() > 0)
        suspend_ask();
    else
        desktop_notify(locale_text("The computer cannot sleep"),
                       locale_text("Its firmware could not be read."));
}

/* Entry k of the menu, done: programs first, then the system's */
static void menu_activate(int k)
{
    menu_open = 0;
    menu_sel = -1;
    if (k < MENU_N) {
        /* Started from the menu, which names programs - so its face is
           looked up by name */
        int from = icon_of_app(menu_items[k]);
        remember_launch(desktop_spawn_app(menu_items[k]), from,
                        from >= 0 ? icons[from].art
                                  : art_of_app(menu_items[k]));
    } else if (k - MENU_N == SESS_LOCK) {
        desktop_lock();
    } else if (k - MENU_N == SESS_SLEEP) {
        session_sleep();
    } else if (k - MENU_N < SESS_N) {
        ask = k - MENU_N;            /* a question, or the About card */
    }
}

static void handle_input(int mx, int my, int buttons)
{
    int pressed = buttons & 0x01;
    int right = buttons & 0x02;

    /* The pointer moving takes the choosing back from the keys */
    if (mx != mouse_x || my != mouse_y)
        menu_sel = -1;
    mouse_x = mx;
    mouse_y = my;
    if (my < BAR_H && bar_visible())
        bar_until = frames + 3 * FRAME_HZ;
    if (menu_go >= 0) {
        int k = menu_go;
        menu_go = -1;
        if (menu_open)
            menu_activate(k);
    }
    if (lv_go)
        lv_take();
    if (loom_view && (!ui_weave || locked))
        loom_view = 0;
    if (loom_view && pressed && !prev_pressed) {
        loom_view_click(mx, my);
        prev_pressed = pressed;
        return;
    }
    /* Counted, not remembered: two keyboards - or a keyboard's two
       interfaces - pressing within one frame are two presses */
    int steps = __atomic_exchange_n(&vol_steps, 0, __ATOMIC_ACQ_REL);
    int mutes = __atomic_exchange_n(&vol_mutes, 0, __ATOMIC_ACQ_REL);
    if (steps) {
        /* in steps of five, and a step up from silence is a sound */
        hda_set_volume(hda_volume() + 5 * steps);
        hda_set_mute(0);
    }
    if (mutes & 1)
        hda_set_mute(!hda_muted());
    if (steps || mutes) {
        hda_remember();
        isl_light = 0;
        vol_until = frames + 3 * FRAME_HZ / 2;
    }

    /* Locked: the pointer reaches nothing */
    if (locked) {
        if (setup_mode && pressed && !prev_pressed)
            welcome_press(mx, my);
        /* A swipe up opens a lock that asks for nothing: a fifth of the
           screen is a decision, less springs back */
        if (!setup_mode && !lock_out && lock_mode == USER_UNLOCK_SWIPE) {
            if (pressed && !prev_pressed)
                swipe_from = my;
            if (pressed && swipe_from >= 0)
                swipe_dy = swipe_from - my > 0 ? swipe_from - my : 0;
            if (!pressed && swipe_from >= 0) {
                if (swipe_dy >= video_h() / 5)
                    swipe_go = 1;
                swipe_from = -1;
                swipe_dy = 0;
            }
        }
        prev_pressed = pressed;
        prev_right = right;
        (void)mouse_take_scroll();
        return;
    }

    /* A question on the screen: its two buttons are all there is to
       click. A click beside them is not an answer - not even "no" -
       because a click that misses is not a decision. */
    if (ask >= 0) {
        if (pressed && !prev_pressed &&
            my >= ask_btn_y() && my < ask_btn_y() + ASK_BTN_H) {
            if (mx >= ask_no_x() && mx < ask_no_x() + ASK_BTN_W &&
                ask != SESS_ABOUT)
                ask = -1;
            else if (mx >= ask_do_x() && mx < ask_do_x() + ASK_BTN_W)
                ask_go = 1;
        }
        prev_pressed = pressed;
        prev_right = right;
        (void)mouse_take_scroll();
        return;
    }

    /* In the kiosk there is nothing to click but the one window and
       the one button the environment itself offers. Everything the
       dock, the menu, the bar and the desktop switch would have
       done is simply not reachable - which is the whole point of the
       mode. */
    if (kiosk) {
        int notch = mouse_take_scroll();
        int wi = window_at(mx, my);
        if (notch && wi >= 0 && wins[wi].content) {
            struct window *w = &wins[wi];
            int cx = mx - (w->x + 1), cy = my - (w->y + TH + 1);
            if (cx >= 0 && cy >= 0 && cx < w->cw && cy < w->ch)
                win_enqueue(w, WEV_SCROLL, cx, cy, notch);
        }
        if (pressed && !prev_pressed) {
            if (!kiosk_bare() &&
                in_rect(mx, my, kiosk_btn_x(), kiosk_btn_y(),
                        KIOSK_BTN_W, KIOSK_BTN_H)) {
                printk("Restarting...\n");
                if (!acpi_reboot())
                    outb(0x64, 0xFE);
            } else if (wi >= 0 && wins[wi].content) {
                struct window *w = &wins[wi];
                int cx = mx - (w->x + 1), cy = my - (w->y + TH + 1);
                if (cx >= 0 && cy >= 0 && cx < w->cw && cy < w->ch)
                    win_enqueue(w, WEV_CLICK, cx, cy, 1);
            }
        }
        prev_pressed = pressed;
        prev_right = right;
        return;
    }

    /* The wheel goes to the window under the POINTER, not to the one
       with the focus. That is how every other machine does it and it
       is the right way round: a person looking at a list scrolls it by
       pointing at it, without first making it the window that hears
       the keyboard. */
    int notches = mouse_take_scroll();
    if (notches && !island_wheel(mx, my, notches)) {
        int wi = window_at(mx, my);
        if (wi >= 0 && wins[wi].content) {
            struct window *w = &wins[wi];
            int cx = mx - (w->x + 1);
            int cy = my - (w->y + TH + 1);
            if (cx >= 0 && cy >= 0 && cx < w->cw && cy < w->ch)
                win_enqueue(w, WEV_SCROLL, cx, cy, notches);
        }
    }

    /* The desktop gets its own actions; a window's right button still
       belongs to the application that drew it - and so does the middle
       one, which the desktop has no use for. */
    int alt = buttons & 0x06;
    if (alt && !prev_alt) {
        int k = window_at(mx, my);
        if (k >= 0) {
            struct window *w = &wins[k];
            int cx = mx - (w->x + 1);
            int cy = my - (w->y + TH + 1);
            if (cx >= 0 && cx < w->cw && cy >= 0 && cy < w->ch)
                win_enqueue(w, WEV_ALTCLICK, cx, cy, alt & ~prev_alt);
        }
    }
    prev_alt = alt;
    if (right && !prev_right) {
        tmenu = -1;
        if (window_at(mx, my) < 0 && my >= work_top() && my < work_bottom() &&
            dock_hit(mx, my) < 0) {
            context_at(mx, my);
        } else {
            menu_open = 0;
            context_open = 0;
            tmenu = dock_hit(mx, my);
            if (tmenu == TB_START)
                tmenu = -1;
        }
    }
    prev_right = right;

    /* The search and the menus are above everything else, and take a
       click before anything under them can - the island too, which
       comes after them */
    island_pointer(mx, my, pressed);
    if (pressed && !prev_pressed && search_open) {
        search_click(mx, my);
        prev_pressed = pressed;
        return;
    }

    if (pressed && !prev_pressed && context_open) {
        int row = (my - context_py - MENU_PAD) / MENU_ROW;
        if (in_rect(mx, my, context_px, context_py, MENU_W, context_h()) &&
            my >= context_py + MENU_PAD &&
            row >= 0 && row < 3) {
            desktop_context_action(row);
        } else {
            context_open = 0;
        }
        prev_pressed = pressed;
        return;
    }

    /* Threads, when it is open, over the island and everything under */
    if (pressed && !prev_pressed && threads_click(mx, my)) {
        prev_pressed = pressed;
        return;
    }

    /* Under the menus and the search, over everything else */
    if (pressed && !prev_pressed && !context_open && island_press(mx, my)) {
        prev_pressed = pressed;
        return;
    }

    if (pressed && !prev_pressed && tmenu >= 0) {
        int t = tmenu;
        tmenu = -1;                    /* any click closes it */
        if (in_rect(mx, my, tmenu_x(t), tmenu_y(t), TMENU_W, tmenu_h(t))) {
            int i = (my - tmenu_y(t) - MENU_PAD) / MENU_ROW;
            if (my >= tmenu_y(t) + MENU_PAD && i < tmenu_n(t))
                tile_action(t, i);
            prev_pressed = pressed;    /* on it: nothing else */
            return;
        }
    }

    if (pressed && !prev_pressed) {     /* a press edge = a click */
        /* The menu bar is above everything, the way it is drawn. Its
           left end opens the menu; on the right are the desktop switch,
           and "show the desktop". */
        if (my < BAR_H && bar_visible()) {
            if (mx < logo_w()) {
                if (menu_on_bar())
                    menu_open = 0;
                else
                    menu_from_bar();
            } else if (in_rect(mx, my, net_x(), 0, STAT_W, BAR_H)) {
                menu_open = 0;
                stat_open = stat_open == STAT_NET ? STAT_NONE : STAT_NET;
            } else if (in_rect(mx, my, bt_x(), 0, STAT_W, BAR_H)) {
                menu_open = 0;
                stat_open = stat_open == STAT_BT ? STAT_NONE : STAT_BT;
            } else if (in_rect(mx, my, show_x(), 0, SHOW_W, BAR_H)) {
                menu_open = 0;
                toggle_show_desktop();
            } else if (mx >= desk_x0() && mx < desk_x0() + DESK_N * DESK_CELL) {
                menu_open = 0;
                desk_switch((mx - desk_x0()) / DESK_CELL);
            } else if (mx >= clock_x()) {
                /* The date is where a calendar is looked for, and how
                   full the memory is where the task manager is */
                menu_open = 0;
                open_or_raise("gcal");
            } else if (in_rect(mx, my, load_x(), 0, LOAD_W, BAR_H)) {
                menu_open = 0;
                open_or_raise("gtasks");
            } else {
                menu_open = 0;
            }
            prev_pressed = pressed;
            return;
        }
        if (status_card_click(mx, my)) {
            prev_pressed = pressed;
            return;
        }
        if (menu_open) {
            for (int i = 0; i < MENU_N; i++) {
                if (in_rect(mx, my, menu_item_x(i), menu_item_y(i), MENU_W,
                            MENU_ROW)) {
                    menu_activate(i);
                    prev_pressed = pressed;
                    return;
                }
            }
            for (int i = 0; i < SESS_N; i++) {
                if (in_rect(mx, my, menu_px, session_item_y(i), menu_w(),
                            SESS_ROW)) {
                    menu_activate(MENU_N + i);
                    prev_pressed = pressed;
                    return;
                }
            }
            menu_open = 0;                /* a click outside the menu - close it */
            if (in_rect(mx, my, menu_px, menu_py, menu_w(), menu_h())) {
                prev_pressed = pressed;   /* on its edge: nothing else */
                return;
            }
        }
        /* The dock, which is above the windows: a program's tile starts
           it, a window's tile brings that window up - from minimised,
           if it was - and gives it the keyboard. The same function the
           drawing asks, so a tile is clickable exactly where it is. */
        int tile = dock_hit(mx, my);
        if (tile == TB_START && ui_weave) {  /* the spool: loom view */
            menu_open = 0;
            search_close();
            lv_col = -1;
            loom_view = 1;
            prev_pressed = pressed;
            return;
        }
        if (tile == TB_START) {          /* Start: the menu, or away with it */
            if (menu_on_bar())
                menu_open = 0;
            else
                menu_from_bar();
            prev_pressed = pressed;
            return;
        }
        if (ui_win && taskbar_tray_click(mx, my)) {
            prev_pressed = pressed;
            return;
        }
        if (ui_weave && tile >= 0 && tile < 100) {
            /* a program on the loom that has a window here: the window,
               as its tile would (to the front, or away if it already
               is) - its thread under the program says it is there */
            int best = -1;
            for (int i = 0; i < MAX_WIN; i++)
                if (here(i) && launch_icon_of(&wins[i]) == tile &&
                    (best < 0 || i == focus_idx ||
                     (best != focus_idx && wins[i].z > wins[best].z)))
                    best = i;
            if (best >= 0)
                tile = tile_of_win(best);
        }
        if (tile >= 0 && tile < 100) {
            remember_launch(desktop_spawn_app(icons[tile].app), tile,
                            icons[tile].art);
            hop_at[tile] = frames;
            hop_set[tile] = 1;
            prev_pressed = pressed;
            return;
        }
        if (tile >= 100) {
            int j = 0;
            for (int i = 0; i < MAX_WIN; i++) {
                if (!here(i))
                    continue;
                if (j++ != tile - 100)
                    continue;
                /* On a taskbar the button of the window that already
                   has the keyboard puts it away, as Windows does */
                if (ui_win && focus_idx == i && !wins[i].minimized) {
                    wins[i].minimized = 1;
                    anim_start(i, ANIM_MIN);
                    focus_idx = -1;
                    break;
                }
                if (wins[i].minimized)   /* restore it if minimised */
                    anim_start(i, ANIM_RESTORE);
                wins[i].minimized = 0;
                focus_idx = i;
                raise_win(i);
                break;
            }
            prev_pressed = pressed;
            return;
        }
        {
            struct dock d;
            dock_geom(&d);
            if (dock_shown() && in_rect(mx, my, d.x, d.y, d.w, d.h)) {
                prev_pressed = pressed;   /* the glass between tiles */
                return;
            }
        }

        /* A full window's title bar, slid out under the bar while the
           bar is out (draw_full_title): its lights are where they are
           seen, and the green one gives the window its own size back */
        {
            int fw = full_win();
            if (fw >= 0 && bar_peek && !kiosk) {
                struct window strip = wins[fw];
                strip.y = BAR_H;
                if (on_light(&strip, 2, mx, my)) {
                    toggle_max(fw);
                    prev_pressed = pressed;
                    return;
                }
                if (on_light(&strip, 1, mx, my)) {
                    wins[fw].minimized = 1;
                    anim_start(fw, ANIM_MIN);
                    focus_idx = -1;
                    prev_pressed = pressed;
                    return;
                }
                if (on_light(&strip, 0, mx, my)) {
                    close_window(fw);
                    prev_pressed = pressed;
                    return;
                }
                if (my >= BAR_H && my < BAR_H + TH) {
                    prev_pressed = pressed;   /* the rest of the strip */
                    return;
                }
            }
        }

        int hit = 0;
        int ord[MAX_WIN];
        int n = zorder(ord);
        for (int k = n - 1; k >= 0; k--) {  /* from the topmost window downwards */
            int i = ord[k];
            struct window *w = &wins[i];
            if (w->minimized)               /* minimised - out of reach */
                continue;
            /* The lights - close, minimise, zoom. Not in the kiosk,
               where they are not drawn.
             *
             * Closing: a kernel window owns nothing, so it simply goes.
             * An application window belongs to a running process:
             * dropping it from under that process would leave it
             * drawing into a window that no longer exists. So we ASK -
             * and only insist when the asking goes unanswered. */
            if (!kiosk && on_light(w, 0, mx, my)) {
                close_window(i);
                hit = 1;
                break;
            }
            if (!kiosk && on_light(w, 1, mx, my)) {
                w->minimized = 1;
                anim_start(i, ANIM_MIN);
                if (focus_idx == i)
                    focus_idx = -1;
                hit = 1;
                break;
            }
            /* zoom: the window fills the room between the bar and the
               dock, which stay - and the same light puts it back, so
               one click undoes the other. (Full screen, with the bar
               and the dock out of the way, is the dock tile's menu.) */
            if (!kiosk && on_light(w, 2, mx, my)) {
                toggle_max(i);
                hit = 1;
                break;
            }
            /* the resize grip (bottom right corner). Pulling a
               maximised window's corner means it is no longer
               maximised - what it is now is whatever it is pulled to,
               and the size it came from is no longer worth going back
               to. */
            if (resizable(w) &&
                in_rect(mx, my, grip_x(w), grip_y(w), GRIP_SZ, GRIP_SZ)) {
                w->maxed = 0;
                w->full = 0;
                resize_idx = i;
                focus_idx = i;
                raise_win(i);
                hit = 1;
                break;
            }
            /* a theme in the window's theme bar: chosen here, and the
               program told which - the one it has is no news to it */
            int seg = tseg_hit(w, mx, my);
            if (seg >= 0) {
                if (seg != w->theme_on) {
                    w->theme_on = seg;
                    win_enqueue(w, WEV_THEME, 0, 0, seg);
                    scene_changed();
                }
                focus_idx = i;
                raise_win(i);
                last_title_win = -1;
                hit = 1;
                break;
            }
            /* the title bar -> start dragging (and focus).
               Dragging a maximised window puts it back to its own size
               first - as everywhere else - and it comes back under the
               cursor at the same place along its bar, so it does not
               jump out from under the hand. */
            if (on_titlebar(w, mx, my)) {
                if (last_title_win == i &&
                    pit_ticks() - last_title_click <= DOUBLE_TICKS) {
                    last_title_win = -1;      /* one gesture, once */
                    toggle_max(i);
                    hit = 1;
                    break;
                }
                last_title_win = i;
                last_title_click = pit_ticks();
                unmax_pending = w->maxed;
                unmax_mx = mx;
                unmax_my = my;
                drag_idx = i;
                drag_dx = mx - w->x;
                drag_dy = my - w->y;
                focus_idx = i;
                raise_win(i);
                hit = 1;
                break;
            }
            /* a click into an application window's body -> focus plus an event
                   to the process */
            if (in_rect(mx, my, w->x, w->y, w->w, w->h)) {
                focus_idx = i;
                raise_win(i);
                hit = 1;
                int cx = mx - (w->x + 1);
                int cy = my - (w->y + TH + 1);
                if (cx >= 0 && cx < w->cw && cy >= 0 && cy < w->ch) {
                    win_enqueue(w, WEV_CLICK, cx, cy,
                                (buttons & 0x07) | kbdmap_mods() << 8);
                    /* And the beginning of a possible drag. A program
                       that does not care about dragging sees only the
                       click it already knew about. */
                    win_enqueue(w, WEV_PRESS, cx, cy, buttons & 0x07);
                    content_drag = i;
                }
                break;            /* swallow it - do not fall through to lower ones */
            }
        }
        if (!hit) {
            focus_idx = -1;            /* a click on the desktop: nobody listens */
            int icon = desktop_icon_at(mx, my);
            if (icon >= 0) {
                int x, y;
                desktop_icon_rect(icon, &x, &y);
                desktop_selected = icon;
                desktop_drag_icon = icon;
                desktop_drag_dx = mx - x;
                desktop_drag_dy = my - y;
                desktop_drag_start_x = mx;
                desktop_drag_start_y = my;
                desktop_drag_moved = 0;
            } else {
                desktop_selected = -1;
                desktop_last = -1;
            }
        }
    }

    if (!pressed) {
        if (desktop_drag_icon >= 0) {
            if (!desktop_drag_moved) {
                uint32_t now = pit_ticks();
                if (desktop_last == desktop_drag_icon &&
                    now - desktop_last_click <= DOUBLE_TICKS) {
                    desktop_open_icon(desktop_drag_icon);
                    desktop_selected = -1;
                    desktop_last = -1;
                } else {
                    desktop_last = desktop_drag_icon;
                    desktop_last_click = now;
                }
            } else {
                desktop_last = -1;
                desktop_layout_save();
            }
            desktop_drag_icon = -1;
        }
        /* Let go against an edge: the window takes that edge's place.
           This has to happen before drag_idx is forgotten - it is the
           whole of what the drag was for. */
        if (drag_idx >= 0 && snap_hint != SNAP_NONE)
            snap_window(drag_idx, snap_hint);
        snap_hint = SNAP_NONE;
        drag_idx = -1;
        unmax_pending = 0;
        /* The end of a drag inside a window: the application is told
           where the pointer was let go, and that is the whole of what
           the compositor has to say about it. */
        if (content_drag >= 0) {
            struct window *w = &wins[content_drag];
            if (w->used && w->content) {
                int cx = mx - (w->x + 1);
                int cy = my - (w->y + TH + 1);
                if (cx < 0) cx = 0;
                if (cy < 0) cy = 0;
                if (cx >= w->cw) cx = w->cw - 1;
                if (cy >= w->ch) cy = w->ch - 1;
                win_enqueue(w, WEV_RELEASE, cx, cy, 0);
            }
            content_drag = -1;
        }
        if (resize_idx >= 0) {
            /* The drag is over - only now does the application window
               get a new content buffer. Doing it on every frame of the
               drag would mean allocating and freeing dozens of times
               for one pull of the mouse. */
            resize_content(&wins[resize_idx]);
            resize_idx = -1;
        }
    }

    if (pressed && desktop_drag_icon >= 0) {
        int dx = mx - desktop_drag_start_x;
        int dy = my - desktop_drag_start_y;
        if (dx * dx + dy * dy >= 16)
            desktop_drag_moved = 1;
        if (desktop_drag_moved)
            desktop_icon_move(desktop_drag_icon, mx - desktop_drag_dx,
                              my - desktop_drag_dy);
    }

    /* Dragging inside a window: the pointer's place, once per frame.
       Clamped to the content, so an application dragging past the edge
       gets its own edge rather than somebody else's coordinates. */
    if (pressed && content_drag >= 0) {
        struct window *w = &wins[content_drag];
        if (!w->used || !w->content) {
            content_drag = -1;
        } else {
            int cx = mx - (w->x + 1);
            int cy = my - (w->y + TH + 1);
            if (cx < 0) cx = 0;
            if (cy < 0) cy = 0;
            if (cx >= w->cw) cx = w->cw - 1;
            if (cy >= w->ch) cy = w->ch - 1;
            win_enqueue(w, WEV_DRAG, cx, cy, 0);
        }
    }

    /* The pointer moved with the button down on a maximised window's
       bar: now it is a drag. The window takes its own size back, under
       the pointer at the same place along its bar, so it does not jump
       out from under the hand. */
    if (pressed && drag_idx >= 0 && unmax_pending) {
        int dx = mx - unmax_mx, dy = my - unmax_my;
        if (dx * dx + dy * dy >= 16) {
            struct window *w = &wins[drag_idx];
            int along = w->w > 0 ? (unmax_mx - w->x) * w->rw / w->w : 0;
            unmax_pending = 0;
            toggle_max(drag_idx);
            w->x = mx - along;
            w->y = my - 3;
            keep_in_room(w);
            drag_dx = mx - w->x;
            drag_dy = my - w->y;
        }
    }

    if (pressed && drag_idx >= 0 && !unmax_pending) {  /* in progress: the window follows the cursor */
        wins[drag_idx].x = mx - drag_dx;
        wins[drag_idx].y = my - drag_dy;
        keep_in_room(&wins[drag_idx]);
        snap_hint = snap_where(drag_idx, mx, my);
    }

    if (pressed && resize_idx >= 0) {   /* in progress: the bottom right corner follows the cursor */
        struct window *w = &wins[resize_idx];
        int nw = mx - w->x + 1;
        int nh = my - w->y + 1;
        if (nw < WIN_MIN_W) nw = WIN_MIN_W;
        if (nh < WIN_MIN_H) nh = WIN_MIN_H;
        if (w->x + nw > work_right()) nw = work_right() - w->x;
        if (w->y + nh > work_bottom()) nh = work_bottom() - w->y;
        w->w = nw;
        w->h = nh;
    }

    prev_pressed = pressed;
}

/* Gives an application window a content buffer matching its new size
   and tells the application about it.
 *
 * The old content is not carried over. A program lays its window out
 * itself and is about to be told the new size, so it will draw the
 * whole thing again in a moment - copying the old picture would only
 * mean showing a stretched one until it does.
 *
 * When there is no memory for the new buffer, the window keeps the size
 * it had. Better a window that will not grow than one that has nothing
 * to draw into. */
/* Gives the window's content buffer the size the window now has.
   Returns -1 when there is no memory for the new buffer - and then the
   window keeps the size it had, because a window bigger than its buffer
   would be drawn from memory belonging to something else. */
static int resize_content(struct window *w)
{
    if (!w->content || w->owner < 0)
        return 0;                      /* a kernel window has no buffer */

    int cw = w->w - 2;
    int ch = w->h - TH - 2;
    if (cw < 8) cw = 8;
    if (ch < 8) ch = 8;
    if (cw == w->cw && ch == w->ch)
        return 0;                      /* the drag changed nothing */

    uint32_t bytes = (uint32_t)(PC(cw) * PC(ch)) * (w->truecolour ? 4u : 1u);
    uint8_t *buf = win_buf_alloc(bytes);
    if (!buf) {
        w->w = w->cw + 2;              /* back to the size that has a buffer */
        w->h = w->ch + TH + 2;
        return -1;
    }
    win_buf_free(w->content, w->content_bytes);
    w->content = buf;
    w->content_bytes = bytes;
    w->cw = cw;
    w->ch = ch;
    w->pcw = PC(cw);
    w->pch = PC(ch);
    w->cramped = 0;
    buf_rect(w, 0, 0, cw, ch, buf_colour(w, COL_WIN));
    win_enqueue(w, WEV_SIZE, cw, ch, video_k() << 8);
    return 0;
}

/* Maximises the window, or puts it back where it came from.
 *
 * Maximised means: the whole width of the screen, from under the menu
 * bar down to the dock - over neither. They are how a person reaches
 * everything else, so a window that covered them would be a window
 * there was no way out of.
 *
 * An application's window is a buffer as well as a rectangle, so the
 * buffer has to grow too and the application has to be told. If there
 * is no memory for a buffer that size, nothing happens at all: the
 * window keeps its size and its old buffer, and stays where it was.
 * Half a maximise would be worse than none. */
/* The whole screen, the bar and the dock let go. Its size before is
   kept where maximising keeps it, so that the way back is the same. */
static void toggle_full(int i)
{
    struct window *w = &wins[i];
    if (w->maxed)
        return;
    int ox = w->x, oy = w->y, ow = w->w, oh = w->h;
    w->x = 0;
    w->y = 0;
    w->w = video_w();
    w->h = video_h();
    if (resize_content(w) < 0) {       /* no memory for that buffer */
        w->x = ox;
        w->y = oy;
        w->w = ow;
        w->h = oh;
        return;
    }
    w->rx = ox;
    w->ry = oy;
    w->rw = ow;
    w->rh = oh;
    w->maxed = 1;
    w->full = 1;
    w->minimized = 0;
    focus_idx = i;
    raise_win(i);
    scene_changed();
}

static void toggle_max(int i)
{
    struct window *w = &wins[i];

    if (!w->maxed) {
        int ox = w->x, oy = w->y, ow = w->w, oh = w->h;
        w->x = work_left();
        w->y = work_top();
        w->w = work_right() - work_left();
        w->h = work_bottom() - work_top();
        if (resize_content(w) < 0) {   /* no memory for that buffer */
            w->x = ox;
            w->y = oy;
            w->w = ow;
            w->h = oh;
            return;
        }
        w->rx = ox;
        w->ry = oy;
        w->rw = ow;
        w->rh = oh;
        w->maxed = 1;
    } else {
        w->x = w->rx;
        w->y = w->ry;
        w->w = w->rw;
        w->h = w->rh;
        w->maxed = 0;
        w->full = 0;
        w->bare = 0;
        resize_content(w);             /* shrinking always has the memory */
    }

    w->minimized = 0;
    focus_idx = i;
    raise_win(i);
}

/* Puts the window where the edge it was dragged to says. The size it
   had before is kept the way maximising keeps it, so the [] button
   gives the window its own size back - a window held at half the
   screen has no more lost its size than a maximised one has. */
static void snap_window(int i, int where)
{
    struct window *w = &wins[i];
    int nx, ny, nw, nh;

    snap_geom(where, &nx, &ny, &nw, &nh);
    if (w->x == nx && w->y == ny && w->w == nw && w->h == nh)
        return;

    int ox = w->x, oy = w->y, ow = w->w, oh = w->h;
    w->x = nx;
    w->y = ny;
    w->w = nw;
    w->h = nh;
    if (resize_content(w) < 0) {       /* no memory for that buffer */
        w->x = ox;
        w->y = oy;
        w->w = ow;
        w->h = oh;
        return;
    }
    if (!w->maxed) {                   /* remember where it came from */
        w->rx = ox;
        w->ry = oy;
        w->rw = ow;
        w->rh = oh;
    }
    w->maxed = 1;
    w->minimized = 0;
    focus_idx = i;
    raise_win(i);
}

/* The wallpaper: a small picture stretched over the screen.
 *
 * A screen-sized image is three hundred kilobytes and the kernel's
 * heap is one megabyte, so the picture kept here is small - 160 by 120
 * at most - and every one of its pixels covers a block of the screen.
 * It looks like what it is: a picture, softly. That is the honest
 * trade at this size of machine, and it is the whole of the format:
 *
 *   "PWAL", width and height (two bytes each), then 192 colours of
 *   three bytes (the palette entries from WALL_COL0 up), then one byte
 *   per pixel - an index into those colours.
 *
 * The desktop's own colours live below WALL_COL0 and are not touched,
 * so a wallpaper can never repaint a window.
 *
 * And a second shape of the same file, for a screen that holds
 * colours: "TWL2", width and height, then three bytes a pixel and no
 * palette at all. A hundred and ninety two colours is plenty for rings
 * and a weave, and visibly not plenty for a slope - the bands are
 * there to be counted. The old shape is still read, because a file
 * written before this is still a wallpaper.
 */
#define WALL_MAX_W 160
#define WALL_MAX_H 120
#define WALL_COL0  64
#define WALL_COLS  192
#define WALL_HDR   (4 + 2 + 2 + WALL_COLS * 3)

static uint8_t *wall;              /* the picture, or NULL */
static int wall_w, wall_h;
static int wall_rgb;               /* three bytes a pixel, no palette */
static char wall_source[CONFIG_VAL_MAX];

/* Reads the wallpaper named in the settings. Anything wrong with the
   file - missing, too big, not a picture - leaves the gradient in
   place: a background is not something to fail on. */
static void wallpaper_load(void)
{
    wall = (uint8_t *)0;
    wall_w = wall_h = 0;
    wall_rgb = 0;

    const char *name = config_get("wallpaper");
    int i = 0;
    while (name && name[i] && i < CONFIG_VAL_MAX - 1) {
        wall_source[i] = name[i];
        i++;
    }
    wall_source[i] = 0;
    if (!name || !name[0] || !fs_ready())
        return;

    uint8_t head[WALL_HDR];
    int slot = fs_open(FS_ROOT, name, 0);
    if (slot < 0)
        return;
    if (fs_read_at(slot, 0, head, sizeof(head)) != (int)sizeof(head))
        return;
    if (head[0] != 'T' || head[1] != 'W')
        return;
    int rgb = head[2] == 'L' && head[3] == '2';
    if (!rgb && (head[2] != 'A' || head[3] != 'L'))
        return;

    int w = head[4] | (head[5] << 8);
    int h = head[6] | (head[7] << 8);
    if (w <= 0 || h <= 0 || w > WALL_MAX_W || h > WALL_MAX_H)
        return;

    /* The colours-per-pixel file carries no palette, so its pixels
       begin right after the eight bytes of header. */
    uint32_t at = rgb ? 8 : WALL_HDR;
    uint32_t bytes = (uint32_t)(w * h) * (rgb ? 3 : 1);
    uint8_t *buf = kmalloc(bytes);
    if (!buf)
        return;
    if (fs_read_at(slot, at, buf, bytes) != (int)bytes) {
        kfree(buf);
        return;
    }
    if (rgb) {
        wall = buf;
        wall_w = w;
        wall_h = h;
        wall_rgb = 1;
        printk("[desktop] wallpaper '%s': %dx%d in colour\n", name, w, h);
        return;
    }

    /* The picture's own colours go in above the desktop's, so the two
       never argue about an index */
    for (int k = 0; k < WALL_COLS; k++) {
        const uint8_t *c = head + 8 + k * 3;
        video_set_palette((uint8_t)(WALL_COL0 + k), c[0], c[1], c[2]);
    }
    wall = buf;
    wall_w = w;
    wall_h = h;
    printk("[desktop] wallpaper '%s': %dx%d\n", name, w, h);
}

static int wallpaper_refresh(void)
{
    const char *name = config_get("wallpaper");
    if (!name)
        name = "";
    if (!strcmp(name, wall_source))
        return 0;
    if (wall)
        kfree(wall);
    wall = (uint8_t *)0;
    wall_w = wall_h = 0;
    wall_rgb = 0;
    wallpaper_load();
    return 1;
}

/* --- The background ---------------------------------------------------------
 *
 * Drawn once into a buffer the size of the screen and copied from there
 * every frame: the aurora is a few million operations, a wallpaper
 * stretched over the screen a multiply per pixel, and neither changes
 * from one frame to the next. With it, a second buffer: the strip of
 * the background under the menu bar, already blurred and tinted - the
 * bar's glass. Nothing but the background is ever under the bar
 * (windows stay below it), so the glass is drawn once too.
 *
 * Both are drawn again when what they show changes - the theme, the
 * background or the wallpaper in the settings - which is checked about
 * once a second. */
static uint32_t *bg_buf, *bar_buf;
static uint32_t bg_pages, bar_pages;
static int bg_key = -1;            /* what they were drawn for */
static int look_wait;

/* The six flat choices, from a little brighter at the top to a little
   darker at the floor - 0 is the aurora */
static const struct { uint8_t r, g, b; } backgrounds[] = {
    {  11,  16,  48 },   /* 0 - the aurora (this is its 256-colour stand-in) */
    {   0,   0, 130 },   /* 1 - navy */
    {  81,   0, 121 },   /* 2 - violet */
    {   0, 113,   0 },   /* 3 - green */
    { 162,  81,   0 },   /* 4 - brown */
    {  48,  48,  48 },   /* 5 - grey */
    {   0, 130, 162 },   /* 6 - sea */
};
#define BG_N ((int)(sizeof(backgrounds) / sizeof(backgrounds[0])))

static int background_choice(void)
{
    uint32_t bg = config_get_num("background", 0);
    return bg < (uint32_t)BG_N ? (int)bg : 0;
}

/* '*buf' with room for 'bytes'. All of it is drawn again after this, so
   one that is too small is given back first: a machine may have room
   for the larger one and not for both. 0 = there is no room, and no
   buffer - never the small one, which would be drawn past its end. */
static int take_pages(uint32_t **buf, uint32_t *have, uint32_t bytes)
{
    uint32_t pages = (bytes + 4095) / 4096;
    if (*buf && *have >= pages)
        return 1;
    if (*buf)
        win_buf_free((uint8_t *)*buf, *have * 4096u);
    *buf = (uint32_t *)(uintptr_t)pmm_alloc_contiguous(pages);
    *have = *buf ? pages : 0;
    return *buf != 0;
}

/* The 256-colour palette for the background bands */
static void desk_palette(int bg)
{
    video_set_palette(COL_DESK, backgrounds[bg].r, backgrounds[bg].g,
                      backgrounds[bg].b);
    for (int i = 0; i < COL_DESK_N; i++) {
        /* 115% at the top, 75% at the bottom, in even steps */
        int num = 115 - i * (115 - 75) / (COL_DESK_N - 1);
        int r = backgrounds[bg].r * num / 100;
        int g = backgrounds[bg].g * num / 100;
        int b = backgrounds[bg].b * num / 100;
        video_set_palette((uint8_t)(COL_DESK0 + i),
                          (uint8_t)(r > 255 ? 255 : r),
                          (uint8_t)(g > 255 ? 255 : g),
                          (uint8_t)(b > 255 ? 255 : b));
    }
}

static void paint_colour(uint32_t *buf, int w, int h, int bg);

static void paint_background(uint32_t *buf, int w, int h, int bg)
{
    if (wall) {
        /* A picture: every pixel of it covers a block of the screen */
        for (int y = 0; y < h; y++) {
            int sy = y * wall_h / h;
            for (int x = 0; x < w; x++) {
                int sx = x * wall_w / w;
                uint32_t c;
                if (wall_rgb) {
                    const uint8_t *p = wall + ((long)sy * wall_w + sx) * 3;
                    c = ((uint32_t)p[0] << 16) | ((uint32_t)p[1] << 8) | p[2];
                } else {
                    c = video_palette_rgb((uint8_t)(WALL_COL0 +
                                                    wall[sy * wall_w + sx]));
                }
                buf[(long)y * w + x] = c;
            }
        }
        return;
    }
    if (bg == 0) {
        if (ui_weave)
            warp_draw(buf, w, h, w, theme_dark, L.accent);
        else
            aurora_draw(buf, w, h, w, theme_dark);
        return;
    }
    paint_colour(buf, w, h, bg);
}

int desktop_bg_preview(int bg, int dark, int w, int h, uint32_t *out)
{
    if (bg < 0 || bg >= BG_N || w <= 0 || h <= 0 || w > BG_PREVIEW_SIDE ||
        h > BG_PREVIEW_SIDE || w * h > BG_PREVIEW_MAX)
        return -1;
    if (bg == 0 && ui_weave)
        warp_draw(out, w, h, w, dark, dark ? look_night.accent
                                            : look_linen.accent);
    else if (bg == 0)
        aurora_draw(out, w, h, w, dark);
    else
        paint_colour(out, w, h, bg);
    return 0;
}

/* A colour: smooth, from 115% at the top to 75% at the floor */
static void paint_colour(uint32_t *buf, int w, int h, int bg)
{
    for (int y = 0; y < h; y++) {
        int num = 115 - y * (115 - 75) / (h > 1 ? h - 1 : 1);
        int r = backgrounds[bg].r * num / 100;
        int g = backgrounds[bg].g * num / 100;
        int b = backgrounds[bg].b * num / 100;
        uint32_t c = ((uint32_t)(r > 255 ? 255 : r) << 16) |
                     ((uint32_t)(g > 255 ? 255 : g) << 8) |
                     (uint32_t)(b > 255 ? 255 : b);
        for (int x = 0; x < w; x++)
            buf[(long)y * w + x] = c;
    }
}

/* Reads the theme and the background from the settings and, when they
   changed, draws what depends on them again */
static void display_refresh(void);

static void idle_settings(void);

/* The person's own thread (Settings, Appearance): under Weave the one
   colour for focus - the selvedge, the loom's thread, the knots - in
   one of the six dyes */
static const struct { const char *name; uint32_t night, linen; } threads[] = {
    { "indigo", DYE_INDIGO_N, DYE_INDIGO_L },
    { "woad", DYE_WOAD_N, DYE_WOAD_L },
    { "weld", DYE_WELD_N, DYE_WELD_L },
    { "saffron", DYE_SAFFRON_N, DYE_SAFFRON_L },
    { "madder", DYE_MADDER_N, DYE_MADDER_L },
    { "cochineal", DYE_COCHINEAL_N, DYE_COCHINEAL_L },
};

static int thread_choice(void)
{
    const char *t = config_get("thread");
    for (int i = 0; t && i < (int)(sizeof(threads) / sizeof(threads[0])); i++)
        if (!strcmp(t, threads[i].name))
            return i;
    return 0;
}

static uint32_t thread_colour(int dark)
{
    int i = thread_choice();
    return dark ? threads[i].night : threads[i].linen;
}

/* Whether the theme is the dark one: dark or light as set, or - set to
   follow the sun - light from seven in the morning to seven at night */
static int theme_is_dark(void)
{
    /* The installer is drawn for one ground, the night's: it is the
       first thing anybody sees of the system, before there is anybody
       whose taste in themes could be known */
    if (kiosk)
        return 1;
    const char *t = config_get("theme");
    if (t && !strcmp(t, "sun")) {
        struct rtc_time now;
        rtc_read(&now);
        return now.hour < 7 || now.hour >= 19;
    }
    return !(t && !strcmp(t, "light"));
}

static void look_refresh(int force)
{
    if (!force && --look_wait > 0)
        return;
    look_wait = FRAME_HZ;
    idle_settings();
    int wall_changed = wallpaper_refresh();
    if (!force)
        display_refresh();       /* the scale, read as often as the theme */

    int dark = theme_is_dark();
    int bg = background_choice();
    int thread = ui_weave ? thread_choice() : 0;
    int key = (thread << 10) | (ui_weave << 9) | (dark << 8) | bg;
    if (!force && !wall_changed && key == bg_key)
        return;
    /* Light turned dark or back, or another thread: every window's
       program hears it - on every desktop, the ones out of sight too -
       to draw itself again */
    if (dark != theme_dark || (bg_key >= 0 && (bg_key >> 10) != thread))
        for (int i = 0; i < MAX_WIN; i++)
            if (wins[i].used)
                win_enqueue(&wins[i], WEV_LOOK, 0, 0, 0);
    bg_key = key;
    theme_dark = dark;
    L = ui_weave ? (dark ? look_night : look_linen)
                 : (dark ? look_dark : look_light);
    if (ui_weave)
        L.accent = thread_colour(dark);
    desk_palette(bg);

    if (!video_true_colour())
        return;                        /* bands of the palette will do */
    /* Both kept at the panel's own size - the background is painted at
       that size, not stretched to it */
    int w = video_pw(), h = video_ph();
    if (!take_pages(&bg_buf, &bg_pages, (uint32_t)(w * h) * 4)) {
        printk("[desktop] no memory for the background: %u KiB\n",
               (uint32_t)(w * h) / 256);
        return;
    }
    paint_background(bg_buf, w, h, bg);

    /* The bar's glass: the strip under it, with what lies below it for
       the blur to read, blurred and tinted */
    int strip = P(BAR_H + 4 * BAR_BLUR);
    if (strip > h)
        strip = h;
    if (!take_pages(&bar_buf, &bar_pages, (uint32_t)(w * strip) * 4))
        return;
    memcpy(bar_buf, bg_buf, (uint32_t)(w * strip) * 4);
    struct gfx_surface s = { bar_buf, w, strip, w, video_k() };
    gfx_target(&s);
    gfx_blur(0, 0, video_w(), BAR_H, BAR_BLUR);
    gfx_fill(0, 0, video_w(), BAR_H, L.bar_tint, L.bar_a);
    gfx_target((const struct gfx_surface *)0);
}

static void draw_background(void)
{
    if (bg_buf) {
        video_pblit_rgb(0, 0, video_pw(), video_ph(), bg_buf, video_pw());
        return;
    }
    /* Without a buffer: sixteen bands of the palette, or the picture
       stretched pixel by pixel */
    int h = video_h();
    if (wall && !wall_rgb) {
        int sw = video_w();
        for (int y = 0; y < h; y++) {
            const uint8_t *row = wall + (y * wall_h / h) * wall_w;
            for (int x = 0; x < sw; x++)
                video_putpixel(x, y, (uint8_t)(WALL_COL0 +
                                               row[x * wall_w / sw]));
        }
        return;
    }
    for (int i = 0; i < COL_DESK_N; i++) {
        int y0 = i * h / COL_DESK_N;
        int y1 = (i + 1) * h / COL_DESK_N;
        video_fill_rect(0, y0, video_w(), y1 - y0,
                        (uint8_t)(COL_DESK0 + i));
    }
}

/* A small unsigned number into a buffer; returns how many characters
   it wrote. */
static int put_num(char *d, int v)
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
    return n;
}

/* The date and the time on the bar: "Sat 13 Jun 12:34:56".
 *
 * Reading the CMOS clock means waiting out an update in progress and
 * then reading it twice until two reads agree, so it is not something
 * to do thirty times a second for a digit that changes once a second.
 * The reading is kept and refreshed about five times a second, which is
 * often enough that no second is ever skipped on screen. */
static char clock_text[32] = "--:--:--";
static int clock_wait;

/* The day of the week, 0 = Sunday (Sakamoto's method) */
static int weekday(int y, int m, int d)
{
    static const int t[12] = { 0, 3, 2, 5, 0, 3, 5, 1, 4, 6, 2, 4 };
    if (m < 3)
        y -= 1;
    return (y + y / 4 - y / 100 + y / 400 + t[(m - 1) % 12] + d) % 7;
}

static int clock_is_12h(void)
{
    const char *format = config_get("timefmt");
    return format && !strcmp(format, "12h");
}

static int clock_put_two(char *out, int at, int value)
{
    out[at++] = (char)('0' + (value / 10) % 10);
    out[at++] = (char)('0' + value % 10);
    return at;
}

static int clock_put_text(char *out, int at, const char *text)
{
    while (*text)
        out[at++] = *text++;
    return at;
}

static const char *const days_en[7] = { "Sun", "Mon", "Tue", "Wed", "Thu",
                                         "Fri", "Sat" };
static const char *const days_pl[7] = { "Ndz", "Pon", "Wt", "Śr", "Czw",
                                         "Pt", "Sob" };
static const char *const months_en[12] = { "Jan", "Feb", "Mar", "Apr", "May",
                                            "Jun", "Jul", "Aug", "Sep", "Oct",
                                            "Nov", "Dec" };
static const char *const months_pl[12] = { "Sty", "Lut", "Mar", "Kwi", "Maj",
                                            "Cze", "Lip", "Sie", "Wrz", "Paź",
                                            "Lis", "Gru" };

/* The loom's date, short, as the bar's clock says it: "Thu 19 Nov" */
static void loom_date_text(char *out)
{
    const char *const *days = locale_is_polish() ? days_pl : days_en;
    const char *const *months = locale_is_polish() ? months_pl : months_en;
    struct rtc_time t;
    rtc_read(&t);
    int n = 0;
    if (t.month >= 1 && t.month <= 12 && t.day >= 1 && t.day <= 31) {
        n = clock_put_text(out, n, days[weekday(t.year, t.month, t.day)]);
        out[n++] = ' ';
        n += put_num(out + n, t.day);
        out[n++] = ' ';
        n = clock_put_text(out, n, months[t.month - 1]);
    }
    out[n] = 0;
}

void desktop_date_short(char *out)
{
    loom_date_text(out);
}

static void clock_refresh(void)
{
    if (--clock_wait > 0)
        return;
    clock_wait = 6;

    const char *const *days = locale_is_polish() ? days_pl : days_en;
    const char *const *months = locale_is_polish() ? months_pl : months_en;
    struct rtc_time t;
    rtc_read(&t);
    int n = 0;
    if (t.month >= 1 && t.month <= 12 && t.day >= 1 && t.day <= 31) {
        const char *dn = days[weekday(t.year, t.month, t.day)];
        n = clock_put_text(clock_text, n, dn);
        clock_text[n++] = ' ';
        const char *datefmt = config_get("datefmt");
        if (datefmt && !strcmp(datefmt, "iso")) {
            n += put_num(clock_text + n, t.year);
            clock_text[n++] = '-';
            n = clock_put_two(clock_text, n, t.month);
            clock_text[n++] = '-';
            n = clock_put_two(clock_text, n, t.day);
        } else if (datefmt && !strcmp(datefmt, "mdy")) {
            n = clock_put_text(clock_text, n, months[t.month - 1]);
            clock_text[n++] = ' ';
            n += put_num(clock_text + n, t.day);
        } else {
            n += put_num(clock_text + n, t.day);
            clock_text[n++] = ' ';
            n = clock_put_text(clock_text, n, months[t.month - 1]);
        }
        clock_text[n++] = ' ';
    }
    int hour = t.hour;
    if (clock_is_12h()) {
        hour %= 12;
        if (!hour)
            hour = 12;
        n += put_num(clock_text + n, hour);
    } else {
        clock_text[n++] = (char)('0' + (hour / 10) % 10);
        clock_text[n++] = (char)('0' + hour % 10);
    }
    clock_text[n++] = ':';
    n = clock_put_two(clock_text, n, t.min);
    clock_text[n++] = ':';
    n = clock_put_two(clock_text, n, t.sec);
    if (clock_is_12h()) {
        clock_text[n++] = ' ';
        clock_text[n++] = t.hour < 12 ? 'A' : 'P';
        clock_text[n++] = 'M';
    }
    clock_text[n] = 0;
}

/* --- The hint ------------------------------------------------------------
 *
 * A name in a small rounded box: what a tile in the dock is, what a
 * button on the bar does. Remembered rather than drawn on the spot - it
 * belongs on top of everything, the menu included - and it lives one
 * frame, so it is asked for again for as long as the pointer stays.
 *
 * Given as the point it belongs to and which side of it to go: above
 * a tile in the dock, below a button on the bar. */
static int hint_x, hint_y, hint_centred;
static const char *hint_text;
/* What was just saved, and for how many frames to keep saying it: a
   hint lives one frame, and a message about a file wants a moment. */
static const char *shot_note;
static int shot_frames;

static int hint_w(const char *text)
{
    return ui_text_width(text) + 16;
}

/* Over something, centred on x, its bottom edge at y */
static void hint_above(int x, int y, const char *text)
{
    hint_x = x - hint_w(text) / 2;
    hint_y = y - HINT_H;
    hint_text = text;
    hint_centred = 1;
}

/* At a place: its top left corner */
static void hint_at(int x, int y, const char *text)
{
    hint_x = x;
    hint_y = y;
    hint_text = text;
    hint_centred = 0;
}

static void draw_hint(void)
{
    if (!hint_text || !hint_text[0])
        return;
    int w = hint_w(hint_text);
    int x = hint_x, y = hint_y;
    if (x + w > video_w() - 4)
        x = video_w() - 4 - w;
    if (x < 4)
        x = 4;
    gfx_shadow(x, y, w, HINT_H, HINT_R, 6, 70, 2);
    gfx_rrect(x, y, w, HINT_H, HINT_R, L.hint_bg, 240);
    gfx_rring16(x * 16, y * 16, w * 16, HINT_H * 16, HINT_R * 16, 16,
                L.win_line, 160);
    ui_font_text(UI_SANS, UI_PX, x + 8, ui_baseline_in(y, HINT_H), hint_text,
                 L.hint_text);
    hint_text = (const char *)0;      /* one frame, one hint */
}

/* --- The menu bar ----------------------------------------------------------- */

/* The system's mark (kernel/mark.c), in a d x d box at (x, y) */
static void draw_logo(int x, int y, int d, uint32_t c)
{
    mark_draw(gfx_current(), x, y, d, c, 255);
}


/* --- The network and Bluetooth on the bar ---------------------------
 *
 * Two icons, lit when there is something behind them: a wired network
 * with an address, an adapter that answered. A click hangs a card from
 * the bar saying what there is - and, as everywhere in this system, why
 * not when there is not. Bluetooth's card searches for devices; the
 * search runs in a thread of its own, because it listens for seconds and
 * the compositor must not stop drawing for that long. */

static void bt_search_thread(void *arg)
{
    (void)arg;
    bt_scan(STAT_SCAN_S);
    bt_searching = 0;
}

static int tb_clock_x(void) { return tb_right() - TB_SHOW_W - 6 - TB_CLOCK_W; }
static int tb_net_x(void)   { return tb_clock_x() - TB_TRAY_W; }
static int tb_bt_x(void)    { return tb_net_x() - TB_TRAY_W; }

static int stat_card_x(void)
{
    int icon = ui_weave ? loom_net_x() + (LOOM_GLYPH - STAT_W) / 2
             : ui_win ? (stat_open == STAT_NET ? tb_net_x() : tb_bt_x()) +
                            (TB_TRAY_W - STAT_W) / 2
                      : stat_open == STAT_NET ? net_x() : bt_x();
    int x = icon + STAT_W / 2 - STAT_CARD_W / 2;
    if (x + STAT_CARD_W > video_w() - 6)
        x = video_w() - 6 - STAT_CARD_W;
    return x < 6 ? 6 : x;
}

/* The network's picture, 16 pixels square at nx, y: three boxes
   joined, lit with an address */
static void draw_net_glyph(int nx, int y)
{
    int up = netdev_present() && net_ip() != 0;
    int a = up ? 255 : 90;
    gfx_rrect(nx + 5, y + 1, 6, 5, 1, L.bar_text, a);
    gfx_fill(nx + 7, y + 6, 2, 3, L.bar_text, a);
    gfx_fill(nx + 2, y + 8, 12, 2, L.bar_text, a);
    gfx_rrect(nx, y + 10, 6, 5, 1, L.bar_text, a);
    gfx_rrect(nx + 10, y + 10, 6, 5, 1, L.bar_text, a);
}

/* Bluetooth's rune, 16 high, its stem at bx; lit with an adapter */
static void draw_bt_glyph(int bx, int y)
{
    int ba = bt_present() ? 255 : 90;
    int t = y, b = y + 15;
    gfx_line16(bx * 16, t * 16, bx * 16, b * 16, 24, L.bar_text, ba);
    gfx_line16(bx * 16, t * 16, (bx + 4) * 16, (t + 4) * 16, 24, L.bar_text,
               ba);
    gfx_line16((bx + 4) * 16, (t + 4) * 16, (bx - 4) * 16, (b - 4) * 16, 24,
               L.bar_text, ba);
    gfx_line16(bx * 16, b * 16, (bx + 4) * 16, (b - 4) * 16, 24, L.bar_text,
               ba);
    gfx_line16((bx + 4) * 16, (b - 4) * 16, (bx - 4) * 16, (t + 4) * 16, 24,
               L.bar_text, ba);
}

static void draw_status_icons(void)
{
    int y = (BAR_H - 16) / 2;
    int nx = net_x();
    draw_net_glyph(nx, y);
    /* (no hint while a card hangs there: it would cover the card) */
    if (stat_open == STAT_NONE &&
        in_rect(mouse_x, mouse_y, nx, 0, STAT_W, BAR_H))
        hint_at(nx - hint_w(locale_text("Network")) / 2 + STAT_W / 2,
                BAR_H + 4, locale_text("Network"));

    draw_bt_glyph(bt_x() + STAT_W / 2, y);
    if (stat_open == STAT_NONE &&
        in_rect(mouse_x, mouse_y, bt_x(), 0, STAT_W, BAR_H))
        hint_at(bt_x() - hint_w("Bluetooth") / 2 + STAT_W / 2, BAR_H + 4,
                "Bluetooth");

    /* The microphone is listening: the same, in orange */
    if (hda_mic_on()) {
        int mx = mic_x();
        gfx_disc16((mx + CAM_DOT_W / 2) * 16, BAR_H / 2 * 16,
                   CAM_DOT_D * 8, MIC_DOT_RGB, 255);
        if (in_rect(mouse_x, mouse_y, mx, 0, CAM_DOT_W, BAR_H))
            hint_at(mx - hint_w(locale_text("Microphone in use")) / 2 +
                    CAM_DOT_W / 2, BAR_H + 4,
                    locale_text("Microphone in use"));
    }
    /* The camera is on: as long as the driver streams, whoever asked */
    if (uvc_streaming()) {
        int cx = cam_x();
        gfx_disc16((cx + CAM_DOT_W / 2) * 16, BAR_H / 2 * 16,
                   CAM_DOT_D * 8, CAM_DOT_RGB, 255);
        if (in_rect(mouse_x, mouse_y, cx, 0, CAM_DOT_W, BAR_H))
            hint_at(cx - hint_w(locale_text("Camera in use")) / 2 +
                    CAM_DOT_W / 2, BAR_H + 4, locale_text("Camera in use"));
    }
}

static int stat_line(char *d, const char *a, const char *b)
{
    int n = cat(d, 0, a);
    n = cat(d, n, b);
    return n;
}

static void put_ip_text(char *d, uint32_t ip)
{
    int n = 0;
    for (int i = 3; i >= 0; i--) {
        n += put_num(d + n, (int)((ip >> (8 * i)) & 0xFF));
        if (i)
            d[n++] = '.';
    }
    d[n] = 0;
}

/* A count of packets: put_num stops at seven digits, and a machine
   left running sends more than that */
static int put_count(char *d, uint32_t v)
{
    char tmp[12];
    int n = 0;
    do {
        tmp[n++] = (char)('0' + v % 10);
        v /= 10;
    } while (v);
    for (int i = 0; i < n; i++)
        d[i] = tmp[n - 1 - i];
    d[n] = 0;
    return n;
}

static void draw_status_card(void)
{
    if (stat_open == STAT_NONE)
        return;
    static char lines[STAT_LINES][64];
    int n = 0;
    const char *title;
    if (stat_open == STAT_NET) {
        title = locale_text("Network");
        /* What a person at a machine with no network needs to tell
           apart, and could not: no cable, a cable and no answer from
           the router, a card that sends and never receives. The
           first laptop this ran on said "Address: 10.0.2.15" - QEMU's
           fallback - and looked connected. */
        /* The machine's own card first, with its cable; then the card
           the network goes over, when that is another one (Wi-Fi or a
           USB card while the cable is out) */
        int own_wifi = netdev_is_wifi() && netdev_on_primary();
        if (netdev_present()) {
            stat_line(lines[n++], own_wifi ? "" : locale_text("Wired: "),
                      netdev_primary_name());
            int link = netdev_primary_link();
            if (link >= 0 && !own_wifi)
                stat_line(lines[n++], locale_text("Cable: "),
                          locale_text(link ? "connected" : "not connected"));
            if (!netdev_on_primary())
                stat_line(lines[n++], locale_text("In use: "),
                          netdev_name());
            uint32_t ip = net_ip();
            if (ip) {
                char t[16];
                put_ip_text(t, ip);
                stat_line(lines[n++], locale_text("Address: "), t);
                if (net_is_fallback())
                    stat_line(lines[n++],
                              locale_text("DHCP: no answer, a fallback "
                                          "address"), "");
            } else {
                stat_line(lines[n++], locale_text("No address yet (DHCP)"),
                          "");
            }
            char c[48];
            int k = cat(c, 0, locale_text("Packets: "));
            k += put_count(c + k, netdev_tx_packets());
            k = cat(c, k, locale_text(" sent, "));
            k += put_count(c + k, netdev_rx_packets());
            cat(c, k, locale_text(" received"));
            stat_line(lines[n++], c, "");
        } else {
            stat_line(lines[n++], locale_text("No network card found"), "");
        }
        /* Looked for once: it is a walk over the PCI bus, and the card
           is drawn every frame while it is open */
        static int wifi_card = -1;
        if (wifi_card < 0)
            wifi_card = iwlwifi_present();
        if (!wifi_card)
            stat_line(lines[n++],
                      locale_text("Wi-Fi: no adapter this system can drive"),
                      "");
        else if (!netdev_is_wifi())
            stat_line(lines[n++],
                      locale_text(netdev_on_primary()
                                      ? "Wi-Fi: idle while the cable card is "
                                        "used"
                                      : "Wi-Fi: not in use"), "");
    } else {
        title = "Bluetooth";
        if (!bt_present()) {
            stat_line(lines[n++], locale_text("No adapter: "), bt_why());
        } else {
            stat_line(lines[n++], locale_text("Adapter: "), bt_address());
            int found = bt_found();
            for (int i = 0; i < found && n < STAT_LINES - 1; i++) {
                const char *name = bt_found_name(i);
                char kind[40];
                if (!name[0] && bt_found_kind_text(i, kind, sizeof(kind)))
                    name = kind;
                stat_line(lines[n++], name[0] ? name : bt_found_addr(i), "");
            }
            if (!found && !bt_searching)
                stat_line(lines[n++], locale_text("No devices found yet"), "");
        }
    }

    int x = stat_card_x(), y = BAR_H + 6;
    int with_button = stat_open == STAT_BT && bt_present();
    int h = STAT_PAD * 2 + STAT_ROW * (n + 1) + (with_button ? STAT_ROW + 6 : 0);
    if (ui_win)                         /* over the taskbar's tray */
        y = tb_top() - 6 - h;
    gfx_shadow(x, y, STAT_CARD_W, h, VOL_R, 14, theme_dark ? 150 : 90, 4);
    gfx_frost(x, y, STAT_CARD_W, h, VOL_R, 10, L.menu_bg, L.menu_a);
    gfx_rring16(x * 16, y * 16, STAT_CARD_W * 16, h * 16, VOL_R * 16, 16,
                L.win_line, 200);
    int ty = y + STAT_PAD;
    ui_font_text(UI_BOLD, UI_PX, x + STAT_PAD,
                 ui_font_baseline_in(UI_PX, ty, STAT_ROW), title, L.menu_text);
    for (int i = 0; i < n; i++) {
        ty += STAT_ROW;
        char cut[72];
        ui_font_text(UI_SANS, UI_PX, x + STAT_PAD,
                     ui_font_baseline_in(UI_PX, ty, STAT_ROW),
                     fit_text(lines[i], UI_SANS, UI_PX,
                              STAT_CARD_W - 2 * STAT_PAD, cut, sizeof(cut)),
                     L.menu_text);
    }
    if (with_button) {
        ty += STAT_ROW + 6;
        stat_scan_x = x + STAT_PAD;
        stat_scan_y = ty;
        const char *what = locale_text(bt_searching ? "Searching..."
                                                    : "Search for devices");
        int bw = ui_font_width(UI_SANS, UI_PX, what) + 24;
        gfx_rrect(stat_scan_x, ty, bw, STAT_ROW, 8,
                  bt_searching ? L.bar_dim : L.accent, 255);
        ui_font_text(UI_SANS, UI_PX, stat_scan_x + 12,
                     ui_font_baseline_in(UI_PX, ty, STAT_ROW), what,
                     L.accent_text);
    }
}

/* A press while a card hangs from the bar: its button, or anywhere
   else, which puts it away. 1 = the press was the card's. */
static int status_card_click(int mx, int my)
{
    if (stat_open == STAT_NONE)
        return 0;
    if (stat_open == STAT_BT && bt_present() && !bt_searching &&
        in_rect(mx, my, stat_scan_x, stat_scan_y, 160, STAT_ROW)) {
        bt_searching = 1;
        if (!task_create("btsearch", bt_search_thread, (void *)0))
            bt_searching = 0;
        return 1;
    }
    stat_open = STAT_NONE;
    return 1;
}

/* The name of a window's program, as the bar shows it: its title up
   to the colon - every program here titles its window "Terminal:
   /home/admin", "Web: the page" - or all of it; a window with no
   title yet goes by its program's label */
static void app_name_of(int i, char *out, int cap)
{
    const char *t = wins[i].title;
    int n = 0;
    while (t[n] && t[n] != ':' && n < cap - 1) {
        out[n] = t[n];
        n++;
    }
    out[n] = '\0';
    if (n)
        return;
    char prog[24];
    if (task_name_of(wins[i].owner, prog, sizeof(prog))) {
        const char *l = label_of_app(prog);
        while (l[n] && n < cap - 1) {
            out[n] = l[n];
            n++;
        }
        out[n] = '\0';
    }
}

static void draw_bar(void)
{
    int w = video_w();
    if (bar_buf)
        video_pblit_rgb(0, 0, video_pw(), P(BAR_H), bar_buf, video_pw());
    else
        gfx_fill(0, 0, w, BAR_H, L.bar_tint, 255);
    gfx_fill(0, BAR_H - 1, w, 1, 0x000000, theme_dark ? 90 : 40);

    int base = ui_font_baseline_in(BAR_PX, 0, BAR_H);

    /* The left end: the mark, which opens the menu - lit while it is
       open, like a button held down */
    if (menu_on_bar())
        gfx_rrect(4, 3, logo_w() - 4, BAR_H - 6, 6, L.bar_text, 40);
    draw_logo(BAR_LOGO_X, (BAR_H - BAR_LOGO_D) / 2, BAR_LOGO_D, L.bar_text);
    /* ... and after it, in bold, the name of the program in front -
       what the keyboard will reach - as a Mac's menu bar names it, and
       not the system's own name, which nobody needs read to them all
       day. With no window in front it is the desktop. */
    char name[sizeof(wins[0].title)], cut[sizeof(wins[0].title) + 4];
    if (focus_idx >= 0 && wins[focus_idx].used && here(focus_idx))
        app_name_of(focus_idx, name, sizeof(name));
    else
        cat(name, 0, locale_text("Desktop"));
    int room = bt_x() - BAR_ITEM_GAP - BAR_NAME_X;
    ui_font_text(UI_BOLD, BAR_PX, BAR_NAME_X, base,
                 fit_text(name, UI_BOLD, BAR_PX, room > 0 ? room : 0, cut,
                          sizeof(cut)), L.bar_text);

    draw_status_icons();

    /* "Show the desktop": a window drawn small - filled while the
       windows are away, an outline while they are here */
    int sx = show_x(), sy = (BAR_H - 12) / 2;
    if (hidden_by_show)
        gfx_rrect(sx, sy, SHOW_W, 12, 3, L.accent, 255);
    gfx_rring16(sx * 16, sy * 16, SHOW_W * 16, 12 * 16, 3 * 16, 20,
                hidden_by_show ? L.accent_text : L.bar_text, 230);
    gfx_fill(sx + 3, sy + 3, SHOW_W - 6, 2,
             hidden_by_show ? L.accent_text : L.bar_text, 200);
    if (in_rect(mouse_x, mouse_y, sx, 0, SHOW_W, BAR_H)) {
        const char *what = locale_text(hidden_by_show ? "Restore windows"
                                                      : "Show desktop");
        hint_at(sx - hint_w(what) / 2 + SHOW_W / 2, BAR_H + 4, what);
    }

    /* How much of the machine is in use: a capsule, filled */
    load_refresh();
    int lx = load_x(), ly = (BAR_H - LOAD_H) / 2;
    gfx_rrect(lx, ly, LOAD_W, LOAD_H, LOAD_H / 2, L.bar_text, 60);
    int fill = load_percent * LOAD_W / 100;
    if (fill > LOAD_W)
        fill = LOAD_W;
    if (fill < LOAD_H && load_percent > 0)
        fill = LOAD_H;                /* something in use looks like it */
    if (fill > 0)
        gfx_rrect(lx, ly, fill, LOAD_H, LOAD_H / 2, L.accent, 255);
    /* Asked about, it says everything: how much of how much, and how
       many tasks are behind it. */
    if (in_rect(mouse_x, mouse_y, lx, 0, LOAD_W, BAR_H)) {
        static char text[48];
        int n = 0;
        n += put_num(text + n, load_percent);
        const char *a = "% (";
        while (*a)
            text[n++] = *a++;
        n += put_num(text + n, load_used_mib);
        text[n++] = '/';
        n += put_num(text + n, load_ram_mib);
        a = " MiB), ";
        while (*a)
            text[n++] = *a++;
        n += put_num(text + n, load_tasks);
        a = " tasks";
        while (*a)
            text[n++] = *a++;
        text[n] = 0;
        hint_at(lx + LOAD_W - hint_w(text), BAR_H + 4, text);
    }

    /* The four desktops: the one being shown filled with the accent, a
       desktop that holds windows written in the bar's text colour, an
       empty one dimmed - "where am I" and "is there anything over
       there" in one glance */
    int dy = (BAR_H - DESK_CELL_H) / 2;
    for (int d = 0; d < DESK_N; d++) {
        int dx = desk_x0() + d * DESK_CELL;
        int busy = 0;
        for (int i = 0; i < MAX_WIN; i++)
            if (wins[i].used && wins[i].desk == d && wins[i].content)
                busy = 1;
        if (d == cur_desk)
            gfx_rrect(dx + 1, dy, DESK_CELL - 2, DESK_CELL_H, 4, L.accent, 255);
        char n[2] = {(char)('1' + d), 0};
        int nw = ui_font_width(UI_BOLD, UI_PX, n);
        ui_font_text(UI_BOLD, UI_PX, dx + (DESK_CELL - nw) / 2,
                     ui_baseline_in(dy, DESK_CELL_H), n,
                     d == cur_desk ? L.accent_text
                                   : busy ? L.bar_text : L.bar_dim);
    }

    /* The clock: at the right-hand end, set against it */
    clock_refresh();
    int clock_px = BAR_PX;
    int cw = ui_font_width(UI_SANS, clock_px, clock_text);
    while (clock_px > 8 && cw > BAR_CLOCK_W - 4) {
        clock_px--;
        cw = ui_font_width(UI_SANS, clock_px, clock_text);
    }
    ui_font_text(UI_SANS, clock_px, w - BAR_RIGHT - cw, base, clock_text,
                 L.bar_text);
}

/* --- The dock ------------------------------------------------------------- */


/* The dock does not change from one frame to the next unless
 * something it shows does - and its glass, blurred out of whatever is
 * behind it, is the most expensive thing on the screen. So the frame
 * it was last drawn in is kept, together with two fingerprints: of
 * everything it shows (its size, the theme, which programs run, which
 * windows there are and which one listens) and of the pixels it was
 * drawn over. While both stay the same, the kept picture is put back
 * instead of drawing it again. A tile hopping is a dock that changes
 * every frame, and is just drawn.
 */
#define DOCK_KEEP_M 16                 /* the shadow's reach round the glass */

static uint32_t *dock_keep;
static uint32_t dock_keep_room;          /* in the panel's pixels */
static int dock_keep_tried, dock_kept;
static int dk_x, dk_y, dk_w, dk_h;
static uint32_t dk_state, dk_under;

static uint32_t fp_mix(uint32_t h, uint32_t v)
{
    return (h ^ v) * 16777619u;
}

static uint32_t dock_state_fp(const struct dock *d)
{
    uint32_t h = 2166136261u;
    h = fp_mix(h, (uint32_t)d->x);
    h = fp_mix(h, (uint32_t)d->y);
    h = fp_mix(h, (uint32_t)d->w);
    h = fp_mix(h, (uint32_t)d->tile);
    h = fp_mix(h, (uint32_t)d->n_l);
    h = fp_mix(h, (uint32_t)d->n_w);
    h = fp_mix(h, (uint32_t)theme_dark);
    h = fp_mix(h, L.dock_tint);
    h = fp_mix(h, (uint32_t)focus_idx);
    for (int k = 0; k < d->n_l; k++)
        h = fp_mix(h, (uint32_t)launcher_running(k));
    for (int i = 0; i < MAX_WIN; i++) {
        if (!here(i))
            continue;
        h = fp_mix(h, (uint32_t)i);
        h = fp_mix(h, (uint32_t)(uintptr_t)launch_art_of(&wins[i]));
        h = fp_mix(h, (uint32_t)wins[i].minimized);
        h = fp_mix(h, (uint32_t)(uint8_t)wins[i].title[0]);
    }
    return h;
}

static uint32_t dock_under_fp(int x, int y, int w, int h)
{
    uint32_t f = 2166136261u;
    for (int j = 0; j < h; j++) {
        const uint32_t *row = video_prow32(y + j);
        for (int i = 0; i < w; i++)
            f = fp_mix(f, row[x + i]);
    }
    return f;
}

/* The dot that says a program runs: under its tile on a bottom dock,
   beside it - towards the screen's edge - on a side one */
static void dock_dot(const struct dock *d, int k, uint32_t c)
{
    int x = d->kx[k], y = d->ky[k], s = d->ks[k];
    int cx, cy;
    if (d->side == DOCK_SIDE_BOTTOM) {
        cx = x * 16 + s * 8;
        cy = (y + s + 1) * 16 + DOCK_DOT * 8;
    } else if (d->side == DOCK_SIDE_LEFT) {
        cx = (x - 1) * 16 - DOCK_DOT * 8;
        cy = y * 16 + s * 8;
    } else {
        cx = (x + s + 1) * 16 + DOCK_DOT * 8;
        cy = y * 16 + s * 8;
    }
    gfx_disc16(cx, cy, DOCK_DOT * 8, c, 230);
}

static void draw_dock_glass(const struct dock *d)
{
    gfx_shadow(d->x, d->y, d->w, d->h, DOCK_R, 12, theme_dark ? 120 : 70, 3);
    gfx_frost(d->x, d->y, d->w, d->h, DOCK_R, 8, L.dock_tint, L.dock_a);
    gfx_rring16(d->x * 16, d->y * 16, d->w * 16, d->h * 16, DOCK_R * 16, 16,
                L.dock_line, L.dock_line_a);

    /* the programs */
    for (int k = 0; k < d->n_l && k < DOCK_SLOTS; k++) {
        int tx = d->kx[k], ty = d->ky[k];
        if (hop_set[k]) {
            uint32_t age = frames - hop_at[k];
            if (age < HOP_FRAMES) {
                /* away from the screen's edge the dock stands on */
                int up = (int)(age < HOP_FRAMES / 2 ? age : HOP_FRAMES - age);
                if (d->side == DOCK_SIDE_BOTTOM)
                    ty -= up;
                else if (d->side == DOCK_SIDE_LEFT)
                    tx += up;
                else
                    tx -= up;
            } else {
                hop_set[k] = 0;
            }
        }
        draw_tile(icons[k].art, tx, ty, d->ks[k], icons[k].label[0], 255);
        if (launcher_running(k))
            dock_dot(d, k, L.dot);
    }
    /* the line between the programs and the windows */
    if (d->n_l && d->n_w && d->n_l < DOCK_SLOTS) {
        if (d->side == DOCK_SIDE_BOTTOM)
            gfx_fill(d->kx[d->n_l] - (DOCK_SEP + 1) / 2, d->y + 8, 1,
                     d->h - 16, L.bar_text, 70);
        else
            gfx_fill(d->x + 8, d->ky[d->n_l] - (DOCK_SEP + 1) / 2,
                     d->w - 16, 1, L.bar_text, 70);
    }
    /* the windows: their program's picture; a minimised one faded, the
       one that is listening with its dot in the accent colour */
    int j = 0;
    for (int i = 0; i < MAX_WIN; i++) {
        if (!here(i))
            continue;
        int k = d->n_l + j;
        if (k >= DOCK_SLOTS)
            break;
        int from = launch_icon_of(&wins[i]);
        draw_tile(launch_art_of(&wins[i]), d->kx[k], d->ky[k], d->ks[k],
                  from >= 0 ? icons[from].label[0] : wins[i].title[0],
                  wins[i].minimized ? 110 : 255);
        dock_dot(d, k, i == focus_idx ? L.accent : L.dot);
        j++;
    }
}

/* The window behind the j-th window tile, or -1 */
static int win_of_tile(int t)
{
    int j = 0;
    for (int i = 0; i < MAX_WIN; i++) {
        if (!here(i))
            continue;
        if (j++ == t - 100)
            return i;
    }
    return -1;
}

/* Over its tile, centred on it, never off the screen */
static int tmenu_x(int t)
{
    struct dock d;
    dock_geom(&d);
    int k = t >= 100 ? d.n_l + t - 100 : t;
    if (ui_weave && t >= 100) {
        /* on the loom a window's place is among its own windows */
        int wi = win_of_tile(t);
        k = d.n_l;
        for (int j = 0; j < d.n_w; j++)
            if (loom_win_at(j) == wi)
                k = d.n_l + j;
    }
    if (k >= DOCK_SLOTS)
        k = DOCK_SLOTS - 1;
    int x;
    if (d.side == DOCK_SIDE_LEFT)
        x = d.x + d.w + TMENU_GAP;
    else if (d.side == DOCK_SIDE_RIGHT)
        x = d.x - TMENU_GAP - TMENU_W;
    else
        x = d.kx[k] + d.ks[k] / 2 - TMENU_W / 2;
    if (x + TMENU_W > video_w())
        x = video_w() - TMENU_W;
    return x < 0 ? 0 : x;
}

static int tmenu_y(int t)
{
    struct dock d;
    dock_geom(&d);
    if (d.side == DOCK_SIDE_BOTTOM)
        return d.y - TMENU_GAP - tmenu_h(t);
    int k = t >= 100 ? d.n_l + t - 100 : t;
    if (k >= DOCK_SLOTS)
        k = DOCK_SLOTS - 1;
    int y = d.ky[k] + d.ks[k] / 2 - tmenu_h(t) / 2;
    if (y + tmenu_h(t) > video_h())
        y = video_h() - tmenu_h(t);
    return y < BAR_H ? BAR_H : y;
}

static void tile_action(int t, int i)
{
    if (t < 100) {                       /* Open: one more of the program */
        if (t < 0 || t >= ICON_MAX)
            return;
        remember_launch(desktop_spawn_app(icons[t].app), t, icons[t].art);
        hop_at[t] = frames;
        hop_set[t] = 1;
        return;
    }
    int w = win_of_tile(t);
    if (w < 0)
        return;
    if (i == 0) {                        /* Show */
        if (wins[w].minimized)
            anim_start(w, ANIM_RESTORE);
        wins[w].minimized = 0;
        focus_idx = w;
        raise_win(w);
    } else if (i == 1) {                 /* Minimise */
        if (!wins[w].minimized) {
            wins[w].minimized = 1;
            anim_start(w, ANIM_MIN);
            if (focus_idx == w)
                focus_idx = -1;
        }
    } else if (i == 2) {                 /* Full Screen, and back */
        if (wins[w].full)
            toggle_max(w);
        else {
            if (wins[w].maxed)
                toggle_max(w);           /* its own size first, then all */
            wins[w].minimized = 0;
            toggle_full(w);
        }
    } else {                             /* Close: asked, as the red light asks */
        close_window(w);
    }
}

static void draw_tmenu(void)
{
    if (tmenu < 0)
        return;
    int t = tmenu;
    if (t >= 100 && win_of_tile(t) < 0) {
        tmenu = -1;                      /* the window went in the meantime */
        return;
    }
    int x = tmenu_x(t), y = tmenu_y(t), h = tmenu_h(t);
    gfx_shadow(x, y, TMENU_W, h, MENU_R, 14, theme_dark ? 150 : 90, 4);
    gfx_frost(x, y, TMENU_W, h, MENU_R, 10, L.menu_bg, L.menu_a);
    gfx_rring16(x * 16, y * 16, TMENU_W * 16, h * 16, MENU_R * 16, 16,
                L.win_line, 200);
    for (int i = 0; i < tmenu_n(t); i++) {
        int iy = y + MENU_PAD + i * MENU_ROW;
        int over = in_rect(mouse_x, mouse_y, x, iy, TMENU_W, MENU_ROW);
        if (over)
            gfx_rrect(x + 5, iy + 1, TMENU_W - 10, MENU_ROW - 2, 6, L.accent,
                      255);
        ui_font_text_l(UI_SANS, MENU_PX, x + 14,
                       ui_font_baseline_in(MENU_PX, iy, MENU_ROW),
                       tmenu_item(t, i), over ? L.accent_text : L.menu_text);
    }
}

/* The taskbar's clock: the time over the date, as Windows has it,
   in the order the 'datefmt' setting asks for */
static void tb_clock_text(char *tm, char *dt)
{
    struct rtc_time r;
    rtc_read(&r);
    int n = 0, hour = r.hour;
    if (clock_is_12h()) {
        hour %= 12;
        n += put_num(tm, hour ? hour : 12);
    } else {
        tm[n++] = (char)('0' + hour / 10);
        tm[n++] = (char)('0' + hour % 10);
    }
    tm[n++] = ':';
    n = clock_put_two(tm, n, r.min);
    if (clock_is_12h()) {
        tm[n++] = ' ';
        tm[n++] = r.hour < 12 ? 'A' : 'P';
        tm[n++] = 'M';
    }
    tm[n] = 0;
    const char *f = config_get("datefmt");
    n = 0;
    if (f && !strcmp(f, "iso")) {
        n += put_num(dt + n, r.year);
        dt[n++] = '-';
        n = clock_put_two(dt, n, r.month);
        dt[n++] = '-';
        n = clock_put_two(dt, n, r.day);
    } else if (f && !strcmp(f, "mdy")) {
        n += put_num(dt + n, r.month);
        dt[n++] = '/';
        n += put_num(dt + n, r.day);
        dt[n++] = '/';
        n += put_num(dt + n, r.year);
    } else {
        n = clock_put_two(dt, n, r.day);
        dt[n++] = '.';
        n = clock_put_two(dt, n, r.month);
        dt[n++] = '.';
        n += put_num(dt + n, r.year);
    }
    dt[n] = 0;
}

/* The tray's clicks: the network's and Bluetooth's cards, and the
   sliver at the right end that shows the desktop. 1 = it was the
   tray's (the clock takes its click and does nothing yet). */
static int taskbar_tray_click(int mx, int my)
{
    int y = tb_top(), bh = tb_bar_h();
    if (my < y || my >= y + bh)
        return 0;
    if (ui_weave) {
        /* the field that finds anything opens the search; a knot takes
           the screen to its desktop; the network's picture its card */
        struct dock d;
        dock_geom(&d);
        if (in_rect(mx, my, loom_find_x(), y,
                    loom_find_w(d.n_l + d.n_w), bh)) {
            context_open = 0;
            search_close();
            search_open = 1;
            menu_open = 0;
            return 1;
        }
        for (int i = 0; i < DESK_N; i++)
            if (in_rect(mx, my, loom_knot_x(i) - LOOM_KNOT_GAP / 2, y,
                        LOOM_KNOT_D + LOOM_KNOT_GAP, bh)) {
                desk_switch(i);
                return 1;
            }
        if (in_rect(mx, my, loom_net_x() - 4, y, LOOM_GLYPH + 8, bh)) {
            stat_open = stat_open == STAT_NET ? STAT_NONE : STAT_NET;
            return 1;
        }
        /* the clock and the knot of notes on it: Threads (a second
           click finds it open, and the click outside puts it away) */
        if (mx >= loom_clock_x() - 12 && mx < loom_right()) {
            threads_show(0);
            return 1;
        }
        return mx >= loom_tray_x() && mx < loom_right();
    }
    if (mx >= tb_right() - TB_SHOW_W && mx < tb_right()) {
        toggle_show_desktop();
        return 1;
    }
    if (in_rect(mx, my, tb_net_x(), y, TB_TRAY_W, bh)) {
        stat_open = stat_open == STAT_NET ? STAT_NONE : STAT_NET;
        return 1;
    }
    if (in_rect(mx, my, tb_bt_x(), y, TB_TRAY_W, bh)) {
        stat_open = stat_open == STAT_BT ? STAT_NONE : STAT_BT;
        return 1;
    }
    return mx >= tb_clock_x() && mx < tb_right();
}

/* Weave's grain over a rounded panel: the middle and the two sides
   between the corners, so that nothing of it lands outside them */
static void grain_rounded(int x, int y, int w, int h, int r)
{
    uint32_t ink = theme_dark ? 0xFFFFFF : 0x000000;
    gfx_grain(x + r, y, w - 2 * r, h, ink, GRAIN_INK);
    gfx_grain(x, y + r, r, h - 2 * r, ink, GRAIN_INK);
    gfx_grain(x + w - r, y + r, r, h - 2 * r, ink, GRAIN_INK);
}

/* Weave's loom, in place of the taskbar (docs/weave/canvas/Main.dc.html):
   one opaque strip of cloth clear of the screen's edges. At its left the
   spool that opens the programs and the field that finds anything; in
   the middle the programs on their thread - a short piece of it under
   one that runs, a long one in the person's thread colour under the one
   in front; then the desktops as knots (filled the one on screen,
   ringed one with windows, hollow an empty one), the tray, and behind a
   stitch the clock, with the count of notes waiting on it */
static int notes_waiting(void);
/* The loom's clock, behind its stitch: the time over the date, and the
   count of the notes waiting, when there are any */
static void loom_clock(int y, int h)
{
    int cx = loom_clock_x();
    gfx_stitch(cx, y + 14, 1, h - 28, 3, L.dock_line, 255);
    char tm[16], dt[16], dd[24];
    tb_clock_text(tm, dt);
    loom_date_text(dd);
    int right = loom_right() - 6;
    ui_font_text(UI_BOLD, LOOM_CLOCK_PX,
                 right - ui_font_width(UI_BOLD, LOOM_CLOCK_PX, tm), y + 28, tm,
                 L.bar_text);
    ui_font_text(UI_SANS, LOOM_DATE_PX,
                 right - ui_font_width(UI_SANS, LOOM_DATE_PX, dd), y + 42, dd,
                 L.dot);
    int waiting = notes_waiting();
    if (waiting > 0) {                  /* notes waiting: how many */
        char cnt[4];
        cnt[put_num(cnt, waiting > 99 ? 99 : waiting)] = 0;
        int bcx = cx - 3, bcy = y + 17;
        gfx_disc16(bcx * 16, bcy * 16, 9 * 16, L.accent, 255);
        int tw = ui_font_width(UI_BOLD, 10, cnt);
        ui_font_text(UI_BOLD, 10, bcx - tw / 2, ui_font_baseline_in(10, bcy - 9,
                     18), cnt, L.accent_text);
    }
}

static void draw_loom(void)
{
    struct dock d;
    dock_geom(&d);
    int x = d.x, y = d.y, w = d.w, h = d.h;
    int dark = theme_dark;
    gfx_shadow(x, y, w, h, LOOM_R, 18, L.shadow_a, 8);
    gfx_rrect(x, y, w, h, LOOM_R, L.dock_tint, 255);
    grain_rounded(x, y, w, h, LOOM_R);
    gfx_rring16(x * 16, y * 16, w * 16, h * 16, LOOM_R * 16, 16, L.dock_line,
                255);
    int hover = dock_hit(mouse_x, mouse_y);

    /* the spool: the system's mark on a tile of the thread colour */
    int sx = tb_start_x, sy = y + (h - LOOM_SPOOL) / 2;
    gfx_rrect(sx, sy, LOOM_SPOOL, LOOM_SPOOL, 10, L.accent, 255);
    if (hover == TB_START || menu_on_bar())
        gfx_rrect(sx, sy, LOOM_SPOOL, LOOM_SPOOL, 10, 0xFFFFFF, 40);
    draw_logo(sx + (LOOM_SPOOL - 24) / 2, sy + (LOOM_SPOOL - 24) / 2, 24,
              L.accent_text);
    if (hover == TB_START && !menu_open && !loom_view)
        hint_above(sx + LOOM_SPOOL / 2, y - 6, "Programs");

    /* the field that finds anything, or on a narrow screen its button:
       a field's stitch under it */
    int n = d.n_l + d.n_w;
    if (n > DOCK_SLOTS)
        n = DOCK_SLOTS;
    int fx = loom_find_x(), fw = loom_find_w(n);
    int fy = y + (h - LOOM_FIND_H) / 2;
    gfx_rrect(fx, fy, fw, LOOM_FIND_H, 9,
              dark ? LOOM_FIND_LINE : LINEN_WIN_LINE, 255);
    gfx_rrect(fx, fy, fw, LOOM_FIND_H - 2, 9,
              dark ? LOOM_FIND_BG : LINEN_APP_FIELD, 255);
    int gx = fw == LOOM_FIND_W ? fx + 12 : fx + (fw - 14) / 2;
    weave_glyph_draw(gfx_current(), weave_icon_find("g-find"), gx,
                     fy + (LOOM_FIND_H - 14) / 2, 14, L.bar_dim, 44);
    if (fw == LOOM_FIND_W)
        ui_font_text(UI_SANS, 13, gx + 14 + 8,
                     ui_font_baseline_in(13, fy, LOOM_FIND_H - 2),
                     locale_text("Find anything"), L.bar_dim);

    /* the programs on their thread */
    int ly = y + LOOM_LINE_Y;
    if (n)
        gfx_fill(d.kx[0] - 4, ly, d.kx[n - 1] + d.ks[n - 1] + 4 - (d.kx[0] - 4),
                 1, L.dock_line, 255);
    int front = focus_idx >= 0 && here(focus_idx) && !wins[focus_idx].minimized
                ? focus_idx : -1;
    for (int k = 0; k < n; k++) {
        int is_hover, art, alpha = 255, piece = 0;
        char letter;
        const char *name;
        uint32_t pc = L.dot;
        if (k < d.n_l) {
            is_hover = hover == k;
            art = icons[k].art;
            letter = icons[k].label[0];
            name = icons[k].label;
            if (front >= 0 && launch_icon_of(&wins[front]) == k) {
                piece = LOOM_THREAD_FOCUS;
                pc = L.accent;
            } else if (launcher_running(k)) {
                piece = LOOM_THREAD_RUN;
            }
        } else {
            int wi = loom_win_at(k - d.n_l);
            if (wi < 0)
                continue;
            is_hover = hover == tile_of_win(wi);
            int from = launch_icon_of(&wins[wi]);
            art = launch_art_of(&wins[wi]);
            letter = from >= 0 ? icons[from].label[0] : wins[wi].title[0];
            name = wins[wi].title;
            alpha = wins[wi].minimized ? 110 : 255;
            piece = wi == front ? LOOM_THREAD_FOCUS : LOOM_THREAD_RUN;
            if (wi == front)
                pc = L.accent;
        }
        draw_tile(art, d.kx[k], d.ky[k], d.ks[k], letter, alpha);
        if (is_hover)
            gfx_rrect(d.kx[k], d.ky[k], d.ks[k], d.ks[k],
                      (d.ks[k] * WEAVE_ICON_R + 50) / 100, 0xFFFFFF, 28);
        if (piece)
            gfx_rrect(d.kx[k] + d.ks[k] / 2 - piece / 2, ly, piece, 3, 1, pc,
                      255);
        if (is_hover && tmenu < 0 && !loom_view)
            hint_above(d.kx[k] + d.ks[k] / 2, y - 6, name);
    }

    /* the desktops */
    int ky = y + (h - LOOM_KNOT_D) / 2;
    for (int i = 0; i < DESK_N; i++) {
        int used = 0;
        for (int wi = 0; wi < MAX_WIN; wi++)
            if (wins[wi].used && wins[wi].desk == i)
                used = 1;
        int cx = loom_knot_x(i) * 16 + LOOM_KNOT_D * 8, cy = ky * 16 +
                 LOOM_KNOT_D * 8;
        if (i == cur_desk)
            gfx_disc16(cx, cy, LOOM_KNOT_D * 8, L.accent, 255);
        else
            gfx_circle16(cx, cy, LOOM_KNOT_D * 8 - 16, 32,
                         used ? (dark ? LOOM_KNOT_USED : L.bar_dim)
                              : (dark ? LOOM_KNOT_EMPTY : LINEN_WIN_LINE),
                         255);
    }

    /* the tray: the network, the sound, the battery */
    uint32_t ink = dark ? LOOM_TRAY_INK : L.bar_text;
    int gy = y + (h - LOOM_GLYPH) / 2;
    int up = netdev_present() && net_ip() != 0;
    weave_glyph_draw(gfx_current(), weave_icon_find("g-network"), loom_net_x(),
                     gy, LOOM_GLYPH, up ? ink : L.bar_dim, 40);
    weave_glyph_draw(gfx_current(), weave_icon_find("g-sound"), loom_vol_x(),
                     gy, LOOM_GLYPH, hda_muted() ? L.bar_dim : ink, 40);
    struct power_battery bat;
    if (power_battery(&bat) && bat.present) {
        int bx = loom_vol_x() + LOOM_GLYPH + LOOM_TRAY_GAP;
        int by = y + (h - 11) / 2;
        gfx_rring16(bx * 16, by * 16, 24 * 16, 11 * 16, 3 * 16, 24, ink, 255);
        int fill = 20 * (bat.percent < 0 ? 0 : bat.percent > 100 ? 100
                                                              : bat.percent) / 100;
        gfx_rrect(bx + 2, by + 2, fill, 7, 1,
                  bat.percent <= 15 ? (dark ? DYE_MADDER_N : DYE_MADDER_L)
                                    : (dark ? DYE_WELD_N : DYE_WELD_L), 255);
        char pct[8];
        int pn = put_num(pct, bat.percent);
        pct[pn++] = '%';
        pct[pn] = 0;
        ui_font_text(UI_SANS, 12, bx + 24 + 5, ui_font_baseline_in(12, y, h),
                     pct, ink);
    }
    /* the camera's and the microphone's dots, left of the tray */
    if (uvc_streaming())
        gfx_disc16((loom_tray_x() - 6) * 16, (y + h / 2) * 16, CAM_DOT_D * 8,
                   CAM_DOT_RGB, 255);
    if (hda_mic_on())
        gfx_disc16((loom_tray_x() - 6 - CAM_DOT_W) * 16, (y + h / 2) * 16,
                   CAM_DOT_D * 8, MIC_DOT_RGB, 255);

    loom_clock(y, h);
}

/* --- Weave's loom view (docs/weave/canvas/Spool.dc.html) ------------
 *
 * What the spool opens, in place of a menu: the whole screen, dark. At
 * the top what is on the loom now - the windows of this desktop, small,
 * each with its selvedge; under them the field that finds anything; and
 * the programs threaded on four threads by what they are for, each
 * thread a dye of its own. A click starts a program or brings a window
 * up; Esc, or the spool again, goes back; the arrow keys move along a
 * thread, Tab to the next, Enter starts what they are on.
 */
#define LV_ROWS 4
#define LV_APPS 12
static const struct {
    const char *name;
    uint32_t dye_n, dye_l, label_n;
    const char *apps[10];
} lv_threads[LV_ROWS] = {
    { "Work", DYE_INDIGO_N, DYE_INDIGO_L, 0xB7C5FF,
      { "gfiles", "gedit", "gnotes", "gcode", "gswatch", "gterm", "gtasks",
        "gcal", 0 } },
    { "Web and people", DYE_WOAD_N, DYE_WOAD_L, 0x9FECEC,
      { WEB_APP, 0 } },
    { "Pictures and sound", DYE_COCHINEAL_N, DYE_COCHINEAL_L, 0xF2A6D6,
      { "ggallery", "gskein", "gcamera", "gpaint", "grecord", "gmikser",
        0 } },
    { "This computer", DYE_SAFFRON_N, DYE_SAFFRON_L, 0xFFD48A,
      { "gsettings", "gmon", "gusers", "gclock", "gappear", "gfind",
        "gmend", "gformat", "gmarket", 0 } },
};

/* A thread's programs: the ones above, and on the web's thread the
   packages put on the system (but WebKit's, which the web's tile
   already starts) */
static int lv_apps(int r, const char **out)
{
    int n = 0;
    for (int i = 0; i < 10 && lv_threads[r].apps[i]; i++)
        out[n++] = lv_threads[r].apps[i];
    if (r == 1)
        for (int i = 0; i < package_count() && n < LV_APPS; i++)
            if (strcmp(package_at(i)->exec, WEBKIT_APP))
                out[n++] = package_at(i)->exec;
    return n;
}

/* Where everything is: the design's places on its 1440 by 900, the
   heights in proportion on a smaller screen, the programs' step to what
   fits across */
struct lv_geom {
    int cap_y, th_y, th_h, find_x, find_y, find_w, find_h;
    int rows_y, row_step, icon, pill_x, apps_x, app_step;
};

static void lv_layout(struct lv_geom *g)
{
    int W = video_w(), H = video_h();
    int f = H >= 900 ? 1000 : H * 1000 / 900;       /* thousandths */
    g->cap_y = 34 * f / 1000;
    g->th_y = g->cap_y + 27;
    g->th_h = 128 * f / 1000;
    g->find_h = f >= 900 ? 50 : 40;
    g->find_w = W - 80 < 560 ? W - 80 : 560;
    g->find_x = (W - g->find_w) / 2;
    g->find_y = 252 * f / 1000;
    g->rows_y = 336 * f / 1000;
    g->row_step = (tb_top() - 8 - g->rows_y) / LV_ROWS;
    if (g->row_step > 114)
        g->row_step = 114;
    g->icon = g->row_step >= 100 ? 50 : g->row_step >= 84 ? 44 : 36;
    g->pill_x = W >= 1200 ? 48 : 20;
    int widest = 0;
    for (int r = 0; r < LV_ROWS; r++) {
        int tw = ui_font_width(UI_BOLD, 12, lv_threads[r].name) + 24;
        if (tw > widest)
            widest = tw;
    }
    g->apps_x = W >= 1200 ? 210 : g->pill_x + widest + 16;
    int most = 1;
    for (int r = 0; r < LV_ROWS; r++) {
        const char *a[LV_APPS];
        int n = lv_apps(r, a);
        if (n > most)
            most = n;
    }
    g->app_step = (W - 60 - g->apps_x) / most;
    if (g->app_step > 104)
        g->app_step = 104;
}

/* An app's cell on its thread: the box round its icon */
static void lv_cell(const struct lv_geom *g, int r, int j, int *x, int *y,
                    int *box)
{
    int cell = g->app_step < 74 ? g->app_step : 74;
    *box = g->icon + 6;
    *x = g->apps_x + j * g->app_step + (cell - *box) / 2;
    *y = g->rows_y + r * g->row_step;
}

/* The windows' cards, side by side and centred: how wide each, at the
   height they all share */
static int lv_cards(const struct lv_geom *g, int *wi, int *cw, int *th)
{
    int n = 0, total = 0;
    int ord[MAX_WIN];
    int m = zorder(ord);
    for (int k = m - 1; k >= 0 && n < 6; k--) {   /* the one in front first */
        const struct window *w = &wins[ord[k]];
        int h = w->h > 0 ? w->h : 1;
        int c = g->th_h * w->w / h;
        if (c < g->th_h)
            c = g->th_h;
        if (c > g->th_h * 12 / 5)
            c = g->th_h * 12 / 5;
        wi[n] = ord[k];
        cw[n++] = c;
        total += c + 24;
    }
    *th = g->th_h;
    int room = video_w() - 80;
    if (total > room)                 /* too many: all of them narrower */
        for (int i = 0; i < n; i++)
            cw[i] = cw[i] * room / total;
    return n;
}

static int lv_running(const char *app)
{
    int art = art_of_app(app);
    if (art == ART_LETTER || art == 0)
        return 0;
    for (int i = 0; i < MAX_WIN; i++)
        if (wins[i].used && launch_art_of(&wins[i]) == art)
            return 1;
    return 0;
}

/* Text with room between its letters, as the design's small capitals
   have (letter-spacing) */
static int text_spaced(int font, int px, int x, int base, const char *s,
                       int gap, uint32_t c)
{
    char one[5];
    while (*s) {
        int n = 1;
        while ((((uint8_t)s[n]) & 0xC0) == 0x80)
            n++;
        memcpy(one, s, (uint32_t)n);
        one[n] = 0;
        if (c)
            ui_font_text(font, px, x, base, one, c);
        x += ui_font_width(font, px, one) + gap;
        s += n;
    }
    return x;
}

static void lv_launch(const char *app)
{
    int from = icon_of_app(app);
    remember_launch(desktop_spawn_app(app), from,
                    from >= 0 ? icons[from].art : art_of_app(app));
    loom_view = 0;
}

/* The round buttons at the top right: lock, restart, shut down */
/* lock, sleep, restart, shut down */
#define LV_BTNS 4
static int lv_btn_x(int i)
{
    return video_w() - 24 - 34 - (LV_BTNS - 1 - i) * 42;
}

static void draw_loom_view(void)
{
    if (!loom_view)
        return;
    int W = video_w();
    int dark = theme_dark;
    uint32_t ground = dark ? 0x08090D : LINEN_GROUND;
    uint32_t field = dark ? 0x14161B : LINEN_APP_FIELD;
    gfx_fill(0, 0, W, video_h(), ground, 255);
    struct lv_geom g;
    lv_layout(&g);

    /* what is on the loom now */
    char cap[48];
    int cn = 0;
    const char *t = locale_text("ON THE LOOM NOW \xC2\xB7 DESKTOP ");
    while (*t && cn < 40)
        cap[cn++] = *t++;
    cap[cn++] = (char)('1' + cur_desk);
    cap[cn] = 0;
    int cw0 = text_spaced(UI_BOLD, 11, 0, 0, cap, 1, 0);
    text_spaced(UI_BOLD, 11, (W - cw0) / 2, g.cap_y + 10, cap, 1, L.bar_dim);
    int wi[MAX_WIN], cw[MAX_WIN], th;
    int n = lv_cards(&g, wi, cw, &th);
    int total = 0;
    for (int i = 0; i < n; i++)
        total += cw[i] + (i ? 24 : 0);
    int x = (W - total) / 2;
    for (int i = 0; i < n; i++) {
        const struct window *w = &wins[wi[i]];
        int front = wi[i] == focus_idx && !w->minimized;
        int y = g.th_y;
        gfx_shadow(x, y, cw[i], th, 8, 14, L.shadow_a, 6);
        gfx_rrect(x, y, cw[i], th, 8, L.win_bg, 255);
        gfx_fill(x + 1, y + 3, cw[i] - 2, 16, L.title_bg, 255);
        if (w->content && w->truecolour && w->pcw > 0 && w->pch > 0)
            gfx_blit_scaled(x + 1, y + 19, cw[i] - 2, th - 20, 0,
                            (const uint32_t *)w->content, w->pcw, w->pch,
                            w->pcw, 255);
        else
            for (int b = 0; b < 3; b++)
                gfx_rrect(x + 12, y + 31 + b * 12,
                          (cw[i] - 24) * (b == 1 ? 9 : b ? 5 : 7) / 10, 6, 3,
                          L.win_line, 255);
        if (front)
            gfx_rrect(x, y, cw[i], 3, 1, L.accent, 255);
        gfx_rring16(x * 16, y * 16, cw[i] * 16, th * 16, 8 * 16, 16,
                    front ? L.accent : L.win_line, 255);
        /* its name, after a knot of its program's dye */
        char name[sizeof(w->title)];
        int k = 0;
        while (w->title[k] && w->title[k] != ':' && k < (int)sizeof(name) - 1) {
            name[k] = w->title[k];
            k++;
        }
        name[k] = 0;
        int art = launch_art_of(w);
        const char *wn = art >= 0 && art < ART_N ? weave_art[art] : 0;
        uint32_t dye = wn ? weave_icon_dye(weave_icon_find(wn))
                          : weave_letter_dye(name[0]);
        int font = front ? UI_BOLD : UI_SANS;
        int nw = 16 + ui_font_width(font, 12, name);
        int lx = x + (cw[i] - nw) / 2, ly = y + th + 8;
        gfx_rrect(lx, ly + 2, 10, 10, 3, dye, 255);
        ui_font_text(font, 12, lx + 16, ly + 11, name,
                     dark ? LOOM_TRAY_INK : L.bar_text);
        x += cw[i] + 24;
    }

    /* the field */
    gfx_rrect(g.find_x, g.find_y, g.find_w, g.find_h, g.find_h / 2, L.accent,
              255);
    gfx_rrect(g.find_x, g.find_y, g.find_w, g.find_h - 2, g.find_h / 2,
              field, 255);
    gfx_rring16(g.find_x * 16, g.find_y * 16, g.find_w * 16,
                (g.find_h - 1) * 16, g.find_h * 8, 16, L.win_line, 255);
    weave_glyph_draw(gfx_current(), weave_icon_find("g-find"), g.find_x + 18,
                     g.find_y + (g.find_h - 18) / 2, 18, L.accent, 44);
    ui_font_text(UI_SANS, 16, g.find_x + 18 + 18 + 12,
                 ui_font_baseline_in(16, g.find_y, g.find_h - 2),
                 locale_text("Type to find a program, a file, a setting"),
                 L.bar_dim);

    /* the programs on their threads */
    for (int r = 0; r < LV_ROWS; r++) {
        const char *apps[LV_APPS];
        int an = lv_apps(r, apps);
        uint32_t dye = dark ? lv_threads[r].dye_n : lv_threads[r].dye_l;
        int bx, by, box;
        lv_cell(&g, r, 0, &bx, &by, &box);
        int ty = by + box / 2 - 1;
        gfx_fill(0, ty, W, 3, dye, 217);
        /* the arrow at its end: where the thread goes on */
        int ax = W - 24 - 18, ay = ty + 1 - 8;
        gfx_fill(ax, ay + 4, 10, 8, dye, 255);
        for (int j = 0; j < 9; j++)
            gfx_fill(ax + 10 + j, ay + j, 1, 16 - 2 * j, dye, 255);
        /* its name, in a pill on it */
        int pw = ui_font_width(UI_BOLD, 12, lv_threads[r].name) + 24;
        int py = ty - 13;
        gfx_rrect(g.pill_x, py, pw, 26, 13, dye, 255);
        gfx_rrect(g.pill_x + 1, py + 1, pw - 2, 24, 12, ground, 255);
        ui_font_text(UI_BOLD, 12, g.pill_x + 12,
                     ui_font_baseline_in(12, py, 26), lv_threads[r].name,
                     dark ? lv_threads[r].label_n : dye);
        for (int j = 0; j < an; j++) {
            lv_cell(&g, r, j, &bx, &by, &box);
            int on = lv_running(apps[j]);
            int chosen = lv_col >= 0 && lv_row == r && lv_col == j;
            int over = in_rect(mouse_x, mouse_y, bx, by, box, box);
            gfx_rrect(bx, by, box, box, box / 3, ground, 255);
            if (on)
                gfx_rring16((bx - 1) * 16, (by - 1) * 16, (box + 2) * 16,
                            (box + 2) * 16, (box / 3 + 1) * 16, 32,
                            dark ? 0xFFFFFF : L.bar_text, 255);
            if (chosen)
                gfx_rring16((bx - 5) * 16, (by - 5) * 16, (box + 10) * 16,
                            (box + 10) * 16, (box / 3 + 5) * 16, 32, L.accent,
                            255);
            int from = icon_of_app(apps[j]);
            const char *label = label_of_app(apps[j]);
            draw_tile(from >= 0 ? icons[from].art : art_of_app(apps[j]),
                      bx + 3, by + 3, g.icon, label[0], 255);
            if (over)
                gfx_rrect(bx + 3, by + 3, g.icon, g.icon,
                          (g.icon * WEAVE_ICON_R + 50) / 100, 0xFFFFFF, 28);
            int lw = ui_font_width(UI_SANS, 12, label);
            ui_font_text(UI_SANS, 12, bx + box / 2 - lw / 2, by + box + 18,
                         label, dark ? 0xD6D9E2 : L.bar_text);
        }
    }

    /* the person, and the end of the day */
    const char *who = user_current_name();
    if (!who || !who[0])
        who = "guest";
    int bx0 = lv_btn_x(0);
    int nw = ui_font_width(UI_BOLD, 13, who);
    int ax = bx0 - 6 - nw - 8 - 30;
    gfx_disc16((ax + 15) * 16, (24 + 17) * 16, 15 * 16, L.accent, 255);
    gfx_disc16((ax + 15) * 16, (24 + 17) * 16, 13 * 16, ground, 255);
    gfx_disc16((ax + 15) * 16, (24 + 17) * 16, 11 * 16, L.accent, 255);
    char ini[2] = { who[0] >= 'a' && who[0] <= 'z' ? (char)(who[0] - 32)
                                                    : who[0], 0 };
    ui_font_text(UI_BOLD, 11, ax + 15 - ui_font_width(UI_BOLD, 11, ini) / 2,
                 24 + 17 + 4, ini, L.accent_text);
    ui_font_text(UI_BOLD, 13, ax + 30 + 8, ui_font_baseline_in(13, 24, 34), who,
                 L.bar_text);
    static const char *const glyph[LV_BTNS] = { "g-lock", "g-sleep",
                                                "g-restart", "g-power" };
    uint32_t madder = dark ? DYE_MADDER_N : DYE_MADDER_L;
    for (int i = 0; i < LV_BTNS; i++) {
        int bx = lv_btn_x(i), last = i == LV_BTNS - 1, cx = bx * 16 + 17 * 16, cy = (24 + 17) * 16;
        int over = in_rect(mouse_x, mouse_y, bx, 24, 34, 34);
        gfx_disc16(cx, cy, 17 * 16, last ? madder : L.win_line,
                   last ? 128 : 255);
        gfx_disc16(cx, cy, 16 * 16, last ? gfx_mix(madder, field, 26) : field,
                   255);
        if (over)
            gfx_disc16(cx, cy, 16 * 16, last ? madder : L.bar_text, 40);
        weave_glyph_draw(gfx_current(), weave_icon_find(glyph[i]), bx + 9,
                         24 + 9, 16, last ? madder : L.bar_text, 44);
    }

    /* the loom, saying how to go back */
    struct dock d;
    dock_geom(&d);
    gfx_rrect(d.x, d.y, d.w, d.h, LOOM_R, L.dock_tint, 255);
    grain_rounded(d.x, d.y, d.w, d.h, LOOM_R);
    gfx_rring16(d.x * 16, d.y * 16, d.w * 16, d.h * 16, LOOM_R * 16, 16,
                L.dock_line, 255);
    int sx = tb_start_x, sy = d.y + (d.h - LOOM_SPOOL) / 2;
    gfx_rring16((sx - 5) * 16, (sy - 5) * 16, (LOOM_SPOOL + 10) * 16,
                (LOOM_SPOOL + 10) * 16, 15 * 16, 32, L.accent, 255);
    gfx_rrect(sx, sy, LOOM_SPOOL, LOOM_SPOOL, 10, L.accent, 255);
    draw_logo(sx + (LOOM_SPOOL - 24) / 2, sy + (LOOM_SPOOL - 24) / 2, 24,
              L.accent_text);
    char hint[96];
    const char *ht = locale_text("Esc or the spool again to go back \xC2\xB7 "
                                 "arrows move along a thread, Tab to the next");
    const char *show = fit_text(ht, UI_SANS, 12, loom_clock_x() - 24 -
                                (sx + LOOM_SPOOL + LOOM_SPACE), hint,
                                sizeof(hint));
    ui_font_text(UI_SANS, 12, sx + LOOM_SPOOL + LOOM_SPACE,
                 ui_font_baseline_in(12, d.y, d.h), show, L.dot);
    loom_clock(d.y, d.h);
}

/* A click while loom view is open: everything on it is its own */
static void loom_view_click(int mx, int my)
{
    struct lv_geom g;
    lv_layout(&g);
    struct dock d;
    dock_geom(&d);
    loom_view = 0;                          /* whatever it was, it goes */
    if (in_rect(mx, my, g.find_x, g.find_y, g.find_w, g.find_h)) {
        search_close();
        search_open = 1;
        return;
    }
    for (int i = 0; i < LV_BTNS; i++)
        if (in_rect(mx, my, lv_btn_x(i), 24, 34, 34)) {
            if (i == 0)
                desktop_lock();
            else if (i == 1)
                session_sleep();
            else
                ask = i == 2 ? SESS_RESTART : SESS_SHUTDOWN;
            return;
        }
    int wi[MAX_WIN], cw[MAX_WIN], th;
    int n = lv_cards(&g, wi, cw, &th);
    int total = 0;
    for (int i = 0; i < n; i++)
        total += cw[i] + (i ? 24 : 0);
    int x = (video_w() - total) / 2;
    for (int i = 0; i < n; i++) {
        if (in_rect(mx, my, x, g.th_y, cw[i], th + 26)) {
            if (wins[wi[i]].minimized)
                anim_start(wi[i], ANIM_RESTORE);
            wins[wi[i]].minimized = 0;
            focus_idx = wi[i];
            raise_win(wi[i]);
            return;
        }
        x += cw[i] + 24;
    }
    for (int r = 0; r < LV_ROWS; r++) {
        const char *apps[LV_APPS];
        int an = lv_apps(r, apps);
        for (int j = 0; j < an; j++) {
            int bx, by, box;
            lv_cell(&g, r, j, &bx, &by, &box);
            if (in_rect(mx, my, bx - 8, by, box + 16, box + 26)) {
                lv_launch(apps[j]);
                return;
            }
        }
    }
}

/* Enter, from the frame: what the keys are on starts */
static void lv_take(void)
{
    lv_go = 0;
    if (!loom_view || lv_col < 0)
        return;
    const char *apps[LV_APPS];
    int n = lv_apps(lv_row, apps);
    if (lv_col < n)
        lv_launch(apps[lv_col]);
}

/* A key while loom view is open (the keyboard's interrupt: the choice
   is only written down, the frame acts on it). 1 when it was taken. */
static int loom_view_key(char c)
{
    if (!loom_view)
        return 0;
    const char *apps[LV_APPS];
    if (c == 27) {
        loom_view = 0;
    } else if (c == KEY_LEFT || c == KEY_RIGHT) {
        int r = lv_col < 0 ? 0 : lv_row, n = lv_apps(r, apps);
        int col = lv_col < 0 ? 0 : lv_col + (c == KEY_RIGHT ? 1 : -1);
        lv_row = r;
        lv_col = col < 0 ? n - 1 : col >= n ? 0 : col;
    } else if (c == KEY_UP || c == KEY_DOWN || c == '\t') {
        int r = lv_col < 0 ? 0 : (lv_row + (c == KEY_UP ? LV_ROWS - 1 : 1)) %
                                  LV_ROWS;
        int n = lv_apps(r, apps), col = lv_col < 0 ? 0 : lv_col;
        lv_row = r;
        lv_col = col >= n ? n - 1 : col;
    } else if (c == '\n' || c == '\r') {
        if (lv_col >= 0)
            lv_go = 1;
    } else if ((uint8_t)c >= 0x20 && c != 0x7F) {
        /* typing finds: the search, with what was typed */
        loom_view = 0;
        search_close();
        search_open = 1;
        return 0;
    } else {
        return 0;
    }
    return 1;
}

/* The Windows style's taskbar, in place of the dock */
static void draw_taskbar(void)
{
    struct dock d;
    dock_geom(&d);
    int y = d.y, w = video_w();
    gfx_frost(0, y, w, TB_H, 0, 8, L.dock_tint, L.dock_a);
    gfx_fill(0, y, w, 1, L.dock_line, L.dock_line_a);
    int hover = dock_hit(mouse_x, mouse_y);

    /* Start: the system's mark, on a lit square while it is pointed at
       or its menu is open */
    if (hover == TB_START || menu_on_bar())
        gfx_rrect(tb_start_x + 3, y + 3, TB_SLOT - 6, TB_H - 6, 6,
                  L.bar_text, 36);
    draw_logo(tb_start_x + (TB_SLOT - TB_LOGO_D) / 2,
              y + (TB_H - TB_LOGO_D) / 2, TB_LOGO_D, L.accent);
    if (hover == TB_START && !menu_open)
        hint_above(tb_start_x + TB_SLOT / 2, y - 6, "Start");

    /* The programs, then the windows; under a running one a short line,
       under the one with the keyboard a longer one in the accent */
    int n = d.n_l + d.n_w;
    for (int k = 0; k < n && k < DOCK_SLOTS; k++) {
        int sx = d.kx[k] - (TB_SLOT - TB_ICON) / 2;
        int is_hover = k < d.n_l ? hover == k : hover == 100 + k - d.n_l;
        if (is_hover)
            gfx_rrect(sx + 3, y + 3, TB_SLOT - 6, TB_H - 6, 6, L.bar_text, 36);
        int art, alpha = 255, line = 0;
        char letter;
        const char *name;
        uint32_t lc = L.dot;
        if (k < d.n_l) {
            art = icons[k].art;
            letter = icons[k].label[0];
            name = icons[k].label;
            line = launcher_running(k) ? 6 : 0;
        } else {
            int wi = win_of_tile(100 + k - d.n_l);
            if (wi < 0)
                continue;
            int from = launch_icon_of(&wins[wi]);
            art = launch_art_of(&wins[wi]);
            letter = from >= 0 ? icons[from].label[0] : wins[wi].title[0];
            name = wins[wi].title;
            alpha = wins[wi].minimized ? 110 : 255;
            line = wi == focus_idx ? 14 : 6;
            if (wi == focus_idx)
                lc = L.accent;
        }
        draw_tile(art, d.kx[k], d.ky[k], TB_ICON, letter, alpha);
        if (line)
            gfx_rrect(d.kx[k] + TB_ICON / 2 - line / 2, y + TB_H - 5, line, 3,
                      1, lc, 230);
        if (is_hover && tmenu < 0)
            hint_above(sx + TB_SLOT / 2, y - 6, name);
    }

    /* The tray: Bluetooth and the network, then the clock */
    int gy = y + (TB_H - 16) / 2;
    draw_bt_glyph(tb_bt_x() + TB_TRAY_W / 2, gy);
    /* The camera's dot, in a place of its own left of Bluetooth */
    if (uvc_streaming())
        gfx_disc16((tb_bt_x() - TB_TRAY_W / 2) * 16, (y + TB_H / 2) * 16,
                   CAM_DOT_D * 8, CAM_DOT_RGB, 255);
    if (hda_mic_on())
        gfx_disc16((tb_bt_x() - TB_TRAY_W / 2 - CAM_DOT_W) * 16,
                   (y + TB_H / 2) * 16, CAM_DOT_D * 8, MIC_DOT_RGB, 255);
    draw_net_glyph(tb_net_x() + (TB_TRAY_W - 16) / 2, gy);
    char tm[16], dt[16];
    tb_clock_text(tm, dt);
    int cx = tb_clock_x();
    int tw = ui_font_width(UI_SANS, UI_PX, tm);
    int dw = ui_font_width(UI_SANS, UI_PX, dt);
    ui_font_text(UI_SANS, UI_PX, cx + TB_CLOCK_W - tw, y + 17, tm, L.bar_text);
    ui_font_text(UI_SANS, UI_PX, cx + TB_CLOCK_W - dw, y + 33, dt, L.bar_text);
    /* "Show the desktop": the sliver at the very end */
    gfx_fill(w - TB_SHOW_W, y + 8, 1, TB_H - 16, L.bar_text, 80);
}

static void draw_dock(void)
{
    if (ui_win) {
        if (ui_weave)
            draw_loom();
        else
            draw_taskbar();
        return;
    }
    struct dock d;
    dock_geom(&d);

    /* What is kept: the glass and the reach of its shadow */
    int x = d.x - DOCK_KEEP_M, y = d.y - DOCK_KEEP_M;
    int w = d.w + 2 * DOCK_KEEP_M, h = d.h + 2 * DOCK_KEEP_M;
    if (x < 0) { w += x; x = 0; }
    if (y < 0) { h += y; y = 0; }
    if (x + w > video_w()) w = video_w() - x;
    if (y + h > video_h()) h = video_h() - y;
    int hopping = 0;
    for (int k = 0; k < d.n_l; k++)
        if (hop_set[k])
            hopping = 1;
    /* What is kept is the panel's pixels, so from here on the box is
       in those */
    int lx = x, ly = y;
    x = P(lx);
    y = P(ly);
    w = P(lx + w) - x;
    h = P(ly + h) - y;
    uint32_t room = (uint32_t)video_pw() * (uint32_t)P(DOCK_TILE_L +
                                    2 * DOCK_PAD + 2 * DOCK_KEEP_M);
    int keep = !hopping && !dock_mag_level && video_prow32(0) && w > 0 &&
               h > 0;
    if (keep && !dock_keep && !dock_keep_tried) {
        dock_keep_tried = 1;
        dock_keep = (uint32_t *)(uintptr_t)pmm_alloc_contiguous(
            (room * 4 + 4095) / 4096);
        dock_keep_room = room;
    }
    keep = keep && dock_keep && (uint32_t)(w * h) <= room &&
           room == dock_keep_room;

    uint32_t state = 0, under = 0;
    if (keep) {
        state = dock_state_fp(&d);
        under = dock_under_fp(x, y, w, h);
    }
    if (keep && dock_kept && x == dk_x && y == dk_y && w == dk_w &&
        h == dk_h && state == dk_state && under == dk_under) {
        video_pblit_rgb(x, y, w, h, dock_keep, w);
    } else {
        draw_dock_glass(&d);
        dock_kept = 0;
        if (keep) {
            for (int j = 0; j < h; j++)
                memcpy(dock_keep + j * w, video_prow32(y + j) + x,
                       (uint32_t)w * 4);
            dk_x = x;
            dk_y = y;
            dk_w = w;
            dk_h = h;
            dk_state = state;
            dk_under = under;
            dock_kept = 1;
        }
    }

    /* The name of the tile under the pointer: over it on a bottom dock,
       beside it on a side one */
    int hit = dock_hit(mouse_x, mouse_y);
    if (hit < 0)
        return;
    int k = hit < 100 ? hit : d.n_l + hit - 100;
    if (k >= DOCK_SLOTS)
        return;
    const char *name = (const char *)0;
    if (hit < 100) {
        name = icons[hit].label;
    } else {
        int wi = win_of_tile(hit);
        if (wi >= 0)
            name = wins[wi].title;
    }
    if (!name)
        return;
    int tx = d.kx[k], ty = d.ky[k], ts = d.ks[k];
    if (d.side == DOCK_SIDE_BOTTOM)
        hint_above(tx + ts / 2, (ty < d.y ? ty : d.y) - 6, name);
    else if (d.side == DOCK_SIDE_LEFT)
        hint_at(d.x + d.w + 8, ty + ts / 2 - HINT_H / 2, name);
    else
        hint_at(d.x - 8 - hint_w(name), ty + ts / 2 - HINT_H / 2, name);
}

/* --- Notifications ----------------------------------------------------------
 *
 * Something happened that is worth a glance, and nobody asked: a picture
 * was saved, a program has news. A note rides the island - under Weave
 * the shuttle above the loom - for a few seconds: who sent it, its
 * title and a line; then it ties itself on to its program's thread and
 * waits there, in Threads, until it is read or cleared. The newest
 * rides in front, the island saying how many more ride behind it. One
 * that was covered within two seconds of coming gets its seconds again
 * when its turn comes - it has not been read; one that had been on the
 * screen longer goes on growing old behind the newer one. At most
 * NOTE_SHOWN ride at once - a fifth sends the oldest to wait.
 *
 * Each has a weight (docs/weave/canvas/Notify.dc.html): a Quiet one
 * never rides, it goes straight to wait; a Normal one rides a moment;
 * an Urgent one rides until it is answered, even while Quiet is on - a
 * call or an alarm that slid away by itself would be missed. A
 * program's note may carry two actions, which come back to its window
 * as WEV_NOTE with the note's number.
 *
 * desktop_note() is called from anywhere - a system call on another
 * core, the keyboard's interrupt - so the notes are handed over under a
 * lock and the desktop thread alone draws them.
 */
#define NOTE_LIFE  (5 * FRAME_HZ)
#define NOTE_LIFE_WEAVE (4 * FRAME_HZ)   /* the design's four seconds */

struct note {
    char title[40];
    char body[80];
    char act[2][NOTE_ACT_LEN];           /* "" = no such action */
    char from[24];                       /* the thread it hangs on: its
                                            program's name */
    int art;                             /* that program's picture, for
                                            the thread's dye; -1 */
    int id, owner, win;                  /* where its answers go */
    uint8_t weight;
    uint8_t riding;                      /* on the island, not yet waiting */
    uint32_t shown;                      /* the frame the island first
                                            showed it on; 0 = not yet */
    uint32_t came;                       /* the second it came, since boot */
};
static struct note notes[NOTE_KEPT];     /* [0] is the newest */
static int note_n;
static int note_ids;                     /* the last number given out */
static int quiet_on;                     /* Quiet: only Urgent rides */
static struct spinlock note_lock = SPINLOCK_FREE;

static void copy_cut(char *d, const char *s, int cap)
{
    int i = 0;
    for (; s && s[i] && i < cap - 1; i++)
        d[i] = s[i];
    d[i] = '\0';
}

static int note_life(void)
{
    return ui_weave ? NOTE_LIFE_WEAVE : NOTE_LIFE;
}

/* Which thread a program's note hangs on - its window's name, as the
   bar gives it, else its program's - and the picture that dyes it.
   The kernel's own notes hang on their titles: "Screenshot", "System". */
static int note_window(int owner, int winid)
{
    if (owner < 0)
        return -1;
    if (winid >= 0 && winid < MAX_WIN && wins[winid].used &&
        wins[winid].content && wins[winid].owner == owner)
        return winid;
    for (int i = 0; i < MAX_WIN; i++)
        if (wins[i].used && wins[i].content && wins[i].owner == owner)
            return i;
    return -1;
}

int desktop_note(int owner, int winid, int weight, const char *title,
                 const char *body, const char *act1, const char *act2)
{
    if (weight < NOTE_QUIET || weight > NOTE_URGENT)
        return -1;
    char from[24];
    int art = -1;
    int wi = note_window(owner, winid);
    if (wi >= 0) {
        app_name_of(wi, from, sizeof(from));
        art = launch_art_of(&wins[wi]);
    } else if (owner >= 0 && task_name_of(owner, from, sizeof(from))) {
        art = art_of_running(owner);
    } else {
        copy_cut(from, title, sizeof(from));
    }
    if (!from[0])
        copy_cut(from, title, sizeof(from));

    scene_changed();
    irqflags_t fl = spin_lock_irq(&note_lock);
    if (note_n < NOTE_KEPT)
        note_n++;
    for (int i = note_n - 1; i > 0; i--)
        notes[i] = notes[i - 1];
    struct note *n = &notes[0];
    copy_cut(n->title, title, sizeof(n->title));
    copy_cut(n->body, body, sizeof(n->body));
    copy_cut(n->act[0], act1, sizeof(n->act[0]));
    copy_cut(n->act[1], act2, sizeof(n->act[1]));
    if (!n->act[0][0]) {                 /* the second alone is the first */
        copy_cut(n->act[0], n->act[1], sizeof(n->act[0]));
        n->act[1][0] = 0;
    }
    copy_cut(n->from, from, sizeof(n->from));
    n->art = art;
    n->id = ++note_ids;
    if (n->id <= 0)
        n->id = note_ids = 1;
    n->owner = owner;
    n->win = wi;
    n->weight = (uint8_t)weight;
    n->riding = weight == NOTE_URGENT || (weight == NOTE_NORMAL && !quiet_on);
    n->shown = 0;
    n->came = pit_ticks() / 100;
    int id = n->id;
    if (n->riding) {
        /* the one it covers, if it was hardly seen, starts again when it
           comes back; past NOTE_SHOWN riding, the oldest goes to wait */
        int riders = 1;
        for (int i = 1; i < note_n; i++) {
            if (!notes[i].riding)
                continue;
            if (riders == 1 && notes[i].shown &&
                frames - notes[i].shown < 2 * FRAME_HZ)
                notes[i].shown = 0;
            if (++riders > NOTE_SHOWN && notes[i].weight != NOTE_URGENT)
                notes[i].riding = 0;
        }
    }
    spin_unlock_irq(&note_lock, fl);
    return id;
}

void desktop_notify(const char *title, const char *body)
{
    desktop_note(-1, -1, NOTE_NORMAL, title, body, 0, 0);
}

/* Index of a note by its number, under the lock; -1 */
static int note_at(int id)
{
    for (int i = 0; i < note_n; i++)
        if (notes[i].id == id)
            return i;
    return -1;
}

static void note_drop_at(int i)
{
    for (int k = i; k < note_n - 1; k++)
        notes[k] = notes[k + 1];
    note_n--;
}

/* A note taken off the island to wait in Threads (a click that opens
   it, its time on the island run out) */
static void note_untie(int id)
{
    irqflags_t fl = spin_lock_irq(&note_lock);
    int i = note_at(id);
    if (i >= 0)
        notes[i].riding = 0;
    spin_unlock_irq(&note_lock, fl);
}

/* A note answered, read or cleared: gone. Its answer (0 opened, 1 or 2
   an action) goes to its program's window first, when there is one.
   -> that window, or -1 */
static int note_answer(int id, int which, int tell)
{
    irqflags_t fl = spin_lock_irq(&note_lock);
    int i = note_at(id);
    struct note n;
    if (i >= 0) {
        n = notes[i];
        note_drop_at(i);
    }
    spin_unlock_irq(&note_lock, fl);
    if (i < 0 || !tell || n.owner < 0 || n.win < 0)
        return -1;
    struct window *w = &wins[n.win];
    if (!w->used || !w->content || w->owner != n.owner)
        return -1;
    win_enqueue(w, WEV_NOTE, n.id, 0, which);
    return n.win;
}

/* The newest note riding, for the island to show (0 = none), and how
   many ride behind it; its seconds start the first frame it is on the
   screen */
static int note_head(struct note *out, int *behind, int showing)
{
    irqflags_t fl = spin_lock_irq(&note_lock);
    int have = 0, riders = 0;
    for (int i = 0; i < note_n; i++) {
        if (!notes[i].riding)
            continue;
        if (!riders++) {
            if (showing && !notes[i].shown)
                notes[i].shown = frames ? frames : 1;
            *out = notes[i];
            have = 1;
        }
    }
    *behind = riders - 1;
    spin_unlock_irq(&note_lock, fl);
    return have;
}

static int note_riding(void)
{
    irqflags_t fl = spin_lock_irq(&note_lock);
    int r = 0;
    for (int i = 0; i < note_n; i++)
        r += notes[i].riding;
    spin_unlock_irq(&note_lock, fl);
    return r;
}

/* What waits in Threads - the count on the loom's knot by the clock */
static int notes_waiting(void)
{
    irqflags_t fl = spin_lock_irq(&note_lock);
    int r = 0;
    for (int i = 0; i < note_n; i++)
        r += !notes[i].riding;
    spin_unlock_irq(&note_lock, fl);
    return r;
}

/* Called every frame: the ones shown long enough go to wait - all but
   the Urgent, which ride until answered */
static void note_age(void)
{
    uint32_t life = (uint32_t)note_life();
    irqflags_t fl = spin_lock_irq(&note_lock);
    for (int i = 0; i < note_n; i++)
        if (notes[i].riding && notes[i].weight != NOTE_URGENT &&
            notes[i].shown && frames - notes[i].shown >= life) {
            notes[i].riding = 0;
            scene_changed();
        }
    spin_unlock_irq(&note_lock, fl);
}

/* The colour of a note's thread: its program's dye */
static uint32_t note_dye(const struct note *n)
{
    const char *wn = n->art >= 0 && n->art < ART_N ? weave_art[n->art] : 0;
    return wn ? weave_icon_dye(weave_icon_find(wn))
              : weave_letter_dye(n->from[0]);
}

/* --- Activities: what a program has going on --------------------------------
 *
 * A timer, a download, a call (SYS64_SHUTTLE): a title, a line, and a
 * count-down, a per cent or the time it has run - which the desktop
 * counts itself, so that a program need not wake every second to say
 * one second less. One per window; the island shows the newest.
 * It goes when the program says so, or with its window.
 */
struct activity {
    int used, owner, win, kind, value, total;
    uint32_t dye;                        /* 0 = its program's */
    uint32_t at;                         /* frame: a timer's end, a call's
                                            start */
    uint32_t seq;                        /* the newest is the highest */
    char title[40], sub[40];
};
static struct activity acts[ACT_MAX];
static uint32_t act_seq;

int desktop_shuttle(int owner, int winid, int kind, int value, uint32_t dye,
                    const char *title, const char *sub)
{
    if (kind < SHUTTLE_END || kind > SHUTTLE_CALL ||
        winid < 0 || winid >= MAX_WIN || !wins[winid].used ||
        !wins[winid].content || wins[winid].owner != owner)
        return -1;
    scene_changed();
    irqflags_t fl = spin_lock_irq(&note_lock);
    int slot = -1, oldest = 0;
    for (int i = 0; i < ACT_MAX; i++) {
        if (acts[i].used && acts[i].owner == owner && acts[i].win == winid) {
            slot = i;
            break;
        }
        if (acts[i].seq < acts[oldest].seq)
            oldest = i;
    }
    if (kind == SHUTTLE_END) {
        if (slot >= 0)
            acts[slot].used = 0;
        spin_unlock_irq(&note_lock, fl);
        return 0;
    }
    if (slot < 0)
        for (int i = 0; i < ACT_MAX && slot < 0; i++)
            if (!acts[i].used)
                slot = i;
    if (slot < 0)
        slot = oldest;
    struct activity *a = &acts[slot];
    int again = a->used && a->kind == kind;
    a->used = 1;
    a->owner = owner;
    a->win = winid;
    a->kind = kind;
    a->dye = dye & 0xFFFFFF;
    copy_cut(a->title, title, sizeof(a->title));
    copy_cut(a->sub, sub, sizeof(a->sub));
    if (value < -1)
        value = -1;
    if (kind == SHUTTLE_TIMER) {
        if (value < 0)
            value = 0;
        a->at = frames + (uint32_t)value * FRAME_HZ;
        /* the ring's whole is the time it was first set for */
        if (!again || value > a->total)
            a->total = value;
    } else if (kind == SHUTTLE_CALL) {
        if (value < 0)
            value = 0;
        a->at = frames - (uint32_t)value * FRAME_HZ;
    } else if (value > 100) {
        value = 100;
    }
    a->value = value;
    if (!again)
        a->seq = ++act_seq;
    spin_unlock_irq(&note_lock, fl);
    return 0;
}

/* The newest activity whose window is still there; the others' go */
static int act_head(struct activity *out)
{
    irqflags_t fl = spin_lock_irq(&note_lock);
    int best = -1;
    for (int i = 0; i < ACT_MAX; i++) {
        struct activity *a = &acts[i];
        if (!a->used)
            continue;
        if (!wins[a->win].used || !wins[a->win].content ||
            wins[a->win].owner != a->owner) {
            a->used = 0;
            continue;
        }
        if (best < 0 || a->seq > acts[best].seq)
            best = i;
    }
    if (best >= 0)
        *out = acts[best];
    spin_unlock_irq(&note_lock, fl);
    return best >= 0;
}

/* What an activity counts, as it is shown: "3:12", "41 %", "12:05" */
static void act_count(const struct activity *a, char *out)
{
    int s = 0, n = 0;
    if (a->kind == SHUTTLE_PROGRESS) {
        if (a->value < 0) {
            out[0] = 0;
            return;
        }
        n = put_num(out, a->value);
        out[n++] = ' ';
        out[n++] = '%';
        out[n] = 0;
        return;
    }
    if (a->kind == SHUTTLE_TIMER)
        s = (int32_t)(a->at - frames) > 0
            ? (int)((a->at - frames + FRAME_HZ - 1) / FRAME_HZ) : 0;
    else
        s = (int)((frames - a->at) / FRAME_HZ);
    if (s >= 3600) {                     /* H:MM:SS */
        n = put_num(out, s / 3600);
        int m = s % 3600 / 60;
        out[n++] = ':';
        out[n++] = (char)('0' + m / 10);
        out[n++] = (char)('0' + m % 10);
    } else {                             /* M:SS */
        n = put_num(out, s / 60);
    }
    s %= 60;
    out[n++] = ':';
    out[n++] = (char)('0' + s / 10);
    out[n++] = (char)('0' + s % 10);
    out[n] = 0;
}

/* The colour of an activity: the one it asked for, else its program's */
static uint32_t act_dye(const struct activity *a)
{
    if (a->dye)
        return a->dye;
    struct window *w = &wins[a->win];
    int art = launch_art_of(w);
    const char *wn = art >= 0 && art < ART_N ? weave_art[art] : 0;
    return wn ? weave_icon_dye(weave_icon_find(wn))
              : weave_letter_dye(w->title[0]);
}

/* --- The search -------------------------------------------------------------
 *
 * Ctrl+Space, and a field under the bar: what is typed is looked for
 * among the programs, the open windows, the settings and the files at
 * the top of the disk, and whatever matches is listed under it - the
 * names that begin with it first. The arrows pick, Enter takes: a
 * program starts, a window comes up (out of the dock, if it was
 * minimised), a setting opens the settings, a file opens in the
 * program for it. Esc, a click outside or Ctrl+Space again closes it.
 *
 * The keys arrive in the keyboard's interrupt; what they do to the
 * screen - and starting programs above all - is done by the desktop's
 * own thread, which looks at what was asked once per frame.
 */
#define FIND_APP     0
#define FIND_WINDOW  1
#define FIND_SETTING 2
#define FIND_FILE    3
#define FIND_MAX     SEARCH_ROWS

struct found {
    int kind;
    int index;                       /* the program, the window */
    int art;
    /* a file is opened by this name, so all of it */
    char name[FS_NAME_LEN + 1];
};

static char search_q[32];
static volatile int search_len;
static volatile int search_pick;
static volatile int search_take;     /* Enter: the desktop thread acts */
static volatile uint32_t search_gen; /* bumped by every key that changes q */
static uint32_t found_gen = (uint32_t)-1;
static struct found found[FIND_MAX];
static int found_n;

static char lower(char c)
{
    return c >= 'A' && c <= 'Z' ? (char)(c - 'A' + 'a') : c;
}

/* 2 = the name begins with q, 1 = it has it inside, 0 = no */
static int match(const char *name, const char *q, int qn)
{
    if (!qn)
        return 0;
    for (int at = 0; name[at]; at++) {
        int k = 0;
        while (k < qn && name[at + k] && lower(name[at + k]) == lower(q[k]))
            k++;
        if (k == qn)
            return at == 0 ? 2 : 1;
    }
    return 0;
}

static void found_add(int kind, int index, int art, const char *name,
                      int score, int *scores)
{
    /* Kept in order: better first, and of two as good the one found
       first - a program before a window before a setting before a file */
    int at = found_n;
    while (at > 0 && scores[at - 1] < score)
        at--;
    if (at >= FIND_MAX)
        return;
    int last = found_n < FIND_MAX ? found_n : FIND_MAX - 1;
    for (int i = last; i > at; i--) {
        found[i] = found[i - 1];
        scores[i] = scores[i - 1];
    }
    found[at].kind = kind;
    found[at].index = index;
    found[at].art = art;
    copy_cut(found[at].name, name, sizeof(found[at].name));
    scores[at] = score;
    if (found_n < FIND_MAX)
        found_n++;
}

/* Where the search looks for files: the signed-in account's home,
   where its files are kept - the root holds the system's. With no
   home to go to (no disk, or a guest) it is the root. 'path' gets the
   directory's name, for opening what is found there by its whole
   path: a program started from here does not stand in it. */
static int search_files_dir(char *path, int cap)
{
    int dir = FS_ROOT;
    if (!desktop_home_path(path, cap) || fs_chdir(FS_ROOT, path, &dir) < 0) {
        dir = FS_ROOT;
        path[0] = '/';
        path[1] = '\0';
    }
    return dir;
}

static void search_refresh(void)
{
    if (found_gen == search_gen)
        return;
    found_gen = search_gen;
    found_n = 0;
    int scores[FIND_MAX];
    char q[sizeof(search_q)];
    int qn = search_len;
    for (int i = 0; i < qn; i++)
        q[i] = search_q[i];

    for (int k = 0; k < KNOWN_N; k++) {
        int s = match(known_apps[k].label, q, qn);
        int s2 = match(known_apps[k].app, q, qn);
        if (s2 > s)
            s = s2;
        if (s)
            found_add(FIND_APP, k, known_apps[k].art, known_apps[k].label, s,
                      scores);
    }
    for (int i = 0; i < MAX_WIN; i++) {
        if (!wins[i].used || wins[i].desk != cur_desk)
            continue;
        int s = match(wins[i].title, q, qn);
        if (s)
            found_add(FIND_WINDOW, i, launch_art_of(&wins[i]), wins[i].title,
                      s, scores);
    }
    for (int i = 0; i < config_count(); i++) {
        const char *n = config_name(i);
        if (!n || config_is_hidden(n))
            continue;
        int s = match(n, q, qn);
        if (s)
            found_add(FIND_SETTING, i, art_of_app("gsettings"), n, s, scores);
    }
    char name[FS_NAME_LEN + 1], where[64];
    uint64_t size;
    int dir;
    int at = search_files_dir(where, sizeof(where));
    for (int i = 0; i < 64 && fs_readdir(at, i, name, &size, &dir); i++) {
        if (dir || name[0] == '.')
            continue;
        int s = match(name, q, qn);
        if (s)
            found_add(FIND_FILE, i, art_of_app("gedit"), name, s, scores);
    }
    if (search_pick >= found_n)
        search_pick = found_n ? found_n - 1 : 0;
}

static void search_close(void)
{
    search_open = 0;
    search_len = 0;
    search_q[0] = '\0';
    search_pick = 0;
    search_take = 0;
    search_gen++;
}

/* A key, while the search is open; 1 when it was taken */
static int search_key(char c)
{
    if (!search_open)
        return 0;
    if (c == 27) {
        search_close();
    } else if (c == '\n' || c == '\r') {
        search_take = 1;
    } else if (c == KEY_DOWN) {
        if (search_pick < found_n - 1)
            search_pick++;
    } else if (c == KEY_UP) {
        if (search_pick > 0)
            search_pick--;
    } else if (c == '\b') {
        /* the last letter, all of it - a Polish one is two bytes */
        while (search_len > 0) {
            char gone = search_q[--search_len];
            search_q[search_len] = '\0';
            if (((uint8_t)gone & 0xC0) != 0x80)
                break;
        }
        search_pick = 0;
        search_gen++;
    } else if ((uint8_t)c >= 0x20 && c != 0x7F &&
               search_len < (int)sizeof(search_q) - 1) {
        search_q[search_len++] = c;
        search_q[search_len] = '\0';
        search_pick = 0;
        search_gen++;
    }
    return 1;
}

static int ends_with_ci(const char *s, const char *tail)
{
    int n = (int)strlen(s), t = (int)strlen(tail);
    if (n < t)
        return 0;
    s += n - t;
    for (int i = 0; i < t; i++) {
        char a = s[i], b = tail[i];
        if (a >= 'A' && a <= 'Z') a = (char)(a + ('a' - 'A'));
        if (b >= 'A' && b <= 'Z') b = (char)(b + ('a' - 'A'));
        if (a != b)
            return 0;
    }
    return 1;
}

/* What a result does when it is taken */
static void search_go(int i)
{
    if (i < 0 || i >= found_n)
        return;
    struct found f = found[i];
    search_close();
    if (f.kind == FIND_APP) {
        int k = icon_of_app(known_apps[f.index].app);
        remember_launch(desktop_spawn_app(known_apps[f.index].app), k, f.art);
        if (k >= 0) {
            hop_at[k] = frames;
            hop_set[k] = 1;
        }
    } else if (f.kind == FIND_WINDOW) {
        if (wins[f.index].used) {
            if (wins[f.index].minimized)
                anim_start(f.index, ANIM_RESTORE);
            wins[f.index].minimized = 0;
            focus_idx = f.index;
            raise_win(f.index);
        }
    } else if (f.kind == FIND_SETTING) {
        remember_launch(exec_spawn("gsettings"), icon_of_app("gsettings"),
                        f.art);
    } else {
        /* Open media with the decoder that understands its container. */
        int picture = ends_with_ci(f.name, ".png") ||
                      ends_with_ci(f.name, ".jpg") ||
                      ends_with_ci(f.name, ".jpeg") ||
                      ends_with_ci(f.name, ".bmp") ||
                      ends_with_ci(f.name, ".psc");
        int media = ends_with_ci(f.name, ".mp3") ||
                    ends_with_ci(f.name, ".wav") ||
                    ends_with_ci(f.name, ".aac") ||
                    ends_with_ci(f.name, ".flac") ||
                    ends_with_ci(f.name, ".ogg") ||
                    ends_with_ci(f.name, ".m4a") ||
                    ends_with_ci(f.name, ".mp4") ||
                    ends_with_ci(f.name, ".m4v") ||
                    ends_with_ci(f.name, ".mov") ||
                    ends_with_ci(f.name, ".mkv") ||
                    ends_with_ci(f.name, ".avi") ||
                    ends_with_ci(f.name, ".webm");
        /* and a package with the window that installs it, as the
           Files app opens it (user/gfiles.c) */
        int package = ends_with_ci(f.name, ".tapp");
        const char *app = package ? "gtapp" : picture ? "gimg" :
                          media ? "gmedia" : "gedit";
        const char *with = package ? "gtapp " : picture ? "gimg " :
                           media ? "gmedia " : "gedit ";
        char where[64], path[160], cmd[192];
        search_files_dir(where, sizeof(where));
        if (!path_append(path, sizeof(path), where, f.name))
            return;
        int n = 0;
        for (int k = 0; with[k]; k++)
            cmd[n++] = with[k];
        for (int k = 0; path[k] && n < (int)sizeof(cmd) - 1; k++)
            cmd[n++] = path[k];
        cmd[n] = '\0';
        int art = art_of_app(app);
        remember_launch(exec_spawn(cmd), -1, art);
    }
}

static int search_x(void) { return (video_w() - SEARCH_W) / 2; }

static int search_h(void)
{
    return SEARCH_FIELD_H + (found_n ? 8 + found_n * SEARCH_ROW + 8 : 0);
}

static int search_row_y(int i)
{
    return SEARCH_Y + SEARCH_FIELD_H + 8 + i * SEARCH_ROW;
}

/* A click while the search is open: on a result it takes it, anywhere
   else it closes the search */
static void search_click(int mx, int my)
{
    for (int i = 0; i < found_n; i++)
        if (in_rect(mx, my, search_x(), search_row_y(i), SEARCH_W,
                    SEARCH_ROW)) {
            search_go(i);
            return;
        }
    if (!in_rect(mx, my, search_x(), SEARCH_Y, SEARCH_W, search_h()))
        search_close();
}

static void draw_search(void)
{
    if (!search_open)
        return;
    search_refresh();
    if (search_take) {
        search_take = 0;
        if (found_n) {
            search_go(search_pick);
            return;
        }
    }
    int x = search_x(), y = SEARCH_Y, h = search_h();
    gfx_shadow(x, y, SEARCH_W, h, SEARCH_R, 20, theme_dark ? 170 : 100, 6);
    gfx_frost(x, y, SEARCH_W, h, SEARCH_R, 12, L.menu_bg, L.menu_a);
    gfx_rring16(x * 16, y * 16, SEARCH_W * 16, h * 16, SEARCH_R * 16, 16,
                L.win_line, 200);

    /* The field: a surface of its own on the glass, nearly even - what
       is typed is read against it, and a glass that shows the
       background through makes a restless ground for letters */
    gfx_rrect(x + 6, y + 6, SEARCH_W - 12, SEARCH_FIELD_H - 12, SEARCH_R - 4,
              L.menu_bg, 215);
    /* The magnifying glass, and what was typed (or what the field is) */
    int gy = y + SEARCH_FIELD_H / 2;
    gfx_circle16((x + 22) * 16, (gy - 2) * 16, 7 * 16, 30, L.menu_text, 220);
    gfx_line16((x + 27) * 16, (gy + 3) * 16, (x + 32) * 16, (gy + 8) * 16,
               36, L.menu_text, 220);
    int base = ui_font_baseline_in(SEARCH_PX, y, SEARCH_FIELD_H);
    if (search_len) {
        int end = ui_font_text(UI_SANS, SEARCH_PX, x + SEARCH_TEXT_X, base,
                               search_q, L.menu_text);
        gfx_fill(end + 1, y + 12, 2, SEARCH_FIELD_H - 24, L.accent, 255);
    } else {
        ui_font_text_l(UI_SANS, SEARCH_PX, x + SEARCH_TEXT_X, base,
                       "Search", L.title_dim);
        gfx_fill(x + SEARCH_TEXT_X, y + 12, 2, SEARCH_FIELD_H - 24,
                 L.accent, 255);
    }
    if (!found_n)
        return;
    gfx_fill(x + 12, y + SEARCH_FIELD_H, SEARCH_W - 24, 1, L.win_line, 160);

    static const char *const kinds[] = { "Program", "Window", "Setting",
                                         "File" };
    for (int i = 0; i < found_n; i++) {
        int ry = search_row_y(i);
        int on = i == search_pick;
        if (on)
            gfx_rrect(x + 8, ry, SEARCH_W - 16, SEARCH_ROW, 8, L.accent, 255);
        draw_tile(found[i].art, x + 16, ry + (SEARCH_ROW - SEARCH_ICON) / 2,
                  SEARCH_ICON, found[i].name[0], 255);
        int rb = ui_font_baseline_in(MENU_PX, ry, SEARCH_ROW);
        ui_font_text(UI_SANS, MENU_PX, x + 16 + SEARCH_ICON + 12, rb,
                     found[i].name, on ? L.accent_text : L.menu_text);
        const char *k = kinds[found[i].kind];
        int kw = ui_font_width_l(UI_SANS, UI_PX, k);
        ui_font_text_l(UI_SANS, UI_PX, x + SEARCH_W - 18 - kw, rb, k,
                       on ? L.accent_text : L.title_dim);
    }
}

/* --- The launch menu ------------------------------------------------------ */

/* sin(15 k degrees) * 1024: the points of a circle, an arc's corners */
static const int16_t sin24[24] = {
    0, 265, 512, 724, 887, 989, 1024, 989, 887, 724, 512, 265,
    0, -265, -512, -724, -887, -989, -1024, -989, -887, -724, -512, -265
};

/* An arc round (cx, cy) - sixteenths - from k0 to k1 in fifteen-degree
   steps, nought at the top and going clockwise */
static void arc16(int cx, int cy, int r, int k0, int k1, int t, uint32_t c)
{
    for (int k = k0; k < k1; k++) {
        int a = k % 24, b = (k + 1) % 24;
        gfx_line16(cx + sin24[a] * r / 1024, cy - sin24[(a + 6) % 24] * r / 1024,
                   cx + sin24[b] * r / 1024, cy - sin24[(b + 6) % 24] * r / 1024,
                   t, c, 255);
    }
}

/* The menu's system part, drawn rather than lettered: an i, a padlock, a
   moon, a door with an arrow out of it, an arrow going round and the
   power sign - in a square of side s at (x, y) */
static void session_icon(int what, int x, int y, int s, uint32_t c)
{
    int u = s * 16;                     /* the square, in sixteenths */
    int x0 = x * 16, y0 = y * 16, cx = x0 + u / 2, cy = y0 + u / 2;
    int t = s * 16 / 10;                /* the stroke */
    switch (what) {
    case SESS_ABOUT: {                  /* an i in a ring */
        int r = u * 8 / 20;
        gfx_circle16(cx, cy, r, t, c, 255);
        gfx_disc16(cx, cy - r / 2, t * 2 / 3 + 4, c, 255);
        gfx_line16(cx, cy - r / 8, cx, cy + r / 2, t, c, 255);
        break;
    }
    case SESS_LOCK: {
        int bw = u * 6 / 10, bh = u * 9 / 20;
        int bx = cx - bw / 2, by = y0 + u * 9 / 20;
        gfx_rrect16(bx, by, bw, bh, u / 10, c, 255);
        int r = bw / 2 - u / 10;
        arc16(cx, by - u / 20, r, 18, 30, t, c);
        gfx_line16(cx - r, by - u / 20, cx - r, by, t, c, 255);
        gfx_line16(cx + r, by - u / 20, cx + r, by, t, c, 255);
        break;
    }
    case SESS_SLEEP: {
        /* Three quarters of a circle, and from one of its ends to the
           other an arc of a smaller one that bites into it */
        int r = u * 7 / 20, d = r * 62 / 100;
        arc16(cx, cy, r, 6, 24, t, c);
        arc16(cx + d, cy - d, r * 727 / 1000, 10, 20, t, c);
        break;
    }
    case SESS_LOGOUT: {
        int l = x0 + u / 6, r = x0 + u / 2, tp = y0 + u / 6, bt = y0 + u * 5 / 6;
        gfx_line16(r, tp, l, tp, t, c, 255);
        gfx_line16(l, tp, l, bt, t, c, 255);
        gfx_line16(l, bt, r, bt, t, c, 255);
        int ax = x0 + u * 9 / 10, ah = u / 5;
        gfx_line16(x0 + u * 2 / 5, cy, ax, cy, t, c, 255);
        gfx_line16(ax - ah, cy - ah, ax, cy, t, c, 255);
        gfx_line16(ax - ah, cy + ah, ax, cy, t, c, 255);
        break;
    }
    case SESS_RESTART: {
        int r = u * 7 / 20;
        arc16(cx, cy, r, 2, 22, t, c);
        /* The head at the arc's end (330 degrees), pointing on round:
           the way on there is up and to the right, and the head's two
           strokes go back from it at 45 degrees either side */
        int hx = cx + sin24[22] * r / 1024, hy = cy - sin24[4] * r / 1024;
        int ah = u / 4;
        gfx_line16(hx, hy, hx - ah * 97 / 100, hy - ah * 26 / 100, t, c, 255);
        gfx_line16(hx, hy, hx - ah * 26 / 100, hy + ah * 97 / 100, t, c, 255);
        break;
    }
    default: {                          /* the power sign */
        int r = u * 7 / 20;
        arc16(cx, cy, r, 2, 22, t, c);
        gfx_line16(cx, cy - r - u / 12, cx, cy - u / 20, t, c, 255);
        break;
    }
    }
}

static void draw_menu(void)
{
    if (!menu_open)
        return;
    int x = menu_px, y = menu_py, h = menu_h(), mw = menu_w();
    gfx_shadow(x, y, mw, h, MENU_R, 14, theme_dark ? 150 : 90, 4);
    gfx_frost(x, y, mw, h, MENU_R, 10, L.menu_bg, L.menu_a);
    gfx_rring16(x * 16, y * 16, mw * 16, h * 16, MENU_R * 16, 16,
                L.win_line, 200);
    for (int i = 0; i < MENU_N; i++) {
        int iy = menu_item_y(i), ix = menu_item_x(i);
        int from = icon_of_app(menu_items[i]);
        int art = from >= 0 ? icons[from].art : art_of_app(menu_items[i]);
        /* The name a person knows it by, which is the one the dock
           shows - the program's own name is for the shell */
        const char *label = from >= 0 ? icons[from].label
                                      : label_of_app(menu_items[i]);
        /* The entry under the pointer wears the accent colour. Without
           it a menu is a list of words that happens to be clickable;
           with it, it answers. */
        int over = menu_sel >= 0 ? menu_sel == i
                                 : in_rect(mouse_x, mouse_y, ix, iy, MENU_W,
                                           MENU_ROW);
        if (over)
            gfx_rrect(ix + 5, iy + 1, MENU_W - 10, MENU_ROW - 2, 6, L.accent,
                      255);
        draw_tile(art, ix + 10, iy + (MENU_ROW - MENU_ICON) / 2, MENU_ICON,
                  label[0], 255);
        ui_font_text_l(UI_SANS, MENU_PX, ix + 10 + MENU_ICON + 10,
                       ui_font_baseline_in(MENU_PX, iy, MENU_ROW), label,
                       over ? L.accent_text : L.menu_text);
    }

    int sy = session_item_y(0) - MENU_SEP / 2 - (MENU_SEP & 1);
    gfx_fill(x + 12, sy, mw - 24, 1, L.menu_text, 50);
    for (int i = 0; i < SESS_N; i++) {
        int iy = session_item_y(i);
        int over = menu_sel >= 0 ? menu_sel == MENU_N + i
                                 : in_rect(mouse_x, mouse_y, x, iy, mw,
                                           SESS_ROW);
        if (over)
            gfx_rrect(x + 5, iy + 1, mw - 10, SESS_ROW - 2, 6, L.accent,
                      255);
        uint32_t ink = over ? L.accent_text : L.menu_text;
        session_icon(i, x + 10, iy + (SESS_ROW - MENU_ICON) / 2, MENU_ICON,
                     ink);
        ui_font_text_l(UI_SANS, MENU_PX, x + 10 + MENU_ICON + 10,
                       ui_font_baseline_in(MENU_PX, iy, SESS_ROW),
                       session_items[i], ink);
    }
}

static void draw_context_menu(void)
{
    if (!context_open)
        return;
    int x = context_px, y = context_py, h = context_h();
    gfx_shadow(x, y, MENU_W, h, MENU_R, 12, theme_dark ? 145 : 85, 4);
    gfx_frost(x, y, MENU_W, h, MENU_R, 8, L.menu_bg, L.menu_a);
    gfx_rring16(x * 16, y * 16, MENU_W * 16, h * 16, MENU_R * 16, 16,
                L.win_line, 200);
    for (int i = 0; i < 3; i++) {
        int iy = y + MENU_PAD + i * MENU_ROW;
        int over = in_rect(mouse_x, mouse_y, x, iy, MENU_W, MENU_ROW);
        if (over)
            gfx_rrect(x + 5, iy + 1, MENU_W - 10, MENU_ROW - 2, 6,
                      L.accent, 255);
        ui_font_text_l(UI_SANS, MENU_PX, x + 14,
                       ui_font_baseline_in(MENU_PX, iy, MENU_ROW),
                       context_items[i], over ? L.accent_text : L.menu_text);
    }
}

/* Copies a title into a window (trimming it) */
static void set_title(struct window *w, const char *t)
{
    int i = 0;
    for (; t[i] && i < (int)sizeof(w->title) - 1; i++)
        w->title[i] = t[i];
    w->title[i] = '\0';
}

/* Releases windows whose owning process is no longer alive, and
   insists on the ones that were asked to close and did not.

   The insisting is the part that matters. An application that answers
   WEV_CLOSE by ending is reaped here a frame later, having tidied up
   after itself; one that does not answer is killed, because a window
   nobody can close is worse than an application that loses its say. */
static void reap_windows(void)
{
    for (int i = 0; i < MAX_WIN; i++) {
        struct window *w = &wins[i];
        if (!w->used || w->owner < 0)
            continue;

        if (!task_alive(w->owner)) {
            win_buf_free(w->content, w->content_bytes);
            w->content = (void *)0;
            w->content_bytes = 0;
            w->used = 0;
            w->closing = 0;
            if (focus_idx == i)
                focus_idx = -1;
            continue;
        }

        if (w->closing > 0 && --w->closing == 0) {
            /* Time is up. The process is killed and the window goes
               with it on the next pass through here. */
            task_kill(w->owner);
        }
    }
}

/* The desktop's keyboard handler: a key goes to the focused
   application window. When nothing has focus, we pass the key on to
   the previous handler (the kernel shell) - thanks to that commands
   ('run ...') still work. Runs in IRQ1 context. */
static keyboard_char_handler_t prev_key_handler;

/* Alt+Tab: the next window takes the focus and comes to the top.
 *
 * Round the slots in order, from the one that has the focus now. Slot
 * order rather than the order they were last used: it is the order a
 * person can see in the dock, so pressing it twice takes you where
 * looking at the dock says it will.
 *
 * A minimised window is skipped - it is not on the screen, and a focus
 * that cannot be seen is a keyboard typing into nowhere. So are the
 * kernel's own two windows: they have no application behind them to
 * take a key. */
static void focus_next(void)
{
    int start = focus_idx >= 0 ? focus_idx : MAX_WIN - 1;
    for (int k = 1; k <= MAX_WIN; k++) {
        int i = (start + k) % MAX_WIN;
        if (!here(i) || wins[i].minimized || !wins[i].content)
            continue;
        focus_idx = i;
        raise_win(i);
        return;
    }
}

/* Asks the window to close, exactly as its red light does: an application
   is told and given time to end; a kernel window simply goes. */
static void close_window(int i)
{
    scene_changed();
    struct window *w = &wins[i];
    if (!w->used)
        return;
    if (w->content && w->owner >= 0) {
        win_enqueue(w, WEV_CLOSE, 0, 0, 0);
        uint32_t more = w->look_gap * FRAME_HZ / 100;   /* ticks are 10 ms */
        w->closing = CLOSE_FRAMES + (int)(more < CLOSE_MORE_MAX ? more
                                                                : CLOSE_MORE_MAX);
        /* The focus STAYS while the window does. A program may decline
           to close - and then Alt+F4 has to reach it a second time,
           which it cannot do if asking once took the keyboard away
           from the very window that is being asked. The focus is let
           go when the window really goes, in reap_windows(). */
    } else {
        w->used = 0;
        if (focus_idx == i)
            focus_idx = -1;
    }
}

/* Alt and a function key. In text mode these switch consoles; here
   there is one screen and nothing to switch, so Alt+F4 means what it
   has meant everywhere for thirty years. */
static void desktop_on_fkey(int fkey)
{
    if (fkey == 3 && focus_idx >= 0)      /* F4 counted from zero */
        close_window(focus_idx);
}

/* A picture of what is on the screen, written to the disk.
 *
 * The format is the machine's own: four bytes "TSCR", the width and
 * the height, the whole palette (two hundred and fifty six colours,
 * three bytes each, so the file says what its numbers mean), and then
 * one byte per pixel - the palette index. That is exactly what the
 * compositor drew, so the viewer has nothing to interpret: it puts the
 * bytes back into a window and they are the same colours again.
 *
 * The rows go out one at a time. A whole screen is three hundred
 * kilobytes and the kernel heap is one megabyte - a buffer that big
 * would be most of it, for a picture. */
#define SHOT_HDR (4 + 2 + 2 + 256 * 3)
#define SHOT_ROWS 64                 /* rows written at a time */

static int shot_number;
static volatile int shot_wanted;       /* Print Screen was pressed */

static void save_screenshot(void)
{
    /* The panel's pixels, all of them: a picture of the screen is a
       picture of what is on the glass */
    int w = video_pw(), h = video_ph();
    uint8_t *row = kmalloc((uint32_t)w);
    if (!row)
        return;

    char name[16];
    int p = 0;
    const char *pre = "shot";
    for (int i = 0; pre[i]; i++)
        name[p++] = pre[i];
    p += put_num(name + p, ++shot_number);
    name[p++] = '.';
    name[p++] = 'p';
    name[p++] = 's';
    name[p++] = 'c';
    name[p] = '\0';

    /* Into the signed-in account's home, with its other files - where
       Files' Home and the search find it - rather than among the
       system's in the root */
    char home[64];
    int slot = fs_open(search_files_dir(home, sizeof(home)), name, 1);
    if (slot < 0) {
        kfree(row);
        return;
    }
    fs_truncate(slot);

    /* A screen of real colours is saved in real colours - "TSC2", the
       size, then three bytes a pixel. Trading the glass and the shadows
       for the nearest of 256 palette entries would save a picture of
       some other desktop. */
    if (video_true_colour()) {
        uint8_t hdr2[8] = { 'T', 'S', 'C', '2', (uint8_t)(w & 0xFF),
                            (uint8_t)((w >> 8) & 0xFF), (uint8_t)(h & 0xFF),
                            (uint8_t)((h >> 8) & 0xFF) };
        /* Rows gathered and written SHOT_ROWS at a time: a write of a
           row's 2400 bytes or so costs the file system nearly what a
           write of many blocks does (the block read back and written,
           the inode, the bitmaps), and a row at a time made Print Screen
           hold the desktop still for many seconds */
        int per = SHOT_ROWS;
        uint8_t *rgb = kmalloc((uint32_t)w * 3 * SHOT_ROWS);
        if (!rgb) {
            per = 1;
            rgb = kmalloc((uint32_t)w * 3);
        }
        if (!rgb || fs_write_at(slot, 0, hdr2, 8) != 8) {
            if (rgb)
                kfree(rgb);
            kfree(row);
            return;
        }
        uint32_t off = 8, line = (uint32_t)w * 3;
        for (int y0 = 0; y0 < h; y0 += per) {
            int n = h - y0 < per ? h - y0 : per;
            for (int j = 0; j < n; j++)
                for (int x = 0; x < w; x++) {
                    uint32_t c = video_pgetpixel_rgb(x, y0 + j);
                    uint8_t *px = rgb + j * line + x * 3;
                    px[0] = (uint8_t)(c >> 16);
                    px[1] = (uint8_t)(c >> 8);
                    px[2] = (uint8_t)c;
                }
            if (fs_write_at(slot, off, rgb, line * (uint32_t)n) !=
                (int)(line * (uint32_t)n))
                break;
            off += line * (uint32_t)n;
        }
        kfree(rgb);
    } else {
        uint8_t hdr[SHOT_HDR];
        hdr[0] = 'T'; hdr[1] = 'S'; hdr[2] = 'C'; hdr[3] = 'R';
        hdr[4] = (uint8_t)(w & 0xFF);
        hdr[5] = (uint8_t)((w >> 8) & 0xFF);
        hdr[6] = (uint8_t)(h & 0xFF);
        hdr[7] = (uint8_t)((h >> 8) & 0xFF);
        for (int i = 0; i < 256; i++) {
            uint32_t c = video_palette_rgb((uint8_t)i);
            hdr[8 + i * 3 + 0] = (uint8_t)((c >> 16) & 0xFF);
            hdr[8 + i * 3 + 1] = (uint8_t)((c >> 8) & 0xFF);
            hdr[8 + i * 3 + 2] = (uint8_t)(c & 0xFF);
        }
        uint32_t off = 0;
        if (fs_write_at(slot, off, hdr, SHOT_HDR) != SHOT_HDR) {
            kfree(row);
            return;
        }
        off += SHOT_HDR;

        for (int y = 0; y < h; y++) {
            int n = video_read_row(y, row, w);
            if (n <= 0)
                break;
            if (fs_write_at(slot, off, row, (uint32_t)n) != n)
                break;
            off += (uint32_t)n;
        }
    }
    kfree(row);

    /* Said on the screen, because a picture saved in silence is a
       picture nobody knows about. */
    static char note[32];
    int q = 0;
    for (int i = 0; name[i]; i++)
        note[q++] = name[i];
    const char *tail = " saved";
    for (int i = 0; tail[i]; i++)
        note[q++] = tail[i];
    note[q] = '\0';
    shot_note = note;
    shot_frames = 2 * FRAME_HZ;   /* two seconds */
    desktop_notify("Screenshot", note);
}

static int compositor_running;

/* --- The lock ---------------------------------------------------------------
 *
 * Ctrl+Alt+L, or 'lock' in the shell: the screen shows the background,
 * the time and a field, and nothing of what is on the desktop. Keys go
 * to the field and nowhere else - not to a window, not to the shell -
 * and the pointer reaches nothing. The admin's password opens it again,
 * checked by the desktop's own thread (the keys arrive in an
 * interrupt, and checking a password is not an interrupt's work).
 */
static char lock_pass[USER_PASSWORD_MAX + 1];
static volatile int lock_len;
static char lock_user[USER_NAME_MAX + 1] = "admin";
static char lock_display[USER_DISPLAY_NAME_MAX + 1];
static volatile int lock_user_len = 5;
static volatile int lock_field = 1;    /* username = 0, password = 1 */
static volatile int lock_try;          /* Enter: the thread checks */
/* What Enter handed over for checking. The field is empty again at
   once: a check takes the thread a while (a few thousand rounds of a
   hash), and what is typed meanwhile is the next try, not something
   for the check's clean-up to wipe. */
static char lock_given[USER_PASSWORD_MAX + 1];
static volatile int lock_given_len;
static uint32_t lock_wrong_at;         /* when a wrong one was given */
static int lock_wrong;
static int lock_no_home;                /* ...and it was the home, not it */

int desktop_lock(void)
{
    scene_changed();
    if (!compositor_running || kiosk)
        return -1;
    if (user_current_passwordless())
        return 0;
    lock_len = 0;
    lock_try = 0;
    lock_wrong = 0;
    lock_out = 0;
    lock_field = 1;
    /* -1: the desktop's thread asks the account (draw_lock). Not here:
       Ctrl+Alt+L calls this from the keyboard's interrupt, on top of
       whatever task was running, and whose account that is is luck. */
    lock_mode = -1;
    swipe_from = -1;
    swipe_dy = 0;
    swipe_go = 0;
    ask = -1;
    tmenu = -1;
    search_close();
    menu_open = 0;
    locked = 1;
    return 0;
}

/* The machine's power button: the question the menu's Shut Down asks,
   so that a press by mistake is one click from nothing happening. -1
   when there is no desktop to ask on (the caller switches the machine
   off, as a power button does). */
int desktop_power_button(void)
{
    scene_changed();
    if (!compositor_running || kiosk || locked)
        return -1;
    tmenu = -1;
    search_close();
    menu_open = 0;
    ask = SESS_SHUTDOWN;
    return 0;
}

/* Logging out: every program is asked to end, as its red light would
   ask it - and one that does not answer is ended anyway (reap_windows)
   - and then the lock is what is left. */
static void log_out(void)
{
    int uid = desktop_uid();
    const char *who = user_current_name();
    const char *display = user_current_display_name();
    int n = 0;
    while (who[n] && n < USER_NAME_MAX) {
        lock_user[n] = who[n];
        n++;
    }
    lock_user[n] = 0;
    lock_user_len = n;
    n = 0;
    while (display[n] && n < USER_DISPLAY_NAME_MAX) {
        lock_display[n] = display[n];
        n++;
    }
    lock_display[n] = 0;
    for (int i = 0; i < MAX_WIN; i++)
        if (wins[i].used && wins[i].content && wins[i].owner >= 0)
            close_window(i);
    desktop_kill_uid(uid);
    /* UID 127 belongs to no account, so a shell behind the login screen
       cannot retain the session that just ended. */
    user_session_guest();
    if (user_auto_login() == 0) {
        locked = 0;
        lock_out = 0;
        return;
    }
    desktop_lock();
    lock_out = 1;
    lock_field = 1;
}

/* What was asked about, done - by the desktop's thread */
static void session_do(int what)
{
    if (what == SESS_LOGOUT) {
        log_out();
    } else if (what == SESS_RESTART) {
        printk("Restarting...\n");
        if (!acpi_reboot())
            outb(0x64, 0xFE);      /* a pulse through the keyboard controller */
        desktop_notify("System", "The machine did not restart");
    } else if (what == SESS_SHUTDOWN) {
        printk("Powering off...\n");
        acpi_poweroff();
        desktop_notify("System", "The machine did not power off");
    }
}

/* --- The island: what is going on, at the top of the screen ---------------
 *
 * A black capsule at the top centre that grows into whatever needs a
 * moment of attention and shrinks away after: how loud, whenever the
 * loudness changes - the keys, the wheel over it, Settings, the
 * shell's 'volume' - how bright, on a laptop, the same way - news, what
 * a program has going on (a timer, a download, a call), and what is
 * playing, while a program streams sound. Passing things get one place
 * instead of a card each in a corner of their own. It is black in both themes: it belongs to the
 * edge of the screen, not to the windows.
 *
 * Under Weave it is the shuttle (docs/weave/canvas/Shuttle.dc.html):
 * the same capsule, of cloth, standing on the loom's thread rather than
 * hanging from the top of the screen - where nothing covers a window's
 * title - joined to the loom by a short thread in the colour of whose
 * it is: the program's dye, the accent for the loudness.
 *
 * Its size follows the target like a spring, a little past it and
 * back, so a change of what it shows reads as one thing growing, not
 * one card swapped for another; the contents come in once the size has
 * nearly arrived. With motion turned off it is simply the new size.
 */
static int cat_num(char *d, int at, uint32_t v);

#define ISL_BG    0x000000
#define ISL_FG    0xFFFFFF
#define ISL_DIM   0xB4B4B4              /* a notification's line, "+2" */
#define ISL_SHOW  (3 * FRAME_HZ / 2)    /* how long a change of loudness stays */

/* What it shows: the loudness someone is changing, then news, then
   what a program has going on, then what is playing */
enum { ISL_NONE, ISL_PLAYING, ISL_ACTIVITY, ISL_NOTE, ISL_VOLUME };

static int isl_w16, isl_h16;            /* the size now, sixteenths */
static int isl_vw16, isl_vh16;          /* and how fast it changes */
static int isl_kind;                    /* what it shows (kept while it goes) */
static int isl_alpha;                   /* 0 = not there at all */
static int isl_drag;                    /* the slider held by the pointer */
static int isl_seen_vol = -1, isl_seen_mute;
static int isl_seen_light;              /* there was a light at the last look */
static uint32_t isl_light_moves;
static uint8_t isl_lev[HDA_LEVELS];
static uint32_t isl_ticks;              /* the timer when it last moved */

/* The shuttle's cloth, by theme */
static uint32_t sht_bg(void)    { return theme_dark ? NIGHT_SHT_BG : LINEN_SHT_BG; }
static uint32_t sht_line(void)  { return theme_dark ? NIGHT_SHT_LINE : LINEN_SHT_LINE; }
static uint32_t sht_track(void) { return theme_dark ? NIGHT_SHT_TRACK : LINEN_SHT_TRACK; }
static uint32_t madder(void)    { return theme_dark ? NIGHT_APP_DANGER : LINEN_APP_DANGER; }

static void speaker(int cx, int cy, int muted, int v, uint32_t c)
{
    gfx_rrect(cx - 10, cy - 4, 6, 8, 1, c, 255);
    gfx_line16((cx - 4) * 16, (cy - 4) * 16, (cx + 2) * 16, (cy - 9) * 16, 24,
               c, 255);
    gfx_line16((cx - 4) * 16, (cy + 4) * 16, (cx + 2) * 16, (cy + 9) * 16, 24,
               c, 255);
    gfx_line16((cx + 2) * 16, (cy - 9) * 16, (cx + 2) * 16, (cy + 9) * 16, 24,
               c, 255);
    if (muted) {
        gfx_line16((cx + 6) * 16, (cy - 4) * 16, (cx + 13) * 16, (cy + 4) * 16,
                   24, c, 255);
        gfx_line16((cx + 6) * 16, (cy + 4) * 16, (cx + 13) * 16, (cy - 4) * 16,
                   24, c, 255);
    } else {
        for (int k = 0; k < 3 && v > k * 34; k++)
            arc16((cx + 2) * 16, cy * 16, (6 + 4 * k) * 16, 2, 10, 22, c);
    }
}

/* The sun, for how bright the screen is: its rays grow with it */
static void sun(int cx, int cy, int v, uint32_t c)
{
    gfx_disc16(cx * 16, cy * 16, 4 * 16, c, 255);
    int r0 = 7 * 16, r1 = r0 + 16 + 32 * v / 100;
    for (int k = 0; k < 24; k += 3) {
        int s = sin24[k], u = sin24[(k + 6) % 24];
        gfx_line16(cx * 16 + s * r0 / 1024, cy * 16 - u * r0 / 1024,
                   cx * 16 + s * r1 / 1024, cy * 16 - u * r1 / 1024, 24, c,
                   255);
    }
}

/* A timer's capsule is as wide as what it says; the count measured at
   its widest, so that it does not breathe as the seconds go */
static int act_timer_w(const struct activity *a)
{
    return 8 + SHT_RING + 12 + ui_font_width(UI_BOLD, 13, a->title) + 12 +
           ui_font_width(UI_BOLD, 15, "00:00") + 18;
}

static void island_size(int kind, int *w, int *h)
{
    if (ui_weave) {
        struct activity a;
        switch (kind) {
        case ISL_VOLUME:  *w = SHT_VOL_W;  *h = SHT_VOL_H;  return;
        case ISL_NOTE:    *w = SHT_NOTE_W; *h = SHT_NOTE_H; return;
        case ISL_PLAYING: *w = SHT_PLAY_W; *h = SHT_PLAY_H; return;
        case ISL_ACTIVITY:
            if (act_head(&a) && a.kind == SHUTTLE_TIMER) {
                *w = act_timer_w(&a);
                *h = SHT_TIMER_H;
            } else {
                *w = SHT_DL_W;
                *h = SHT_DL_H;
            }
            return;
        default:          *w = SHT_REST_W; *h = SHT_REST_H; return;
        }
    }
    switch (kind) {
    case ISL_VOLUME: *w = ISL_VOL_W;  *h = ISL_VOL_H;  break;
    case ISL_NOTE:   *w = ISL_NOTE_W; *h = ISL_NOTE_H; break;
    case ISL_PLAYING:
    case ISL_ACTIVITY: *w = ISL_PLAY_W; *h = ISL_PLAY_H; break;
    default:         *w = *h = ISL_PLAY_H;   /* shrinking to a dot, and gone */
    }
}

/* What a program says it plays (SYS64_NOW_PLAYING): the island shows
   play or pause for it, and sends it back to the window (WEV_MEDIA). One
   at a time - the last to say it plays. -1 = none. */
static int np_win = -1, np_owner = -1, np_state;
static char np_title[64];       /* what plays, when the program named it */
static uint32_t np_until;           /* paused: the island goes at this frame */

static struct window *np_window(void);

/* What it should be showing, and at what size */
static int island_want(int *w, int *h)
{
    int kind = ISL_NONE;
    struct activity a;
    if ((int32_t)(vol_until - frames) > 0 || isl_drag)
        kind = ISL_VOLUME;
    else if (note_riding() > 0)
        kind = ISL_NOTE;
    else if (act_head(&a))
        kind = ISL_ACTIVITY;
    else if (sound_who() >= 0 ||
             (np_window() && np_state == 2 && (int32_t)(np_until - frames) > 0))
        kind = ISL_PLAYING;        /* paused, it stays a while to play again */
    island_size(kind, w, h);
    return kind;
}

/* The top of a capsule h high: at the top of the screen, or under
   Weave on its thread above the loom (at the foot of the screen while
   the loom is away, over a full-screen window) */
static int isl_top(int h)
{
    if (!ui_weave)
        return ISL_TOP;
    return (dock_shown() ? tb_top() - SHT_LIFT : video_h() - LOOM_GAP) - h;
}

static void island_rect(int *x, int *y, int *w, int *h)
{
    *w = (isl_w16 + 8) / 16;
    *h = (isl_h16 + 8) / 16;
    *x = (video_w() - *w) / 2;
    *y = isl_top(*h);
}

static int island_hit(int mx, int my)
{
    int x, y, w, h;
    if (isl_alpha < 128)
        return 0;
    island_rect(&x, &y, &w, &h);
    return in_rect(mx, my, x, y, w, h);
}

static void spring(int *pos, int *vel, int target)
{
    /* A little under critical damping: it overshoots by a few per cent
       and settles in about a third of a second at 50 frames */
    *vel = *vel * 184 / 256 + (target - *pos) * 56 / 256;
    *pos += *vel;
    int d = target - *pos;
    if (d > -8 && d < 8 && *vel > -8 && *vel < 8) {
        *pos = target;
        *vel = 0;
    }
}

/* Once a frame, before it is drawn */
static void island_step(void)
{
    note_age();

    /* Whoever changed the loudness - a key, Settings, the shell - the
       island says so */
    int v = hda_volume(), m = hda_muted();
    if (isl_seen_vol >= 0 && (v != isl_seen_vol || m != isl_seen_mute)) {
        vol_until = frames + ISL_SHOW;
        isl_light = 0;
    }
    isl_seen_vol = v;
    isl_seen_mute = m;

    /* The brightness too, and at either end of it: the key was heard */
    int light = backlight_present();
    uint32_t moves = backlight_moves();
    if (light && isl_seen_light && moves != isl_light_moves) {
        vol_until = frames + ISL_SHOW;
        isl_light = 1;
    }
    isl_seen_light = light;
    isl_light_moves = moves;

    int tw, th, kind = island_want(&tw, &th);
    if (kind != ISL_NONE)
        isl_kind = kind;
    uint32_t motion = config_get_num("motion", 1);

    /* The motion is in time, not in frames: a desktop that misses
       frames while a program loads catches up with several steps,
       rather than growing the island in slow motion */
    uint32_t now_ticks = pit_ticks();
    int steps = (int)(now_ticks - isl_ticks) * FRAME_HZ / 100;
    isl_ticks = now_ticks;
    steps = steps < 1 ? 1 : steps > 25 ? 25 : steps;

    /* Out of nothing: from a dot of its small height - or, as the
       shuttle, out of its resting pill */
    int rest_w = ui_weave ? SHT_REST_W : ISL_PLAY_H;
    int rest_h = ui_weave ? SHT_REST_H : ISL_PLAY_H;
    if (isl_alpha == 0 && kind != ISL_NONE) {
        isl_w16 = rest_w * 16;
        isl_h16 = rest_h * 16;
        isl_vw16 = isl_vh16 = 0;
        steps = 1;
    }
    if (!motion) {
        isl_w16 = tw * 16;
        isl_h16 = th * 16;
        isl_alpha = kind != ISL_NONE ? 255 : 0;
    } else {
        for (int k = 0; k < steps; k++) {
            spring(&isl_w16, &isl_vw16, tw * 16);
            spring(&isl_h16, &isl_vh16, th * 16);
            if (kind != ISL_NONE)
                isl_alpha = isl_alpha + 64 > 255 ? 255 : isl_alpha + 64;
            else if (isl_w16 <= (rest_w + 8) * 16)
                isl_alpha = isl_alpha - 40 < 0 ? 0 : isl_alpha - 40;
        }
    }

    /* The level bars jump up at once and fall back slowly - a meter */
    uint8_t now[HDA_LEVELS];
    sound_levels(now);
    for (int q = 0; q < HDA_LEVELS; q++) {
        int fall = 24 * steps;
        isl_lev[q] = now[q] >= isl_lev[q] ? now[q]
                   : isl_lev[q] > fall ? (uint8_t)(isl_lev[q] - fall) : now[q];
    }
}

/* The window whose sound plays: what the program said plays, else the
   nearest window the playing task's parents have - a browser plays a
   page's sound through a web process of its own, which has none; -1 */
static int playing_win(void)
{
    int who = sound_who();
    struct window *np = np_window();
    if (who < 0 && np && np->title[0])  /* paused: nothing sounds */
        return (int)(np - wins);
    for (int pid = who, up = 0; pid > 0 && up < 4;
         pid = task_parent_of(pid), up++)
        for (int i = 0; i < MAX_WIN; i++)
            if (wins[i].used && wins[i].owner == pid && wins[i].title[0])
                return i;
    return -1;
}

/* The name of what is playing: its window's title, else its program's
   (Weft's window is named after its page) */
static void playing_name(char *out, int cap)
{
    int who = sound_who(), wi = playing_win();
    out[0] = 0;
    if (wi >= 0 && wi == np_win && np_window() && np_title[0]) {
        copy_cut(out, np_title, cap);
        return;
    }
    if (wi >= 0) {
        copy_cut(out, wins[wi].title, cap);
        return;
    }
    if (who < 0 || task_name_of(who, out, cap) < 0)
        copy_cut(out, locale_text("Playing"), cap);
}

/* The dye of what plays: its window's program's, else the accent */
static uint32_t playing_dye(void)
{
    int wi = playing_win();
    if (wi < 0)
        return L.accent;
    int art = launch_art_of(&wins[wi]);
    const char *wn = art >= 0 && art < ART_N ? weave_art[art] : 0;
    return wn ? weave_icon_dye(weave_icon_find(wn))
              : weave_letter_dye(wins[wi].title[0]);
}

/* A note's actions on the shuttle, from its right end: where each
   pill is (x, w) for a capsule at x. -> how many. */
static int sht_note_acts(const struct note *n, int x, int ax[2], int aw[2])
{
    int k = n->act[1][0] ? 2 : n->act[0][0] ? 1 : 0;
    int rx = x + SHT_NOTE_W - SHT_ACT_RIGHT;
    for (int i = k - 1; i >= 0; i--) {
        aw[i] = ui_font_width(UI_BOLD, SHT_ACT_PX, n->act[i]) + 2 * SHT_ACT_PAD;
        rx -= aw[i];
        ax[i] = rx;
        rx -= SHT_ACT_GAP;
    }
    return k;
}

/* The loudness' slider, where it lies along the capsule */
static int vol_bar_x(void)
{
    return ui_weave ? (video_w() - SHT_VOL_W) / 2 + SHT_BAR_X
                    : (video_w() - ISL_VOL_W) / 2 + ISL_BAR_X;
}
static int vol_bar_w(void) { return ui_weave ? SHT_BAR_W : ISL_BAR_W; }

/* Play or pause on the shuttle: the round button at its right end */
static int sht_btn_x(void)
{
    return (video_w() - SHT_PLAY_W) / 2 + SHT_PLAY_W - 8 - SHT_BTN;
}

/* The shuttle's contents, the capsule (x, y) of the size its kind
   takes; 'n' is the note riding, 'a' the activity */
static void draw_shuttle_in(int x, int y, int behind, const struct note *n,
                            const struct activity *a)
{
    uint32_t fg = L.menu_text, dim = L.dot, track = sht_track();
    char cut[96];

    if (isl_kind == ISL_NOTE) {
        /* who: an avatar of its program's dye with the sender's
           initial; then who and which thread, the line, and the actions
           at the right end, the first of them the accent's */
        uint32_t dye = note_dye(n);
        int ay = y + (SHT_NOTE_H - SHT_AVATAR) / 2;
        gfx_disc16((x + 12) * 16 + SHT_AVATAR * 8, ay * 16 + SHT_AVATAR * 8,
                   SHT_AVATAR * 8, dye, 255);
        char first[2] = { n->title[0] ? n->title[0] : '!', 0 };
        int fw = ui_font_width(UI_BOLD, 16, first);
        ui_font_text(UI_BOLD, 16, x + 12 + (SHT_AVATAR - fw) / 2,
                     ui_font_baseline_in(16, ay, SHT_AVATAR), first, 0xFFFFFF);
        int ax[2], aw[2], k = sht_note_acts(n, x, ax, aw);
        int ay2 = y + (SHT_NOTE_H - SHT_ACT_H) / 2;
        for (int i = 0; i < k; i++) {
            if (i == 0)
                gfx_rrect(ax[i], ay2, aw[i], SHT_ACT_H, SHT_ACT_H / 2,
                          L.accent, 255);
            else
                gfx_rring16(ax[i] * 16, ay2 * 16, aw[i] * 16, SHT_ACT_H * 16,
                            SHT_ACT_H * 8, 16, track, 255);
            ui_font_text(UI_BOLD, SHT_ACT_PX, ax[i] + SHT_ACT_PAD,
                         ui_font_baseline_in(SHT_ACT_PX, ay2, SHT_ACT_H),
                         n->act[i], i == 0 ? L.accent_text : fg);
        }
        int right = k ? ax[0] - 12 : x + SHT_NOTE_W - 18;
        char top[80];
        int at = 0;
        copy_cut(top, n->title, sizeof(top));
        while (top[at])
            at++;
        if (strcmp(n->title, n->from) && at < 40) {
            copy_cut(top + at, " \xC2\xB7 ", sizeof(top) - at);
            while (top[at])
                at++;
            copy_cut(top + at, n->from, sizeof(top) - at);
        }
        int room = right - (x + SHT_TEXT_X);
        if (behind > 0) {                /* "+2": more riding behind it */
            char more[8] = "+";
            cat_num(more, 1, (uint32_t)behind);
            int mw = ui_font_width(UI_BOLD, 12, more);
            ui_font_text(UI_BOLD, 12, right - mw, y + SHT_LINE1_Y, more, dim);
            room -= mw + 8;
        }
        ui_font_text(UI_SANS, 12, x + SHT_TEXT_X, y + SHT_LINE1_Y,
                     fit_text(top, UI_SANS, 12, room, cut, sizeof(cut)), dim);
        const char *line = n->body[0] ? n->body : n->title;
        ui_font_text(UI_BOLD, 14, x + SHT_TEXT_X, y + SHT_LINE2_Y,
                     fit_text(line, UI_BOLD, 14, right - (x + SHT_TEXT_X), cut,
                              sizeof(cut)), fg);
        return;
    }

    if (isl_kind == ISL_VOLUME) {
        int muted = !isl_light && hda_muted();
        int v = isl_light ? backlight_level() : hda_volume();
        int cy = y + SHT_VOL_H / 2;
        if (isl_light)
            sun(x + SHT_VOL_PAD + 9, cy, v, fg);
        else
            weave_glyph_draw(gfx_current(), weave_icon_find("g-sound"),
                             x + SHT_VOL_PAD, cy - 9, 18, muted ? dim : fg,
                             40);
        int bx = x + SHT_BAR_X;
        gfx_stitch(bx, cy - 1, SHT_BAR_W, 2, 3, track, 255);
        int fill = muted ? 0 : v * SHT_BAR_W / 100;
        if (fill > 0)
            gfx_rrect(bx, cy - 2, fill, 4, 2, L.accent, 255);
        gfx_disc16((bx + fill) * 16, cy * 16, 7 * 16,
                   theme_dark ? 0xFFFFFF : L.accent, 255);
        char t[16];
        if (muted)
            copy_cut(t, locale_text("Off"), sizeof(t));
        else
            t[put_num(t, v)] = 0;
        ui_font_text(UI_BOLD, 13,
                     x + SHT_VOL_W - SHT_VOL_PAD - ui_font_width(UI_BOLD, 13, t),
                     ui_font_baseline_in(13, y, SHT_VOL_H), t, fg);
        return;
    }

    if (isl_kind == ISL_ACTIVITY) {
        uint32_t dye = act_dye(a);
        char count[16];
        act_count(a, count);
        if (a->kind == SHUTTLE_TIMER) {
            /* a ring that empties as the time runs out, the title, and
               what is left in the timer's colour */
            int cx = (x + 8) * 16 + SHT_RING * 8, cy = y * 16 + SHT_TIMER_H * 8;
            gfx_circle16(cx, cy, 11 * 16, 48, track, 255);
            int left = (int32_t)(a->at - frames) > 0 ? (int)(a->at - frames) : 0;
            int whole = a->total > 0 ? a->total * FRAME_HZ : 1;
            int k1 = (left * 24 + whole - 1) / whole;
            if (k1 > 24)
                k1 = 24;
            if (k1 > 0)
                arc16(cx, cy, 11 * 16, 0, k1, 48, dye);
            int tx = x + 8 + SHT_RING + 12;
            int base = ui_font_baseline_in(15, y, SHT_TIMER_H);
            ui_font_text(UI_BOLD, 13, tx, base, a->title, fg);
            tx += ui_font_width(UI_BOLD, 13, a->title) + 12;
            ui_font_text(UI_BOLD, 15, tx, base, count, dye);
            return;
        }
        /* a download or a call: a disc of its colour, its title over a
           bar of how far it has come (or the line), and the count */
        int dx = x + 12, dy = y + (SHT_DL_H - 28) / 2;
        int dcx = dx * 16 + 14 * 16, dcy = dy * 16 + 14 * 16;
        gfx_disc16(dcx, dcy, 14 * 16, dye, 255);
        if (a->kind == SHUTTLE_PROGRESS) {      /* an arrow down */
            gfx_line16(dcx, dcy - 6 * 16, dcx, dcy + 5 * 16, 40, 0xFFFFFF, 255);
            gfx_line16(dcx - 5 * 16, dcy, dcx, dcy + 5 * 16, 40, 0xFFFFFF, 255);
            gfx_line16(dcx + 5 * 16, dcy, dcx, dcy + 5 * 16, 40, 0xFFFFFF, 255);
        } else {
            char first[2] = { a->title[0] ? a->title[0] : '?', 0 };
            int fw = ui_font_width(UI_BOLD, 13, first);
            ui_font_text(UI_BOLD, 13, dx + 14 - fw / 2,
                         ui_font_baseline_in(13, dy, 28), first, 0xFFFFFF);
        }
        int tx = x + SHT_DL_X, right = x + SHT_DL_W - 18;
        int cw = count[0] ? ui_font_width(UI_BOLD, 13, count) : 0;
        if (a->kind == SHUTTLE_PROGRESS) {
            ui_font_text(UI_BOLD, 12, tx, y + 20,
                         fit_text(a->title, UI_BOLD, 12, right - tx - cw - 10,
                                  cut, sizeof(cut)), fg);
            if (cw)
                ui_font_text(UI_SANS, 12, right - cw, y + 20, count, dim);
            int bw = right - tx;
            gfx_stitch(tx, y + 31, bw, 2, 3, track, 255);
            if (a->value > 0)
                gfx_rrect(tx, y + 30, bw * a->value / 100, 4, 2, dye, 255);
        } else {
            int room = right - tx - cw - 12;
            ui_font_text(UI_BOLD, 13, tx, y + 21,
                         fit_text(a->title, UI_BOLD, 13, room, cut, sizeof(cut)),
                         fg);
            ui_font_text(UI_SANS, 11, tx, y + 37,
                         fit_text(a->sub, UI_SANS, 11, room, cut, sizeof(cut)),
                         dim);
            ui_font_text(UI_BOLD, 13, right - cw,
                         ui_font_baseline_in(13, y, SHT_DL_H), count, dye);
        }
        return;
    }

    /* Playing: a disc of its program's colour, what plays over whose it
       is, the levels in that colour and a round button to play or
       pause it, when the program said what it plays */
    uint32_t dye = playing_dye();
    int cy = y + SHT_PLAY_H / 2;
    gfx_disc16((x + 10) * 16 + SHT_ART * 8, cy * 16, SHT_ART * 8, dye, 255);
    for (int r = -SHT_ART / 2 + 3; r < SHT_ART / 2; r += 6)
        gfx_fill(x + 10 + 6, cy + r, SHT_ART - 12, 2, 0xFFFFFF, 50);
    int right = x + SHT_PLAY_W - 18;
    if (np_window()) {
        int bx = sht_btn_x(), by = cy - SHT_BTN / 2;
        uint32_t knob = theme_dark ? NIGHT_BAR_TEXT : LINEN_BAR_TEXT;
        gfx_disc16(bx * 16 + SHT_BTN * 8, cy * 16, SHT_BTN * 8, knob, 255);
        int gx = bx + SHT_BTN / 2;
        if (np_state == 1) {
            gfx_rrect(gx - 5, by + 11, 4, 14, 1, sht_bg(), 255);
            gfx_rrect(gx + 1, by + 11, 4, 14, 1, sht_bg(), 255);
        } else {
            for (int i = 0; i <= 10; i++) {
                int half = (7 * (10 - i) + 5) / 10;
                gfx_fill(gx - 4 + i, cy - half, 1, 2 * half + 1, sht_bg(), 255);
            }
        }
        right = bx - 12;
    }
    int lev_w = HDA_LEVELS * 3 + (HDA_LEVELS - 1) * 3;
    int lx = right - lev_w;
    for (int q = 0; q < HDA_LEVELS; q++) {
        int bh = 6 + 12 * isl_lev[q] / 255;
        gfx_rrect(lx + q * 6, cy + 9 - bh, 3, bh, 1, dye, 255);
    }
    char name[64], who[24] = "";
    playing_name(name, sizeof(name));
    int wi = playing_win();
    if (wi >= 0)
        app_name_of(wi, who, sizeof(who));
    int tx = x + 10 + SHT_ART + 12, room = lx - 12 - tx;
    ui_font_text(UI_BOLD, 13, tx, y + 23,
                 fit_text(name, UI_BOLD, 13, room, cut, sizeof(cut)), fg);
    ui_font_text(UI_SANS, 11, tx, y + 39,
                 fit_text(who[0] ? who : locale_text("Playing"), UI_SANS, 11,
                          room, cut, sizeof(cut)), dim);
}

static void draw_island(void)
{
    island_step();
    if (isl_alpha == 0)
        return;
    int x, y, w, h;
    island_rect(&x, &y, &w, &h);
    int a = isl_alpha;

    struct note n;
    struct activity act;
    int behind = 0, have_note = 0, have_act = 0;
    if (isl_kind == ISL_NOTE)
        have_note = note_head(&n, &behind, 0);
    if (isl_kind == ISL_ACTIVITY)
        have_act = act_head(&act);

    if (ui_weave) {
        /* the thread down to the loom, in the colour of whose it is -
           over the capsule's shadow, which would darken it */
        uint32_t dye = have_note ? note_dye(&n) : have_act ? act_dye(&act)
                     : isl_kind == ISL_PLAYING ? playing_dye() : L.accent;
        int r = isl_kind == ISL_NOTE && h / 2 > SHT_NOTE_R ? SHT_NOTE_R : h / 2;
        gfx_shadow(x, y, w, h, r, 18, (theme_dark ? 130 : 70) * a / 255, 8);
        if (dock_shown() && y + h < tb_top())
            gfx_fill(video_w() / 2 - 1, y + h, 2, tb_top() - (y + h), dye, a);
        gfx_rrect(x, y, w, h, r, sht_bg(), a);
        int urgent = have_note && n.weight == NOTE_URGENT;
        gfx_rring16(x * 16, y * 16, w * 16, h * 16, r * 16,
                    urgent ? SHT_URGENT_T * 16 : 16,
                    urgent ? madder() : sht_line(), a);
    } else {
        gfx_shadow(x, y, w, h, h / 2, 12, (theme_dark ? 160 : 100) * a / 255, 3);
        gfx_rrect(x, y, w, h, h / 2, ISL_BG, a);
    }

    /* The contents only once the size has (nearly) come: a slider
       squeezed into a growing capsule would be drawn over its ends */
    int kw, kh;
    island_size(isl_kind, &kw, &kh);
    int dw = w - kw, dh = h - kh;
    if (dw < -2 || dw > 6 || dh < -2 || dh > 3 || a < 255)
        return;
    x = (video_w() - kw) / 2;
    y = isl_top(kh);
    if (isl_kind == ISL_NOTE && !note_head(&n, &behind, 1))
        return;
    if (isl_kind == ISL_ACTIVITY && !have_act)
        return;

    if (ui_weave) {
        draw_shuttle_in(x, y, behind, &n, &act);
        return;
    }

    if (isl_kind == ISL_NOTE) {
        /* Who it is from: the sender's initial, on the accent */
        int iy = y + (ISL_NOTE_H - ISL_NOTE_ICON) / 2;
        gfx_rrect(x + ISL_NOTE_ICON_X, iy, ISL_NOTE_ICON, ISL_NOTE_ICON, 8,
                  L.accent, 255);
        char first[2] = { n.title[0] ? n.title[0] : '!', 0 };
        int fw = ui_font_width(UI_BOLD, 15, first);
        ui_font_text(UI_BOLD, 15, x + ISL_NOTE_ICON_X + (ISL_NOTE_ICON - fw) / 2,
                     ui_font_baseline_in(15, iy, ISL_NOTE_ICON), first,
                     L.accent_text);
        /* "+2": more behind it, at the right end */
        char more[8] = "";
        int mw = 0;
        if (behind > 0) {
            more[0] = '+';
            cat_num(more, 1, (uint32_t)behind);
            mw = ui_font_width(UI_BOLD, ISL_NOTE_PX, more);
            ui_font_text(UI_BOLD, ISL_NOTE_PX, x + ISL_NOTE_W - ISL_MORE_RIGHT - mw,
                         y + ISL_NOTE_TITLE_Y, more, ISL_DIM);
        }
        char cut[sizeof(n.body) + 4];
        int room = ISL_NOTE_W - ISL_NOTE_TEXT_X - ISL_MORE_RIGHT -
                   (mw ? mw + 8 : 0);
        ui_font_text(UI_BOLD, ISL_NOTE_PX, x + ISL_NOTE_TEXT_X,
                     y + ISL_NOTE_TITLE_Y,
                     fit_text(n.title, UI_BOLD, ISL_NOTE_PX, room, cut,
                              sizeof(cut)), ISL_FG);
        room = ISL_NOTE_W - ISL_NOTE_TEXT_X - ISL_MORE_RIGHT;
        ui_font_text(UI_SANS, ISL_NOTE_PX, x + ISL_NOTE_TEXT_X,
                     y + ISL_NOTE_BODY_Y,
                     fit_text(n.body, UI_SANS, ISL_NOTE_PX, room, cut,
                              sizeof(cut)), ISL_DIM);
        return;
    }

    if (isl_kind == ISL_VOLUME) {
        int muted = !isl_light && hda_muted();
        int v = isl_light ? backlight_level() : hda_volume();
        int cy = y + h / 2;
        if (isl_light)
            sun(x + ISL_ICON_X, cy, v, ISL_FG);
        else
            speaker(x + ISL_ICON_X, cy, muted, v, ISL_FG);
        int bx = x + ISL_BAR_X, by = cy - ISL_BAR_H / 2;
        gfx_rrect(bx, by, ISL_BAR_W, ISL_BAR_H, ISL_BAR_H / 2, ISL_FG, 70);
        int fill = muted ? 0 : v * ISL_BAR_W / 100;
        if (fill > 0)
            gfx_rrect(bx, by, fill, ISL_BAR_H, ISL_BAR_H / 2, ISL_FG, 255);
        char t[16];
        if (muted)
            copy_cut(t, locale_text("Off"), sizeof(t));
        else
            cat(t, cat_num(t, 0, (uint32_t)v), "%");
        ui_font_text(UI_BOLD, ISL_PX, x + ISL_TEXT_X,
                     ui_font_baseline_in(ISL_PX, y, ISL_VOL_H), t, ISL_FG);
        return;
    }

    if (isl_kind == ISL_ACTIVITY) {
        /* what a program has going on: its title, and the count in the
           accent at the right end */
        char count[16], cut[48];
        act_count(&act, count);
        int cw = ui_font_width(UI_BOLD, ISL_PX, count);
        int base = ui_font_baseline_in(ISL_PX, y, ISL_PLAY_H);
        ui_font_text(UI_BOLD, ISL_PX, x + ISL_PLAY_W - ISL_LEV_RIGHT - cw, base,
                     count, L.accent);
        ui_font_text(UI_SANS, ISL_PX, x + ISL_NAME_X, base,
                     fit_text(act.title, UI_SANS, ISL_PX,
                              ISL_PLAY_W - ISL_NAME_X - ISL_LEV_RIGHT - cw - 12,
                              cut, sizeof(cut)), ISL_FG);
        return;
    }

    /* Playing: its name, and how loud what it plays is - in the
       accent, a quarter of the latest block a bar */
    int lev_w = HDA_LEVELS * ISL_LEV_W + (HDA_LEVELS - 1) * ISL_LEV_GAP;
    int lx = x + ISL_PLAY_W - ISL_LEV_RIGHT - lev_w;
    for (int q = 0; q < HDA_LEVELS; q++) {
        int bh = ISL_LEV_MIN + (ISL_LEV_MAX - ISL_LEV_MIN) * isl_lev[q] / 255;
        gfx_rrect(lx + q * (ISL_LEV_W + ISL_LEV_GAP), y + (h - bh) / 2,
                  ISL_LEV_W, bh, ISL_LEV_W / 2, L.accent, 255);
    }
    char name[64], cut[72];
    playing_name(name, sizeof(name));
    int room = lx - 12 - (x + ISL_NAME_X);
    if (np_window()) {
        /* play or pause, for what the program said it plays: two bars
           while it plays, a triangle while it is paused */
        int bx = lx - ISL_NP_GAP - ISL_NP_W, cy = y + h / 2;
        if (np_state == 1) {
            gfx_rrect(bx + 7, cy - 6, 3, 12, 1, ISL_FG, 255);
            gfx_rrect(bx + 14, cy - 6, 3, 12, 1, ISL_FG, 255);
        } else {
            /* filled a column at a time, its edges drawn smooth over it */
            for (int i = 0; i <= 9; i++) {
                int half = (6 * (9 - i) + 4) / 9;
                gfx_fill(bx + 8 + i, cy - half, 1, 2 * half + 1, ISL_FG, 255);
            }
            gfx_line16((bx + 8) * 16, (cy - 6) * 16, (bx + 8) * 16,
                       (cy + 6) * 16, 24, ISL_FG, 255);
            gfx_line16((bx + 8) * 16, (cy - 6) * 16, (bx + 17) * 16, cy * 16,
                       24, ISL_FG, 255);
            gfx_line16((bx + 8) * 16, (cy + 6) * 16, (bx + 17) * 16, cy * 16,
                       24, ISL_FG, 255);
        }
        room = bx - 8 - (x + ISL_NAME_X);
    }
    ui_font_text(UI_SANS, ISL_PX, x + ISL_NAME_X,
                 ui_font_baseline_in(ISL_PX, y, ISL_PLAY_H),
                 fit_text(name, UI_SANS, ISL_PX, room, cut, sizeof(cut)),
                 ISL_FG);
}

/* The slider: the loudness, or the brightness, where the pointer is
   along it */
static void island_set_from(int mx)
{
    int v = (mx - vol_bar_x()) * 100 / vol_bar_w();
    v = v < 0 ? 0 : v > 100 ? 100 : v;
    if (isl_light) {
        if (v != backlight_level())
            backlight_set(v);
    } else if (v != hda_volume() || hda_muted()) {
        hda_set_volume(v);
        hda_set_mute(0);
    }
    vol_until = frames + ISL_SHOW;
}

/* The pointer and the island: the wheel over it, a press on the
   speaker or the slider. 1 = it took the input. */
static int island_wheel(int mx, int my, int notches)
{
    if (!island_hit(mx, my))
        return 0;
    if (isl_light && isl_kind == ISL_VOLUME) {
        backlight_set(backlight_level() + 5 * notches);
    } else {
        hda_set_volume(hda_volume() + 5 * notches);
        hda_set_mute(0);
        hda_remember();
        isl_light = 0;
    }
    vol_until = frames + ISL_SHOW;
    return 1;
}

static void threads_show(const char *from);

/* A window brought to the front, from wherever it is */
static void bring_up(int i)
{
    struct window *w = &wins[i];
    if (w->desk != cur_desk)
        desk_switch(w->desk);
    if (w->minimized)
        anim_start(i, ANIM_RESTORE);
    w->minimized = 0;
    focus_idx = i;
    raise_win(i);
}

static int island_press(int mx, int my)
{
    if (!island_hit(mx, my))
        return 0;
    if (isl_kind == ISL_NOTE) {
        struct note n;
        int behind;
        if (!note_head(&n, &behind, 0))
            return 1;
        if (ui_weave) {
            /* an action answers it, back in its program; anywhere else
               opens it where it now waits, in Threads */
            int x = (video_w() - SHT_NOTE_W) / 2;
            int ay = isl_top(SHT_NOTE_H) + (SHT_NOTE_H - SHT_ACT_H) / 2;
            int ax[2], aw[2], k = sht_note_acts(&n, x, ax, aw);
            for (int i = 0; i < k; i++)
                if (in_rect(mx, my, ax[i], ay, aw[i], SHT_ACT_H)) {
                    note_answer(n.id, i + 1, 1);
                    return 1;
                }
            note_untie(n.id);
            threads_show(n.from);
            return 1;
        }
        note_untie(n.id);                /* read: away with it */
        return 1;
    }
    if (isl_kind == ISL_ACTIVITY) {      /* to the program it is going on in */
        struct activity a;
        if (act_head(&a))
            bring_up(a.win);
        return 1;
    }
    if (isl_kind != ISL_VOLUME) {        /* what is playing -> how loud */
        struct window *np = np_window();
        int bx, bw;
        if (ui_weave) {
            bx = sht_btn_x();
            bw = SHT_BTN;
        } else {
            int lev_w = HDA_LEVELS * ISL_LEV_W + (HDA_LEVELS - 1) * ISL_LEV_GAP;
            bx = (video_w() - ISL_PLAY_W) / 2 + ISL_PLAY_W - ISL_LEV_RIGHT -
                 lev_w - ISL_NP_GAP - ISL_NP_W;
            bw = ISL_NP_W;
        }
        if (np && mx >= bx && mx < bx + bw) {
            /* ... except on play or pause: that goes to the program,
               which says back what it does now */
            win_enqueue(np, WEV_MEDIA, 0, 0, np_state == 1 ? 2 : 1);
            return 1;
        }
        isl_light = 0;
        vol_until = frames + ISL_SHOW;
        return 1;
    }
    int vh = ui_weave ? SHT_VOL_H : ISL_VOL_H;
    int cy = isl_top(vh) + vh / 2;
    if (mx < vol_bar_x() - ISL_GRAB / 2) {
        if (!isl_light) {
            hda_set_mute(!hda_muted());
            hda_remember();
        }
        vol_until = frames + ISL_SHOW;
    } else if (my >= cy - ISL_GRAB && my <= cy + ISL_GRAB) {
        isl_drag = 1;
        island_set_from(mx);
    }
    return 1;
}

/* Every frame: a held slider follows the pointer, and a pointer
   resting on the island keeps it open */
static void island_pointer(int mx, int my, int pressed)
{
    if (isl_drag) {
        if (pressed) {
            island_set_from(mx);
        } else {
            isl_drag = 0;
            if (!isl_light)
                hda_remember();
        }
    } else if (isl_kind == ISL_VOLUME && island_hit(mx, my) &&
               (int32_t)(vol_until - frames) > 0) {
        vol_until = frames + ISL_SHOW;
    }
}

/* --- Threads: the notes that wait (Weave) ------------------------------------
 *
 * docs/weave/canvas/Notify.dc.html: a panel above the loom's right end,
 * opened from the clock, where a note waits once it has ridden the
 * shuttle - or at once, a Quiet one. Each program's notes hang on a
 * thread of their own, in its dye: a card with its knot, its name and
 * how many; opened, the notes on it, newest first, then the newest's
 * actions and Mark read. At the top Quiet - nothing but Urgent rides
 * the shuttle while it is on - and Clear all.
 *
 * What is drawn is also what is clicked: drawing a frame lists where
 * each thing it drew can be clicked, and a click looks there.
 */
enum { TH_PANEL, TH_QUIET, TH_CLEAR, TH_THREAD, TH_ITEM, TH_ACTION, TH_READ };
#define THR_HITS   48
#define THR_GROUPS 12

struct thr_hit { int kind, x, y, w, h, id, arg; };
static struct thr_hit thr_hits[THR_HITS];
static int thr_nhits;
static char thr_open[24];                /* the thread opened, by its name */
static char thr_names[THR_GROUPS][24];   /* the threads drawn, in order */
static struct note thr_snap[NOTE_KEPT];  /* what waits, as this frame saw it */

static void thr_hit(int kind, int x, int y, int w, int h, int id, int arg)
{
    if (thr_nhits < THR_HITS)
        thr_hits[thr_nhits++] = (struct thr_hit){ kind, x, y, w, h, id, arg };
}

static void thr_geom(int *x, int *y, int *w, int *h)
{
    *w = THR_W;
    *x = video_w() - LOOM_SIDE - THR_W;
    *y = THR_GAP;
    *h = (dock_shown() ? tb_top() : video_h()) - 12 - *y;
}

/* Opens Threads with one thread open - the given one, or the newest's */
static void threads_show(const char *from)
{
    search_close();
    menu_open = 0;
    context_open = 0;
    loom_view = 0;
    stat_open = STAT_NONE;
    if (from && from[0]) {
        copy_cut(thr_open, from, sizeof(thr_open));
    } else {
        thr_open[0] = 0;
        irqflags_t fl = spin_lock_irq(&note_lock);
        for (int i = 0; i < note_n; i++)
            if (!notes[i].riding) {
                copy_cut(thr_open, notes[i].from, sizeof(thr_open));
                break;
            }
        spin_unlock_irq(&note_lock, fl);
    }
    threads_open = 1;
}

/* How long ago, as a thread says it: "now", "4 min", "2 h" */
static void thr_when(uint32_t came, char *out)
{
    uint32_t s = pit_ticks() / 100 - came;
    int n;
    if (s < 60) {
        copy_cut(out, locale_text("now"), 12);
        return;
    }
    if (s < 3600) {
        n = put_num(out, (int)(s / 60));
        copy_cut(out + n, " min", 8);
    } else {
        n = put_num(out, (int)(s / 3600));
        copy_cut(out + n, " h", 8);
    }
}

/* A button of the panel: a pill of the accent (first) or a line round it */
static int thr_button(int x, int y, const char *label, int first)
{
    int w = ui_font_width(UI_BOLD, 12, label) + 24;
    if (first)
        gfx_rrect(x, y, w, THR_BTN_H, 8, L.accent, 255);
    else
        gfx_rring16(x * 16, y * 16, w * 16, THR_BTN_H * 16, 8 * 16, 16,
                    L.win_line, 255);
    ui_font_text(UI_BOLD, 12, x + 12, ui_font_baseline_in(12, y, THR_BTN_H),
                 label, first ? L.accent_text : L.menu_text);
    return w;
}

static void draw_threads(void)
{
    thr_nhits = 0;
    if (threads_open && (!ui_weave || locked))
        threads_open = 0;
    if (!threads_open)
        return;
    int x, y, w, h;
    thr_geom(&x, &y, &w, &h);
    uint32_t fg = L.menu_text, dim = L.dot;
    uint32_t card = theme_dark ? NIGHT_THR_CARD : LINEN_THR_CARD;
    char cut[96];

    gfx_shadow(x, y, w, h, THR_R, 26, L.shadow_a, 12);
    gfx_rrect(x, y, w, h, THR_R, L.win_bg, 255);
    gfx_rring16(x * 16, y * 16, w * 16, h * 16, THR_R * 16, 16, L.win_line, 255);
    gfx_fill(x + THR_R, y, w - 2 * THR_R, SELVEDGE_H, L.accent, 255);
    thr_hit(TH_PANEL, x, y, w, h, 0, 0);

    /* what waits, as it is now */
    int n = 0;
    irqflags_t fl = spin_lock_irq(&note_lock);
    for (int i = 0; i < note_n; i++)
        if (!notes[i].riding)
            thr_snap[n++] = notes[i];
    spin_unlock_irq(&note_lock, fl);

    /* the title, Quiet and Clear all */
    int hy = y + SELVEDGE_H + 14;
    ui_font_text(UI_BOLD, THR_TITLE_PX, x + 16, hy + 20,
                 locale_text("Threads"), fg);
    int rx = x + w - 16;
    if (n) {
        const char *clr = locale_text("Clear all");
        int cw = ui_font_width(UI_SANS, THR_PILL_PX, clr) + 20;
        rx -= cw;
        ui_font_text(UI_SANS, THR_PILL_PX, rx + 10,
                     ui_font_baseline_in(THR_PILL_PX, hy, THR_PILL_H), clr, dim);
        thr_hit(TH_CLEAR, rx, hy, cw, THR_PILL_H, 0, 0);
        rx -= 8;
    }
    const char *qt = locale_text("Quiet");
    int qw = 10 + 8 + 6 + ui_font_width(UI_BOLD, THR_PILL_PX, qt) + 10;
    rx -= qw;
    if (quiet_on)
        gfx_rrect(rx, hy, qw, THR_PILL_H, THR_PILL_H / 2, THR_QUIET_DYE, 64);
    gfx_rring16(rx * 16, hy * 16, qw * 16, THR_PILL_H * 16, THR_PILL_H * 8, 16,
                quiet_on ? THR_QUIET_DYE : L.win_line, 255);
    int dcx = (rx + 10) * 16 + 4 * 16, dcy = hy * 16 + THR_PILL_H * 8;
    if (quiet_on)
        gfx_disc16(dcx, dcy, 4 * 16, THR_QUIET_DYE, 255);
    else
        gfx_circle16(dcx, dcy, 3 * 16, 32, THR_QUIET_DYE, 255);
    ui_font_text(UI_BOLD, THR_PILL_PX, rx + 24,
                 ui_font_baseline_in(THR_PILL_PX, hy, THR_PILL_H), qt, fg);
    thr_hit(TH_QUIET, rx, hy, qw, THR_PILL_H, 0, 0);

    int cy = y + THR_HEAD_H;
    if (quiet_on) {
        gfx_rrect(x + 16, cy, w - 32, THR_BANNER_H - 8, 10, THR_QUIET_DYE, 36);
        ui_font_text(UI_SANS, 12, x + 28,
                     ui_font_baseline_in(12, cy, THR_BANNER_H - 8),
                     locale_text("Quiet: only Urgent rides the shuttle."), fg);
        cy += THR_BANNER_H;
    }
    if (!n) {
        const char *none = locale_text("Nothing waits.");
        ui_font_text(UI_SANS, 13, x + (w - ui_font_width(UI_SANS, 13, none)) / 2,
                     cy + 30, none, dim);
        return;
    }

    /* the threads, the one with the newest note first */
    int groups = 0;
    for (int i = 0; i < n && groups < THR_GROUPS; i++) {
        int seen = 0;
        for (int g = 0; g < groups; g++)
            seen |= !strcmp(thr_names[g], thr_snap[i].from);
        if (!seen)
            copy_cut(thr_names[groups++], thr_snap[i].from,
                     sizeof(thr_names[0]));
    }
    int cx = x + THR_PAD, cw = w - 2 * THR_PAD;
    for (int g = 0; g < groups; g++) {
        int idx[THR_ITEMS], items = 0, count = 0, with_acts = -1;
        for (int i = 0; i < n; i++) {
            if (strcmp(thr_snap[i].from, thr_names[g]))
                continue;
            count++;
            if (items < THR_ITEMS)
                idx[items++] = i;
            if (with_acts < 0 && thr_snap[i].act[0][0])
                with_acts = i;
        }
        int open = !strcmp(thr_names[g], thr_open);
        int ch = THR_ROW_H + (open ? items * THR_ITEM_H + THR_FOOT_H : 0);
        if (cy + ch > y + h - THR_PAD)
            break;                       /* no room for the rest */
        uint32_t dye = note_dye(&thr_snap[idx[0]]);
        gfx_rrect(cx, cy, cw, ch, THR_CARD_R, card, 255);
        gfx_rring16(cx * 16, cy * 16, cw * 16, ch * 16, THR_CARD_R * 16, 16,
                    open ? dye : L.win_line, 255);

        /* its line: the knot, the name, how many, which way it opens */
        int kcx = (cx + 12) * 16 + THR_KNOT * 8, kcy = cy * 16 + THR_ROW_H * 8;
        gfx_disc16(kcx, kcy, THR_KNOT * 8, dye, 255);
        if (!open)
            gfx_disc16(kcx, kcy, (THR_KNOT - 4) * 8, card, 255);
        int nb = ui_font_baseline_in(THR_NAME_PX, cy, THR_ROW_H);
        char cnt[16];
        int k = put_num(cnt, count);
        copy_cut(cnt + k, count == 1 ? " note" : " notes", 8);
        int cntw = ui_font_width(UI_BOLD, 11, cnt);
        int chx = cx + cw - 12 - 10;
        ui_font_text(UI_BOLD, 11, chx - 10 - cntw, nb, cnt, dim);
        ui_font_text(UI_BOLD, THR_NAME_PX, cx + 12 + THR_KNOT + 10, nb,
                     fit_text(thr_names[g], UI_BOLD, THR_NAME_PX,
                              chx - 20 - cntw - (cx + 36), cut, sizeof(cut)),
                     fg);
        int vy = cy + THR_ROW_H / 2, up = open ? -1 : 1;
        gfx_line16(chx * 16, (vy - 2 * up) * 16, (chx + 5) * 16,
                   (vy + 3 * up) * 16, 32, dim, 255);
        gfx_line16((chx + 5) * 16, (vy + 3 * up) * 16, (chx + 10) * 16,
                   (vy - 2 * up) * 16, 32, dim, 255);
        thr_hit(TH_THREAD, cx, cy, cw, THR_ROW_H, g, 0);

        if (open) {
            /* the notes on its thread, each tied on with a knot */
            gfx_fill(cx + 18, cy + THR_ROW_H, 2, items * THR_ITEM_H - 10, dye,
                     230);
            for (int i = 0; i < items; i++) {
                const struct note *t = &thr_snap[idx[i]];
                int iy = cy + THR_ROW_H + i * THR_ITEM_H;
                gfx_disc16((cx + 19) * 16, (iy + 10) * 16, 5 * 16, dye, 255);
                gfx_disc16((cx + 19) * 16, (iy + 10) * 16, 3 * 16, card, 255);
                char when[16];
                thr_when(t->came, when);
                int ww = ui_font_width(UI_SANS, 12, when);
                int tx = cx + THR_ITEM_X, right = cx + cw - 12;
                ui_font_text(UI_SANS, 12, right - ww, iy + 15, when, dim);
                ui_font_text(UI_SANS, 12, tx, iy + 15,
                             fit_text(t->title, UI_SANS, 12,
                                      right - ww - 10 - tx, cut, sizeof(cut)),
                             dim);
                ui_font_text(UI_BOLD, 13, tx, iy + 34,
                             fit_text(t->body[0] ? t->body : t->title, UI_BOLD,
                                      13, right - tx, cut, sizeof(cut)), fg);
                thr_hit(TH_ITEM, cx, iy, cw, THR_ITEM_H, t->id, 0);
            }
            /* the newest's actions, and Mark read at the right */
            int fy = cy + THR_ROW_H + items * THR_ITEM_H;
            int bx = cx + THR_ITEM_X;
            if (with_acts >= 0)
                for (int a = 0; a < 2 && thr_snap[with_acts].act[a][0]; a++) {
                    int bw = thr_button(bx, fy, thr_snap[with_acts].act[a], a == 0);
                    thr_hit(TH_ACTION, bx, fy, bw, THR_BTN_H,
                            thr_snap[with_acts].id, a + 1);
                    bx += bw + 8;
                }
            const char *mr = locale_text("Mark read");
            int mw = ui_font_width(UI_BOLD, 12, mr) + 24;
            thr_button(cx + cw - 12 - mw, fy, mr, 0);
            thr_hit(TH_READ, cx + cw - 12 - mw, fy, mw, THR_BTN_H, g, 0);
        }
        cy += ch + THR_CARD_GAP;
    }
}

/* Every note waiting on a thread (or on all of them, from = 0) gone */
static void notes_clear(const char *from)
{
    irqflags_t fl = spin_lock_irq(&note_lock);
    for (int i = note_n - 1; i >= 0; i--)
        if (!notes[i].riding && (!from || !strcmp(notes[i].from, from)))
            note_drop_at(i);
    spin_unlock_irq(&note_lock, fl);
}

/* A press while Threads is open: on it, what it was on; anywhere else
   puts it away. 1 = the press was the panel's. */
static int threads_click(int mx, int my)
{
    if (!threads_open)
        return 0;
    for (int i = thr_nhits - 1; i >= 0; i--) {
        struct thr_hit *t = &thr_hits[i];
        if (!in_rect(mx, my, t->x, t->y, t->w, t->h))
            continue;
        switch (t->kind) {
        case TH_QUIET:
            quiet_on = !quiet_on;
            break;
        case TH_CLEAR:
            notes_clear(0);
            break;
        case TH_THREAD:
            if (!strcmp(thr_open, thr_names[t->id]))
                thr_open[0] = 0;
            else
                copy_cut(thr_open, thr_names[t->id], sizeof(thr_open));
            break;
        case TH_ITEM: {                  /* opened: its program comes up */
            int wi = note_answer(t->id, 0, 1);
            if (wi >= 0) {
                threads_open = 0;
                bring_up(wi);
            }
            break;
        }
        case TH_ACTION:
            note_answer(t->id, t->arg, 1);
            break;
        case TH_READ:
            notes_clear(thr_names[t->id]);
            break;
        }
        return 1;
    }
    threads_open = 0;
    return 1;
}

static int threads_key(char c)
{
    if (!threads_open || c != 27)
        return 0;
    threads_open = 0;
    return 1;
}

/* --- About ThreadOS: what this machine is, on a card ------------------- */

static int cat(char *d, int at, const char *s)
{
    while (*s && at < 63)
        d[at++] = *s++;
    d[at] = 0;
    return at;
}

static int cat_num(char *d, int at, uint32_t v)
{
    char t[12];
    int n = 0;
    do {
        t[n++] = (char)('0' + v % 10);
        v /= 10;
    } while (v);
    while (n && at < 63)
        d[at++] = t[--n];
    d[at] = 0;
    return at;
}

static void draw_about(void)
{
    uint32_t text = theme_dark ? DARK_APP_TEXT : LIGHT_APP_TEXT;
    uint32_t dim = theme_dark ? DARK_APP_DIM : LIGHT_APP_DIM;
    gfx_fill(0, 0, video_w(), video_h(), 0x000000, theme_dark ? 80 : 50);
    int x = ask_x(), y = ask_y();
    gfx_shadow(x, y, ASK_W, ABOUT_H, ASK_R, 18, theme_dark ? 160 : 100, 6);
    gfx_rrect(x, y, ASK_W, ABOUT_H, ASK_R, L.win_bg, 255);
    gfx_rring16(x * 16, y * 16, ASK_W * 16, ABOUT_H * 16, ASK_R * 16, 16,
                L.win_line, 200);
    int d = 40;
    gfx_disc16((x + ASK_PAD) * 16 + d * 8, (y + ASK_PAD) * 16 + d * 8, d * 8,
               L.accent, 255);
    draw_logo(x + ASK_PAD + (d - ABOUT_LOGO_D) / 2,
              y + ASK_PAD + (d - ABOUT_LOGO_D) / 2, ABOUT_LOGO_D,
              L.accent_text);
    int tx = x + ASK_PAD + d + 14;
    ui_font_text(UI_BOLD, 15, tx, y + ASK_TITLE_Y, "ThreadOS", text);

    char line[64];
    int n;
    n = cat(line, 0, locale_text("64-bit kernel, "));
    n = cat_num(line, n, (uint32_t)smp_cpus());
    int cpu_count = smp_cpus();
    const char *cpu_word;
    if (locale_is_polish()) {
        int last_two = cpu_count % 100;
        int last = cpu_count % 10;
        cpu_word = cpu_count == 1 ? " procesor"
                   : last >= 2 && last <= 4 &&
                     (last_two < 12 || last_two > 14) ? " procesory"
                                                       : " procesorów";
    } else {
        cpu_word = cpu_count == 1 ? " processor" : " processors";
    }
    cat(line, n, cpu_word);
    ui_font_text(UI_SANS, UI_PX, tx, y + ABOUT_LINE_Y, line, dim);

    uint32_t free_mib = (pmm_total_frames() - pmm_used_frames()) / 256;
    n = cat(line, 0, locale_text("Memory: "));
    n = cat_num(line, n, pmm_ram_kib() / 1024);
    n = cat(line, n, locale_text(" MiB, "));
    n = cat_num(line, n, free_mib);
    cat(line, n, locale_text(" MiB free"));
    ui_font_text(UI_SANS, UI_PX, tx, y + ABOUT_LINE_Y + ABOUT_LINE_DY, line, dim);

    n = cat(line, 0, locale_text("Screen: "));
    n = cat_num(line, n, (uint32_t)video_pw());
    n = cat(line, n, "x");
    n = cat_num(line, n, (uint32_t)video_ph());
    n = cat(line, n, locale_text(" at "));
    n = cat_num(line, n, (uint32_t)video_scale());
    cat(line, n, "%");
    ui_font_text(UI_SANS, UI_PX, tx, y + ABOUT_LINE_Y + 2 * ABOUT_LINE_DY,
                 line, dim);

    uint32_t up = pit_ticks() / 100, mins = up / 60;
    n = cat(line, 0, locale_text("Up for "));
    if (mins >= 60) {
        n = cat_num(line, n, mins / 60);
        n = cat(line, n, locale_text(" h "));
    }
    n = cat_num(line, n, mins % 60);
    cat(line, n, locale_text(" min"));
    ui_font_text(UI_SANS, UI_PX, tx, y + ABOUT_LINE_Y + 3 * ABOUT_LINE_DY,
                 line, dim);

    int by = ask_btn_y();
    int over = in_rect(mouse_x, mouse_y, ask_do_x(), by, ASK_BTN_W, ASK_BTN_H);
    gfx_rrect(ask_do_x(), by, ASK_BTN_W, ASK_BTN_H, 8, L.accent,
              over ? 220 : 255);
    int ow = ui_font_width_l(UI_BOLD, UI_PX, "OK");
    ui_font_text_l(UI_BOLD, UI_PX, ask_do_x() + (ASK_BTN_W - ow) / 2,
                   ui_font_baseline_in(UI_PX, by, ASK_BTN_H), "OK",
                   L.accent_text);
}

/* The question: a card in the middle of a dimmed screen, the question,
   what it will do, and two buttons - Enter is the one on the right,
   Esc is Cancel */
static void draw_ask(void)
{
    if (ask_go) {
        ask_go = 0;
        int what = ask;
        ask = -1;
        if (what > SESS_SLEEP && what < SESS_N)
            session_do(what);
        return;                   /* (and the About card is simply closed) */
    }
    if (ask == SESS_ABOUT) {
        draw_about();
        return;
    }
    if (ask <= SESS_SLEEP || ask >= SESS_N)
        return;
    /* By name, so that an entry added to the menu cannot shift them */
    static const char *const title[SESS_N] = {
        [SESS_LOGOUT] = "Log out?",
        [SESS_RESTART] = "Restart the computer?",
        [SESS_SHUTDOWN] = "Shut down the computer?",
    };
    static const char *const body2[SESS_N] = {
        [SESS_LOGOUT] = "screen locked.",
        [SESS_RESTART] = "machine started again.",
        [SESS_SHUTDOWN] = "machine switched off.",
    };
    static const char *const act[SESS_N] = {
        [SESS_LOGOUT] = "Log Out",
        [SESS_RESTART] = "Restart",
        [SESS_SHUTDOWN] = "Shut Down",
    };
    const char *body1 = "Open programs will be closed and the";
    int what = ask;
    uint32_t text = theme_dark ? DARK_APP_TEXT : LIGHT_APP_TEXT;
    uint32_t dim = theme_dark ? DARK_APP_DIM : LIGHT_APP_DIM;
    uint32_t row = theme_dark ? DARK_APP_ROW : LIGHT_APP_ROW;

    gfx_fill(0, 0, video_w(), video_h(), 0x000000, theme_dark ? 80 : 50);
    int x = ask_x(), y = ask_y();
    gfx_shadow(x, y, ASK_W, ASK_H, ASK_R, 18, theme_dark ? 160 : 100, 6);
    gfx_rrect(x, y, ASK_W, ASK_H, ASK_R, L.win_bg, 255);
    gfx_rring16(x * 16, y * 16, ASK_W * 16, ASK_H * 16, ASK_R * 16, 16,
                L.win_line, 200);

    /* What it is about, as in the menu, on the accent */
    int d = 40;
    gfx_disc16((x + ASK_PAD) * 16 + d * 8, (y + ASK_PAD) * 16 + d * 8, d * 8,
               L.accent, 255);
    session_icon(what, x + ASK_PAD + 9, y + ASK_PAD + 9, d - 18,
                 L.accent_text);
    int tx = x + ASK_PAD + d + 14;
    ui_font_text_l(UI_BOLD, 15, tx, y + ASK_TITLE_Y, title[what], text);
    ui_font_text_l(UI_SANS, UI_PX, tx, y + ASK_BODY_Y, body1, dim);
    ui_font_text_l(UI_SANS, UI_PX, tx, y + ASK_BODY_Y + 17, body2[what], dim);

    int by = ask_btn_y();
    int over_no = in_rect(mouse_x, mouse_y, ask_no_x(), by, ASK_BTN_W,
                          ASK_BTN_H);
    int over_do = in_rect(mouse_x, mouse_y, ask_do_x(), by, ASK_BTN_W,
                          ASK_BTN_H);
    gfx_rrect(ask_no_x(), by, ASK_BTN_W, ASK_BTN_H, 8, row,
              over_no ? 255 : 200);
    gfx_rrect(ask_do_x(), by, ASK_BTN_W, ASK_BTN_H, 8, L.accent,
              over_do ? 220 : 255);
    const char *no = "Cancel";
    int nw = ui_font_width_l(UI_SANS, UI_PX, no);
    ui_font_text_l(UI_SANS, UI_PX, ask_no_x() + (ASK_BTN_W - nw) / 2,
                   ui_font_baseline_in(UI_PX, by, ASK_BTN_H), no, text);
    int aw = ui_font_width_l(UI_BOLD, UI_PX, act[what]);
    ui_font_text_l(UI_BOLD, UI_PX, ask_do_x() + (ASK_BTN_W - aw) / 2,
                   ui_font_baseline_in(UI_PX, by, ASK_BTN_H), act[what],
                   L.accent_text);
}

static void lock_key(char c)
{
    if (setup_mode) {
        welcome_key(c);
        return;
    }
    if (lock_mode == USER_UNLOCK_SWIPE && !lock_out) {
        if (c == '\n' || c == '\r' || c == ' ')
            swipe_go = 1;              /* the keyboard's swipe */
        return;
    }
    if (c == '\n' || c == '\r') {
        if (lock_out && lock_field == 0) {
            lock_field = 1;
        } else {
            for (int i = 0; i <= lock_len; i++)
                lock_given[i] = lock_pass[i];
            lock_given_len = lock_len;
            for (int i = 0; i < lock_len; i++)
                lock_pass[i] = 0;
            lock_len = 0;
            lock_try = 1;
        }
    } else if (c == '\t') {
        if (lock_out)
            lock_field = !lock_field;
    } else if (c == '\b') {
        if (lock_out && lock_field == 0) {
            if (lock_user_len > 0)
                lock_user[--lock_user_len] = 0;
        } else if (lock_len > 0) {
            lock_pass[--lock_len] = 0;
        }
    } else if (c == 27) {
        lock_len = 0;
        lock_pass[0] = 0;
        if (lock_out) {
            lock_user_len = 0;
            lock_user[0] = 0;
            lock_field = 0;
        }
    } else if (c >= 0x20 && c < 0x7F) {
        if (lock_out && lock_field == 0 &&
            lock_user_len < USER_NAME_MAX) {
            lock_user[lock_user_len++] = c;
            lock_user[lock_user_len] = 0;
        } else if (lock_field != 0 && lock_len < (int)sizeof(lock_pass) - 1) {
            lock_pass[lock_len++] = c;
            lock_pass[lock_len] = 0;
        }
    }
}

static void draw_lock(void)
{
    if (setup_mode) {
        if (welcome_draw()) {
            setup_mode = 0;
            lock_out = 0;
            locked = 0;
            scene_changed();
        }
        return;
    }
    if (lock_mode < 0)
        lock_mode = user_unlock_mode();
    if (swipe_go) {
        swipe_go = 0;
        if (lock_mode == USER_UNLOCK_SWIPE && !lock_out) {
            locked = 0;
            return;
        }
    }
    if (lock_try) {
        lock_try = 0;
        static char given[USER_PASSWORD_MAX + 1];
        int n = lock_given_len;
        for (int i = 0; i < n; i++)
            given[i] = lock_given[i];
        given[n] = 0;
        for (int i = 0; i < n; i++)
            lock_given[i] = 0;
        /* A PIN is digits; what is not is the password, and is not
           counted against the PIN. A right password also opens a lock
           that asks for a PIN - and gives the PIN back its tries. */
        int digits = n >= USER_PIN_MIN && n <= USER_PIN_MAX;
        for (int i = 0; i < n; i++)
            digits &= given[i] >= '0' && given[i] <= '9';
        int rc = !n ? USER_LOGIN_DENIED
                 : lock_out ? user_login(lock_user, given)
                 : lock_mode == USER_UNLOCK_PIN && digits &&
                         user_pin_ok(given) ? 0
                 : user_password_current_ok(given) ? 0 : USER_LOGIN_DENIED;
        for (int i = 0; i < n; i++)
            given[i] = 0;
        if (lock_mode == USER_UNLOCK_PIN && user_pin_blocked())
            lock_mode = USER_UNLOCK_PASSWORD;
        int ok = rc == 0;
        /* A right password for an account whose home is gone is not a
           wrong password, and saying so would only make the person
           retype it */
        lock_no_home = rc == USER_LOGIN_NO_HOME;
        if (ok) {
            for (int i = 0; i < (int)sizeof(lock_pass); i++)
                lock_pass[i] = 0;
            lock_len = 0;
            locked = 0;
            lock_wrong = 0;
            lock_out = 0;
            lock_display[0] = 0;
            return;
        }
        lock_wrong = 1;
        lock_wrong_at = frames;
        /* (for a test to count the tries by, and for a person reading
           the log of a machine somebody has been guessing at) */
        printk("[desktop] the lock stays shut: a wrong %s\n",
               lock_out ? "sign-in" : digits && lock_mode != USER_UNLOCK_PASSWORD
                                          ? "PIN" : "password");
    }
    int w = video_w(), h = video_h();
    gfx_fill(0, 0, w, h, 0x000000, theme_dark ? 90 : 50);

    struct rtc_time t;
    rtc_read(&t);
    char hm[12];
    int hn = 0, hour = t.hour;
    if (clock_is_12h()) {
        hour %= 12;
        if (!hour)
            hour = 12;
        hn += put_num(hm + hn, hour);
    } else {
        hm[hn++] = (char)('0' + (hour / 10) % 10);
        hm[hn++] = (char)('0' + hour % 10);
    }
    hm[hn++] = ':';
    hn = clock_put_two(hm, hn, t.min);
    if (clock_is_12h()) {
        hm[hn++] = ' ';
        hm[hn++] = t.hour < 12 ? 'A' : 'P';
        hm[hn++] = 'M';
    }
    hm[hn] = 0;
    /* A lock opened by a swipe follows the pointer up while it is held */
    int swipe = !lock_out && lock_mode == USER_UNLOCK_SWIPE;
    int lift = swipe ? swipe_dy : 0;
    int ty = h / 3 - lift;
    int tw = ui_font_width(UI_BOLD, LOCK_TIME_PX, hm);
    ui_font_text(UI_BOLD, LOCK_TIME_PX, (w - tw) / 2, ty, hm, 0xFFFFFF);
    clock_refresh();
    int dw = ui_font_width(UI_SANS, 15, clock_text);
    ui_font_text(UI_SANS, 15, (w - dw) / 2, ty + 30, clock_text, 0xFFFFFF);

    /* The field: who this machine is, and the dots of what is typed */
    const char *name = lock_out && lock_display[0]
                           ? lock_display : config_get("name");
    if (!name || !name[0])
        name = "ThreadOS";
    int nw = ui_font_width(UI_BOLD, 15, name);
    int fy = h * 2 / 3 - LOCK_FIELD_H;
    ui_font_text(UI_BOLD, 15, (w - nw) / 2,
                 fy - (lock_out ? 70 : 14) - lift, name, 0xFFFFFF);
    int fx = (w - LOCK_FIELD_W) / 2;
    int user_y = fy - LOCK_FIELD_H - 12;
    int fields = swipe ? 0 : lock_out ? 2 : 1;
    if (swipe)                         /* a handle to take hold of */
        gfx_rrect16((w / 2 - 36) * 16, (fy + LOCK_FIELD_H / 2 - 3 - lift) * 16,
                    72 * 16, 6 * 16, 3 * 16, 0xFFFFFF, 200);
    for (int i = 0; i < fields; i++) {
        int y = lock_out && i == 0 ? user_y : fy;
        int focus = lock_out ? lock_field == i : 1;
        gfx_frost(fx, y, LOCK_FIELD_W, LOCK_FIELD_H, LOCK_FIELD_H / 2, 8,
                  0xFFFFFF, focus ? 75 : 45);
        gfx_rring16(fx * 16, y * 16, LOCK_FIELD_W * 16, LOCK_FIELD_H * 16,
                    LOCK_FIELD_H * 8, 16, 0xFFFFFF, focus ? 190 : 90);
        if (lock_out && i == 0) {
            const char *p = lock_user_len ? lock_user : locale_text("Account");
            int pw = ui_font_width(UI_SANS, MENU_PX, p);
            ui_font_text(UI_SANS, MENU_PX, (w - pw) / 2,
                         ui_font_baseline_in(MENU_PX, y, LOCK_FIELD_H), p,
                         lock_user_len ? 0xFFFFFF : 0xD8D8DC);
        } else if (lock_len) {
            int dot = 8, gap = 6, n = lock_len > 16 ? 16 : lock_len;
            int x = (w - (n * dot + (n - 1) * gap)) / 2;
            for (int j = 0; j < n; j++)
                gfx_disc16((x + j * (dot + gap)) * 16 + dot * 8,
                           (y + LOCK_FIELD_H / 2) * 16, dot * 8,
                           0xFFFFFF, 255);
        } else {
            const char *p = locale_text(lock_mode == USER_UNLOCK_PIN && !lock_out
                                            ? "PIN" : "Password");
            int pw = ui_font_width(UI_SANS, MENU_PX, p);
            ui_font_text(UI_SANS, MENU_PX, (w - pw) / 2,
                         ui_font_baseline_in(MENU_PX, y, LOCK_FIELD_H), p,
                         0xD8D8DC);
        }
    }
    const char *say = locale_text(lock_wrong &&
                                  frames - lock_wrong_at < 3 * FRAME_HZ
                                      ? (lock_no_home
                                             ? "Your home folder cannot be opened"
                                             : "Wrong password - try again")
                                      : lock_out
                                            ? "Tab selects a field; Enter signs in"
                                      : swipe ? "Swipe up to unlock"
                                      : lock_mode == USER_UNLOCK_PIN
                                            ? "Enter your PIN to unlock"
                                      : user_pin_blocked()
                                            ? "Too many wrong PINs - enter your password"
                                            : "Enter your password to unlock");
    int sw = ui_font_width(UI_SANS, UI_PX, say);
    ui_font_text(UI_SANS, UI_PX, (w - sw) / 2, fy + LOCK_FIELD_H + 22, say,
                 lock_wrong && frames - lock_wrong_at < 3 * FRAME_HZ
                     ? 0xFF6961 : 0xD8D8DC);
}

static int idle_key(void);

static void desktop_on_key(char c)
{
    scene_changed();
    if (idle_key())
        return;                         /* it only woke the screen */
    if (locked) {                       /* the keys are the field's alone */
        if (c != KEY_MUTE)              /* (a byte the field would take) */
            lock_key(c);
        return;
    }
    if (ask >= 0) {                     /* a question: Enter or Esc */
        if (c == '\n' || c == '\r')
            ask_go = 1;
        else if (c == 27)
            ask = -1;
        return;
    }
    if (c == KEY_LOCK) {
        desktop_lock();
        return;
    }
    if (c == KEY_VOLUP || c == KEY_VOLDOWN || c == KEY_MUTE) {
        if (c == KEY_MUTE)
            __atomic_add_fetch(&vol_mutes, 1, __ATOMIC_ACQ_REL);
        else
            __atomic_add_fetch(&vol_steps, c == KEY_VOLUP ? 1 : -1,
                               __ATOMIC_ACQ_REL);
        return;
    }
    if (loom_view_key(c))
        return;
    if (threads_key(c))
        return;
    if (c == KEY_MENU && ui_weave) {    /* the Windows key: loom view */
        context_open = 0;
        menu_open = 0;
        search_close();
        lv_col = -1;
        loom_view = !loom_view;
        return;
    }
    if (c == KEY_MENU) {                /* the Windows key: the menu */
        context_open = 0;
        if (menu_on_bar()) {
            menu_open = 0;
        } else {
            search_close();
            menu_from_bar();
            menu_sel = 0;
        }
        return;
    }
    if (context_open && c == 27) {
        context_open = 0;
        return;
    }
    if (menu_open) {                    /* the keys choose in the menu */
        int n = MENU_N + SESS_N;
        if (c == KEY_DOWN) {
            menu_sel = menu_sel < 0 ? 0 : (menu_sel + 1) % n;
            return;
        }
        if (c == KEY_UP) {
            menu_sel = menu_sel <= 0 ? n - 1 : menu_sel - 1;
            return;
        }
        if ((c == '\n' || c == '\r') && menu_sel >= 0) {
            menu_go = menu_sel;
            return;
        }
        if (c == 27) {
            menu_open = 0;
            menu_sel = -1;
            return;
        }
    }
    if (c == KEY_SEARCH) {
        context_open = 0;
        if (search_open)
            search_close();
        else {
            search_close();
            search_open = 1;
            menu_open = 0;
        }
        return;
    }
    if (search_key(c))
        return;
    if (c == KEY_SHOT) {
        /* Not here: this is the keyboard's interrupt, and the frame on
           the screen may be half drawn at this moment - the glass of
           the dock and none of its tiles. The desktop's own thread
           takes the picture, between one finished frame and the next. */
        shot_wanted = 1;
        return;
    }
    if (c == KEY_NEXTWIN) {
        focus_next();
        return;
    }
    if (c == KEY_DESK_PREV || c == KEY_DESK_NEXT) {
        desk_switch((cur_desk + (c == KEY_DESK_NEXT ? 1 : DESK_N - 1))
                    % DESK_N);
        return;
    }
    if (c == KEY_DESK_TAKE_PREV || c == KEY_DESK_TAKE_NEXT) {
        desk_take((cur_desk + (c == KEY_DESK_TAKE_NEXT ? 1 : DESK_N - 1))
                  % DESK_N);
        return;
    }
    if (focus_idx >= 0 && focus_idx < MAX_WIN && wins[focus_idx].used &&
        wins[focus_idx].content) {
        /* x carries the modifiers held, as a click's val does: Ctrl
           and a letter is the letter, and Shift and an arrow the arrow,
           and a program that selects or has shortcuts needs to know */
        win_enqueue(&wins[focus_idx], WEV_KEY, kbdmap_mods() << 8, 0,
                    (unsigned char)c);
    } else if (prev_key_handler) {
        prev_key_handler(c);
    }
}

/* --- API for application syscalls (syscall context = IF=0) --- */

int desktop_win_create(int owner, int cw, int ch, const char *title)
{
    scene_changed();
    if (cw <= 0 || ch <= 0 || cw > video_w() || ch > video_h())
        return -1;
    /* A size that is on the screen but not in the room there is for
       windows: the window gets the room, and the program hears how much
       that is, as when somebody pulls it smaller. It would have its
       last lines under the dock otherwise, for good - a window is
       higher than the room by as much wherever it is moved. (The
       installer's window has the screen to itself.) */
    int asked_w = cw, asked_h = ch;
    if (!kiosk) {
        int room_w = work_right() - work_left() - 2;
        int room_h = work_bottom() - work_top() - TH - 2;
        if (cw > room_w)
            cw = room_w;
        if (ch > room_h)
            ch = room_h;
    }
    for (int i = 0; i < MAX_WIN; i++) {
        if (wins[i].used)
            continue;
        uint32_t bytes = (uint32_t)(PC(cw) * PC(ch));
        uint8_t *buf = win_buf_alloc(bytes);
        if (!buf)
            return -1;
        memset(buf, COL_WIN, bytes);       /* a grey background to start with */
        struct window *w = &wins[i];
        w->truecolour = 0;                 /* indices until asked otherwise */
        w->clip = 0;
        w->content_bytes = bytes;
        w->w = cw + 2;
        w->h = ch + TH + 2;
        /* New windows go in a cascade, twelve pixels apart. Far enough
           down that cascade, or with a window large enough, the next
           step would put it off the screen - so we walk back up until
           it fits. Walking back rather than clamping keeps the windows
           apart: two clamped to the same corner would look like one. */
        /* Keep the familiar window position after removing the demo windows. */
        int k = i + 2;
        while (k > 0 && (70 + k * 12 + w->w > work_right() ||
                         30 + k * 12 + w->h > work_bottom()))
            k -= 3;
        if (k < 0)
            k = 0;
        w->x = 70 + k * 12;
        w->y = 30 + k * 12;
        /* Too large even for the start of the cascade - all that is
           left is to push it against the edge */
        keep_in_room(w);
        set_title(w, title);
        w->owner = owner;
        w->content = buf;
        w->cw = cw;
        w->ch = ch;
        w->pcw = PC(cw);
        w->pch = PC(ch);
        /* A slot is used again: a window that was closed maximised,
           full or minimised must not hand that on to the next one */
        w->maxed = 0;
        w->full = 0;
        w->minimized = 0;
        w->cramped = 0;
        w->theme_bar = 0;
        w->input = 0;
        w->looked = 0;
        w->look_gap = 0;
        /* nor what its program left unread - a close the desktop gave
           up asking about would end the next program at its first look */
        w->ev_head = w->ev_tail = 0;
        if (cw != asked_w || ch != asked_h)
            win_enqueue(w, WEV_SIZE, cw, ch, video_k() << 8);
        w->used = 1;
        w->desk = cur_desk;        /* where the person is looking */
        raise_win(i);              /* a new window on top */
        focus_idx = i;             /* and with focus */
        w->art = art_of_running(owner);
        anim_start(i, ANIM_OPEN);
        return i;
    }
    return -1;
}

/* A window's name, changed by the program that owns it.
 *
 * A window called "Editor" says what the program is; a window called
 * "Editor: a note" says which of the three open ones you are looking
 * for - and that is what a title bar is FOR. The name is also what the
 * dock shows over its tile, so one call fixes both at once. */
int desktop_win_title(int winid, int owner, const char *title)
{
    scene_changed();
    if (winid < 0 || winid >= MAX_WIN || !title)
        return -1;
    struct window *w = &wins[winid];
    if (!w->used || !w->content || w->owner != owner)
        return -1;
    set_title(w, title);
    return 0;
}

/* The theme bar, for the program that owns the window: the system's
 * two themes in the title bar, beside the name - Night | Linen under
 * Weave, Dark | Light in the other styles - 'light' the one chosen, or
 * -1 to take the bar away. A program asks for it when it was started
 * with --theme-bar, which the desktop gives the programs it knows to
 * want it (desktop_spawn_app): a theme is a choice about the whole
 * window, and the place for that is the window's own bar, drawn the
 * same for every program that has one. The desktop moves the choice
 * when a theme is clicked and tells the program (WEV_THEME); what it
 * shows in that theme is the program's. */
int desktop_win_theme_bar(int winid, int owner, int light)
{
    scene_changed();
    if (winid < 0 || winid >= MAX_WIN)
        return -1;
    struct window *w = &wins[winid];
    if (!w->used || !w->content || w->owner != owner)
        return -1;
    w->theme_bar = light >= 0;
    w->theme_on = light > 0;
    return 0;
}

/* "I heard, and I am not closing yet."
 *
 * Closing is a REQUEST - it always was, and the countdown after it was
 * there for programs that do not answer. What was missing was the
 * other answer: a program that HAS heard and has a reason to stay, an
 * editor with a file that was never saved being the whole of the
 * point. So it says so, and the countdown stops; what it does with the
 * moment it bought - a question in its own window, saving the file -
 * is its own business.
 *
 * A program that goes on declining goes on being asked, exactly as
 * everywhere else: refusing to close is a thing an application may do,
 * and the way past it is to ask again. Silence is still what gets a
 * window taken away. */
int desktop_win_keep(int winid, int owner)
{
    scene_changed();
    if (winid < 0 || winid >= MAX_WIN)
        return -1;
    struct window *w = &wins[winid];
    if (!w->used || !w->content || w->owner != owner)
        return -1;
    if (!w->closing)
        return 0;                  /* nobody was asking */
    w->closing = 0;
    return 1;
}

/* Checks that winid is a window of application owner */
static struct window *app_window(int winid, int owner)
{
    if (winid < 0 || winid >= MAX_WIN)
        return (void *)0;
    struct window *w = &wins[winid];
    if (!w->used || !w->content || w->owner != owner)
        return (void *)0;
    return w;
}

int desktop_now_playing(int winid, int owner, int state, const char *title)
{
    /* The island names the window - a page's, which a browser names
       after the page - unless the program names what plays itself: a
       player's window is the player, and what plays is a song */
    int named = state & NP_NAMED;
    state &= 0xFF;
    if (!app_window(winid, owner))
        return -1;
    if (state == 0) {
        if (np_win == winid)
            np_win = -1;
    } else {
        np_win = winid;
        np_owner = owner;
        np_state = state;
        np_until = frames + ISL_NP_HOLD * FRAME_HZ;
        np_title[0] = 0;
        if (named && title)
            copy_cut(np_title, title, sizeof(np_title));
    }
    scene_changed();
    return 0;
}

/* The window that said it plays, if it is still there */
static struct window *np_window(void)
{
    return np_win >= 0 ? app_window(np_win, np_owner) : (void *)0;
}

int desktop_win_rect(int winid, int owner, int x, int y, int w, int h,
                     uint8_t color)
{
    scene_changed();
    struct window *win = app_window(winid, owner);
    if (!win)
        return -1;
    buf_rect(win, x, y, w, h, buf_colour(win, color));
    return 0;
}

/* "From now on my pixels are colours."
 *
 * A window is born holding palette indices, because that is what every
 * program on this machine drew in and none of them should have to
 * change. One that has better colours to show - a photograph, a page
 * whose author picked them - asks for the other kind, once, and from
 * then on writes 0x00RRGGBB through win_blit32. Its chrome can go on
 * using the index calls: they translate.
 *
 * The request is granted whatever the screen is. On a screen that
 * cannot show a colour the compositor trades each one for the nearest
 * index while composing, which is worse than asking the program to do
 * it - but the program then has one path instead of two, and this
 * machine's eight-bit mode is a fallback for when there is no
 * framebuffer at all, not the case to design for. */
/* A program's own ask for the whole screen and back - a page's video
   its player puts full screen: what the window menu's Full Screen does,
   and its way back. 0 = done, -1 = not its window, or no memory for a
   buffer that size (the window then stays as it was). */
int desktop_win_full(int winid, int owner, int on)
{
    struct window *win = app_window(winid, owner);
    if (!win)
        return -1;
    int w = (int)(win - wins);
    if (!!on == !!win->bare)
        return 0;
    if (!on) {
        toggle_max(w);                 /* the way back is maximising's */
        scene_changed();
        return 0;
    }
    if (win->full)
        toggle_max(w);                 /* the green light's first */
    int ox = win->x, oy = win->y, ow = win->w, oh = win->h;
    win->x = -1;
    win->y = -(TH + 1);
    win->w = video_w() + 2;
    win->h = video_h() + TH + 2;
    if (resize_content(win) < 0) {     /* no memory for that buffer */
        win->x = ox;
        win->y = oy;
        win->w = ow;
        win->h = oh;
        return -1;
    }
    if (!win->maxed) {                 /* a maximised one keeps its own */
        win->rx = ox;
        win->ry = oy;
        win->rw = ow;
        win->rh = oh;
    }
    win->maxed = 1;
    win->full = 1;
    win->bare = 1;
    win->minimized = 0;
    focus_idx = w;
    raise_win(w);
    scene_changed();
    return 0;
}

/* --- A program's own input (SYS64_WIN_INPUT) ---------------------------
 *
 * Characters and clicks are what a program that is typed at wants. A
 * game wants the keys themselves - held, let go - the pointer as it
 * moves, and, to turn a view, the pointer to itself: hidden, kept in
 * the middle of its window, the hand's movement told as movement. A
 * window asks for these and hears them besides what it heard before.
 *
 * They go to the window only while it could be typed at anyway: not
 * under the lock screen (the password's keys are the lock's alone),
 * nor while the menu, search or a question has the keys. Each of those
 * takes the focus from the window, which hears so (WEV_FOCUS 0) and
 * lets go of what it thought held; the pointer is let go too, so that
 * the menu can be clicked. */
static int screen_off(void);
static int input_focus = -1;    /* the window last told it has the keys */
static int input_buttons;       /* the buttons as the windows last heard */
static int button_win = -1;     /* where the buttons held went down */
static int move_win = -1, move_x, move_y;    /* the last WEV_MOVE */

static int input_open(void)
{
    return !locked && ask < 0 && !menu_open && !search_open && !loom_view &&
           !threads_open && !context_open && !screen_off() && !setup_mode;
}

/* The window the keys are going to, or -1 */
static int input_window(void)
{
    int f = focus_idx;
    if (f < 0 || f >= MAX_WIN || !here(f) || !wins[f].content ||
        wins[f].minimized || !input_open())
        return -1;
    return f;
}

static void desktop_on_raw(int usage, int down)
{
    int f = input_window();
    if (f >= 0 && (wins[f].input & WIN_INPUT_KEYS))
        win_enqueue(&wins[f], down ? WEV_KEYDOWN : WEV_KEYUP,
                    kbdmap_mods() << 8, 0, usage);
}

/* A point on the screen in a window's content; 1 = it is inside it */
static int content_xy(const struct window *w, int mx, int my, int *cx,
                      int *cy)
{
    *cx = mx - (w->x + 1);
    *cy = my - (w->y + TH + 1);
    return *cx >= 0 && *cy >= 0 && *cx < w->cw && *cy < w->ch;
}

/* The window that hears the pointer at (mx, my), or -1 */
static int pointer_window(int mx, int my)
{
    int k = window_at(mx, my), cx, cy;
    if (k < 0 || !wins[k].content || !(wins[k].input & WIN_INPUT_POINTER) ||
        !content_xy(&wins[k], mx, my, &cx, &cy) || !input_open())
        return -1;
    return k;
}

/* The window that last heard where the pointer is hears that it is not
   there any more: a game stops showing what the pointer is over, and a
   library that says when the pointer enters (GLFW) says when it leaves */
static void tell_left(void)
{
    if (move_win >= 0 && wins[move_win].used &&
        (wins[move_win].input & WIN_INPUT_POINTER))
        win_enqueue(&wins[move_win], WEV_LEAVE, 0, 0, 0);
    move_win = -1;
}

static void tell_buttons(struct window *w, int now, int cx, int cy)
{
    int changed = (now ^ input_buttons) & 7;
    for (int b = 1; b <= 4; b <<= 1)
        if (changed & b)
            win_enqueue(w, WEV_BUTTON, cx, cy,
                        b | (now & b ? WEV_BUTTON_DOWN : 0) |
                        kbdmap_mods() << 8);
}

/* Once a frame, before the desktop looks at the pointer: the windows'
   own input. A window holding the pointer takes it from the desktop -
   *mx, *my become the middle of that window and *buttons none. */
static void input_step(int *mx, int *my, int *buttons)
{
    int dx, dy;
    mouse_take_motion(&dx, &dy);

    int f = input_window();
    if (f != input_focus) {
        if (input_focus >= 0 && wins[input_focus].used &&
            wins[input_focus].input)
            win_enqueue(&wins[input_focus], WEV_FOCUS, 0, 0, 0);
        if (f >= 0 && wins[f].input)
            win_enqueue(&wins[f], WEV_FOCUS, 0, 0, 1);
        input_focus = f;
    }

    int cap = f >= 0 && (wins[f].input & WIN_INPUT_CAPTURE) ? f : -1;
    if (cap != captured) {
        captured = cap;
        dx = dy = 0;               /* the hand's way here was not the window's */
        scene_changed();
    }
    int now = *buttons & 7;
    if (captured >= 0) {
        struct window *w = &wins[captured];
        int cx = w->cw / 2, cy = w->ch / 2;
        if (dx || dy)
            win_enqueue_merge(w, WEV_MOTION, dx, dy, 1);
        tell_buttons(w, now, cx, cy);
        input_buttons = now;
        button_win = now ? captured : -1;
        if (move_win != captured)
            tell_left();
        move_win = -1;
        /* The pointer waits in the middle of the window: let go, it
           comes back there and not at whatever edge the hand drove it */
        *mx = w->x + 1 + cx;
        *my = w->y + TH + 1 + cy;
        mouse_warp(*mx, *my);
        *buttons = 0;
        return;
    }

    /* Where the pointer is - to the window it is over, or, while a
       button is held, to the one it went down in, wherever it is now
       (so a drag out of the window is still that window's) */
    int t = button_win >= 0 && wins[button_win].used ? button_win
                                                     : pointer_window(*mx, *my);
    int cx = 0, cy = 0;
    if (move_win >= 0 && move_win != t)
        tell_left();
    if (t >= 0 && (wins[t].input & WIN_INPUT_POINTER)) {
        content_xy(&wins[t], *mx, *my, &cx, &cy);
        if (t != move_win || cx != move_x || cy != move_y) {
            win_enqueue_merge(&wins[t], WEV_MOVE, cx, cy, 0);
            move_win = t;
            move_x = cx;
            move_y = cy;
        }
    } else {
        move_win = -1;
    }

    /* The buttons: a press to the window under the pointer, the rest
       of the hold to that same window */
    if (now != input_buttons) {
        int b = button_win;
        if ((b < 0 || !wins[b].used) && (now & ~input_buttons))
            b = pointer_window(*mx, *my);
        if (b >= 0 && wins[b].used && (wins[b].input & WIN_INPUT_POINTER)) {
            content_xy(&wins[b], *mx, *my, &cx, &cy);
            tell_buttons(&wins[b], now, cx, cy);
        }
        input_buttons = now;
        button_win = now ? b : -1;
    }
}

int desktop_win_input(int winid, int owner, int flags)
{
    struct window *win = app_window(winid, owner);
    if (!win || (flags & ~(WIN_INPUT_KEYS | WIN_INPUT_POINTER |
                           WIN_INPUT_CAPTURE)))
        return -1;
    uint32_t irq = irq_save();
    int had = win->input;
    win->input = flags;
    /* A window that already has the keys hears it now: the next frame
       sees no change of focus to tell it of */
    if (!had && flags && win - wins == input_focus)
        win_enqueue(win, WEV_FOCUS, 0, 0, 1);
    irq_restore(irq);
    scene_changed();
    return 0;
}

int desktop_win_truecolour(int winid, int owner)
{
    scene_changed();
    struct window *win = app_window(winid, owner);
    if (!win)
        return -1;
    if (win->truecolour)
        return 0;

    uint32_t n = (uint32_t)(win->pcw * win->pch);
    uint32_t bytes = n * 4u;
    uint32_t *buf = (uint32_t *)win_buf_alloc(bytes);
    if (!buf)
        return -1;
    /* What was already drawn stays drawn - a program that asks after
       painting its chrome does not lose it. */
    for (uint32_t i = 0; i < n; i++)
        buf[i] = video_palette_rgb(win->content[i]);
    win_buf_free(win->content, win->content_bytes);
    win->content = (uint8_t *)buf;
    win->content_bytes = bytes;
    win->truecolour = 1;
    return 0;
}

/* A block of pixels straight into a window's content.
 *
 * Everything a program could draw until now was a rectangle of one
 * colour or a line of text. A picture is neither, and drawing it by
 * calling for one rectangle per pixel would be three hundred thousand
 * system calls for one screenshot. This takes a row - or a whole
 * block - at a time, in the same palette indices the compositor draws
 * in, so there is nothing to interpret on either side. */
int desktop_win_blit(int winid, int owner, int x, int y, int w, int h,
                     const uint8_t *pixels)
{
    scene_changed();
    struct window *win = app_window(winid, owner);
    if (!win || !pixels || w <= 0 || h <= 0)
        return -1;

    for (int row = 0; row < h; row++)
        for (int col = 0; col < w; col++)
            buf_px(win, x + col, y + row,
                   buf_colour(win, pixels[row * w + col]));
    return 0;
}

/* The same thing in colours rather than indices.
 *
 * This is the call a picture actually wants: sixteen million colours
 * instead of two hundred and fifty six, and no search for the nearest
 * of them on the way in. It only means anything to a window that asked
 * for true colour - one that did not has nowhere to put the other
 * three bytes, so it is told no rather than shown a quarter of the
 * picture. */
int desktop_win_blit32(int winid, int owner, int x, int y, int w, int h,
                       const uint32_t *pixels)
{
    scene_changed();
    struct window *win = app_window(winid, owner);
    if (!win || !pixels || w <= 0 || h <= 0)
        return -1;
    if (!win->truecolour)
        return -1;

    if (video_k() != 16) {
        /* A picture has no outline to draw again at the panel's size:
           each of its pixels is the block it covers */
        for (int row = 0; row < h; row++) {
            if (y + row < 0 || y + row >= win->ch ||
                (win->clip && (y + row < win->cly || y + row >= win->cly + win->clh)))
                continue;
            const uint32_t *src = pixels + (long)row * w;
            int py0 = P(y + row), py1 = P(y + row + 1);
            for (int col = 0; col < w; col++) {
                if (x + col < 0 || x + col >= win->cw ||
                    (win->clip && (x + col < win->clx || x + col >= win->clx + win->clw)))
                    continue;
                buf_prect(win, P(x + col), py0, P(x + col + 1), py1, src[col]);
            }
        }
        return 0;
    }

    /* (held to the clip, when there is one) */
    int lo_x = win->clip ? win->clx : 0, hi_x = win->clip ? win->clx + win->clw : win->cw;
    int lo_y = win->clip ? win->cly : 0, hi_y = win->clip ? win->cly + win->clh : win->ch;
    if (lo_x < 0) lo_x = 0;
    if (lo_y < 0) lo_y = 0;
    if (hi_x > win->cw) hi_x = win->cw;
    if (hi_y > win->ch) hi_y = win->ch;
    for (int row = 0; row < h; row++) {
        int dy = y + row;
        if (dy < lo_y || dy >= hi_y)
            continue;
        /* A row that lands whole inside the window is a copy - which
           is the whole point of having asked for this format. */
        const uint32_t *src = pixels + (long)row * w;
        uint32_t *dst = (uint32_t *)win->content + (long)dy * win->cw;
        int from = x < lo_x ? lo_x - x : 0;
        int to = x + w > hi_x ? hi_x - x : w;
        for (int col = from; col < to; col++)
            dst[x + col] = src[col];
    }
    return 0;
}

/* The panel's own pixels, into the window's content as they are: a
   program that renders at the screen's scale (a web page) has nothing
   to gain from each pixel made a block */
int desktop_win_blit_hi(int winid, int owner, int x, int y, int w, int h,
                        const uint32_t *pixels)
{
    scene_changed();
    struct window *win = app_window(winid, owner);
    if (!win || !pixels || w <= 0 || h <= 0 || !win->truecolour)
        return -1;
    int lo_x = win->clip ? P(win->clx) : 0;
    int hi_x = win->clip ? P(win->clx + win->clw) : win->pcw;
    int lo_y = win->clip ? P(win->cly) : 0;
    int hi_y = win->clip ? P(win->cly + win->clh) : win->pch;
    if (lo_x < 0) lo_x = 0;
    if (lo_y < 0) lo_y = 0;
    if (hi_x > win->pcw) hi_x = win->pcw;
    if (hi_y > win->pch) hi_y = win->pch;
    for (int row = 0; row < h; row++) {
        int dy = y + row;
        if (dy < lo_y || dy >= hi_y)
            continue;
        const uint32_t *src = pixels + (long)row * w;
        uint32_t *dst = (uint32_t *)win->content + (long)dy * win->pcw;
        int from = x < lo_x ? lo_x - x : 0;
        int to = x + w > hi_x ? hi_x - x : w;
        for (int col = from; col < to; col++)
            dst[x + col] = src[col];
    }
    return 0;
}

int desktop_win_draw(int winid, int owner, const struct win_draw *d,
                     const char *s)
{
    scene_changed();
    int px = d->px > 0 && d->px <= 64 ? d->px : UI_PX;
    int font = d->font >= UI_BOLD && d->font <= UI_SERIF_BOLD ? d->font
                                                                : UI_SANS;
    if (d->op == WD_MEASURE || d->op == WD_LMEASURE)
        return s ? ui_font_width(font, px,
                                 d->op == WD_LMEASURE ? locale_text(s) : s)
                 : 0;

    struct window *win = app_window(winid, owner);
    if (!win)
        return -1;
    if (d->op == WD_CLIP) {            /* w or h 0: no clip */
        win->clip = d->w > 0 && d->h > 0;
        win->clx = d->x;
        win->cly = d->y;
        win->clw = d->w;
        win->clh = d->h;
        return 0;
    }
    if (!win->truecolour && desktop_win_truecolour(winid, owner) < 0)
        return -1;
    /* The window's own pixels, said explicitly: the compositor may be
       in the middle of a frame on another core, drawing somewhere else.
       With a clip they are the clip's part of them, and what is drawn
       is moved by as much - so that whatever an operation draws, it
       cannot leave the box. */
    struct gfx_surface t = { (uint32_t *)win->content, win->pcw, win->pch,
                             win->pcw, video_k() };
    struct win_draw moved = *d;
    int ox = 0, oy = 0;                /* where t starts in the window */
    if (win->clip) {
        int x0 = P(win->clx), y0 = P(win->cly);
        int x1 = P(win->clx + win->clw), y1 = P(win->cly + win->clh);
        if (x0 < 0) x0 = 0;
        if (y0 < 0) y0 = 0;
        if (x1 > win->pcw) x1 = win->pcw;
        if (y1 > win->pch) y1 = win->pch;
        if (x1 <= x0 || y1 <= y0) {
            /* (nothing of it shows; a text still says where it ends) */
            if ((d->op == WD_TEXT || d->op == WD_LTEXT) && s)
                return d->x + ui_font_width(font, px, d->op == WD_LTEXT
                                                          ? locale_text(s) : s);
            return d->op == WD_TEXT || d->op == WD_LTEXT || d->op == WD_CELLS ? d->x : 0;
        }
        t.px += (long)y0 * win->pcw + x0;
        t.w = x1 - x0;
        t.h = y1 - y0;
        ox = x0;
        oy = y0;
        moved.x -= win->clx;
        moved.y -= win->cly;
        if (d->op == WD_LINE || d->op == WD_THREAD) {
            moved.w -= win->clx;       /* (w and h are its other end) */
            moved.h -= win->cly;
        }
        if (d->op == WD_THREAD) {      /* ... and its two pulls */
            moved.font = WD_PACK(WD_PACKED_X(d->font) - win->clx,
                                 WD_PACKED_Y(d->font) - win->cly);
            moved.px = WD_PACK(WD_PACKED_X(d->px) - win->clx,
                               WD_PACKED_Y(d->px) - win->cly);
        }
        d = &moved;
    }
    int a = d->a < 0 ? 0 : d->a > 255 ? 255 : d->a;
    int r = d->r < 0 ? 0 : d->r;
    switch (d->op) {
    case WD_HOLD:
        return 0;               /* the compositor takes a window whole */
    case WD_GLASS: {
        /* the window's own background, mostly opaque: the desktop has
           no glass of its own for programs - and under Weave cloth: the
           background whole, and the grain over it */
        gfx_rrect16_s(&t, d->x * 16, d->y * 16, d->w * 16, d->h * 16,
                      r * 16, L.win_bg, ui_weave ? 255 : 230);
        if (ui_weave)
            gfx_grain_s(&t, d->x + r, d->y, d->w - 2 * r, d->h, ox, oy,
                        theme_dark ? 0xFFFFFF : 0x000000, GRAIN_INK);
        uint32_t c = L.win_bg;
        return (int)((((c >> 16) & 0xFF) * 77 + ((c >> 8) & 0xFF) * 150 +
                      (c & 0xFF) * 29) >> 8);
    }
    case WD_FILL:
        gfx_fill_s(&t, d->x, d->y, d->w, d->h, d->rgb, a);
        return 0;
    case WD_RRECT:
        gfx_rrect16_s(&t, d->x * 16, d->y * 16, d->w * 16, d->h * 16, r * 16,
                      d->rgb, a);
        return 0;
    case WD_RING:
        gfx_rring16_s(&t, d->x * 16, d->y * 16, d->w * 16, d->h * 16, r * 16,
                      16, d->rgb, a);
        return 0;
    case WD_GRAD:
        gfx_rrect_grad_s(&t, d->x, d->y, d->w, d->h, r, d->rgb, d->rgb2, a);
        return 0;
    case WD_DISC:
        gfx_disc16_s(&t, d->x * 16 + d->w * 8, d->y * 16 + d->w * 8,
                     d->w * 8, d->rgb, a);
        return 0;
    case WD_LINE:
        gfx_line16_s(&t, d->x * 16 + 8, d->y * 16 + 8, d->w * 16 + 8,
                     d->h * 16 + 8, r ? r : 16, d->rgb, a);
        return 0;
    case WD_GRAIN:
        gfx_grain_s(&t, d->x, d->y, d->w, d->h, ox, oy, d->rgb, r);
        return 0;
    case WD_STITCH:
        gfx_stitch_s(&t, d->x, d->y, d->w, d->h, r, d->rgb, a);
        return 0;
    case WD_KNOT:
        gfx_knot_s(&t, d->x, d->y, d->w, r, d->rgb, a);
        return 0;
    case WD_THREAD:
        gfx_thread_s(&t, d->x * 16 + 8, d->y * 16 + 8,
                     WD_PACKED_X(d->font) * 16 + 8,
                     WD_PACKED_Y(d->font) * 16 + 8,
                     WD_PACKED_X(d->px) * 16 + 8, WD_PACKED_Y(d->px) * 16 + 8,
                     d->w * 16 + 8, d->h * 16 + 8, r ? r : 16, d->rgb, a);
        return 0;
    case WD_MARK:
        mark_draw(&t, d->x, d->y, d->w, d->rgb, a);
        return 0;
    case WD_TEXT:
        return (s ? ui_font_text_s(&t, font, px, d->x, d->y, s, d->rgb) : d->x) +
               (win->clip ? win->clx : 0);
    case WD_LTEXT:
        return (s ? ui_font_text_s(&t, font, px, d->x, d->y,
                                   locale_text(s), d->rgb) : d->x) +
               (win->clip ? win->clx : 0);
    case WD_CELLS: {
        /* A cell is a character, not a byte: a Polish letter is two
           bytes of UTF-8 and one column */
        int col = 0;
        for (int i = 0; s && s[i]; col++) {
            char one[5];
            int n = 0;
            one[n++] = s[i++];
            while (s[i] && ((uint8_t)s[i] & 0xC0) == 0x80 && n < 4)
                one[n++] = s[i++];
            one[n] = 0;
            if (one[0] != ' ')
                ui_font_text_s(&t, font, px, d->x + col * d->w, d->y, one,
                               d->rgb);
        }
        return d->x + col * d->w + (win->clip ? win->clx : 0);
    }
    default:
        return -1;
    }
}

void desktop_ui_look(int which, uint32_t *out)
{
    struct look shown =
        which == 1 ? (ui_weave ? look_night : look_dark)
        : which == 2 ? (ui_weave ? look_linen : look_light) : L;
    int dark = which == 1 ? 1 : which == 2 ? 0 : theme_dark;
    if (ui_weave)
        shown.accent = thread_colour(dark);    /* the person's thread */
    const struct look *lk = &shown;
    int k = 0;
    out[k++] = (uint32_t)dark;
    out[k++] = lk->win_bg;
    if (ui_weave) {
        out[k++] = dark ? NIGHT_APP_FIELD : LINEN_APP_FIELD;
        out[k++] = dark ? NIGHT_APP_TEXT : LINEN_APP_TEXT;
        out[k++] = dark ? NIGHT_APP_DIM : LINEN_APP_DIM;
    } else {
        out[k++] = dark ? DARK_APP_FIELD : LIGHT_APP_FIELD;
        out[k++] = dark ? DARK_APP_TEXT : LIGHT_APP_TEXT;
        out[k++] = dark ? DARK_APP_DIM : LIGHT_APP_DIM;
    }
    out[k++] = lk->win_line;
    if (ui_weave) {
        out[k++] = dark ? NIGHT_APP_ROW : LINEN_APP_ROW;
        out[k++] = lk->accent;
        out[k++] = lk->accent_text;
        out[k++] = dark ? NIGHT_APP_DANGER : LINEN_APP_DANGER;
        out[k++] = dark ? NIGHT_APP_GOOD : LINEN_APP_GOOD;
    } else {
        out[k++] = dark ? DARK_APP_ROW : LIGHT_APP_ROW;
        out[k++] = lk->accent;
        out[k++] = lk->accent_text;
        out[k++] = dark ? DARK_APP_DANGER : LIGHT_APP_DANGER;
        out[k++] = dark ? DARK_APP_GOOD : LIGHT_APP_GOOD;
    }
    /* ProtonUI v2's words, after the eleven every program knows */
    out[k++] = ui_weave ? UI_STYLE_WEAVE
             : ui_win ? UI_STYLE_TASKBAR : UI_STYLE_BAR_DOCK;
    out[k++] = dark ? DYE_INDIGO_N : DYE_INDIGO_L;
    out[k++] = dark ? DYE_MADDER_N : DYE_MADDER_L;
    out[k++] = dark ? DYE_SAFFRON_N : DYE_SAFFRON_L;
    out[k++] = dark ? DYE_WELD_N : DYE_WELD_L;
    out[k++] = dark ? DYE_WOAD_N : DYE_WOAD_L;
    out[k++] = dark ? DYE_COCHINEAL_N : DYE_COCHINEAL_L;
    /* the person's own thread: the accent they chose */
    out[k++] = lk->accent;
    out[k++] = ui_weave ? GRAIN_INK : 0;  /* no grain but Weave's */
    out[k++] = CONTROL_R;
    out[k++] = DENSITY_POINTER;
}

int desktop_win_text(int winid, int owner, int x, int y, const char *s,
                     uint8_t color)
{
    scene_changed();
    struct window *win = app_window(winid, owner);
    if (!win)
        return -1;
    buf_text(win, x, y, s, buf_colour(win, color));
    return 0;
}

/* Takes the next window event into *out. Returns 1 when there was one,
   otherwise 0. */
int desktop_win_poll(int winid, int owner, void *out)
{
    struct window *win = app_window(winid, owner);
    if (!win)
        return -1;
    uint32_t flags = irq_save();
    int got = 0;
    uint32_t now = pit_ticks();
    if (win->looked && now != win->looked) {
        uint32_t gap = now - win->looked;
        win->look_gap = gap > win->look_gap ? gap
                                            : win->look_gap - win->look_gap / 8;
    }
    win->looked = now;
    if (win->ev_tail != win->ev_head) {
        *(struct wevent *)out = win->evq[win->ev_tail];
        win->ev_tail = (win->ev_tail + 1) % WEV_QLEN;
        got = 1;
    }
    irq_restore(flags);
    return got;
}


/* --- one frame of the kiosk ----------------------------------------
 *
 * Everything the ordinary desktop draws around a window - the bar, the
 * icons, the menu, the other windows - is missing here, and that is
 * the whole difference. What is left is a name for the screen, the one
 * window in the middle of it, and the single thing the environment
 * itself offers: restarting the machine.
 */
static int kiosk_uptime;           /* frames the program has been alive */
static char kiosk_why[64];         /* how its last try ended, when it gave up */

/* What the screen says under "will not start": how the last try ended,
   from the kernel's record of it. The words a photo of the screen has
   to carry, on a machine where nobody can read the serial port. */
static void kiosk_say_why(void)
{
    int code, at = 0;
    const char *why;
    uint64_t addr;
    char name[16];
    int n = 0;
    while (kiosk_app[n] && kiosk_app[n] != ' ' && n < 15) {
        name[n] = kiosk_app[n];
        n++;
    }
    name[n] = 0;
    at = cat(kiosk_why, 0, name);
    if (kiosk_pid < 0) {
        cat(kiosk_why, at, ": the program could not be loaded");
    } else if (!task_end_of(kiosk_pid, &code, &why, &addr)) {
        cat(kiosk_why, at, " ended at once");
    } else if (code >= 0 || !why[0]) {
        at = cat(kiosk_why, at, " ended with code ");
        if (code < 0) {
            at = cat(kiosk_why, at, "-");
            code = -code;
        }
        cat_num(kiosk_why, at, (uint32_t)code);
    } else {
        at = cat(kiosk_why, at, " was stopped: ");
        at = cat(kiosk_why, at, why);
        if (addr) {
            at = cat(kiosk_why, at, " at 0x");
            int digits = 1;
            while (digits < 16 && (addr >> (digits * 4)))
                digits++;
            for (int d = digits - 1; d >= 0 && at < 63; d--)
                kiosk_why[at++] = "0123456789abcdef"[(addr >> (d * 4)) & 15];
            kiosk_why[at] = 0;
        }
    }
    printk("[desktop] the kiosk gave up: %s\n", kiosk_why);
}

static void session_begin(void);

/* Out of the kiosk into the desktop, from the stick: what "Try it" on
   the installer's first screen and "Keep trying it" on its last one
   mean. In the compositor's own frame rather than in the program's
   call, because everything changed here is what the frame draws by.

   Whose session it is follows from the machine. A disk with a system
   of ours on it has accounts, and its lock screen asks for one, as at
   any start; a disk with nothing of ours (somebody's Windows, or no
   disk) has nobody to log in as and nowhere to keep an account made
   now, so the session is a guest's - the least anybody can be. */
static void kiosk_leave(void)
{
    kiosk = 0;
    kiosk_tried = 1;
    for (int i = 0; i < MAX_WIN; i++)
        if (wins[i].used && wins[i].owner == kiosk_pid)
            win_enqueue(&wins[i], WEV_CLOSE, 0, 0, 0);
    session_begin();
    look_refresh(1);
    scene_changed();
    printk("[desktop] out of the kiosk: a %s session\n",
           locked ? "locked" : "guest's");
}

static void kiosk_frame(int mx, int my)
{
    if (kiosk_leave_req) {
        kiosk_leave_req = 0;
        kiosk_leave();
        return;
    }

    /* The one program. Not running - never started, or ended - means
       starting it again: a kiosk with nothing in it is a machine that
       looks broken. A program that dies at once is a different matter,
       and after a few tries we stop and say so rather than flicker
       for ever. */
    if (kiosk_pid >= 0 && task_alive(kiosk_pid)) {
        if (++kiosk_uptime > 100)
            kiosk_launches = 0;    /* it ran; whatever it does now is fine */
    } else if (!kiosk_gave_up) {
        kiosk_uptime = 0;
        if (kiosk_wait > 0) {
            kiosk_wait--;
        } else if (kiosk_launches >= KIOSK_TRIES) {
            kiosk_gave_up = 1;
            kiosk_say_why();
        } else {
            kiosk_launches++;
            kiosk_pid = exec_spawn(kiosk_app);
            kiosk_wait = 33;                   /* a second before asking again */
        }
    }

    int bare = kiosk_bare();
    if (!bare) {
        ui_font_text_l(UI_BOLD, BAR_PX + 2, 14,
                       ui_font_baseline_in(BAR_PX + 2, kiosk_btn_y(),
                                           KIOSK_BTN_H),
                       "ThreadOS - installation", 0xFFFFFF);

        int bx = kiosk_btn_x(), by = kiosk_btn_y();
        int over = in_rect(mouse_x, mouse_y, bx, by, KIOSK_BTN_W,
                           KIOSK_BTN_H);
        gfx_frost(bx, by, KIOSK_BTN_W, KIOSK_BTN_H, KIOSK_BTN_H / 2, 6,
                  over ? L.accent : 0xFFFFFF, over ? 230 : 50);
        gfx_rring16(bx * 16, by * 16, KIOSK_BTN_W * 16, KIOSK_BTN_H * 16,
                    KIOSK_BTN_H * 8, 16, 0xFFFFFF, 110);
        int rw = ui_font_width_l(UI_SANS, UI_PX, "Restart");
        ui_font_text_l(UI_SANS, UI_PX, bx + (KIOSK_BTN_W - rw) / 2,
                       ui_baseline_in(by, KIOSK_BTN_H), "Restart", 0xFFFFFF);
    }

    /* The window, in the middle. It is put there every frame because
       in this mode nobody may move it - there is nowhere to move it
       to. One on the whole screen is already where it goes. */
    for (int i = 0; i < MAX_WIN; i++) {
        struct window *w = &wins[i];
        if (!w->used || !w->content)
            continue;
        if (!w->bare) {
            w->x = (video_w() - w->w) / 2;
            w->y = (video_h() - w->h) / 2;
            if (w->y < 30)
                w->y = 30;
        }
        w->minimized = 0;
        w->desk = cur_desk;
        focus_idx = i;
        draw_window(w);
    }

    if (kiosk_gave_up) {
        const char *a = locale_text("The installer will not start");
        const char *b = locale_text("Restart the machine");
        int cx = video_w() / 2, cy = video_h() / 2;
        ui_font_text(UI_BOLD, TITLE_PX, cx - ui_font_width(UI_BOLD, TITLE_PX, a) / 2,
                     cy, a, 0xFFFFFF);
        ui_font_text(UI_SANS, UI_PX, cx - ui_text_width(b) / 2, cy + 18, b,
                     0xFFFFFF);
        ui_font_text(UI_SANS, UI_PX, cx - ui_text_width(kiosk_why) / 2,
                     cy + 40, kiosk_why, 0xFFFFFF);
    }

    draw_hint();
    draw_cursor(mx, my);
    video_present();
    frames++;
    task_sleep(30);
}

/* --- The beat --------------------------------------------------------------
 *
 * Fifty frames a second, kept by the clock. Sleeping a fixed time after
 * every frame made the beat as slow as the drawing plus the sleep, and
 * as uneven as the drawing: a heavy frame pushed every frame after it.
 * Now each frame has its moment, two ticks after the one before, and
 * sleeps only what is left of it; one that ran past its moment does
 * not try to catch up - it gives the others one tick and the beat
 * starts again from there.
 *
 * What it costs is counted over each second: how many frames, and how
 * much of the second went on drawing them ('screen' says both).
 */
#define FRAME_TICKS (100 / FRAME_HZ)   /* 20 ms at 100 ticks a second */

static uint32_t frame_due;
static uint32_t stat_from, stat_frames, stat_busy, stat_drawn;
static int fps_last = -1, busy_last, drawn_last;
/* What the last frame actually drawn was drawn from */
static uint32_t seq_drawn, frame_drawn;
static int mx_drawn = -1, my_drawn, buttons_drawn;

static void frame_done(uint32_t began)
{
    uint32_t now = pit_ticks();
    stat_frames++;
    stat_busy += now - began;
    if (now - stat_from >= 100) {
        fps_last = (int)(stat_frames * 100 / (now - stat_from));
        busy_last = (int)(stat_busy * 100 / (now - stat_from));
        drawn_last = (int)(stat_drawn * 100 / (now - stat_from));
        stat_from = now;
        stat_frames = 0;
        stat_busy = 0;
        stat_drawn = 0;
    }
    frame_due += FRAME_TICKS;
    if ((int32_t)(frame_due - now) <= 0)
        frame_due = now + 1;
    task_sleep((frame_due - now) * 10);
}

int desktop_frame_stats(int *fps, int *busy, int *drawn)
{
    if (fps_last < 0)
        return 0;
    *fps = fps_last;
    *busy = busy_last;
    *drawn = drawn_last;
    return 1;
}

/* --- The scale, changed while the desktop runs -------------------------
 *
 * 'set scale 150', or a choice in Appearance, and the desktop takes it
 * up within a second - not at the next start. The panel and its buffer
 * stay what they are; what changes is how many logical pixels it is,
 * and with that everything kept at the panel's size for the old scale:
 * the icons, the dock's kept glass, the bar's strip, and every program's
 * window buffer. A window keeps its logical size where the smaller
 * desktop still has room for it, is brought back inside where it does
 * not, and a maximised one fills the new room. Its program is told the
 * size, as after a resize, and draws itself again at the new scale; in
 * the meantime what it had drawn is carried over, enlarged or reduced,
 * so nothing goes blank while it does. */
static int scale_now;                  /* the setting the desktop runs with */
static char res_now[CONFIG_VAL_MAX];   /* ... and the 'resolution' one */

/* The 'resolution' setting as a mode: "1280x800", or 0x0 for the
   panel's own ("native", or anything that is not a mode) */
static void resolution_wanted(int *w, int *h)
{
    const char *res = config_get("resolution");
    int rw = 0, rh = 0;
    if (res && res[0] >= '1' && res[0] <= '9') {
        const char *q = res;
        while (*q >= '0' && *q <= '9')
            rw = rw * 10 + (*q++ - '0');
        if (*q == 'x' || *q == 'X') {
            q++;
            while (*q >= '0' && *q <= '9')
                rh = rh * 10 + (*q++ - '0');
        }
        if (rw < 320 || rh < 200 || rw > 7680 || rh > 4320)
            rw = rh = 0;
    }
    int i = 0;
    for (; res && res[i] && i < CONFIG_VAL_MAX - 1; i++)
        res_now[i] = res[i];
    res_now[i] = 0;
    *w = rw;
    *h = rh;
}

static void rebuffer(struct window *w)
{
    int cw = w->w - 2, ch = w->h - TH - 2;
    if (cw < 8) cw = 8;
    if (ch < 8) ch = 8;
    int pcw = PC(cw), pch = PC(ch);
    uint32_t bpp = w->truecolour ? 4u : 1u;
    uint32_t bytes = (uint32_t)(pcw * pch) * bpp;
    /* (one that waits for memory is no reason to send programs to the
       disk every second: see display_refresh) */
    uint8_t *buf = w->cramped ? (uint8_t *)0 : win_buf_alloc(bytes);
    /* No room for the old pixels and the new ones at once: then without
       the old, which are only there to look at until the program has
       drawn itself for its new size */
    int blank = !buf;
    if (blank) {
        anim_let_go(0);
        buf = (uint8_t *)(uintptr_t)pmm_trade_contiguous(
            (uint32_t)(uintptr_t)w->content,
            (w->content_bytes + 4095) / 4096, (bytes + 4095) / 4096);
        w->cramped = !buf;
        if (!buf)
            return;                /* it stays as it was, a little off */
        memset(buf, 0, bytes);
    }
    for (int y = 0; y < pch && !blank; y++) {
        int oy = (int)((long)y * w->pch / pch);
        for (int x = 0; x < pcw; x++) {
            int ox = (int)((long)x * w->pcw / pcw);
            long from = (long)oy * w->pcw + ox, to = (long)y * pcw + x;
            if (w->truecolour)
                ((uint32_t *)buf)[to] = ((const uint32_t *)w->content)[from];
            else
                buf[to] = w->content[from];
        }
    }
    if (!blank)
        win_buf_free(w->content, w->content_bytes);
    w->content = buf;
    w->content_bytes = bytes;
    w->cw = cw;
    w->ch = ch;
    w->pcw = pcw;
    w->pch = pch;
    win_enqueue(w, WEV_SIZE, cw, ch, video_k() << 8);
}

/* A rectangle brought inside the room between the bar and the dock */
static void fit_rect(int *x, int *y, int *w, int *h)
{
    int room_h = work_bottom() - work_top();
    int l = work_left(), r = work_right();
    if (*w > r - l) *w = r - l;
    if (*h > room_h) *h = room_h;
    if (*x + *w > r) *x = r - *w;
    if (*x < l) *x = l;
    if (*y + *h > work_bottom()) *y = work_bottom() - *h;
    if (*y < work_top()) *y = work_top();
}

static void relayout(void)
{
    menu_open = 0;
    tmenu = -1;
    search_close();
    snap_hint = SNAP_NONE;
    drag_idx = resize_idx = content_drag = -1;
    unmax_pending = 0;

    if (dock_keep)
        win_buf_free((uint8_t *)dock_keep, dock_keep_room * 4u);
    dock_keep = (uint32_t *)0;
    dock_keep_tried = 0;
    dock_kept = 0;
    anim_let_go(1);            /* sized for the old scale, and in the way */

    for (int i = 0; i < MAX_WIN; i++) {
        struct window *w = &wins[i];
        if (!w->used)
            continue;
        w->anim = 0;
        if (w->full) {
            w->x = 0;
            w->y = 0;
            w->w = video_w();
            w->h = video_h();
            fit_rect(&w->rx, &w->ry, &w->rw, &w->rh);
        } else if (w->maxed) {
            w->x = work_left();
            w->y = work_top();
            w->w = work_right() - work_left();
            w->h = work_bottom() - work_top();
            fit_rect(&w->rx, &w->ry, &w->rw, &w->rh);
        } else {
            fit_rect(&w->x, &w->y, &w->w, &w->h);
        }
        if (w->content && w->owner >= 0)
            rebuffer(w);
    }
    look_refresh(1);           /* the bar's strip, at the new scale */
}

static void display_refresh(void)
{
    /* Windows there was no memory for when the last change came: another
       may have closed since */
    for (int i = 0; i < MAX_WIN; i++)
        if (wins[i].used && wins[i].content && wins[i].cramped)
            rebuffer(&wins[i]);

    /* The mode first - where it is ours to set: the panel gets another
       size, and the scale is decided again for it */
    const char *res = config_get("resolution");
    if (res && strcmp(res, res_now)) {
        int rw, rh;
        resolution_wanted(&rw, &rh);
        if (video_set_mode(rw, rh) == 1) {
            gfx_screen_changed();
            relayout();
        }
    }

    int wish = (int)config_get_num("scale", 0);
    if (wish == scale_now)
        return;
    scale_now = wish;
    int was = video_k();
    video_set_scale(wish);
    video_rescale();
    if (video_k() != was)
        relayout();
}

/* --- The screen going dark when nobody is there ------------------------
 *
 * Nothing touched for 'screenoff' seconds and the screen goes black.
 * For the last ten seconds before that - the last half, when the whole
 * wait is shorter than twenty - it is dimmed: the warning a person
 * reading something gets in time to move the mouse. Any key, any
 * movement, any click brings it back, and the one that did goes no
 * further: a click meant to wake the screen must not close a window
 * nobody could see, and a key must not land in a field. With
 * 'lockoff' the lock is up when it comes back - the lock is put up as
 * it goes dark, so the moment in between is not an open desktop.
 *
 * Where the panel's light is ours (kernel/backlight.c) it goes out as
 * well; a monitor stays lit, showing nothing. And nothing is drawn while
 * it is dark - one black frame goes out and the loop only watches for
 * somebody coming back.
 */
static uint32_t idle_from;             /* pit_ticks() of the last input */
static uint32_t idle_seen;             /* mouse_activity() at the last look */
static volatile int dark;              /* 0 on, 1 dimmed, 2 dark */
static int dark_shown;                 /* the black frame has gone out */
static int wake_hold;                  /* a click that woke it, until let go */
static uint32_t off_s = 600;           /* the settings, read once a second */
static int dim_on = 1, lock_on_dark;
static uint32_t lock_delay;            /* seconds of dark before the lock */
static uint32_t dark_since;            /* pit_ticks() when it went dark */

#define DIM_ALPHA 140                  /* a little more than half as bright */

static void idle_settings(void)
{
    off_s = config_get_num("screenoff", 600);
    if (off_s > 86400)
        off_s = 86400;
    dim_on = config_get_num("screendim", 1) != 0;
    /* 'lockafter': "never", or how long after the screen goes dark the
       lock comes - a glance back within it needs no password. Without
       it, the older 'lockoff' switch: at once, or never. */
    const char *after = config_get("lockafter");
    if (after && after[0]) {
        lock_on_dark = strcmp(after, "never") != 0;
        lock_delay = (uint32_t)config_get_num("lockafter", 0);
        if (lock_delay > 86400)
            lock_delay = 86400;
    } else {
        lock_on_dark = config_get_num("lockoff", 0) != 0;
        lock_delay = 0;
    }
    /* The pointer's two settings live here too: the desktop reads the
       settings once a second anyway, and the mouse driver should not
       be parsing text in an interrupt */
    mouse_set_speed((int)config_get_num("pointer", 100));
    mouse_set_natural(config_get_num("natural", 0) != 0);

    /* The dock's side and its magnifying, and the bar's hiding. A dock
       that moves takes the room of the windows that fill it along. */
    const char *pos = config_get("dockpos");
    int side = pos && !strcmp(pos, "left") ? DOCK_SIDE_LEFT
               : pos && !strcmp(pos, "right") ? DOCK_SIDE_RIGHT
                                              : DOCK_SIDE_BOTTOM;
    dock_magnify = config_get_num("dockmag", 0) != 0;
    bar_autohide = config_get_num("barhide", 0) != 0;
    const char *lay = config_get("layout");
    /* ThreadOS's own style unless one of the other two was chosen, and
       in the kiosk whatever the setting says: the installer was drawn in
       it (docs/weave/canvas/Install*) */
    int win = lay && !strcmp(lay, "windows");
    int weave = kiosk || !(win || (lay && !strcmp(lay, "mac")));
    int win_style = weave || win;
    if (win_style != ui_win || weave != ui_weave) {
        int th0 = TH;
        ui_win = win_style;
        ui_weave = weave;
        /* Weave's title bar is taller: a window keeps its content's size
           and grows by the difference (one filling its room is fitted
           to it again by relayout, its size to come back to grows) */
        for (int i = 0; i < MAX_WIN; i++) {
            struct window *w = &wins[i];
            if (!w->used)
                continue;
            if (w->full || w->maxed)
                w->rh += TH - th0;
            else
                w->h += TH - th0;
        }
        fonts_use_inter(weave);        /* Weave's letters are Inter's */
        art_cached = 0;                /* and its pictures its own icons */
        art_pool_used = 0;
        dock_moved = 1;
        printk("[desktop] the %s style\n",
               ui_weave ? "Weave" : ui_win ? "Windows" : "Mac");
        /* every window draws itself again in it: the look a program
           reads names the style, and its panels become cloth */
        for (int i = 0; i < MAX_WIN; i++)
            if (wins[i].used)
                win_enqueue(&wins[i], WEV_LOOK, 0, 0, 0);
    }
    int hide = config_get_num("dockhide", 0) != 0;
    if (hide != dock_autohide) {
        dock_autohide = hide;
        dock_moved = 1;                /* the windows' room changes */
    }
    if (dock_want() != dock_size) {    /* a larger one takes more of it */
        dock_size = dock_want();
        dock_moved = 1;
    }
    if (side != dock_side) {
        dock_side = side;
        dock_moved = 1;
        printk("[desktop] the dock moves to the %s\n",
               side == DOCK_SIDE_LEFT ? "left" : side == DOCK_SIDE_RIGHT
                                                     ? "right" : "bottom");
    }
}

static int dock_shown(void)
{
    return (full_win() < 0 && !dock_autohide) || dock_peek;
}

/* Once a frame, over a full-screen window: the pointer at the very edge
   the dock stands at brings it out, and it stays while the pointer is
   on it; the same for the bar at the top */
static void peek_step(void)
{
    int full = full_win() >= 0;
    if (!full && !dock_autohide) {
        bar_peek = dock_peek = 0;
        return;
    }
    int was = bar_peek + 2 * dock_peek;
    if (!full)
        bar_peek = 0;
    else if (mouse_y < 3)
        bar_peek = 1;
    else if (mouse_y >= BAR_H + TH && !menu_on_bar())
        bar_peek = 0;            /* (kept over the slid-out title bar) */
    struct dock d;
    dock_geom(&d);
    int edge = dock_side == DOCK_SIDE_LEFT ? mouse_x < 3
               : dock_side == DOCK_SIDE_RIGHT ? mouse_x >= video_w() - 3
                                              : mouse_y >= video_h() - 3;
    if (edge)
        dock_peek = 1;
    else if (!in_rect(mouse_x, mouse_y, d.x - 8, d.y - 8, d.w + 16,
                      d.h + 16) && tmenu < 0)
        dock_peek = 0;
    if (was != bar_peek + 2 * dock_peek)
        scene_changed();
}

/* Once a frame: magnification comes in while the pointer is over the
   dock and goes when it leaves - a quarter of the way a frame */
static void dock_magnify_step(void)
{
    int target = 0;
    if (dock_magnify && !ui_win && !locked && dark != 2) {
        int keep = dock_mag_level;
        dock_mag_level = 0;
        struct dock d;
        dock_geom(&d);
        dock_mag_level = keep;
        int reach = d.tile;
        target = in_rect(mouse_x, mouse_y, d.x - reach, d.y - reach,
                         d.w + 2 * reach, d.h + 2 * reach) ? 256 : 0;
    }
    if (dock_mag_level != target) {
        dock_mag_level += target > dock_mag_level ? 64 : -64;
        if (dock_mag_level < 0)
            dock_mag_level = 0;
        if (dock_mag_level > 256)
            dock_mag_level = 256;
        scene_changed();
    }
}

/* Whether the screen went dark with nobody there */
static int screen_off(void)
{
    return dark == 2;
}

/* A key. 1 = it was there only to wake the screen. */
static int idle_key(void)
{
    idle_from = pit_ticks();
    return dark == 2;
}

/* Once a frame: is anybody there, and how dark should the screen be.
   Returns the buttons to pass on - none while the click that woke a
   dark screen is held down. */
static int idle_frame(int buttons)
{
    uint32_t now = pit_ticks();
    uint32_t a = mouse_activity();

    if (a != idle_seen) {
        idle_seen = a;
        if (dark == 2 && (buttons & 7))
            wake_hold = 1;
        idle_from = now;
    }
    if (wake_hold) {
        if (!(buttons & 7))
            wake_hold = 0;
        buttons = 0;
    }

    int was = dark, now_dark = 0;
    if (off_s && !kiosk) {
        uint32_t idle = (now - idle_from) / 100;
        uint32_t lead = off_s >= 20 ? 10 : off_s / 2;
        if (idle >= off_s)
            now_dark = 2;
        else if (dim_on && idle >= off_s - lead)
            now_dark = 1;
    }
    /* The machine asleep is dark whoever touches it: what wakes it is
       decided elsewhere (kernel/power.c), and it comes back lit */
    if (suspend_asleep()) {
        now_dark = 2;
        idle_from = now;
    }
    dark = now_dark;
    if (dark == 2 && was != 2) {
        dark_shown = 0;
        dark_since = now;
    }
    backlight_dark(dark == 2);
    if (dark == 2 && lock_on_dark && !locked && !setup_mode &&
        now - dark_since >= lock_delay * 100)
        desktop_lock();
    return buttons;
}

static void desktop_thread(void *arg)
{
    (void)arg;
    idle_from = pit_ticks();
    idle_seen = mouse_activity();
    /* How large a logical pixel is. Zero - the default - means the
       panel decides (kernel/video.c): a laptop's 1080 rows get one and
       a half, 1440 two, anything of 768 or fewer one. A person who
       disagrees says so once - 'scale 125', in per cent - and it is
       remembered, like the background and the wallpaper. */
    scale_now = (int)config_get_num("scale", 0);
    video_set_scale(scale_now);

    /* The resolution: the panel's own (its EDID says which), unless the
       'resolution' setting names one - "1024x768". Without either, the
       mode the loader left (640x480 when it left none); without a
       framebuffer at all, mode 13h (320x200). On QEMU's standard VGA
       the loader's mode is taken over (kernel/video.c); on any other
       card it stays what the loader set. */
    int rw, rh;
    resolution_wanted(&rw, &rh);
    if (video_init_vesa(rw, rh) < 0)
        video_init();
    else if (rw && rh)
        video_set_mode(rw, rh);    /* over a loader's mode, where the card
                                      lets another be set (kernel/video.c) */

    /* The palette, for the programs' windows and for a screen of 256
       colours. What each entry means has not changed since the first
       window was drawn - programs count on it. */
    video_set_palette(COL_BAR, 211, 211, 211);   /* light grey */
    video_set_palette(COL_WIN, 227, 227, 227);   /* the grey window background */
    video_set_palette(COL_TBBTN, 105, 105, 105); /* dark grey */
    video_set_palette(COL_ICON, 255, 162, 0);    /* orange */
    video_set_palette(COL_LINE, 150, 150, 150);
    video_set_palette(COL_WIN_HI, 247, 247, 247);
    video_set_palette(COL_TITLE_OFF, 178, 178, 178);
    video_set_palette(COL_TBBTN_OFF, 146, 146, 146);
    video_set_palette(COL_DIM, 73, 73, 73);
    video_set_palette(COL_ICON_LO, 186, 113, 0);

    icons_read_list();         /* which programs the dock holds, if the disk says */
    icons_add_packages();      /* and the packages that ask for a tile */
    if (desktop_read_items())
        desktop_layout_load();
    wallpaper_load();          /* and the wallpaper, if the settings name one */
    look_refresh(1);           /* the theme, and the background drawn once */
    bar_until = 3 * FRAME_HZ;

    for (;;) {
        uint32_t began = pit_ticks();
        reap_windows();
        look_refresh(0);
        anim_settle();
        if (packages_changed) {
            packages_changed = 0;
            icons_add_packages();
        }
        /* The Desktop folder and the schedule are read again only
           when the file system is free. The installer's format is in
           it for a minute and more, and a desktop waiting there draws
           nothing for as long - the installer's percentage included.
           What is passed over is read on a later turn. The kiosk has
           neither: it is the installer alone. */
        int disk_free = !kiosk && !fs_busy();
        if (disk_free && frames && frames % (2 * FRAME_HZ) == 0 &&
            desktop_read_items())
            desktop_layout_load();
        if (disk_free && frames % FRAME_HZ == 0)
            schedule_step();

        int mx, my, buttons;
        mouse_get(&mx, &my, &buttons);
        buttons = idle_frame(buttons);
        input_step(&mx, &my, &buttons);
        if (dock_moved) {               /* Settings moved the dock */
            dock_moved = 0;
            relayout();
        }
        handle_input(mx, my, buttons);
        peek_step();
        dock_magnify_step();

        if (dark == 2) {
            if (!dark_shown) {
                gfx_fill(0, 0, video_w(), video_h(), 0x000000, 255);
                video_present();
                dark_shown = 1;
            }
            frames++;
            frame_done(began);
            continue;
        }

        /* A frame that would be the last one again is not drawn. The
           last one sent the card nothing, and since then no input has
           come and no program has changed a window: drawing it would
           cost most of the machine's time to show the same picture.
           Anything that moves - a window opening, the island growing -
           changes the screen every frame and so is drawn every frame;
           what changes with time alone - the clock, the bar hiding, a
           notification's end - is caught by the frame drawn anyway five
           times a second. */
        uint32_t seq = scene_seq;
        if (video_present_rows() == 0 && seq == seq_drawn &&
            mx == mx_drawn && my == my_drawn && buttons == buttons_drawn &&
            frames - frame_drawn < FRAME_HZ / 5) {
            frames++;
            frame_done(began);
            continue;
        }
        seq_drawn = seq;
        mx_drawn = mx;
        my_drawn = my;
        buttons_drawn = buttons;
        frame_drawn = frames;
        stat_drawn++;

        draw_background();

        if (locked) {
            draw_lock();
            if (dark == 1)
                gfx_fill(0, 0, video_w(), video_h(), 0x000000, DIM_ALPHA);
            draw_cursor(mx, my);
            video_present();
            frames++;
            frame_done(began);
            continue;
        }

        if (kiosk) {
            kiosk_frame(mx, my);
            continue;
        }

        draw_desktop_icons();

        int ord[MAX_WIN];
        int n = zorder(ord);
        for (int k = 0; k < n; k++)      /* from the bottom up (Z order) */
            draw_window(&wins[ord[k]]);

        /* The place a dragged window would take: a pane of the accent
           colour, faint, with its edge drawn - the question, before
           letting go answers it */
        if (snap_hint != SNAP_NONE) {
            int hx, hy, hw, hh;
            snap_geom(snap_hint, &hx, &hy, &hw, &hh);
            hx += 4;
            hy += 4;
            hw -= 8;
            hh -= 8;
            gfx_rrect(hx, hy, hw, hh, WR, L.accent, 60);
            gfx_rring16(hx * 16, hy * 16, hw * 16, hh * 16, WR * 16, 32,
                        L.accent, 220);
        }

        if (bar_visible()) {
            draw_bar();
            draw_full_title();
        }
        if (dock_shown())
            draw_dock();
        draw_island();             /* passing things, under what is asked for */
        draw_threads();
        draw_tmenu();
        draw_menu();
        draw_context_menu();
        draw_loom_view();
        draw_search();
        draw_status_card();
        draw_ask();
        /* What was just saved stays on the screen for a moment - the
           hint itself lives one frame, so it is asked for again until
           the moment is up. */
        if (shot_frames > 0) {
            shot_frames--;
            if (shot_note)
                hint_at(8, BAR_H + 4, shot_note);
        }
        draw_hint();               /* above everything, including the menu */
        if (dark == 1)
            gfx_fill(0, 0, video_w(), video_h(), 0x000000, DIM_ALPHA);
        draw_cursor(mx, my);

        video_present();                      /* the finished frame -> the screen */

        if (shot_wanted) {                    /* a whole frame, nothing half drawn */
            shot_wanted = 0;
            save_screenshot();
        }
        frames++;
        frame_done(began);
    }
}

int desktop_installing(void)
{
    return kiosk;
}

/* Is this process the kiosk's one program (SYS64_INSTALL_STEP) */
int desktop_kiosk_is(int pid)
{
    return kiosk && pid >= 0 && pid == kiosk_pid;
}

int desktop_start_kiosk(const char *program)
{
    /* Only before the compositor is up: a desktop already on the
       screen cannot become a kiosk, because the windows that are
       already open would have nowhere to go. */
    if (compositor_running || !program)
        return 0;
    kiosk = 1;
    kiosk_app = program;
    desktop_start();
    return 1;
}

/* Who the desktop is for, as it starts: the first-start card, the lock
   screen, or straight in for an account with no password - and, out of
   the kiosk on a disk with nothing of ours, a guest (kiosk_leave). */
static void session_begin(void)
{
    user_session_guest();
    setup_mode = user_setup_required();
    locked = 1;
    lock_out = !setup_mode;
    lock_wrong = 0;
    if (setup_mode)
        welcome_begin();
    lock_user_len = 5;
    memcpy(lock_user, "admin", 6);
    lock_len = 0;
    lock_pass[0] = 0;
    lock_field = 1;
    if (!setup_mode && user_auto_login() == 0)
        locked = 0;
    if (kiosk_tried && !fs_ready()) {
        setup_mode = 0;
        locked = 0;
    }
}

int desktop_kiosk_ask(int pid, int op, int arg)
{
    if (!desktop_kiosk_is(pid))
        return -1;
    switch (op) {
    case KIOSK_RESTART:
        printk("Restarting...\n");
        if (!acpi_reboot())
            outb(0x64, 0xFE);
        return -1;
    case KIOSK_OFF:
        printk("Switching off...\n");
        acpi_poweroff();
        return -1;
    case KIOSK_LEAVE:
        kiosk_leave_req = 1;
        return 0;
    case KIOSK_LANGUAGE:
        return config_set_session("language", arg ? "pl" : "en");
    default:
        return -1;
    }
}

void desktop_start(void)
{
    if (compositor_running)                      /* one compositor is enough */
        return;
    compositor_running = 1;

    if (!kiosk)
        session_begin();

    /* From here the screen is the compositor's. Whatever used to write
       into the corner of the text screen - the mouse's position, the
       uptime - would now be drawing on top of the desktop. And the
       start is over: the loading screen's watch stops with it. */
    vga_screen_taken(1);
    boot_splash_end();

    prev_key_handler = keyboard_console_handler();  /* the shell of the visible console */
    keyboard_set_override(desktop_on_key);          /* keys -> the focused window */
    keyboard_set_raw_handler(desktop_on_raw);       /* ... and as keys, if it asks */
    keyboard_set_fkey_override(desktop_on_fkey);    /* ...and Alt+F4 */
    task_create("desktop", desktop_thread, (void *)0);
}
