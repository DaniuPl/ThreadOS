/* gfiles - a file manager in a window (ring 3)
 *
 * What was here before listed eight names in a window the size of a
 * postage stamp and showed the first hundred bytes of one of them.
 * That proved the path "disk -> click -> read -> drawing"; it was not
 * a file manager. A file manager is where a person GOES to find a
 * file: it says how big things are, it walks into directories and back
 * out of them, it hands a file to the program that opens it, and it
 * throws one away when asked twice.
 *
 * So: a list with sizes, directories marked and walkable, the name of
 * the directory in the window's own title, "Open" that hands the
 * chosen file to its program, and "Remove" that asks first.
 *
 * Then what a person expects of one after using any other: the
 * folders as a tree down the left, so that where one is stands in the
 * picture of where everything is; a folder made from here; a file cut
 * or copied in one folder and pasted in another; and a double click
 * that opens, instead of a click and then a button.
 *
 * The tree is read by walking: every folder that is open in it is
 * listed, twice a second, which for a tree a person opened by hand is
 * a handful of system calls.
 *
 * Sticks and memory cards are places of their own beside the disk: the
 * kernel has each as a folder, /media/NAME, for as long as it is
 * plugged in (kernel/media.c), and here it is its name and nothing
 * about where that folder is. Between two disks nothing can simply be
 * renamed, so what is cut on one and pasted on the other is copied and
 * then removed; a copy takes its time, says how far it is and stops on
 * Esc; and there is no Trash on a stick - one that filled up with what
 * somebody thought was deleted would be a riddle on the next computer -
 * so there a file is deleted for good, and the question says so.
 */

#include "uapi.h"
#include "ugui.h"
#include "ubytes.h"

#define W0 500
#define H0 280
#define HEAD_H 32             /* the heading and the three buttons */
#define BTN_H 22
#define TOOL_H 30             /* the second row: Up, New folder, Cut, Copy, Paste */
#define TREE_W 140            /* the folder tree down the left */
#define LIST_X 141            /* the list, right of the tree and its line */
#define ROW_Y0 68             /* the first row: under both bars, and a gap */
#define NAME_X 177            /* a name, right of its picture */
#define ROW_H 20
#define FOOT_H 24             /* the status line along the bottom */
#define MAXF 4096             /* names kept; the window scrolls through them */
#define NAME_LEN 256          /* the longest the file system has, and its end */
#define NAME_POOL 196608      /* room for the names of one folder */
#define EDIT_W 56             /* the three buttons, kept at the right edge */
#define DEL_W 70
#define NAME_W 70
#define UP_W 40               /* the tools, from the left edge */
#define NEW_W 86
#define CUT_W 44
#define COPY_W 50
#define PASTE_W 54
#define TOOL_GAP 6
#define TREE_Y0 70            /* the tree's first line */
#define TREE_ROW_H 18
#define TREE_STEP 12          /* how far in a folder sits from its parent */
#define MAXNODES 128
#define PATH_LEN 512
#define DOUBLE_TICKS 50       /* two clicks this close (100 Hz) are one double */

struct entry {
    const char *name;         /* in the pool, until the folder is read again */
    uint64_t size;
    int is_dir;
};

/* One found while reading a folder, with its name in it */
struct found {
    char name[NAME_LEN];
    uint64_t size;
    int is_dir;
};

static struct entry items[MAXF];
static char name_pool[NAME_POOL];
static int count;
static int top;               /* the first row shown */
static int chosen = -1;       /* which row, or -1 */
/* The question before a deletion. It used to be asked by making the
   second click on the same button mean something different from the
   first - which works, and which nobody can guess. Now it is a panel
   over the window with two buttons on it, and the words on them say
   what each does. */
static struct ug ui;
static struct ug_modal ask;
static char ask_line[128];
/* What the question was about. The list is read again while the question
   is up, and a row's number may by then be another file's. */
static char ask_path[PATH_LEN];
static char ask_name[NAME_LEN];
static int ask_dir, ask_for_good;
/* A new name, and a new folder's name, are asked for in the status
   line, the way the editor asks for a file name: a window to move,
   focus and close, for one word of text, is a window nobody wants. */
#define ASK_RENAME 1
#define ASK_FOLDER 2
static int asking;            /* 0, or which of the two */
static char answer[NAME_LEN];
static int alen;
static char note[160];
static char here[PATH_LEN];   /* the directory we are looking at */
static char home_dir[PATH_LEN];
static char trash_dir[PATH_LEN];
static char trash_index[PATH_LEN];
static int in_trash;
static int empty_asked;

/* Where each thing in the Trash came from. The records are what Files
   and Gallery (user64/ggallery.c) have always kept in ~/.Trash/.index;
   what does not fit one - a long name, a path deep in some folder, the
   sixty-fifth thing - goes into .paths beside it, name and path one
   after the other, each with its zero. */
#define TRASH_MAX 64
#define TRASH_NAME 32
#define TRASH_PATH 64
struct trash_record {
    char name[TRASH_NAME];
    char path[TRASH_PATH];
};
#define TRASH_ALL 512
#define TRASH_TEXT 65536
static struct {
    const char *name, *path;
} trashed[TRASH_ALL];
static int ntrashed;
static char trash_text[TRASH_TEXT];
static int trash_used;
static char trash_paths[PATH_LEN];

static int free_name(char *out, const char *name);
static void trash_load(void);
static int trash_add(const char *name, const char *path);
static int trash_save(void);
static int trash_find(const char *name);
static void trash_forget(const char *name);
static int trash_unique_name(char *out, const char *dir, const char *name);
static void draw(void);

/* What Cut or Copy picked up: the whole path, because the paste
   happens somewhere else */
static char clip[PATH_LEN];
static int clip_cut;
static int clip_dir;

/* A double click is two clicks on one row, close together */
static uint32_t last_click;
static int last_row = -1;

/* The tree: every folder on the way to here, and every folder a person
   opened by hand, flattened into the lines it is drawn as */
struct node {
    char path[PATH_LEN];
    int depth;
    int open;
};
static struct node nodes[MAXNODES];
static int nnodes;
static int ttop;              /* the first line of the tree shown */
static char opened[MAXNODES][PATH_LEN];
static int nopened;

/* The sticks and cards plugged in */
#define VOLS_MAX 8
static struct media_info vols[VOLS_MAX];
static int nvols;

static int wv;                 /* the style is Weave */
static int wv_top;             /* the first row of tiles, or of the list */
static int wv_det_of = -1;     /* the row the details on the right are of */

static int cw = W0, ch = H0;
static int winid = -1;

/* The buttons hold the right-hand edge, whatever the window has been
   pulled to - nailed to a number they end up in the middle of a
   maximised window. */
static int del_x(void)  { return cw - 10 - DEL_W; }
static int edit_x(void) { return del_x() - 6 - EDIT_W; }
static int name_x(void) { return edit_x() - 6 - NAME_W; }

/* The tools sit from the left, one after the other */
#define TOOL_UP    0
#define TOOL_NEW   1
#define TOOL_CUT   2
#define TOOL_COPY  3
#define TOOL_PASTE 4
#define TOOLS      5
static const int tool_w[TOOLS] = { UP_W, NEW_W, CUT_W, COPY_W, PASTE_W };
static const char *const tool_name[TOOLS] = {
    "Up", "New folder", "Cut", "Copy", "Paste"
};

static int tool_x(int t)
{
    int x = 10;
    for (int i = 0; i < t; i++)
        x += tool_w[i] + TOOL_GAP;
    return x;
}

static int rows_shown(void)
{
    int n = (ch - ROW_Y0 - FOOT_H - 2) / ROW_H;
    return n < 1 ? 1 : n;
}

static int tree_shown(void)
{
    int n = (ch - TREE_Y0 - FOOT_H - 2) / TREE_ROW_H;
    return n < 1 ? 1 : n;
}

static void ecopy(char *d, const char *s, int max)
{
    int i = 0;
    while (s[i] && i < max - 1) {
        d[i] = s[i];
        i++;
    }
    d[i] = '\0';
}

static int slen(const char *s)
{
    int n = 0;
    while (s[n])
        n++;
    return n;
}

static int same(const char *a, const char *b)
{
    while (*a && *a == *b) {
        a++;
        b++;
    }
    return *a == *b;
}

static int num(char *d, unsigned v)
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

/* How much of the first 'n' bytes of 's' is whole letters: a name cut in
   the middle of one ends in a letter no font has */
static int whole_letters(const char *s, int n)
{
    while (n > 0 && ((unsigned char)s[n] & 0xC0) == 0x80)
        n--;
    return n;
}

/* "dir" and "name" as one path ('out' may be 'dir'); 0, and nothing
   written, when it does not fit */
static int join(char *out, const char *dir, const char *name)
{
    int p = slen(dir), n = slen(name);
    int slash = p == 0 || dir[p - 1] != '/';
    if (p + slash + n >= PATH_LEN)
        return 0;
    for (int i = 0; i < p; i++)
        out[i] = dir[i];
    if (slash)
        out[p++] = '/';
    for (int i = 0; i <= n; i++)
        out[p + i] = name[i];
    return 1;
}

/* Whether 'path' is 'dir' or below it */
static int is_under(const char *path, const char *dir)
{
    int n = slen(dir);
    if (!n)
        return 0;
    for (int i = 0; i < n; i++)
        if (path[i] != dir[i])
            return 0;
    return !path[n] || path[n] == '/' || dir[n - 1] == '/';
}

/* The stick or card a path is on, as "/media/NAME" in 'out' (which may
   be NULL): how long that is, or 0 for the system's own disk. Told by
   the path alone, so that it still is one after it was pulled out. */
static int disk_of(const char *path, char *out)
{
    static const char media[] = "/media/";
    int n = 0;
    while (media[n]) {
        if (path[n] != media[n])
            return 0;
        n++;
    }
    if (!path[n])
        return 0;
    while (path[n] && path[n] != '/')
        n++;
    if (out) {
        for (int i = 0; i < n; i++)
            out[i] = path[i];
        out[n] = '\0';
    }
    return n;
}

static int same_disk(const char *a, const char *b)
{
    int n = disk_of(a, 0);
    if (n != disk_of(b, 0))
        return 0;
    for (int i = 0; i < n; i++)
        if (a[i] != b[i])
            return 0;
    return 1;
}

/* A path as a person reads it: on a stick from its name on */
static const char *as_said(const char *path)
{
    return disk_of(path, 0) ? path + 7 : path;
}

static int path_is_home(const char *path, char *out)
{
    static const char prefix[] = "/home/";
    int i = 0;
    while (prefix[i] && path[i] == prefix[i])
        i++;
    if (prefix[i])
        return 0;
    int p = i;
    while (path[p] && path[p] != '/' && p < PATH_LEN - 1)
        p++;
    if (p == i || p >= PATH_LEN - 1)
        return 0;
    for (int j = 0; j < p; j++)
        out[j] = path[j];
    out[p] = '\0';
    return 1;
}

/* The last part of a path - what a folder is called in the tree */
static const char *last_part(const char *path)
{
    const char *n = path;
    for (const char *s = path; *s; s++)
        if (*s == '/' && s[1])
            n = s + 1;
    return n;
}

/* Whether 'path' stands directly in the folder 'dir' */
static int lives_in(const char *path, const char *dir)
{
    int dl = (int)(last_part(path) - path);   /* up to and with the slash */
    if (dl > 1)
        dl--;                          /* "/a/b" -> "/a", but "/b" -> "/" */
    if (dl != slen(dir))
        return 0;
    for (int i = 0; i < dl; i++)
        if (path[i] != dir[i])
            return 0;
    return 1;
}

/* --- reading a folder ---------------------------------------------- */

/* The entry at '*cursor' in 'dir' (0 starts): 1, 0 at the end, -1 when
   it cannot be listed */
static int next_in(const char *dir, uint64_t *cursor, struct found *out)
{
    struct dirent2_64 e;
    int got;
    do {
        got = (int)sys_readdir2(dir, cursor, &e);
        if (got != 1)
            return got;
    } while (same(e.name, ".") || same(e.name, ".."));
    ecopy(out->name, e.name, NAME_LEN);
    out->size = e.size;
    out->is_dir = e.type == DT2_DIR;
    return 1;
}

static int exists(const char *path)
{
    struct stat64k st;
    return sys_stat(path, &st) == 0;
}

/* Whether the stick a path is on was pulled out. Reading and writing
   fail at once then, and its folder goes when the kernel looks at the
   sockets next, within half a second: that is waited for. */
static int taken_out(const char *path)
{
    char on[PATH_LEN];
    if (!disk_of(path, on))
        return 0;
    for (int i = 0; i < 10 && exists(on); i++)
        sys_sleep(100);
    return !exists(on);
}

/* --- the sticks and cards ------------------------------------------- */

/* Which of them 'path' is on, or -1 */
static int vol_at(const char *path)
{
    for (int i = 0; i < nvols; i++)
        if (vols[i].path[0] && is_under(path, vols[i].path))
            return i;
    return -1;
}

/* Whether nothing here can be changed: a disk of Windows's own, which is
   only read. Said before anything is asked or begun, and not after a
   name was typed. */
static int only_read(void)
{
    int on = vol_at(here);
    if (on < 0 || !vols[on].read_only)
        return 0;
    ecopy(note, "this disk can only be read", sizeof(note));
    return 1;
}

static void say_unreadable(const char *name, const char *kind)
{
    int pl = ulocale_language_polish(), p;
    ecopy(note, name, 24);
    p = slen(note);
    if (!kind[0]) {
        ecopy(note + p, pl ? " nie ma formatu, który system zna"
                           : " has no format known here", 48);
        return;
    }
    ecopy(note + p, pl ? " ma format " : " is ", 16);
    p += slen(note + p);
    ecopy(note + p, kind, 16);
    p += slen(note + p);
    ecopy(note + p, pl ? ", którego system jeszcze nie czyta"
                       : ", which cannot be read yet", 48);
}

/* The window that makes a stick or a card empty (user/gformat.c). It
   asks before it does; the number says which one is meant. */
static void open_format(uint32_t medium)
{
    char digits[12], number[12];
    int n = 0, k = 0;
    do {
        digits[n++] = (char)('0' + medium % 10);
        medium /= 10;
    } while (medium);
    while (n)
        number[k++] = digits[--n];
    number[k] = '\0';
    if (sys_fork() == 0) {
        char *args[3] = { "gformat", number, 0 };
        sys_chdir("/");          /* not standing in what is to be erased */
        sys_exec("gformat", args);
        sys_exit(127);
    }
}

/* What is plugged in now: 1 when that is not what was. The room left on
   the one being shown is counted when 'count' says so - on a large card
   that is a moment, so not before the card's files are on the screen. */
static int read_vols(int count_it)
{
    int n = 0, changed = 0;
    struct media_info now;
    while (n < VOLS_MAX && vol_media(n, &now, 0) == 1) {
        if (count_it && now.free == ~0ull && now.path[0] &&
            is_under(here, now.path) && vol_media(n, &now, 1) != 1)
            break;
        const char *a = (const char *)&now, *b = (const char *)&vols[n];
        int differs = n >= nvols;
        for (unsigned i = 0; i < sizeof(now) && !differs; i++)
            differs = a[i] != b[i];
        if (differs) {
            int is_new = n >= nvols || !same(vols[n].name, now.name);
            vols[n] = now;
            changed = 1;
            if (is_new && !now.path[0]) {
                /* a card that shows nothing looks like a broken one */
                say_unreadable(now.name, now.kind);
            }
        }
        n++;
    }
    if (n != nvols)
        changed = 1;
    nvols = n;
    return changed;
}

/* What the system keeps for itself stays out of sight unless the
   'hidden' setting asks for it: the swap file and the settings in the
   root are nothing a person opens, and a list that starts with them
   invites removing them. Names starting with a dot are hidden the way
   they are everywhere else. */
static int show_hidden;

static void read_show_hidden(void)
{
    struct cfg_entry c;
    show_hidden = 0;
    for (uint32_t i = 0; sys_cfg_get(i, &c) == 0; i++)
        if (same(c.name, "hidden"))
            show_hidden = c.value[0] == '1';
}

static int hidden(const char *dir, const char *name)
{
    static const char *const system_files[] = {
        "system.cfg", "swap.sys", "icons.pos", "update.key", "desktop.icons"
    };
    if (show_hidden)
        return 0;
    if (name[0] == '.')
        return 1;
    /* what Windows puts on every stick it sees */
    if (disk_of(dir, 0) == slen(dir))
        return same(name, "System Volume Information") ||
               same(name, "$RECYCLE.BIN");
    if (!same(dir, "/"))
        return 0;
    /* the sticks are places of their own */
    if (nvols && same(name, "media"))
        return 1;
    for (int i = 0; i < (int)(sizeof(system_files) / sizeof(system_files[0])); i++)
        if (same(name, system_files[i]))
            return 1;
    return 0;
}

/* --- the tree ------------------------------------------------------ */

static int is_opened(const char *path)
{
    for (int i = 0; i < nopened; i++)
        if (same(opened[i], path))
            return 1;
    return 0;
}

static void set_opened(const char *path, int on)
{
    for (int i = 0; i < nopened; i++)
        if (same(opened[i], path)) {
            if (!on)                   /* the last one into its place */
                ecopy(opened[i], opened[--nopened], PATH_LEN);
            return;
        }
    if (on && nopened < MAXNODES)
        ecopy(opened[nopened++], path, PATH_LEN);
}

/* Every folder on the way to here is open: the tree shows where one
   is, whatever was closed by hand before. */
static void open_the_way(void)
{
    char part[PATH_LEN];
    int from = disk_of(here, 0);
    set_opened("/", 1);
    for (int i = from ? from : 1; here[i - 1]; i++)
        if (here[i] == '/' || here[i] == '\0') {
            for (int j = 0; j < i; j++)
                part[j] = here[j];
            part[i] = '\0';
            set_opened(part, 1);
        }
}

/* The tree, read by walking: the root and the sticks, and below every
   open folder the folders in it, put straight after it - so that
   reading on down the array reaches them next, and their own children
   land below them in turn. No recursion, and no list per level on the
   stack. */
