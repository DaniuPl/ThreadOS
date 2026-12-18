/* The Wi-Fi networks joined before
 *
 * A laptop that forgets its network at every boot has no network until
 * somebody opens Settings and types the password again - and a laptop
 * with its cable out and nobody at it (an update, a clock to set) has
 * none at all. A network joined once is kept here, and the driver
 * (kernel/iwlwifi.c) joins it again by itself when it is within reach:
 * at start, after the link was lost, after the firmware restarted.
 *
 * What is kept for a WPA2 network is its PMK - the key PBKDF2 makes of
 * the password and the network's name, which is all the four-way
 * handshake needs - and not the password, which people use elsewhere
 * too. The PMK lets one into this network and nothing more; it is in
 * a file of the system's (.wifinets, uid 0, mode 0600, one of
 * user_is_system_file's), which a plain user can neither read nor
 * remove. The disk is not encrypted (SECURITY.md), so whoever has the
 * disk has the key, as with every system that rejoins by itself.
 *
 * The file: "WIFINET1", then WIFINETS_MAX places of 96 bytes each (a
 * place's layout is struct place below, little-endian).
 */

#include <stdint.h>
#include "include/wifinets.h"
#include "include/fs.h"
#include "include/string.h"
#include "include/kmutex.h"
#include "include/user.h"
#include "../kernel64/task64.h"

#define MAGIC "WIFINET1"

struct place {
    uint8_t used;
    uint8_t secure;                 /* 1: pmk is the network's key */
    uint8_t spare0[2];
    uint32_t order;                 /* larger: joined more lately */
    char ssid[33];
    uint8_t pmk[32];
    uint8_t spare[23];              /* room to grow without a new magic */
};
_Static_assert(sizeof(struct place) == 96, "a place is 96 bytes on the disk");

static struct {
    char magic[8];
    struct place p[WIFINETS_MAX];
} nets;
static int loaded;
/* The driver's thread keeps a network as it joins; a program forgets
   one through Settings; the shell lists them - and the file is written
   under it, so a sleeping lock */
static struct kmutex lock = KMUTEX_INIT("wifinets");

static int same(const char *a, const char *b)
{
    return strcmp(a, b) == 0;
}

/* The file is the system's: read and written with its rights, whoever
   asked (the driver's thread, a program through Settings) */
static void load(void)
{
    if (loaded || !fs_ready())
        return;
    loaded = 1;
    int old_level = task64_level(), old_uid = task64_uid();
    task64_set_uid(0);
    task64_set_level(USER_ADMIN);
    static uint8_t raw[sizeof(nets)];
    int n = fs_read(WIFINETS_FILE, raw, sizeof(raw));
    task64_set_level(old_level);
    task64_set_uid(old_uid);
    memset(&nets, 0, sizeof(nets));
    if (n == (int)sizeof(nets) && !memcmp(raw, MAGIC, 8))
        memcpy(&nets, raw, sizeof(nets));
    memset(raw, 0, sizeof(raw));
    /* a name is a string here, whatever the disk had */
    for (int i = 0; i < WIFINETS_MAX; i++)
        nets.p[i].ssid[32] = 0;
}

static void save(void)
{
    if (!fs_ready())
        return;
    memcpy(nets.magic, MAGIC, 8);
    int old_level = task64_level(), old_uid = task64_uid();
    task64_set_uid(0);
    task64_set_level(USER_ADMIN);
    fs_write(WIFINETS_FILE, &nets, sizeof(nets));
    task64_set_level(old_level);
    task64_set_uid(old_uid);
}

static struct place *find(const char *ssid)
{
    for (int i = 0; i < WIFINETS_MAX; i++)
        if (nets.p[i].used && same(nets.p[i].ssid, ssid))
            return &nets.p[i];
    return 0;
}

void wifinet_remember(const char *ssid, const uint8_t *pmk)
{
    if (!ssid || !ssid[0] || strlen(ssid) > 32)
        return;
    kmutex_lock(&lock);
    load();
    struct place *p = find(ssid);
    uint32_t top = 0;
    for (int i = 0; i < WIFINETS_MAX; i++)
        if (nets.p[i].used && nets.p[i].order > top)
            top = nets.p[i].order;
    if (!p)
        for (int i = 0; i < WIFINETS_MAX && !p; i++)
            if (!nets.p[i].used)
                p = &nets.p[i];
    if (!p) {
        /* all taken: the one joined longest ago makes room */
        p = &nets.p[0];
        for (int i = 1; i < WIFINETS_MAX; i++)
            if (nets.p[i].order < p->order)
                p = &nets.p[i];
    }
    memset(p, 0, sizeof(*p));
    p->used = 1;
    p->order = top + 1;
    memcpy(p->ssid, ssid, strlen(ssid));
    if (pmk) {
        p->secure = 1;
        memcpy(p->pmk, pmk, sizeof(p->pmk));
    }
    save();
    kmutex_unlock(&lock);
}

int wifinet_key(const char *ssid, uint8_t *pmk)
{
    if (!ssid || !ssid[0])
        return -1;
    kmutex_lock(&lock);
    load();
    struct place *p = find(ssid);
    int r = -1;
    if (p) {
        r = p->secure;
        if (r && pmk)
            memcpy(pmk, p->pmk, sizeof(p->pmk));
    }
    kmutex_unlock(&lock);
    return r;
}

int wifinet_forget(const char *ssid)
{
    if (!ssid || !ssid[0])
        return -1;
    kmutex_lock(&lock);
    load();
    struct place *p = find(ssid);
    if (p) {
        memset(p, 0, sizeof(*p));
        save();
    }
    kmutex_unlock(&lock);
    return p ? 0 : -1;
}

int wifinet_count(void)
{
    kmutex_lock(&lock);
    load();
    int n = 0;
    for (int i = 0; i < WIFINETS_MAX; i++)
        n += nets.p[i].used != 0;
    kmutex_unlock(&lock);
    return n;
}

int wifinet_name(int i, char out[33])
{
    kmutex_lock(&lock);
    load();
    int k = 0, r = 0;
    for (int j = 0; j < WIFINETS_MAX; j++) {
        if (!nets.p[j].used)
            continue;
        if (k++ == i) {
            memcpy(out, nets.p[j].ssid, 33);
            r = 1;
            break;
        }
    }
    kmutex_unlock(&lock);
    return r;
}
