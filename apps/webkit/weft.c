/* Weft: the web browser on WebKit (WPE WebKit on ThreadOS)
 *
 *   weft [URL]
 *   weft --eval SCRIPT URL
 *   weft --trace URL    (every event from the desktop said too)
 *   weft --proxy http://HOST:PORT URL
 *                       (every page through that proxy: an https://
 *                        page by CONNECT, the rest asked of it by
 *                        their whole address)
 *
 * The UI process of WebKit's three: it opens a window through the
 * ThreadOS platform (apps/webkit/wpethreados.c), and WebKit starts the
 * web process, which lays out and paints pages (wpewebproc), and the
 * network process, which fetches them (wpenetproc), and talks to them
 * over socket pairs.
 *
 * The window is a browser's: tabs across the top, then back, forward,
 * reload and the address field, a thin bar of how far a page has
 * loaded, and the page under them. On a touchscreen - a phone's or a
 * tablet's - it is a mobile browser's instead: the address alone at the
 * top, a toolbar at the bottom (back, forward, home, the tabs, a menu)
 * within the thumb's reach, the tabs side by side as cards, each with
 * its page's picture, behind the toolbar's tabs button, and behind the
 * menu a new tab, the history of the pages visited and the settings -
 * the search engine, the desktop site, dark pages, JavaScript, and
 * clearing the history and the cookies. Each tab is a WebKit view of its
 * own; only the one in front is in the window (wpe_view_set_toplevel),
 * the others are kept, unmapped, as they were. Typing in the address
 * field and pressing Enter goes there - an address without its scheme
 * gets http://, and words are looked up. A link that opens a new window
 * opens a tab. Ctrl+T, Ctrl+W, Ctrl+L and Ctrl+R are a new tab, closing
 * this one, the address field and reload.
 *
 * What happens is said on standard output, a line each, so that the
 * tests can follow it (scripts/tests/t_webkit.py):
 *
 *   [weft] load committed <uri>
 *   [weft] load finished <uri>
 *   [weft] title <title>
 *   [weft] frame shown         (the first frame in the window)
 *   [weft] eval <result>       (--eval: the script's value, as a
 *                               string, once the page has loaded)
 *   [weft] load failed <uri>: <why>
 *   [weft] go <uri>            (from the address field)
 *   [weft] tab <n> of <count>  (the tab in front changed)
 *   [weft] tabs shown, [weft] tabs hidden   (a touchscreen's cards; the
 *                       menu, history and settings the same way)
 *   [weft] history shown, <n> pages
 *   [weft] setting <name> <value>
 *   [weft] user agent <agent>
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wpe/webkit.h>
#include "wpethreados.h"
#include "udraw.h"

/* The page's part of the window; small enough, with the band above it,
   for an 800 x 600 screen, which is the tests' (scripts/tests/
   t_webkit.py reads these) */
#define WIDTH  640
#define HEIGHT 400

/* The band: the tabs, the toolbar, the loading bar */
#define TAB_H    26
#define BAR_H    32
#define PROG_H   2
#define CHROME_H 60
#define TAB_W    180         /* a tab at its widest */
#define CLOSE_W  18          /* its close button, at its right end */
#define SOUND_W  18          /* a tab's speaker, left of its close button,
                                while its page plays sound or is muted */
#define PLUS_W   26          /* the new-tab button after the tabs */
#define BTN_X    6           /* back, forward, reload: from here, */
#define BTN_W    28          /* this wide, */
#define BTN_STEP 30          /* this far apart */
#define ADDR_X   100         /* the address field */
#define ADDR_H   24
#define TABS_MAX 8

/* On a touchscreen (scripts/tests/t_arm64weft.py reads these) */
#define M_TEXT_PX  15
#define M_BOT_H    52        /* the cards' and lists' foot */
#define M_HEAD_H   52        /* the tabs' screen: its heading, */
#define M_GAP      12        /* cards in columns, this far apart, */
#define M_CARD_W   170       /* at least this wide - two on a phone, */
#define M_CARD_H   190       /* this tall, */
#define M_CARD_BAR 30        /* their titles above their pictures */
#define TABLET_W   600       /* a touchscreen this wide is a tablet's */

/* How Weft names itself to sites: ThreadOS, and on a touchscreen what
   a site needs to send its newest pages for one - "Android 10", the
   version Android's browsers all give since they stopped giving their
   own, and "Mobile" on a phone's (a tablet's is without, and is sent
   the pages for a tablet). An agent without them is sent pages for
   phones of twenty years ago. */
#define THREADOS_VERSION "1.0"
#define AGENT_ENGINE "AppleWebKit/605.1.15 (KHTML, like Gecko) Version/18.0"
#if defined(__aarch64__)
#define AGENT_ARCH "aarch64"
#else
#define AGENT_ARCH "x86_64"
#endif

struct tab {
    WebKitWebView *view;
    char title[96];
    double progress;
    gboolean loading;
};

static GMainLoop *loop;
static const char *eval_script;
static int frame_said;

static WPEDisplay *display;
static WPEToplevel *toplevel;
static WebKitSettings *settings;
static WebKitNetworkSession *session;

static struct tab *tabs[TABS_MAX];
static int ntabs, front;

/* The address field, while it has the keys */
static gboolean editing, replace_all;
static char typed[1024];

static gboolean pressed_on_band;

/* A touchscreen, a phone's or a tablet's, and a mobile browser on it;
   what is over the page - the tabs' cards, the menu, the history, the
   settings - scrolled so far */
static gboolean touch, mobile;
enum { SHEET_NONE, SHEET_CARDS, SHEET_MENU, SHEET_HISTORY, SHEET_SETTINGS,
       SHEET_ENGINES, SHEET_BOOKMARKS };
static int sheet;
#define cards (sheet == SHEET_CARDS)
static int cards_scroll, press_x, press_y, press_scroll;
static gboolean press_moved;

/* The toolbar hides while the page is read on down, and comes back when
   it is scrolled up or the foot of the window is tapped, as a phone's
   browser's does: a finger BAR_DRAG pixels up the page hides it, as far
   down shows it */
#define BAR_DRAG 24
static gboolean bar_hidden, tap_reveals;
static int drag_y, drag_travel;

/* A page that keeps something at its foot - a site's own bar of
   buttons, fixed to the bottom - ends above the toolbar while the
   toolbar is there, as an iPhone's Safari puts it, instead of having
   it covered; any other page goes on under the glass */
static gboolean keeps_foot;
static void foot_band(void);
static gboolean foot_watch(gpointer data);


/* The pages visited, newest first: the history (in memory - the phone
   has no disk of its own to keep it on yet) */
#define HISTORY_MAX 100
static struct visit {
    char title[96];
    char uri[512];
} history[HISTORY_MAX];
static int nhistory;

/* The pages kept to come back to, in the order they were added (in
   memory too, for now) */
#define BOOKMARKS_MAX 100
static struct visit bookmarks[BOOKMARKS_MAX];
static int nbookmarks;
static int bookmarks_back;           /* where their Done goes: the page,
                                        or the settings they were opened
                                        from */

/* The browser's settings */
static const struct engine {
    const char *name, *query;
} engines[] = {
    { "DuckDuckGo", "https://duckduckgo.com/html/?q=" },
    { "Google", "https://www.google.com/search?q=" },
    { "Bing", "https://www.bing.com/search?q=" },
    { "Brave Search", "https://search.brave.com/search?q=" },
    { "Ecosia", "https://www.ecosia.org/search?q=" },
    { "Startpage", "https://www.startpage.com/do/search?q=" },
};
#define ENGINES ((int)(sizeof(engines) / sizeof(engines[0])))
static struct {
    int engine;
    gboolean desktop_site, dark, no_js;
    gboolean plain_start;            /* new tabs without the favourites */
} prefs;

static void draw_band(void);
static void back_sync(void);
static gboolean full_screen(void);
static void bar_show(gboolean show);
static struct tab *tab_new(const char *uri, WebKitWebView *related);
static void tab_front(int i);
static void tab_close(int i);

/* --- What the tests follow ----------------------------------------- */

static void say(const char *fmt, const char *a, const char *b)
{
    printf(fmt, a ? a : "", b ? b : "");
    fflush(stdout);
}

static void evaluated(GObject *object, GAsyncResult *result, gpointer data)
{
    (void)data;
    GError *error = NULL;
    JSCValue *value = webkit_web_view_evaluate_javascript_finish(
        WEBKIT_WEB_VIEW(object), result, &error);
    if (!value) {
        say("[weft] eval failed: %s%s\n", error->message, NULL);
        g_error_free(error);
    } else {
        char *s = jsc_value_to_string(value);
        say("[weft] eval %s%s\n", s, NULL);
        g_free(s);
        g_object_unref(value);
    }
}

/* The first frame on the screen is said once: from then on the window
   shows the page */
static gboolean watch_frames(gpointer data)
{
    (void)data;
    if (!frame_said && wpe_threados_frames_shown() > 0) {
        frame_said = 1;
        say("[weft] frame shown%s%s\n", NULL, NULL);
        return G_SOURCE_REMOVE;
    }
    return G_SOURCE_CONTINUE;
}

/* --- Tabs and their pages ------------------------------------------ */

static int index_of(WebKitWebView *view)
{
    for (int i = 0; i < ntabs; i++)
        if (tabs[i]->view == view)
            return i;
    return -1;
}

/* What the address field shows of an address: nothing for a page that
   has none of its own (a new tab's) */
static const char *shown_uri(WebKitWebView *view)
{
    const char *uri = webkit_web_view_get_uri(view);
    if (!uri || !strcmp(uri, "about:blank"))
        return "";
    return uri;
}

/* A page into the history, at its top: once, however often visited */
static void remember(const char *uri, const char *title)
{
    if (!uri || !*uri || !strncmp(uri, "about:", 6) ||
        !strncmp(uri, "data:", 5))
        return;
    int i = 0;
    while (i < nhistory && strcmp(history[i].uri, uri))
        i++;
    if (i == nhistory && nhistory < HISTORY_MAX)
        nhistory++;
    if (i == HISTORY_MAX)
        i = HISTORY_MAX - 1;
    memmove(&history[1], &history[0], (size_t)i * sizeof(history[0]));
    g_strlcpy(history[0].uri, uri, sizeof(history[0].uri));
    g_strlcpy(history[0].title, title ? title : "", sizeof(history[0].title));
}

/* --- What Weft remembers from one run to the next -------------------------

   ~/.weft, one file: the bookmarks, the history and the cookies a site
   asked to keep. WebKit could keep them itself, but its store is a
   directory of databases and cache entries - far more files than TFS3
   has room for in a home - so the network session lives in memory and
   this is written when a page has loaded and when Weft ends, and given
   back to WebKit before the first page is asked for: a site one signed
   in to is signed in to still. A cookie without an expiry ends with the
   browser, as in every browser, and is not kept. With nobody's home to
   keep it in (no disk, the guest, a phone without one) Weft remembers
   nothing, as before. Two Weft windows at once: the last to save wins. */
#define STATE_MAGIC "ThreadOS Weft 1"
static char state_path[300];
static gboolean state_quitting;
static guint state_timer;

static void state_clean(char *s)
{
    for (; *s; s++)
        if (*s == '\t' || *s == '\n' || *s == '\r')
            *s = ' ';
}

static int state_has_breaks(const char *s)
{
    return s && (strchr(s, '\t') || strchr(s, '\n') || strchr(s, '\r'));
}