static void build_tree(void)
{
    nnodes = 1;
    ecopy(nodes[0].path, "/", PATH_LEN);
    nodes[0].depth = 0;
    for (int i = 0; i < nvols; i++)
        if (vols[i].path[0]) {
            ecopy(nodes[nnodes].path, vols[i].path, PATH_LEN);
            nodes[nnodes++].depth = 0;
        }
    for (int i = 0; i < nnodes; i++) {
        nodes[i].open = is_opened(nodes[i].path);
        if (!nodes[i].open)
            continue;
        /* the folder in the list was read a moment ago */
        int listed_here = same(nodes[i].path, here);
        int at = i + 1;
        uint64_t cursor = 0;
        struct found e;
        for (int j = 0; nnodes < MAXNODES; j++) {
            const char *name;
            if (listed_here) {
                if (j >= count)
                    break;
                if (!items[j].is_dir)
                    continue;
                name = items[j].name;
            } else {
                if (j >= MAXF || next_in(nodes[i].path, &cursor, &e) != 1)
                    break;
                if (!e.is_dir || hidden(nodes[i].path, e.name))
                    continue;
                name = e.name;
            }
            char p[PATH_LEN];
            if (!join(p, nodes[i].path, name))
                continue;
            for (int k = nnodes; k > at; k--)
                nodes[k] = nodes[k - 1];
            ecopy(nodes[at].path, p, PATH_LEN);
            nodes[at].depth = nodes[i].depth + 1;
            nodes[at].open = 0;
            nnodes++;
            at++;
        }
    }
    if (ttop > nnodes - 1)
        ttop = 0;
}

/* --- the list ------------------------------------------------------ */

static void where_am_i(void)
{
    char now[PATH_LEN];
    /* (where there is no answer - a folder on a stick that was pulled
       out - it stays where it was, for reread to find it gone) */
    if (sys_getcwd(now, (uint64_t)sizeof(now)) > 0)
        ecopy(here, now, PATH_LEN);
    if (!here[0])
        ecopy(here, "/", sizeof(here));

    /* The window says which directory it is showing - two file
       managers open on two directories are two windows called "Files"
       otherwise. */
    char t[80];
    int p = 0;
    const char *pre = ulocale_language_polish() ? "Pliki: " : "Files: ";
    const char *said = as_said(here);
    for (int i = 0; pre[i]; i++)
        t[p++] = pre[i];
    int room = (int)sizeof(t) - 1 - p, n = slen(said);
    if (n > room)
        n = whole_letters(said, room);
    for (int i = 0; i < n; i++)
        t[p++] = said[i];
    t[p] = '\0';
    if (winid >= 0)
        win_title(winid, t);
}

static void wv_after_reread(void);
static char lower_ascii(char c);

/* Folders before files, and each by name, the way every other computer
   lists them. A disk hands them out in the order it has them in, which
   on a stick is the order they were copied to it. */
static int goes_after(const struct entry *a, const struct entry *b)
{
    if (a->is_dir != b->is_dir)
        return !a->is_dir;
    const char *x = a->name, *y = b->name;
    while (*x && lower_ascii(*x) == lower_ascii(*y)) {
        x++;
        y++;
    }
    return (unsigned char)lower_ascii(*x) > (unsigned char)lower_ascii(*y);
}

static void sort_items(void)
{
    for (int gap = count / 2; gap > 0; gap /= 2)
        for (int i = gap; i < count; i++) {
            struct entry e = items[i];
            int j = i;
            for (; j >= gap && goes_after(&items[j - gap], &e); j -= gap)
                items[j] = items[j - gap];
            items[j] = e;
        }
}

/* The folder being shown is not there any more: removed from a terminal,
   or on a stick that somebody pulled out. The top of its disk is shown
   instead, and the home when it is the disk that has gone. */
static void folder_gone(void)
{
    char on[PATH_LEN];
    if (disk_of(here, on) && sys_chdir(on) == 0) {
        ecopy(here, on, PATH_LEN);
    } else if (disk_of(here, 0)) {
        if (home_dir[0] && sys_chdir(home_dir) == 0) {
            ecopy(here, home_dir, PATH_LEN);
        } else {
            sys_chdir("/");
            ecopy(here, "/", PATH_LEN);
        }
        ecopy(note, "that disk was taken out", sizeof(note));
    } else {
        sys_chdir("/");
        ecopy(here, "/", PATH_LEN);
    }
    chosen = -1;
    top = wv_top = 0;
    where_am_i();
    open_the_way();
}

static int pick(const char *name);

static void reread(void)
{
    read_show_hidden();
    where_am_i();                      /* what hidden() compares with */
    if (sys_chdir(here) < 0)
        folder_gone();
    in_trash = trash_dir[0] && same(here, trash_dir);

    /* The chosen file stays the chosen one, whatever came before it in
       the list meanwhile */
    char was[NAME_LEN];
    int was_row = chosen;
    was[0] = '\0';
    if (chosen >= 0 && chosen < count)
        ecopy(was, items[chosen].name, NAME_LEN);

    count = 0;
    int used = 0;
    uint64_t cursor = 0;
    struct found e;
    while (count < MAXF && used <= NAME_POOL - NAME_LEN &&
           next_in(here, &cursor, &e) == 1) {
        if (in_trash && (same(e.name, ".index") || same(e.name, ".paths")))
            continue;
        if (hidden(here, e.name))
            continue;
        ecopy(name_pool + used, e.name, NAME_LEN);
        items[count].name = name_pool + used;
        items[count].size = e.size;
        items[count].is_dir = e.is_dir;
        used += slen(e.name) + 1;
        count++;
    }
    sort_items();
    if (top > count - 1)
        top = 0;
    chosen = -1;
    if (was[0])
        pick(was);
    if (chosen != was_row)
        last_row = -1;                 /* half a double click on another */
    build_tree();
    wv_after_reread();
}

/* Walking somewhere: into a folder of the list, up, or to a line of
   the tree. The way there opens in the tree. */
static int go_to(const char *path)
{
    if (sys_chdir(path) < 0) {
        ecopy(note, "cannot go in there", sizeof(note));
        return -1;
    }
    chosen = -1;
    top = wv_top = 0;
    wv_det_of = -1;
    last_row = -1;
    note[0] = '\0';
    where_am_i();
    open_the_way();
    reread();
    return 0;
}

static int listed(const char *name)
{
    for (int i = 0; i < count; i++)
        if (same(items[i].name, name))
            return 1;
    return 0;
}

static int pick(const char *name)
{
    for (int i = 0; i < count; i++)
        if (same(items[i].name, name))
            return chosen = i;
    return -1;
}

/* --- what the buttons do ------------------------------------------ */

static char lower_ascii(char c)
{
    return c >= 'A' && c <= 'Z' ? (char)(c + ('a' - 'A')) : c;
}

static int suffix_is(const char *name, int len, const char *suffix)
{
    int n = slen(suffix);
    if (len < n)
        return 0;
    name += len - n;
    for (int i = 0; i < n; i++)
        if (lower_ascii(name[i]) != suffix[i])
            return 0;
    return 1;
}

/* What the viewer (user/gimg.c) takes: its ROW_MAX and JPEG_MAX_FILE */
#define VIEWER_W 1024
#define VIEWER_FILE (1024 * 1024)
static int wv_dims(const char *name, int *w, int *h);

static void open_chosen(void)
{
    if (chosen < 0 || chosen >= count)
        return;
    if (items[chosen].is_dir) {
        go_to(items[chosen].name);
        return;
    }
    /* A file goes to the program that opens it: a picture to the
       viewer, everything else to the editor. The name is what tells
       them apart - looking inside the file to decide would mean
       reading every file in the directory to draw a list. */
    const char *nm = items[chosen].name;
    int ln = slen(nm);
    /* Extensions are folded to lowercase so files from another OS
       open the same way regardless of the case used in their names. */
    int picture = suffix_is(nm, ln, ".psc") ||
                  suffix_is(nm, ln, ".png") ||
                  suffix_is(nm, ln, ".bmp") ||
                  suffix_is(nm, ln, ".jpg") ||
                  suffix_is(nm, ln, ".jpeg");
    /* The viewer shows a picture as wide as a screen; a photo off a
       camera's card is four times that, and Gallery makes it fit. The
       kinds only Gallery reads go there as well. */
    int gallery = suffix_is(nm, ln, ".gif") || suffix_is(nm, ln, ".webp") ||
                  suffix_is(nm, ln, ".svg");
    if (picture && !suffix_is(nm, ln, ".psc") && !suffix_is(nm, ln, ".bmp")) {
        int w = 0, h = 0;
        gallery = !wv_dims(nm, &w, &h) || w > VIEWER_W ||
                  items[chosen].size > VIEWER_FILE;
    }
    /* Sound goes to Skein, the music player; pictures that move to the
       media player */
    int sound = suffix_is(nm, ln, ".mp3") || suffix_is(nm, ln, ".wav") ||
                suffix_is(nm, ln, ".aac") || suffix_is(nm, ln, ".flac") ||
                suffix_is(nm, ln, ".ogg") || suffix_is(nm, ln, ".m4a") ||
                suffix_is(nm, ln, ".opus");
    int media = suffix_is(nm, ln, ".mp4") ||
            suffix_is(nm, ln, ".m4v") || suffix_is(nm, ln, ".mov") ||
            suffix_is(nm, ln, ".mkv") || suffix_is(nm, ln, ".avi") ||
            suffix_is(nm, ln, ".webm");
    /* An application package opens in the window that installs it */
    int package = suffix_is(nm, ln, ".tapp");
    const char *prog = package ? "gtapp" : gallery ? "ggallery" :
                       picture ? "gimg" : sound ? "gskein" :
                       media ? "gmedia" : "gedit";

    /* Skein finds the music in the home it starts in, and Gallery the
       pictures, so these start there and are handed the whole path */
    int from_home = sound || gallery;
    char whole[PATH_LEN];
    if (!from_home || !join(whole, here, nm))
        ecopy(whole, nm, PATH_LEN);
    int64_t pid = sys_fork();
    if (pid == 0) {
        char *args[3];
        if (from_home && home_dir[0])
            sys_chdir(home_dir);
        args[0] = (char *)prog;
        args[1] = whole;
        args[2] = 0;
        sys_exec(prog, args);
        sys_exit(127);
    }
    ecopy(note, package ? "opened as a package" :
               sound ? "playing in Skein" :
               media ? "opened in the media player" :
               gallery ? "opened in Gallery" :
               picture ? "opened in the viewer" : "opened in the editor",
          sizeof(note));
}

/* --- work that takes a while ---------------------------------------- */

/* A folder of photographs is hundreds of megabytes, and a stick writes
   ten of them a second. So copying and removing say how far they are,
   along the foot, and look at the keys between one piece and the next:
   Esc stops, and what was copied by then is taken away again, because
   half a folder looks just like a whole one. */
#define JOB_FAILED  -1
#define JOB_STOPPED -2
static struct {
    int on;
    int copying;                 /* or removing */
    int stop, closing;           /* asked to stop; to close the window */
    unsigned files, all;         /* done, and of how many */
    uint64_t done, bytes;
    uint64_t largest;
    unsigned left_out;           /* links that lead nowhere */
    uint32_t began, looked, drawn;
    char name[NAME_LEN];
    const char *why;             /* what went wrong, when it is known */
    int broke;                   /* a disk would not read or write */
} job;

static void draw_foot(void);

static void job_begin(int copying)
{
    job.on = 1;
    job.copying = copying;
    job.stop = 0;
    job.files = job.all = job.left_out = 0;
    job.done = job.bytes = job.largest = 0;
    job.why = 0;
    job.broke = 0;
    job.name[0] = '\0';
    job.began = job.looked = job.drawn = sys_getticks();
}

static void job_end(void)
{
    job.on = 0;
    if (job.closing)
        sys_exit(0);
}

/* Between two pieces of it */
static int job_step(void)
{
    uint32_t now = sys_getticks();
    if (now - job.looked >= 5) {
        struct win_event ev;
        job.looked = now;
        while (win_poll(winid, &ev) == 1) {
            if (ev.type == WEV_CLOSE) {
                job.stop = job.closing = 1;
            } else if (ev.type == WEV_KEY && (char)ev.val == 0x1B) {
                job.stop = 1;
            } else if (ev.type == WEV_SIZE) {
                cw = ev.x;
                ch = ev.y;
                draw();
            }
        }
    }
    /* what is over in half a second needs no telling */
    if (now - job.began >= 50 && now - job.drawn >= 25) {
        job.drawn = now;
        draw_foot();
    }
    return job.stop ? JOB_STOPPED : 0;
}

/* What the foot says meanwhile */
static void job_words(char *out, int cap)
{
    int pl = ulocale_language_polish(), p = 0;
    const char *verb = job.copying ? (pl ? "Kopiowanie: " : "Copying ")
                                   : (pl ? "Usuwanie: " : "Removing ");
    ecopy(out, verb, cap);
    p = slen(out);
    int n = slen(job.name);
    if (n > 40)
        n = whole_letters(job.name, 40);
    for (int i = 0; i < n && p < cap - 60; i++)
        out[p++] = job.name[i];
    out[p++] = ' ';
    out[p++] = '(';
    p += num(out + p, job.files + (job.copying ? 1 : 0));
    if (job.all) {
        ecopy(out + p, pl ? " z " : " of ", 6);
        p += slen(out + p);
        p += num(out + p, job.all);
    }
    if (job.bytes) {
        out[p++] = ',';
        out[p++] = ' ';
        p += num(out + p, job.done >= job.bytes ? 100u :
                              (unsigned)(job.done * 100 / job.bytes));
        out[p++] = '%';
    }
    ecopy(out + p, pl ? ") - Esc przerywa" : ") - Esc stops", 24);
}

/* A walk through a folder and every folder in it: each thing is handed
   to 'each' with its whole path and with the part below 'top' - a file
   once, a folder before what is in it and again, 'leaving', after.
   Stops at the first answer below zero, which is then its own. */
#define DEEP 48
static int walk(const char *top_dir,
                int (*each)(const char *path, const char *below,
                            const struct found *e, int leaving))
{
    static char at[PATH_LEN];
    static uint64_t cursor[DEEP];
    static struct found e;
    int d = 0, base = slen(top_dir);
    ecopy(at, top_dir, PATH_LEN);
    cursor[0] = 0;
    for (;;) {
        int got = next_in(at, &cursor[d], &e);
        if (got < 0) {
            job.why = "a folder in it cannot be read";
            job.broke = 1;
            return JOB_FAILED;
        }
        int leaving = !got;
        if (leaving) {
            if (d-- == 0)
                return 0;
            ecopy(e.name, last_part(at), NAME_LEN);
            e.is_dir = 1;
        } else if (!join(at, at, e.name) || (e.is_dir && d + 1 == DEEP)) {
            job.why = "its folders go too deep";
            return JOB_FAILED;
        }
        int rc = each(at, at + base, &e, leaving);
        if (rc == 0)
            rc = job_step();
        if (rc < 0)
            return rc;
        if (e.is_dir && !leaving) {
            cursor[++d] = 0;
        } else {                       /* back to the folder it is in */
            int n = slen(at);
            while (n > 0 && at[n - 1] != '/')
                n--;
            at[n - 1] = '\0';
        }
    }
}

/* Removing, for good */
static int remove_each(const char *path, const char *below,
                       const struct found *e, int leaving)
{
    (void)below;
    if (e->is_dir && !leaving)
        return 0;
    ecopy(job.name, e->name, NAME_LEN);
    /* (a folder that is not empty yet is come back to, below) */
    if (sys_unlink(path) == 0)
        job.files++;
    else if (!e->is_dir)
        return JOB_FAILED;
    return 0;
}

static int remove_all(const char *path, int is_dir)
{
    ecopy(job.name, last_part(path), NAME_LEN);
    if (!is_dir)
        return sys_unlink(path) == 0 ? 0 : JOB_FAILED;
    /* The entries are removed from under the walk that lists them. Every
       file system here goes on listing the rest, and none has promised
       to: it is walked again for as long as that finds something. */
    for (;;) {
        unsigned before = job.files;
        int rc = walk(path, remove_each);
        if (rc < 0)
            return rc;
        if (sys_unlink(path) == 0)
            return 0;
        if (job.files == before)
            return JOB_FAILED;
    }
}

/* Copying. The bytes are read and written again: two files that share
   blocks would be one file with two names. */
static char chunk[65536];
static char copy_to[PATH_LEN];

/* What the stick or card that 'path' is on says of itself, with its free
   space counted if 'count'. 0 = it is on none, or on one just taken out. */
static int volume_of(const char *path, struct media_info *v, int count)
{
    char on[PATH_LEN];
    if (disk_of(path, on))
        for (int i = 0; vol_media(i, v, 0) == 1; i++)
            if (same(v->path, on))
                return !count || vol_media(i, v, 1) == 1;
    return 0;
}

static uint64_t room_on(const char *path)
{
    struct media_info v;
    uint64_t use[2];
    if (!disk_of(path, 0))
        return sys_fs_usage(use) == 0 && use[1] ? use[1] - use[0] : ~0ull;
    return volume_of(path, &v, 1) ? v.free : ~0ull;
}

/* The longest file a place can hold: FAT has four bytes for a length,
   which is why cards of 64 GB and more come with exFAT */
static uint64_t longest_on(const char *path)
{
    struct media_info v;
    return volume_of(path, &v, 0) && v.kind[0] == 'F' ? 0xFFFFFFFFull : ~0ull;
}

/* Whether a stick can hold a name: these are DOS's own signs, and
   neither FAT nor exFAT takes them */
static int name_fits(const char *name, const char *path)
{
    if (!disk_of(path, 0))
        return 1;
    int n = slen(name);
    for (int i = 0; i < n; i++)
        if ((unsigned char)name[i] < 0x20 || name[i] == '\\' ||
            name[i] == ':' || name[i] == '*' || name[i] == '?' ||
            name[i] == '"' || name[i] == '<' || name[i] == '>' ||
            name[i] == '|')
            return 0;
    return n > 0 && name[n - 1] != '.' && name[n - 1] != ' ';
}
static const char bad_name[] =
    "a stick cannot hold that name: \\ : * ? \" < > | or a dot at its end";

