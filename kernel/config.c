/* System settings - what the machine remembers about itself
 *
 * A setting is a line in a text file on the disk: name=value. That is
 * the whole format, and it is plain text on purpose - it can be read
 * with 'cat' and changed with 'write', and when something goes wrong
 * it is obvious what.
 *
 * The set of names is fixed and lives in one table below, together
 * with the default and a line of description. A name that has no place
 * in the system reading it is not a setting - so adding one here is a
 * promise that somewhere there is code that asks for it.
 *
 * The file is read once, at boot, right after the file system comes
 * up. A machine with no disk gets the defaults and works exactly as it
 * did before there were any settings at all.
 */

#include "include/config.h"
#include "include/fs.h"
#include "include/kbdmap.h"
#include "include/locale.h"
#include "include/net.h"
#include "include/string.h"
#include "include/user.h"
#include "../kernel64/task64.h"

/* Twenty-odd settings with a path and an address among them come near
   five hundred bytes, and what does not fit is cut off at the end -
   the last settings would be lost on the next start without a word */
#define CONFIG_MAX_FILE 1024

struct setting {
    const char *name;
    const char *fallback;
    const char *help;
    /* Hidden values can be read internally, but are not listed or
       serialized as public machine settings. */
    int hidden;
    char value[CONFIG_VAL_MAX];
};

/* Every one of these is read somewhere. In order: the shell prompt,
   the network, the console and the desktop. */
static struct setting settings[] = {
    { "name",  "thread",   "the machine's name - it shows in the prompt", 0, { 0 } },
    { "dns",    "0.0.0.0",  "name server; 0.0.0.0 = the one from DHCP",  0, { 0 } },
    { "color",  "11",       "the shell prompt's colour, 0-15",         0, { 0 } },
    { "background",    "0",        "desktop background: 0 aurora, 1 navy,\n"
                            "2 violet, 3 green, 4 brown, 5 grey, 6 sea", 0, { 0 } },
    { "wallpaper", "",         "the wallpaper file (empty = the background);\n"
                            "the 'mkwall' program makes one", 0, { 0 } },
    { "theme",  "dark",     "the desktop's colours: dark, light, or sun\n"
                            "(light by day, dark after dark)", 0, { 0 } },
    { "thread", "indigo",   "the Weave style's thread colour: indigo, woad,\n"
                            "weld, saffron, madder or cochineal", 0, { 0 } },
    { "layout", "weave",    "the desktop's style: weave (ThreadOS's own:\n"
                            "cloth and a thread), mac (a bar and a dock)\n"
                            "or windows (a taskbar with Start)", 0, { 0 } },
    { "dockpos", "bottom",  "where the dock stands: bottom, left or right",
                                                                    0, { 0 } },
    { "dockmag", "0",       "the dock's tiles grow under the pointer:\n"
                            "0 no, 1 yes",                          0, { 0 } },
    { "dockhide", "0",      "the dock hides until the pointer reaches its\n"
                            "edge: 0 no (it stays), 1 yes",         0, { 0 } },
    { "barhide", "0",       "the bar at the top hides when not used:\n"
                            "0 no (it stays), 1 yes",               0, { 0 } },
    { "dock",   "1",        "the size of the dock: 0 small, 1 medium,\n"
                            "2 large", 0, { 0 } },
    { "volume", "80",     "volume, 0-100 (0 = silence)",        0, { 0 } },
    { "brightness", "",     "how bright a laptop's screen is, 0-100\n"
                            "(empty: as the firmware leaves it)",   0, { 0 } },
    { "scale",  "0",        "the desktop's scale: 0 lets the panel decide,\n"
                            "100-400 per cent (or 1-4 times)", 0, { 0 } },
    { "resolution", "native", "the screen's mode: native (the panel's own)\n"
                            "or one like 1280x800", 0, { 0 } },
    { "search", "https://duckduckgo.com/html/?q=",
                            "where the browser sends words typed as an\n"
                            "address: they go after this", 0, { 0 } },
    { "motion", "1",        "windows opening and minimising: 0 still,\n"
                            "1 quick, 2-10 that many times slower", 0, { 0 } },
    { "hidden", "0",        "the file manager shows system files: 0 no,\n"
                            "1 yes", 0, { 0 } },
    { "datefmt", "dmy",     "date order: dmy, mdy or iso",          0, { 0 } },
    { "timefmt", "24h",     "clock: 24h or 12h",                   0, { 0 } },
    { "numfmt",  "dot",     "decimal mark: dot or comma",           0, { 0 } },
    { "language", "en",     "system language: en or pl",            0, { 0 } },
    { "keyboard", "pl",     "the keyboard: pl (Right Alt makes the Polish\n"
                            "letters) or us (Right Alt is only Alt)", 0, { 0 } },
    { "screenoff", "600",   "the screen goes dark after this many seconds\n"
                            "with nothing touched (0 = never)",     0, { 0 } },
    { "screendim", "1",     "dim the screen for a while before it goes\n"
                            "dark: 0 no, 1 yes",                    0, { 0 } },
    { "lockoff", "0",       "ask for the password when the screen comes\n"
                            "back from dark: 0 no, 1 yes",          0, { 0 } },
    { "lockafter", "",      "lock the screen this many seconds after it\n"
                            "goes dark, or 'never' (empty: as lockoff)",
                                                                    0, { 0 } },
    { "lidsleep", "1",      "a laptop goes to sleep when its lid closes:\n"
                            "0 no, 1 yes",                          0, { 0 } },
    { "pointer", "100",     "pointer speed, per cent of the hand's\n"
                            "movement: 25-400",                     0, { 0 } },
    { "natural", "0",       "scrolling: 0 the wheel moves the view,\n"
                            "1 it moves the content (natural)",     0, { 0 } },
    /* Legacy bootstrap data for migrating the first admin account.
       Hidden values are not written back to the public settings file. */
    { "password",  "14605732860167589771",
                            "the admin password (a number computed from it)",
                            1, { 0 } },
};