static void state_write(GList *cookies)
{
    FILE *f = fopen(state_path, "w");
    if (!f) {
        say("[weft] could not keep the session in %s%s\n", state_path, NULL);
        return;
    }
    fprintf(f, "%s\n", STATE_MAGIC);
    char title[96];
    for (int i = 0; i < nbookmarks; i++) {
        g_strlcpy(title, bookmarks[i].title, sizeof(title));
        state_clean(title);
        fprintf(f, "bookmark\t%s\t%s\n", bookmarks[i].uri, title);
    }
    for (int i = 0; i < nhistory; i++) {
        g_strlcpy(title, history[i].title, sizeof(title));
        state_clean(title);
        fprintf(f, "history\t%s\t%s\n", history[i].uri, title);
    }
    gint64 now = g_get_real_time() / G_USEC_PER_SEC;
    int kept = 0;
    for (GList *l = cookies; l; l = l->next) {
        SoupCookie *c = l->data;
        GDateTime *when = soup_cookie_get_expires(c);
        if (!when || g_date_time_to_unix(when) <= now)
            continue;                /* ends with the browser, or has */
        const char *domain = soup_cookie_get_domain(c);
        const char *path = soup_cookie_get_path(c);
        const char *name = soup_cookie_get_name(c);
        const char *value = soup_cookie_get_value(c);
        if (state_has_breaks(domain) || state_has_breaks(path) ||
            state_has_breaks(name) || state_has_breaks(value))
            continue;
        fprintf(f, "cookie\t%s\t%s\t%s\t%s\t%lld\t%c%c%d\n", domain,
                path ? path : "/", name, value,
                (long long)g_date_time_to_unix(when),
                soup_cookie_get_secure(c) ? 's' : '-',
                soup_cookie_get_http_only(c) ? 'h' : '-',
                (int)soup_cookie_get_same_site_policy(c));
        kept++;
    }
    fclose(f);
    printf("[weft] kept %d cookies, %d pages of history, %d bookmarks\n",
           kept, nhistory, nbookmarks);
    fflush(stdout);
}

static void state_got_cookies(GObject *object, GAsyncResult *result,
                              gpointer data)
{
    (void)data;
    GList *cookies = webkit_cookie_manager_get_all_cookies_finish(
        WEBKIT_COOKIE_MANAGER(object), result, NULL);
    state_write(cookies);
    g_list_free_full(cookies, (GDestroyNotify)soup_cookie_free);
    if (state_quitting)
        g_main_loop_quit(loop);
}

static void state_save(void)
{
    if (!state_path[0]) {
        if (state_quitting)
            g_main_loop_quit(loop);
        return;
    }
    webkit_cookie_manager_get_all_cookies(
        webkit_network_session_get_cookie_manager(session), NULL,
        state_got_cookies, NULL);
}

static gboolean state_due(gpointer data)
{
    (void)data;
    state_timer = 0;
    state_save();
    return G_SOURCE_REMOVE;
}

/* Saved a little later: a page that sets its cookies as it loads, and
   then a second one, are written once */
static void state_soon(void)
{
    if (state_path[0] && !state_timer)
        state_timer = g_timeout_add_seconds(2, state_due, NULL);
}

static gboolean quit_anyway(gpointer data)
{
    (void)data;
    g_main_loop_quit(loop);          /* the network process did not answer:
                                        what was saved last stays */
    return G_SOURCE_REMOVE;
}

/* Weft ends - what it remembers written first */
static void quit(void)
{
    if (state_quitting)
        return;
    state_quitting = TRUE;
    if (state_timer) {
        g_source_remove(state_timer);
        state_timer = 0;
    }
    state_save();
    g_timeout_add_seconds(5, quit_anyway, NULL);
}

/* ~/.weft read back: the bookmarks and the history into their lists,
   the cookies still in date as a list for WebKit */
static GList *state_read(void)
{
    gchar *text = NULL;
    if (!g_file_get_contents(state_path, &text, NULL, NULL))
        return NULL;
    GList *cookies = NULL;
    gchar **lines = g_strsplit(text, "\n", -1);
    g_free(text);
    gint64 now = g_get_real_time() / G_USEC_PER_SEC;
    if (!lines[0] || strcmp(lines[0], STATE_MAGIC)) {
        g_strfreev(lines);
        return NULL;                 /* not ours, or a later Weft's */
    }
    for (int i = 1; lines[i]; i++) {
        gchar **f = g_strsplit(lines[i], "\t", -1);
        int n = (int)g_strv_length(f);
        if (n == 3 && !strcmp(f[0], "bookmark") &&
            nbookmarks < BOOKMARKS_MAX) {
            g_strlcpy(bookmarks[nbookmarks].uri, f[1], sizeof(bookmarks[0].uri));
            g_strlcpy(bookmarks[nbookmarks].title, f[2],
                      sizeof(bookmarks[0].title));
            nbookmarks++;
        } else if (n == 3 && !strcmp(f[0], "history") &&
                   nhistory < HISTORY_MAX) {
            g_strlcpy(history[nhistory].uri, f[1], sizeof(history[0].uri));
            g_strlcpy(history[nhistory].title, f[2], sizeof(history[0].title));
            nhistory++;
        } else if (n == 7 && !strcmp(f[0], "cookie")) {
            gint64 when = g_ascii_strtoll(f[5], NULL, 10);
            if (when > now && strlen(f[6]) >= 3) {
                SoupCookie *c = soup_cookie_new(f[3], f[4], f[1], f[2], -1);
                GDateTime *d = g_date_time_new_from_unix_utc(when);
                soup_cookie_set_expires(c, d);
                g_date_time_unref(d);
                soup_cookie_set_secure(c, f[6][0] == 's');
                soup_cookie_set_http_only(c, f[6][1] == 'h');
                soup_cookie_set_same_site_policy(
                    c, (SoupSameSitePolicy)(f[6][2] - '0'));
                cookies = g_list_prepend(cookies, c);
            }
        }
        g_strfreev(f);
    }
    g_strfreev(lines);
    return g_list_reverse(cookies);
}

static void load_changed(WebKitWebView *view, WebKitLoadEvent event,
                         gpointer data)
{
    struct tab *t = data;
    const char *uri = webkit_web_view_get_uri(view);
    t->loading = event != WEBKIT_LOAD_FINISHED;
    if (event == WEBKIT_LOAD_COMMITTED) {
        say("[weft] load committed %s%s\n", uri, NULL);
        if (mobile && tabs[front] == t)
            bar_show(TRUE);
    } else if (event == WEBKIT_LOAD_FINISHED) {
        say("[weft] load finished %s%s\n", uri, NULL);
        remember(uri, t->title);
        state_soon();
        if (mobile && tabs[front] == t)
            foot_watch(NULL);
        if (eval_script && index_of(view) == 0)
            webkit_web_view_evaluate_javascript(view, eval_script, -1, NULL,
                                                NULL, NULL, evaluated, NULL);
    }
    draw_band();
}

static gboolean load_failed(WebKitWebView *view, WebKitLoadEvent event,
                            const char *uri, GError *error, gpointer data)
{
    (void)view;
    (void)event;
    (void)data;
    say("[weft] load failed %s: %s\n", uri, error->message);
    return FALSE;                    /* WebKit shows its error page */
}

static void title_changed(WebKitWebView *view, GParamSpec *pspec,
                          gpointer data)
{
    (void)pspec;
    struct tab *t = data;
    const char *title = webkit_web_view_get_title(view);
    g_strlcpy(t->title, title && *title ? title : "", sizeof(t->title));
    /* a page names itself after it has loaded: its visit takes it */
    const char *uri = webkit_web_view_get_uri(view);
    for (int i = 0; uri && i < nhistory; i++)
        if (!strcmp(history[i].uri, uri))
            g_strlcpy(history[i].title, t->title, sizeof(history[i].title));
    if (title && *title)
        say("[weft] title %s%s\n", title, NULL);
    if (index_of(view) == front)
        wpe_toplevel_set_title(toplevel, *t->title ? t->title : "Weft");
    draw_band();
}

static void progress_changed(WebKitWebView *view, GParamSpec *pspec,
                             gpointer data)
{
    (void)pspec;
    struct tab *t = data;
    t->progress = webkit_web_view_get_estimated_load_progress(view);
    if (index_of(view) == front)
        draw_band();
}

static void uri_changed(WebKitWebView *view, GParamSpec *pspec,
                        gpointer data)
{
    (void)pspec;
    (void)data;
    if (index_of(view) == front && !editing)
        draw_band();
}

/* window.close() from the page: its tab goes */
static void page_closed(WebKitWebView *view, gpointer data)
{
    (void)data;
    int i = index_of(view);
    if (i >= 0)
        tab_close(i);
}

/* A link or a script that opens a new window: a new tab, related to
   this one (the same session, and window.opener), which WebKit loads */
static void new_tab_ready(WebKitWebView *view, gpointer data)
{
    (void)data;
    int i = index_of(view);
    if (i >= 0)
        tab_front(i);
}

static WebKitWebView *page_wants_window(WebKitWebView *view,
                                        WebKitNavigationAction *action,
                                        gpointer data)
{
    (void)action;
    (void)data;
    struct tab *t = tab_new(NULL, view);
    if (!t)
        return NULL;
    g_signal_connect(t->view, "ready-to-show", G_CALLBACK(new_tab_ready),
                     NULL);
    return t->view;
}

static const char start_plain[] =
    "<!doctype html><html><head><meta charset=utf-8><title>New tab</title>"
    "<style>:root{color-scheme:light dark}body{margin:0;height:100vh;"
    "display:flex;align-items:center;justify-content:center;"
    "font-family:sans-serif;color:#555;background:#f4f4f6}"
    "@media (prefers-color-scheme:dark){body{color:#aeb6cc;"
    "background:#101218}}h1{font-weight:normal;font-size:28px;margin:0}"
    "p{margin:8px 0 0;font-size:13px;text-align:center}</style></head>"
    "<body><div><h1>Weft</h1><p>Type an address or words above</p>"
    "</div></body></html>";

/* A new tab's page: the bookmarks as a phone's browser shows its
   favourites, a tile each with the site's first letter, in rows of
   squares (t_arm64weft.py finds the tiles by their colour, START_TILE) -
   or, with none kept or the setting off, a word on what to do */
#define START_TILE "#0a84ff"
static char *start_page(void)
{
    if (!nbookmarks || prefs.plain_start)
        return g_strdup(start_plain);
    GString *g = g_string_new(
        "<!doctype html><html><head><meta charset=utf-8>"
        "<title>New tab</title><style>:root{color-scheme:light dark}"
        "body{margin:0;font-family:sans-serif;background:#f2f2f7;"
        "color:#1c1c1e}@media (prefers-color-scheme:dark){body{"
        "background:#101218;color:#fff}}"
        "h2{margin:0;padding:24px 20px 0;height:56px;box-sizing:border-box;"
        "font-size:22px;line-height:32px}"
        ".g{display:grid;grid-template-columns:repeat(auto-fill,"
        "minmax(76px,1fr));gap:16px 8px;padding:12px 16px}"
        "a{color:inherit;text-decoration:none;text-align:center;"
        "font-size:12px;min-width:0}"
        ".t{width:60px;height:60px;margin:0 auto 6px;border-radius:16px;"
        "background:" START_TILE ";color:#fff;display:flex;"
        "align-items:center;justify-content:center;font-size:26px;"
        "font-weight:600}span{display:block;overflow:hidden;"
        "text-overflow:ellipsis;white-space:nowrap}</style></head>"
        "<body><h2>Favourites</h2><div class=g>");
    for (int i = 0; i < nbookmarks; i++) {
        /* the site's first letter: its host's, past "www." */
        const char *host = strstr(bookmarks[i].uri, "://");
        host = host ? host + 3 : bookmarks[i].uri;
        if (!strncmp(host, "www.", 4))
            host += 4;
        char letter[2] = { g_ascii_toupper(*host ? *host : '?'), 0 };
        char *href = g_markup_escape_text(bookmarks[i].uri, -1);
        char *name = g_markup_escape_text(*bookmarks[i].title
                                          ? bookmarks[i].title : host, -1);
        char *mark = g_markup_escape_text(letter, -1);
        g_string_append_printf(g, "<a href=\"%s\"><div class=t>%s</div>"
                               "<span>%s</span></a>", href, mark, name);
        g_free(href);
        g_free(name);
        g_free(mark);
    }
    g_string_append(g, "</div></body></html>");
    return g_string_free(g, FALSE);
}

/* What plays, for the system's own play and pause (the island on the
   PC, the shade on the phone): the first tab that sounds, or the one
   the system paused, which it can start again */
static struct tab *np_tab;
static gboolean np_paused;
/* Which of the page's media the system paused, as their places among
   its video and audio elements ("0,2"): kept here, not in the page - a
   script world's globals do not outlive the call that set them - and
   given back to the call that plays them again */
static char np_which[128];


static void np_say(void)
{
    struct tab *t = NULL;
    int state = NOW_NONE;
    for (int i = 0; i < ntabs && !t; i++)
        if (webkit_web_view_is_playing_audio(tabs[i]->view))
            t = tabs[i];
    if (t) {
        np_tab = t;
        np_paused = FALSE;
        state = NOW_PLAYING;
    } else if (np_tab && np_paused) {
        t = np_tab;
        state = NOW_PAUSED;
    } else {
        np_tab = NULL;
        np_which[0] = 0;
    }
    wpe_threados_toplevel_now_playing(toplevel, state, t ? t->title : "");
    say("[weft] now playing: %s%s\n", state == NOW_PLAYING ? "playing"
        : state == NOW_PAUSED ? "paused" : "nothing", NULL);
}