static int copy_file(const char *from, const char *to, const char *name)
{
    struct stat64k st;
    ecopy(job.name, name, NAME_LEN);
    if (!name_fits(name, to)) {
        job.why = bad_name;
        return JOB_FAILED;
    }
    /* "a.txt" and "A.txt" are two files here and one on a stick: the
       second would be written over the first */
    if (exists(to)) {
        job.why = "two names in it differ only in their capitals";
        return JOB_FAILED;
    }
    int in = (int)sys_open(from, O_READ);
    if (in < 0) {
        job.why = "a file in it cannot be read";
        job.broke = 1;
        return JOB_FAILED;
    }
    int out = (int)sys_open(to, O_WRITE | O_CREATE | O_TRUNC);
    if (out < 0) {
        sys_close(in);
        job.broke = 1;
        return JOB_FAILED;
    }
    int rc = 0;
    while (rc == 0) {
        int64_t n = sys_read(in, chunk, sizeof(chunk));
        if (n == 0)
            break;
        if (n < 0) {
            job.why = "a file in it cannot be read";
            job.broke = 1;
            rc = JOB_FAILED;
        } else if (sys_write(out, chunk, (uint64_t)n) != n) {
            if (room_on(to) < sizeof(chunk))
                job.why = "there is not enough room for it";
            job.broke = 1;
            rc = JOB_FAILED;
        } else {
            job.done += (uint64_t)n;
            rc = job_step();
        }
    }
    sys_close(in);
    if (sys_close(out) < 0 && rc == 0) {
        job.broke = 1;
        rc = JOB_FAILED;
    }
    if (rc < 0) {
        sys_unlink(to);                /* not half a file */
        return rc;
    }
    /* A photo was taken when it was taken, not when it was copied */
    if (sys_stat(from, &st) == 0) {
        int64_t when[2] = { st.atime, st.mtime };
        sys_utimes(to, when);
    }
    job.files++;
    return 0;
}

static int measure_each(const char *path, const char *below,
                        const struct found *e, int leaving)
{
    (void)path;
    (void)below;
    if (e->is_dir || leaving)
        return 0;
    job.all++;
    job.bytes += e->size;
    if (e->size > job.largest)
        job.largest = e->size;
    return 0;
}

static int copy_each(const char *path, const char *below,
                     const struct found *e, int leaving)
{
    static char to[PATH_LEN];
    struct stat64k st;
    if (leaving)
        return 0;
    if (!join(to, copy_to, below + 1)) {
        job.why = "its folders go too deep";
        return JOB_FAILED;
    }
    if (!e->is_dir) {
        /* a link to a folder, or to nothing: there is no file to copy */
        if (sys_stat(path, &st) < 0 || st.type == DT2_DIR) {
            job.left_out++;
            return 0;
        }
        return copy_file(path, to, e->name);
    }
    if (!name_fits(e->name, to)) {
        job.why = bad_name;
        return JOB_FAILED;
    }
    if (exists(to)) {
        job.why = "two names in it differ only in their capitals";
        return JOB_FAILED;
    }
    return sys_mkdir(to) < 0 ? JOB_FAILED : 0;
}

/* 'from', a file or a folder with all that is in it, as 'to', where
   there is nothing yet */
static int copy_all(const char *from, const char *to, int is_dir)
{
    struct stat64k st;
    int rc = 0;
    ecopy(copy_to, to, PATH_LEN);
    if (is_dir) {
        rc = walk(from, measure_each);
    } else if (sys_stat(from, &st) == 0) {
        job.all = 1;
        job.bytes = job.largest = st.size;
    } else {
        rc = JOB_FAILED;
    }
    /* Said before the first byte rather than after the last that fits */
    if (rc == 0 && job.largest > longest_on(to)) {
        job.why = "a file of 4 GiB or more does not fit on a FAT disk";
        rc = JOB_FAILED;
    }
    if (rc == 0 && job.bytes > room_on(to)) {
        job.why = "there is not enough room for it";
        rc = JOB_FAILED;
    }
    if (rc < 0)
        return rc;
    if (!is_dir)
        return copy_file(from, to, last_part(to));
    if (!name_fits(last_part(to), to)) {
        job.why = bad_name;
        return JOB_FAILED;
    }
    if (sys_mkdir(to) < 0)
        return JOB_FAILED;
    rc = walk(from, copy_each);
    if (rc < 0) {
        int stop = job.stop;
        job.stop = 0;
        job.copying = 0;
        remove_all(to, 1);
        job.stop = stop;
    }
    return rc;
}

static void empty_trash(void)
{
    if (!ask.answer) {
        ecopy(note, "kept", sizeof(note));
        return;
    }
    job_begin(0);
    int rc = 0;
    /* (the list leaves out what 'hidden' does, so the folder is read) */
    for (int more = 1; more && rc == 0;) {
        uint64_t cursor = 0;
        struct found e;
        more = 0;
        while (rc == 0 && next_in(trash_dir, &cursor, &e) == 1) {
            char path[PATH_LEN];
            if (same(e.name, ".index") || same(e.name, ".paths"))
                continue;
            if (!join(path, trash_dir, e.name))
                rc = JOB_FAILED;
            else
                rc = remove_all(path, e.is_dir);
            more = 1;
        }
    }
    trash_load();
    if (rc == 0)
        ntrashed = 0;
    for (int i = ntrashed - 1; i >= 0; i--) {
        char path[PATH_LEN];
        if (!join(path, trash_dir, trashed[i].name) || !exists(path))
            trash_forget(trashed[i].name);
    }
    int saved = trash_save();
    job_end();
    chosen = -1;
    reread();
    ecopy(note, rc < 0 ? "some items could not be removed" :
                saved < 0 ? "Trash was emptied, but its index could not be saved"
                          : "Trash emptied", sizeof(note));
}

static int move_to_trash(const char *path)
{
    if (!home_dir[0] || !trash_dir[0])
        return -1;
    trash_load();
    char target[PATH_LEN], name[NAME_LEN];
    if (!trash_unique_name(name, trash_dir, last_part(path)) ||
        !join(target, trash_dir, name) || trash_add(name, path) < 0)
        return -1;
    if (sys_rename(path, target) < 0)
        return -1;
    if (trash_save() < 0) {
        sys_rename(target, path);
        return -1;
    }
    return 0;
}

static void restore_chosen(void)
{
    if (!in_trash || chosen < 0 || chosen >= count)
        return;
    trash_load();
    int record = trash_find(items[chosen].name);
    char original[PATH_LEN], parent[PATH_LEN], target[PATH_LEN];
    if (record >= 0) {
        ecopy(original, trashed[record].path, sizeof(original));
    } else if (!join(original, home_dir, items[chosen].name)) {
        ecopy(note, "the original location is unknown", sizeof(note));
        return;
    }

    const char *base = last_part(original);
    int parent_len = (int)(base - original);
    if (parent_len > 1)
        parent_len--;
    ecopy(parent, original, sizeof(parent));
    parent[parent_len] = '\0';
    if (!parent_len)
        ecopy(parent, "/", sizeof(parent));
    struct stat64k st;
    if (sys_stat(parent, &st) < 0 || st.type != DT2_DIR) {
        ecopy(note, "the original folder is unavailable", sizeof(note));
        return;
    }
    char restored[NAME_LEN], in_there[PATH_LEN];
    if (!trash_unique_name(restored, parent, base) ||
        !join(target, parent, restored)) {
        ecopy(note, "cannot choose a name for the restored item", sizeof(note));
        return;
    }
    if (!join(in_there, trash_dir, items[chosen].name) ||
        sys_rename(in_there, target) < 0) {
        ecopy(note, "the item could not be restored", sizeof(note));
        return;
    }
    if (record >= 0) {
        trash_forget(items[chosen].name);
        if (trash_save() < 0) {
            sys_rename(target, in_there);
            ecopy(note, "the restore index could not be saved", sizeof(note));
            return;
        }
    }
    chosen = -1;
    reread();
    ecopy(note, "restored", sizeof(note));
}

/* Removing asks first. The answer moves an item to the Trash; from the
   Trash itself, and from a stick, which has none, it deletes it. */
static void delete_chosen(void)
{
    if (only_read())
        return;
    if (chosen < 0 || chosen >= count) {
        ecopy(note, "no file picked", sizeof(note));
        return;
    }
    if (!join(ask_path, here, items[chosen].name)) {
        ecopy(note, "the path is too long", sizeof(note));
        return;
    }
    ecopy(ask_name, items[chosen].name, NAME_LEN);
    ask_dir = items[chosen].is_dir;
    int on_stick = disk_of(here, 0) != 0;
    ask_for_good = in_trash || on_stick;

    int dir = ask_dir;
    int polish = ulocale_language_polish();
    const char *q = polish
                        ? (ask_for_good
                               ? (dir ? "Usuń folder \"" : "Usuń \"")
                               : (dir ? "Przenieś folder \"" : "Przenieś \""))
                        : (ask_for_good
                               ? (dir ? "Remove the folder '" : "Remove '")
                               : (dir ? "Move the folder '" : "Move '"));
    const char *end = ask_for_good ? "?" : polish ? " do Kosza?" : " to Trash?";
    /* A name too long for the panel ends in dots */
    int room = wv ? PU_SHEET_W - 2 * PU_SHEET_PAD : cw - 44;
    int px = wv ? 15 : UD_PX;
    int all = slen(ask_name), n = all;
    for (;;) {
        if (n <= 80) {
            int p = 0;
            ecopy(ask_line, q, (int)sizeof(ask_line));
            p = slen(ask_line);
            for (int i = 0; i < n; i++)
                ask_line[p++] = ask_name[i];
            ecopy(ask_line + p, n < all ? ".." : "", 4);
            p += slen(ask_line + p);
            ask_line[p++] = polish ? '"' : '\'';
            ecopy(ask_line + p, end, (int)sizeof(ask_line) - p);
            if (n < 2 || ud_width(ask_line, UD_BOLD, px) <= room)
                break;
        }
        n = whole_letters(ask_name, n - 1);
    }

    pu_sheet(&ask, ask_line,
             on_stick ? "A stick has no Trash. This cannot be undone." :
             in_trash ? "This cannot be undone."
                      : "You can restore it from Trash.",
             ask_for_good ? "Remove" : "Move", "Keep", ask_for_good);
}

/* Apply the explicit answer to what was asked about. */
static void delete_answered(void)
{
    if (!ask.answer) {
        ecopy(note, "kept", sizeof(note));
        return;
    }
    const char *said;
    if (!ask_for_good) {
        said = move_to_trash(ask_path) < 0 ? "it could not be moved to Trash"
                                           : "moved to Trash";
    } else {
        job_begin(0);
        int rc = remove_all(ask_path, ask_dir);
        if (rc == 0 && disk_of(ask_path, 0))
            sys_sync();
        if (rc == 0 && in_trash) {
            trash_load();
            if (trash_find(ask_name) >= 0) {
                trash_forget(ask_name);
                if (trash_save() < 0)
                    job.why = "removed; Trash index could not be saved";
            }
        }
        if (rc == 0 && is_under(clip, ask_path))
            clip[0] = '\0';
        said = job.why ? job.why :
               rc == 0 ? "removed" :
               rc == JOB_STOPPED ? "stopped - part of it is removed" :
               !exists(ask_path) ? "it is not there any more"
                                 : "it cannot be removed";
        job_end();
    }
    chosen = -1;
    reread();
    ecopy(note, said, sizeof(note));
}

/* The new name, once it has been typed. The blocks do not move - only
   the entry that names them - so this is instant whatever the file's
   size, which is the whole reason the filesystem grew a rename. */
static void rename_to(const char *what)
{
    if (chosen < 0 || chosen >= count || !what[0])
        return;
    /* the file system would put it in place of a file of that name (a
       rename is POSIX's); here that is never what was meant */
    /* (on a stick "photo.jpg" and "PHOTO.JPG" are one name, and going
       from the one to the other is a rename like any) */
    int same_letters = 1;
    for (int i = 0; same_letters && (what[i] || items[chosen].name[i]); i++)
        same_letters = lower_ascii(what[i]) ==
                       lower_ascii(items[chosen].name[i]);
    if (listed(what) || (!same_letters && exists(what))) {
        ecopy(note, "the name is taken here", sizeof(note));
        return;
    }
    if (!name_fits(what, here)) {
        ecopy(note, bad_name, sizeof(note));
        return;
    }
    if (sys_rename(items[chosen].name, what) < 0) {
        ecopy(note, "cannot - is the name taken?", sizeof(note));
        return;
    }
    ecopy(note, "renamed", sizeof(note));
    chosen = -1;
    reread();
    pick(what);
}

static void make_folder(const char *what)
{
    if (!what[0] || only_read())
        return;
    if (!name_fits(what, here)) {
        ecopy(note, bad_name, sizeof(note));
        return;
    }
    if (listed(what) || sys_mkdir(what) < 0) {
        ecopy(note, "cannot - is the name taken?", sizeof(note));
        return;
    }
    ecopy(note, "folder made", sizeof(note));
    reread();
    pick(what);
}

static void make_desktop_file(void)
{
    char name[NAME_LEN];
    if (only_read())
        return;
    if (!free_name(name, "New Text File.txt")) {
        ecopy(note, "cannot choose a new file name", sizeof(note));
        return;
    }
    int fd = (int)sys_open(name, O_WRITE | O_CREATE);
    if (fd < 0) {
        ecopy(note, "cannot create the file", sizeof(note));
        return;
    }
    sys_close(fd);
    ecopy(note, "text file made", sizeof(note));
    reread();
    pick(name);
}

static void go_up(void)
{
    if (same(here, "/") || disk_of(here, 0) == slen(here)) {
        ecopy(note, "this is the root already", sizeof(note));
        return;
    }
    go_to("..");
}

static void take(int cut)
{
    if (cut && only_read())
        return;
    if (chosen < 0 || chosen >= count) {
        ecopy(note, "no file picked", sizeof(note));
        return;
    }
    if (!join(clip, here, items[chosen].name)) {
        ecopy(note, "the path is too long", sizeof(note));
        clip[0] = '\0';
        return;
    }
    clip_cut = cut;
    clip_dir = items[chosen].is_dir;
    ecopy(note, cut ? "cut - now Paste where it goes"
                    : "copied - now Paste where it goes", sizeof(note));
}

/* A copy in the folder its original is in needs a name of its own:
   "report.txt" becomes "report-copy.txt", then "report-copy2.txt". */
static int free_name(char *out, const char *name)
{
    if (!listed(name) && !exists(name)) {
        ecopy(out, name, NAME_LEN);
        return 1;
    }
    int ln = slen(name), dot = ln;
    for (int i = ln - 1; i > 0; i--)
        if (name[i] == '.') {
            dot = i;
            break;
        }
    if (ln - dot > 16)                 /* that is no extension */
        dot = ln;
    int base = dot;
    if (base > NAME_LEN - 32)
        base = whole_letters(name, NAME_LEN - 32);
    for (int k = 1; k < 100; k++) {
        ecopy(out, name, base + 1);
        ecopy(out + base, "-copy", 8);
        int p = base + 5;
        if (k > 1)
            p += num(out + p, (unsigned)k);
        ecopy(out + p, name + dot, NAME_LEN - p);
        if (!listed(out) && !exists(out))
            return 1;
    }
    return 0;
}

/* --- the Trash's records --------------------------------------------- */

static int trash_add(const char *name, const char *path)
{
    int n = slen(name) + 1, pn = slen(path) + 1;
    if (ntrashed >= TRASH_ALL || trash_used + n + pn > TRASH_TEXT)
        return -1;
    ecopy(trash_text + trash_used, name, n);
    ecopy(trash_text + trash_used + n, path, pn);
    trashed[ntrashed].name = trash_text + trash_used;
    trashed[ntrashed++].path = trash_text + trash_used + n;
    trash_used += n + pn;
    return 0;
}

static int read_all(const char *path, char *to, int max)
{
    int fd = (int)sys_open(path, O_READ), bytes = 0;
    while (fd >= 0 && bytes < max) {
        int n = (int)sys_read(fd, to + bytes, (uint64_t)(max - bytes));
        if (n <= 0)
            break;
        bytes += n;
    }
    if (fd >= 0)
        sys_close(fd);
    return bytes;
}

static int write_all(const char *path, const void *from, int bytes)
{
    int fd = (int)sys_open(path, O_WRITE | O_CREATE | O_TRUNC);
    if (fd < 0)
        return -1;
    int64_t n = bytes ? sys_write(fd, from, (uint64_t)bytes) : 0;
    sys_close(fd);
    return n == bytes ? 0 : -1;
}

static struct trash_record trash_old[TRASH_MAX];

static void trash_load(void)
{
    ntrashed = trash_used = 0;
    int n = read_all(trash_index, (char *)trash_old, (int)sizeof(trash_old));
    for (int i = 0; i < n / (int)sizeof(trash_old[0]); i++)
        if (!trash_old[i].name[TRASH_NAME - 1] &&
            !trash_old[i].path[TRASH_PATH - 1] &&
            trash_old[i].name[0] && trash_old[i].path[0] == '/')
            trash_add(trash_old[i].name, trash_old[i].path);

    /* (straight into the text, where the strings are to be anyway) */
    char *t = trash_text + trash_used;
    n = read_all(trash_paths, t, TRASH_TEXT - trash_used);
    for (int at = 0; at < n && ntrashed < TRASH_ALL;) {
        int name = at;
        while (at < n && t[at])
            at++;
        int path = ++at;
        while (at < n && t[at])
            at++;
        if (at >= n)
            break;                     /* cut short: no whole record */
        at++;
        trash_used = (int)(t - trash_text) + at;
        if (t[name] && t[path] == '/') {
            trashed[ntrashed].name = t + name;
            trashed[ntrashed++].path = t + path;
        }
    }
}

static int trash_save(void)
{
    int olds = 0, used = 0;
    for (int i = 0; i < ntrashed; i++) {
        int n = slen(trashed[i].name) + 1, pn = slen(trashed[i].path) + 1;
        if (olds < TRASH_MAX && n <= TRASH_NAME && pn <= TRASH_PATH) {
            struct trash_record *t = &trash_old[olds++];
            for (unsigned k = 0; k < sizeof(*t); k++)
                ((char *)t)[k] = '\0';
            ecopy(t->name, trashed[i].name, TRASH_NAME);
            ecopy(t->path, trashed[i].path, TRASH_PATH);
        } else {
            ecopy(chunk + used, trashed[i].name, n);
            ecopy(chunk + used + n, trashed[i].path, pn);
            used += n + pn;
        }
    }
    if (used) {
        if (write_all(trash_paths, chunk, used) < 0)
            return -1;
    } else if (exists(trash_paths) && sys_unlink(trash_paths) < 0) {
        return -1;
    }
    return write_all(trash_index, trash_old,
                     olds * (int)sizeof(trash_old[0]));
}

