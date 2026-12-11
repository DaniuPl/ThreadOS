#ifndef THREADOS_ARM64_FBCON_H
#define THREADOS_ARM64_FBCON_H

#include <stdint.h>

/* A text console on a screen the bootloader left lit: base is its
   memory, already mapped (mmu_map_nc); w x h pixels, pitch bytes from
   one row to the next, fmt one of fdt.h's FB_*. Clears it. 0 = ready. */
int fbcon_init(uint64_t base, uint32_t w, uint32_t h, uint32_t pitch,
               int fmt);
/* One character more - what console_attach (uart.h) is given */
void fbcon_putc(char c);
/* Its size in characters, and the name of its pixel layout */
uint32_t fbcon_cols(void);
uint32_t fbcon_rows(void);
const char *fbcon_format(void);

#endif
