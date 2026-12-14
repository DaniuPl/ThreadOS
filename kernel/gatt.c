/* GATT: finding a HID device's reports (HID over GATT, the host's side)
 *
 * A Bluetooth LE keyboard or mouse is a small database of attributes,
 * read over the Attribute Protocol on L2CAP channel 4 (Core 5.4 vol 3
 * parts F and G). What a host needs is in its HID service (0x1812,
 * HOGP 1.0): the Report Map - the same report descriptor a USB device
 * gives, read in pieces because it is longer than one packet - and one
 * Report characteristic per report, each with a Report Reference
 * descriptor (which report id it carries, and whether it is an input)
 * and a Client Characteristic Configuration descriptor which, written
 * with 1, makes the device send that report as a notification whenever
 * it changes. The questions, in order:
 *
 *   Read By Group Type of primary services, from handle 1 until the
 *   device says there are no more, keeping each HID service's range;
 *   Read By Type of characteristic declarations within each;
 *   Read, then Read Blob, of each Report Map;
 *   Find Information between each Report's value and the characteristic
 *   after it: its descriptors;
 *   Read of each Report Reference;
 *   Write of 1 to the configuration of each input report.
 *
 * The protocol allows one request out at a time, so the conversation is
 * a state machine fed one answer at a time - which is also what lets
 * tests/fuzz/gatt_harness.c feed it anything a device could send.
 * Every answer is checked against the question: its opcode, its
 * lengths, its handles inside the range asked about and past the ones
 * already seen. That last one matters most: a device that answered the
 * same range forever would otherwise be asked forever.
 */

#include <stdint.h>
#include "include/gatt.h"
#include "include/string.h"

#define ATT_ERROR_RSP       0x01
#define ATT_MTU_REQ         0x02
#define ATT_MTU_RSP         0x03
#define ATT_FIND_INFO_REQ   0x04
#define ATT_READ_BY_TYPE    0x08
#define ATT_READ_REQ        0x0A
#define ATT_READ_BLOB_REQ   0x0C
#define ATT_READ_GROUP_REQ  0x10
#define ATT_WRITE_REQ       0x12
#define ATT_NOTIFY          0x1B
#define ATT_INDICATE        0x1D
#define ATT_CONFIRM         0x1E

#define ATT_E_INVALID_OFFSET 0x07
#define ATT_E_NOT_SUPPORTED  0x06
#define ATT_E_NOT_FOUND      0x0A
#define ATT_E_NOT_LONG       0x0B

#define UUID_PRIMARY        0x2800
#define UUID_CHARACTERISTIC 0x2803
#define UUID_CCCD           0x2902
#define UUID_REPORT_REF     0x2908
#define UUID_HID            0x1812
#define UUID_REPORT_MAP     0x2A4B
#define UUID_REPORT         0x2A4D

#define PROP_NOTIFY         0x10

enum { G_SERVICES = 1, G_CHARS, G_MAP, G_DESCS, G_REFS, G_CCCDS, G_DONE };

static uint16_t get16(const uint8_t *p)
{
    return (uint16_t)(p[0] | (p[1] << 8));
}

static void put16(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
}

static int fail(struct gatt_hid *g, int why)
{
    g->error = why;
    g->step = G_DONE;
    return -1;
}

static int range_req(struct gatt_hid *g, uint8_t *q, uint8_t op,
                     uint32_t from, uint32_t to, uint16_t type)
{
    q[0] = op;
    put16(q + 1, from);
    put16(q + 3, to);
    if (op == ATT_FIND_INFO_REQ) {
        g->asked = op;
        return 5;
    }
    put16(q + 5, type);
    g->asked = op;
    return 7;
}

static int handle_req(struct gatt_hid *g, uint8_t *q, uint8_t op,
                      uint16_t handle)
{
    q[0] = op;
    put16(q + 1, handle);
    g->asked = op;
    return 3;
}

/* The descriptors of each Report end where the next characteristic of
   the same service begins, or with the service */
static void lay_out_reports(struct gatt_hid *g)
{
    for (int i = 0; i < g->nch; i++) {
        const struct gatt_char *c = &g->ch[i];
        struct gatt_service *s = &g->svc[c->service];
        uint16_t end = s->end;
        if (i + 1 < g->nch && g->ch[i + 1].service == c->service)
            end = (uint16_t)(g->ch[i + 1].decl - 1);
        if (c->uuid == UUID_REPORT_MAP && !s->map_handle)
            s->map_handle = c->value;
        else if (c->uuid == UUID_REPORT && g->nrep < GATT_REPORTS) {
            struct gatt_report *r = &g->rep[g->nrep++];
            memset(r, 0, sizeof(*r));
            r->value = c->value;
            r->end = end;
            r->props = c->props;
            r->service = c->service;
        }
    }
}

