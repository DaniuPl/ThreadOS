#ifndef THREADOS_I2CDEV_H
#define THREADOS_I2CDEV_H

#include <stdint.h>
#include "device_info.h"

/* Touchpads, touch screens and keyboards on I2C (HID over I2C, a
   Microsoft specification every laptop maker follows).
 *
 * Nothing on such a bus can be found by looking: the firmware's AML
 * says what is there, at which address, and on which controller.
 * kernel/i2cdev.c asks it, with ACPICA, and hands what it found to the
 * driver, which is written in Rust: kernel/rust/i2chid.rs (the device),
 * dwi2c.rs (the controller), touchpad.rs (the fingers). */

#define I2CDEV_MAX 4

/* Intel's registers around the controller's own */
#define I2C_WRAP_NONE 0
#define I2C_WRAP_PCI  1
#define I2C_WRAP_ACPI 2

struct i2c_place {
    uint64_t regs;             /* the controller's registers */
    uint32_t high, low, hold;  /* its clock's shape; 0 = not said */
    uint32_t speed;            /* bits a second the device can follow */
    uint16_t address;          /* the device's */
    uint16_t descriptor;       /* the register its HID descriptor is in */
    uint32_t wrap;             /* I2C_WRAP_* */
};

/* Looks for them; needs ACPICA running and a thread that may sleep.
   (kernel/power.c calls it.) */
void i2cdev_start(void);

/* What became of the index-th: 1 = filled in, 0 = there are no more */
int i2cdev_get(int index, struct device_info *out);
/* Is there a touchpad among them that works? */
int i2cdev_pointer(void);

/* --- what the driver calls ------------------------------------------- */

#define I2C_IS_UNKNOWN  0
#define I2C_IS_TOUCHPAD 1      /* fingers, read by touchpad.rs */
#define I2C_IS_MOUSE    2      /* a touchpad that only plays a mouse */
#define I2C_IS_KEYBOARD 3
#define I2C_IS_OTHER    4      /* a touch screen, a pen: not used */

/* 'state' is a DEV_*; 'why' lives for ever */
void i2cdev_state(int index, int state, int is, uint16_t vendor,
                  uint16_t product, const char *why);

/* A device that reports as a mouse or a keyboard: its descriptor, and
   then its reports. Returns the kinds hidin_kinds() finds. */
int i2cdev_layout(int index, const uint8_t *desc, uint32_t len);
void i2cdev_report(int index, const uint8_t *report, uint32_t len);

/* --- the driver -------------------------------------------------------- */

void i2chid_start(const struct i2c_place *places, int n);

#endif