#define NSETTINGS ((int)(sizeof(settings) / sizeof(settings[0])))

static struct setting *find(const char *key)
{
    for (int i = 0; i < NSETTINGS; i++)
        if (!strcmp(settings[i].name, key))
            return &settings[i];
    return (struct setting *)0;
}

/* A value copied with a bound: what does not fit is not truncated but
   refused. A setting cut in half is worse than one that was never
   changed - the first looks like it worked. */
static int put_value(struct setting *s, const char *value, uint32_t len)
{
    if (len >= CONFIG_VAL_MAX)
        return -1;
    for (uint32_t i = 0; i < len; i++)
        s->value[i] = value[i];
    s->value[len] = 0;
    return 0;
}

static int language_value(const char *value, uint32_t len)
{
    return (len == 2 && value[0] == 'e' && value[1] == 'n') ||
           (len == 2 && value[0] == 'p' && value[1] == 'l');
}

const char *config_get(const char *key)
{
    struct setting *s = find(key);
    if (!s)
        return (const char *)0;
    return s->value[0] ? s->value : s->fallback;
}

/* "10.0.2.3" -> 0x0A000203, and an ordinary decimal for everything
   else. Anything that is not a number gives the fallback: a setting
   the disk cannot make sense of is a setting that was not set. */
uint32_t config_get_num(const char *key, uint32_t fallback)
{
    const char *v = config_get(key);
    if (!v || !*v)
        return fallback;

    uint32_t parts[4] = { 0, 0, 0, 0 };
    int n = 0, digits = 0;
    for (const char *p = v; ; p++) {
        if (*p >= '0' && *p <= '9') {
            if (parts[n] > 429496729u)     /* it will not fit anyway */
                return fallback;
            parts[n] = parts[n] * 10 + (uint32_t)(*p - '0');
            digits++;
        } else if (*p == '.' && n < 3 && digits) {
            n++;
            digits = 0;
        } else if (*p == 0) {
            break;
        } else {
            return fallback;
        }
    }
    if (!digits)
        return fallback;

    if (n == 3) {                          /* four parts - an address */
        for (int i = 0; i < 4; i++)
            if (parts[i] > 255)
                return fallback;
        return (parts[0] << 24) | (parts[1] << 16) | (parts[2] << 8) | parts[3];
    }
    if (n)                                 /* two or three parts is neither */
        return fallback;
    return parts[0];
}

/* Walking the settings passes over the hidden ones, so that whoever
   lists them - the shell, the window on the desktop - sees exactly
   what a person can set. */
static struct setting *visible(int i)
{
    for (int k = 0; k < NSETTINGS; k++) {
        if (settings[k].hidden)
            continue;
        if (i-- == 0)
            return &settings[k];
    }
    return (struct setting *)0;
}

int config_count(void)
{
    int n = 0;
    for (int i = 0; i < NSETTINGS; i++)
        if (!settings[i].hidden)
            n++;
    return n;
}

