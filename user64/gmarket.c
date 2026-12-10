/* gmarket: Market - the apps made for ThreadOS, got and kept up to date
 *
 * docs/weave/canvas/Market.dc.html and MarketApp.dc.html: the sections
 * down the left, with what needs updating and what is installed
 * counted; the app of the week; the apps as cards, each with its
 * licence and a button that says what a click does - Get, Update or
 * Open; and an app's own page, which says what it may use and what it
 * is made of before anybody gets it.
 *
 * What there is comes from market.txt (user/umarket.h, made by
 * scripts/mkmarket.py), signed by the key that signs ThreadOS: a
 * catalogue that is not is not shown at all. It names each package
 * with its size and SHA-256, so a package is taken only when it is the
 * bytes the signed catalogue promised - and then only when it is
 * signed itself, and is the app and the version the catalogue said
 * (user/utapp.h). The kernel puts it on the system
 * (SYS64_PACKAGE_INSTALL) for an administrator only: anybody else is
 * asked for the administrator's password, as the installer asks.
 *
 * The catalogue is read from the address on the command line, else the
 * one in /market.url, else ThreadOS's releases. The first app got puts
 * "daily 03:00 gmarket --check" in ~/.schedule (user/usched.h): started
 * so, Market opens no window and says in a notification what there is
 * to update.
 *
 * What it does is said on the serial port, for scripts/tests/t_market.py:
 *
 *   [market] drawn W H
 *   [market] catalogue N apps from URL, signed
 *   [market] catalogue refused: WHY
 *   [market] updates N installed M
 *   [market] page ID
 *   [market] got ID: N bytes
 *   [market] refused ID: WHY
 *   [market] ID needs the administrator
 *   [market] installed ID VERSION: now | from the next start
 *   [market] not installed ID: WHY
 *   [market] open ID as EXEC
 *   [market] each day: daily 03:00 gmarket --check
 *   [market] check: N updates
 *
 * Built against musl.
 */

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include "ugui.h"
#include "ulocale.h"
#include "uhttp.h"
#include "ucert.h"
#include "utapp.h"
#include "umarket.h"
#include "usched.h"

/* --- where things are (scripts/tests/t_market.py reads these) -------- */

#define W1 1280               /* the window's content, the first that fits */
#define H1 720
#define W2 1100
#define H2 640
#define W3 900
#define H3 560

#define SIDE_W 230            /* the sections */
#define SIDE_PAD 10
#define SIDE_TOP 16
#define FIND_H 36
#define FIND_GAP 10
#define FIND_PX 13
#define NAV_H 34
#define NAV_GAP 2
#define NAV_PX 13
#define NAV_DOT 8
#define NAV_TEXT_X 28         /* from the item's left: the dot, then this */
#define COUNT_PX 11
#define UPDATES_GAP 10        /* Updates stands a little apart */

#define MAIN_X 28             /* the main part's margins */
#define MAIN_Y 22
#define BLOCK_GAP 22
#define HERO_H 230
#define HERO_R 18
#define HERO_PAD_X 34
#define HERO_PAD_Y 30
#define HERO_TEXT_W 440
#define KICKER_PX 11
#define HERO_NAME_PX 36
#define HERO_ABOUT_PX 14
#define HERO_LINE 21
#define HERO_BTN_H 36
#define HERO_BTN_PX 14
#define H2_PX 19
#define H2_H 24
#define H2_GAP 12
#define SEE_PX 13
#define GRID_GAP 12
#define GRID_COLS 3
#define CARD_H 88
#define CARD_PAD 14
#define CARD_R 14
#define TILE 54
#define TILE_R 15
#define GLYPH_PX 21
#define CARD_NAME_PX 15
#define CARD_WHAT_PX 12
#define PILL_PX 11
#define PILL_H 18
#define CBTN_H 30
#define CBTN_PX 13
#define NOTE_PX 13
#define NOTE_LINE 20
#define DISCOVER_N 6          /* the cards Discover shows before "See all" */

#define PAGE_X 40             /* an app's page */
#define PAGE_Y 22
#define BACK_H 24
#define BACK_PX 13
#define ASIDE_W 380
#define ASIDE_GAP 36
#define BIG_TILE 104
#define BIG_TILE_R 28
#define BIG_GLYPH_PX 46
#define TITLE_PX 36
#define SUMMARY_PX 15
#define META_PX 13
#define GET_H 44
#define GET_PX 15
#define PRICE_PX 12
#define SECT_PX 17
#define BODY_PX 14
#define BODY_LINE 23
#define BODY_W 720
#define LIST_LINE 24
#define BOX_PAD 18
#define BOX_R 16
#define BOX_HEAD_PX 12
#define USE_ROW 29
#define USE_PX 14
#define USE_NOTE_PX 12
#define FACT_PX 13
#define FACT_LINE 18

#define PASS_W 400            /* the administrator's password */
#define PASS_H 216

#define DEFAULT_URL \
    "https://github.com/DaniuPl/ThreadOS/releases/latest/download/"
#define CHECK_TASK "daily 03:00 gmarket --check"

/* --- what there is -------------------------------------------------- */

static struct mk_catalogue cat;
static int ncat;              /* the catalogue's apps; after them in
                                 cat.app, the ones installed that it does
                                 not have */
static int napps;
static uint32_t have[MK_APPS];      /* the version installed, 0 none */
static char exec_of[MK_APPS][16];
static uint8_t next_start[MK_APPS]; /* installed, taken from the next start */
static int key_from;                /* SIGNKEY_*: whose key signed it */
static char base[256];              /* where market.txt is, ending in '/' */
static char home[256];

enum { ST_ASKING, ST_READY, ST_FAILED };
static int state = ST_ASKING;
static char failed_head[96], failed_why[480];

/* --- what is shown -------------------------------------------------- */

enum { V_DISCOVER, V_GAMES, V_WORK, V_PICTURES, V_DEVELOPERS, V_UPDATES,
       V_INSTALLED, V_ALL, V_FOUND };
#define NAV_N 7
static int view = V_DISCOVER, page = -1, scroll, content_h;
static char query[48];
static int qlen;
static int busy = -1, busy_pct;     /* the app being got, how far */
static char toast_name[40], toast_text[160];
static time_t toast_until;
static int asking = -1;             /* the app the password is for */
static char pass[USER_PASSWORD_MAX + 1];
static int plen, pass_wrong, we_authed;
static uint8_t *held;               /* the package the password is for */
static uint32_t held_len;

static int win = -1, cw, ch, polish;
static struct ud_look L;

static struct {
    uint32_t bg, side, line, text, soft, dim, faint, card, field, foot;
    uint32_t pill, note, dash, accent, saffron, weld, madder, toast,
             toast_ink;
} K;

enum { H_NAV, H_FIND, H_CARD, H_BTN, H_SEEALL, H_BACK, H_SOURCE, H_RETRY,
       H_PASS_OK, H_PASS_NO };
struct hit { int x, y, w, h, kind, arg; };
#define HITS_MAX 200
static struct hit hits[HITS_MAX];
static int nhits;

static const char *lang(const char *english, const char *polish_text)
{
    return polish ? polish_text : english;
}

static void say(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    printf("[market] ");
    vprintf(fmt, ap);
    printf("\n");
    fflush(stdout);
    va_end(ap);
}

static void hit(int x, int y, int w, int h, int kind, int arg)
{
    /* the part of it that can be seen: what scrolled away is not there */
    if (y < 0) {
        h += y;
        y = 0;
    }
    if (y + h > ch)
        h = ch - y;
    if (h <= 0 || w <= 0 || nhits >= HITS_MAX)
        return;
    hits[nhits++] = (struct hit){ x, y, w, h, kind, arg };
}

/* a + (b - a) * per / 1000, channel by channel */
static uint32_t mix(uint32_t a, uint32_t b, int per)
{
    uint32_t out = 0;
    for (int sh = 0; sh < 24; sh += 8) {
        int x = (int)((a >> sh) & 0xFF), y = (int)((b >> sh) & 0xFF);
        out |= (uint32_t)(x + (y - x) * per / 1000) << sh;
    }
    return out;
}

static void inks(void)
{
    int dark = L.dark;
    K.bg = dark ? 0x1A1C23 : 0xFAF8F4;
    K.side = dark ? 0x16181E : 0xF6F3EC;
    K.line = dark ? 0x2E323D : 0xE3DDD1;
    K.text = dark ? L.text : 0x1D1C1A;
    K.soft = dark ? 0xC9CDD8 : 0x4A4740;
    K.dim = dark ? 0x9AA0AE : 0x6B675F;
    K.faint = dark ? 0x7D8392 : 0x8A857B;
    K.card = dark ? 0x202229 : 0xFCFBF8;
    K.field = dark ? 0x202229 : 0xFFFFFF;
    K.foot = dark ? 0x3A3F4C : 0xCFC8BA;
    K.pill = dark ? 0x2A2D36 : 0xEFEBE3;
    K.note = dark ? 0x17191F : 0xF1EDE5;
    K.dash = dark ? 0x3A3F4C : 0xCFC8BA;
    K.accent = L.style == UD_STYLE_WEAVE || L.accent ? L.accent : 0x3F5EE8;
    K.saffron = dark ? L.dye[UD_SAFFRON] : 0xB86E00;
    K.weld = dark ? L.dye[UD_WELD] : 0x1E8A4C;
    K.madder = dark ? L.dye[UD_MADDER] : 0xC9302C;
    K.toast = dark ? 0xE9EAEE : 0x2A2D36;
    K.toast_ink = dark ? 0x16181E : 0xFFFFFF;
    if (dark && !K.saffron)
        K.saffron = 0xE0A33A;
    if (dark && !K.weld)
        K.weld = 0x46C27A;
    if (dark && !K.madder)
        K.madder = 0xFF8A8D;
}