static int trash_find(const char *name)
{
    for (int i = 0; i < ntrashed; i++)
        if (same(trashed[i].name, name))
            return i;
    return -1;
}

static void trash_forget(const char *name)
{
    int at = trash_find(name);
    if (at < 0)
        return;
    ntrashed--;
    for (int i = at; i < ntrashed; i++)
        trashed[i] = trashed[i + 1];
}

/* 'name', or the first of name-2, name-3... that 'dir' has not got */
static int trash_unique_name(char *out, const char *dir, const char *name)
{
    char path[PATH_LEN];
    ecopy(out, name, NAME_LEN);
    if (join(path, dir, out) && !exists(path))
        return 1;
    int ln = slen(name), dot = ln;
    for (int i = ln - 1; i > 0; i--)
        if (name[i] == '.') {
            dot = i;
            break;
        }
    if (ln - dot > 16)
        dot = ln;
    int base = dot;
    if (base > NAME_LEN - 32)
        base = whole_letters(name, NAME_LEN - 32);
    for (int k = 2; k < 1000; k++) {
        ecopy(out, name, base + 1);
        int p = base;
        out[p++] = '-';
        p += num(out + p, (unsigned)k);
        ecopy(out + p, name + dot, NAME_LEN - p);
        if (join(path, dir, out) && !exists(path))
            return 1;
    }
    return 0;
}

static void paste(void)
{
    if (only_read())
        return;
    if (!clip[0]) {
        ecopy(note, "nothing to paste - Cut or Copy first", sizeof(note));
        return;
    }
    if (!exists(clip)) {
        ecopy(note, "it is not there any more", sizeof(note));
        return;
    }
    if (clip_dir && is_under(here, clip)) {
        ecopy(note, "a folder cannot go into itself", sizeof(note));
        return;
    }
    const char *name = last_part(clip);
    char target[NAME_LEN], to[PATH_LEN];
    int across = !same_disk(clip, here);
    if (clip_cut) {
        if (lives_in(clip, here)) {
            ecopy(note, "it is in this folder already", sizeof(note));
            return;
        }
        ecopy(target, name, NAME_LEN);
        /* A rename across folders: the blocks stay where they are. From
           one disk to another there is no such thing. */
        if (listed(target) || exists(target)) {
            ecopy(note, "the name is taken here", sizeof(note));
            return;
        }
        if (!across) {
            if (sys_rename(clip, target) < 0) {
                ecopy(note, "it cannot go here", sizeof(note));
                return;
            }
            clip[0] = '\0';
            ecopy(note, clip_dir ? "folder moved here" : "moved here",
                  sizeof(note));
            reread();
            pick(target);
            return;
        }
    } else if (!free_name(target, name)) {
        ecopy(note, "it cannot be copied here", sizeof(note));
        return;
    }
    if (!join(to, here, target)) {
        ecopy(note, "the path is too long", sizeof(note));
        return;
    }

    job_begin(1);
    int rc = copy_all(clip, to, clip_dir);
    unsigned left_out = job.left_out;
    const char *said = job.why ? job.why :
                       rc == 0 ? "copied here" :
                       rc == JOB_STOPPED ? "stopped - nothing was copied" :
                       !exists(clip) ? "it is not there any more"
                                     : "it cannot be copied here";
    /* Whoever reads "copied here" may pull the stick out the next
       moment: by then it is all on it */
    if (rc == 0 && disk_of(here, 0) && sys_sync() < 0) {
        rc = JOB_FAILED;
        job.broke = 1;
        said = "it cannot be copied here";
    }
    /* (whatever else it looked like from here) */
    if (rc == JOB_FAILED && job.broke && (taken_out(clip) || taken_out(here)))
        said = "that disk was taken out";
    if (rc == 0 && left_out)
        said = "copied here, but for links that lead nowhere";
    if (rc == 0 && clip_cut) {
        /* only now, when the copy is whole, and not when some of it was
           left out */
        job.copying = 0;
        job.files = job.all = 0;
        job.bytes = 0;
        job.stop = 0;
        if (left_out || remove_all(clip, clip_dir) < 0)
            said = "copied here, but the original could not be removed";
        else
            said = clip_dir ? "folder moved here" : "moved here";
        if (disk_of(clip, 0))
            sys_sync();
        clip[0] = '\0';
    }
    job_end();
    reread();
    if (rc == 0)
        pick(target);
    ecopy(note, said, sizeof(note));
}

static void ask_for(int what)
{
    if (only_read())
        return;
    if (what == ASK_RENAME && chosen < 0) {
        ecopy(note, "no file picked", sizeof(note));
        return;
    }
    asking = what;
    alen = 0;
}

/* --- drawing ------------------------------------------------------- */

/* What a row is, drawn small at its left: a folder, or a sheet */
static void draw_kind(int win, const struct ud_look *l, int x, int y,
                      int is_dir, int picked)
{
    if (is_dir) {
        uint32_t c = picked ? l->on_accent : 0x5AB4F5;
        ud_round(win, x, y + 4, 7, 4, 2, c);
        ud_round(win, x, y + 6, 16, 11, 3, c);
    } else {
        ud_round(win, x + 2, y + 3, 12, 14, 2, picked ? l->on_accent : l->field);
        ud_ring(win, x + 2, y + 3, 12, 14, 2, picked ? l->on_accent : l->dim);
    }
}

/* As much of 's' as fits in 'w' pixels, ending in ".." if cut */
static void fit(char *out, int max, const char *s, int w, int font, int px)
{
    ecopy(out, s, max);
    if (ud_width(out, font, px) <= w)
        return;
    int n = slen(out);
    if (n > max - 3)
        n = max - 3;
    while (n > 1) {
        n = whole_letters(out, n - 1);
        out[n] = '.';
        out[n + 1] = '.';
        out[n + 2] = '\0';
        if (ud_width(out, font, px) <= w)
            return;
    }
}

static void draw_tree(int win, const struct ud_look *l)
{
    int y0 = HEAD_H + TOOL_H + 1;
    ud_fill(win, 0, y0, TREE_W, ch - FOOT_H - y0, l->row);
    ud_fill(win, TREE_W, y0, 1, ch - FOOT_H - y0, l->line);
    int shown = tree_shown();
    for (int i = 0; i < shown; i++) {
        int idx = ttop + i;
        if (idx >= nnodes)
            break;
        const struct node *n = &nodes[idx];
        int y = TREE_Y0 + i * TREE_ROW_H;
        int x = 8 + n->depth * TREE_STEP;
        int here_one = same(n->path, here);
        if (here_one)
            ud_round(win, 4, y, TREE_W - 8, TREE_ROW_H, 5, l->accent);
        uint32_t ink = here_one ? l->on_accent : l->text;
        uint32_t quiet = here_one ? l->on_accent : l->dim;

        /* The arrow: down when the folder is open, right when not */
        int ay = y + TREE_ROW_H / 2;
        if (n->open) {
            ud_line(win, x, ay - 2, x + 3, ay + 1, 20, quiet);
            ud_line(win, x + 3, ay + 1, x + 6, ay - 2, 20, quiet);
        } else {
            ud_line(win, x + 2, ay - 3, x + 5, ay, 20, quiet);
            ud_line(win, x + 5, ay, x + 2, ay + 3, 20, quiet);
        }
        uint32_t fc = here_one ? l->on_accent : 0x5AB4F5;
        ud_round(win, x + 11, y + 4, 5, 3, 1, fc);
        ud_round(win, x + 11, y + 6, 12, 8, 2, fc);

        char label[NAME_LEN + 4];
        /* the disk's line is drawn as a disk is called; a stick has a
           name of its own */
        const char *name = idx == 0 && ulocale_language_polish()
                               ? "Dysk"
                               : idx == 0 ? "Disk" : last_part(n->path);
        fit(label, (int)sizeof(label), name,
            TREE_W - (x + 28) - 6, here_one ? UD_BOLD : UD_SANS, 11);
        ud_text(win, x + 28, ud_baseline(y, TREE_ROW_H, 11), label, ink,
                here_one ? UD_BOLD : UD_SANS, 11);
    }
}

/* --- Weave (docs/weave/canvas/FilesW.dc.html) ---------------------- */

/* Under Weave the same file manager is drawn as the design draws it:
   the way here as a trail of crumbs, List, Icons or Columns, a folder
   made and this folder searched from the toolbar; the places down the
   left; the files as tiles or rows; the chosen one described on the
   right, with what opens it; and along the foot how many there are and
   how full the disk is. What the classic layout has buttons for - cut,
   copy, paste, rename, the Trash - is on a menu under the right button
   and on the keys (Ctrl+X, Ctrl+C, Ctrl+V, Delete). */
#define WV_W 1100
#define WV_H 680
#define WV_W1 900
#define WV_H1 560
#define WV_TB_H 50
#define WV_SIDE_W 210
#define WV_ASIDE_W 280
#define WV_FOOT_H 28
#define WV_PAD 16
#define WV_CELL_MIN 118
#define WV_CELL_GAP 14
#define WV_TILE_W 92
#define WV_TILE_H 70
#define WV_CELL_H 112
#define WV_NAME_PX 12
#define WV_ROW_H 34
#define WV_HEAD_H 28
#define WV_ROW_PX 13
#define WV_PLACE_TOP 12
#define WV_PLACE_H 28
#define WV_PLACE_GAP 2
#define WV_PLACE_PX 13
#define WV_SECT_PX 11
#define WV_CRUMB_PX 13
#define WV_SEG_H 28
#define WV_SEG_PX 12
#define WV_BTN_H 32
#define WV_BTN_PX 13
#define WV_FIND_W 200
#define WV_PREV_H 170
#define WV_TREE_W 200
#define WV_MENU_W 190
#define WV_MENU_ROW 30
#define WV_KIND_W 110
#define WV_SIZE_W 90
#define WV_WHEN_W 110
#define WV_FOOT_PX 12

#define WV_LIST    0
#define WV_ICONS   1
#define WV_COLUMNS 2
static const char *const wv_view_name[3] = { "List", "Icons", "Columns" };

static int wv_truecol;         /* the window takes colours (win_truecolour) */
static int wv_view = WV_ICONS;
static char wv_find[NAME_LEN]; /* Find here */
static int wv_flen, wv_finding;
static int wv_vis[MAXF], wv_nvis;   /* what Find here lets through */

static struct {
    uint32_t bg, side, line, dash, text, dim, faint, seg, seg_on, btn,
             field, field_foot, accent, on_accent, sel;
    uint32_t cochineal, saffron;
} C;

/* Where things were drawn, for the clicks that come after */
enum { WH_CRUMB, WH_VIEW, WH_NEW, WH_FIND, WH_PLACE, WH_ITEM, WH_TREE,
       WH_TREE_ARROW, WH_OPEN, WH_RENAME, WH_MENU, WH_MAIN };
struct wv_hit { int x, y, w, h, kind, arg; };
#define WV_HITS 400
static struct wv_hit wv_hits[WV_HITS];
static int wv_nhits;

static void wv_hit(int x, int y, int w, int h, int kind, int arg)
{
    if (wv_nhits < WV_HITS) {
        struct wv_hit *t = &wv_hits[wv_nhits++];
        t->x = x; t->y = y; t->w = w; t->h = h; t->kind = kind; t->arg = arg;
    }
}

/* The menu under the right button */
enum { WM_OPEN, WM_RENAME, WM_CUT, WM_COPY, WM_PASTE, WM_TRASH, WM_RESTORE,
       WM_DELETE, WM_NEW, WM_GO, WM_FORMAT };
static const char *const wv_menu_word[] = {
    "Open", "Rename", "Cut", "Copy", "Paste", "Move to Trash", "Restore",
    "Delete for good", "New folder", "Open", "Format..."
};
static int wv_menu_on, wv_menu_x, wv_menu_y, wv_menu_n;
static char wv_menu_path[PATH_LEN];   /* the place it is about, and the */
static uint32_t wv_menu_medium;       /* stick or card behind it */
static int wv_menu_act[8];

/* The places down the left: the home and the folders in it people keep
   things in, the Trash; then the disk */
struct wv_place {
    char label[24];
    char path[PATH_LEN];       /* "" = a stick nothing here can read */
    char kind[16];             /* ... and what is on it */
    int disk;
    uint32_t medium;           /* the stick's or card's number, or 0 */
};
#define WV_PLACES (12 + VOLS_MAX)
static struct wv_place wv_place[WV_PLACES];
static int wv_nplace;

static uint32_t wv_mix(uint32_t a, uint32_t b, int alpha)
{
    uint32_t r = (((a >> 16) & 255) * (uint32_t)alpha + ((b >> 16) & 255) * (uint32_t)(255 - alpha) + 127) / 255;
    uint32_t g = (((a >> 8) & 255) * (uint32_t)alpha + ((b >> 8) & 255) * (uint32_t)(255 - alpha) + 127) / 255;
    uint32_t bl = ((a & 255) * (uint32_t)alpha + (b & 255) * (uint32_t)(255 - alpha) + 127) / 255;
    return r << 16 | g << 8 | bl;
}

static uint32_t wv_hash(const char *s)
{
    uint32_t h = 2166136261u;
    for (; *s; s++)
        h = (h ^ (uint8_t)*s) * 16777619u;
    return h;
}

static void wv_colours(const struct ud_look *l)
{
    if (!l->dark) {
        /* Linen, as the design has it */
        C.bg = 0xFAF8F4;
        C.side = 0xF6F3EC;
        C.line = 0xE3DDD1;
        C.dash = 0xDDD6C9;
        C.text = 0x1D1C1A;
        C.dim = 0x6B675F;
        C.faint = 0xB3AC9F;
        C.seg = 0xEFEBE3;
        C.seg_on = 0xFCFBF8;
        C.btn = 0xFCFBF8;
        C.field = 0xFFFFFF;
        C.field_foot = 0xCFC8BA;
        C.accent = 0x3F5EE8;
        C.on_accent = 0xFFFFFF;
        C.cochineal = 0xC2366F;
        C.saffron = 0xB86E00;
    } else {
        C.bg = l->bg;
        C.side = wv_mix(l->text, l->bg, 8);
        C.line = l->line;
        C.dash = l->line;
        C.text = l->text;
        C.dim = l->dim;
        C.faint = wv_mix(l->dim, l->bg, 150);
        C.seg = wv_mix(l->text, l->bg, 12);
        C.seg_on = l->field;
        C.btn = l->field;
        C.field = l->field;
        C.field_foot = wv_mix(l->dim, l->bg, 150);
        C.accent = l->accent;
        C.on_accent = l->on_accent;
        C.cochineal = l->dye[UD_COCHINEAL];
        C.saffron = l->dye[UD_SAFFRON];
    }
    C.sel = wv_mix(C.accent, C.bg, 31);       /* rgba(accent, 0.12) */
}

/* --- what a file is --- */

enum { WK_FOLDER, WK_PICTURE, WK_SOUND, WK_VIDEO, WK_TEXT, WK_CODE,
       WK_PACKAGE, WK_FILE };
static const char *const wk_word[] = {
    "Folder", "Picture", "Sound", "Video", "Text", "Code", "Package", "File"
};
static const char *const wk_plural[] = {
    "folders", "pictures", "sounds", "videos", "texts", "code files",
    "packages", "files"
};

static int wv_ends(const char *nm, const char *const *list)
{
    int ln = slen(nm);
    for (int i = 0; list[i]; i++)
        if (suffix_is(nm, ln, list[i]))
            return 1;
    return 0;
}

static int wv_kind(const struct entry *e)
{
    static const char *const pic[] = { ".png", ".jpg", ".jpeg", ".bmp",
        ".gif", ".webp", ".psc", ".svg", 0 };
    static const char *const snd[] = { ".mp3", ".wav", ".flac", ".ogg",
        ".opus", ".m4a", ".aac", 0 };
    static const char *const vid[] = { ".mp4", ".m4v", ".mov", ".mkv",
        ".avi", ".webm", 0 };
    static const char *const txt[] = { ".txt", ".md", ".log", ".csv",
        ".cfg", ".ini", ".json", ".html", ".htm", ".xml", 0 };
    static const char *const code[] = { ".c", ".h", ".cpp", ".hpp", ".py",
        ".js", ".ts", ".rs", ".go", ".java", ".s", ".sh", ".mk", 0 };
    if (e->is_dir)
        return WK_FOLDER;
    if (wv_ends(e->name, pic))
        return WK_PICTURE;
    if (wv_ends(e->name, snd))
        return WK_SOUND;
    if (wv_ends(e->name, vid))
        return WK_VIDEO;
    if (wv_ends(e->name, txt))
        return WK_TEXT;
    if (wv_ends(e->name, code) || same(e->name, "Makefile"))
        return WK_CODE;
    if (suffix_is(e->name, slen(e->name), ".tapp"))
        return WK_PACKAGE;
    return WK_FILE;
}

/* A picture's tile: the design's skies and hills, one pair by name */
static const uint32_t wv_sky[12][2] = {
    { 0xA8C4E8, 0x2F4A7A }, { 0xF4C9A0, 0x7A4E3E }, { 0xE8D9B8, 0x6E5E3E },
    { 0x2B2350, 0x1B1338 }, { 0xCDE6D3, 0x2F6E4E }, { 0xF0CFC0, 0x7A5446 },
    { 0xBFD8E8, 0x3E6475 }, { 0xE8C8E0, 0x6E3E66 }, { 0xE6EEF8, 0x8AA6AC },
    { 0xF6E3B4, 0x8A6A2A }, { 0xC2D4D8, 0x3E5E64 }, { 0xD6CCF0, 0x4E3E7A },
};

/* --- the window's own colours, a tile at a time --- */

static uint32_t wv_px[248 * 170];

static void wv_blit(int x, int y, int w, int h, const uint32_t *px)
{
    if (w <= 0 || w > 1024)
        return;
    int rows = 1024 / w;
    for (int r = 0; r < h; r += rows)
        win_blit32(winid, x, y + r, w, h - r < rows ? h - r : rows,
                   px + r * w);
}

