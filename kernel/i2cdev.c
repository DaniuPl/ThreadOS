/* What is on the machine's I2C buses, by the firmware's account
 *
 * A PCI or USB device is found by asking the bus. An I2C one cannot be:
 * it answers to its address and to nothing else, and asking every
 * address is how laptops were bricked (some answer by writing to a
 * voltage regulator). So the firmware's AML has it all written down -
 * a device whose compatible id is PNP0C50, "HID over I2C", with
 *
 *   _CRS   the controller it is wired to, its address there and its
 *          speed
 *   _DSM   which of its registers holds its HID descriptor
 *
 * and the controller is a device of the AML too: on PCI (Intel's since
 * Skylake), or at a fixed address that only its own _CRS knows (AMD's,
 * and Intel's before that). Both have to be switched on first, which is
 * AML again: _PS0, and the _ON of the power resources they name.
 *
 * What is found goes to the driver, kernel/rust/i2chid.rs, in plain
 * numbers. This file also keeps what became of it for the list of
 * devices, and gives reports of the devices that act as a mouse or a
 * keyboard to the code that has them from USB and Bluetooth.
 */

#include "acpi.h"                 /* ACPICA's */
#include "include/i2cdev.h"
#include "include/hidin.h"
#include "include/pci.h"
#include "include/devices.h"
#include "include/printk.h"
#include "include/task.h"

static struct i2c_place places[I2CDEV_MAX];
static int nplaces;

static struct found {
    int state;
    int is;
    uint16_t vendor, product;
    const char *why;
    int on_pci;                   /* its controller is this one */
    struct pci_dev pci;
    struct hid_map map;           /* a mouse's or a keyboard's */
    struct hidin in;
} found[I2CDEV_MAX];

/* --- the firmware's side ----------------------------------------------- */

/* Methods most devices do without: their absence is no error */
static void run(ACPI_HANDLE dev, const char *method)
{
    AcpiEvaluateObject(dev, (ACPI_STRING)method, NULL, NULL);
}

/* Full power, as ACPI has it: the power resources of the working state,
   then the device's own word for it */
static void switch_on(ACPI_HANDLE dev)
{
    ACPI_BUFFER buf = { ACPI_ALLOCATE_BUFFER, NULL };
    if (ACPI_SUCCESS(AcpiEvaluateObjectTyped(dev, "_PR0", NULL, &buf,
                                             ACPI_TYPE_PACKAGE))) {
        ACPI_OBJECT *p = buf.Pointer;
        for (uint32_t i = 0; i < p->Package.Count; i++) {
            ACPI_OBJECT *e = &p->Package.Elements[i];
            if (e->Type == ACPI_TYPE_LOCAL_REFERENCE && e->Reference.Handle)
                run(e->Reference.Handle, "_ON");
        }
        AcpiOsFree(buf.Pointer);
    }
    run(dev, "_PS0");
}

static int integer(ACPI_HANDLE dev, const char *method, uint64_t *out)
{
    ACPI_OBJECT o;
    ACPI_BUFFER buf = { sizeof(o), &o };
    if (ACPI_FAILURE(AcpiEvaluateObjectTyped(dev, (ACPI_STRING)method, NULL,
                                             &buf, ACPI_TYPE_INTEGER)))
        return 0;
    *out = o.Integer.Value;
    return 1;
}

/* Which register the HID descriptor is in: function 1 of the _DSM with
   HID over I2C's own number, 3CDFF6F7-4267-4555-AD05-B30A3D8938DE */
static int descriptor_register(ACPI_HANDLE dev, uint16_t *out)
{
    static uint8_t uuid[16] = {
        0xF7, 0xF6, 0xDF, 0x3C, 0x67, 0x42, 0x55, 0x45,
        0xAD, 0x05, 0xB3, 0x0A, 0x3D, 0x89, 0x38, 0xDE,
    };
    ACPI_OBJECT args[4];
    args[0].Type = ACPI_TYPE_BUFFER;
    args[0].Buffer.Length = sizeof(uuid);
    args[0].Buffer.Pointer = uuid;
    args[1].Type = ACPI_TYPE_INTEGER;
    args[1].Integer.Value = 1;
    args[2].Type = ACPI_TYPE_INTEGER;
    args[2].Integer.Value = 1;
    args[3].Type = ACPI_TYPE_PACKAGE;
    args[3].Package.Count = 0;
    args[3].Package.Elements = NULL;
    ACPI_OBJECT_LIST list = { 4, args };
    ACPI_OBJECT o;
    ACPI_BUFFER buf = { sizeof(o), &o };
    if (ACPI_FAILURE(AcpiEvaluateObjectTyped(dev, "_DSM", &list, &buf,
                                             ACPI_TYPE_INTEGER)) ||
        o.Integer.Value > 0xFFFF)
        return 0;
    *out = (uint16_t)o.Integer.Value;
    return 1;
}