static const char *app_name(int k)
{
    const struct mk_app *a = &cat.app[k];
    return polish && a->name_pl[0] ? a->name_pl : a->name;
}

static const char *app_what(int k)
{
    const struct mk_app *a = &cat.app[k];
    if (k >= ncat)
        return lang("Not from the Market", "Spoza Marketu");
    return polish && a->what_pl[0] ? a->what_pl : a->what;
}

static int find_app(const char *id)
{
    for (int k = 0; k < napps; k++)
        if (!strcmp(cat.app[k].id, id))
            return k;
    return -1;
}

static int needs_update(int k)
{
    return k < ncat && have[k] && !next_start[k] &&
           cat.app[k].version > have[k];
}

enum { B_GET, B_UPDATE, B_OPEN, B_NEXT, B_BUSY };

static int button_of(int k)
{
    if (busy == k)
        return B_BUSY;
    if (next_start[k])
        return B_NEXT;
    if (needs_update(k))
        return B_UPDATE;
    if (have[k])
        return B_OPEN;
    return B_GET;
}

static void button_words(int k, char *out, size_t cap, int hero)
{
    switch (button_of(k)) {
    case B_BUSY:
        snprintf(out, cap, "%d%%", busy_pct);
        break;
    case B_NEXT:
        snprintf(out, cap, "%s", lang("Next start", "Po restarcie"));
        break;
    case B_UPDATE:
        snprintf(out, cap, "%s", lang("Update", "Aktualizuj"));
        break;
    case B_OPEN:
        snprintf(out, cap, "%s", lang("Open", "Otw\xC3\xB3rz"));
        break;
    default:
        snprintf(out, cap, "%s", hero ? lang("Get \xC2\xB7 free",
                                             "Pobierz \xC2\xB7 za darmo")
                                      : lang("Get", "Pobierz"));
    }
}

static void size_words(uint32_t bytes, char *out, size_t cap)
{
    if (bytes >= 1024 * 1024)
        snprintf(out, cap, "%u.%u MB", bytes / (1024 * 1024),
                 bytes % (1024 * 1024) * 10 / (1024 * 1024));
    else
        snprintf(out, cap, "%u KB", (bytes + 1023) / 1024);
}

/* --- what is installed ---------------------------------------------- */

static int count_updates(void)
{
    int n = 0;
    for (int k = 0; k < ncat; k++)
        n += needs_update(k);
    return n;
}

static int count_installed(void)
{
    int n = 0;
    for (int k = 0; k < napps; k++)
        n += have[k] || next_start[k];
    return n;
}

/* The packages the system runs (sys_package): the catalogue's apps get
   their versions, and one it does not have is shown as itself */
static void read_installed(void)
{
    static const uint32_t dyes[] = {
        0x4A6BE0, 0x1FA3A3, 0xB23D8C, 0xC77F0A, 0x2F9A5C, 0x6A4FD6
    };
    napps = ncat;
    memset(have, 0, sizeof(have));
    memset(exec_of, 0, sizeof(exec_of));
    for (int k = ncat; k < MK_APPS; k++)
        next_start[k] = 0;
    struct tapp_info ti;
    for (int i = 0; i < 256 && sys_package(i, &ti) == 0; i++) {
        ti.id[15] = ti.name[31] = ti.name_pl[31] = ti.exec[15] = 0;
        int k = find_app(ti.id);
        if (k < 0) {
            if (napps >= MK_APPS || !ti.id[0])
                continue;
            k = napps++;
            struct mk_app *a = &cat.app[k];
            memset(a, 0, sizeof(*a));
            snprintf(a->id, sizeof(a->id), "%s", ti.id);
            snprintf(a->name, sizeof(a->name), "%s",
                     ti.name[0] ? ti.name : ti.id);
            snprintf(a->name_pl, sizeof(a->name_pl), "%s", ti.name_pl);
            a->version = ti.version;
            a->size = ti.size;
            a->dye = dyes[(uint8_t)a->name[0] % 6];
            mk_copy(a->glyph, sizeof(a->glyph), a->name, 1);
        }
        if (ti.version >= have[k]) {
            have[k] = ti.version ? ti.version : 1;
            snprintf(exec_of[k], sizeof(exec_of[k]), "%s", ti.exec);
        }
        /* the version the next start would have taken is running */
        if (next_start[k] && k < ncat && have[k] >= cat.app[k].version)
            next_start[k] = 0;
    }
}

/* --- the network ---------------------------------------------------- */

static void draw(void);
static void events_while_busy(void);

struct sink {
    uint8_t *buf;
    uint32_t cap, len;
    int overflow;
    uint32_t want;            /* the size promised, for the progress */
    uint32_t shown;           /* ticks when it was last drawn */
};

static void to_buffer(const char *data, uint32_t len, void *arg)
{
    struct sink *s = arg;
    if (s->len + len > s->cap) {
        s->overflow = 1;
        return;
    }
    memcpy(s->buf + s->len, data, len);
    s->len += len;
    if (s->want && win >= 0) {
        uint32_t now = sys_getticks();
        if (now - s->shown >= 15) {
            s->shown = now;
            busy_pct = (int)((uint64_t)s->len * 100 / s->want);
            events_while_busy();
            draw();
        }
    }
}

/* One file, following redirects (GitHub sends each download on to
   where it really lies). 1 = the whole body is in the sink; else 'why'
   says what went wrong. */
static int fetch(const char *url, struct sink *s, char *why, size_t cap)
{
    static char host[128], path[2048];
    uint32_t port;
    int tls;
    if (!http_parse_url(url, host, sizeof(host), &port, path, sizeof(path),
                        &tls)) {
        snprintf(why, cap, "%s", "not an address");
        return 0;
    }
    struct http_result res;
    for (int hop = 0; hop < 5; hop++) {
        uint32_t ip = http_resolve(host);
        if (!ip) {
            snprintf(why, cap, "the address of %s is not known", host);
            return 0;
        }
        s->len = 0;
        s->overflow = 0;
        if (http_get(ip, port, host, path, tls, to_buffer, s, &res) < 0) {
            snprintf(why, cap, "%s cannot be reached%s%s", host,
                     tls && res.verify_err ? ": " : "",
                     tls && res.verify_err ? cert_error_text(res.verify_err)
                                           : "");
            return 0;
        }
        if ((res.status == 301 || res.status == 302 || res.status == 303 ||
             res.status == 307 || res.status == 308) && res.location[0]) {
            if (!http_apply_location(res.location, host, sizeof(host), &port,
                                     path, sizeof(path), &tls)) {
                snprintf(why, cap, "%s", "a redirect to nowhere");
                return 0;
            }
            continue;
        }
        if (res.status != 200) {
            snprintf(why, cap, "the server answered %d", res.status);
            return 0;
        }
        if (s->overflow) {
            snprintf(why, cap, "%s", "it is larger than it should be");
            return 0;
        }
        return 1;
    }
    snprintf(why, cap, "%s", "too many redirects");
    return 0;
}

static void where_from(const char *given)
{
    char url[sizeof(base)] = "";
    if (given && given[0])
        snprintf(url, sizeof(url), "%s", given);
    else {
        FILE *f = fopen("/market.url", "rb");
        if (f) {
            if (fgets(url, sizeof(url), f)) {
                size_t n = strlen(url);
                while (n && (url[n - 1] == '\n' || url[n - 1] == '\r' ||
                             url[n - 1] == ' '))
                    url[--n] = 0;
            }
            fclose(f);
        }
        if (!url[0])
            snprintf(url, sizeof(url), "%s", DEFAULT_URL);
    }
    size_t n = strlen(url);
    if (n + 2 > sizeof(base))
        n = sizeof(base) - 2;
    memcpy(base, url, n);
    if (!n || base[n - 1] != '/')
        base[n++] = '/';
    base[n] = 0;
}

static void load_roots(void)
{
    static uint8_t roots[16384];
    uint32_t len = cert_load_roots("roots.der", roots, sizeof(roots));
    http_set_roots(roots, len, 1);
}

/* market.txt, read and believed only when signed: 1, or 0 with
   failed_head and failed_why said */
static int read_catalogue(void)
{
    static char text[MK_TEXT_MAX + 1];
    char url[sizeof(base) + 16], why[200];
    snprintf(url, sizeof(url), "%smarket.txt", base);
    struct sink s = { (uint8_t *)text, MK_TEXT_MAX, 0, 0, 0, 0 };
    ncat = napps = 0;
    cat.count = 0;
    if (!fetch(url, &s, why, sizeof(why))) {
        snprintf(failed_head, sizeof(failed_head), "%s",
                 "The Market cannot be reached");
        snprintf(failed_why, sizeof(failed_why), "%s: %s", url, why);
        say("catalogue refused: %s", failed_why);
        return 0;
    }
    text[s.len] = 0;
    static struct mk_catalogue fresh;
    if (mk_parse(text, s.len, &fresh) != 0 || !fresh.has_sig) {
        snprintf(failed_head, sizeof(failed_head), "%s",
                 "The Market's list cannot be read");
        snprintf(failed_why, sizeof(failed_why), "%s",
                 "it is not a list of apps that says who signed it");
        say("catalogue refused: %s", failed_why);
        return 0;
    }
    uint8_t digest[32];
    sha256(text, fresh.signed_len, digest);
    const uint8_t *key = signing_key_from(&key_from);
    if (!ecdsa_verify(ec_curve_p256(), key, 65, digest, 32, fresh.sig, 32,
                      fresh.sig + 32, 32)) {
        snprintf(failed_head, sizeof(failed_head), "%s",
                 "The Market's list is not signed by ThreadOS");
        snprintf(failed_why, sizeof(failed_why), "%s",
                 "it was changed on the way or on the server, so nothing "
                 "in it is shown");
        say("catalogue refused: not signed by the right key");
        return 0;
    }
    memcpy(&cat, &fresh, sizeof(cat));
    ncat = napps = cat.count;
    memset(next_start, 0, sizeof(next_start));
    say("catalogue %d apps from %s, signed%s", ncat, url,
        key_from == SIGNKEY_DISK ? " (by the key in update.key)" : "");
    return 1;
}

