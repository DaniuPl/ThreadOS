#ifndef THREADOS_PRINTK_H
#define THREADOS_PRINTK_H

/* Formatted kernel printing - to the VGA screen and the serial port.
   Supports: %s %c %d %u %x %p %% */
void printk(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
void printk_screen_output(int enabled);

#include <stdint.h>
/* The newest 64 KiB of what printk printed (dmesg): up to 'len' bytes
   from 'from' bytes after the oldest one kept -> how many, 0 at the
   end */
uint32_t printk_log_copy(char *dst, uint32_t len);

#endif