/* How many of 16 samples of pixel (i, j) fall inside an ellipse centred
   at (cx, cy) with radii rx, ry - all in pixels */
static int wv_in_ellipse(int i, int j, int cx, int cy, int rx, int ry)
{
    int64_t a = (int64_t)rx * 8, b = (int64_t)ry * 8, n = 0;
    for (int s = 0; s < 16; s++) {
        int64_t dx = (int64_t)i * 8 + (s & 3) * 2 + 1 - (int64_t)cx * 8;
        int64_t dy = (int64_t)j * 8 + (s >> 2) * 2 + 1 - (int64_t)cy * 8;
        if (dx * dx * b * b + dy * dy * a * a <= a * a * b * b)
            n++;
    }
    return (int)n;
}

/* ... and inside a w by h rectangle with corners of radius r */
static int wv_in_round(int i, int j, int w, int h, int r)
{
    if ((i >= r && i < w - r) || (j >= r && j < h - r))
        return 16;
    int cx = i < r ? r : w - r, cy = j < r ? r : h - r, n = 0;
    for (int s = 0; s < 16; s++) {
        int dx = i * 8 + (s & 3) * 2 + 1 - cx * 8;
        int dy = j * 8 + (s >> 2) * 2 + 1 - cy * 8;
        if (dx * dx + dy * dy <= r * r * 64)
            n++;
    }
    return n;
}

/* A picture as the design draws one: its sky, a hill along its foot -
   and, large, the sun and a second hill */
static void wv_picture(int x, int y, int w, int h, int r, const char *name,
                       uint32_t under, int large)
{
    const uint32_t *sky = wv_sky[wv_hash(name) % 12];
    uint32_t mid = wv_mix(sky[0], sky[1], 128);
    for (int j = 0; j < h; j++) {
        for (int i = 0; i < w; i++) {
            int cov = wv_in_round(i, j, w, h, r);
            uint32_t c = sky[0];
            if (large) {
                int sun = wv_in_ellipse(i, j, w - 57, 47, 17, 17);
                if (sun)
                    c = wv_mix(0xFFFFFF, c, sun * 255 / 16);
                int k = wv_in_ellipse(i, j, w / 2, h - 15, w * 6 / 10, 55);
                if (k)
                    c = wv_mix(mid, c, k * 255 / 16);
                k = wv_in_ellipse(i, j, w * 3 / 10, h + 10, w * 4 / 10, 50);
                if (k)
                    c = wv_mix(sky[1], c, k * 255 / 16);
            } else {
                int k = wv_in_ellipse(i, j, w / 2, h - 1, w * 6 / 10, 25);
                if (k)
                    c = wv_mix(sky[1], c, k * 255 / 16);
            }
            wv_px[j * w + i] = cov == 16 ? c : wv_mix(c, under, cov * 255 / 16);
        }
    }
    wv_blit(x, y, w, h, wv_px);
}

/* Any other kind: a tile of its colour and a mark on it */
static void wv_tile(int x, int y, int w, int h, int r, int kind,
                    const char *name, uint32_t under)
{
    if (kind == WK_PICTURE && wv_truecol && w * h <= (int)(sizeof(wv_px) / 4)) {
        wv_picture(x, y, w, h, r, name, under, h >= 120);
        return;
    }
    int s = h < 30 ? 0 : h;            /* no marks on a tiny tile */
    int cx = x + w / 2, cy = y + h / 2;
    switch (kind) {
    case WK_FOLDER: {
        ud_round(winid, x, y, w, h, r, wv_mix(C.accent, C.bg, 36));
        if (!s)
            break;
        int fw = s * 5 / 7, fh = s * 3 / 7;
        ud_round(winid, cx - fw / 2, cy - fh / 2 - s / 14, fw * 2 / 5, s / 7,
                 s / 28 + 1, C.accent);
        ud_round(winid, cx - fw / 2, cy - fh / 2, fw, fh, s / 14 + 1, C.accent);
        break;
    }
    case WK_SOUND:
        ud_round(winid, x, y, w, h, r, wv_mix(C.cochineal, C.bg, 46));
        if (!s)
            break;
        ud_disc(winid, cx - s / 6 - 2, cy + s / 14, s / 6, C.cochineal);
        ud_fill(winid, cx - s / 28, cy - s / 4, s / 22 + 1, s / 3, C.cochineal);
        ud_line(winid, cx, cy - s / 4, cx + s / 7, cy - s / 7, s / 3,
                C.cochineal);
        break;
    case WK_VIDEO:
        ud_round(winid, x, y, w, h, r, 0x2B2350);
        if (!s)
            break;
        for (int i = 0; i <= s / 4; i++) {
            int half = (s / 7) * (s / 4 - i) / (s / 4 > 0 ? s / 4 : 1);
            ud_fill(winid, cx - s / 10 + i, cy - half, 1, 2 * half + 1,
                    0xFFFFFF);
        }
        break;
    case WK_CODE:
        ud_round(winid, x, y, w, h, r, 0x23262F);
        if (!s)
            break;
        ud_text_mid(winid, x, y, w, h, "</>", 0x8FA5FF, UD_MONO, s / 4);
        break;
    case WK_PACKAGE:
        ud_round(winid, x, y, w, h, r, wv_mix(C.saffron, C.bg, 46));
        if (!s)
            break;
        ud_round(winid, cx - s / 5, cy - s / 5, s * 2 / 5, s * 2 / 5, 3,
                 C.saffron);
        ud_fill(winid, cx - s / 5, cy - s / 14, s * 2 / 5, 2, C.bg);
        break;
    default:
        /* a page: text has lines on it, anything else a folded corner */
        ud_round(winid, x, y, w, h, r, C.line);
        ud_round(winid, x + 1, y + 1, w - 2, h - 2, r > 1 ? r - 1 : r, C.field);
        if (!s)
            break;
        if (kind == WK_TEXT || kind == WK_PICTURE) {
            for (int k = 0; k < 4; k++)
                ud_fill(winid, cx - s / 4, cy - s / 5 + k * s / 9,
                        k == 3 ? s / 3 : s / 2, 2, C.faint);
        } else {
            ud_line(winid, cx + s / 8, cy - s / 4, cx + s / 4, cy - s / 8,
                    24, C.faint);
            ud_round(winid, cx - s / 5, cy - s / 4, s * 2 / 5, s / 2, 2,
                     C.faint);
            ud_round(winid, cx - s / 5 + 2, cy - s / 4 + 2, s * 2 / 5 - 4,
                     s / 2 - 4, 1, C.field);
        }
        break;
    }
}

/* --- a few words put together, with no libc --- */

struct wv_str {
    char *s;
    int n, cap;
};

static void ws(struct wv_str *b, const char *t)
{
    while (*t && b->n < b->cap - 1)
        b->s[b->n++] = *t++;
    b->s[b->n] = '\0';
}

static void wn(struct wv_str *b, unsigned v)
{
    char d[12];
    num(d, v);
    ws(b, d);
}

static void wn2(struct wv_str *b, unsigned v)
{
    if (v < 10)
        ws(b, "0");
    wn(b, v);
}

/* A time as the design writes it: "Mon 16 Nov", ", 7:12" after it when
   the hour is wanted, the year when it is not this one */
static void wv_when(struct wv_str *b, int64_t t, int with_time)
{
    static const char *const day[] = { "Thu", "Fri", "Sat", "Sun", "Mon",
                                       "Tue", "Wed" };
    static const char *const mon[] = { "Jan", "Feb", "Mar", "Apr", "May",
        "Jun", "Jul", "Aug", "Sep", "Oct", "Nov", "Dec" };
    int64_t days = t >= 0 ? t / 86400 : (t - 86399) / 86400;
    int64_t secs = t - days * 86400;
    /* days to a date (the proleptic Gregorian calendar) */
    int64_t z = days + 719468, era = (z >= 0 ? z : z - 146096) / 146097;
    int64_t doe = z - era * 146097;
    int64_t yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    int64_t yr = yoe + era * 400, doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    int64_t mp = (5 * doy + 2) / 153;
    int d = (int)(doy - (153 * mp + 2) / 5 + 1);
    int m = (int)(mp < 10 ? mp + 3 : mp - 9);
    if (m <= 2)
        yr++;
    ws(b, day[((days % 7) + 7) % 7]);
    ws(b, " ");
    wn(b, (unsigned)d);
    ws(b, " ");
    ws(b, mon[m - 1]);
    struct time64 now;
    now.rok = 0;
    sys_time(&now);
    if (now.rok && now.rok != (unsigned)yr) {
        ws(b, " ");
        wn(b, (unsigned)yr);
    }
    if (with_time) {
        ws(b, ", ");
        wn(b, (unsigned)(secs / 3600));
        ws(b, ":");
        wn2(b, (unsigned)(secs / 60 % 60));
    }
}

/* Letters set apart by 'em' hundredths of their size: the design's
   small capitals */
static void wv_spaced(int x, int y, const char *s, uint32_t rgb, int px, int em)
{
    char one[2] = { 0, 0 };
    for (; *s; s++) {
        one[0] = *s;
        ud_text(winid, x, y, one, rgb, UD_BOLD, px);
        x += ud_width(one, UD_BOLD, px) + (px * em + 50) / 100;
    }
}

/* --- the places --- */

static void wv_add_place(const char *label, const char *path, int disk)
{
    if (wv_nplace >= WV_PLACES)
        return;
    struct wv_place *p = &wv_place[wv_nplace++];
    p->kind[0] = '\0';
    p->medium = 0;
    ecopy(p->label, label, (int)sizeof(p->label));
    ecopy(p->path, path, PATH_LEN);
    p->disk = disk;
}

static void wv_places(void)
{
    static const char *const sub[] = { "Desktop", "Documents", "Downloads",
        "Pictures", "Music", "Projects", 0 };
    wv_nplace = 0;
    if (home_dir[0]) {
        wv_add_place("Home", home_dir, 0);
        for (int i = 0; sub[i]; i++) {
            char p[PATH_LEN];
            struct stat64k st;
            if (join(p, home_dir, sub[i]) && sys_stat(p, &st) == 0 &&
                st.type == DT2_DIR)
                wv_add_place(sub[i], p, 0);
        }
        if (trash_dir[0])
            wv_add_place("Trash", trash_dir, 0);
    }
    wv_add_place("This computer", "/", 1);
    for (int i = 0; i < nvols; i++) {
        wv_add_place(vols[i].name, vols[i].path, 1);
        ecopy(wv_place[wv_nplace - 1].kind, vols[i].kind,
              sizeof(vols[i].kind));
        wv_place[wv_nplace - 1].medium = vols[i].medium;
    }
}

/* The place 'here' is in: the one whose path is the longest beginning
   of it */
static int wv_place_here(void)
{
    int best = -1, best_len = -1;
    for (int i = 0; i < wv_nplace; i++) {
        const char *p = wv_place[i].path;
        if (!p[0])
            continue;
        int n = slen(p), k = 0;
        while (k < n && p[k] == here[k])
            k++;
        if (k < n || (n > 1 && here[n] && here[n] != '/'))
            continue;
        if (n > best_len) {
            best = i;
            best_len = n;
        }
    }
    return best;
}

/* --- what is shown --- */

static char wv_lower(char c)
{
    return c >= 'A' && c <= 'Z' ? (char)(c + 32) : c;
}

static int wv_matches(const char *name)
{
    if (!wv_flen)
        return 1;
    for (int i = 0; name[i]; i++) {
        int k = 0;
        while (k < wv_flen && name[i + k] &&
               wv_lower(name[i + k]) == wv_lower(wv_find[k]))
            k++;
        if (k == wv_flen)
            return 1;
    }
    return 0;
}

static void wv_filter(void)
{
    wv_nvis = 0;
    for (int i = 0; i < count; i++)
        if (wv_matches(items[i].name))
            wv_vis[wv_nvis++] = i;
}

/* The chosen file's dimensions and time, read when it is chosen */
static uint8_t wv_head[65536];
static char wv_det_name[NAME_LEN];
static int wv_det_w, wv_det_h;
static int64_t wv_det_time;

static unsigned wv_be16(const uint8_t *p) { return (unsigned)p[0] << 8 | p[1]; }
static unsigned wv_le16(const uint8_t *p) { return (unsigned)p[1] << 8 | p[0]; }
static unsigned wv_be32(const uint8_t *p)
{
    return (unsigned)p[0] << 24 | (unsigned)p[1] << 16 | (unsigned)p[2] << 8 | p[3];
}
static unsigned wv_le32(const uint8_t *p)
{
    return (unsigned)p[3] << 24 | (unsigned)p[2] << 16 | (unsigned)p[1] << 8 | p[0];
}

/* How large a picture is, from its first bytes: PNG's header, GIF's
   screen, BMP's header, a JPEG's frame */
static int wv_dims(const char *name, int *w, int *h)
{
    int fd = (int)sys_open(name, O_READ);
    if (fd < 0)
        return 0;
    int n = 0;
    while (n < (int)sizeof(wv_head)) {
        int got = (int)sys_read(fd, wv_head + n, (uint32_t)(sizeof(wv_head) - (unsigned)n));
        if (got <= 0)
            break;
        n += got;
    }
    sys_close(fd);
    const uint8_t *b = wv_head;
    if (n >= 24 && b[0] == 0x89 && b[1] == 'P' && b[2] == 'N' && b[3] == 'G') {
        *w = (int)wv_be32(b + 16);
        *h = (int)wv_be32(b + 20);
        return 1;
    }
    if (n >= 10 && b[0] == 'G' && b[1] == 'I' && b[2] == 'F') {
        *w = (int)wv_le16(b + 6);
        *h = (int)wv_le16(b + 8);
        return 1;
    }
    if (n >= 26 && b[0] == 'B' && b[1] == 'M') {
        int hh = (int)wv_le32(b + 22);
        *w = (int)wv_le32(b + 18);
        *h = hh < 0 ? -hh : hh;
        return 1;
    }
    if (n >= 4 && b[0] == 0xFF && b[1] == 0xD8) {
        int i = 2;
        while (i + 9 < n) {
            if (b[i] != 0xFF) {
                i++;
                continue;
            }
            int m = b[i + 1];
            if (m == 0xFF) {
                i++;
                continue;
            }
            if (m == 0xD8 || m == 0x01 || (m >= 0xD0 && m <= 0xD7)) {
                i += 2;
                continue;
            }
            if (m >= 0xC0 && m <= 0xCF && m != 0xC4 && m != 0xC8 && m != 0xCC) {
                *h = (int)wv_be16(b + i + 5);
                *w = (int)wv_be16(b + i + 7);
                return 1;
            }
            i += 2 + (int)wv_be16(b + i + 2);
        }
    }
    return 0;
}

static void wv_details(void)
{
    if (chosen < 0) {
        wv_det_of = -1;
        return;
    }
    if (wv_det_of >= 0 && same(wv_det_name, items[chosen].name)) {
        wv_det_of = chosen;
        return;
    }
    wv_det_of = chosen;
    ecopy(wv_det_name, items[chosen].name, NAME_LEN);
    wv_det_w = wv_det_h = 0;
    wv_det_time = 0;
    char p[PATH_LEN];
    struct stat64k st;
    if (join(p, here, items[chosen].name) && sys_stat(p, &st) == 0)
        wv_det_time = st.mtime;
    int kind = wv_kind(&items[chosen]);
    if (kind == WK_PICTURE)
        wv_dims(items[chosen].name, &wv_det_w, &wv_det_h);

    /* said on the serial port, for scripts/tests/t_filesweave.py */
    print("[files] chose ");
    print(items[chosen].name);
    print(": ");
    print(wk_word[kind]);
    if (wv_det_w) {
        print(" ");
        print_dec((uint32_t)wv_det_w);
        print("x");
        print_dec((uint32_t)wv_det_h);
    }
    print("\n");
}

/* --- the geometry --- */

static int wv_aside_w(void)
{
    return cw >= 760 ? WV_ASIDE_W : 0;
}

static int wv_main_x(void) { return WV_SIDE_W + 1; }
static int wv_main_w(void)
{
    int a = wv_aside_w();
    return cw - WV_SIDE_W - 1 - (a ? a + 1 : 0);
}
static int wv_main_y(void) { return WV_TB_H + 1; }
static int wv_main_h(void) { return ch - WV_TB_H - 1 - WV_FOOT_H - 1; }

/* Where the files are in the main part: the tree takes the left of it
   in Columns */
static int wv_list_x(void)
{
    return wv_main_x() + (wv_view == WV_COLUMNS ? WV_TREE_W + 1 : 0);
}
static int wv_list_w(void)
{
    return wv_main_w() - (wv_view == WV_COLUMNS ? WV_TREE_W + 1 : 0);
}

static int wv_cols(int *cell_w)
{
    int inner = wv_list_w() - 2 * WV_PAD;
    int cols = (inner + WV_CELL_GAP) / (WV_CELL_MIN + WV_CELL_GAP);
    if (cols < 1)
        cols = 1;
    *cell_w = (inner - (cols - 1) * WV_CELL_GAP) / cols;
    return cols;
}

static int wv_rows_fit(void)
{
    if (wv_view == WV_ICONS)
        return (wv_main_h() - WV_PAD + WV_CELL_GAP) / (WV_CELL_H + WV_CELL_GAP);
    return (wv_main_h() - WV_PAD - WV_HEAD_H) / WV_ROW_H;
}

/* --- drawing --- */

/* The way here, as crumbs between x and 'end': Home / Pictures /
   November, or a stick's name and the folders on it. When they are too
   long for the room, the ones in the middle give way to dots. */