struct wire {
    ACPI_HANDLE dev, controller;
    uint16_t address;
    uint32_t speed;
};

static ACPI_STATUS on_wire(ACPI_RESOURCE *r, void *context)
{
    struct wire *w = context;
    if (w->controller || r->Type != ACPI_RESOURCE_TYPE_SERIAL_BUS ||
        r->Data.CommonSerialBus.Type != ACPI_RESOURCE_SERIAL_TYPE_I2C)
        return AE_OK;
    ACPI_RESOURCE_I2C_SERIALBUS *i = &r->Data.I2cSerialBus;
    /* an address of zero is how some firmware says "not on this model" */
    if (!i->ResourceSource.StringPtr || !i->SlaveAddress ||
        i->SlaveAddress > 0x7F)
        return AE_OK;
    if (ACPI_FAILURE(AcpiGetHandle(w->dev, i->ResourceSource.StringPtr,
                                   &w->controller)))
        w->controller = NULL;
    w->address = i->SlaveAddress;
    w->speed = i->ConnectionSpeed;
    return AE_OK;
}

static ACPI_STATUS memory_of(ACPI_RESOURCE *r, void *context)
{
    uint64_t *at = context;
    ACPI_RESOURCE_ADDRESS64 a;
    if (*at)
        return AE_OK;
    if (r->Type == ACPI_RESOURCE_TYPE_FIXED_MEMORY32)
        *at = r->Data.FixedMemory32.Address;
    else if (r->Type == ACPI_RESOURCE_TYPE_MEMORY32)
        *at = r->Data.Memory32.Minimum;
    else if (ACPI_SUCCESS(AcpiResourceToAddress64(r, &a)) &&
             a.ResourceType == ACPI_MEMORY_RANGE)
        *at = a.Address.Minimum;
    return AE_OK;
}

/* Which of Intel's own registers are around a controller that the AML
   describes: told by its name. One we do not know has none, and the
   driver looks before it touches anything more. */
static uint32_t wrap_of(ACPI_HANDLE dev)
{
    static const struct { const char *id; uint32_t wrap; } known[] = {
        { "INT33C2", I2C_WRAP_ACPI }, { "INT33C3", I2C_WRAP_ACPI },
        { "INT3432", I2C_WRAP_ACPI }, { "INT3433", I2C_WRAP_ACPI },
        { "80860F41", I2C_WRAP_ACPI }, { "808622C1", I2C_WRAP_ACPI },
        { "INT3442", I2C_WRAP_PCI }, { "INT3443", I2C_WRAP_PCI },
        { "INT3444", I2C_WRAP_PCI }, { "INT3445", I2C_WRAP_PCI },
        { "INT3446", I2C_WRAP_PCI }, { "INT3447", I2C_WRAP_PCI },
        { "80860AAC", I2C_WRAP_PCI }, { "80865AAC", I2C_WRAP_PCI },
    };
    ACPI_DEVICE_INFO *info;
    uint32_t wrap = I2C_WRAP_NONE;
    if (ACPI_FAILURE(AcpiGetObjectInfo(dev, &info)))
        return wrap;
    if (info->Valid & ACPI_VALID_HID)
        for (unsigned i = 0; i < sizeof(known) / sizeof(known[0]); i++) {
            const char *a = known[i].id, *b = info->HardwareId.String;
            while (*a && *a == *b)
                a++, b++;
            if (*a == *b)
                wrap = known[i].wrap;
        }
    AcpiOsFree(info);
    return wrap;
}

/* A controller on PCI: awake (its registers do not answer while the
   firmware has it asleep in D3) and answering at the address in its
   BAR, which waking may clear */
