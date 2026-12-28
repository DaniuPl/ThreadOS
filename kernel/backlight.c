/* How bright a laptop's screen is, and the keys that change it
 *
 * Two hands can be on the light. Intel's graphics drives it by a pulse
 * whose registers are known (kernel/rust/intelbl.rs); that one is taken
 * where it is found running, because firmware written for Windows 8 and
 * later expects the graphics driver to do it and often does nothing when
 * asked itself. Everywhere else the firmware is asked: a device with _BCL,
 * the list of levels it has, and _BCM, which sets one.
 *
 * The keys come from the firmware either way. The embedded controller or
 * the chipset says that one was pressed, the AML passes it on as a Notify
 * to the panel's device, 0x86 for brighter and 0x87 for darker (ACPI 6.5,
 * appendix B). A USB or Bluetooth keyboard sends them itself
 * (kernel/hidin.c). For the Notify to come, the firmware wants to be told
 * that a system is there which does the work: by _DOS, and on Intel's by a
 * word in the memory it shares with the graphics driver, the OpRegion.
 */

#include "acpi.h"                 /* ACPICA's */
#include "include/backlight.h"
#include "include/config.h"
#include "include/kmutex.h"
#include "include/pci.h"
#include "include/pit.h"
#include "include/printk.h"

#define LEVELS 101

/* Of the pulse's period the dimmest is this much, in thousandths: less,
   and some panels go out altogether */
#define DIMMEST 40

static enum { NOBODY, INTEL, FIRMWARE } hand;
static volatile int ready;               /* there is a light, and it is set */
static volatile uint32_t moves;
static struct kmutex busy = KMUTEX_INIT("brightness");
static volatile int level;               /* what is chosen, 0..100 */
static int is_dark;

static ACPI_HANDLE panel;
static uint8_t levels[LEVELS];           /* the firmware's, rising */
static int nlevels;
static volatile int queued;

static int written = -1;                 /* the setting 'brightness' */
static uint32_t chosen_at;

/* --- the firmware's levels ------------------------------------------------ */

static int nearest(int percent)
{
    int best = 0;
    for (int i = 1; i < nlevels; i++) {
        int a = levels[i] - percent, b = levels[best] - percent;
        if ((a < 0 ? -a : a) < (b < 0 ? -b : b))
            best = i;
    }
    return best;
}

/* A method that takes one number */
static void tell(ACPI_HANDLE dev, const char *method, int value)
{
    ACPI_OBJECT arg = { .Integer = { ACPI_TYPE_INTEGER, (UINT64)value } };
    ACPI_OBJECT_LIST args = { 1, &arg };
    AcpiEvaluateObject(dev, (ACPI_STRING)method, &args, NULL);
}

/* In ACPICA's own thread: a method can take its time, and the one who
   moves a slider is the desktop */
static void ask_firmware(void *context)
{
    (void)context;
    queued = 0;
    tell(panel, "_BCM", is_dark ? levels[0] : level);
}

/* (with 'busy' held) */
static void apply(void)
{
    if (hand == INTEL)
        intelbl_set(is_dark ? 0 : DIMMEST +
                    ((1000 - DIMMEST) * level + 50) / 100);
    else if (hand == FIRMWARE && !__atomic_exchange_n(&queued, 1,
                                                      __ATOMIC_ACQ_REL) &&
             ACPI_FAILURE(AcpiOsExecute(OSL_NOTIFY_HANDLER, ask_firmware,
                                        NULL)))
        queued = 0;
}