/* The system's play or pause: what the tab plays is paused, and those
   are what play again - kept in a world of Weft's own, apart from the
   page's scripts, which see only their media pause and play */
static void np_done(GObject *object, GAsyncResult *result, gpointer data)
{
    gboolean pause = GPOINTER_TO_INT(data);
    const char *what = pause ? "pause" : "play";
    GError *error = NULL;
    JSCValue *value = webkit_web_view_call_async_javascript_function_finish(
        WEBKIT_WEB_VIEW(object), result, &error);
    if (!value) {
        say("[weft] %s from the system failed: %s\n", what,
            error ? error->message : "?");
        g_clear_error(&error);
        return;
    }
    char *got = jsc_value_to_string(value);
    int n = 0;
    if (pause) {
        g_strlcpy(np_which, got, sizeof(np_which));
        for (const char *c = np_which; *c; c++)
            n += c == np_which || *c == ',';
    } else {
        n = atoi(got);
    }
    char count[16];
    snprintf(count, sizeof(count), "%d", n);
    say("[weft] %s from the system: %s media\n", what, count);
    g_free(got);
    g_object_unref(value);
}

static void np_control(int what)
{
    if (!np_tab)
        return;
    np_paused = what == WEV_MEDIA_PAUSE;
    /* play() as a person's click would - the call counts as one, which
       a page's sound needs - and its promise waited for, so that a
       refusal is heard of */
    const char *js = np_paused
        ? "const all = [...document.querySelectorAll('video, audio')]; "
          "const p = all.filter(m => !m.paused); p.forEach(m => m.pause()); "
          "return p.map(m => all.indexOf(m)).join(',');"
        : "const all = [...document.querySelectorAll('video, audio')]; "
          "const p = which.split(',').filter(i => i).map(i => all[+i])"
          ".filter(m => m); await Promise.all(p.map(m => m.play())); "
          "return String(p.length);";
    GVariantDict args;
    g_variant_dict_init(&args, NULL);
    g_variant_dict_insert(&args, "which", "s", np_paused ? "" : np_which);
    if (!np_paused)
        np_which[0] = 0;
    say("[weft] %s from the system%s\n", np_paused ? "pause" : "play", NULL);
    webkit_web_view_call_async_javascript_function(np_tab->view, js, -1,
        g_variant_dict_end(&args), "weft", NULL, NULL, np_done,
        GINT_TO_POINTER(np_paused));
}

/* A tab began or stopped sounding: its speaker comes or goes */
static void sound_changed(WebKitWebView *view, GParamSpec *pspec,
                          gpointer data)
{
    (void)pspec;
    (void)data;
    printf("[weft] sound %s\n", webkit_web_view_is_playing_audio(view)
                                ? "playing" : "stopped");
    fflush(stdout);
    draw_band();
    np_say();
}

/* Into full screen or out of it: the band goes, or comes back */
static void state_changed(WPEView *view, WPEToplevelState previous,
                          gpointer data)
{
    (void)view;
    (void)data;
    gboolean was = (previous & WPE_TOPLEVEL_STATE_FULLSCREEN) != 0;
    if (was == full_screen())
        return;
    say("[weft] full screen %s%s\n", full_screen() ? "on" : "off", NULL);
    draw_band();
}

static struct tab *tab_new(const char *uri, WebKitWebView *related)
{
    if (ntabs == TABS_MAX)
        return NULL;
    struct tab *t = g_new0(struct tab, 1);
    /* A related view shares its parent's session; naming one as well
       would be two answers to one question */
    t->view = WEBKIT_WEB_VIEW(related
        ? g_object_new(WEBKIT_TYPE_WEB_VIEW, "display", display,
                       "settings", settings, "related-view", related, NULL)
        : g_object_new(WEBKIT_TYPE_WEB_VIEW, "display", display,
                       "settings", settings, "network-session", session,
                       NULL));
    g_signal_connect(t->view, "load-changed", G_CALLBACK(load_changed), t);
    g_signal_connect(t->view, "load-failed", G_CALLBACK(load_failed), t);
    g_signal_connect(t->view, "notify::title", G_CALLBACK(title_changed), t);
    g_signal_connect(t->view, "notify::is-playing-audio",
                     G_CALLBACK(sound_changed), t);
    g_signal_connect(t->view, "notify::is-muted", G_CALLBACK(sound_changed),
                     t);
    g_signal_connect(t->view, "notify::estimated-load-progress",
                     G_CALLBACK(progress_changed), t);
    g_signal_connect(t->view, "notify::uri", G_CALLBACK(uri_changed), t);
    g_signal_connect(t->view, "close", G_CALLBACK(page_closed), t);
    g_signal_connect(webkit_web_view_get_wpe_view(t->view),
                     "toplevel-state-changed", G_CALLBACK(state_changed), t);
    g_signal_connect(t->view, "create", G_CALLBACK(page_wants_window), t);
    tabs[ntabs++] = t;
    if (uri) {
        webkit_web_view_load_uri(t->view, uri);
    } else if (!related) {
        char *html = start_page();
        webkit_web_view_load_html(t->view, html, NULL);
        g_free(html);
    }
    return t;
}

static void tab_front(int i)
{
    if (i < 0 || i >= ntabs)
        return;
    if (front < ntabs && front != i)
        wpe_view_set_toplevel(webkit_web_view_get_wpe_view(tabs[front]->view),
                              NULL);
    front = i;
    wpe_view_set_toplevel(webkit_web_view_get_wpe_view(tabs[i]->view),
                          toplevel);
    wpe_toplevel_set_title(toplevel, *tabs[i]->title ? tabs[i]->title : "Weft");
    editing = FALSE;
    char n[16], count[16];
    g_snprintf(n, sizeof(n), "%d", i + 1);
    g_snprintf(count, sizeof(count), "%d", ntabs);
    say("[weft] tab %s of %s\n", n, count);
    foot_band();                     /* the toolbar over this view too */
    draw_band();
}

static void tab_close(int i)
{
    if (i < 0 || i >= ntabs)
        return;
    if (ntabs == 1) {                /* the last tab: the window goes */
        quit();
        return;
    }
    struct tab *t = tabs[i];
    wpe_view_set_toplevel(webkit_web_view_get_wpe_view(t->view), NULL);
    memmove(&tabs[i], &tabs[i + 1], (size_t)(ntabs - i - 1) * sizeof(tabs[0]));
    ntabs--;
    if (np_tab == t) {               /* what played closed with it */
        np_tab = NULL;
        np_say();
    }
    g_signal_handlers_disconnect_by_data(t->view, t);
    g_object_unref(t->view);
    g_free(t);
    /* The one in front stays in front; closing it brings its right-hand
       neighbour, or the last tab */
    if (i < front)
        front--;
    else if (i == front) {
        front = MIN(i, ntabs - 1);
        wpe_view_set_toplevel(
            webkit_web_view_get_wpe_view(tabs[front]->view), toplevel);
    }
    tab_front(front);
}

/* --- The address field --------------------------------------------- */

/* What was typed, as an address: one with a scheme as it is, a host
   (it has a dot or a port, and no spaces) with http://, anything else
   looked up */
static char *address_of(const char *s)
{
    while (*s == ' ')
        s++;
    if (!*s)
        return NULL;
    if (strstr(s, "://") || !strncmp(s, "about:", 6) ||
        !strncmp(s, "data:", 5))
        return g_strdup(s);
    if (!strchr(s, ' ') && (strchr(s, '.') || strchr(s, ':') ||
                            !strncmp(s, "localhost", 9)))
        return g_strconcat("http://", s, NULL);
    char *q = g_uri_escape_string(s, NULL, FALSE);
    char *uri = g_strconcat(engines[prefs.engine].query, q, NULL);
    g_free(q);
    return uri;
}

static void address_go(void)
{
    char *uri = address_of(typed);
    editing = FALSE;
    if (uri) {
        say("[weft] go %s%s\n", uri, NULL);
        webkit_web_view_load_uri(tabs[front]->view, uri);
        g_free(uri);
    }
    draw_band();
}

static void address_edit(void)
{
    editing = TRUE;
    replace_all = TRUE;              /* the first key replaces it all */
    g_strlcpy(typed, shown_uri(tabs[front]->view), sizeof(typed));
    draw_band();
}

/* One byte the desktop typed into the field: UTF-8 bytes are kept as
   they come (a Polish letter is two), backspace takes a whole
   character */
static void address_key(unsigned char c)
{
    size_t n = strlen(typed);
    if (c == '\n' || c == '\r') {
        address_go();
        return;
    }
    if (c == 0x1B) {                 /* Esc: as it was */
        editing = FALSE;
        draw_band();
        return;
    }
    if (replace_all && (c == '\b' || c >= 0x20)) {
        typed[0] = 0;
        n = 0;
        replace_all = FALSE;
        if (c == '\b') {
            draw_band();
            return;
        }
    }
    if (c == '\b') {
        while (n > 0 && ((unsigned char)typed[n - 1] & 0xC0) == 0x80)
            n--;
        if (n > 0)
            n--;
        typed[n] = 0;
    } else if (c >= 0x20 && c != 0x7F && n + 1 < sizeof(typed)) {
        typed[n] = (char)c;
        typed[n + 1] = 0;
    }
    draw_band();
}

/* --- The band ------------------------------------------------------ */

static int win_w(void)
{
    int w, h;
    wpe_threados_toplevel_size(toplevel, &w, &h);
    return w;
}

static int tab_width(void)
{
    int room = win_w() - PLUS_W - 8;
    int w = ntabs ? room / ntabs : TAB_W;
    return MIN(w, TAB_W);
}

/* A tab whose page plays sound, or has been muted, wears a speaker:
   a click on it mutes the page, or lets it be heard again - as a
   desktop browser's tabs do, so a tab somewhere behind the others can
   be found and silenced without hunting through them */
static gboolean tab_sounds(int i)
{
    return webkit_web_view_is_playing_audio(tabs[i]->view) ||
           webkit_web_view_get_is_muted(tabs[i]->view);
}

static void speaker_glyph(int win, int x, int y, gboolean muted,
                          uint32_t rgb)
{
    /* in a SOUND_W x SOUND_W box: the body, the cone, then waves or a
       cross */
    ud_fill(win, x + 2, y + 6, 4, 6, rgb);
    ud_line(win, x + 6, y + 6, x + 10, y + 2, 1, rgb);
    ud_line(win, x + 6, y + 11, x + 10, y + 15, 1, rgb);
    ud_line(win, x + 10, y + 2, x + 10, y + 15, 1, rgb);
    if (muted) {
        ud_line(win, x + 12, y + 6, x + 16, y + 11, 1, rgb);
        ud_line(win, x + 16, y + 6, x + 12, y + 11, 1, rgb);
    } else {
        ud_line(win, x + 13, y + 6, x + 13, y + 11, 1, rgb);
        ud_line(win, x + 16, y + 4, x + 16, y + 13, 1, rgb);
    }
}

static void cross(int win, int x, int y, int d, uint32_t rgb)
{
    ud_line(win, x, y, x + d, y + d, 1, rgb);
    ud_line(win, x + d, y, x, y + d, 1, rgb);
}

static void arrow(int win, int x, int y, int left, uint32_t rgb)
{
    /* a chevron in a BTN_W x BAR_H button */
    int cx = x + BTN_W / 2, cy = y + BAR_H / 2, d = 6;
    int tip = left ? cx - d / 2 : cx + d / 2;
    int back = left ? cx + d / 2 : cx - d / 2;
    ud_line(win, back, cy - d, tip, cy, 2, rgb);
    ud_line(win, tip, cy, back, cy + d, 2, rgb);
}

static void draw_mobile(void);

/* A page's video full screen (its player's button): the page has the
   whole of it, no band and no toolbar */
static gboolean full_screen(void)
{
    return (wpe_toplevel_get_state(toplevel) & WPE_TOPLEVEL_STATE_FULLSCREEN)
           != 0;
}