/* The next question from where the conversation stands: its length,
   0 when nothing is left to ask, -1 when there is nothing to ask for */
static int ask(struct gatt_hid *g, uint8_t *q)
{
    for (;;) {
        switch (g->step) {
        case G_SERVICES:
            if (g->at <= 0xFFFF)
                return range_req(g, q, ATT_READ_GROUP_REQ, g->at, 0xFFFF,
                                 UUID_PRIMARY);
            if (!g->nsvc)
                return fail(g, GATT_NO_HID);
            g->step = G_CHARS;
            g->cur = 0;
            g->at = g->svc[0].start;
            continue;
        case G_CHARS:
            if (g->cur >= g->nsvc) {
                lay_out_reports(g);
                g->step = G_MAP;
                g->cur = 0;
                continue;
            }
            if (g->at <= g->svc[g->cur].end)
                return range_req(g, q, ATT_READ_BY_TYPE, g->at,
                                 g->svc[g->cur].end, UUID_CHARACTERISTIC);
            if (++g->cur < g->nsvc)
                g->at = g->svc[g->cur].start;
            continue;
        case G_MAP: {
            if (g->cur >= g->nsvc) {
                g->step = G_DESCS;
                g->cur = 0;
                g->at = g->nrep ? (uint32_t)g->rep[0].value + 1 : 0x10000;
                continue;
            }
            struct gatt_service *s = &g->svc[g->cur];
            if (!s->map_handle || s->map_done) {
                g->cur++;
                continue;
            }
            if (!s->map_len)
                return handle_req(g, q, ATT_READ_REQ, s->map_handle);
            handle_req(g, q, ATT_READ_BLOB_REQ, s->map_handle);
            put16(q + 3, (uint32_t)s->map_len);
            return 5;
        }
        case G_DESCS:
            if (g->cur >= g->nrep) {
                g->step = G_REFS;
                g->cur = 0;
                continue;
            }
            if (g->at <= g->rep[g->cur].end)
                return range_req(g, q, ATT_FIND_INFO_REQ, g->at,
                                 g->rep[g->cur].end, 0);
            if (++g->cur < g->nrep)
                g->at = (uint32_t)g->rep[g->cur].value + 1;
            continue;
        case G_REFS:
            if (g->cur >= g->nrep) {
                g->step = G_CCCDS;
                g->cur = 0;
                continue;
            }
            if (g->rep[g->cur].ref && !g->rep[g->cur].type)
                return handle_req(g, q, ATT_READ_REQ, g->rep[g->cur].ref);
            /* No reference: a report that notifies is an input (HOGP
               asks for the reference, but a device without one has
               only one report to give) */
            if (!g->rep[g->cur].ref && (g->rep[g->cur].props & PROP_NOTIFY))
                g->rep[g->cur].type = 1;
            g->cur++;
            continue;
        case G_CCCDS: {
            if (g->cur >= g->nrep) {
                g->step = G_DONE;
                continue;
            }
            const struct gatt_report *r = &g->rep[g->cur];
            if (r->type == 1 && r->cccd && (r->props & PROP_NOTIFY) && !r->on) {
                handle_req(g, q, ATT_WRITE_REQ, r->cccd);
                q[3] = 0x01;            /* notifications on */
                q[4] = 0x00;
                return 5;
            }
            g->cur++;
            continue;
        }
        default:
            return g->error ? -1 : 0;
        }
    }
}

int gatt_hid_begin(struct gatt_hid *g, uint8_t *req)
{
    memset(g, 0, sizeof(*g));
    g->step = G_SERVICES;
    g->at = 1;
    return ask(g, req);
}

/* "No more in that range": the phase moves on */
static void range_done(struct gatt_hid *g)
{
    g->at = 0x10000;
}

