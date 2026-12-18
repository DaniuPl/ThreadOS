/* pkg - programs and their files put on the disk, as on Linux
 *
 *   sudo pkg install python       fetch, check and unpack into /usr
 *   sudo pkg remove python        take its files off again
 *   sudo pkg upgrade              every installed package that is older
 *   pkg update                    what the catalogue offers now
 *   pkg search [word]             the packages there are
 *   pkg info python               one of them
 *   pkg list                      the packages installed
 *   pkg files python              the files one of them put down
 *
 * The packages are listed in packages.txt (user/upkg.h), signed by the
 * key that signs ThreadOS, beside the releases - or where /pkg.url, or
 * --from URL, says. Market's .tapp packages are programs the system
 * keeps whole and runs from inside; these are the other kind, the ones
 * that are a tree of files - an interpreter and its library - which a
 * program finds by its path.
 *
 * Changing /usr is an administrator's business: install, remove and
 * upgrade need one (sudo). Before anything is written the package is
 * checked whole: its hash against the signed catalogue, every entry of
 * its archive (user/upkg.h: only under usr/, no way up, links only
 * inside /usr - and one that goes up only from a directory that is no
 * link), and every file it would put down against the
 * disk - a file another package owns, or one no package put there, is
 * not replaced. Each file is written beside its place and then renamed
 * over it, so a program running from the old one is not cut short.
 * What it puts down belongs to the system (UID 0), as on Linux, not to
 * whoever ran sudo: TFS4 gives a new file its maker's account, and an
 * ordinary user who owned /usr/bin's programs could change them for
 * everyone.
 * What a package put down is recorded in /var/lib/pkg/<name>, which is
 * how it comes off again.
 */

#include <dirent.h>
#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include <utime.h>
#include <zlib.h>
#include "uhttp.h"
#include "ucert.h"
#include "usha256.h"
#include "uecdsa.h"
#include "usignkey.h"
#include "upkg.h"

#define DEFAULT_URL "https://github.com/DaniuPl/ThreadOS/releases/latest/download/"
#define DB_DIR "/var/lib/pkg"
#define MAX_UNPACKED (1024u * 1024 * 1024)   /* what one package may grow to */

#if defined(__aarch64__)
#define MACHINE "aarch64"
#else
#define MACHINE "x86_64"
#endif

static char base[512];
static struct pk_catalogue cat;
static int cat_read;

static void fail(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    fputs("pkg: ", stdout);
    vprintf(fmt, ap);
    fputc('\n', stdout);
    va_end(ap);
}

static int is_admin(void)
{
    return sys_level() == LEVEL_ADMIN;
}

/* --- the network -------------------------------------------------- */

struct sink {
    uint8_t *buf;
    uint32_t cap, len;
    int overflow;
};