static void draw_band(void)
{
    int win = wpe_threados_toplevel_window(toplevel);
    if (win < 0 || !ntabs)
        return;
    back_sync();
    if (full_screen())
        return;
    if (mobile) {
        draw_mobile();
        return;
    }
    int w = win_w();
    struct ud_look l;
    ud_look(&l);

    /* The tabs */
    ud_fill(win, 0, 0, w, TAB_H, l.line);
    int tw = tab_width();
    for (int i = 0; i < ntabs; i++) {
        int x = 4 + i * tw;
        uint32_t bg = i == front ? l.bg : l.row;
        ud_round(win, x, 3, tw - 2, TAB_H - 3, 6, bg);
        ud_fill(win, x, TAB_H - 6, tw - 2, 6, bg);
        const char *title = *tabs[i]->title ? tabs[i]->title
                          : *shown_uri(tabs[i]->view) ? shown_uri(tabs[i]->view)
                          : "New tab";
        int sound = tab_sounds(i) ? SOUND_W : 0;
        ud_clip(win, x + 8, 3, tw - 10 - CLOSE_W - sound, TAB_H - 3);
        ud_text(win, x + 8, ud_baseline(3, TAB_H - 3, UD_PX), title,
                i == front ? l.text : l.dim, UD_SANS, UD_PX);
        ud_unclip(win);
        if (sound)
            speaker_glyph(win, x + tw - 2 - CLOSE_W - SOUND_W,
                          3 + (TAB_H - 3 - SOUND_W) / 2,
                          webkit_web_view_get_is_muted(tabs[i]->view),
                          i == front ? l.text : l.dim);
        cross(win, x + tw - 2 - CLOSE_W + 5, 3 + (TAB_H - 3) / 2 - 3, 6,
              l.dim);
    }
    int px = 4 + ntabs * tw + 4;             /* the new-tab button */
    ud_line(win, px + 7, TAB_H / 2 + 1, px + 17, TAB_H / 2 + 1, 2, l.text);
    ud_line(win, px + 12, TAB_H / 2 - 4, px + 12, TAB_H / 2 + 6, 2, l.text);

    /* The toolbar */
    WebKitWebView *v = tabs[front]->view;
    ud_fill(win, 0, TAB_H, w, BAR_H, l.bg);
    arrow(win, BTN_X, TAB_H, 1,
          webkit_web_view_can_go_back(v) ? l.text : l.line);
    arrow(win, BTN_X + BTN_STEP, TAB_H, 0,
          webkit_web_view_can_go_forward(v) ? l.text : l.line);
    int rx = BTN_X + 2 * BTN_STEP + BTN_W / 2, ry = TAB_H + BAR_H / 2;
    if (tabs[front]->loading) {
        cross(win, rx - 5, ry - 5, 10, l.text);     /* stop */
    } else {
        ud_ring(win, rx - 7, ry - 7, 14, 14, 7, l.text);   /* reload */
        ud_fill(win, rx + 2, ry - 8, 6, 6, l.bg);
        ud_line(win, rx + 2, ry - 7, rx + 7, ry - 7, 2, l.text);
        ud_line(win, rx + 7, ry - 7, rx + 7, ry - 2, 2, l.text);
    }

    int ax = ADDR_X, ay = TAB_H + (BAR_H - ADDR_H) / 2;
    int aw = w - ADDR_X - 8;
    ud_round(win, ax, ay, aw, ADDR_H, 6, l.field);
    ud_ring(win, ax, ay, aw, ADDR_H, 6, editing ? l.accent : l.line);
    const char *text = editing ? typed : shown_uri(v);
    int tx = ax + 10, room = aw - 20;
    int width = ud_width(text, UD_SANS, UD_PX);
    if (width > room)
        tx -= width - room;              /* the end of it, where one types */
    ud_clip(win, ax + 6, ay, aw - 12, ADDR_H);
    if (editing && replace_all && *text) {
        ud_fill(win, ax + 8, ay + 4, MIN(width, room) + 4, ADDR_H - 8,
                l.accent);
        ud_text(win, tx, ud_baseline(ay, ADDR_H, UD_PX), text, l.on_accent,
                UD_SANS, UD_PX);
    } else {
        int end = ud_text(win, tx, ud_baseline(ay, ADDR_H, UD_PX), text,
                          l.text, UD_SANS, UD_PX);
        if (editing)
            ud_fill(win, *text ? end + 1 : tx, ay + 5, 1, ADDR_H - 10,
                    l.text);
    }
    ud_unclip(win);

    /* How far the page has loaded */
    ud_fill(win, 0, TAB_H + BAR_H, w, PROG_H, l.line);
    if (tabs[front]->loading)
        ud_fill(win, 0, TAB_H + BAR_H, (int)(w * tabs[front]->progress),
                PROG_H, l.accent);
}

static void band_click(int x, int y, int middle)
{
    if (y < TAB_H) {
        int tw = tab_width();
        int i = (x - 4) / tw;
        if (x >= 4 && i < ntabs) {
            int close_x = 4 + i * tw + tw - 2 - CLOSE_W;
            if (middle || x >= close_x) {
                tab_close(i);
            } else if (tab_sounds(i) && x >= close_x - SOUND_W) {
                gboolean mute = !webkit_web_view_get_is_muted(tabs[i]->view);
                webkit_web_view_set_is_muted(tabs[i]->view, mute);
                printf("[weft] tab %d %s\n", i + 1, mute ? "muted" : "heard");
                fflush(stdout);
                draw_band();
            } else {
                tab_front(i);
            }
            return;
        }
        int px = 4 + ntabs * tw + 4;
        if (!middle && x >= px && x < px + PLUS_W) {
            tab_new(NULL, NULL);
            tab_front(ntabs - 1);
            address_edit();
        }
        return;
    }
    if (middle)
        return;
    WebKitWebView *v = tabs[front]->view;
    if (x >= ADDR_X) {
        address_edit();
        return;
    }
    editing = FALSE;
    if (x >= BTN_X && x < BTN_X + BTN_W)
        webkit_web_view_go_back(v);
    else if (x >= BTN_X + BTN_STEP && x < BTN_X + BTN_STEP + BTN_W)
        webkit_web_view_go_forward(v);
    else if (x >= BTN_X + 2 * BTN_STEP && x < BTN_X + 2 * BTN_STEP + BTN_W) {
        if (tabs[front]->loading)
            webkit_web_view_stop_loading(v);
        else
            webkit_web_view_reload(v);
    }
    draw_band();
}

/* --- On a touchscreen ------------------------------------------------ */

static int win_h(void)
{
    int w, h;
    wpe_threados_toplevel_size(toplevel, &w, &h);
    return h;
}

/* An address as a phone's browser shows it: no scheme, no "www.", no
   lone "/" after the host */
static const char *short_uri(const char *uri, char *out, size_t room)
{
    const char *s = strstr(uri, "://");
    s = s ? s + 3 : uri;
    if (!strncmp(s, "www.", 4))
        s += 4;
    g_strlcpy(out, s, room);
    char *slash = strchr(out, '/');
    if (slash && !slash[1])
        *slash = 0;
    return out;
}

static void chevron(int win, int cx, int cy, int left, uint32_t rgb)
{
    int d = 7;
    int tip = left ? cx - d / 2 : cx + d / 2;
    int back = left ? cx + d / 2 : cx - d / 2;
    ud_line(win, back, cy - d, tip, cy, 32, rgb);
    ud_line(win, tip, cy, back, cy + d, 32, rgb);
}

/* As many columns as the width has room for, two at least */
static int card_cols(void)
{
    return MAX(2, (win_w() - M_GAP) / (M_CARD_W + M_GAP));
}

static void card_box(int i, int *x, int *y, int *w)
{
    int n = card_cols();
    int cw = (win_w() - (n + 1) * M_GAP) / n;
    *x = M_GAP + (i % n) * (cw + M_GAP);
    *y = M_HEAD_H + (i / n) * (M_CARD_H + M_GAP) - cards_scroll;
    *w = cw;
}

static int cards_room(void)
{
    int rows = (ntabs + card_cols() - 1) / card_cols();
    int all = rows * (M_CARD_H + M_GAP);
    int room = win_h() - M_HEAD_H - M_BOT_H;
    return all > room ? all - room : 0;
}

static void draw_cards(int win, const struct ud_look *l)
{
    int w = win_w(), h = win_h();
    ud_fill(win, 0, 0, w, h, l->line);
    for (int i = 0; i < ntabs; i++) {
        int x, y, cw;
        card_box(i, &x, &y, &cw);
        if (y + M_CARD_H <= M_HEAD_H || y >= h - M_BOT_H)
            continue;
        if (i == front)
            ud_round(win, x - 3, y - 3, cw + 6, M_CARD_H + 6, 14, l->accent);
        ud_round(win, x, y, cw, M_CARD_H, 12, l->bg);
        const char *title = *tabs[i]->title ? tabs[i]->title
                          : *shown_uri(tabs[i]->view) ? shown_uri(tabs[i]->view)
                          : "New tab";
        ud_clip(win, x + 10, y, cw - 40, M_CARD_BAR);
        ud_text(win, x + 10, ud_baseline(y, M_CARD_BAR, UD_PX), title,
                l->text, UD_BOLD, UD_PX);
        ud_unclip(win);
        ud_line(win, x + cw - 22, y + M_CARD_BAR / 2 - 5, x + cw - 12,
                y + M_CARD_BAR / 2 + 5, 24, l->dim);
        ud_line(win, x + cw - 12, y + M_CARD_BAR / 2 - 5, x + cw - 22,
                y + M_CARD_BAR / 2 + 5, 24, l->dim);
        int tx = x + 4, ty = y + M_CARD_BAR, tw = cw - 8;
        int th = M_CARD_H - M_CARD_BAR - 4;
        if (!wpe_threados_thumbnail(toplevel,
                                    webkit_web_view_get_wpe_view(tabs[i]->view),
                                    tx, ty, tw, th))
            ud_fill(win, tx, ty, tw, th, l->field);
    }
    /* the heading and the toolbar over whatever scrolled under them */
    ud_fill(win, 0, 0, w, M_HEAD_H, l->line);
    char head[32];
    g_snprintf(head, sizeof(head), ntabs == 1 ? "%d tab" : "%d tabs", ntabs);
    ud_text(win, M_GAP + 4, ud_baseline(0, M_HEAD_H, 17), head, l->text,
            UD_BOLD, 17);
    int y0 = h - M_BOT_H;
    ud_fill(win, 0, y0, w, M_BOT_H, l->bg);
    ud_fill(win, 0, y0, w, 1, l->line);
    int cy = y0 + M_BOT_H / 2;
    ud_line(win, w / 2 - 9, cy, w / 2 + 9, cy, 32, l->text);
    ud_line(win, w / 2, cy - 9, w / 2, cy + 9, 32, l->text);
    int dw = ud_width("Done", UD_BOLD, M_TEXT_PX);
    ud_text(win, w - M_GAP - 8 - dw, ud_baseline(y0, M_BOT_H, M_TEXT_PX),
            "Done", l->accent, UD_BOLD, M_TEXT_PX);
}

/* The floating toolbar: a pill at the bottom, over the page; the
   address being typed in one at the top (t_arm64weft.py reads these) */
#define G_BAR_H    52
#define G_BAR_GAP  10        /* from the window's bottom */
#define G_BAR_SIDE 12        /* ... and its sides */
#define G_BAR_MAXW 560       /* no wider on a tablet */
#define G_FIELD_Y  8
#define G_FIELD_H  44

static void bar_box(int *x, int *y, int *w, int *h)
{
    int bw = MIN(win_w() - 2 * G_BAR_SIDE, G_BAR_MAXW);
    *x = (win_w() - bw) / 2;
    *y = win_h() - G_BAR_GAP - G_BAR_H;
    *w = bw;
    *h = G_BAR_H;
}

static void field_box(int *x, int *y, int *w, int *h)
{
    *x = G_BAR_SIDE;
    *y = G_FIELD_Y;
    *w = win_w() - 2 * G_BAR_SIDE;
    *h = G_FIELD_H;
}

/* The toolbar's buttons' middles: back and forward at its left, the
   tabs and the menu at its right; the address between them */
#define BTN_BACK   0
#define BTN_FWD    1
#define BTN_TABS   2
#define BTN_MENU   3
static int bar_button(int i)
{
    int x, y, w, h;
    bar_box(&x, &y, &w, &h);
    switch (i) {
    case BTN_BACK: return x + 28;
    case BTN_FWD:  return x + 64;
    case BTN_TABS: return x + w - 74;
    default:       return x + w - 30;
    }
}