int gatt_hid_next(struct gatt_hid *g, const uint8_t *r, int n, uint8_t *q)
{
    if (g->step == G_DONE)
        return g->error ? -1 : 0;
    if (n < 1)
        return fail(g, GATT_BAD);

    if (r[0] == ATT_ERROR_RSP) {
        if (n < 5 || r[1] != g->asked)
            return fail(g, GATT_BAD);
        uint8_t code = r[4];
        if (code == ATT_E_NOT_FOUND &&
            (g->step == G_SERVICES || g->step == G_CHARS ||
             g->step == G_DESCS)) {
            range_done(g);
        } else if (g->step == G_MAP && g->asked == ATT_READ_BLOB_REQ &&
                   (code == ATT_E_NOT_LONG || code == ATT_E_INVALID_OFFSET)) {
            g->svc[g->cur].map_done = 1;
        } else if (code == 0x05 || code == 0x08 || code == 0x0C ||
                   code == 0x0F) {
            /* insufficient authentication, authorization, key size,
               encryption: the link is not what the device wants, and
               no question will get past that */
            return fail(g, code);
        } else if (g->step == G_REFS || g->step == G_CCCDS) {
            g->cur++;                   /* that report goes without */
        } else {
            return fail(g, code);
        }
        return ask(g, q);
    }

    /* Every question asked here has its answer one opcode up */
    if (r[0] != (uint8_t)(g->asked + 1))
        return fail(g, GATT_BAD);

    switch (g->step) {
    case G_SERVICES: {
        if (n < 2 || (r[1] != 6 && r[1] != 20) || (n - 2) % r[1] || n < 2 + r[1])
            return fail(g, GATT_BAD);
        int len = r[1];
        for (const uint8_t *p = r + 2; p + len <= r + n; p += len) {
            uint16_t start = get16(p), end = get16(p + 2);
            if (start < g->at || end < start)
                return fail(g, GATT_BAD);
            if (len == 6 && get16(p + 4) == UUID_HID && g->nsvc < GATT_SERVICES) {
                struct gatt_service *s = &g->svc[g->nsvc++];
                memset(s, 0, sizeof(*s));
                s->start = start;
                s->end = end;
            }
            g->at = (uint32_t)end + 1;
        }
        break;
    }
    case G_CHARS: {
        if (n < 2 || (r[1] != 7 && r[1] != 21) || (n - 2) % r[1] || n < 2 + r[1])
            return fail(g, GATT_BAD);
        int len = r[1];
        const struct gatt_service *s = &g->svc[g->cur];
        for (const uint8_t *p = r + 2; p + len <= r + n; p += len) {
            uint16_t decl = get16(p), value = get16(p + 3);
            if (decl < g->at || decl > s->end || value <= decl ||
                value > s->end)
                return fail(g, GATT_BAD);
            if (g->nch < GATT_CHARS) {
                struct gatt_char *c = &g->ch[g->nch++];
                c->decl = decl;
                c->value = value;
                c->props = p[2];
                c->uuid = len == 7 ? get16(p + 5) : 0;
                c->service = (uint8_t)g->cur;
            }
            g->at = (uint32_t)decl + 1;
        }
        break;
    }
    case G_MAP: {
        struct gatt_service *s = &g->svc[g->cur];
        int got = n - 1;
        int room = GATT_MAP_MAX - s->map_len;
        if (got > room)
            got = room;
        memcpy(s->map + s->map_len, r + 1, (uint32_t)got);
        s->map_len += got;
        /* A piece shorter than a packet's room is the last one */
        if (n - 1 < GATT_MTU - 1 || s->map_len >= GATT_MAP_MAX || !got)
            s->map_done = 1;
        break;
    }
    case G_DESCS: {
        if (n < 2 || (r[1] != 1 && r[1] != 2))
            return fail(g, GATT_BAD);
        int len = r[1] == 1 ? 4 : 18;
        if ((n - 2) % len || n < 2 + len)
            return fail(g, GATT_BAD);
        struct gatt_report *rep = &g->rep[g->cur];
        for (const uint8_t *p = r + 2; p + len <= r + n; p += len) {
            uint16_t h = get16(p);
            if (h < g->at || h > rep->end)
                return fail(g, GATT_BAD);
            if (len == 4 && get16(p + 2) == UUID_CCCD && !rep->cccd)
                rep->cccd = h;
            else if (len == 4 && get16(p + 2) == UUID_REPORT_REF && !rep->ref)
                rep->ref = h;
            g->at = (uint32_t)h + 1;
        }
        break;
    }
    case G_REFS:
        if (n < 3)
            return fail(g, GATT_BAD);
        g->rep[g->cur].id = r[1];
        /* 1 input, 2 output, 3 feature; anything else is none of ours */
        g->rep[g->cur].type = r[2] >= 1 && r[2] <= 3 ? r[2] : 0xFF;
        g->cur++;
        break;
    case G_CCCDS:
        if (n != 1)
            return fail(g, GATT_BAD);
        g->rep[g->cur].on = 1;
        g->cur++;
        break;
    }
    return ask(g, q);
}

