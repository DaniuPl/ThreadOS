#ifndef THREADOS_GATT_H
#define THREADOS_GATT_H

#include <stdint.h>

/* GATT, the client's side, for HID over GATT (kernel/gatt.c): what a
   Bluetooth LE keyboard or mouse has, found by asking its attribute
   database one question at a time. The answers come from the device
   and are checked, never trusted. */

#define GATT_MTU      23        /* ATT's default; reports fit in it */
#define GATT_SERVICES 2         /* HID services on one device */
#define GATT_CHARS    32
#define GATT_REPORTS  8
#define GATT_MAP_MAX  512       /* HOGP's limit on a Report Map */
#define GATT_REQ_MAX  7         /* the longest question asked */

/* Why it stopped: an ATT error code (1..0xFF), or one of these */
#define GATT_NO_HID   0x100     /* the device has no HID service */
#define GATT_BAD      0x101     /* an answer that does not hold up */

struct gatt_report {
    uint16_t value;             /* the Report's value handle */
    uint16_t end;               /* the last handle of its descriptors */
    uint16_t cccd;              /* its Client Characteristic Configuration */
    uint16_t ref;               /* its Report Reference */
    uint8_t props;              /* the characteristic's properties */
    uint8_t service;            /* which HID service it is in */
    uint8_t id;                 /* the report id, from the Report Reference */
    uint8_t type;               /* 1 input, 2 output, 3 feature; 0 unknown */
    uint8_t on;                 /* its notifications are switched on */
};

struct gatt_service {
    uint16_t start, end;
    uint16_t map_handle;        /* the Report Map's value */
    uint8_t map_done;
    int map_len;
    uint8_t map[GATT_MAP_MAX];
};

struct gatt_char {
    uint16_t decl, value, uuid; /* uuid 0: a 128-bit one, not ours */
    uint8_t props;
    uint8_t service;
};

struct gatt_hid {
    int step;
    int cur;                    /* the service or report being asked about */
    uint32_t at;                /* the handle to go on from (0x10000: none) */
    uint8_t asked;              /* the opcode of the question out */
    int error;
    int nsvc, nch, nrep;
    struct gatt_service svc[GATT_SERVICES];
    struct gatt_char ch[GATT_CHARS];
    struct gatt_report rep[GATT_REPORTS];
};

/* The first question into req (GATT_REQ_MAX bytes); returns its length */
int gatt_hid_begin(struct gatt_hid *g, uint8_t *req);

/* One answer in, the next question out: > 0 its length, 0 = all found
   (the input reports switched on), -1 = given up, g->error says why */
int gatt_hid_next(struct gatt_hid *g, const uint8_t *rsp, int n, uint8_t *req);

/* Which report a notification of this handle carries, or -1 */
int gatt_hid_report_of(const struct gatt_hid *g, uint16_t handle);

/* How many input reports were switched on */
int gatt_hid_inputs(const struct gatt_hid *g);

/* The device's name (GAP's Device Name), for a device that advertises
   none: what came of it, as the device sent it */
#define GATT_NAME_MAX  48       /* kept: room for two answers and more */
#define GATT_NAME_KEEP 32       /* asked for: no more than a name shows */

struct gatt_name {
    uint8_t asked;              /* the opcode of the question out */
    uint16_t handle;            /* the name's */
    int len;
    uint8_t name[GATT_NAME_MAX];
    int error;
};

/* The first question into req (GATT_REQ_MAX bytes); returns its length */
int gatt_name_begin(struct gatt_name *g, uint8_t *req);

/* One answer in, the next question out: > 0 its length, 0 = the name
   is in g (len 0: an empty one), -1 = none to be had, g->error says why */
int gatt_name_next(struct gatt_name *g, const uint8_t *rsp, int n,
                   uint8_t *req);

/* A request the DEVICE sent us - some read the host's own database -
   answered as a host with none: an MTU exchange with ours, anything
   else "not supported"; an indication, its confirmation. Returns the
   answer's length into out (room for 5 bytes), or 0 when no answer is
   due (a command, a notification, a response). */
int gatt_answer(const uint8_t *pdu, int n, uint8_t *out);

#endif