static int inside(int px, int py, int x, int y, int w, int h)
{
    return px >= x && px < x + w && py >= y && py < y + h;
}

/* The toolbar over the page, in the system's look (WD_GLASS: Liquid
   Glass, matte or solid as the phone's Settings say), its ink dark or
   light as the glass came out over what is under it */
static void draw_overlay(gpointer data)
{
    (void)data;
    int win = wpe_threados_toplevel_window(toplevel);
    struct ud_look l;
    ud_look(&l);
    int x, y, w, h;
    if (editing) {
        field_box(&x, &y, &w, &h);
        int lum = ud_glass(win, x, y, w, h, h / 2);
        uint32_t ink = lum > 150 ? 0x1C1C1E : 0xFFFFFF;
        int tx = x + 18, room = w - 36;
        int width = ud_width(typed, UD_SANS, M_TEXT_PX);
        if (width > room)
            tx -= width - room;
        ud_clip(win, x + 14, y, w - 28, h);
        int end = ud_text(win, tx, ud_baseline(y, h, M_TEXT_PX), typed, ink,
                          UD_SANS, M_TEXT_PX);
        ud_fill(win, *typed ? end + 1 : tx, y + 11, 2, h - 22, l.accent);
        ud_unclip(win);
        return;
    }
    bar_box(&x, &y, &w, &h);
    WebKitWebView *v = tabs[front]->view;
    int lum = ud_glass(win, x, y, w, h, h / 2);
    int light = lum > 150;
    uint32_t ink = light ? 0x1C1C1E : 0xFFFFFF;
    uint32_t off = light ? 0xB0B0B8 : 0x6E6E76;
    int cy = y + h / 2;
    chevron(win, bar_button(BTN_BACK), cy, 1,
            webkit_web_view_can_go_back(v) ? ink : off);
    chevron(win, bar_button(BTN_FWD), cy, 0,
            webkit_web_view_can_go_forward(v) ? ink : off);
    /* the address: the site alone, in the middle, as a phone's
       browser shows it - the whole address comes when it is tapped */
    char shown[256];
    const char *text = short_uri(shown_uri(v), shown, sizeof(shown));
    char *slash = strchr(shown, '/');
    if (slash)
        *slash = 0;
    int ax = bar_button(BTN_FWD) + 22, aw = bar_button(BTN_TABS) - 22 - ax;
    const char *label = *text ? text : "Search or address";
    /* a name longer than the room ends in an ellipsis, not cut off */
    char fit[256];
    if (ud_width(label, UD_BOLD, M_TEXT_PX) > aw) {
        size_t n = strlen(label);
        if (n > sizeof(fit) - 4)
            n = sizeof(fit) - 4;
        memcpy(fit, label, n);
        do {
            while (n > 1 && ((unsigned char)fit[n - 1] & 0xC0) == 0x80)
                n--;                 /* (a whole character at a time) */
            n--;
            memcpy(fit + n, "\xE2\x80\xA6", 4);
        } while (n > 1 && ud_width(fit, UD_BOLD, M_TEXT_PX) > aw);
        label = fit;
    }
    int tw = ud_width(label, UD_BOLD, M_TEXT_PX);
    ud_clip(win, ax, y, aw, h);
    ud_text(win, ax + (tw < aw ? (aw - tw) / 2 : 0),
            ud_baseline(y, h, M_TEXT_PX), label, *text ? ink : off,
            UD_BOLD, M_TEXT_PX);
    ud_unclip(win);
    /* the tabs, counted */
    int bx = bar_button(BTN_TABS);
    ud_ring(win, bx - 11, cy - 11, 22, 22, 6, ink);
    ud_ring(win, bx - 10, cy - 10, 20, 20, 5, ink);
    char count[8];
    g_snprintf(count, sizeof(count), "%d", ntabs);
    ud_text_mid(win, bx - 11, cy - 11, 22, 22, count, ink, UD_BOLD, 12);
    /* the menu */
    int mx = bar_button(BTN_MENU);
    for (int i = -1; i <= 1; i++)
        ud_disc(win, mx - 2, cy + i * 7 - 2, 5, ink);
    /* how far the page has loaded, along the pill's foot */
    if (tabs[front]->loading)
        ud_fill(win, x + h / 2, y + h - 4,
                (int)((w - h) * tabs[front]->progress), 2, l.accent);
}

static void draw_menu(int win, const struct ud_look *l);
static void draw_history(int win, const struct ud_look *l);
static void draw_bookmarks(int win, const struct ud_look *l);
static void draw_settings(int win, const struct ud_look *l);
static void draw_engines(int win, const struct ud_look *l);

static void draw_mobile(void)
{
    int win = wpe_threados_toplevel_window(toplevel);
    struct ud_look l;
    ud_look(&l);
    /* The address being typed: the phone's keyboard comes up for it */
    static gboolean keyboard;
    if (editing != keyboard) {
        keyboard = editing;
        win_keyboard(win, keyboard);
    }
    switch (sheet) {
    case SHEET_CARDS:    draw_cards(win, &l); return;
    case SHEET_MENU:     draw_menu(win, &l); return;
    case SHEET_HISTORY:  draw_history(win, &l); return;
    case SHEET_SETTINGS: draw_settings(win, &l); return;
    case SHEET_ENGINES:  draw_engines(win, &l); return;
    case SHEET_BOOKMARKS: draw_bookmarks(win, &l); return;
    }
    /* The page whole, and over it the floating toolbar - or, while an
       address is typed, its field at the top, above the keyboard. A
       hidden toolbar is the page again where it was. */
    static gboolean was_hidden;
    if (bar_hidden && !editing) {
        wpe_threados_toplevel_set_overlay(toplevel, NULL, NULL, 0, 0, 0, 0);
        if (!was_hidden)
            wpe_threados_view_show_last(
                webkit_web_view_get_wpe_view(tabs[front]->view));
        was_hidden = TRUE;
        return;
    }
    was_hidden = FALSE;
    int x, y, w, h;
    if (editing)
        field_box(&x, &y, &w, &h);
    else
        bar_box(&x, &y, &w, &h);
    wpe_threados_toplevel_set_overlay(toplevel, draw_overlay, NULL, x, y, w,
                                      h);
    static gboolean was_editing;
    if (editing != was_editing) {
        /* the other one's place is the page's again */
        was_editing = editing;
        wpe_threados_view_show_last(
            webkit_web_view_get_wpe_view(tabs[front]->view));
    }
    wpe_threados_toplevel_redraw_overlay(toplevel);
}

/* What is over the page: the page is covered - not drawn, not touched
   - while anything is */
static void show_sheet(int which)
{
    static const char *const names[] = { "page", "tabs", "menu", "history",
                                         "settings", "search engines",
                                         "bookmarks" };
    if (sheet == which)
        return;
    int was = sheet;
    sheet = which;
    cards_scroll = 0;
    editing = FALSE;
    wpe_threados_toplevel_cover(toplevel, which != SHEET_NONE);
    if (was != SHEET_NONE)
        say("[weft] %s hidden%s\n", names[was], NULL);
    if (which == SHEET_HISTORY || which == SHEET_BOOKMARKS) {
        char n[16];
        g_snprintf(n, sizeof(n), "%d", which == SHEET_HISTORY ? nhistory
                                                               : nbookmarks);
        say(which == SHEET_HISTORY ? "[weft] history shown, %s pages%s\n"
                                   : "[weft] bookmarks shown, %s pages%s\n",
            n, NULL);
    } else if (which != SHEET_NONE) {
        say("[weft] %s shown%s\n", names[which], NULL);
    }
    draw_band();
}

static void cards_show(gboolean on)
{
    show_sheet(on ? SHEET_CARDS : SHEET_NONE);
}

/* --- The menu, the history and the settings ------------------------- */

#define MENU_ITEMS 5         /* a new tab, the page bookmarked or not,
                                the bookmarks, the history, the settings */
#define LIST_ROW   56        /* the menu's, the history's and the settings'
                                rows, under the heading (t_arm64weft.py
                                reads these) */
#define SETTINGS_ROWS 7
#define SET_BOOKMARKS 4      /* the bookmarks, to look through and prune */
#define SET_START     5      /* favourites on new tabs */
#define SET_CLEAR     6

static const char *const menu_items[MENU_ITEMS] = {
    "New tab", "Add bookmark", "Bookmarks", "History", "Settings",
};

/* Where the page is among the bookmarks, or -1 */
static int bookmarked(const char *uri)
{
    for (int i = 0; uri && i < nbookmarks; i++)
        if (!strcmp(bookmarks[i].uri, uri))
            return i;
    return -1;
}

static void bookmark_remove(int i)
{
    say("[weft] bookmark removed %s%s\n", bookmarks[i].uri, NULL);
    memmove(&bookmarks[i], &bookmarks[i + 1],
            (size_t)(nbookmarks - i - 1) * sizeof(bookmarks[0]));
    nbookmarks--;
    state_soon();
}

/* The menu's star: the page in front into the bookmarks, or out again */
static void bookmark_toggle(void)
{
    const char *uri = webkit_web_view_get_uri(tabs[front]->view);
    if (!uri || !*uri || !strcmp(uri, "about:blank"))
        return;
    int i = bookmarked(uri);
    if (i >= 0) {
        bookmark_remove(i);
        return;
    }
    if (nbookmarks == BOOKMARKS_MAX)
        return;
    g_strlcpy(bookmarks[nbookmarks].uri, uri, sizeof(bookmarks[0].uri));
    g_strlcpy(bookmarks[nbookmarks].title, tabs[front]->title,
              sizeof(bookmarks[0].title));
    nbookmarks++;
    say("[weft] bookmark added %s%s\n", uri, NULL);
    state_soon();
}

/* A five-pointed star, outlined: the points 10 pixels out, the dents 4 */
static void star(int win, int cx, int cy, uint32_t c)
{
    static const signed char at[10][2] = {
        { 0, -10 }, { 2, -3 }, { 10, -3 }, { 4, 1 }, { 6, 8 },
        { 0, 4 }, { -6, 8 }, { -4, 1 }, { -10, -3 }, { -2, -3 },
    };
    for (int i = 0; i < 10; i++) {
        int j = (i + 1) % 10;
        ud_line(win, cx + at[i][0], cy + at[i][1], cx + at[j][0],
                cy + at[j][1], 20, c);
    }
}

static void draw_header(int win, const struct ud_look *l, const char *title)
{
    int w = win_w();
    ud_fill(win, 0, 0, w, M_HEAD_H, l->bg);
    ud_fill(win, 0, M_HEAD_H - 1, w, 1, l->line);
    ud_text(win, M_GAP + 4, ud_baseline(0, M_HEAD_H, 17), title, l->text,
            UD_BOLD, 17);
    int dw = ud_width("Done", UD_BOLD, M_TEXT_PX);
    ud_text(win, w - M_GAP - 8 - dw, ud_baseline(0, M_HEAD_H, M_TEXT_PX),
            "Done", l->accent, UD_BOLD, M_TEXT_PX);
}

static void toggle(int win, const struct ud_look *l, int x, int cy, int on)
{
    ud_round(win, x, cy - 13, 44, 26, 13, on ? l->accent : l->line);
    ud_disc(win, on ? x + 20 : x + 2, cy - 11, 22, 0xFFFFFF);
}

/* The menu: the whole window, as the history and the settings are -
   what it leads to, a row each, with the page it was opened from named
   above them */
