/* The embedded controller: the small computer inside a laptop
 *
 * It reads the keyboard, charges the battery and sees the lid close. The
 * firmware's AML asks it for all of that through a space of 256 bytes, an
 * operation region named EmbeddedControl, which ACPICA leaves to the
 * system: without this file every method that looks there fails, and that
 * is the battery, the lid and most of what a laptop does with Fn held.
 *
 * Two ports (ACPI 6.5, chapter 12): a status and command one, and a data
 * one, as a keyboard controller's. The table ECDT names them for AML that
 * wants the controller before the namespace is ready; every machine has a
 * device PNP0C09 whose _CRS does.
 *
 * It speaks for itself by a bit in its status, SCI_EVT, and an interrupt
 * through a general purpose event. A question (QR_EC) is answered with a
 * number, and the firmware's method _Qxx of that number says what it
 * means: most often a Notify to the device it is about. The bit is looked
 * at every 30 ms and the interrupt left off. On many machines it comes for
 * every byte the controller sends or takes as well, on some without end,
 * and a key pressed is not waited for less than that by anybody.
 */

#include "acpi.h"                 /* ACPICA's */
#include "include/ec.h"
#include "include/io.h"
#include "include/kmutex.h"
#include "include/pit.h"
#include "include/printk.h"
#include "include/task.h"

#define ST_OUT     0x01           /* a byte for us waits in the data port */
#define ST_IN      0x02           /* ours is not taken yet */
#define ST_BURST   0x10
#define ST_EVENT   0x20

#define DO_READ    0x80
#define DO_WRITE   0x81
#define DO_BURST   0x82           /* nothing but us until DO_NORMAL */
#define DO_NORMAL  0x83
#define DO_QUERY   0x84
#define BURST_ACK  0x90

#define POLL_MS    30
#define PATIENCE   50             /* ticks: half a second */

static ACPI_HANDLE ec;
static uint16_t command, data;
static int needs_lock;            /* shared with the firmware's SMM */
static struct kmutex busy = KMUTEX_INIT("ec");
static uint32_t failures;

/* What it said, for 'acpi': on a laptop whose keys do nothing this tells
   a key nobody handles from one that never came */
#define SAID 12
static struct {
    uint8_t what;
    uint8_t known;                /* there is a _Qxx for it */
    uint32_t times;
} said[SAID];

/* (functions of their own, and called: the tests stop the machine at them
   and answer, QEMU having no such controller) */
static __attribute__((noipa)) uint8_t ec_port_in(uint16_t port)
{
    return inb(port);
}

static __attribute__((noipa)) void ec_port_out(uint16_t port, uint8_t value)
{
    outb(port, value);
}

/* Until the bit is as wanted. It answers within microseconds as a rule,
   and within hundreds of milliseconds when it is talking to the battery.
   All ones is what a port nobody answers at reads as. */
static int wait_for(uint8_t bit, uint8_t want)
{
    uint32_t start = pit_ticks();
    for (int i = 0;; i++) {
        uint8_t s = ec_port_in(command);
        if (s != 0xFF && (s & bit) == want)
            return 1;
        if ((s == 0xFF && i >= 10) || pit_ticks() - start > PATIENCE)
            return 0;
        if (i < 100)
            AcpiOsStall(i < 20 ? 10 : 50);
        else
            task_sleep(10);
    }
}

static int transact(uint8_t what, const uint8_t *out, int n, uint8_t *in)
{
    /* The answer to a question given up on is not one to this */
    for (int i = 0; i < 4; i++) {
        uint8_t s = ec_port_in(command);
        if (s == 0xFF || !(s & ST_OUT))
            break;
        ec_port_in(data);
    }
    if (!wait_for(ST_IN, 0))
        return 0;
    ec_port_out(command, what);
    for (int i = 0; i < n; i++) {
        if (!wait_for(ST_IN, 0))
            return 0;
        ec_port_out(data, out[i]);
    }
    if (!in)
        return wait_for(ST_IN, 0);
    if (!wait_for(ST_OUT, ST_OUT))
        return 0;
    *in = ec_port_in(data);
    return 1;
}