static void load(void)
{
    state = ST_ASKING;
    if (win >= 0)
        draw();
    if (read_catalogue())
        state = ST_READY;
    else
        state = ST_FAILED;
    read_installed();
    if (state == ST_READY)
        say("updates %d installed %d", count_updates(), count_installed());
}

/* --- the schedule --------------------------------------------------- */

static int has_check_task(void)
{
    char path[300], text[SCHED_FILE_MAX + 1];
    snprintf(path, sizeof(path), "%s/.schedule", home);
    FILE *f = fopen(path, "rb");
    if (!f)
        return 0;
    int n = (int)fread(text, 1, SCHED_FILE_MAX, f);
    fclose(f);
    struct sched_task t[SCHED_MAX];
    int count = sched_parse(text, n, t, SCHED_MAX, 0);
    for (int k = 0; k < count; k++)
        if (!strncmp(t[k].cmd, "gmarket --check", 15) &&
            (t[k].cmd[15] == 0 || t[k].cmd[15] == ' '))
            return 1;
    return 0;
}

/* Somebody who has got an app wants to hear of its updates: once a day,
   whatever Market's window is doing */
static void schedule_check(void)
{
    if (has_check_task())
        return;
    char path[300];
    snprintf(path, sizeof(path), "%s/.schedule", home);
    /* a last line without its end gets one first, or the task would
       be part of it - read before appending, since where a file opened
       to append stands before its first write is the library's to say */
    int bare = 0;
    FILE *r = fopen(path, "rb");
    if (r) {
        if (fseek(r, -1, SEEK_END) == 0)
            bare = fgetc(r) != '\n';
        fclose(r);
    }
    FILE *f = fopen(path, "ab");
    if (!f)
        return;
    fprintf(f, "%s%s\n", bare ? "\n" : "", CHECK_TASK);
    fclose(f);
    say("each day: %s", CHECK_TASK);
}

/* --- getting an app ------------------------------------------------- */

static void toast(const char *name, const char *text)
{
    snprintf(toast_name, sizeof(toast_name), "%s", name ? name : "");
    snprintf(toast_text, sizeof(toast_text), "%s", text);
    toast_until = time(NULL) + 8;
}

/* The package to the kernel, which writes it where the loader finds it */
static void put_on_system(int k)
{
    const struct mk_app *a = &cat.app[k];
    int rc = sys_package_install(held, held_len);
    if (rc == -2) {
        say("%s needs the administrator", a->id);
        asking = k;
        plen = 0;
        pass_wrong = 0;
        return;
    }
    if (rc == 0 || rc == 1) {
        say("installed %s %u: %s", a->id, a->version,
            rc == 0 ? "now" : "from the next start");
        if (rc == 1)
            next_start[k] = 1;
        read_installed();
        toast(app_name(k), rc == 0
              ? lang(" is installed - open it here or from the loom",
                     " - zainstalowano, otw\xC3\xB3rz tutaj lub z krosna")
              : lang(" is installed - from the next start",
                     " - zainstalowano, od nast\xC4\x99pnego startu"));
        schedule_check();
    } else {
        const char *why =
            rc == -3 ? lang(": only an installed system takes apps",
                            ": aplikacje przyjmuje tylko zainstalowany "
                            "system")
          : rc == -4 ? lang(" is not for this machine",
                            " nie jest dla tego komputera")
          : rc == -5 ? lang(": no room on the EFI partition",
                            ": brak miejsca na partycji EFI")
          : rc == -6 ? lang(": that version is installed already",
                            ": ta wersja jest ju\xC5\xBC zainstalowana")
          : lang(": writing it failed", ": zapis si\xC4\x99 nie uda\xC5\x82");
        say("not installed %s: %d", a->id, rc);
        toast(app_name(k), why);
    }
    free(held);
    held = 0;
    held_len = 0;
}

static void refuse(int k, const char *why_log, const char *shown)
{
    say("refused %s: %s", cat.app[k].id, why_log);
    toast(app_name(k), shown);
    free(held);
    held = 0;
    held_len = 0;
}

static void get_app(int k)
{
    const struct mk_app *a = &cat.app[k];
    if (k >= ncat || busy >= 0 || held)
        return;
    char url[sizeof(base) + 64], why[200];
    snprintf(url, sizeof(url), "%s%s", base, a->file);
    held = malloc(a->size);
    if (!held) {
        toast(app_name(k), lang(": not enough memory to get it",
                                ": za ma\xC5\x82o pami\xC4\x99" "ci"));
        return;
    }
    busy = k;
    busy_pct = 0;
    draw();
    struct sink s = { held, a->size, 0, 0, a->size, sys_getticks() };
    int ok = fetch(url, &s, why, sizeof(why));
    busy = -1;
    held_len = s.len;
    if (!ok) {
        refuse(k, why, lang(" could not be got - the server is not "
                            "answering as it should",
                            " - nie uda\xC5\x82o si\xC4\x99 pobra\xC4\x87, "
                            "serwer nie odpowiada jak powinien"));
        return;
    }
    say("got %s: %u bytes", a->id, s.len);
    uint8_t digest[32];
    sha256(held, s.len, digest);
    if (s.len != a->size || memcmp(digest, a->sha, 32)) {
        refuse(k, "not the bytes the catalogue names",
               lang(" was refused: it is not the package the Market's list "
                    "names",
                    " - odrzucono: to nie paczka, kt\xC3\xB3r\xC4\x85 "
                    "wskazuje lista Marketu"));
        return;
    }
    static struct tapp_pkg pkg;
    struct tapp_src src = { -1, -1, held, s.len };
    const char *bad = "";
    int from;
    if (tapp_open(&src, &pkg, &bad) != 0 || pkg.length != s.len) {
        refuse(k, "not a package",
               lang(" was refused: it is not an app package",
                    " - odrzucono: to nie paczka aplikacji"));
        return;
    }
    if (tapp_verify(&src, &pkg, &from) != TAPP_SIGNED) {
        refuse(k, "the package is not signed by the right key",
               lang(" was refused: it is not signed by ThreadOS",
                    " - odrzucono: nie jest podpisana przez ThreadOS"));
        return;
    }
    if (strcmp(pkg.id, a->id) || pkg.version != a->version) {
        refuse(k, "another app or version than the catalogue names",
               lang(" was refused: it is not the version the list names",
                    " - odrzucono: to nie ta wersja, kt\xC3\xB3r\xC4\x85 "
                    "wskazuje lista"));
        return;
    }
    put_on_system(k);
}

static void try_password(void)
{
    pass[plen] = 0;
    int ok = plen && sys_auth(pass) == 0;
    memset(pass, 0, sizeof(pass));
    plen = 0;
    if (!ok) {
        pass_wrong = 1;
        say("the password is wrong");
        return;
    }
    we_authed = 1;
    int k = asking;
    asking = -1;
    put_on_system(k);
}

static void cancel_password(void)
{
    memset(pass, 0, sizeof(pass));
    plen = 0;
    asking = -1;
    free(held);
    held = 0;
    held_len = 0;
}

static void start(char *const argv[])
{
    if (sys_fork() == 0) {
        sys_exec(argv[0], argv);
        sys_exit(1);
    }
}

static void open_app(int k)
{
    if (!exec_of[k][0])
        return;
    say("open %s as %s", cat.app[k].id, exec_of[k]);
    char *const argv[] = { exec_of[k], NULL };
    start(argv);
}

static void act(int k)
{
    switch (button_of(k)) {
    case B_GET:
    case B_UPDATE:
        get_app(k);
        break;
    case B_OPEN:
        open_app(k);
        break;
    default:
        break;
    }
}

/* --- drawing -------------------------------------------------------- */

/* 's' cut to 'w' wide, with an ellipsis when it had to be cut */
static void fit(const char *s, int font, int px, int w, char *out, size_t cap)
{
    snprintf(out, cap, "%s", s);
    if (ud_width(out, font, px) <= w)
        return;
    size_t n = strlen(out);
    while (n > 0) {
        n--;
        while (n > 0 && ((unsigned char)out[n] & 0xC0) == 0x80)
            n--;
        if (n + 4 > cap)
            continue;
        memcpy(out + n, "\xE2\x80\xA6", 4);
        if (ud_width(out, font, px) <= w)
            return;
    }
    out[0] = 0;
}

/* Text broken into lines no wider than 'w', each drawn 'line' below
   the one before from the baseline 'y' - the last one that fits ends
   in an ellipsis when there was more. How many lines it took. */