static int read_levels(ACPI_HANDLE dev)
{
    ACPI_BUFFER b = { ACPI_ALLOCATE_BUFFER, NULL };
    uint8_t has[LEVELS] = { 0 };
    int n = 0, first = -1;
    if (ACPI_FAILURE(AcpiEvaluateObjectTyped(dev, "_BCL", NULL, &b,
                                             ACPI_TYPE_PACKAGE)))
        return 0;
    ACPI_OBJECT *p = b.Pointer;
    for (UINT32 i = 0; i < p->Package.Count; i++) {
        ACPI_OBJECT *e = &p->Package.Elements[i];
        if (e->Type != ACPI_TYPE_INTEGER || e->Integer.Value >= LEVELS)
            continue;
        /* the first two are what it takes by itself on the mains and on
           the battery, and are in the list a second time */
        if (i == 0)
            first = (int)e->Integer.Value;
        if (i >= 2)
            has[e->Integer.Value] = 1;
    }
    AcpiOsFree(b.Pointer);
    for (int i = 0; i < LEVELS; i++)
        if (has[i])
            levels[n++] = (uint8_t)i;
    if (n < 2)
        return 0;
    nlevels = n;

    /* Now: what _BQC says, where it says a level there is - some
       firmware counts them instead */
    ACPI_OBJECT o;
    ACPI_BUFFER out = { sizeof(o), &o };
    if (ACPI_SUCCESS(AcpiEvaluateObjectTyped(dev, "_BQC", NULL, &out,
                                             ACPI_TYPE_INTEGER)) &&
        o.Integer.Value < LEVELS && has[o.Integer.Value])
        level = (int)o.Integer.Value;
    else
        level = first >= 0 ? levels[nearest(first)] : levels[n - 1];
    return 1;
}

/* --- the keys -------------------------------------------------------------- */

static void on_panel(ACPI_HANDLE dev, UINT32 what, void *context)
{
    (void)dev;
    (void)context;
    switch (what) {
    case 0x85:                            /* one key for both: round */
        if (level >= 100)
            backlight_set(0);
        else
            backlight_step(1);
        break;
    case 0x86: backlight_step(1); break;
    case 0x87: backlight_step(0); break;
    case 0x88: backlight_set(0); break;
    }
}

static ACPI_STATUS on_device(ACPI_HANDLE dev, UINT32 depth, void *context,
                             void **ret)
{
    ACPI_HANDLE h;
    (void)depth;
    (void)context;
    (void)ret;
    /* A graphics card: the keys are ours to act on, and the light not to
       change by itself when the charger is pulled out */
    if (ACPI_SUCCESS(AcpiGetHandle(dev, "_DOS", &h)))
        tell(dev, "_DOS", 4);
    if (ACPI_FAILURE(AcpiGetHandle(dev, "_BCL", &h)) ||
        ACPI_FAILURE(AcpiGetHandle(dev, "_BCM", &h)))
        return AE_OK;
    /* (on a machine with two graphics cards both have a panel, and the
       key's Notify may go to either) */
    AcpiInstallNotifyHandler(dev, ACPI_DEVICE_NOTIFY, on_panel, NULL);
    if (hand == NOBODY && read_levels(dev)) {
        panel = dev;
        hand = FIRMWARE;
    }
    return AE_OK;
}

/* The memory Intel's firmware shares with the graphics driver ("ACPI IGD
   OpRegion Specification"). Its AML sends the brightness keys on once a
   driver says it is ready and which panel is lit. */
#define OP_MAILBOXES 0x58
#define OP_READY     0x100
#define OP_STATE     0x104
#define OP_POSSIBLE  0x120                /* displays there may be, eight */
#define OP_PRESENT   0x140
#define OP_ACTIVE    0x160
#define OWN_PANEL    0x80000400u          /* the first one built in */

static void tell_firmware(void)
{
    struct pci_dev dev;
    for (int i = 0; i < 8; i++) {
        if (!pci_find_class_nth(0x03, i & 4 ? 0x80 : 0x00, 0x00, i & 3, &dev))
            continue;
        if (dev.vendor != 0x8086)
            continue;
        uint32_t at = pci_config_read(dev.bus, dev.slot, dev.func, 0xFC);
        if (!at || at == 0xFFFFFFFF)
            continue;
        volatile uint8_t *op = AcpiOsMapMemory(at, 0x2000);
        static const char name[] = "IntelGraphicsMem";
        int same = op != NULL;
        for (int k = 0; same && k < 16; k++)
            same = op[k] == (uint8_t)name[k];
        if (!same || !(*(volatile uint32_t *)(op + OP_MAILBOXES) & 1))
            continue;
        static const uint16_t lists[] = { OP_POSSIBLE, OP_PRESENT, OP_ACTIVE };
        for (int k = 0; k < 3; k++) {
            volatile uint32_t *list = (volatile uint32_t *)(op + lists[k]);
            list[0] = OWN_PANEL;
            list[1] = 0;
        }
        *(volatile uint32_t *)(op + OP_STATE) = 0;
        *(volatile uint32_t *)(op + OP_READY) = 1;
        return;
    }
}