static uint64_t wake_pci(struct pci_dev *d)
{
    uint32_t low = pci_config_read(d->bus, d->slot, d->func, 0x10);
    uint32_t high = (low & 0x6) == 0x4
                    ? pci_config_read(d->bus, d->slot, d->func, 0x14) : 0;
    uint32_t cmd = pci_config_read(d->bus, d->slot, d->func, 0x04);
    if ((low & 1) || !((low & ~0xFu) | high))
        return 0;
    if (cmd >> 16 & 0x10) {
        uint32_t cap = pci_config_read(d->bus, d->slot, d->func, 0x34) & 0xFC;
        for (int i = 0; cap && i < 48; i++) {
            uint32_t c = pci_config_read(d->bus, d->slot, d->func, (int)cap);
            if ((c & 0xFF) == 0x01) {         /* power management */
                int at = (int)cap + 4;
                uint32_t pm = pci_config_read(d->bus, d->slot, d->func, at);
                if (pm & 3) {
                    /* (the state-change bit clears when written as one) */
                    pci_config_write(d->bus, d->slot, d->func, at,
                                     pm & ~0x8003u);
                    task_sleep(20);
                }
                break;
            }
            cap = c >> 8 & 0xFC;
        }
    }
    pci_config_write(d->bus, d->slot, d->func, 0x10, low);
    if (high)
        pci_config_write(d->bus, d->slot, d->func, 0x14, high);
    /* the status half is cleared by ones, so it is written as zeros */
    pci_config_write(d->bus, d->slot, d->func, 0x04, (cmd & 0xFFFF) | 0x6);
    return (uint64_t)high << 32 | (low & ~0xFu);
}

/* The PCI device the AML's controller is: _ADR is its slot and function
   on its parent's bus, and these are all part of the chipset, bus 0 */
static int pci_of(ACPI_HANDLE dev, struct pci_dev *out)
{
    uint64_t adr;
    uint32_t cls;
    if (!integer(dev, "_ADR", &adr))
        return 0;
    for (int i = 0; pci_enumerate(i, out, &cls) > 0; i++)
        if (out->bus == 0 && (uint32_t)out->slot == (adr >> 16 & 0xFFFF) &&
            (uint32_t)out->func == (adr & 0xFFFF))
            return 1;
    return 0;
}

/* How long the clock is to be high and low, and the data held after it:
   measured by the board's maker */
static void clock_shape(ACPI_HANDLE dev, struct i2c_place *p)
{
    ACPI_BUFFER buf = { ACPI_ALLOCATE_BUFFER, NULL };
    if (ACPI_FAILURE(AcpiEvaluateObjectTyped(
            dev, p->speed >= 400000 ? "FMCN" : "SSCN", NULL, &buf,
            ACPI_TYPE_PACKAGE)))
        return;
    ACPI_OBJECT *o = buf.Pointer;
    if (o->Package.Count >= 3 &&
        o->Package.Elements[0].Type == ACPI_TYPE_INTEGER &&
        o->Package.Elements[1].Type == ACPI_TYPE_INTEGER &&
        o->Package.Elements[2].Type == ACPI_TYPE_INTEGER) {
        p->high = (uint32_t)o->Package.Elements[0].Integer.Value;
        p->low = (uint32_t)o->Package.Elements[1].Integer.Value;
        p->hold = (uint32_t)o->Package.Elements[2].Integer.Value;
    }
    AcpiOsFree(buf.Pointer);
}