static int para(int x, int y, int w, const char *s, uint32_t rgb, int font,
                int px, int line, int max)
{
    char buf[700];
    int n = 0, at = 0, len = (int)strlen(s);
    while (at < len && n < max) {
        while (at < len && s[at] == ' ')
            at++;
        if (at >= len)
            break;
        int best = -1;
        for (int i = at; i <= len; i++) {
            if (i < len && s[i] != ' ')
                continue;
            int l = i - at < (int)sizeof(buf) - 1 ? i - at
                                                   : (int)sizeof(buf) - 1;
            memcpy(buf, s + at, l);
            buf[l] = 0;
            if (best >= 0 && ud_width(buf, font, px) > w)
                break;
            best = i;
        }
        int l = best - at < (int)sizeof(buf) - 1 ? best - at
                                                  : (int)sizeof(buf) - 1;
        memcpy(buf, s + at, l);
        buf[l] = 0;
        at = best;
        if (n == max - 1 && at < len) {
            char cut[704];
            snprintf(cut, sizeof(cut), "%s \xE2\x80\xA6", buf);
            fit(cut, font, px, w, buf, sizeof(buf));
        }
        if (rgb)
            ud_text(win, x, y + n * line, buf, rgb, font, px);
        n++;
    }
    return n;
}

static int para_lines(int w, const char *s, int font, int px, int max)
{
    return para(0, 0, w, s, 0, font, px, 0, max);
}

/* The dashed line Weave draws a surface's edge with, one pixel across */
static void dashes(int x, int y, int w, int h, uint32_t rgb)
{
    ud_op(win, UD_OP_STITCH, x, y, w, h, 3, rgb, 0, 0, 0, (const char *)0);
}

/* A rounded box with a dashed edge: the corners whole, the sides
   dashed */
static void dashed_box(int x, int y, int w, int h, int r, uint32_t fill,
                       uint32_t edge)
{
    ud_round(win, x, y, w, h, r, edge);
    ud_round(win, x + 1, y + 1, w - 2, h - 2, r - 1, fill);
    ud_fill(win, x + r, y, w - 2 * r, 1, fill);
    ud_fill(win, x + r, y + h - 1, w - 2 * r, 1, fill);
    ud_fill(win, x, y + r, 1, h - 2 * r, fill);
    ud_fill(win, x + w - 1, y + r, 1, h - 2 * r, fill);
    dashes(x + r, y, w - 2 * r, 1, edge);
    dashes(x + r, y + h - 1, w - 2 * r, 1, edge);
    dashes(x, y + r, 1, h - 2 * r, edge);
    dashes(x + w - 1, y + r, 1, h - 2 * r, edge);
}

static void tile(int k, int x, int y, int size, int r, int px)
{
    ud_round(win, x, y, size, size, r, cat.app[k].dye);
    ud_text_mid(win, x, y, size, size, cat.app[k].glyph, 0xFFFFFF, UD_BOLD,
                px);
}

/* A pill button: its colours say what it does */
static void button(int k, int x, int y, int w, int h, int px,
                   const char *words)
{
    int b = button_of(k);
    uint32_t bg = b == B_GET ? K.accent : b == B_UPDATE ? K.saffron
                : K.pill;
    uint32_t fg = b == B_GET || b == B_UPDATE ? 0xFFFFFF
                : b == B_NEXT ? K.dim : K.text;
    ud_round(win, x, y, w, h, h / 2, bg);
    if (b == B_BUSY) {
        int fw = (w - 4) * busy_pct / 100;
        if (fw > 0)
            ud_round(win, x + 2, y + 2, fw, h - 4, (h - 4) / 2,
                     mix(K.pill, K.accent, 450));
    }
    ud_text_mid(win, x, y, w, h, words, fg, UD_BOLD, px);
}

static int nav_y(int i)
{
    return SIDE_TOP + FIND_H + FIND_GAP + i * (NAV_H + NAV_GAP) +
           (i >= V_UPDATES ? UPDATES_GAP : 0);
}

static const char *view_name(int v)
{
    switch (v) {
    case V_DISCOVER: return lang("Discover", "Odkrywaj");
    case V_GAMES: return lang("Games", "Gry");
    case V_WORK: return lang("Work", "Praca");
    case V_PICTURES: return lang("Pictures and sound", "Obraz i d\xC5\xBAwi\xC4\x99k");
    case V_DEVELOPERS: return lang("For developers", "Dla programist\xC3\xB3w");
    case V_UPDATES: return lang("Updates", "Aktualizacje");
    case V_INSTALLED: return lang("Installed", "Zainstalowane");
    case V_ALL: return lang("Made for ThreadOS", "Stworzone dla ThreadOS");
    default: return lang("Found", "Znalezione");
    }
}

static const char *section_name(int s)
{
    return s == MK_GAMES ? view_name(V_GAMES)
         : s == MK_WORK ? view_name(V_WORK)
         : s == MK_PICTURES ? view_name(V_PICTURES)
         : s == MK_DEVELOPERS ? view_name(V_DEVELOPERS)
         : lang("Other", "Inne");
}

static void draw_side(void)
{
    static const uint32_t dye_light[NAV_N] = {
        0x3F5EE8, 0x6A4FD6, 0x3F5EE8, 0xC2366F, 0x1E7F86, 0xB86E00, 0x6B675F
    };
    ud_fill(win, 0, 0, SIDE_W - 1, ch, K.side);
    ud_fill(win, SIDE_W - 1, 0, 1, ch, K.line);

    int fx = SIDE_PAD, fy = SIDE_TOP, fw = SIDE_W - 2 * SIDE_PAD;
    ud_round(win, fx, fy, fw, FIND_H, 9, K.line);
    ud_round(win, fx + 1, fy + 1, fw - 2, FIND_H - 2, 8, K.field);
    ud_fill(win, fx + 1, fy + FIND_H - 2, fw - 2, 2, K.field);
    ud_stitch(win, fx + 1, fy + FIND_H - 2, fw - 2, 0, K.foot);
    /* the glass */
    int gx = fx + 10, gy = fy + (FIND_H - 14) / 2;
    ud_disc(win, gx + 1, gy + 1, 10, K.dim);
    ud_disc(win, gx + 3, gy + 3, 6, K.field);
    ud_line(win, gx + 9, gy + 9, gx + 12, gy + 12, 30, K.dim);
    int tb = ud_baseline(fy, FIND_H, FIND_PX);
    if (qlen) {
        char shown[sizeof(query) + 4];
        fit(query, UD_SANS, FIND_PX, fw - 42, shown, sizeof(shown));
        int end = ud_text(win, fx + 32, tb, shown, K.text, UD_SANS, FIND_PX);
        ud_fill(win, end + 1, fy + 10, 1, FIND_H - 20, K.accent);
    } else {
        ud_text(win, fx + 32, tb, lang("Find an app", "Znajd\xC5\xBA aplikacj\xC4\x99"),
                K.faint, UD_SANS, FIND_PX);
    }
    hit(fx, fy, fw, FIND_H, H_FIND, 0);

    int ups = count_updates(), ins = count_installed();
    for (int i = 0; i < NAV_N; i++) {
        int y = nav_y(i);
        int on = page < 0 && !qlen &&
                 (view == i || (view == V_ALL && i == V_DISCOVER));
        if (on)
            ud_round(win, SIDE_PAD, y, SIDE_W - 2 * SIDE_PAD, NAV_H, 8,
                     mix(K.side, K.accent, 120));
        uint32_t dye = i == V_DISCOVER || i == V_WORK ? K.accent
                     : L.dark ? mix(dye_light[i], 0xFFFFFF, 250)
                              : dye_light[i];
        ud_disc(win, SIDE_PAD + 10, y + (NAV_H - NAV_DOT) / 2, NAV_DOT, dye);
        int b = ud_baseline(y, NAV_H, NAV_PX);
        ud_text(win, SIDE_PAD + NAV_TEXT_X, b, view_name(i),
                on ? K.text : K.soft, on ? UD_BOLD : UD_SANS, NAV_PX);
        char num[12] = "";
        if (i == V_UPDATES && ups)
            snprintf(num, sizeof(num), "%d", ups);
        if (i == V_INSTALLED && state == ST_READY)
            snprintf(num, sizeof(num), "%d", ins);
        if (num[0])
            ud_text_right(win, SIDE_W - SIDE_PAD - 10, b, num,
                          i == V_UPDATES ? K.saffron : K.faint, UD_BOLD,
                          COUNT_PX);
        hit(SIDE_PAD, y, SIDE_W - 2 * SIDE_PAD, NAV_H, H_NAV, i);
    }
}

/* The apps a view shows, in the catalogue's order */
static int lower(int c)
{
    return c >= 'A' && c <= 'Z' ? c + 32 : c;
}

static int contains(const char *s, const char *w)
{
    for (; *s; s++) {
        int i = 0;
        while (w[i] && lower((unsigned char)s[i]) == lower((unsigned char)w[i]))
            i++;
        if (!w[i])
            return 1;
    }
    return 0;
}

static int list_of(int v, int *out)
{
    int n = 0;
    for (int k = 0; k < napps; k++) {
        const struct mk_app *a = &cat.app[k];
        int in;
        switch (v) {
        case V_GAMES: in = k < ncat && a->section == MK_GAMES; break;
        case V_WORK: in = k < ncat && a->section == MK_WORK; break;
        case V_PICTURES: in = k < ncat && a->section == MK_PICTURES; break;
        case V_DEVELOPERS: in = k < ncat && a->section == MK_DEVELOPERS;
            break;
        case V_UPDATES: in = needs_update(k); break;
        case V_INSTALLED: in = have[k] || next_start[k]; break;
        case V_FOUND:
            in = contains(a->name, query) || contains(a->name_pl, query) ||
                 (k < ncat && (contains(a->what, query) ||
                               contains(a->what_pl, query)));
            break;
        default: in = k < ncat;
        }
        if (in)
            out[n++] = k;
    }
    return n;
}