#define WV_CRUMBS 64
static void wv_draw_crumbs(int x, int end)
{
    static struct { int from, to, w; } c[WV_CRUMBS];
    int base = ud_baseline(0, WV_TB_H, WV_CRUMB_PX), n = 0;
    int on = vol_at(here);
    int start = on >= 0 ? slen(vols[on].path) :
                is_under(here, home_dir) ? slen(home_dir) : 0;
    const char *first = on >= 0 ? vols[on].name :
                        start ? "Home" : "This computer";
    for (int i = start; here[i] && n < WV_CRUMBS;) {
        while (here[i] == '/')
            i++;
        if (!here[i])
            break;
        c[n].from = i;
        while (here[i] && here[i] != '/')
            i++;
        c[n++].to = i;
    }
    int gap = ud_width("/", UD_SANS, WV_CRUMB_PX) + 12;
    char part[NAME_LEN];
    int fw = ud_width(first, n ? UD_SANS : UD_BOLD, WV_CRUMB_PX);
    int dots = ud_width("..", UD_SANS, WV_CRUMB_PX) + gap;
    int room = end - x - fw, from = n;
    for (int k = n - 1; k >= 0; k--) {
        int len = c[k].to - c[k].from;
        ecopy(part, here + c[k].from,
              len < NAME_LEN - 1 ? len + 1 : NAME_LEN);
        fit(part, NAME_LEN, part, 240, k == n - 1 ? UD_BOLD : UD_SANS,
            WV_CRUMB_PX);
        c[k].w = ud_width(part, k == n - 1 ? UD_BOLD : UD_SANS, WV_CRUMB_PX);
        room -= c[k].w + gap;
        if (k < n - 1 && room < (k ? dots : 0))
            break;
        from = k;
    }

    ud_text(winid, x, base, first, n ? C.dim : C.text, n ? UD_SANS : UD_BOLD,
            WV_CRUMB_PX);
    wv_hit(x, 8, fw, WV_TB_H - 16, WH_CRUMB, 0);
    x += fw;
    if (from > 0) {
        ud_text(winid, x + 6, base, "/", C.faint, UD_SANS, WV_CRUMB_PX);
        ud_text(winid, x + gap, base, "..", C.faint, UD_SANS, WV_CRUMB_PX);
        x += dots;
    }
    for (int k = from; k < n; k++) {
        int len = c[k].to - c[k].from, font = k == n - 1 ? UD_BOLD : UD_SANS;
        ecopy(part, here + c[k].from,
              len < NAME_LEN - 1 ? len + 1 : NAME_LEN);
        fit(part, NAME_LEN, part, 240, font, WV_CRUMB_PX);
        ud_text(winid, x + 6, base, "/", C.faint, UD_SANS, WV_CRUMB_PX);
        x += gap;
        ud_text(winid, x, base, part, k == n - 1 ? C.text : C.dim, font,
                WV_CRUMB_PX);
        wv_hit(x, 8, c[k].w, WV_TB_H - 16, WH_CRUMB, c[k].to);
        x += c[k].w;
    }
}

static void wv_draw_toolbar(void)
{
    ud_fill(winid, 0, 0, cw, WV_TB_H, C.bg);
    ud_fill(winid, 0, WV_TB_H, cw, 1, C.line);

    /* from the right: Find here, New folder, the views */
    int fx = cw - 14 - WV_FIND_W, fy = (WV_TB_H - WV_BTN_H) / 2;
    ud_round(winid, fx, fy, WV_FIND_W, WV_BTN_H, 8, wv_finding ? C.accent : C.line);
    ud_round(winid, fx + 1, fy + 1, WV_FIND_W - 2, WV_BTN_H - 2, 7, C.field);
    for (int k = 0; k < WV_FIND_W - 16; k += 6)       /* the dashed foot */
        ud_fill(winid, fx + 8 + k, fy + WV_BTN_H - 2, 3, 2,
                wv_finding ? C.accent : C.field_foot);
    ud_ring(winid, fx + 10, fy + 9, 11, 11, 6, C.dim);   /* a glass */
    ud_line(winid, fx + 19, fy + 19, fx + 23, fy + 23, 32, C.dim);
    if (wv_flen || wv_finding) {
        char shown[NAME_LEN + 2];
        ecopy(shown, wv_find, NAME_LEN);
        if (wv_finding) {
            int n = slen(shown);
            shown[n] = '_';
            shown[n + 1] = '\0';
        }
        ud_text(winid, fx + 30, ud_baseline(fy, WV_BTN_H, WV_SEG_PX), shown,
                C.text, UD_SANS, WV_SEG_PX);
    } else {
        ud_text(winid, fx + 30, ud_baseline(fy, WV_BTN_H, WV_SEG_PX),
                "Find here", C.faint, UD_SANS, WV_SEG_PX);
    }
    wv_hit(fx, fy, WV_FIND_W, WV_BTN_H, WH_FIND, 0);

    int nw = ud_width("New folder", UD_SANS, WV_BTN_PX) + 24;
    int nx = fx - 8 - nw;
    ud_round(winid, nx, fy, nw, WV_BTN_H, 8,
             asking == ASK_FOLDER ? C.accent : C.dash);
    ud_round(winid, nx + 1, fy + 1, nw - 2, WV_BTN_H - 2, 7, C.btn);
    ud_text_mid(winid, nx, fy, nw, WV_BTN_H, "New folder", C.text, UD_SANS,
                WV_BTN_PX);
    wv_hit(nx, fy, nw, WV_BTN_H, WH_NEW, 0);

    int sw[3], total = 6;
    for (int v = 0; v < 3; v++) {
        sw[v] = ud_width(wv_view_name[v], UD_BOLD, WV_SEG_PX) + 24;
        total += sw[v];
    }
    int sx = nx - 8 - total, sy = (WV_TB_H - WV_SEG_H - 6) / 2;
    ud_round(winid, sx, sy, total, WV_SEG_H + 6, 9, C.dash);
    ud_round(winid, sx + 1, sy + 1, total - 2, WV_SEG_H + 4, 8, C.seg);
    int vx = sx + 3;
    for (int v = 0; v < 3; v++) {
        int on = v == wv_view;
        if (on) {
            ud_round(winid, vx, sy + 3, sw[v], WV_SEG_H, 6, C.accent);
            ud_round(winid, vx, sy + 3, sw[v], WV_SEG_H - 2, 6, C.seg_on);
        }
        ud_text_mid(winid, vx, sy + 3, sw[v], WV_SEG_H, wv_view_name[v],
                    C.text, on ? UD_BOLD : UD_SANS, WV_SEG_PX);
        wv_hit(vx, sy + 3, sw[v], WV_SEG_H, WH_VIEW, v);
        vx += sw[v];
    }
    wv_draw_crumbs(14, sx - 12);
}

static void wv_draw_side(void)
{
    int y0 = WV_TB_H + 1, h = ch - y0 - WV_FOOT_H - 1;
    ud_fill(winid, 0, y0, WV_SIDE_W, h, C.side);
    ud_fill(winid, WV_SIDE_W, y0, 1, h, C.line);
    int at = wv_place_here();
    int y = y0 + WV_PLACE_TOP, disk = -1;
    for (int i = 0; i < wv_nplace; i++) {
        if (wv_place[i].disk != disk) {
            if (disk >= 0)
                y += 10;
            disk = wv_place[i].disk;
            wv_spaced(18, ud_baseline(y, WV_PLACE_H, WV_SECT_PX),
                      disk ? "DISKS" : "PLACES", C.dim, WV_SECT_PX, 8);
            y += WV_PLACE_H + WV_PLACE_GAP;
        }
        int on = i == at;
        if (on)
            ud_round(winid, 8, y, WV_SIDE_W - 16, WV_PLACE_H, 7, C.sel);
        if (on)
            ud_round(winid, 18, y + (WV_PLACE_H - 8) / 2, 6, 8, 4, C.accent);
        int readable = wv_place[i].path[0] != 0;
        ud_text(winid, 18 + 6 + 9, ud_baseline(y, WV_PLACE_H, WV_PLACE_PX),
                wv_place[i].label, readable ? C.text : C.dim,
                on ? UD_BOLD : UD_SANS, WV_PLACE_PX);
        if (!readable)                 /* why it cannot be gone to */
            ud_text_right_l(winid, WV_SIDE_W - 18,
                            ud_baseline(y, WV_PLACE_H, WV_SECT_PX),
                            wv_place[i].kind[0] ? wv_place[i].kind : "unknown",
                            C.faint, UD_SANS, WV_SECT_PX);
        wv_hit(8, y, WV_SIDE_W - 16, WV_PLACE_H, WH_PLACE, i);
        y += WV_PLACE_H + WV_PLACE_GAP;
    }
}

static void wv_draw_icons(void)
{
    int cell_w, cols = wv_cols(&cell_w);
    int x0 = wv_list_x() + WV_PAD, y0 = wv_main_y() + WV_PAD;
    int bottom = wv_main_y() + wv_main_h();
    char cut[NAME_LEN + 4];
    for (int k = wv_top * cols; k < wv_nvis; k++) {
        int row = k / cols - wv_top, col = k % cols;
        int cx = x0 + col * (cell_w + WV_CELL_GAP);
        int cy = y0 + row * (WV_CELL_H + WV_CELL_GAP);
        if (cy + WV_CELL_H > bottom)
            break;
        int idx = wv_vis[k], on = idx == chosen;
        if (on) {
            ud_round(winid, cx - 2, cy - 2, cell_w + 4, WV_CELL_H + 4, 12,
                     C.accent);
            ud_round(winid, cx, cy, cell_w, WV_CELL_H, 10,
                     wv_mix(C.accent, C.bg, 31));
        }
        uint32_t under = on ? wv_mix(C.accent, C.bg, 31) : C.bg;
        wv_tile(cx + (cell_w - WV_TILE_W) / 2, cy + 10, WV_TILE_W,
                WV_TILE_H, 8, wv_kind(&items[idx]), items[idx].name, under);
        fit(cut, (int)sizeof(cut), items[idx].name, cell_w - 8,
            on ? UD_BOLD : UD_SANS, WV_NAME_PX);
        int tw = ud_width(cut, on ? UD_BOLD : UD_SANS, WV_NAME_PX);
        ud_text(winid, cx + (cell_w - tw) / 2, cy + 10 + WV_TILE_H + 8 + 12,
                cut, C.text, on ? UD_BOLD : UD_SANS, WV_NAME_PX);
        wv_hit(cx, cy, cell_w, WV_CELL_H, WH_ITEM, idx);
    }
}

static void wv_draw_list(void)
{
    int x = wv_list_x() + WV_PAD, w = wv_list_w() - 2 * WV_PAD;
    int y = wv_main_y() + WV_PAD;
    int when_x = x + w - 12 - WV_WHEN_W;
    int size_x = when_x - 12 - WV_SIZE_W;
    int kind_x = size_x - 12 - WV_KIND_W;
    int hb = ud_baseline(y, WV_HEAD_H, WV_SECT_PX);
    wv_spaced(x + 12, hb, "NAME", C.dim, WV_SECT_PX, 8);
    wv_spaced(kind_x, hb, "KIND", C.dim, WV_SECT_PX, 8);
    wv_spaced(size_x, hb, "SIZE", C.dim, WV_SECT_PX, 8);
    wv_spaced(when_x, hb, "CHANGED", C.dim, WV_SECT_PX, 8);
    for (int k = 0; k < w; k += 6)
        ud_fill(winid, x + k, y + WV_HEAD_H - 1, k + 3 <= w ? 3 : w - k, 1,
                C.dash);
    y += WV_HEAD_H;
    int bottom = wv_main_y() + wv_main_h();
    char cut[NAME_LEN + 4];
    for (int k = wv_top; k < wv_nvis && y + WV_ROW_H <= bottom; k++, y += WV_ROW_H) {
        int idx = wv_vis[k], on = idx == chosen;
        if (on)
            ud_round(winid, x, y, w, WV_ROW_H, 7, C.sel);
        int kind = wv_kind(&items[idx]);
        wv_tile(x + 12, y + (WV_ROW_H - 14) / 2, 18, 14, 3, kind,
                items[idx].name, on ? C.sel : C.bg);
        int base = ud_baseline(y, WV_ROW_H, WV_ROW_PX);
        fit(cut, (int)sizeof(cut), items[idx].name, kind_x - (x + 40) - 12,
            on ? UD_BOLD : UD_SANS, WV_ROW_PX);
        ud_text(winid, x + 40, base, cut, C.text, on ? UD_BOLD : UD_SANS,
                WV_ROW_PX);
        int sb = ud_baseline(y, WV_ROW_H, WV_NAME_PX);
        ud_text(winid, kind_x, sb, wk_word[kind], C.dim, UD_SANS, WV_NAME_PX);
        char t[40];
        if (items[idx].is_dir) {
            ecopy(t, "-", sizeof(t));
        } else {
            format_bytes(items[idx].size, t, (int)sizeof(t));
        }
        ud_text(winid, size_x, sb, t, C.dim, UD_SANS, WV_NAME_PX);
        char p[PATH_LEN];
        struct stat64k st;
        if (join(p, here, items[idx].name) && sys_stat(p, &st) == 0) {
            struct wv_str b = { t, 0, (int)sizeof(t) };
            t[0] = '\0';
            wv_when(&b, st.mtime, 0);
            ud_text(winid, when_x, sb, t, C.dim, UD_SANS, WV_NAME_PX);
        }
        wv_hit(x, y, w, WV_ROW_H, WH_ITEM, idx);
    }
}

static void wv_draw_tree(void)
{
    int x0 = wv_main_x(), y0 = wv_main_y();
    ud_fill(winid, x0 + WV_TREE_W, y0, 1, wv_main_h(), C.line);
    int y = y0 + 10;
    for (int i = ttop; i < nnodes && y + 26 <= y0 + wv_main_h(); i++, y += 26) {
        const struct node *n = &nodes[i];
        int x = x0 + 10 + n->depth * TREE_STEP;
        int on = same(n->path, here);
        if (on)
            ud_round(winid, x0 + 6, y, WV_TREE_W - 12, 26, 7, C.sel);
        int ay = y + 13;
        if (n->open) {
            ud_line(winid, x, ay - 2, x + 3, ay + 1, 20, C.dim);
            ud_line(winid, x + 3, ay + 1, x + 6, ay - 2, 20, C.dim);
        } else {
            ud_line(winid, x + 2, ay - 3, x + 5, ay, 20, C.dim);
            ud_line(winid, x + 5, ay, x + 2, ay + 3, 20, C.dim);
        }
        wv_hit(x - 4, y, 14, 26, WH_TREE_ARROW, i);
        char label[NAME_LEN + 4];
        const char *name = i == 0 ? "This computer" : last_part(n->path);
        fit(label, (int)sizeof(label), name, x0 + WV_TREE_W - (x + 14) - 8,
            on ? UD_BOLD : UD_SANS, WV_PLACE_PX);
        ud_text(winid, x + 14, ud_baseline(y, 26, WV_PLACE_PX), label, C.text,
                on ? UD_BOLD : UD_SANS, WV_PLACE_PX);
        wv_hit(x + 10, y, x0 + WV_TREE_W - (x + 10), 26, WH_TREE, i);
    }
}

/* What opens the chosen file, said on its button */
static const char *wv_open_word(int kind)
{
    switch (kind) {
    case WK_FOLDER:  return "Open";
    case WK_PICTURE: return "Open in Viewer";
    case WK_SOUND:   return "Play in Skein";
    case WK_VIDEO:   return "Open in Player";
    case WK_PACKAGE: return "Install";
    default:         return "Open in Editor";
    }
}

static void wv_draw_aside(void)
{
    int aw = wv_aside_w();
    if (!aw)
        return;
    int x0 = cw - aw, y0 = wv_main_y(), h = wv_main_h();
    ud_fill(winid, x0 - 1, y0, 1, h, C.line);
    ud_fill(winid, x0, y0, aw, h, C.side);
    int x = x0 + WV_PAD, w = aw - 2 * WV_PAD, y = y0 + WV_PAD;
    char line[96];
    struct wv_str b = { line, 0, (int)sizeof(line) };
    line[0] = '\0';
    const char *title;
    int kind;
    if (chosen >= 0) {
        wv_details();
        kind = wv_kind(&items[chosen]);
        title = items[chosen].name;
        wv_tile(x, y, w, WV_PREV_H, 12, kind, title, C.side);
        ws(&b, wk_word[kind]);
        if (wv_det_w) {
            ws(&b, " \xC2\xB7 ");
            wn(&b, (unsigned)wv_det_w);
            ws(&b, " \xC3\x97 ");
            wn(&b, (unsigned)wv_det_h);
        }
        if (!items[chosen].is_dir) {
            char sz[24];
            format_bytes(items[chosen].size, sz, (int)sizeof(sz));
            ws(&b, " \xC2\xB7 ");
            ws(&b, sz);
        }
    } else {
        kind = WK_FOLDER;
        title = here[1] ? last_part(here) : "This computer";
        wv_tile(x, y, w, WV_PREV_H, 12, WK_FOLDER, title, C.side);
        int on = vol_at(here);
        if (on >= 0 && same(vols[on].path, here)) {
            ws(&b, vols[on].where);
            ws(&b, " \xC2\xB7 ");
            ws(&b, vols[on].kind);
            ws(&b, vols[on].read_only ? " \xC2\xB7 read only \xC2\xB7 "
                                      : " \xC2\xB7 ");
        } else {
            ws(&b, "Folder \xC2\xB7 ");
        }
        wn(&b, (unsigned)count);
        ws(&b, count == 1 ? " item" : " items");
    }
    y += WV_PREV_H + 12;
    char cut[NAME_LEN + 4];
    fit(cut, (int)sizeof(cut), title, w, UD_BOLD, 15);
    ud_text(winid, x, y + 15, cut, C.text, UD_BOLD, 15);
    ud_text(winid, x, y + 15 + 19, line, C.dim, UD_SANS, WV_NAME_PX);
    y += 15 + 19 + 16;

    /* its rows: when it changed, and where it is */
    if (chosen >= 0) {
        char when[48];
        struct wv_str wb = { when, 0, (int)sizeof(when) };
        when[0] = '\0';
        if (wv_det_time)
            wv_when(&wb, wv_det_time, 1);
        ud_text(winid, x, y + 12, "Changed", C.dim, UD_SANS, WV_NAME_PX);
        ud_text_right(winid, x + w, y + 12, when, C.text, UD_SANS, WV_NAME_PX);
        for (int k = 0; k < w; k += 6)
            ud_fill(winid, x + k, y + 18, 3, 1, C.dash);
        y += 26;
        int at = wv_place_here();
        const char *where = at >= 0 ? wv_place[at].label : "This computer";
        if (at >= 0 && !same(wv_place[at].path, here))
            where = last_part(here);
        ud_text(winid, x, y + 12, "Where", C.dim, UD_SANS, WV_NAME_PX);
        ud_text_right(winid, x + w, y + 12, where, C.text, UD_SANS, WV_NAME_PX);
    }

    /* what opens it, and a new name for it */
    int by = y0 + h - WV_PAD - 34;
    if (chosen >= 0) {
        const char *rn = in_trash ? "Restore" : "Rename";
        int rw = ud_width(rn, UD_SANS, WV_BTN_PX) + 24;
        int ow = w - 8 - rw;
        ud_round(winid, x, by, ow, 34, 8, C.accent);
        ud_text_mid(winid, x, by, ow, 34, wv_open_word(kind), C.on_accent,
                    UD_BOLD, WV_BTN_PX);
        wv_hit(x, by, ow, 34, WH_OPEN, 0);
        ud_round(winid, x + ow + 8, by, rw, 34, 8, C.dash);
        ud_round(winid, x + ow + 9, by + 1, rw - 2, 32, 7, C.btn);
        ud_text_mid(winid, x + ow + 8, by, rw, 34, rn, C.text, UD_SANS,
                    WV_BTN_PX);
        wv_hit(x + ow + 8, by, rw, 34, WH_RENAME, 0);
    }
}