static void draw_menu(int win, const struct ud_look *l)
{
    int w = win_w(), h = win_h();
    ud_fill(win, 0, 0, w, h, l->bg);
    draw_header(win, l, "Menu");
    for (int i = 0; i < MENU_ITEMS; i++) {
        int y = M_HEAD_H + i * LIST_ROW, cy = y + LIST_ROW / 2;
        int ix = 32;                 /* its icon's middle */
        if (i == 0) {                /* a new tab: + */
            ud_line(win, ix - 8, cy, ix + 8, cy, 28, l->text);
            ud_line(win, ix, cy - 8, ix, cy + 8, 28, l->text);
        } else if (i == 1) {         /* the page bookmarked: a star */
            star(win, ix, cy, l->text);
        } else if (i == 2) {         /* the bookmarks: an open book */
            ud_ring(win, ix - 11, cy - 8, 11, 16, 2, l->text);
            ud_ring(win, ix, cy - 8, 11, 16, 2, l->text);
        } else if (i == 3) {         /* the history: a clock */
            ud_ring(win, ix - 10, cy - 10, 20, 20, 10, l->text);
            ud_line(win, ix, cy, ix, cy - 6, 24, l->text);
            ud_line(win, ix, cy, ix + 5, cy + 3, 24, l->text);
        } else {                     /* the settings: sliders */
            for (int k = -1; k <= 1; k++) {
                ud_line(win, ix - 10, cy + k * 7, ix + 10, cy + k * 7, 20,
                        l->text);
                ud_disc(win, ix - 3 + k * 5, cy + k * 7 - 3, 6, l->text);
            }
        }
        const char *label = menu_items[i];
        if (i == 1 && bookmarked(webkit_web_view_get_uri(
                          tabs[front]->view)) >= 0)
            label = "Remove bookmark";
        ud_text(win, 60, ud_baseline(y, LIST_ROW, M_TEXT_PX), label,
                l->text, UD_SANS, M_TEXT_PX);
        ud_line(win, w - 26, cy - 5, w - 21, cy, 24, l->dim);   /* > */
        ud_line(win, w - 21, cy, w - 26, cy + 5, 24, l->dim);
        ud_fill(win, 20, y + LIST_ROW - 1, w - 40, 1, l->line);
    }
    char shown[256];
    short_uri(shown_uri(tabs[front]->view), shown, sizeof(shown));
    ud_clip(win, 0, M_HEAD_H + MENU_ITEMS * LIST_ROW, w, 40);
    ud_text(win, 20, M_HEAD_H + MENU_ITEMS * LIST_ROW + 28,
            *tabs[front]->title ? tabs[front]->title : shown, l->dim,
            UD_SANS, 12);
    ud_unclip(win);
}

static void draw_history(int win, const struct ud_look *l)
{
    int w = win_w(), h = win_h();
    ud_fill(win, 0, 0, w, h, l->bg);
    for (int i = 0; i < nhistory; i++) {
        int y = M_HEAD_H + i * LIST_ROW - cards_scroll;
        if (y + LIST_ROW <= M_HEAD_H || y >= h - M_BOT_H)
            continue;
        char shown[256];
        short_uri(history[i].uri, shown, sizeof(shown));
        ud_clip(win, 0, MAX(y, M_HEAD_H), w, LIST_ROW);
        ud_text(win, 20, y + 24, *history[i].title ? history[i].title : shown,
                l->text, UD_BOLD, 14);
        ud_text(win, 20, y + 44, shown, l->dim, UD_SANS, 12);
        ud_fill(win, 20, y + LIST_ROW - 1, w - 40, 1, l->line);
        ud_unclip(win);
    }
    if (!nhistory)
        ud_text_mid(win, 0, M_HEAD_H, w, 80, "No pages yet", l->dim,
                    UD_SANS, M_TEXT_PX);
    draw_header(win, l, "History");
    int y0 = h - M_BOT_H;
    ud_fill(win, 0, y0, w, M_BOT_H, l->bg);
    ud_fill(win, 0, y0, w, 1, l->line);
    ud_text_mid(win, 0, y0, w, M_BOT_H, "Clear history", l->danger, UD_BOLD,
                M_TEXT_PX);
}

/* The bookmarks: as the history, a page a row - and an x on each to
   take it out */
static void draw_bookmarks(int win, const struct ud_look *l)
{
    int w = win_w(), h = win_h();
    ud_fill(win, 0, 0, w, h, l->bg);
    for (int i = 0; i < nbookmarks; i++) {
        int y = M_HEAD_H + i * LIST_ROW - cards_scroll;
        if (y + LIST_ROW <= M_HEAD_H || y >= h)
            continue;
        char shown[256];
        short_uri(bookmarks[i].uri, shown, sizeof(shown));
        ud_clip(win, 0, MAX(y, M_HEAD_H), w - 52, LIST_ROW);
        ud_text(win, 20, y + 24, *bookmarks[i].title ? bookmarks[i].title
                                                     : shown,
                l->text, UD_BOLD, 14);
        ud_text(win, 20, y + 44, shown, l->dim, UD_SANS, 12);
        ud_unclip(win);
        int cx = w - 30, cy = y + LIST_ROW / 2;
        ud_line(win, cx - 6, cy - 6, cx + 6, cy + 6, 24, l->dim);
        ud_line(win, cx - 6, cy + 6, cx + 6, cy - 6, 24, l->dim);
        ud_fill(win, 20, y + LIST_ROW - 1, w - 40, 1, l->line);
    }
    if (!nbookmarks)
        ud_text_mid(win, 0, M_HEAD_H, w, 80,
                    "No bookmarks - the menu's star adds the page", l->dim,
                    UD_SANS, M_TEXT_PX);
    draw_header(win, l, "Bookmarks");
}

static void draw_settings(int win, const struct ud_look *l)
{
    int w = win_w(), h = win_h();
    ud_fill(win, 0, 0, w, h, l->bg);
    draw_header(win, l, "Settings");
    static const char *const labels[SETTINGS_ROWS] = {
        "Search engine", "Desktop site", "Dark pages", "JavaScript",
        "Bookmarks", "Favourites on new tabs", "Clear history and cookies",
    };
    for (int i = 0; i < SETTINGS_ROWS; i++) {
        int y = M_HEAD_H + i * LIST_ROW, cy = y + LIST_ROW / 2;
        ud_text(win, 20, ud_baseline(y, LIST_ROW, M_TEXT_PX), labels[i],
                i == SET_CLEAR ? l->danger : l->text, UD_SANS, M_TEXT_PX);
        ud_fill(win, 20, y + LIST_ROW - 1, w - 40, 1, l->line);
        if (i == 0 || i == SET_BOOKMARKS) {
            /* what it is set to, or how many there are, and a > */
            char n[16];
            g_snprintf(n, sizeof(n), "%d", nbookmarks);
            const char *v = i == 0 ? engines[prefs.engine].name : n;
            int vw = ud_width(v, UD_SANS, M_TEXT_PX);
            ud_text(win, w - 40 - vw, ud_baseline(y, LIST_ROW, M_TEXT_PX), v,
                    l->dim, UD_SANS, M_TEXT_PX);
            ud_line(win, w - 26, cy - 5, w - 21, cy, 24, l->dim);
            ud_line(win, w - 21, cy, w - 26, cy + 5, 24, l->dim);
        } else if (i != SET_CLEAR) {
            int on = i == 1 ? prefs.desktop_site : i == 2 ? prefs.dark :
                     i == 3 ? !prefs.no_js : !prefs.plain_start;
            toggle(win, l, w - 20 - 44, cy, on);
        }
    }
    int y = M_HEAD_H + SETTINGS_ROWS * LIST_ROW + 24;
    ud_text(win, 20, y, "Weft " THREADOS_VERSION " on ThreadOS "
            THREADOS_VERSION, l->dim, UD_SANS, 12);
}

/* The search engines to choose among, the one chosen ticked */
static void draw_engines(int win, const struct ud_look *l)
{
    int w = win_w(), h = win_h();
    ud_fill(win, 0, 0, w, h, l->bg);
    draw_header(win, l, "Search engine");
    for (int i = 0; i < ENGINES; i++) {
        int y = M_HEAD_H + i * LIST_ROW, cy = y + LIST_ROW / 2;
        ud_text(win, 20, ud_baseline(y, LIST_ROW, M_TEXT_PX), engines[i].name,
                l->text, UD_SANS, M_TEXT_PX);
        if (i == prefs.engine) {     /* a tick */
            ud_line(win, w - 40, cy, w - 34, cy + 6, 32, l->accent);
            ud_line(win, w - 34, cy + 6, w - 22, cy - 7, 32, l->accent);
        }
        ud_fill(win, 20, y + LIST_ROW - 1, w - 40, 1, l->line);
    }
}

static void set_agent(WebKitSettings *s);

/* A setting changed: said, kept, put to work */

/* Cleared in WebKit: cleared in ~/.weft too */
static void cleared(GObject *object, GAsyncResult *result, gpointer data)
{
    (void)data;
    webkit_website_data_manager_clear_finish(
        WEBKIT_WEBSITE_DATA_MANAGER(object), result, NULL);
    state_soon();
}

static void setting(int row)
{
    WebKitWebView *v = tabs[front]->view;
    switch (row) {
    case 0:
        show_sheet(SHEET_ENGINES);   /* the list of them */
        return;
    case 1:
        prefs.desktop_site = !prefs.desktop_site;
        set_agent(settings);
        say("[weft] setting desktop site %s%s\n",
            prefs.desktop_site ? "on" : "off", NULL);
        webkit_web_view_reload(v);
        break;
    case 2:
        prefs.dark = !prefs.dark;
        wpe_settings_set_boolean(wpe_display_get_settings(display),
                                 WPE_SETTING_DARK_MODE, prefs.dark,
                                 WPE_SETTINGS_SOURCE_APPLICATION, NULL);
        say("[weft] setting dark pages %s%s\n", prefs.dark ? "on" : "off",
            NULL);
        webkit_web_view_reload(v);
        break;
    case 3:
        prefs.no_js = !prefs.no_js;
        webkit_settings_set_enable_javascript(settings, !prefs.no_js);
        say("[weft] setting javascript %s%s\n", prefs.no_js ? "off" : "on",
            NULL);
        webkit_web_view_reload(v);
        break;
    case SET_BOOKMARKS:
        bookmarks_back = SHEET_SETTINGS;
        show_sheet(SHEET_BOOKMARKS);
        return;
    case SET_START:
        prefs.plain_start = !prefs.plain_start;
        say("[weft] setting favourites on new tabs %s%s\n",
            prefs.plain_start ? "off" : "on", NULL);
        break;
    case SET_CLEAR:
        nhistory = 0;
        webkit_website_data_manager_clear(
            webkit_network_session_get_website_data_manager(session),
            WEBKIT_WEBSITE_DATA_ALL, 0, NULL, cleared, NULL);
        say("[weft] cleared history and cookies%s%s\n", NULL, NULL);
        break;
    }
    draw_band();
}

static void sheet_tap(int x, int y)
{
    int h = win_h();
    if (sheet == SHEET_MENU && y >= M_HEAD_H) {
        int i = (y - M_HEAD_H) / LIST_ROW;
        if (i >= MENU_ITEMS)
            return;
        if (i == 0) {
            show_sheet(SHEET_NONE);
            if (tab_new(NULL, NULL))
                tab_front(ntabs - 1);
        } else if (i == 1) {
            bookmark_toggle();
            show_sheet(SHEET_NONE);
        } else {
            bookmarks_back = SHEET_NONE;
            show_sheet(i == 2 ? SHEET_BOOKMARKS : i == 3 ? SHEET_HISTORY
                                                         : SHEET_SETTINGS);
        }
        return;
    }
    if (y < M_HEAD_H) {
        if (x >= win_w() - 100)              /* Done: from the engines,
                                                back to the settings */
            show_sheet(sheet == SHEET_ENGINES ? SHEET_SETTINGS :
                       sheet == SHEET_BOOKMARKS ? bookmarks_back
                                                : SHEET_NONE);
        return;
    }
    if (sheet == SHEET_HISTORY) {
        if (y >= h - M_BOT_H) {
            nhistory = 0;
            say("[weft] history cleared%s%s\n", NULL, NULL);
            draw_band();
            return;
        }
        int i = (y - M_HEAD_H + cards_scroll) / LIST_ROW;
        if (i >= 0 && i < nhistory) {
            char uri[512];
            g_strlcpy(uri, history[i].uri, sizeof(uri));
            show_sheet(SHEET_NONE);
            say("[weft] go %s%s\n", uri, NULL);
            webkit_web_view_load_uri(tabs[front]->view, uri);
        }
        return;
    }
    if (sheet == SHEET_BOOKMARKS) {
        int i = (y - M_HEAD_H + cards_scroll) / LIST_ROW;
        if (i < 0 || i >= nbookmarks)
            return;
        if (x >= win_w() - 52) {     /* its x */
            bookmark_remove(i);
            draw_band();
            return;
        }
        char uri[512];
        g_strlcpy(uri, bookmarks[i].uri, sizeof(uri));
        show_sheet(SHEET_NONE);
        say("[weft] go %s%s\n", uri, NULL);
        webkit_web_view_load_uri(tabs[front]->view, uri);
        return;
    }
    if (sheet == SHEET_SETTINGS) {
        int i = (y - M_HEAD_H) / LIST_ROW;
        if (i >= 0 && i < SETTINGS_ROWS)
            setting(i);
        return;                      /* (which may have opened another) */
    }
    if (sheet == SHEET_ENGINES) {
        int i = (y - M_HEAD_H) / LIST_ROW;
        if (i >= 0 && i < ENGINES) {
            prefs.engine = i;
            say("[weft] setting search engine %s%s\n", engines[i].name,
                NULL);
            show_sheet(SHEET_SETTINGS);
        }
    }
}