const char *config_name(int i)
{
    struct setting *s = visible(i);
    return s ? s->name : (const char *)0;
}

const char *config_value(int i)
{
    struct setting *s = visible(i);
    if (!s)
        return (const char *)0;
    return s->value[0] ? s->value : s->fallback;
}

const char *config_help(int i)
{
    struct setting *s = visible(i);
    return s ? s->help : (const char *)0;
}

int config_is_hidden(const char *key)
{
    struct setting *s = find(key);
    return s ? s->hidden : 0;
}

/* The keyboard as set: anything but 'us' keeps the Polish letters on
   Right Alt, as every keyboard here had them before there was a choice */
static void keyboard_apply(void)
{
    const char *k = config_get("keyboard");
    kbdmap_set_polish(!(k && !strcmp(k, "us")));
}

/* --- the file ------------------------------------------------------- */

void config_load(void)
{
    locale_set_language(config_get("language"));
    if (!fs_ready())
        return;

    char buf[CONFIG_MAX_FILE];
    int n = fs_read(CONFIG_FILE, buf, sizeof(buf) - 1);
    if (n <= 0)
        return;
    buf[n] = 0;

    /* Line by line, and everything that is not 'name=value' is passed
       over in silence. The file comes from a disk, so it may hold
       anything at all - including something that was never written by
       us. */
    int i = 0;
    while (i < n) {
        int start = i;
        while (i < n && buf[i] != '\n')
            i++;
        int end = i;
        if (i < n)
            i++;                            /* step over the newline */

        int eq = -1;
        for (int k = start; k < end; k++)
            if (buf[k] == '=') {
                eq = k;
                break;
            }
        if (eq < 0 || eq == start)
            continue;                       /* no name, or no '=' at all */

        char key[CONFIG_VAL_MAX];
        int klen = eq - start;
        if (klen >= CONFIG_VAL_MAX)
            continue;
        for (int k = 0; k < klen; k++)
            key[k] = buf[start + k];
        key[klen] = 0;

        struct setting *s = find(key);
        if (!s)
            continue;                       /* a name nobody reads */
        if (!strcmp(key, "language") &&
            !language_value(buf + eq + 1, (uint32_t)(end - eq - 1)))
            continue;
        put_value(s, buf + eq + 1, (uint32_t)(end - eq - 1));
    }
    locale_set_language(config_get("language"));
    keyboard_apply();
    net_prefer_dns(config_get_num("dns", 0));
}

static uint32_t append(char *dst, uint32_t at, const char *src)
{
    while (*src && at < CONFIG_MAX_FILE - 1)
        dst[at++] = *src++;
    return at;
}

int config_set_session(const char *key, const char *value)
{
    struct setting *s = find(key);
    if (!s)
        return -1;

    uint32_t len = 0;
    while (value[len])
        len++;
    if (!strcmp(key, "language") && !language_value(value, len))
        return -1;
    if (put_value(s, value, len) < 0)
        return -1;
    if (!strcmp(key, "language"))
        locale_set_language(s->value);
    if (!strcmp(key, "keyboard"))
        keyboard_apply();
    /* The network was told when the file was read; told again here,
       a new server is in force at once, as a new name in the prompt is */
    if (!strcmp(key, "dns"))
        net_prefer_dns(config_get_num("dns", 0));
    return 0;
}

int config_set(const char *key, const char *value)
{
    if (config_set_session(key, value) < 0)
        return -1;
    if (!fs_ready())
        return -1;                          /* changed here, but not remembered */

    char out[CONFIG_MAX_FILE];
    uint32_t at = 0;
    for (int i = 0; i < NSETTINGS; i++) {
        if (settings[i].hidden)
            continue;
        at = append(out, at, settings[i].name);
        if (at < CONFIG_MAX_FILE - 1)
            out[at++] = '=';
        at = append(out, at, settings[i].value[0] ? settings[i].value
                                                  : settings[i].fallback);
        if (at < CONFIG_MAX_FILE - 1)
            out[at++] = '\n';
    }
    /* fs_write says 0 for success, not the number of bytes */
    return fs_write(CONFIG_FILE, out, at) == 0 ? 0 : -1;
}

/* The file is the administrator's to write, whoever its owner is: a knob
   turned by anybody else was in force and never kept */
int config_set_system(const char *key, const char *value)
{
    int level = task64_level(), uid = task64_uid();
    task64_set_uid(0);
    task64_set_level(USER_ADMIN);
    int rc = config_set(key, value);
    task64_set_level(level);
    task64_set_uid(uid);
    return rc;
}