/* Along the foot: how many, and of what; how many chosen; how full the
   disk is */
static void wv_foot_words(char *out, int cap)
{
    struct wv_str b = { out, 0, cap };
    out[0] = '\0';
    int per[8] = { 0 };
    for (int i = 0; i < count; i++)
        per[wv_kind(&items[i])]++;
    int kinds = 0, one = 0;
    for (int k = 0; k < 8; k++)
        if (per[k]) {
            kinds++;
            one = k;
        }
    if (kinds == 1) {
        wn(&b, (unsigned)count);
        ws(&b, " ");
        if (count == 1) {
            char w[24];
            ecopy(w, wk_word[one], (int)sizeof(w));
            w[0] = wv_lower(w[0]);
            ws(&b, w);
        } else {
            ws(&b, wk_plural[one]);
        }
    } else {
        wn(&b, (unsigned)per[WK_FOLDER]);
        ws(&b, per[WK_FOLDER] == 1 ? " folder, " : " folders, ");
        wn(&b, (unsigned)(count - per[WK_FOLDER]));
        ws(&b, count - per[WK_FOLDER] == 1 ? " file" : " files");
    }
    if (wv_flen) {
        ws(&b, " \xC2\xB7 ");
        wn(&b, (unsigned)wv_nvis);
        ws(&b, " found");
    }
    if (chosen >= 0)
        ws(&b, " \xC2\xB7 1 chosen");
    /* how full the disk is that this folder is on */
    uint64_t use[2] = { 0, 0 };
    int on = vol_at(here);
    if (on >= 0) {
        if (vols[on].free != ~0ull) {
            use[0] = vols[on].total - vols[on].free;
            use[1] = vols[on].total;
        }
    } else if (sys_fs_usage(use) < 0) {
        use[1] = 0;
    }
    if (use[1]) {
        char a[24], t[24];
        format_bytes(use[0], a, (int)sizeof(a));
        format_bytes(use[1], t, (int)sizeof(t));
        ws(&b, " \xC2\xB7 ");
        ws(&b, a);
        ws(&b, " used of ");
        ws(&b, t);
    }
}

static void wv_draw_foot(void)
{
    int fy = ch - WV_FOOT_H;
    ud_fill(winid, 0, fy - 1, cw, 1, C.line);
    ud_fill(winid, 0, fy, cw, WV_FOOT_H, C.bg);
    int fb = ud_baseline(fy, WV_FOOT_H, WV_FOOT_PX);
    if (job.on) {
        char words[160];
        job_words(words, (int)sizeof(words));
        ud_text(winid, 14, fb, words, C.accent, UD_BOLD, WV_FOOT_PX);
        return;
    }
    if (asking) {
        char line[NAME_LEN + 32];
        ecopy(line, asking == ASK_FOLDER ? "Folder name: " : "New name: ", 32);
        int p = slen(line);
        for (int i = 0; i < alen; i++)
            line[p++] = answer[i];
        line[p++] = '_';
        line[p] = '\0';
        ud_text(winid, 14, fb, line, C.accent, UD_BOLD, WV_FOOT_PX);
        return;
    }
    char words[160];
    wv_foot_words(words, (int)sizeof(words));
    ud_text(winid, 14, fb, words, C.dim, UD_SANS, WV_FOOT_PX);
    if (note[0])
        ud_text_right_l(winid, cw - 14, fb, note, C.text, UD_SANS, WV_FOOT_PX);
}

static void wv_draw_menu(void)
{
    if (!wv_menu_on)
        return;
    int h = wv_menu_n * WV_MENU_ROW + 12;
    int x = wv_menu_x, y = wv_menu_y;
    if (x + WV_MENU_W > cw - 4)
        x = cw - 4 - WV_MENU_W;
    if (y + h > ch - 4)
        y = ch - 4 - h;
    ud_round(winid, x, y, WV_MENU_W, h, 10, C.dash);
    ud_round(winid, x + 1, y + 1, WV_MENU_W - 2, h - 2, 9, C.field);
    for (int i = 0; i < wv_menu_n; i++) {
        int ry = y + 6 + i * WV_MENU_ROW;
        int act = wv_menu_act[i];
        uint32_t ink = act == WM_TRASH || act == WM_DELETE ? 0xC9302C : C.text;
        ud_text(winid, x + 14, ud_baseline(ry, WV_MENU_ROW, WV_ROW_PX),
                wv_menu_word[act], ink, UD_SANS, WV_ROW_PX);
        wv_hit(x + 4, ry, WV_MENU_W - 8, WV_MENU_ROW, WH_MENU, act);
    }
}

static void wv_scroll(int notches);

static void wv_draw(const struct ud_look *l)
{
    if (!wv_truecol) {
        win_truecolour(winid);
        wv_truecol = 1;
    }
    wv_colours(l);
    wv_filter();
    wv_scroll(0);                      /* a shorter list than it was */
    wv_nhits = 0;
    ud_hold(winid, 1);
    ud_fill(winid, 0, 0, cw, ch, C.bg);
    wv_draw_toolbar();
    wv_draw_side();
    /* the main part takes the clicks that land on nothing in it */
    wv_hit(wv_main_x(), wv_main_y(), wv_main_w(), wv_main_h(), WH_MAIN, 0);
    if (wv_view == WV_COLUMNS)
        wv_draw_tree();
    if (wv_view == WV_ICONS)
        wv_draw_icons();
    else
        wv_draw_list();
    if (!wv_nvis)
        ud_text(winid, wv_list_x() + WV_PAD,
                wv_main_y() + WV_PAD + (wv_view == WV_ICONS ? 14 : WV_HEAD_H + 22),
                wv_flen ? "Nothing here is called that" : "This folder is empty",
                C.dim, UD_SANS, WV_ROW_PX);
    wv_draw_aside();
    wv_draw_foot();
    wv_draw_menu();
    ui.win = winid;
    ui.w = cw;
    ui.h = ch;
    ug_modal_draw(&ui, &ask);
    ud_hold(winid, 0);
}

/* --- the mouse and the keys, under Weave --- */

static void wv_menu_add(int act)
{
    if (wv_menu_n < 8)
        wv_menu_act[wv_menu_n++] = act;
}

static void wv_open_menu(int x, int y)
{
    int on_item = -1, on_place = -1;
    for (int i = wv_nhits - 1; i >= 0; i--) {
        const struct wv_hit *t = &wv_hits[i];
        if ((t->kind == WH_ITEM || t->kind == WH_PLACE) && x >= t->x &&
            x < t->x + t->w && y >= t->y && y < t->y + t->h) {
            *(t->kind == WH_ITEM ? &on_item : &on_place) = t->arg;
            break;
        }
    }
    wv_menu_n = 0;
    if (on_place >= 0) {
        /* (kept with the menu: the places may be others by the click) */
        ecopy(wv_menu_path, wv_place[on_place].path, PATH_LEN);
        wv_menu_medium = wv_place[on_place].medium;
        if (wv_menu_path[0])
            wv_menu_add(WM_GO);
        if (wv_menu_medium)
            wv_menu_add(WM_FORMAT);
    } else if (on_item >= 0) {
        chosen = on_item;
        if (in_trash) {
            wv_menu_add(WM_RESTORE);
            wv_menu_add(WM_DELETE);
        } else {
            int on = vol_at(here), can = on < 0 || !vols[on].read_only;
            wv_menu_add(WM_OPEN);
            if (can) {
                wv_menu_add(WM_RENAME);
                wv_menu_add(WM_CUT);
            }
            wv_menu_add(WM_COPY);
            if (clip[0] && can)
                wv_menu_add(WM_PASTE);
            if (can)
                wv_menu_add(disk_of(here, 0) ? WM_DELETE : WM_TRASH);
        }
    } else if (!in_trash && !only_read()) {
        wv_menu_add(WM_NEW);
        if (clip[0])
            wv_menu_add(WM_PASTE);
    }
    if (!wv_menu_n)
        return;
    wv_menu_on = 1;
    wv_menu_x = x;
    wv_menu_y = y;
}

static void wv_menu_do(int act)
{
    switch (act) {
    case WM_OPEN:    open_chosen(); break;
    case WM_RENAME:  ask_for(ASK_RENAME); break;
    case WM_CUT:     take(1); break;
    case WM_COPY:    take(0); break;
    case WM_PASTE:   paste(); break;
    case WM_TRASH:
    case WM_DELETE:  delete_chosen(); break;
    case WM_RESTORE: restore_chosen(); break;
    case WM_NEW:     ask_for(ASK_FOLDER); break;
    case WM_GO:      go_to(wv_menu_path); break;
    case WM_FORMAT:  open_format(wv_menu_medium); break;
    }
}

/* After the folder is read again: the places (a folder made in the
   home may be one), and where it is, said once on the serial port */
static char wv_said_here[PATH_LEN];
static int wv_said_count = -1;

/* The sticks and cards beside the disk, said when they change */
static void wv_say_disks(void)
{
    static struct media_info said[VOLS_MAX];
    static int nsaid;
    int differs = nsaid != nvols;
    for (int i = 0; i < nvols && !differs; i++)
        differs = !same(said[i].name, vols[i].name);
    if (!differs)
        return;
    print("[files] disks:");
    for (nsaid = 0; nsaid < nvols; nsaid++) {
        said[nsaid] = vols[nsaid];
        print(" ");
        print(vols[nsaid].path[0] ? vols[nsaid].path :
              vols[nsaid].kind[0] ? vols[nsaid].kind : "unknown");
    }
    print(nvols ? "\n" : " none\n");
}

static void wv_after_reread(void)
{
    if (!wv)
        return;
    wv_places();
    wv_say_disks();
    if (!same(wv_said_here, here) || wv_said_count != count) {
        ecopy(wv_said_here, here, PATH_LEN);
        wv_said_count = count;
        print("[files] here ");
        print(here);
        print(": ");
        print_dec((uint32_t)count);
        print(" items\n");
    }
}

static void wv_say_view(void)
{
    print("[files] view ");
    print(wv_view == WV_LIST ? "list" : wv_view == WV_ICONS ? "icons"
                                                            : "columns");
    print("\n");
}

static void wv_clicked(int x, int y)
{
    if (wv_menu_on) {
        wv_menu_on = 0;
        for (int i = wv_nhits - 1; i >= 0; i--) {
            const struct wv_hit *t = &wv_hits[i];
            if (t->kind == WH_MENU && x >= t->x && x < t->x + t->w &&
                y >= t->y && y < t->y + t->h) {
                wv_menu_do(t->arg);
                return;
            }
        }
        return;                        /* a click beside it closes it */
    }
    for (int i = wv_nhits - 1; i >= 0; i--) {
        const struct wv_hit *t = &wv_hits[i];
        if (x < t->x || x >= t->x + t->w || y < t->y || y >= t->y + t->h)
            continue;
        if (t->kind != WH_FIND)
            wv_finding = 0;
        switch (t->kind) {
        case WH_CRUMB: {
            char p[PATH_LEN];
            if (t->arg == 0) {
                if (!disk_of(here, p))
                    ecopy(p, is_under(here, home_dir) ? home_dir : "/",
                          PATH_LEN);
            } else {
                int n = t->arg < PATH_LEN - 1 ? t->arg : PATH_LEN - 1;
                for (int k = 0; k < n; k++)
                    p[k] = here[k];
                p[n] = '\0';
            }
            go_to(p);
            return;
        }
        case WH_VIEW:
            wv_view = t->arg;
            wv_top = 0;
            wv_say_view();
            return;
        case WH_NEW:
            ask_for(ASK_FOLDER);
            return;
        case WH_FIND:
            wv_finding = 1;
            return;
        case WH_PLACE: {
            char p[PATH_LEN];
            if (!wv_place[t->arg].path[0]) {
                say_unreadable(wv_place[t->arg].label, wv_place[t->arg].kind);
                /* nothing of anybody's is recognized on it: the one
                   thing to do with it is asked about at once */
                if (!wv_place[t->arg].kind[0])
                    open_format(wv_place[t->arg].medium);
                return;
            }
            ecopy(p, wv_place[t->arg].path, PATH_LEN);
            wv_flen = 0;
            wv_find[0] = '\0';
            go_to(p);
            return;
        }
        case WH_ITEM: {
            uint32_t now = sys_getticks();
            int r = t->arg;
            if (r == last_row && r == chosen && now - last_click < DOUBLE_TICKS) {
                last_row = -1;
                open_chosen();
                return;
            }
            chosen = r;
            last_row = r;
            last_click = now;
            note[0] = '\0';
            wv_details();
            return;
        }
        case WH_TREE_ARROW:
            set_opened(nodes[t->arg].path, !nodes[t->arg].open);
            build_tree();
            return;
        case WH_TREE: {
            char p[PATH_LEN];
            ecopy(p, nodes[t->arg].path, PATH_LEN);
            go_to(p);
            return;
        }
        case WH_OPEN:
            open_chosen();
            return;
        case WH_RENAME:
            if (in_trash)
                restore_chosen();
            else
                ask_for(ASK_RENAME);
            return;
        case WH_MAIN:
            chosen = -1;               /* a click on nothing chooses nothing */
            return;
        }
        return;
    }
}

/* Keys under Weave that the classic list does not have: Find here takes
   what is typed while it is open; Ctrl+X, C and V; Delete to the Trash.
   1 when the key was taken. */
static int wv_key(int c, int mods)
{
    if (wv_finding) {
        if (c == '\n' || c == 0x1B) {
            wv_finding = 0;
            if (c == 0x1B) {
                wv_flen = 0;
                wv_find[0] = '\0';
            }
        } else if (c == '\b') {
            if (wv_flen)
                wv_find[--wv_flen] = '\0';
        } else if (c >= 0x20 && c < 0x7F && wv_flen < NAME_LEN - 1) {
            wv_find[wv_flen++] = (char)c;
            wv_find[wv_flen] = '\0';
        } else {
            return 1;
        }
        wv_top = 0;
        wv_filter();
        print("[files] find ");
        print(wv_find);
        print(": ");
        print_dec((uint32_t)wv_nvis);
        print(" shown\n");
        return 1;
    }
    if (mods & WEV_MOD_CTRL) {
        if (c == 'x' || c == 'X')
            take(1);
        else if (c == 'c' || c == 'C')
            take(0);
        else if (c == 'v' || c == 'V')
            paste();
        else if (c == 'f' || c == 'F')
            wv_finding = 1;
        else
            return 0;
        return 1;
    }
    if (c == KEY_FIND) {
        wv_finding = 1;
        return 1;
    }
    if (c == KEY_DELETE) {
        delete_chosen();
        return 1;
    }
    if (c == 0x1B && wv_menu_on) {
        wv_menu_on = 0;
        return 1;
    }
    /* the arrows walk through what is shown, in the order it is shown */
    if (c == KEY_LEFT || c == KEY_RIGHT || c == KEY_UP || c == KEY_DOWN) {
        int pos = -1;
        for (int k = 0; k < wv_nvis; k++)
            if (wv_vis[k] == chosen)
                pos = k;
        int cell_w, step = wv_view == WV_ICONS ? wv_cols(&cell_w) : 1;
        if (c == KEY_LEFT || c == KEY_RIGHT)
            step = wv_view == WV_ICONS ? 1 : 0;
        int d = (c == KEY_LEFT || c == KEY_UP) ? -step : step;
        if (!d)
            return 1;
        int to = pos < 0 ? 0 : pos + d;
        if (to >= 0 && to < wv_nvis) {
            chosen = wv_vis[to];
            wv_details();
        }
        return 1;
    }
    return 0;
}

/* Keep the chosen one in sight */
static void wv_follow(void)
{
    int pos = -1;
    for (int k = 0; k < wv_nvis; k++)
        if (wv_vis[k] == chosen)
            pos = k;
    if (pos < 0)
        return;
    int cell_w, per = wv_view == WV_ICONS ? wv_cols(&cell_w) : 1;
    int row = pos / per, fitn = wv_rows_fit();
    if (fitn < 1)
        fitn = 1;
    if (row < wv_top)
        wv_top = row;
    if (row >= wv_top + fitn)
        wv_top = row - fitn + 1;
}

static void wv_scroll(int notches)
{
    int cell_w, per = wv_view == WV_ICONS ? wv_cols(&cell_w) : 1;
    int rows = (wv_nvis + per - 1) / per, fitn = wv_rows_fit();
    wv_top -= notches * (wv_view == WV_ICONS ? 1 : 3);
    if (wv_top > rows - fitn)
        wv_top = rows - fitn;
    if (wv_top < 0)
        wv_top = 0;
}