static int sheet_room(void)
{
    if (sheet == SHEET_CARDS)
        return cards_room();
    if (sheet == SHEET_HISTORY) {
        int all = nhistory * LIST_ROW, room = win_h() - M_HEAD_H - M_BOT_H;
        return all > room ? all - room : 0;
    }
    if (sheet == SHEET_BOOKMARKS) {
        int all = nbookmarks * LIST_ROW, room = win_h() - M_HEAD_H;
        return all > room ? all - room : 0;
    }
    return 0;
}

static void cards_tap(int x, int y)
{
    int w = win_w(), h = win_h();
    if (y >= h - M_BOT_H) {
        if (x >= w / 2 - 30 && x < w / 2 + 30) {
            if (tab_new(NULL, NULL)) {
                cards_show(FALSE);
                tab_front(ntabs - 1);
            }
        } else if (x >= w - 100) {
            cards_show(FALSE);
        }
        return;
    }
    if (y < M_HEAD_H)
        return;
    for (int i = 0; i < ntabs; i++) {
        int cx, cy, cw;
        card_box(i, &cx, &cy, &cw);
        if (x < cx || x >= cx + cw || y < cy || y >= cy + M_CARD_H)
            continue;
        if (y < cy + M_CARD_BAR && x >= cx + cw - 36) {
            tab_close(i);            /* its x */
            draw_band();
        } else {
            cards_show(FALSE);
            tab_front(i);
        }
        return;
    }
}

static void mobile_tap(int x, int y)
{
    WebKitWebView *v = tabs[front]->view;
    int bx, by, bw, bh;
    bar_box(&bx, &by, &bw, &bh);
    if (editing) {
        int fx, fy, fw, fh;
        field_box(&fx, &fy, &fw, &fh);
        if (!inside(x, y, fx, fy, fw, fh))
            editing = FALSE;         /* a tap beside the field leaves it */
        draw_band();
        return;
    }
    if (x < bar_button(BTN_BACK) + 18)
        webkit_web_view_go_back(v);
    else if (x < bar_button(BTN_FWD) + 18)
        webkit_web_view_go_forward(v);
    else if (x >= bar_button(BTN_MENU) - 22) {
        show_sheet(SHEET_MENU);
        return;
    } else if (x >= bar_button(BTN_TABS) - 22) {
        cards_show(TRUE);
        return;
    } else {
        address_edit();
        return;
    }
    draw_band();
}

/* A finger on the bands, or anywhere on the cards */
static void bar_show(gboolean show)
{
    if (bar_hidden == !show)
        return;
    bar_hidden = !show;
    say(show ? "[weft] toolbar shown%s%s\n" : "[weft] toolbar hidden%s%s\n",
        NULL, NULL);
    foot_band();
    draw_band();
}

/* The room under the page: the toolbar's, from the gap above it down,
   while it is there over a page that keeps a foot */
static void foot_band(void)
{
    static int now = -1;
    int want = mobile && keeps_foot && !bar_hidden ? G_BAR_H + 2 * G_BAR_GAP
                                                   : 0;
    if (want == now)
        return;
    now = want;
    wpe_threados_toplevel_set_bottom(toplevel, want);
}

/* Is anything fixed to the foot of the page? What is at the bottom of
   the window a quarter, half and three quarters across, and what holds
   it, asked for its position - a few elements, not the page's
   thousands */
static const char foot_script[] =
    "(() => { const H = innerHeight, W = innerWidth;"
    "  for (const x of [W / 4, W / 2, W * 3 / 4])"
    "    for (let e of document.elementsFromPoint(x, H - 6))"
    "      for (; e && e !== document.body && e !== document.documentElement;"
    "           e = e.parentElement) {"
    "        const p = getComputedStyle(e).position;"
    "        if (p === 'fixed' || p === 'sticky') {"
    "          const r = e.getBoundingClientRect();"
    "          if (r.bottom >= H - 8 && r.height < H / 3) return 1; } }"
    "  return 0; })()";

static void foot_found(GObject *object, GAsyncResult *result, gpointer data)
{
    (void)data;
    JSCValue *value = webkit_web_view_evaluate_javascript_finish(
        WEBKIT_WEB_VIEW(object), result, NULL);
    if (!value)
        return;
    gboolean foot = jsc_value_to_int32(value) == 1;
    g_object_unref(value);
    if (WEBKIT_WEB_VIEW(object) != tabs[front]->view || foot == keeps_foot)
        return;
    keeps_foot = foot;
    say(foot ? "[weft] the page keeps a foot: above the toolbar%s%s\n"
             : "[weft] the page keeps no foot: under the toolbar%s%s\n",
        NULL, NULL);
    foot_band();
    draw_band();
}

/* Asked now and then: a page puts its bar there once its scripts have
   run, or takes it away */
static gboolean foot_watch(gpointer data)
{
    (void)data;
    if (mobile && ntabs && !sheet)
        webkit_web_view_evaluate_javascript(tabs[front]->view, foot_script,
                                            -1, NULL, NULL, NULL, foot_found,
                                            NULL);
    return G_SOURCE_CONTINUE;
}

/* --- Zoom and back, a touchscreen's -------------------------------- *
 *
 * Two fingers pinch the page larger or smaller, and a double tap zooms
 * in on where it was, or back out - WebKit's magnification: the page
 * drawn larger as it is laid out, as a phone's browser zooms, not laid
 * out again in larger type (that is its zoom level, a computer's). The
 * page's point between the fingers stays between them, and follows
 * them as they move: a script in a world of Weft's own (which the
 * page's scripts cannot see) says where the point is on the page when
 * the pinch begins, and each step scrolls it back under them. What it
 * said is kept here: WebKit holds a named world only while a script
 * runs in it, so a later script finds nothing an earlier one left. */

#define ZOOM_MIN    1000            /* thousandths of the page's size */
#define ZOOM_MAX    5000
#define ZOOM_DOUBLE 2000            /* a double tap's, from the whole page */

static struct {
    gboolean on;
    int from;                       /* the magnification it began at */
    int apart;                      /* the fingers' distance then */
    int now;                        /* ... and where it is now */
    int x, y;                       /* the fingers' middle, last */
} pinch;

/* The page's point being kept in its place in the view */
static struct {
    unsigned asked;                 /* the last script asked where it is */
    gboolean known;                 /* ... and whether it has said */
    gint64 x, y;                    /* where: thousandths of a CSS pixel */
    int then;                       /* a zoom waiting for it (a double
                                       tap's), or 0 */
    int vx, vy;                     /* the view's point it is kept at */
} hold;

static int zoom_of(WebKitWebView *v)
{
    return (int)(webkit_web_view_get_magnification(v) * 1000 + 0.5);
}

/* The page scrolled so that the held point is at x, y of the view, at
   'z' thousandths. (The numbers go into the script as integers: a
   decimal comma is a locale's, and the script's would be broken by
   it.) */
static void zoom_scroll(WebKitWebView *v, int z, int x, int y)
{
    char js[96];
    if (!hold.known)
        return;
    g_snprintf(js, sizeof(js), "scrollTo(%" G_GINT64_FORMAT "/1000,%"
               G_GINT64_FORMAT "/1000)",
               hold.x - (gint64)x * 1000000 / z,
               hold.y - (gint64)y * 1000000 / z);
    webkit_web_view_evaluate_javascript(v, js, -1, "weft-zoom", NULL, NULL,
                                        NULL, NULL);
}

/* The page at 'z' thousandths, the held point at x, y */
static int zoom_to(WebKitWebView *v, int z, int x, int y)
{
    z = CLAMP(z, ZOOM_MIN, ZOOM_MAX);
    webkit_web_view_set_magnification(v, z / 1000.0);
    zoom_scroll(v, z, x, y);
    return z;
}

static void zoom_said(int z, const char *how)
{
    char n[16];
    g_snprintf(n, sizeof(n), "%d.%02d", z / 1000, z % 1000 / 10);
    say("[weft] zoom %s (%s)\n", n, how);
}

static void held_where(GObject *object, GAsyncResult *result, gpointer data)
{
    WebKitWebView *v = WEBKIT_WEB_VIEW(object);
    JSCValue *value = webkit_web_view_evaluate_javascript_finish(v, result,
                                                                 NULL);
    if (!value)
        return;
    char *s = jsc_value_to_string(value);
    g_object_unref(value);
    char *rest;
    gint64 x = g_ascii_strtoll(s, &rest, 10);
    gint64 y = g_ascii_strtoll(rest, NULL, 10);
    g_free(s);
    /* a later hold's answer is the one that counts; a tab gone or
       turned from since, none */
    if (GPOINTER_TO_UINT(data) != hold.asked || !ntabs ||
        v != tabs[front]->view)
        return;
    hold.known = TRUE;
    hold.x = x;
    hold.y = y;
    if (hold.then) {
        int z = hold.then;
        hold.then = 0;
        zoom_said(zoom_to(v, z, hold.vx, hold.vy), "double tap");
    } else {
        /* a pinch's: its steps so far, over or not, were made without
           it */
        zoom_scroll(v, pinch.now, pinch.x, pinch.y);
    }
}

/* The page's point at x, y of the view, to be kept there - and the zoom
   to make once the page has said where that is, or 0 */
static void zoom_hold(WebKitWebView *v, int x, int y, int then)
{
    char js[160];
    hold.known = FALSE;
    hold.then = then;
    hold.vx = x;
    hold.vy = y;
    g_snprintf(js, sizeof(js),
               "var v=visualViewport;"
               "Math.round((v.pageLeft+%d/v.scale)*1000)+' '+"
               "Math.round((v.pageTop+%d/v.scale)*1000)", x, y);
    webkit_web_view_evaluate_javascript(v, js, -1, "weft-zoom", NULL, NULL,
                                        held_where,
                                        GUINT_TO_POINTER(++hold.asked));
}

/* WEV_PINCH: the fingers' middle at x, y of the window - the page's,
   which on a touchscreen has no band above it - and 'apart' how far
   apart they are; 0 when the pinch is over */
static void zoom_pinch(int x, int y, int apart)
{
    WebKitWebView *v = tabs[front]->view;
    if (apart <= 0) {
        if (pinch.on) {
            pinch.on = FALSE;
            zoom_said(pinch.now, "pinch");
        }
        return;
    }
    /* what began on the toolbar, a sheet or the address is not the
       page's to zoom; it is not a tap on them either */
    press_moved = TRUE;
    tap_reveals = FALSE;
    if (pressed_on_band || sheet || editing || full_screen())
        return;
    pinch.x = x;
    pinch.y = y;
    if (!pinch.on) {
        pinch.on = TRUE;
        pinch.from = pinch.now = zoom_of(v);
        pinch.apart = apart;
        zoom_hold(v, x, y, 0);
        return;
    }
    pinch.now = zoom_to(v, (int)((gint64)pinch.from * apart / pinch.apart),
                        x, y);
}

/* The platform's: a double tap's second, at x, y of the page. In on the
   point from the whole page; out to the whole page from any other. */
static void zoom_double_tap(gpointer data, int x, int y)
{
    (void)data;
    WebKitWebView *v = tabs[front]->view;
    zoom_hold(v, x, y, zoom_of(v) > ZOOM_MIN + 10 ? ZOOM_MIN : ZOOM_DOUBLE);
}

/* Back - the phone's, from its left edge or Android's button - is
   Weft's while it has somewhere to go back to: a sheet or the tabs'
   cards over the page, the address being typed, a page before this
   one. Otherwise the phone has it, and goes home. */
static gboolean takes_back(void)
{
    return sheet || editing ||
           (ntabs && webkit_web_view_can_go_back(tabs[front]->view));
}

static void back_sync(void)
{
    static int told = -1;
    int now = touch && takes_back();
    if (!touch || now == told)
        return;
    if (win_back(wpe_threados_toplevel_window(toplevel), now) == 0)
        told = now;
}