static ACPI_STATUS found_device(ACPI_HANDLE dev, UINT32 depth, void *context,
                                void **ret)
{
    (void)depth;
    (void)context;
    (void)ret;
    char name[5] = "";
    ACPI_BUFFER nb = { sizeof(name), name };
    AcpiGetName(dev, ACPI_SINGLE_NAME, &nb);

    if (nplaces == I2CDEV_MAX) {
        printk("[ !! ] I2C: %s is one device too many\n", name);
        return AE_OK;
    }
    struct i2c_place p = { 0 };
    struct wire w = { .dev = dev };
    AcpiWalkResources(dev, METHOD_NAME__CRS, on_wire, &w);
    if (!w.controller)
        return AE_OK;             /* on another kind of bus, or not at all */
    p.address = w.address;
    p.speed = w.speed;
    if (!descriptor_register(dev, &p.descriptor)) {
        printk("[ !! ] I2C: the firmware does not say how to speak to %s\n",
               name);
        return AE_OK;
    }

    struct found *f = &found[nplaces];
    switch_on(w.controller);
    AcpiWalkResources(w.controller, METHOD_NAME__CRS, memory_of, &p.regs);
    if (p.regs) {
        p.wrap = wrap_of(w.controller);
    } else if (pci_of(w.controller, &f->pci)) {
        f->on_pci = 1;
        device_claim(&f->pci, "dwi2c");
        p.regs = wake_pci(&f->pci);
        p.wrap = f->pci.vendor == 0x8086 ? I2C_WRAP_PCI : I2C_WRAP_NONE;
    }
    if (!p.regs) {
        printk("[ !! ] I2C: the firmware gave %s's controller no address\n",
               name);
        if (f->on_pci)
            device_trouble(&f->pci, DEV_FAILED, "it has no address");
        f->on_pci = 0;
        return AE_OK;
    }
    clock_shape(w.controller, &p);
    switch_on(dev);
    printk("[i2c] %s: address %x, descriptor in register %x, "
           "controller at %p\n", name, (uint32_t)p.address,
           (uint32_t)p.descriptor, (void *)(uintptr_t)p.regs);
    f->state = DEV_STARTING;
    places[nplaces++] = p;
    return AE_OK;
}

void i2cdev_start(void)
{
    AcpiGetDevices("PNP0C50", found_device, NULL, NULL);
    /* the same thing under Microsoft's newer name */
    AcpiGetDevices("ACPI0C50", found_device, NULL, NULL);
    if (nplaces)
        i2chid_start(places, nplaces);
}

/* --- the driver's side -------------------------------------------------- */

void i2cdev_state(int index, int state, int is, uint16_t vendor,
                  uint16_t product, const char *why)
{
    if (index < 0 || index >= nplaces)
        return;
    struct found *f = &found[index];
    f->is = is;
    f->vendor = vendor;
    f->product = product;
    f->why = why;
    f->state = state;
    if (!f->on_pci)
        return;
    if (state == DEV_WORKING)
        device_up(&f->pci);
    else
        device_trouble(&f->pci, state, why);
}

int i2cdev_layout(int index, const uint8_t *desc, uint32_t len)
{
    if (index < 0 || index >= nplaces)
        return -1;
    struct found *f = &found[index];
    if (hid_parse(desc, (int)len, &f->map) < 0)
        return -1;
    f->in.ndown = 0;
    int kinds = hidin_kinds(&f->map);
    return kinds & HIDIN_POINTER ? I2C_IS_MOUSE :
           kinds & HIDIN_KEYS ? I2C_IS_KEYBOARD : I2C_IS_OTHER;
}

void i2cdev_report(int index, const uint8_t *report, uint32_t len)
{
    if (index >= 0 && index < nplaces)
        hidin_report(&found[index].map, &found[index].in, report, (int)len);
}

int i2cdev_get(int index, struct device_info *o)
{
    if (index < 0 || index >= nplaces)
        return 0;
    static const char *const kind[] = {
        [I2C_IS_UNKNOWN] = "I2C device", [I2C_IS_TOUCHPAD] = "touchpad",
        [I2C_IS_MOUSE] = "touchpad", [I2C_IS_KEYBOARD] = "keyboard",
        [I2C_IS_OTHER] = "input device",
    };
    const struct found *f = &found[index];
    o->bus = DEV_BUS_I2C;
    o->where[0] = (uint8_t)places[index].address;
    o->vendor = f->vendor;
    o->device = f->product;
    o->state = (uint8_t)f->state;
    int i = 0;
    for (const char *s = kind[f->is]; *s; s++)
        o->name[i++] = *s;
    if (f->state == DEV_WORKING && f->is == I2C_IS_OTHER) {
        /* It answers, and nothing here listens to a touch screen */
        o->state = DEV_NO_DRIVER;
        return 1;
    }
    const char *d = "i2chid";
    for (i = 0; d[i]; i++)
        o->driver[i] = d[i];
    for (i = 0; f->why && f->why[i] && i < (int)sizeof(o->why) - 1; i++)
        o->why[i] = f->why[i];
    return 1;
}

int i2cdev_pointer(void)
{
    for (int i = 0; i < nplaces; i++)
        if (found[i].state == DEV_WORKING &&
            (found[i].is == I2C_IS_TOUCHPAD || found[i].is == I2C_IS_MOUSE))
            return 1;
    return 0;
}