static void draw_card(int k, int x, int y, int w)
{
    const struct mk_app *a = &cat.app[k];
    char buf[160], words[32];
    ud_round(win, x, y, w, CARD_H, CARD_R, K.line);
    ud_round(win, x + 1, y + 1, w - 2, CARD_H - 2, CARD_R - 1, K.card);
    tile(k, x + CARD_PAD, y + (CARD_H - TILE) / 2, TILE, TILE_R, GLYPH_PX);

    button_words(k, words, sizeof(words), 0);
    int bw = ud_width(words, UD_BOLD, CBTN_PX) + 28;
    int bx = x + w - CARD_PAD - bw, by = y + (CARD_H - CBTN_H) / 2;
    button(k, bx, by, bw, CBTN_H, CBTN_PX, words);

    int tx = x + CARD_PAD + TILE + 14, tw = bx - 14 - tx;
    int top = y + (CARD_H - (18 + 2 + 15 + 6 + PILL_H)) / 2;
    fit(app_name(k), UD_BOLD, CARD_NAME_PX, tw, buf, sizeof(buf));
    ud_text(win, tx, ud_baseline(top, 18, CARD_NAME_PX), buf, K.text,
            UD_BOLD, CARD_NAME_PX);
    fit(app_what(k), UD_SANS, CARD_WHAT_PX, tw, buf, sizeof(buf));
    ud_text(win, tx, ud_baseline(top + 20, 15, CARD_WHAT_PX), buf, K.dim,
            UD_SANS, CARD_WHAT_PX);
    const char *pill = a->licence[0] ? a->licence : a->label;
    if (pill[0]) {
        fit(pill, UD_BOLD, PILL_PX, tw - 16, buf, sizeof(buf));
        int pw = ud_width(buf, UD_BOLD, PILL_PX) + 16;
        int py = top + 20 + 15 + 6;
        ud_round(win, tx, py, pw, PILL_H, PILL_H / 2, K.pill);
        ud_text_mid(win, tx, py, pw, PILL_H, buf, K.soft, UD_BOLD, PILL_PX);
    }
    hit(x, y, w, CARD_H, H_CARD, k);
    hit(bx, by, bw, CBTN_H, H_BTN, k);
}

/* The app of the week: the warp, a shuttle through it, the knots it
   gathered - Market.dc.html's picture, laid out on the hero's width */
static void draw_hero(int k, int x, int y, int w)
{
    const struct mk_app *a = &cat.app[k];
    uint32_t base_c = mix(a->dye, 0x000000, 480);
    uint32_t wave = mix(base_c, a->dye, 350);
    ud_round(win, x, y, w, HERO_H, HERO_R, base_c);

    /* the wave: "M0 170 C 200 120, 330 200, 520 150 S 860 110, 1120 150"
       on a picture 1120 wide, filled below */
    static const int seg[2][8] = {
        { 0, 170, 200, 120, 330, 200, 520, 150 },
        { 520, 150, 710, 100, 860, 110, 1120, 150 },
    };
    static short top[2048];
    int cols = w < 2048 ? w : 2048;
    for (int i = 0; i < cols; i++)
        top[i] = -1;
    int px = -1, py = 0;
    for (int s = 0; s < 2; s++)
        for (int t = 0; t <= 64; t++) {
            /* the cubic, in 1/64ths */
            int u = 64 - t;
            long long bx = (long long)seg[s][0] * u * u * u +
                           3LL * seg[s][2] * u * u * t +
                           3LL * seg[s][4] * u * t * t +
                           (long long)seg[s][6] * t * t * t;
            long long by = (long long)seg[s][1] * u * u * u +
                           3LL * seg[s][3] * u * u * t +
                           3LL * seg[s][5] * u * t * t +
                           (long long)seg[s][7] * t * t * t;
            int qx = (int)(bx * w / 1120 / 262144);
            int qy = (int)(by / 262144);
            if (px >= 0)
                for (int c = px; c <= qx && c < cols; c++)
                    if (c >= 0)
                        top[c] = (short)(qx == px ? qy
                                 : py + (qy - py) * (c - px) / (qx - px));
            px = qx;
            py = qy;
        }
    for (int c = 0; c < cols; ) {
        int t0 = top[c] < 0 ? HERO_H : top[c];
        /* the rounded corners at the foot */
        int inset = 0, d = c < HERO_R ? HERO_R - c
                         : c >= w - HERO_R ? c - (w - HERO_R) + 1 : 0;
        if (d) {
            int r = HERO_R, e = 0;
            while ((r - e - 1) * (r - e - 1) + d * d > r * r && e < r)
                e++;
            inset = e;
        }
        int run = 1;
        while (c + run < cols && top[c + run] == top[c] &&
               (c + run >= HERO_R && c + run < w - HERO_R) ==
                   (c >= HERO_R && c < w - HERO_R) && !d)
            run++;
        if (HERO_H - inset > t0)
            ud_fill(win, x + c, y + t0, run, HERO_H - inset - t0, wave);
        c += run;
    }

    /* the warp: an amber thread and a woad one, parted where the weft
       goes through */
#define HX(v) (x + (v) * w / 1120)
    ud_fill(win, HX(700) - 2, y, 5, 80, 0xF5A524);
    ud_disc(win, HX(700) - 2, y + 78, 5, 0xF5A524);
    ud_disc(win, HX(700) - 2, y + 148, 5, 0xF5A524);
    ud_fill(win, HX(700) - 2, y + 150, 5, HERO_H - 150, 0xF5A524);
    ud_fill(win, HX(860) - 2, y, 5, 120, 0x2EC4C4);
    ud_disc(win, HX(860) - 2, y + 118, 5, 0x2EC4C4);
    ud_disc(win, HX(860) - 2, y + 188, 5, 0x2EC4C4);
    ud_fill(win, HX(860) - 2, y + 190, 5, HERO_H - 190, 0x2EC4C4);
    ud_thread(win, HX(480), y + 130, HX(540), y + 100, HX(590), y + 140,
              HX(640), y + 112, 80, 0x5B7CFA, 255);
    /* the shuttle, turned 8 degrees: its outline's half-height drawn
       across it, a stroke at a time */
    int sx = HX(680), sy = y + 108;
    for (int t = 0; t <= 96; t++) {
        int u = 96 - t;
        /* x: -40, -25, 25, 44; y: 0, -15, -15, 0 */
        long long lx = -40LL * u * u * u + 3LL * -25 * u * u * t +
                       3LL * 25 * u * t * t + 44LL * t * t * t;
        long long ly = 3LL * 15 * u * u * t + 3LL * 15 * u * t * t;
        int ex = (int)(lx / 884736), ey = (int)(ly / 884736);
        /* turned by -8 degrees: cos 0.990, sin -0.139, in 1/1000 */
        int x0 = sx + (ex * 990 - ey * 139) / 1000;
        int y0 = sy + (-ex * 139 - ey * 990) / 1000;
        int x1 = sx + (ex * 990 + ey * 139) / 1000;
        int y1 = sy + (-ex * 139 + ey * 990) / 1000;
        ud_line(win, x0, y0, x1, y1, 28, 0xF4ECDD);
    }
    ud_line(win, sx - 7, sy + 1, sx + 7, sy - 1, 96, 0x5B7CFA);
    ud_disc(win, HX(780) - 8, y + 110, 16, 0xFFD27A);
    ud_disc(win, HX(940) - 8, y + 142, 16, 0xFFD27A);
#undef HX

    int tx = x + HERO_PAD_X, ty = y + HERO_PAD_Y;
    int tw = w - 2 * HERO_PAD_X < HERO_TEXT_W ? w - 2 * HERO_PAD_X
                                              : HERO_TEXT_W;
    ud_text(win, tx, ud_baseline(ty, 14, KICKER_PX),
            a->section == MK_GAMES ? lang("GAME OF THE WEEK", "GRA TYGODNIA")
                                   : lang("APP OF THE WEEK",
                                          "APLIKACJA TYGODNIA"),
            0xFFD27A, UD_BOLD, KICKER_PX);
    ty += 14 + 8;
    ud_text(win, tx, ud_baseline(ty, 44, HERO_NAME_PX), app_name(k),
            0xFFFFFF, UD_BOLD, HERO_NAME_PX);
    ty += 44 + 8;
    const char *pitch = a->summary[0] ? a->summary : app_what(k);
    int n = para(tx, ud_baseline(ty, HERO_LINE, HERO_ABOUT_PX), tw, pitch,
                 mix(base_c, 0xFFFFFF, 850), UD_SANS, HERO_ABOUT_PX,
                 HERO_LINE, 3);
    ty += n * HERO_LINE + 8 + 6;
    char words[48];
    button_words(k, words, sizeof(words), 1);
    int bw = ud_width(words, UD_BOLD, HERO_BTN_PX) + 36;
    int b = button_of(k);
    ud_round(win, tx, ty, bw, HERO_BTN_H, HERO_BTN_H / 2,
             b == B_UPDATE ? K.saffron : 0xFFFFFF);
    if (b == B_BUSY && busy_pct > 0)
        ud_round(win, tx + 2, ty + 2, (bw - 4) * busy_pct / 100,
                 HERO_BTN_H - 4, (HERO_BTN_H - 4) / 2,
                 mix(0xFFFFFF, a->dye, 300));
    ud_text_mid(win, tx, ty, bw, HERO_BTN_H, words,
                b == B_UPDATE ? 0xFFFFFF : base_c, UD_BOLD, HERO_BTN_PX);
    hit(x, y, w, HERO_H, H_CARD, k);
    hit(tx, ty, bw, HERO_BTN_H, H_BTN, k);
}