static void back(void)
{
    if (editing) {
        editing = FALSE;
        say("[weft] back: the address left%s%s\n", NULL, NULL);
    } else if (sheet) {
        say("[weft] back: the sheet closed%s%s\n", NULL, NULL);
        show_sheet(SHEET_NONE);
    } else if (ntabs && webkit_web_view_can_go_back(tabs[front]->view)) {
        say("[weft] back: the page before%s%s\n", NULL, NULL);
        webkit_web_view_go_back(tabs[front]->view);
    }
    draw_band();
}

static gboolean mobile_event(int type, int x, int y)
{
    int bx, by, bw, bh, fx, fy, fw, fh;
    bar_box(&bx, &by, &bw, &bh);
    field_box(&fx, &fy, &fw, &fh);
    gboolean on_bar = !editing && inside(x, y, bx, by, bw, bh);
    gboolean band = sheet || (on_bar && !bar_hidden) ||
                    (editing && inside(x, y, fx, fy, fw, fh));
    /* The page's own drags, watched on their way to it: up the page
       hides the toolbar, down brings it back; a tap where it was brings
       it back too, and is not the page's */
    if (!band && !sheet && !editing && !pressed_on_band) {
        if (type == WEV_PRESS) {
            drag_y = y;
            drag_travel = 0;
            press_x = x;
            press_y = y;
            tap_reveals = bar_hidden && on_bar;
        } else if (type == WEV_DRAG) {
            drag_travel += y - drag_y;
            drag_y = y;
            if (abs(y - press_y) + abs(x - press_x) > 8)
                tap_reveals = FALSE;
            if (drag_travel <= -BAR_DRAG || drag_travel >= BAR_DRAG) {
                bar_show(drag_travel > 0);
                drag_travel = 0;
            }
        } else if (type == WEV_RELEASE && tap_reveals) {
            tap_reveals = FALSE;
            bar_show(TRUE);
            return TRUE;             /* not a click on the page */
        }
    }
    switch (type) {
    case WEV_CLICK:
        if (!band && editing) {
            editing = FALSE;
            draw_band();
        }
        return band;
    case WEV_PRESS:
        pressed_on_band = band;
        press_x = x;
        press_y = y;
        press_scroll = cards_scroll;
        press_moved = FALSE;
        return band;
    case WEV_DRAG:
        if (!pressed_on_band)
            return FALSE;
        if (abs(y - press_y) + abs(x - press_x) > 8)
            press_moved = TRUE;
        if (sheet && press_moved) {
            int s = press_scroll - (y - press_y);
            cards_scroll = s < 0 ? 0 : MIN(s, sheet_room());
            draw_band();
        }
        return TRUE;
    case WEV_RELEASE:
        if (!pressed_on_band)
            return FALSE;
        pressed_on_band = FALSE;
        if (!press_moved) {
            if (cards)
                cards_tap(press_x, press_y);
            else if (sheet)
                sheet_tap(press_x, press_y);
            else
                mobile_tap(press_x, press_y);
        }
        return TRUE;
    }
    return band;
}

/* The window's events, before the page has them (wpethreados.h) */
static gboolean band_event(gpointer data, int type, int x, int y, int val)
{
    (void)data;
    if (mobile && (type == WEV_CLICK || type == WEV_PRESS ||
                   type == WEV_DRAG || type == WEV_RELEASE ||
                   type == WEV_SCROLL || type == WEV_ALTCLICK))
        return mobile_event(type, x, y);
    switch (type) {
    case WEV_PINCH:
        if (touch)
            zoom_pinch(x, y, val);
        return TRUE;
    case WEV_BACK:
        back();
        return TRUE;
    case WEV_SIZE:
        draw_band();
        return FALSE;
    case WEV_LOOK: {
        /* The system's look changed: pages follow its light or dark, as
           they started with it, and the bands, sheets and the toolbar's
           glass are drawn again in the look it has now */
        struct ud_look look;
        ud_look(&look);
        if ((look.dark != 0) != prefs.dark) {
            prefs.dark = look.dark != 0;
            wpe_settings_set_boolean(wpe_display_get_settings(display),
                                     WPE_SETTING_DARK_MODE, prefs.dark,
                                     WPE_SETTINGS_SOURCE_APPLICATION, NULL);
        }
        draw_band();
        say("[weft] look changed, pages %s%s\n", prefs.dark ? "dark" : "light",
            NULL);
        return TRUE;
    }
    case WEV_MEDIA:
        np_control(val);
        return TRUE;
    case WEV_CLOSE:
        quit();
        return TRUE;
    case WEV_CLICK:
        if (y < CHROME_H) {
            if ((val & 7) == 1)
                band_click(x, y, 0);
            return TRUE;
        }
        if (editing) {               /* a click on the page leaves it */
            editing = FALSE;
            draw_band();
        }
        return FALSE;
    case WEV_ALTCLICK:
        if (y < CHROME_H) {
            band_click(x, y, (val & 4) != 0);
            return TRUE;
        }
        return FALSE;
    case WEV_PRESS:
        pressed_on_band = y < CHROME_H;
        return pressed_on_band;
    case WEV_DRAG:
    case WEV_RELEASE:
        return pressed_on_band;
    case WEV_SCROLL:
        return y < CHROME_H;
    case WEV_KEY: {
        unsigned char c = (unsigned char)val;
        if (x & WEV_MOD_CTRL) {
            switch (c) {
            case 't':
                if (tab_new(NULL, NULL)) {
                    tab_front(ntabs - 1);
                    address_edit();
                }
                return TRUE;
            case 'w':
                tab_close(front);
                return TRUE;
            case 'l':
                address_edit();
                return TRUE;
            case 'r':
                webkit_web_view_reload(tabs[front]->view);
                return TRUE;
            }
        }
        if (!editing)
            return FALSE;
        address_key(c);
        return TRUE;
    }
    }
    return FALSE;
}

/* The agent: a phone's, a tablet's or a computer's (above) */
static void set_agent(WebKitSettings *s)
{
    char ua[256];
    if (!touch || prefs.desktop_site)
        g_snprintf(ua, sizeof(ua), "Mozilla/5.0 (ThreadOS " THREADOS_VERSION
                   "; Linux " AGENT_ARCH ") " AGENT_ENGINE " Safari/605.1.15 "
                   "Weft/" THREADOS_VERSION);
    else
        g_snprintf(ua, sizeof(ua), "Mozilla/5.0 (Linux; Android 10; "
                   "ThreadOS " THREADOS_VERSION ") " AGENT_ENGINE " %s"
                   "Safari/605.1.15 Weft/" THREADOS_VERSION,
                   win_w() < TABLET_W ? "Mobile " : "");
    webkit_settings_set_user_agent(s, ua);
    say("[weft] user agent %s%s\n", ua, NULL);
}

/* The languages the system is set to (the PC's "language" setting, the
   phone's in Settings) first, English after: Accept-Language, which is
   what a site writes its pages in */
static void set_languages(void)
{
    struct cfg_entry e;
    const char *lang = "en";
    for (uint32_t i = 0; sys_cfg_get(i, &e) == 0; i++)
        if (!strcmp(e.name, "language")) {
            lang = !strcmp(e.value, "pl") ? "pl" : "en";
            break;
        }
    static const char *const pl[] = { "pl-PL", "pl", "en-US", "en", NULL };
    static const char *const en[] = { "en-US", "en", NULL };
    webkit_web_context_set_preferred_languages(
        webkit_web_context_get_default(),
        (const char *const *)(!strcmp(lang, "pl") ? pl : en));
    say("[weft] languages %s%s\n", !strcmp(lang, "pl") ? "pl-PL, pl, en-US, en"
                                                    : "en-US, en", NULL);
}

/* --- The program ---------------------------------------------------- */

/* The first tab, and the rest of the start */
static const char *first_uri;

static void begin(void)
{
    tab_new(first_uri, NULL);
    tab_front(0);
    if (!first_uri)
        address_edit();
    g_timeout_add(20, watch_frames, NULL);
    if (mobile)
        g_timeout_add(1500, foot_watch, NULL);
}

static void cookies_back(GObject *object, GAsyncResult *result, gpointer data)
{
    (void)data;
    webkit_cookie_manager_replace_cookies_finish(WEBKIT_COOKIE_MANAGER(object),
                                                 result, NULL);
    begin();
}

int main(int argc, char **argv)
{
    const char *uri = NULL, *proxy = NULL;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--eval") && i + 1 < argc)
            eval_script = argv[++i];
        else if (!strcmp(argv[i], "--proxy") && i + 1 < argc)
            proxy = argv[++i];
        else if (!strcmp(argv[i], "--trace"))
            wpe_threados_trace(TRUE);
        else
            uri = argv[i];
    }

    display = wpe_display_threados_new(WIDTH, HEIGHT + CHROME_H, "Weft");
    if (!display) {
        fprintf(stderr, "weft: no display\n");
        return 1;
    }
    /* One window for all the tabs: WebKit is not to make one for each
       view; the tab in front is put into it */
    wpe_settings_set_boolean(wpe_display_get_settings(display),
                             WPE_SETTING_CREATE_VIEWS_WITH_A_TOPLEVEL, FALSE,
                             WPE_SETTINGS_SOURCE_APPLICATION, NULL);
    toplevel = wpe_display_create_toplevel(display, 1);
    if (!toplevel || wpe_threados_toplevel_window(toplevel) < 0) {
        fprintf(stderr, "weft: no window\n");
        return 1;
    }
    /* On a touchscreen, a mobile browser's bands; and pages in the
       system's dark look when it has it (prefers-color-scheme) */
    touch = wpe_threados_toplevel_touch(toplevel);
    mobile = touch;
    struct ud_look look;
    ud_look(&look);
    prefs.dark = look.dark != 0;
    wpe_settings_set_boolean(wpe_display_get_settings(display),
                             WPE_SETTING_DARK_MODE, prefs.dark,
                             WPE_SETTINGS_SOURCE_APPLICATION, NULL);
    if (mobile) {
        /* the page the window whole, the toolbar floating over it */
        wpe_threados_toplevel_set_chrome(toplevel, 0, band_event, NULL);
        wpe_threados_toplevel_set_double_tap(toplevel, zoom_double_tap,
                                             NULL);
    } else {
        wpe_threados_toplevel_set_chrome(toplevel, CHROME_H, band_event, NULL);
    }

    /* (No EGL and no GPU: the web process paints pages on the processor
       by itself - apps/webkit/patches/web-process-without-egl.patch) */
    settings = webkit_settings_new();
    set_agent(settings);
    set_languages();
    /* Cookies and the cache in memory: the disk is TFS3's 32 MiB, and a
       system started from a stick may have none */
    session = webkit_network_session_new_ephemeral();
    /* A network that lets nothing out but through its proxy (an office,
       a school) is reached only this way: WebKit's own default asks
       GIO, which on ThreadOS knows of no proxy */
    if (proxy) {
        WebKitNetworkProxySettings *ps =
            webkit_network_proxy_settings_new(proxy, NULL);
        webkit_network_session_set_proxy_settings(
            session, WEBKIT_NETWORK_PROXY_MODE_CUSTOM, ps);
        webkit_network_proxy_settings_free(ps);
    }

    loop = g_main_loop_new(NULL, FALSE);
    char home[256];
    GList *kept = NULL;
    if (wpe_threados_home(home, sizeof(home))) {
        snprintf(state_path, sizeof(state_path), "%s/.weft", home);
        kept = state_read();
        printf("[weft] remembered %d cookies, %d pages of history, "
               "%d bookmarks\n", (int)g_list_length(kept), nhistory,
               nbookmarks);
        fflush(stdout);
    }
    first_uri = uri;
    if (kept) {
        /* given back before the first page is asked for, which goes to
           the network process another way and could overtake them */
        webkit_cookie_manager_replace_cookies(
            webkit_network_session_get_cookie_manager(session), kept, NULL,
            cookies_back, NULL);
        g_list_free_full(kept, (GDestroyNotify)soup_cookie_free);
    } else {
        begin();
    }
    g_main_loop_run(loop);

    while (ntabs) {
        struct tab *t = tabs[--ntabs];
        g_signal_handlers_disconnect_by_data(t->view, t);
        g_object_unref(t->view);
        g_free(t);
    }
    g_object_unref(session);
    g_object_unref(settings);
    g_object_unref(toplevel);
    g_object_unref(display);
    return 0;
}
