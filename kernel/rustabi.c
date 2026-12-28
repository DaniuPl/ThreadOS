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
#include "include/i2cdev.h"
#include "include/kmutex.h"
#include "include/ntfs.h"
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

_Static_assert(DEV_FAILED == 0 && DEV_WORKING == 5,
               "DEV_* changed: change them in kernel/rust/kernel.rs");

_Static_assert(sizeof(struct i2c_place) == 32 && I2CDEV_MAX == 4 &&
               offsetof(struct i2c_place, speed) == 20 &&
               offsetof(struct i2c_place, address) == 24 &&
               offsetof(struct i2c_place, wrap) == 28,
               "struct i2c_place changed: change Place in kernel/rust/i2chid.rs");

_Static_assert(I2C_IS_TOUCHPAD == 1 && I2C_IS_MOUSE == 2 &&
               I2C_IS_KEYBOARD == 3 && I2C_IS_OTHER == 4 &&
               I2C_WRAP_PCI == 1 && I2C_WRAP_ACPI == 2,
               "I2C_* changed: change them in kernel/rust/i2chid.rs");

_Static_assert(sizeof(struct rtc_time) == 7,
               "struct rtc_time changed: change RtcTime in kernel/rust/kernel.rs");

_Static_assert(sizeof(struct med_entry) == 312 &&
               offsetof(struct med_entry, clus) == 272 &&
               offsetof(struct med_entry, at_off) == 288 &&
               offsetof(struct med_entry, date) == 296 &&
               offsetof(struct med_entry, cs) == 300 &&
               offsetof(struct med_entry, root) == 304,
               "struct med_entry changed: change Entry in kernel/rust/medfs.rs");

_Static_assert(sizeof(struct med_file) == 64 &&
               offsetof(struct med_file, at) == 24 &&
               offsetof(struct med_file, have) == 44 &&
               offsetof(struct med_file, dirty) == 56,
               "struct med_file changed: change File in kernel/rust/medfs.rs");