/* --- for everybody ---------------------------------------------------------- */

void backlight_start(void)
{
    if (intelbl_find()) {
        hand = INTEL;
        int now = intelbl_get();
        level = now <= DIMMEST ? 0
                : ((now - DIMMEST) * 100 + (1000 - DIMMEST) / 2) /
                  (1000 - DIMMEST);
    }
    tell_firmware();
    AcpiGetDevices(NULL, on_device, NULL, NULL);
    if (hand == NOBODY)
        return;
    uint32_t last = config_get_num("brightness", LEVELS);
    if (last < LEVELS) {
        written = (int)last;
        backlight_set((int)last);
    } else {
        written = level;
    }
    ready = 1;
    if (hand == INTEL)
        printk("[ OK ] Brightness: the graphics' own pulse, at %d%%\n", level);
    else
        printk("[ OK ] Brightness: the firmware's %d levels, at %d%%\n",
               nlevels, level);
}

int backlight_present(void)
{
    return ready;
}

uint32_t backlight_moves(void)
{
    return moves;
}

int backlight_level(void)
{
    return level;
}

void backlight_set(int percent)
{
    if (hand == NOBODY)
        return;
    percent = percent < 0 ? 0 : percent > 100 ? 100 : percent;
    kmutex_lock(&busy);
    level = hand == FIRMWARE ? levels[nearest(percent)] : percent;
    chosen_at = pit_ticks();
    moves++;
    apply();
    kmutex_unlock(&busy);
}

void backlight_step(int up)
{
    int now = level;
    /* to whole tens: from 84 up is 90, and down is 70 */
    int to = up ? ((now + 5) / 10 + 1) * 10 : ((now + 4) / 10 - 1) * 10;
    if (hand == FIRMWARE) {
        int i = nearest(now), j = nearest(to < 0 ? 0 : to);
        if (i == j)
            j = up ? (i + 1 < nlevels ? i + 1 : i) : (i ? i - 1 : i);
        to = levels[j];
    }
    backlight_set(to);
}

void backlight_dark(int on)
{
    if (hand == NOBODY || is_dark == !!on)
        return;
    kmutex_lock(&busy);
    is_dark = !!on;
    apply();
    kmutex_unlock(&busy);
}

/* Written down once it has stayed a second, not at every step of a
   slider: it is a file on the disk */
void backlight_tick(void)
{
    if (hand == NOBODY || level == written || pit_ticks() - chosen_at < 100)
        return;
    char text[4];
    int n = 0, v = level;
    if (v >= 100)
        text[n++] = (char)('0' + v / 100);
    if (v >= 10)
        text[n++] = (char)('0' + v / 10 % 10);
    text[n++] = (char)('0' + v % 10);
    text[n] = 0;
    written = v;
    config_set_system("brightness", text);
}

void backlight_command(const char *arg)
{
    if (hand == NOBODY) {
        printk("brightness: this screen has no light the system could set\n");
        return;
    }
    while (*arg == ' ')
        arg++;
    if (*arg) {
        int v = 0;
        for (; *arg >= '0' && *arg <= '9' && v <= 100; arg++)
            v = v * 10 + (*arg - '0');
        if (*arg || v > 100) {
            printk("brightness: 0-100\n");
            return;
        }
        backlight_set(v);
    }
    printk("brightness: %d%%, %s\n", level,
           hand == INTEL ? "by the graphics' own pulse"
                         : "by the firmware's levels");
}