/* The words under the cards: why what is here can be trusted */
static int draw_note(int x, int y, int w)
{
    const char *bold = lang("Every app here is built from its source,",
                            "Ka\xC5\xBC" "da aplikacja tutaj jest "
                            "zbudowana ze swojego \xC5\xBAr\xC3\xB3" "d\xC5\x82" "a,");
    const char *rest = lang("signed, and says what it may use before you "
                            "get it. Its licence is on its page, and the "
                            "source is one click away.",
                            "podpisana i m\xC3\xB3wi, czego mo\xC5\xBC" "e "
                            "u\xC5\xBCywa\xC4\x87, zanim j\xC4\x85 "
                            "pobierzesz. Jej licencja jest na jej stronie, "
                            "a \xC5\xBAr\xC3\xB3" "d\xC5\x82" "o jedno "
                            "klikni\xC4\x99" "cie dalej.");
    int tx = x + 18 + 20 + 14, tw = w - 18 * 2 - 34;
    /* the bold words, then the rest after them on the same lines */
    char words[64][48];
    int fonts[64], nw = 0;
    for (int part = 0; part < 2; part++) {
        const char *s = part ? rest : bold;
        while (*s && nw < 64) {
            while (*s == ' ')
                s++;
            int l = 0;
            while (s[l] && s[l] != ' ' && l < 47)
                l++;
            if (!l)
                break;
            memcpy(words[nw], s, l);
            words[nw][l] = 0;
            fonts[nw++] = part ? UD_SANS : UD_BOLD;
            s += l;
        }
    }
    int space = ud_width("a a", UD_SANS, NOTE_PX) -
                ud_width("aa", UD_SANS, NOTE_PX);
    int wid[64];
    for (int i = 0; i < nw; i++)
        wid[i] = ud_width(words[i], fonts[i], NOTE_PX);
    int lines = 1, at = 0;
    for (int i = 0; i < nw; i++) {
        if (at && at + space + wid[i] > tw) {
            lines++;
            at = 0;
        }
        at += (at ? space : 0) + wid[i];
    }
    int h = 14 * 2 + lines * NOTE_LINE;
    dashed_box(x, y, w, h, 14, K.note, K.dash);
    /* the shield and its tick */
    static const int shield[][2] = {
        { 12, 3 }, { 19, 6 }, { 19, 12 }, { 18, 15 }, { 16, 18 }, { 12, 21 },
        { 8, 18 }, { 6, 15 }, { 5, 12 }, { 5, 6 }, { 12, 3 },
    };
    int ix = x + 18, iy = y + 14;
    for (int i = 0; i + 1 < (int)(sizeof(shield) / sizeof(shield[0])); i++)
        ud_line(win, ix + shield[i][0] * 20 / 24, iy + shield[i][1] * 20 / 24,
                ix + shield[i + 1][0] * 20 / 24,
                iy + shield[i + 1][1] * 20 / 24, 29, K.weld);
    ud_line(win, ix + 9 * 20 / 24, iy + 12 * 20 / 24, ix + 11 * 20 / 24,
            iy + 14 * 20 / 24, 29, K.weld);
    ud_line(win, ix + 11 * 20 / 24, iy + 14 * 20 / 24, ix + 15 * 20 / 24,
            iy + 10 * 20 / 24, 29, K.weld);
    int line = 0;
    at = 0;
    for (int i = 0; i < nw; i++) {
        if (at && at + space + wid[i] > tw) {
            line++;
            at = 0;
        }
        if (at)
            at += space;
        ud_text(win, tx + at, ud_baseline(y + 14 + line * NOTE_LINE,
                                          NOTE_LINE, NOTE_PX),
                words[i], fonts[i] == UD_BOLD ? K.text : K.soft, fonts[i],
                NOTE_PX);
        at += wid[i];
    }
    return h;
}

static void draw_center(int x, int y, int w, const char *head,
                        const char *why, int retry)
{
    int cy = y;
    int hw = ud_width(head, UD_BOLD, H2_PX);
    ud_text(win, x + (w - hw) / 2, cy + H2_PX, head, K.text, UD_BOLD, H2_PX);
    cy += H2_H + 10;
    if (why && why[0]) {
        int lw = w - 80 < 560 ? w - 80 : 560;
        int n = para_lines(lw, why, UD_SANS, NOTE_PX, 4);
        para(x + (w - lw) / 2, cy + NOTE_PX, lw, why, K.dim, UD_SANS,
             NOTE_PX, NOTE_LINE, 4);
        cy += n * NOTE_LINE + 14;
    }
    if (retry) {
        const char *t = lang("Try again", "Spr\xC3\xB3" "buj ponownie");
        int bw = ud_width(t, UD_BOLD, CBTN_PX) + 36;
        ud_round(win, x + (w - bw) / 2, cy, bw, 36, 18, K.accent);
        ud_text_mid(win, x + (w - bw) / 2, cy, bw, 36, t, 0xFFFFFF, UD_BOLD,
                    CBTN_PX);
        hit(x + (w - bw) / 2, cy, bw, 36, H_RETRY, 0);
    }
}

static void draw_main(void)
{
    int x0 = SIDE_W + MAIN_X, mw = cw - SIDE_W - 2 * MAIN_X;
    int y = MAIN_Y - scroll;
    if (state == ST_ASKING) {
        draw_center(x0, ch / 2 - 40, mw,
                    lang("Asking the Market what there is\xE2\x80\xA6",
                         "Pytam Market, co jest\xE2\x80\xA6"), "", 0);
        content_h = ch;
        return;
    }
    if (state == ST_FAILED) {
        const char *head = failed_head;
        if (polish)
            head = !strcmp(failed_head, "The Market cannot be reached")
                   ? "Nie mo\xC5\xBCna po\xC5\x82\xC4\x85" "czy\xC4\x87 "
                     "si\xC4\x99 z Marketem"
                 : !strcmp(failed_head, "The Market's list cannot be read")
                   ? "Nie mo\xC5\xBCna odczyta\xC4\x87 listy Marketu"
                   : "Lista Marketu nie jest podpisana przez ThreadOS";
        draw_center(x0, ch / 2 - 60, mw, head, failed_why, 1);
        content_h = ch;
        return;
    }
    int v = qlen ? V_FOUND : view;
    if (v == V_DISCOVER) {
        int f = cat.featured[0] ? find_app(cat.featured) : -1;
        if (f >= 0 && f < ncat) {
            draw_hero(f, x0, y, mw);
            y += HERO_H + BLOCK_GAP;
        }
    }
    static int list[MK_APPS];
    int n = list_of(v, list), shown = n;
    if (v == V_DISCOVER && shown > DISCOVER_N)
        shown = DISCOVER_N;

    char head[80];
    if (v == V_DISCOVER)
        snprintf(head, sizeof(head), "%s", view_name(V_ALL));
    else
        snprintf(head, sizeof(head), "%s", view_name(v));
    ud_text(win, x0, ud_baseline(y, H2_H, H2_PX), head, K.text, UD_BOLD,
            H2_PX);
    if (v == V_DISCOVER && n > DISCOVER_N) {
        const char *all = lang("See all", "Zobacz wszystkie");
        int aw = ud_width(all, UD_SANS, SEE_PX);
        ud_text(win, x0 + mw - aw, ud_baseline(y, H2_H, H2_PX), all,
                K.accent, UD_SANS, SEE_PX);
        hit(x0 + mw - aw - 6, y, aw + 12, H2_H, H_SEEALL, 0);
    }
    y += H2_H + H2_GAP;
    if (!n) {
        const char *none =
            v == V_UPDATES ? lang("Everything is up to date.",
                                  "Wszystko jest aktualne.")
          : v == V_INSTALLED ? lang("Nothing from the Market is installed "
                                    "yet.",
                                    "Nic z Marketu nie jest jeszcze "
                                    "zainstalowane.")
          : v == V_FOUND ? lang("The Market has no app by that name.",
                                "Market nie ma aplikacji o tej nazwie.")
          : lang("Nothing here yet.", "Na razie nic tu nie ma.");
        ud_text(win, x0, y + NOTE_PX + 4, none, K.dim, UD_SANS, NOTE_PX);
        y += 40;
    }
    int cardw = (mw - (GRID_COLS - 1) * GRID_GAP) / GRID_COLS;
    for (int j = 0; j < shown; j++)
        draw_card(list[j], x0 + (j % GRID_COLS) * (cardw + GRID_GAP),
                  y + (j / GRID_COLS) * (CARD_H + GRID_GAP), cardw);
    if (shown)
        y += (shown + GRID_COLS - 1) / GRID_COLS * (CARD_H + GRID_GAP) -
             GRID_GAP;
    if (v == V_DISCOVER) {
        y += BLOCK_GAP;
        y += draw_note(x0, y, mw);
    }
    content_h = y + scroll + MAIN_Y;
}

/* --- an app's page -------------------------------------------------- */