static void to_buffer(const char *data, uint32_t len, void *arg)
{
    struct sink *s = arg;
    if (s->len + len > s->cap || s->len + len < s->len) {
        s->overflow = 1;
        return;
    }
    memcpy(s->buf + s->len, data, len);
    s->len += len;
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
        FILE *f = fopen("/pkg.url", "rb");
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

/* packages.txt, believed only when signed: 1, or 0 with why said */
static int read_catalogue(void)
{
    if (cat_read)
        return 1;
    static uint8_t roots[16384];
    uint32_t rlen = cert_load_roots("roots.der", roots, sizeof(roots));
    http_set_roots(roots, rlen, 1);

    static char text[PK_TEXT_MAX + 1];
    char url[sizeof(base) + 16], why[200];
    snprintf(url, sizeof(url), "%spackages.txt", base);
    struct sink s = { (uint8_t *)text, PK_TEXT_MAX, 0, 0 };
    if (!fetch(url, &s, why, sizeof(why))) {
        fail("the list of packages cannot be had: %s: %s", url, why);
        return 0;
    }
    text[s.len] = 0;
    if (pk_parse(text, s.len, &cat) != 0 || !cat.has_sig) {
        fail("%s is not a list of packages that says who signed it", url);
        return 0;
    }
    uint8_t digest[32];
    sha256(text, cat.signed_len, digest);
    int from;
    const uint8_t *key = signing_key_from(&from);
    if (!ecdsa_verify(ec_curve_p256(), key, 65, digest, 32, cat.sig, 32,
                      cat.sig + 32, 32)) {
        fail("the list of packages at %s is not signed by ThreadOS - "
             "it was changed on the way or on the server, so nothing in it "
             "is used", url);
        cat.count = 0;
        return 0;
    }
    if (from == SIGNKEY_DISK)
        printf("(checked against the key in /update.key)\n");
    cat_read = 1;
    return 1;
}

/* --- what is installed -------------------------------------------- */

/* /var/lib/pkg/<name>: a line a field, then a line an entry -
   "f path", "l path", "d path" (a directory the package made) */
struct record {
    char id[PK_ID_MAX + 1];
    uint32_t version;
    char label[24];
    char summary[128];
    char depends[PK_DEPENDS][PK_ID_MAX + 1];
    int ndepends;
    char **path;                     /* "f usr/bin/x", ... */
    int n, cap;
};

static void record_free(struct record *r)
{
    for (int i = 0; i < r->n; i++)
        free(r->path[i]);
    free(r->path);
    memset(r, 0, sizeof(*r));
}

static int record_add(struct record *r, char kind, const char *path)
{
    if (r->n == r->cap) {
        int cap = r->cap ? r->cap * 2 : 256;
        char **p = realloc(r->path, (size_t)cap * sizeof(char *));
        if (!p)
            return -1;
        r->path = p;
        r->cap = cap;
    }
    size_t n = strlen(path);
    char *s = malloc(n + 3);
    if (!s)
        return -1;
    s[0] = kind;
    s[1] = ' ';
    memcpy(s + 2, path, n + 1);
    r->path[r->n++] = s;
    return 0;
}

/* A string into a field, cut where it ends */
static void copy_to(char *out, size_t cap, const char *s)
{
    size_t n = strlen(s);
    if (n > cap - 1)
        n = cap - 1;
    memcpy(out, s, n);
    out[n] = 0;
}

static void chomp(char *s)
{
    size_t n = strlen(s);
    while (n && (s[n - 1] == '\n' || s[n - 1] == '\r'))
        s[--n] = 0;
}

/* 1 = installed and read, 0 = not installed */
static int record_read(const char *id, struct record *r)
{
    memset(r, 0, sizeof(*r));
    if (!pk_id_ok(id, (int)strlen(id)))
        return 0;
    char name[64];
    snprintf(name, sizeof(name), "%s/%s", DB_DIR, id);
    FILE *f = fopen(name, "r");
    if (!f)
        return 0;
    char line[PK_PATH_MAX + 200];
    if (!fgets(line, sizeof(line), f) ||
        strcmp(line, "ThreadOS installed package 1\n")) {
        fclose(f);
        return 0;
    }
    snprintf(r->id, sizeof(r->id), "%s", id);
    while (fgets(line, sizeof(line), f)) {
        chomp(line);
        if (!strncmp(line, "version ", 8))
            r->version = (uint32_t)strtoul(line + 8, 0, 10);
        else if (!strncmp(line, "label ", 6))
            copy_to(r->label, sizeof(r->label), line + 6);
        else if (!strncmp(line, "summary ", 8))
            copy_to(r->summary, sizeof(r->summary), line + 8);
        else if (!strncmp(line, "depends ", 8)) {
            if (r->ndepends < PK_DEPENDS)
                copy_to(r->depends[r->ndepends++], PK_ID_MAX + 1, line + 8);
        } else if ((line[0] == 'f' || line[0] == 'l' || line[0] == 'd') &&
                   line[1] == ' ' && pk_path_ok(line + 2))
            record_add(r, line[0], line + 2);
    }
    fclose(f);
    return 1;
}

/* A directory made, the system's: 0, or -1 when there is none */
static int make_dir(const char *path, uint32_t mode)
{
    if (mkdir(path, mode) == 0)
        return chown(path, 0, 0) < 0 ? -1 : 0;
    return errno == EEXIST ? 0 : -1;
}

static int mkdirs(const char *path)
{
    char p[PK_PATH_MAX + 2];
    snprintf(p, sizeof(p), "%s", path);
    for (char *s = p + 1; *s; s++)
        if (*s == '/') {
            *s = 0;
            if (make_dir(p, 0755) < 0)
                return -1;
            *s = '/';
        }
    return make_dir(p, 0755);
}

/* Written beside, then renamed over: a reader never sees half of it */
static int record_write(const struct record *r)
{
    if (mkdirs(DB_DIR) < 0)
        return -1;
    /* the name it is written under begins with '.', which no
       package's does: a listing of the directory never takes it for
       one */
    char name[64], fresh[72];
    snprintf(name, sizeof(name), "%s/%s", DB_DIR, r->id);
    snprintf(fresh, sizeof(fresh), "%s/.%s.new", DB_DIR, r->id);
    FILE *f = fopen(fresh, "w");
    if (!f)
        return -1;
    fprintf(f, "ThreadOS installed package 1\nversion %u\nlabel %s\n"
               "summary %s\n", r->version, r->label, r->summary);
    for (int i = 0; i < r->ndepends; i++)
        fprintf(f, "depends %s\n", r->depends[i]);
    for (int i = 0; i < r->n; i++)
        fprintf(f, "%s\n", r->path[i]);
    int bad = ferror(f);
    if (fclose(f) || bad || chown(fresh, 0, 0) < 0 ||
        rename(fresh, name) < 0) {
        unlink(fresh);
        return -1;
    }
    return 0;
}

/* The names of the installed packages, sorted; the count */
static int installed_ids(char ids[][PK_ID_MAX + 1], int max)
{
    DIR *d = opendir(DB_DIR);
    if (!d)
        return 0;
    int n = 0;
    struct dirent *e;
    while ((e = readdir(d)) && n < max)
        if (pk_id_ok(e->d_name, (int)strlen(e->d_name)))
            snprintf(ids[n++], PK_ID_MAX + 1, "%s", e->d_name);
    closedir(d);
    for (int i = 1; i < n; i++)
        for (int j = i; j > 0 && strcmp(ids[j - 1], ids[j]) > 0; j--) {
            char t[PK_ID_MAX + 1];
            memcpy(t, ids[j], sizeof(t));
            memcpy(ids[j], ids[j - 1], sizeof(t));
            memcpy(ids[j - 1], t, sizeof(t));
        }
    return n;
}

/* The records of the installed packages other than 'except': their
   count, into others[] */
#define OTHERS_MAX (PK_PACKAGES * 4)
static int read_others(const char *except, struct record *others)
{
    static char ids[OTHERS_MAX][PK_ID_MAX + 1];
    int n = installed_ids(ids, OTHERS_MAX), k = 0;
    for (int i = 0; i < n; i++)
        if (strcmp(ids[i], except) && record_read(ids[i], &others[k]))
            k++;
    return k;
}

/* Which of them put this file or link down */
static const char *owner_of(const struct record *others, int n,
                            const char *path)
{
    for (int i = 0; i < n; i++)
        for (int k = 0; k < others[i].n; k++)
            if (others[i].path[k][0] != 'd' &&
                !strcmp(others[i].path[k] + 2, path))
                return others[i].id;
    return 0;
}

/* --- unpacking ---------------------------------------------------- */

/* The archive inside gzip: its size from gzip's trailer, the bytes
   inflated to exactly that many */
static uint8_t *gunzip(const uint8_t *z, uint32_t zlen, uint64_t *out_len)
{
    if (zlen < 18 || z[0] != 0x1f || z[1] != 0x8b)
        return 0;
    uint32_t want = (uint32_t)z[zlen - 4] | (uint32_t)z[zlen - 3] << 8 |
                    (uint32_t)z[zlen - 2] << 16 | (uint32_t)z[zlen - 1] << 24;
    if (!want || want > MAX_UNPACKED)
        return 0;
    uint8_t *out = malloc(want);
    if (!out)
        return 0;
    z_stream s;
    memset(&s, 0, sizeof(s));
    if (inflateInit2(&s, 15 + 16) != Z_OK) {
        free(out);
        return 0;
    }
    s.next_in = (Bytef *)z;
    s.avail_in = zlen;
    s.next_out = out;
    s.avail_out = want;
    int r = inflate(&s, Z_FINISH);
    int whole = r == Z_STREAM_END && s.total_out == want && !s.avail_in;
    inflateEnd(&s);
    if (!whole) {
        free(out);
        return 0;
    }
    *out_len = want;
    return out;
}

static int exists(const char *path, struct stat *st)
{
    return lstat(path, st) == 0;
}

/* Through stdio: the O_ flags uapi.h brings are the kernel's own, not
   the ones musl's open() takes. Its owner, bits and time are set before
   it takes the name, so that it is never there as anything else. */
static int write_file(const char *path, const uint8_t *data, uint64_t size,
                      uint32_t mode, int64_t mtime)
{
    char fresh[PK_PATH_MAX + 16];
    snprintf(fresh, sizeof(fresh), "%s.pkg-new", path);
    if (!mode)
        mode = 0644;
    FILE *f = fopen(fresh, "wb");
    if (!f)
        return -1;
    int bad = size && fwrite(data, 1, (size_t)size, f) != (size_t)size;
    struct utimbuf when = { (time_t)mtime, (time_t)mtime };
    if (fclose(f) || bad || chown(fresh, 0, 0) < 0 || chmod(fresh, mode) < 0 ||
        utime(fresh, &when) < 0 || rename(fresh, path) < 0) {
        unlink(fresh);
        return -1;
    }
    return 0;
}

static int in_list(const struct record *r, char kind, const char *path)
{
    for (int i = 0; i < r->n; i++)
        if (r->path[i][0] == kind && !strcmp(r->path[i] + 2, path))
            return 1;
    return 0;
}

/* Every entry checked against the disk before anything is written:
   0, or -1 with the reason said */
static int by_name(const void *a, const void *b)
{
    return strcmp(*(char *const *)a, *(char *const *)b);
}

/* A link that goes up counts its ways up from the directory its path
   names (user/upkg.h). Were one of the directories on that path a link
   - on the disk, or one this archive puts down before it - the link
   would be made where that one leads, and its ways up would end
   somewhere else: with /usr/p/q -> ../z, /usr/p/q/w -> ../../k is
   /usr/z/w, and two up from /usr/z is out of /usr. Such a link is not
   made. links is this archive's links' paths, in order */
static const char *through_link(const char *path, char **links, int nlinks)
{
    static char pre[PK_PATH_MAX + 2];
    for (int i = 0; path[i]; i++) {
        if (path[i] != '/')
            continue;
        pre[0] = '/';
        memcpy(pre + 1, path, (size_t)i);
        pre[i + 1] = 0;
        struct stat st;
        char *key = pre + 1;
        if ((lstat(pre, &st) == 0 && S_ISLNK(st.st_mode)) ||
            bsearch(&key, links, (size_t)nlinks, sizeof(*links), by_name))
            return pre;
    }
    return 0;
}

static int check_entries(const struct pk_package *p, const uint8_t *tar,
                         uint64_t len, const struct record *old,
                         const struct record *others, int nothers,
                         int *files, uint64_t *bytes, char **links,
                         int nlinks)
{
    uint64_t at = 0;
    struct pk_entry e;
    int r, n = 0;
    *files = 0;
    *bytes = 0;
    while ((r = pk_tar_next(tar, len, &at, &e)) == 1) {
        if (++n > 200000) {
            fail("%s: too many entries in its archive", p->id);
            return -1;
        }
        char abs[PK_PATH_MAX + 2];
        const char *who;
        snprintf(abs, sizeof(abs), "/%s", e.path);
        struct stat st;
        int there = exists(abs, &st);
        if (e.type == PK_DIR) {
            if (there && !S_ISDIR(st.st_mode)) {
                fail("%s: %s is there already, and not as a directory",
                     p->id, abs);
                return -1;
            }
            continue;
        }
        if (there && S_ISDIR(st.st_mode)) {
            fail("%s: %s is a directory on this disk", p->id, abs);
            return -1;
        }
        if ((who = owner_of(others, nothers, e.path))) {
            fail("%s: %s belongs to the package %s", p->id, abs, who);
            return -1;
        }
        if (there && !in_list(old, 'f', e.path) && !in_list(old, 'l', e.path)) {
            fail("%s: %s is there already and no package put it there - "
                 "it is left as it is, and so is the package", p->id, abs);
            return -1;
        }
        const char *via;
        if (e.type == PK_LINK && pk_target_up(e.link) &&
            (via = through_link(e.path, links, nlinks))) {
            fail("%s: the link %s goes up from %s, which is a link", p->id,
                 abs, via);
            return -1;
        }
        if (e.type == PK_FILE) {
            (*files)++;
            *bytes += e.size;
        }
    }
    if (r < 0) {
        fail("%s: its archive is damaged or has an entry it may not have "
             "(outside /usr, a way up, a link out of /usr)", p->id);
        return -1;
    }
    return 0;
}

static int check_archive(const struct pk_package *p, const uint8_t *tar,
                         uint64_t len, const struct record *old, int *files,
                         uint64_t *bytes)
{
    static struct record others[OTHERS_MAX];
    /* the archive's links first, for through_link */
    uint64_t at = 0;
    struct pk_entry e;
    int nlinks = 0, cap = 0, r = 0;
    char **links = NULL;
    while (pk_tar_next(tar, len, &at, &e) == 1) {
        if (e.type != PK_LINK)
            continue;
        if (nlinks == cap) {
            cap = cap ? cap * 2 : 64;
            char **more = realloc(links, (size_t)cap * sizeof(*links));
            if (!more) {
                r = -1;
                break;
            }
            links = more;
        }
        if (!(links[nlinks] = strdup(e.path))) {
            r = -1;
            break;
        }
        nlinks++;
    }
    if (r < 0) {
        fail("%s: no memory to check its archive", p->id);
    } else {
        qsort(links, (size_t)nlinks, sizeof(*links), by_name);
        int n = read_others(p->id, others);
        r = check_entries(p, tar, len, old, others, n, files, bytes, links,
                          nlinks);
        for (int i = 0; i < n; i++)
            record_free(&others[i]);
    }
    for (int i = 0; i < nlinks; i++)
        free(links[i]);
    free(links);
    return r;
}

/* Puts it down; the record says what is now on the disk, the old
   record's files that the new version does not have are taken off */
static int unpack(const struct pk_package *p, const uint8_t *tar,
                  uint64_t len, struct record *old, struct record *fresh)
{
    uint64_t at = 0;
    struct pk_entry e;
    while (pk_tar_next(tar, len, &at, &e) == 1) {
        char abs[PK_PATH_MAX + 2];
        snprintf(abs, sizeof(abs), "/%s", e.path);
        struct stat st;
        if (e.type == PK_DIR) {
            if (!exists(abs, &st)) {
                if (make_dir(abs, e.mode ? e.mode : 0755) < 0) {
                    fail("%s: cannot make %s: %s", p->id, abs, strerror(errno));
                    return -1;
                }
                record_add(fresh, 'd', e.path);
            } else if (in_list(old, 'd', e.path))
                record_add(fresh, 'd', e.path);
            continue;
        }
        /* a directory the archive did not list comes first */
        char *slash = strrchr(abs, '/');
        if (slash && slash != abs) {
            *slash = 0;
            if (!exists(abs, &st) && mkdirs(abs) < 0) {
                fail("%s: cannot make %s: %s", p->id, abs, strerror(errno));
                return -1;
            }
            *slash = '/';
        }
        if (e.type == PK_FILE) {
            if (write_file(abs, e.data, e.size, e.mode, e.mtime) < 0) {
                fail("%s: cannot write %s: %s", p->id, abs, strerror(errno));
                return -1;
            }
            record_add(fresh, 'f', e.path);
        } else {
            unlink(abs);
            if (symlink(e.link, abs) < 0) {
                fail("%s: cannot make the link %s: %s", p->id, abs,
                     strerror(errno));
                return -1;
            }
            record_add(fresh, 'l', e.path);
        }
    }
    /* what the version before had and this one has not */
    for (int i = 0; i < old->n; i++) {
        char kind = old->path[i][0];
        const char *path = old->path[i] + 2;
        if (kind == 'd' || in_list(fresh, 'f', path) ||
            in_list(fresh, 'l', path))
            continue;
        char abs[PK_PATH_MAX + 2];
        snprintf(abs, sizeof(abs), "/%s", path);
        unlink(abs);
    }
    for (int i = old->n - 1; i >= 0; i--)
        if (old->path[i][0] == 'd' && !in_list(fresh, 'd', old->path[i] + 2)) {
            char abs[PK_PATH_MAX + 2];
            snprintf(abs, sizeof(abs), "/%s", old->path[i] + 2);
            rmdir(abs);
        }
    return 0;
}

static void human(uint64_t n, char *out, size_t cap)
{
    if (n >= 1024 * 1024)
        snprintf(out, cap, "%llu.%llu MB", (unsigned long long)(n >> 20),
                 (unsigned long long)((n & 0xFFFFF) * 10 >> 20));
    else if (n >= 1024)
        snprintf(out, cap, "%llu KB", (unsigned long long)(n >> 10));
    else
        snprintf(out, cap, "%llu B", (unsigned long long)n);
}

/* --- the commands ------------------------------------------------- */

static int install_one(const char *id, int depth)
{
    const struct pk_package *p = pk_find(&cat, id);
    if (!p) {
        fail("there is no package called %s (pkg search lists them)", id);
        return -1;
    }
    if (strcmp(p->arch, MACHINE) && strcmp(p->arch, "all")) {
        fail("%s is made for %s, and this is %s", id, p->arch, MACHINE);
        return -1;
    }
    struct record old;
    int had = record_read(id, &old);
    if (had && old.version >= p->version) {
        printf("%s %s is installed already\n", id, old.label);
        record_free(&old);
        return 0;
    }
    if (depth > 8) {
        fail("%s: the packages it needs go round in a circle", id);
        record_free(&old);
        return -1;
    }
    for (int i = 0; i < p->ndepends; i++) {
        struct record d;
        int have = record_read(p->depends[i], &d);
        record_free(&d);
        if (!have && install_one(p->depends[i], depth + 1) < 0) {
            fail("%s needs %s, which could not be installed", id,
                 p->depends[i]);
            record_free(&old);
            return -1;
        }
    }

    char url[sizeof(base) + 80], why[200], size[32];
    snprintf(url, sizeof(url), "%s%s", base, p->file);
    human(p->size, size, sizeof(size));
    printf("fetching %s %s (%s)\n", id, p->label, size);
    fflush(stdout);
    uint8_t *z = malloc(p->size ? p->size : 1);
    if (!z) {
        fail("%s: no memory for %s", id, size);
        record_free(&old);
        return -1;
    }
    struct sink s = { z, p->size, 0, 0 };
    if (!fetch(url, &s, why, sizeof(why))) {
        fail("%s cannot be fetched: %s: %s", id, url, why);
        free(z);
        record_free(&old);
        return -1;
    }
    uint8_t digest[32];
    sha256(z, s.len, digest);
    if (s.len != p->size || memcmp(digest, p->sha, 32)) {
        fail("%s: what came is not the package the signed list names "
             "(%u bytes, the list says %u) - nothing was installed", id,
             s.len, p->size);
        free(z);
        record_free(&old);
        return -1;
    }
    uint64_t tlen;
    uint8_t *tar = gunzip(z, s.len, &tlen);
    free(z);
    if (!tar) {
        fail("%s: its archive cannot be unpacked", id);
        record_free(&old);
        return -1;
    }
    int files;
    uint64_t bytes;
    if (check_archive(p, tar, tlen, &old, &files, &bytes) < 0) {
        fail("nothing of %s was installed", id);
        free(tar);
        record_free(&old);
        return -1;
    }
    human(bytes, size, sizeof(size));
    printf("unpacking %s: %d files, %s\n", id, files, size);
    fflush(stdout);

    struct record fresh;
    memset(&fresh, 0, sizeof(fresh));
    snprintf(fresh.id, sizeof(fresh.id), "%s", id);
    fresh.version = p->version;
    snprintf(fresh.label, sizeof(fresh.label), "%s", p->label);
    snprintf(fresh.summary, sizeof(fresh.summary), "%s", p->summary);
    fresh.ndepends = p->ndepends;
    memcpy(fresh.depends, p->depends, sizeof(fresh.depends));
    int r = unpack(p, tar, tlen, &old, &fresh);
    free(tar);
    /* the record says what is on the disk even when it stopped part of
       the way: 'pkg remove' can then take that off */
    if (record_write(&fresh) < 0)
        fail("%s: cannot write its record in %s", id, DB_DIR);
    sync();
    if (r == 0) {
        if (had)
            printf("%s %s replaces %s\n", id, p->label, old.label);
        else
            printf("%s %s is installed\n", id, p->label);
    }
    record_free(&old);
    record_free(&fresh);
    return r;
}

static int remove_one(const char *id)
{
    struct record r;
    if (!record_read(id, &r)) {
        fail("%s is not installed", id);
        return -1;
    }
    static char ids[OTHERS_MAX][PK_ID_MAX + 1];
    int n = installed_ids(ids, OTHERS_MAX);
    for (int i = 0; i < n; i++) {
        struct record o;
        if (!strcmp(ids[i], id) || !record_read(ids[i], &o))
            continue;
        int needs = 0;
        for (int k = 0; k < o.ndepends; k++)
            needs |= !strcmp(o.depends[k], id);
        record_free(&o);
        if (needs) {
            fail("%s is needed by %s - remove that first", id, ids[i]);
            record_free(&r);
            return -1;
        }
    }
    int gone = 0;
    for (int i = 0; i < r.n; i++) {
        if (r.path[i][0] == 'd')
            continue;
        char abs[PK_PATH_MAX + 2];
        snprintf(abs, sizeof(abs), "/%s", r.path[i] + 2);
        if (unlink(abs) == 0)
            gone++;
    }
    /* deepest first: a directory goes when it is empty, so what someone
       put in it of their own stays, and so does the directory */
    for (int i = r.n - 1; i >= 0; i--)
        if (r.path[i][0] == 'd') {
            char abs[PK_PATH_MAX + 2];
            snprintf(abs, sizeof(abs), "/%s", r.path[i] + 2);
            rmdir(abs);
        }
    char name[64];
    snprintf(name, sizeof(name), "%s/%s", DB_DIR, id);
    unlink(name);
    sync();
    printf("%s %s is removed (%d files)\n", id, r.label, gone);
    record_free(&r);
    return 0;
}

static int need_admin(const char *what, int argc, char **argv)
{
    if (is_admin())
        return 0;
    printf("pkg: %s changes /usr, which needs an administrator:\n  sudo pkg",
           what);
    for (int i = 0; i < argc; i++)
        printf(" %s", argv[i]);
    printf("\n");
    return -1;
}

static int lower_has(const char *hay, const char *needle)
{
    size_t n = strlen(needle);
    for (const char *h = hay; *h; h++) {
        size_t i = 0;
        while (i < n && h[i]) {
            char a = h[i], b = needle[i];
            if (a >= 'A' && a <= 'Z') a += 32;
            if (b >= 'A' && b <= 'Z') b += 32;
            if (a != b)
                break;
            i++;
        }
        if (i == n)
            return 1;
    }
    return !n;
}

static int cmd_search(const char *word)
{
    if (!read_catalogue())
        return 1;
    int shown = 0;
    for (int i = 0; i < cat.count; i++) {
        const struct pk_package *p = &cat.pkg[i];
        if (strcmp(p->arch, MACHINE) && strcmp(p->arch, "all"))
            continue;
        if (word && !lower_has(p->id, word) && !lower_has(p->summary, word))
            continue;
        struct record r;
        int have = record_read(p->id, &r);
        printf("%-16s %-10s %s%s\n", p->id, p->label, p->summary,
               have ? (r.version < p->version ? "  [installed, older]"
                                              : "  [installed]") : "");
        record_free(&r);
        shown++;
    }
    if (!shown && word)
        printf("no package matches %s\n", word);
    else if (!shown)
        printf("no packages\n");
    return 0;
}

static int cmd_info(const char *id)
{
    if (!read_catalogue())
        return 1;
    const struct pk_package *p = pk_find(&cat, id);
    if (!p) {
        fail("there is no package called %s", id);
        return 1;
    }
    char size[32], disk[32];
    human(p->size, size, sizeof(size));
    human(p->installed, disk, sizeof(disk));
    struct record r;
    int have = record_read(id, &r);
    printf("package   %s\nversion   %s\nsummary   %s\n", p->id, p->label,
           p->summary);
    if (p->about[0])
        printf("about     %s\n", p->about);
    printf("for       %s\nlicence   %s\n", p->arch, p->licence);
    if (p->source[0])
        printf("source    %s\n", p->source);
    if (p->ndepends) {
        printf("needs    ");
        for (int i = 0; i < p->ndepends; i++)
            printf(" %s", p->depends[i]);
        printf("\n");
    }
    printf("download  %s\non disk   %s\nstate     %s%s\n", size, disk,
           have ? "installed " : "not installed", have ? r.label : "");
    record_free(&r);
    return 0;
}

static int cmd_list(void)
{
    static char ids[OTHERS_MAX][PK_ID_MAX + 1];
    int n = installed_ids(ids, OTHERS_MAX);
    for (int i = 0; i < n; i++) {
        struct record r;
        if (record_read(ids[i], &r))
            printf("%-16s %-10s %s\n", r.id, r.label, r.summary);
        record_free(&r);
    }
    if (!n)
        printf("no packages are installed\n");
    return 0;
}

static int cmd_files(const char *id)
{
    struct record r;
    if (!record_read(id, &r)) {
        fail("%s is not installed", id);
        return 1;
    }
    for (int i = 0; i < r.n; i++)
        if (r.path[i][0] != 'd')
            printf("/%s\n", r.path[i] + 2);
    record_free(&r);
    return 0;
}

/* Which installed packages the catalogue has newer: their count */
static int older(char out[][PK_ID_MAX + 1], int max)
{
    static char ids[OTHERS_MAX][PK_ID_MAX + 1];
    int n = installed_ids(ids, OTHERS_MAX), k = 0;
    for (int i = 0; i < n; i++) {
        const struct pk_package *p = pk_find(&cat, ids[i]);
        struct record r;
        if (!p || !record_read(ids[i], &r))
            continue;
        if (r.version < p->version && k < max)
            copy_to(out[k++], PK_ID_MAX + 1, ids[i]);
        record_free(&r);
    }
    return k;
}

static int cmd_update(void)
{
    if (!read_catalogue())
        return 1;
    static char up[PK_PACKAGES][PK_ID_MAX + 1];
    int n = older(up, PK_PACKAGES);
    printf("%d packages are offered; ", cat.count);
    if (!n)
        printf("everything installed is up to date\n");
    else {
        printf("%d can be upgraded:", n);
        for (int i = 0; i < n; i++)
            printf(" %s", up[i]);
        printf("\n  sudo pkg upgrade\n");
    }
    return 0;
}

static int cmd_upgrade(void)
{
    if (!read_catalogue())
        return 1;
    static char up[PK_PACKAGES][PK_ID_MAX + 1];
    int n = older(up, PK_PACKAGES), bad = 0;
    if (!n)
        printf("everything installed is up to date\n");
    for (int i = 0; i < n; i++)
        bad |= install_one(up[i], 0) < 0;
    return bad;
}

static void usage(void)
{
    printf("pkg - programs and their files, from ThreadOS's packages\n"
           "  pkg search [word]          the packages there are\n"
           "  pkg info NAME              one of them\n"
           "  pkg list                   the packages installed\n"
           "  pkg files NAME             the files one put down\n"
           "  pkg update                 what can be upgraded\n"
           "  sudo pkg install NAME...   fetch, check and install\n"
           "  sudo pkg remove NAME...    take them off again\n"
           "  sudo pkg upgrade           install every newer version\n"
           "  --from URL                 the packages from elsewhere\n");
}

int main(int argc, char **argv)
{
    const char *from = 0;
    int a = 1;
    while (a < argc && argv[a][0] == '-') {
        if ((!strcmp(argv[a], "--from") || !strcmp(argv[a], "-f")) &&
            a + 1 < argc) {
            from = argv[a + 1];
            a += 2;
        } else if (!strcmp(argv[a], "--help") || !strcmp(argv[a], "-h")) {
            usage();
            return 0;
        } else {
            fail("%s is not an option of pkg", argv[a]);
            return 2;
        }
    }
    if (a >= argc) {
        usage();
        return 2;
    }
    where_from(from);
    const char *cmd = argv[a++];
    int left = argc - a;
    char **names = argv + a;

    if (!strcmp(cmd, "search"))
        return cmd_search(left ? names[0] : 0);
    if (!strcmp(cmd, "list"))
        return cmd_list();
    if (!strcmp(cmd, "update"))
        return cmd_update();
    if (!strcmp(cmd, "info") || !strcmp(cmd, "show") ||
        !strcmp(cmd, "files")) {
        if (!left) {
            fail("%s needs the name of a package", cmd);
            return 2;
        }
        return !strcmp(cmd, "files") ? cmd_files(names[0]) : cmd_info(names[0]);
    }
    if (!strcmp(cmd, "install") || !strcmp(cmd, "remove") ||
        !strcmp(cmd, "upgrade")) {
        if (need_admin(cmd, argc - 1, argv + 1) < 0)
            return 1;
        if (!strcmp(cmd, "upgrade"))
            return cmd_upgrade();
        if (!left) {
            fail("%s needs the name of a package", cmd);
            return 2;
        }
        int bad = 0;
        if (!strcmp(cmd, "install")) {
            if (!read_catalogue())
                return 1;
            for (int i = 0; i < left; i++)
                bad |= install_one(names[i], 0) < 0;
        } else
            for (int i = 0; i < left; i++)
                bad |= remove_one(names[i]) < 0;
        return bad;
    }
    fail("%s is not something pkg does", cmd);
    usage();
    return 2;
}