/* Twice: one answer in thousands gets lost while the controller is busy
   with something it holds more important */
static int ask(uint8_t what, const uint8_t *out, int n, uint8_t *in)
{
    if (transact(what, out, n, in) || transact(what, out, n, in))
        return 1;
    failures++;
    return 0;
}

static int take(UINT32 *lock)
{
    kmutex_lock(&busy);
    if (needs_lock && ACPI_FAILURE(AcpiAcquireGlobalLock(1000, lock))) {
        kmutex_unlock(&busy);
        return 0;
    }
    return 1;
}

static void let_go(UINT32 lock)
{
    if (needs_lock)
        AcpiReleaseGlobalLock(lock);
    kmutex_unlock(&busy);
}

/* ACPICA's: the AML reads or writes 'bits' at 'at'. A field wider than a
   number comes whole, 'value' being then as many bytes. */
static ACPI_STATUS on_access(UINT32 function, ACPI_PHYSICAL_ADDRESS at,
                             UINT32 bits, UINT64 *value, void *context,
                             void *region)
{
    (void)context;
    (void)region;
    uint8_t *v = (uint8_t *)value;
    UINT32 n = bits / 8, lock = 0;
    if (!value || !n || bits % 8 || at > 0xFF || at + n > 0x100)
        return AE_BAD_PARAMETER;
    if (!take(&lock))
        return AE_TIME;

    /* Two bytes of one number are read with the controller held to it, or
       the number could change in between */
    uint8_t ack = 0;
    int burst = n > 1 && transact(DO_BURST, NULL, 0, &ack) &&
                ack == BURST_ACK;
    int ok = 1;
    for (UINT32 i = 0; i < n && ok; i++) {
        uint8_t out[2] = { (uint8_t)(at + i), v[i] };
        ok = function == ACPI_READ ? ask(DO_READ, out, 1, &v[i])
                                   : ask(DO_WRITE, out, 2, NULL);
    }
    if (burst && (ec_port_in(command) & ST_BURST))
        transact(DO_NORMAL, NULL, 0, NULL);
    let_go(lock);
    return ok ? AE_OK : AE_TIME;
}

/* --- what it has to say -------------------------------------------------- */

static void remember(uint8_t what, int known)
{
    for (int i = 0; i < SAID; i++)
        if (!said[i].times || said[i].what == what) {
            said[i].what = what;
            said[i].known = (uint8_t)known;
            said[i].times++;
            return;
        }
}

static void answer(uint8_t what)
{
    static const char hex[] = "0123456789ABCDEF";
    char name[] = { '_', 'Q', hex[what >> 4], hex[what & 15], 0 };
    ACPI_STATUS s = AcpiEvaluateObject(ec, name, NULL, NULL);
    remember(what, s != AE_NOT_FOUND);
    if (ACPI_FAILURE(s) && s != AE_NOT_FOUND)
        printk("[acpi] %s of the embedded controller: %s\n", name,
               AcpiFormatException(s));
}

static void ec_thread(void *arg)
{
    (void)arg;
    for (;;) {
        uint8_t s = ec_port_in(command);
        /* as many as it has, within reason */
        for (int i = 0; i < 16 && s != 0xFF && (s & ST_EVENT); i++) {
            uint8_t what = 0;
            UINT32 lock = 0;
            if (!take(&lock))
                break;
            int ok = transact(DO_QUERY, NULL, 0, &what);
            let_go(lock);
            if (!ok || !what)     /* 0: nothing after all */
                break;
            answer(what);
            s = ec_port_in(command);
        }
        task_sleep(POLL_MS);
    }
}

/* --- finding it ----------------------------------------------------------- */