static void draw_page(void)
{
    int k = page;
    const struct mk_app *a = &cat.app[k];
    char buf[400], words[48];
    int asw = cw >= 1100 ? ASIDE_W : 300;
    int lw = cw - 2 * PAGE_X - ASIDE_GAP - asw;
    int x0 = PAGE_X, top = PAGE_Y - scroll;

    /* back to the list */
    const char *back = "Market";
    ud_line(win, x0 + 7, top + 6, x0 + 2, top + 12, 36, K.accent);
    ud_line(win, x0 + 2, top + 12, x0 + 7, top + 18, 36, K.accent);
    int bend = ud_text(win, x0 + 14, ud_baseline(top, BACK_H, BACK_PX), back,
                       K.accent, UD_BOLD, BACK_PX);
    hit(x0 - 6, top, bend - x0 + 12, BACK_H, H_BACK, 0);

    int y = top + BACK_H + 10, head_y = y;
    tile(k, x0, y, BIG_TILE, BIG_TILE_R, BIG_GLYPH_PX);

    button_words(k, words, sizeof(words), 0);
    int bw = ud_width(words, UD_BOLD, GET_PX) + 60;
    int bx = x0 + lw - bw, by = y + (BIG_TILE - (GET_H + 6 + 15)) / 2;
    button(k, bx, by, bw, GET_H, GET_PX, words);
    hit(bx, by, bw, GET_H, H_BTN, k);
    char size[24];
    size_words(a->size, size, sizeof(size));
    snprintf(buf, sizeof(buf), "%s \xC2\xB7 %s", lang("Free", "Za darmo"),
             size);
    ud_text_right(win, x0 + lw, by + GET_H + 6 + 12, buf, K.dim, UD_SANS,
                  PRICE_PX);

    int tx = x0 + BIG_TILE + 22, tw = bx - 22 - tx;
    int ty = y + (BIG_TILE - 93) / 2;
    fit(app_name(k), UD_BOLD, TITLE_PX, tw, buf, sizeof(buf));
    ud_text(win, tx, ud_baseline(ty, 44, TITLE_PX), buf, K.text, UD_BOLD,
            TITLE_PX);
    fit(a->summary[0] ? a->summary : app_what(k), UD_SANS, SUMMARY_PX, tw,
        buf, sizeof(buf));
    ud_text(win, tx, ud_baseline(ty + 50, 20, SUMMARY_PX), buf, K.soft,
            UD_SANS, SUMMARY_PX);
    char meta[300];
    if (k < ncat)
        snprintf(meta, sizeof(meta), "%s %s \xC2\xB7 %s%s%s",
                 lang("From", "Od"), a->by[0] ? a->by : "?",
                 section_name(a->section), a->works[0] ? " \xC2\xB7 " : "",
                 a->works);
    else
        snprintf(meta, sizeof(meta), "%s", app_what(k));
    fit(meta, UD_SANS, META_PX, tw, buf, sizeof(buf));
    ud_text(win, tx, ud_baseline(ty + 76, 17, META_PX), buf, K.dim, UD_SANS,
            META_PX);
    y += BIG_TILE + 24;

    if (a->about[0]) {
        ud_text(win, x0, ud_baseline(y, 21, SECT_PX),
                lang("About it", "O aplikacji"), K.text, UD_BOLD, SECT_PX);
        y += 21 + 8;
        int pw = lw < BODY_W ? lw : BODY_W;
        int n = para(x0, ud_baseline(y, BODY_LINE, BODY_PX), pw, a->about,
                     K.text, UD_SANS, BODY_PX, BODY_LINE, 24);
        y += n * BODY_LINE + 24;
    }
    if (a->nnews) {
        if (a->label[0])
            snprintf(buf, sizeof(buf), "%s %s", lang("New in", "Nowo\xC5\x9B" "ci w"),
                     a->label);
        else
            snprintf(buf, sizeof(buf), "%s", lang("New", "Nowo\xC5\x9B" "ci"));
        ud_text(win, x0, ud_baseline(y, 21, SECT_PX), buf, K.text, UD_BOLD,
                SECT_PX);
        y += 21 + 8;
        for (int i = 0; i < a->nnews; i++) {
            ud_disc(win, x0 + 4, y + LIST_LINE / 2 - 2, 5, K.soft);
            int n = para(x0 + 18, ud_baseline(y, LIST_LINE, BODY_PX), lw - 18,
                         a->news[i], K.text, UD_SANS, BODY_PX, LIST_LINE, 4);
            y += n * LIST_LINE;
        }
        y += 24;
    }

    /* what it may use, what it is made of */
    int ax = x0 + lw + ASIDE_GAP, ay = head_y;
    int iw = asw - 2 * BOX_PAD;
    int h1 = BOX_PAD + 15 + 12 + (MK_USES - 1) * USE_ROW + 18 + BOX_PAD;
    ud_round(win, ax, ay, asw, h1, BOX_R, K.line);
    ud_round(win, ax + 1, ay + 1, asw - 2, h1 - 2, BOX_R - 1, K.card);
    ud_text(win, ax + BOX_PAD, ud_baseline(ay + BOX_PAD, 15, BOX_HEAD_PX),
            lang("WHAT IT MAY USE", "Z CZEGO MO\xC5\xBB" "E KORZYSTA\xC4\x86"),
            K.dim, UD_BOLD, BOX_HEAD_PX);
    static const char *const uses_en[MK_USES] = {
        "Your files", "The network", "The camera", "The microphone",
        "Where you are"
    };
    static const char *const uses_pl[MK_USES] = {
        "Twoje pliki", "Sie\xC4\x87", "Aparat", "Mikrofon",
        "Twoje po\xC5\x82o\xC5\xBC" "enie"
    };
    for (int u = 0; u < MK_USES; u++) {
        int ry = ay + BOX_PAD + 15 + 12 + u * USE_ROW;
        int on = k < ncat && (a->uses >> u & 1);
        if (on)
            ud_disc(win, ax + BOX_PAD, ry + 4, 10, K.accent);
        else {
            ud_disc(win, ax + BOX_PAD, ry + 4, 10, K.foot);
            ud_disc(win, ax + BOX_PAD + 2, ry + 6, 6, K.card);
        }
        int b = ud_baseline(ry, 18, USE_PX);
        ud_text(win, ax + BOX_PAD + 20, b, lang(uses_en[u], uses_pl[u]),
                on ? K.text : K.faint, UD_SANS, USE_PX);
        const char *note = on ? (a->use_note[u][0] ? a->use_note[u]
                                                   : lang("yes", "tak"))
                              : lang("never", "nigdy");
        int lab = ud_width(lang(uses_en[u], uses_pl[u]), UD_SANS, USE_PX);
        fit(note, UD_SANS, USE_NOTE_PX, iw - 20 - lab - 12, buf, sizeof(buf));
        ud_text_right(win, ax + asw - BOX_PAD, b, buf, K.dim, UD_SANS,
                      USE_NOTE_PX);
    }
    ay += h1 + 14;

    /* the facts, a value that does not fit going on to more lines */
    const char *fact_name[5] = {
        lang("Licence", "Licencja"), lang("Built from", "Zbudowana z"),
        lang("Signed by", "Podpisana przez"),
        lang("Libraries", "Biblioteki"), lang("Size", "Rozmiar")
    };
    char vals[5][200];
    snprintf(vals[0], sizeof(vals[0]), "%s", a->licence[0] ? a->licence : "-");
    if (a->built[0])
        snprintf(vals[1], sizeof(vals[1]), "commit %s", a->built);
    else
        snprintf(vals[1], sizeof(vals[1]), "-");
    snprintf(vals[2], sizeof(vals[2]), "%s",
             k >= ncat ? "-" : key_from == SIGNKEY_DISK
                             ? lang("the key in update.key",
                                    "klucz z update.key")
                             : "ThreadOS");
    snprintf(vals[3], sizeof(vals[3]), "%s",
             a->libraries[0] ? a->libraries : lang("none", "brak"));
    snprintf(vals[4], sizeof(vals[4]), "%s", size);
    int rows_h = 0, vlines[5];
    for (int i = 0; i < 5; i++) {
        int nw = ud_width(fact_name[i], UD_SANS, FACT_PX);
        int font = i == 1 ? UD_MONO : UD_BOLD;
        vlines[i] = para_lines(iw - nw - 12, vals[i], font, FACT_PX, 4);
        rows_h += 10 + 3 + vlines[i] * FACT_LINE + 3 + 1;
    }
    int h2 = BOX_PAD + 15 + rows_h + (a->source[0] ? 10 + 18 : 0) + BOX_PAD;
    ud_round(win, ax, ay, asw, h2, BOX_R, K.line);
    ud_round(win, ax + 1, ay + 1, asw - 2, h2 - 2, BOX_R - 1, K.card);
    ud_text(win, ax + BOX_PAD, ud_baseline(ay + BOX_PAD, 15, BOX_HEAD_PX),
            lang("MADE OF", "Z CZEGO JEST"), K.dim, UD_BOLD, BOX_HEAD_PX);
    int ry = ay + BOX_PAD + 15;
    for (int i = 0; i < 5; i++) {
        ry += 10;
        int nw = ud_width(fact_name[i], UD_SANS, FACT_PX);
        int font = i == 1 ? UD_MONO : UD_BOLD;
        int b = ud_baseline(ry + 3, FACT_LINE, FACT_PX);
        ud_text(win, ax + BOX_PAD, b, fact_name[i], K.soft, UD_SANS, FACT_PX);
        /* each line of the value set right */
        int vw = iw - nw - 12;
        const char *s = vals[i];
        int at = 0, len = (int)strlen(s);
        for (int l = 0; l < vlines[i]; l++) {
            char line[200];
            int best = -1;
            while (at < len && s[at] == ' ')
                at++;
            for (int j = at; j <= len; j++) {
                if (j < len && s[j] != ' ')
                    continue;
                memcpy(line, s + at, j - at);
                line[j - at] = 0;
                if (best >= 0 && ud_width(line, font, FACT_PX) > vw)
                    break;
                best = j;
            }
            if (best < 0)
                best = len;
            memcpy(line, s + at, best - at);
            line[best - at] = 0;
            at = best;
            fit(line, font, FACT_PX, vw, buf, sizeof(buf));
            ud_text_right(win, ax + asw - BOX_PAD, b + l * FACT_LINE, buf,
                          K.text, font, FACT_PX);
        }
        ry += 3 + vlines[i] * FACT_LINE + 3;
        dashes(ax + BOX_PAD, ry, iw, 1, K.line);
        ry += 1;
    }
    if (a->source[0]) {
        ry += 10;
        const char *src = lang("Read the source", "Czytaj \xC5\xBAr\xC3\xB3" "d\xC5\x82" "o");
        int sw = ud_width(src, UD_BOLD, FACT_PX);
        ud_text(win, ax + BOX_PAD, ud_baseline(ry, 18, FACT_PX), src,
                K.accent, UD_BOLD, FACT_PX);
        hit(ax + BOX_PAD - 4, ry - 2, sw + 8, 22, H_SOURCE, k);
    }
    int bottom = ay + h2;
    content_h = (y > bottom ? y : bottom) + scroll + PAGE_Y;
}

