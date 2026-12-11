#ifndef THREADOS_ARM64_UART_H
#define THREADOS_ARM64_UART_H

#include <stdint.h>
#include "../kernel/include/printk.h"

/* What this kernel says: kept in memory from the start, and sent to a
   PL011 serial port and a screen once the device tree names them.
   printk (kernel/include/printk.h) is defined in uart.c on top of it,
   so the shared code that calls printk builds here unchanged; it takes
   %s %c %d %u %x %p and, for 64-bit values, %lu %lx. */
void uart_putc(char c);
void uart_puts(const char *s);
/* A PL011 at this address: given everything said so far, then the rest */
void uart_attach(uint64_t base);
/* A screen's console, the same way */
void console_attach(void (*putc)(char));
/* From now on printk takes a lock: called once the MMU is on */
void uart_lock_output(void);

#endif