int gatt_hid_report_of(const struct gatt_hid *g, uint16_t handle)
{
    for (int i = 0; i < g->nrep; i++)
        if (g->rep[i].on && g->rep[i].value == handle)
            return i;
    return -1;
}

int gatt_hid_inputs(const struct gatt_hid *g)
{
    int k = 0;
    for (int i = 0; i < g->nrep; i++)
        k += g->rep[i].on;
    return k;
}

int gatt_answer(const uint8_t *p, int n, uint8_t *out)
{
    if (n < 1)
        return 0;
    uint8_t op = p[0];
    if (op == ATT_INDICATE) {
        out[0] = ATT_CONFIRM;
        return 1;
    }
    /* Responses and notifications (odd opcodes), confirmations and
       commands (bit 6) want nothing back */
    if ((op & 1) || (op & 0x40) || op == ATT_CONFIRM)
        return 0;
    if (op == ATT_MTU_REQ) {
        out[0] = ATT_MTU_RSP;
        put16(out + 1, GATT_MTU);
        return 3;
    }
    out[0] = ATT_ERROR_RSP;
    out[1] = op;
    put16(out + 2, n >= 3 ? get16(p + 1) : 0);
    out[4] = ATT_E_NOT_SUPPORTED;
    return 5;
}

/* --- the device's name ------------------------------------------------
 *
 * A phone or a pair of earbuds advertising with no name has one in its
 * GAP service all the same: Device Name, 0x2A00. Read By Type over
 * every handle finds it without finding the service first, and Read
 * Blob takes the rest when one answer was full - only as far as a name
 * the list shows (GATT_NAME_KEEP), not the 248 bytes it may be.
 */
#define UUID_DEVICE_NAME    0x2A00

int gatt_name_begin(struct gatt_name *g, uint8_t *req)
{
    memset(g, 0, sizeof(*g));
    g->asked = ATT_READ_BY_TYPE;
    req[0] = ATT_READ_BY_TYPE;
    put16(req + 1, 0x0001);
    put16(req + 3, 0xFFFF);
    put16(req + 5, UUID_DEVICE_NAME);
    return 7;
}

static int name_more(struct gatt_name *g, const uint8_t *v, int n, int full,
                     uint8_t *req)
{
    for (int i = 0; i < n && g->len < GATT_NAME_MAX; i++)
        g->name[g->len++] = v[i];
    if (!full || g->len >= GATT_NAME_KEEP || g->len >= GATT_NAME_MAX)
        return 0;
    g->asked = ATT_READ_BLOB_REQ;
    req[0] = ATT_READ_BLOB_REQ;
    put16(req + 1, g->handle);
    put16(req + 3, (uint32_t)g->len);
    return 5;
}

int gatt_name_next(struct gatt_name *g, const uint8_t *rsp, int n,
                   uint8_t *req)
{
    if (n < 1 || !g->asked) {
        g->error = GATT_BAD;
        return -1;
    }
    if (rsp[0] == ATT_ERROR_RSP) {
        if (n < 5 || rsp[1] != g->asked) {
            g->error = GATT_BAD;
            return -1;
        }
        /* no more of a name already begun: what came is the name */
        if (g->asked == ATT_READ_BLOB_REQ &&
            (rsp[4] == ATT_E_NOT_LONG || rsp[4] == ATT_E_INVALID_OFFSET))
            return 0;
        g->error = rsp[4] ? rsp[4] : GATT_BAD;
        return -1;
    }
    if (g->asked == ATT_READ_BY_TYPE && rsp[0] == ATT_READ_BY_TYPE + 1) {
        /* the length of each entry, then the entries: the first is the
           name's handle and value */
        int each = n >= 2 ? rsp[1] : 0;
        uint16_t handle = n >= 4 ? get16(rsp + 2) : 0;
        if (each < 2 || 2 + each > n || !handle) {
            g->error = GATT_BAD;
            return -1;
        }
        g->handle = handle;
        return name_more(g, rsp + 4, each - 2, each - 2 == GATT_MTU - 4, req);
    }
    if (g->asked == ATT_READ_BLOB_REQ && rsp[0] == ATT_READ_BLOB_REQ + 1)
        return name_more(g, rsp + 1, n - 1, n - 1 == GATT_MTU - 1, req);
    g->error = GATT_BAD;
    return -1;
}