static void draw_toast(void)
{
    char line[240];
    snprintf(line, sizeof(line), "%s%s", toast_name, toast_text);
    int x0 = page >= 0 ? 0 : SIDE_W, w0 = cw - x0;
    char shown[240];
    fit(line, UD_SANS, 13, w0 - 80, shown, sizeof(shown));
    int tw = ud_width(shown, UD_SANS, 13) + 36;
    int tx = x0 + (w0 - tw) / 2, ty = ch - 24 - 38;
    ud_round(win, tx, ty, tw, 38, 19, K.toast);
    ud_text_mid(win, tx, ty, tw, 38, shown, K.toast_ink, UD_SANS, 13);
}

static void draw_password(void)
{
    ud_fill_a(win, 0, 0, cw, ch, 0x000000, 90);
    int x = (cw - PASS_W) / 2, y = (ch - PASS_H) / 2;
    ud_round(win, x, y, PASS_W, PASS_H, 14, K.line);
    ud_round(win, x + 1, y + 1, PASS_W - 2, PASS_H - 2, 13, K.card);
    ud_text(win, x + 22, y + 22 + 15,
            lang("The administrator's password",
                 "Has\xC5\x82o administratora"), K.text, UD_BOLD, 15);
    para(x + 22, y + 22 + 15 + 24, PASS_W - 44,
         lang("Putting an app on the system for everybody is an "
              "administrator's to do.",
              "Instalowanie aplikacji dla wszystkich jest zadaniem "
              "administratora."),
         K.dim, UD_SANS, 13, 18, 2);
    int fy = y + 102, fw = PASS_W - 44;
    ud_round(win, x + 22, fy, fw, 36, 8, K.line);
    ud_round(win, x + 23, fy + 1, fw - 2, 34, 7, K.field);
    for (int i = 0; i < plen && i < 30; i++)
        ud_disc(win, x + 36 + i * 13, fy + 14, 8, K.text);
    ud_fill(win, x + 36 + plen * 13 - (plen ? 3 : 0), fy + 9, 1, 18, K.accent);
    if (pass_wrong)
        ud_text(win, x + 22, fy + 36 + 17, lang("wrong password",
                                                "z\xC5\x82" "e has\xC5\x82o"),
                K.madder, UD_SANS, 12);
    const char *ok = lang("Install", "Zainstaluj");
    const char *no = lang("Cancel", "Anuluj");
    int okw = ud_width(ok, UD_BOLD, 13) + 36, now = ud_width(no, UD_BOLD, 13) + 36;
    int by = y + PASS_H - 22 - 34;
    int okx = x + PASS_W - 22 - okw, nox = okx - 10 - now;
    ud_round(win, okx, by, okw, 34, 17, K.accent);
    ud_text_mid(win, okx, by, okw, 34, ok, 0xFFFFFF, UD_BOLD, 13);
    ud_round(win, nox, by, now, 34, 17, K.pill);
    ud_text_mid(win, nox, by, now, 34, no, K.text, UD_BOLD, 13);
    /* the window's other parts are under the shade: only these answer */
    nhits = 0;
    hit(okx, by, okw, 34, H_PASS_OK, 0);
    hit(nox, by, now, 34, H_PASS_NO, 0);
}

static void draw(void)
{
    ud_look(&L);
    polish = ulocale_language_polish();
    ulocale_window_title(win, "Market", "Market");
    inks();
    ud_hold(win, 1);
    nhits = 0;
    ud_fill(win, 0, 0, cw, ch, K.bg);
    if (page >= 0) {
        draw_page();
    } else {
        draw_side();
        ud_clip(win, SIDE_W, 0, cw - SIDE_W, ch);
        draw_main();
        ud_unclip(win);
    }
    if (toast_until && time(NULL) < toast_until)
        draw_toast();
    if (asking >= 0)
        draw_password();
    ud_hold(win, 0);
}

/* --- clicks and keys ------------------------------------------------ */

static void show_page(int k)
{
    page = k;
    scroll = 0;
    say("page %s", cat.app[k].id);
}

static void click(int x, int y)
{
    for (int i = nhits - 1; i >= 0; i--) {
        const struct hit *h = &hits[i];
        if (x < h->x || x >= h->x + h->w || y < h->y || y >= h->y + h->h)
            continue;
        switch (h->kind) {
        case H_NAV:
            view = h->arg;
            qlen = 0;
            query[0] = 0;
            scroll = 0;
            break;
        case H_SEEALL:
            view = V_ALL;
            scroll = 0;
            break;
        case H_CARD:
            show_page(h->arg);
            break;
        case H_BTN:
            act(h->arg);
            break;
        case H_BACK:
            page = -1;
            scroll = 0;
            break;
        case H_SOURCE: {
            char *const argv[] = { "weft", cat.app[h->arg].source, NULL };
            start(argv);
            break;
        }
        case H_RETRY:
            load();
            break;
        case H_PASS_OK:
            try_password();
            break;
        case H_PASS_NO:
            cancel_password();
            break;
        default:
            break;
        }
        return;
    }
}

static void key(int c)
{
    if (asking >= 0) {
        if (c == '\n' || c == '\r')
            try_password();
        else if (c == 27)
            cancel_password();
        else if (c == '\b') {
            if (plen)
                pass[--plen] = 0;
        } else if (c >= 32 && c < 127 && plen < USER_PASSWORD_MAX)
            pass[plen++] = (char)c;
        pass_wrong = 0;
        return;
    }
    if (page >= 0) {
        if (c == 27 || c == '\b') {
            page = -1;
            scroll = 0;
        }
        return;
    }
    if (c == 27) {
        qlen = 0;
        query[0] = 0;
    } else if (c == '\b') {
        if (qlen)
            query[--qlen] = 0;
    } else if (c >= 32 && c < 127 && qlen < (int)sizeof(query) - 1) {
        query[qlen++] = (char)c;
        query[qlen] = 0;
    } else {
        return;
    }
    scroll = 0;
}

static void clamp_scroll(void)
{
    if (scroll > content_h - ch)
        scroll = content_h - ch;
    if (scroll < 0)
        scroll = 0;
}

/* While a package comes in, the window still moves and closes */
static void events_while_busy(void)
{
    struct win_event ev;
    while (win_poll(win, &ev) == 1) {
        if (ev.type == WEV_CLOSE) {
            if (we_authed)
                sys_drop();
            exit(0);
        }
        if (ev.type == WEV_SIZE && ev.x > 0 && ev.y > 0) {
            cw = ev.x;
            ch = ev.y;
        }
    }
}

/* --- started by the schedule ---------------------------------------- */

static int check(void)
{
    load_roots();
    if (!read_catalogue())
        return 1;
    read_installed();
    int n = count_updates();
    say("check: %d updates", n);
    if (!n)
        return 0;
    char text[200];
    int at = snprintf(text, sizeof(text), "%d %s: ", n,
                      n == 1 ? "update" : "updates");
    for (int k = 0, first = 1; k < ncat && at < (int)sizeof(text) - 40; k++)
        if (needs_update(k)) {
            at += snprintf(text + at, sizeof(text) - at, "%s%s",
                           first ? "" : ", ", cat.app[k].name);
            first = 0;
        }
    sys_notify("Market", text);
    say("notified: %s", text);
    return 0;
}

int main(int argc, char **argv)
{
    if (!getcwd(home, sizeof(home)))
        strcpy(home, "/");
    const char *given = 0;
    int checking = 0;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--check"))
            checking = 1;
        else
            given = argv[i];
    }
    where_from(given);
    if (checking)
        return check();

    static const int sz[3][2] = { { W1, H1 }, { W2, H2 }, { W3, H3 } };
    for (int i = 0; i < 3 && win < 0; i++) {
        win = (int)win_create(sz[i][0], sz[i][1], "Market");
        cw = sz[i][0];
        ch = sz[i][1];
    }
    if (win < 0)
        return 1;
    win_truecolour(win);
    load_roots();
    draw();
    printf("[market] drawn %d %d\n", cw, ch);
    fflush(stdout);
    load();
    draw();
    time_t shown_toast = toast_until;
    for (;;) {
        struct win_event ev;
        int redraw = 0;
        while (win_poll(win, &ev) == 1) {
            redraw = 1;
            if (ev.type == WEV_CLOSE) {
                if (we_authed)
                    sys_drop();
                return 0;
            }
            if (ev.type == WEV_SIZE && ev.x > 0 && ev.y > 0) {
                cw = ev.x;
                ch = ev.y;
            } else if (ev.type == WEV_CLICK) {
                click(ev.x, ev.y);
            } else if (ev.type == WEV_KEY) {
                key(ev.val & 0xFF);
            } else if (ev.type == WEV_SCROLL && asking < 0) {
                scroll -= ev.val * 40;
                clamp_scroll();
            }
        }
        /* a toast that has had its time */
        if (toast_until && time(NULL) >= toast_until) {
            toast_until = 0;
            redraw = 1;
        }
        if (toast_until != shown_toast) {
            shown_toast = toast_until;
            redraw = 1;
        }
        if (redraw) {
            draw();
            clamp_scroll();
        }
        sys_sleep(30);
    }
}
