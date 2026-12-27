/* What kernel/rust/ takes for granted about the C side
 *
 * Rust cannot read a C header, so the structures and the one constant
 * that cross between the languages are written out a second time in
 * kernel/rust/, with the same checks on that side.
 * Nothing here is code: a field added to one of them stops the build
 * here, instead of shifting what a driver reads.
 */

#include <stddef.h>
#include "include/device_info.h"
#include "include/exfat.h"
#include "include/kmutex.h"
#include "include/pci.h"
#include "include/rtc.h"

_Static_assert(sizeof(struct pci_dev) == 48 &&
               offsetof(struct pci_dev, vendor) == 12 &&
               offsetof(struct pci_dev, bar) == 20 &&
               offsetof(struct pci_dev, irq) == 44,
               "struct pci_dev changed: change PciDev in kernel/rust/kernel.rs");

_Static_assert(sizeof(struct kmutex) == 64 &&
               offsetof(struct kmutex, name) == 8 &&
               offsetof(struct kmutex, head) == 32 &&
               offsetof(struct kmutex, waits) == 48 &&
               offsetof(struct kmutex, handoff) == 56,
               "struct kmutex changed: change RawKMutex in kernel/rust/kernel.rs");

_Static_assert(DEV_FAILED == 0,
               "DEV_FAILED changed: change it in kernel/rust/kernel.rs");

_Static_assert(sizeof(struct rtc_time) == 7,
               "struct rtc_time changed: change RtcTime in kernel/rust/kernel.rs");

_Static_assert(sizeof(struct med_entry) == 312 &&
               offsetof(struct med_entry, clus) == 272 &&
               offsetof(struct med_entry, at_off) == 288 &&
               offsetof(struct med_entry, date) == 296 &&
               offsetof(struct med_entry, cs) == 300 &&
               offsetof(struct med_entry, root) == 304,
               "struct med_entry changed: change Entry in kernel/rust/exfat.rs");

_Static_assert(sizeof(struct med_file) == 64 &&
               offsetof(struct med_file, at) == 24 &&
               offsetof(struct med_file, have) == 44 &&
               offsetof(struct med_file, dirty) == 56,
               "struct med_file changed: change File in kernel/rust/exfat.rs");