/* The status line along the bottom */
static void draw_status(const struct ud_look *l)
{
    int win = winid, shown = rows_shown();
    int fy = ch - FOOT_H;
    ud_fill(win, 0, fy, cw, FOOT_H, l->bg);
    ud_fill(win, 0, fy, cw, 1, l->line);
    int fb = ud_baseline(fy, FOOT_H, 11);

    if (job.on) {
        char words[160];
        job_words(words, (int)sizeof(words));
        ud_text(win, 12, fb, words, l->accent, UD_BOLD, 11);
        return;
    }

    /* Which part of the list is on the screen - a list that scrolls
       without saying so is a list that seems to have lost things. */
    if (count > shown) {
        char more[48];
        int n = 0;
        n += num(more + n, (unsigned)(top + 1));
        more[n++] = '-';
        n += num(more + n, (unsigned)(top + shown > count ? count
                                                          : top + shown));
        const char *of = ulocale_language_polish() ? " z " : " of ";
        for (int i = 0; of[i]; i++)
            more[n++] = of[i];
        n += num(more + n, (unsigned)count);
        more[n] = '\0';
        ud_text_right(win, cw - 12, fb, more, l->dim, UD_SANS, 11);
    }

    if (asking) {
        char line[NAME_LEN + 32];
        ecopy(line, ulocale_language_polish()
                        ? (asking == ASK_FOLDER ? "Nazwa folderu: "
                                                : "Nowa nazwa: ")
                        : (asking == ASK_FOLDER ? "Folder name: "
                                                : "New name: "), 32);
        int p = slen(line);
        for (int i = 0; i < alen; i++)
            line[p++] = answer[i];
        line[p++] = '_';
        line[p] = '\0';
        ud_text(win, 12, fb, line, l->accent, UD_BOLD, 11);
    } else if (note[0]) {
        ud_text_l(win, 12, fb, note, l->text, UD_SANS, 11);
    } else {
        ud_text_l(win, 12, fb, "A double click opens, Backspace goes up",
                  l->dim, UD_SANS, 11);
    }
}

static void draw_classic(void)
{
    int win = winid;
    int shown = rows_shown();
    struct ud_look l;
    ud_look(&l);

    ud_fill(win, 0, 0, cw, ch, l.bg);

    /* The heading says where we are and how much is here */
    char head[80];
    const char *said = as_said(here);
    int p = slen(said) <= 20 ? slen(said) : whole_letters(said, 20);
    ecopy(head, said, p + 1);
    head[p++] = ' ';
    head[p++] = '(';
    p += num(head + p, (unsigned)count);
    head[p++] = ')';
    head[p] = '\0';
    ud_text(win, 12, ud_baseline(0, HEAD_H, 13), head, l.text, UD_BOLD, 13);

    int by = (HEAD_H - BTN_H) / 2;
    ug_draw_button_l(win, &l, name_x(), by, NAME_W, BTN_H,
                     in_trash ? "Restore" : "Rename",
                     asking == ASK_RENAME ? l.danger : l.row,
                     asking == ASK_RENAME ? l.on_accent : l.text);
    ug_draw_button_l(win, &l, edit_x(), by, EDIT_W, BTN_H, "Open", l.accent,
                 l.on_accent);
    ug_draw_button_l(win, &l, del_x(), by, DEL_W, BTN_H,
                 in_trash ? "Delete" : "Trash",
                 ask.on ? l.danger : l.row,
                 ask.on ? l.on_accent : l.danger);
    ud_fill(win, 0, HEAD_H, cw, 1, l.line);

    /* The tools, and what is waiting to be pasted */
    int ty = HEAD_H + 1 + (TOOL_H - 1 - BTN_H) / 2;
    for (int t = 0; t < TOOLS; t++) {
        int lit = (t == TOOL_NEW &&
                   (asking == ASK_FOLDER || (in_trash && empty_asked))) ||
                  (t == TOOL_PASTE && clip[0]);
        const char *label = t == TOOL_NEW && in_trash ? "Empty Trash"
                                                       : tool_name[t];
        ug_draw_button_l(win, &l, tool_x(t), ty, tool_w[t], BTN_H, label,
                         lit ? l.accent : l.row,
                         lit ? l.on_accent : l.text);
    }
    if (clip[0]) {
        char what[NAME_LEN + 16];
        int q = 0;
        const char *pre = ulocale_language_polish()
                              ? (clip_cut ? "wycięto: " : "skopiowano: ")
                              : (clip_cut ? "cut: " : "copied: ");
        for (int i = 0; pre[i]; i++)
            what[q++] = pre[i];
        ecopy(what + q, last_part(clip), (int)sizeof(what) - q);
        int x = tool_x(TOOLS) + 6;
        char shown_as[NAME_LEN + 16];
        fit(shown_as, (int)sizeof(shown_as), what, cw - x - 12, UD_SANS, 11);
        ud_text(win, x, ud_baseline(HEAD_H + 1, TOOL_H - 1, 11), shown_as,
                l.dim, UD_SANS, 11);
    }
    ud_fill(win, 0, HEAD_H + TOOL_H, cw, 1, l.line);

    draw_tree(win, &l);

    for (int i = 0; i < shown; i++) {
        int idx = top + i;
        if (idx >= count)
            break;
        int y = ROW_Y0 + i * ROW_H;
        int picked = idx == chosen;
        if (picked)
            ud_round(win, LIST_X + 6, y, cw - LIST_X - 12, ROW_H, 6, l.accent);
        uint32_t ink = picked ? l.on_accent : l.text;
        uint32_t quiet = picked ? l.on_accent : l.dim;
        int base = ud_baseline(y, ROW_H, UD_PX);
        draw_kind(win, &l, LIST_X + 12, y, items[idx].is_dir, picked);
        int font = items[idx].is_dir ? UD_BOLD : UD_SANS;
        char cut[NAME_LEN + 4];
        fit(cut, (int)sizeof(cut), items[idx].name, cw - NAME_X - 90, font,
            UD_PX);
        ud_text(win, NAME_X, base, cut, ink, font, UD_PX);
        /* Right-aligned, like the sizes it stands in place of: two
           columns that end in different places read as two columns. */
        if (items[idx].is_dir) {
            ud_text_right(win, cw - 14, base, "folder", quiet, UD_SANS, UD_PX);
        } else {
            char sz[24];
            format_bytes(items[idx].size, sz, sizeof(sz));
            ud_text_right(win, cw - 14, base, sz, quiet, UD_SANS, UD_PX);
        }
    }

    draw_status(&l);

    /* Last, and therefore over everything: a question one can scroll
       away from is not a question. */
    ui.win = win;
    ui.w = cw;
    ui.h = ch;
    ug_modal_draw(&ui, &ask);
}

/* The foot alone, while something takes its time (job_step) */
static void draw_foot(void)
{
    struct ud_look l;
    ud_look(&l);
    ud_hold(winid, 1);
    if (wv && wv_truecol)
        wv_draw_foot();
    else
        draw_status(&l);
    ud_hold(winid, 0);
}

/* Weave's look, or the classic one */
static void draw(void)
{
    struct ud_look l;
    ud_look(&l);
    wv = l.style == UD_STYLE_WEAVE;
    if (wv)
        wv_draw(&l);
    else
        draw_classic();
}

/* --- the mouse ----------------------------------------------------- */

static void clicked(int x, int y)
{
    if (wv) {
        wv_clicked(x, y);
        return;
    }
    int body = HEAD_H + TOOL_H;
    if (y < HEAD_H) {
        if (x >= del_x())
            delete_chosen();
        else if (x >= edit_x())
            open_chosen();
        else if (x >= name_x()) {
            if (in_trash)
                restore_chosen();
            else
                ask_for(ASK_RENAME);
        }
        return;
    }
    if (y < body) {
        for (int t = 0; t < TOOLS; t++) {
            if (x < tool_x(t) || x >= tool_x(t) + tool_w[t])
                continue;
            if (t == TOOL_UP)
                go_up();
            else if (t == TOOL_NEW) {
                if (in_trash) {
                    pu_sheet(&ask, ulocale_language_polish()
                                       ? "Opróżnić Kosz na stałe?"
                                       : "Empty Trash permanently?",
                             "Everything in Trash will be removed.",
                             "Empty Trash", "Keep", 1);
                    empty_asked = 1;
                } else {
                    ask_for(ASK_FOLDER);
                }
            }
            else if (t == TOOL_CUT)
                take(1);
            else if (t == TOOL_COPY)
                take(0);
            else
                paste();
        }
        return;
    }
    if (y >= ch - FOOT_H)
        return;

    if (x < TREE_W) {
        int i = (y - TREE_Y0) / TREE_ROW_H + ttop;
        if (y < TREE_Y0 || i >= nnodes)
            return;
        /* The arrow opens and closes; the name goes there */
        int ax = 8 + nodes[i].depth * TREE_STEP;
        if (x < ax + 10) {
            set_opened(nodes[i].path, !nodes[i].open);
            build_tree();
        } else {
            char path[PATH_LEN];
            ecopy(path, nodes[i].path, PATH_LEN);   /* the tree is rebuilt */
            go_to(path);
        }
        return;
    }

    if (y >= ROW_Y0) {
        int r = (y - ROW_Y0) / ROW_H + top;
        if (r < 0 || r >= count)
            return;
        uint32_t now = sys_getticks();
        if (r == last_row && r == chosen && now - last_click < DOUBLE_TICKS) {
            last_row = -1;
            open_chosen();
            return;
        }
        chosen = r;
        last_row = r;
        last_click = now;
        note[0] = '\0';
    }
}

void _start(int argc, char **argv)
{
    /* Under Weave the window is the design's: a toolbar, the places, the
       files and the chosen one beside them need the room */
    const char *title = ulocale_language_polish() ? "Pliki" : "Files";
    struct ud_look l0;
    ud_look(&l0);
    wv = l0.style == UD_STYLE_WEAVE;
    int win = -1;
    if (wv) {
        static const int sz[2][2] = { { WV_W, WV_H }, { WV_W1, WV_H1 } };
        for (int i = 0; i < 2 && win < 0; i++) {
            win = (int)win_create(sz[i][0], sz[i][1], title);
            cw = sz[i][0];
            ch = sz[i][1];
        }
    }
    if (win < 0) {
        win = (int)win_create(W0, H0, title);
        cw = W0;
        ch = H0;
    }
    if (win < 0)
        sys_exit(1);
    winid = win;

    where_am_i();
    char initial[PATH_LEN];
    ecopy(initial, here, sizeof(initial));
    if (!path_is_home(initial, home_dir)) {
        for (int i = 1; i < argc; i++)
            if (path_is_home(argv[i], home_dir))
                break;
    }
    int arg = 1;
    if (argc > 3 && same(argv[1], "--home")) {
        path_is_home(argv[2], home_dir);
        arg = 3;
    }
    if (home_dir[0]) {
        join(trash_dir, home_dir, ".Trash");
        join(trash_index, trash_dir, ".index");
        join(trash_paths, trash_dir, ".paths");
        if (sys_chdir(trash_dir) < 0) {
            if (sys_mkdir(trash_dir) < 0 && sys_chdir(trash_dir) < 0)
                ecopy(note, "Trash is unavailable", sizeof(note));
        }
        sys_chdir(initial);
    }
    int desktop_action = 0;
    int open_index = -1;
    const char *startup_dir = (const char *)0;
    if (arg + 1 < argc && same(argv[arg], "--new-folder")) {
        desktop_action = 1;
        startup_dir = argv[arg + 1];
    } else if (arg + 1 < argc && same(argv[arg], "--new-file")) {
        desktop_action = 2;
        startup_dir = argv[arg + 1];
    } else if (arg + 2 < argc && same(argv[arg], "--open-index")) {
        unsigned value = 0;
        int digits = 0, valid = 1;
        for (int i = 0; argv[arg + 1][i]; i++) {
            char c = argv[arg + 1][i];
            if (c < '0' || c > '9' ||
                value > (0x7FFFFFFFu - (unsigned)(c - '0')) / 10u) {
                valid = 0;
                break;
            }
            value = value * 10u + (unsigned)(c - '0');
            digits++;
        }
        if (valid && digits)
            open_index = (int)value;
        startup_dir = argv[arg + 2];
    } else if (arg < argc && argv[arg][0] != '-') {
        startup_dir = argv[arg];
    }
    if (startup_dir && sys_chdir(startup_dir) < 0)
        ecopy(note, "cannot open the requested folder", sizeof(note));
    where_am_i();
    open_the_way();
    read_vols(0);
    reread();
    if (wv) {
        wv_places();
        print("[files] weave ");
        print_dec((uint32_t)cw);
        print(" ");
        print_dec((uint32_t)ch);
        print("\n");
    }
    if (desktop_action == 1) {
        char name[NAME_LEN];
        if (free_name(name, "New Folder"))
            make_folder(name);
        else
            ecopy(note, "cannot choose a new folder name", sizeof(note));
    } else if (desktop_action == 2)
        make_desktop_file();
    else if (open_index >= 0) {
        struct dirent64 item;
        /* the desktop's own number for it (kernel/desktop.c) */
        if (sys_readdir(open_index, &item) == 0 && pick(item.name) >= 0)
            open_chosen();
        else
            ecopy(note, "that desktop item is no longer there", sizeof(note));
    }
    draw();

    int language = ulocale_language_polish();
    int ticks = 0;
    int look_at = 5;
    static char said_note[sizeof(note)];
    for (;;) {
        struct win_event ev;
        int again = 0;
        int current_language = ulocale_language_polish();
        if (current_language != language) {
            language = current_language;
            where_am_i();
            again = 1;
        }
        while (win_poll(win, &ev) == 1) {
            if (ask.on) {
                /* While the question is up it takes everything: that is
                   what makes it a question rather than a suggestion. */
                ui.win = win;
                ui.w = cw;
                ui.h = ch;
                int what = ug_modal_event(&ui, &ask, &ev);
                if (what == UG_CLOSED)
                    sys_exit(0);
                if (what == UG_PRESSED) {
                    if (empty_asked) {
                        empty_asked = 0;
                        empty_trash();
                    } else {
                        delete_answered();
                    }
                }
                again = 1;
                continue;
            }
            if (ev.type == WEV_CLOSE)
                sys_exit(0);
            if (ev.type == WEV_SIZE) {
                cw = ev.x;
                ch = ev.y;
            } else if (wv && ev.type == WEV_ALTCLICK) {
                wv_open_menu(ev.x, ev.y);
            } else if (ev.type == WEV_ALTCLICK) {
                /* on a stick's own line in the tree */
                int i = (ev.y - TREE_Y0) / TREE_ROW_H + ttop;
                int on = ev.x < TREE_W && ev.y >= TREE_Y0 &&
                                 ev.y < ch - FOOT_H && i < nnodes
                             ? vol_at(nodes[i].path) : -1;
                if (on >= 0 && same(nodes[i].path, vols[on].path) &&
                    vols[on].medium)
                    open_format(vols[on].medium);
            } else if (wv && ev.type == WEV_SCROLL &&
                       ev.x >= wv_main_x() && ev.x < wv_main_x() + wv_main_w() &&
                       !(wv_view == WV_COLUMNS && ev.x < wv_list_x())) {
                wv_scroll(ev.val);
            } else if (ev.type == WEV_SCROLL && ev.x < (wv ? wv_list_x() : TREE_W)) {
                /* The pointer says which of the two is meant */
                int shown = tree_shown();
                ttop -= ev.val * 3;
                if (ttop > nnodes - shown)
                    ttop = nnodes - shown;
                if (ttop < 0)
                    ttop = 0;
            } else if (ev.type == WEV_SCROLL) {
                /* Three rows a notch, and the choice is left where it
                   was: scrolling a list is looking at it, not moving
                   through it. */
                int shown = rows_shown();
                top -= ev.val * 3;
                if (top > count - shown)
                    top = count - shown;
                if (top < 0)
                    top = 0;
            } else if (ev.type == WEV_KEY) {
                char c = (char)ev.val;
                int shown = rows_shown();
                if (wv && !asking && wv_key((unsigned char)c, ev.x)) {
                    wv_follow();
                    again = 1;
                    continue;
                }
                if (asking) {
                    if (c == '\n') {
                        int what = asking;
                        asking = 0;
                        answer[alen] = '\0';
                        if (!alen)
                            ecopy(note, what == ASK_FOLDER ? "no folder made"
                                                           : "the name is unchanged",
                                  sizeof(note));
                        else if (what == ASK_FOLDER)
                            make_folder(answer);
                        else
                            rename_to(answer);
                        alen = 0;
                    } else if (c == '\b') {
                        if (alen)
                            alen--;
                        else
                            asking = 0;      /* nothing typed = never mind */
                    } else if (c >= 0x20 && c < 0x7F && c != '/' &&
                               alen < NAME_LEN - 1) {
                        answer[alen++] = c;
                    }
                    again = 1;
                    continue;
                }
                if (c == KEY_PGDN && top + shown < count)
                    top += shown;
                else if (c == KEY_PGUP)
                    top = top > shown ? top - shown : 0;
                else if (c == KEY_DOWN && chosen + 1 < count)
                    chosen++;
                else if (c == KEY_UP && chosen > 0)
                    chosen--;
                else if (c == '\n')
                    open_chosen();
                else if (c == '\b')
                    go_up();
                else if (c == KEY_DELETE)
                    delete_chosen();
                if (chosen >= 0) {          /* keep the choice in sight */
                    if (chosen < top)
                        top = chosen;
                    if (chosen >= top + shown)
                        top = chosen - shown + 1;
                }
                if (wv)
                    wv_follow();
            } else if (ev.type == WEV_CLICK) {
                /* A click, and only a click. The compositor also sends
                   the press and the release that make one up - acting
                   on those as well means one click on "Open"
                   starting the editor twice, which is exactly what it
                   did. */
                clicked(ev.x, ev.y);
            }
            again = 1;
        }

        /* The disk is not ours alone - a terminal in the next window
           can write a file while this one is open - and a stick comes
           and goes. Twice a second is often enough to notice and rare
           enough to cost nothing; a folder so large, or a card so slow,
           that looking takes long is looked at less often. */
        if (++ticks >= look_at && !asking) {
            /* While a name is being typed the list stands still: a
               refresh under a question would rub out the question. */
            ticks = 0;
            int was = count, was_tree = nnodes;
            uint32_t began = sys_getticks();
            if (read_vols(1))
                again = 1;
            reread();
            look_at = 5 + (int)(sys_getticks() - began);
            if (was != count || was_tree != nnodes)
                again = 1;
        }
        /* what happened, said once, for the tests */
        if (wv && !same(said_note, note)) {
            ecopy(said_note, note, (int)sizeof(said_note));
            if (note[0]) {
                print("[files] ");
                print(note);
                print("\n");
            }
        }
        if (again)
            draw();
        sys_sleep(100);
    }
}