static ACPI_STATUS on_resource(ACPI_RESOURCE *res, void *context)
{
    uint16_t *ports = context;
    uint16_t port = 0;
    if (res->Type == ACPI_RESOURCE_TYPE_IO)
        port = (uint16_t)res->Data.Io.Minimum;
    else if (res->Type == ACPI_RESOURCE_TYPE_FIXED_IO)
        port = (uint16_t)res->Data.FixedIo.Address;
    if (port && !ports[0])
        ports[0] = port;          /* the data port comes first */
    else if (port && !ports[1])
        ports[1] = port;
    return AE_OK;
}

static ACPI_STATUS on_device(ACPI_HANDLE dev, UINT32 depth, void *context,
                             void **ret)
{
    (void)depth;
    (void)context;
    (void)ret;
    uint16_t ports[2] = { 0, 0 };
    AcpiWalkResources(dev, METHOD_NAME__CRS, on_resource, ports);
    if (!ports[0] || !ports[1])
        return AE_OK;
    ec = dev;
    data = ports[0];
    command = ports[1];
    return AE_CTRL_TERMINATE;
}

static void look_at_lock(void)
{
    ACPI_OBJECT o;
    ACPI_BUFFER b = { sizeof(o), &o };
    needs_lock = ACPI_SUCCESS(AcpiEvaluateObjectTyped(
                     ec, "_GLK", NULL, &b, ACPI_TYPE_INTEGER)) &&
                 o.Integer.Value;
}

void ec_early(void)
{
    ACPI_TABLE_HEADER *t;
    if (ACPI_FAILURE(AcpiGetTable("ECDT", 1, &t)))
        return;
    ACPI_TABLE_ECDT *e = (ACPI_TABLE_ECDT *)t;
    /* A name that leads nowhere, or registers that are not two ports:
       some firmware has such a table left over, and a right device */
    if (t->Length <= sizeof(*e) ||
        e->Control.SpaceId != ACPI_ADR_SPACE_SYSTEM_IO ||
        e->Data.SpaceId != ACPI_ADR_SPACE_SYSTEM_IO ||
        !e->Control.Address || !e->Data.Address ||
        !((const char *)e)[sizeof(*e)] ||
        ACPI_FAILURE(AcpiGetHandle(NULL, (char *)e + sizeof(*e), &ec))) {
        ec = NULL;
        return;
    }
    command = (uint16_t)e->Control.Address;
    data = (uint16_t)e->Data.Address;
    look_at_lock();
    /* (_REG, which tells the AML that the space is there, is for when the
       devices have been initialised) */
    if (ACPI_FAILURE(AcpiInstallAddressSpaceHandlerNo_Reg(
            ec, ACPI_ADR_SPACE_EC, on_access, NULL, NULL)))
        ec = NULL;
}

int ec_find(void)
{
    if (ec) {
        AcpiExecuteRegMethods(ec, ACPI_ADR_SPACE_EC);
        return 1;
    }
    AcpiGetDevices("PNP0C09", on_device, NULL, NULL);
    if (!ec)
        return 0;
    look_at_lock();
    ACPI_STATUS s = AcpiInstallAddressSpaceHandler(ec, ACPI_ADR_SPACE_EC,
                                                   on_access, NULL, NULL);
    if (ACPI_FAILURE(s)) {
        printk("[ !! ] ACPI: the embedded controller: %s\n",
               AcpiFormatException(s));
        ec = NULL;
    }
    return ec != NULL;
}

void ec_listen(void)
{
    if (ec)
        task_create("ec", ec_thread, 0);
}

void ec_report(void)
{
    if (!ec) {
        printk("embedded controller: none\n");
        return;
    }
    printk("embedded controller: ports %x and %x%s, %u question(s) without "
           "an answer\n", data, command,
           needs_lock ? ", shared with the firmware" : "", failures);
    for (int i = 0; i < SAID && said[i].times; i++)
        printk("  _Q%x%x: %u time(s)%s\n", said[i].what >> 4,
               said[i].what & 15, said[i].times,
               said[i].known ? "" : ", and the firmware has no method for it");
}
