/* What the kernel says, on the screen a bootloader left lit
 *
 * A phone has no serial port to read. What it does have, once its
 * bootloader has shown its logo, is a panel still scanning out a
 * framebuffer in RAM - simple-framebuffer in the device tree, or the
 * place and size given on the command line (fb=0x...,WxH). Writing
 * pixels there is all it takes to be seen, with no display driver.
 *
 * The text is the kernel's 8x8 font, each dot made as many pixels
 * square as keep a phone's width to about 45 columns - legible on a
 * photograph of the screen, which is how a first boot on real hardware
 * gets read. The memory is mapped not cached (mmu_map_nc), so moving
 * it is slow: when the last row is full, the screen moves up by half
 * its rows at once rather than one row at a time.
 */

#include <stdint.h>
#include "arm64.h"
#include "fdt.h"
#include "fbcon.h"
#include "../kernel/include/string.h"
#include "../kernel/include/font8x8.h"

/* A warm white on black: each channel different, so a screen read in
   the wrong pixel order shows it */
#define INK_R 0xE8
#define INK_G 0xD8
#define INK_B 0xC0

static uint8_t *fb;
static uint32_t width, height, stride, bpp, dot;
static int format;
static uint32_t cols, rows, cx, cy;
static int wrap_due;                 /* the last column was written */
static uint8_t ink[4];               /* one pixel of ink, as stored */

static const char *format_name(int f)
{
    switch (f) {
    case FB_XRGB8888: return "a8r8g8b8";
    case FB_XBGR8888: return "a8b8g8r8";
    case FB_RGB888:   return "r8g8b8";
    case FB_RGB565:   return "r5g6b5";
    }
    return "?";
}

const char *fbcon_format(void)
{
    return format_name(format);
}

uint32_t fbcon_cols(void) { return cols; }
uint32_t fbcon_rows(void) { return rows; }

int fbcon_init(uint64_t base, uint32_t w, uint32_t h, uint32_t pitch,
               int fmt)
{
    switch (fmt) {
    case FB_XRGB8888:
        bpp = 4;
        ink[0] = INK_B; ink[1] = INK_G; ink[2] = INK_R; ink[3] = 0xFF;
        break;
    case FB_XBGR8888:
        bpp = 4;
        ink[0] = INK_R; ink[1] = INK_G; ink[2] = INK_B; ink[3] = 0xFF;
        break;
    case FB_RGB888:
        bpp = 3;
        ink[0] = INK_B; ink[1] = INK_G; ink[2] = INK_R;
        break;
    case FB_RGB565: {
        bpp = 2;
        uint16_t v = (uint16_t)((INK_R >> 3) << 11 | (INK_G >> 2) << 5 |
                                INK_B >> 3);
        ink[0] = (uint8_t)v;
        ink[1] = (uint8_t)(v >> 8);
        break;
    }
    default:
        return -1;
    }
    if (w < 8 || h < 8 || pitch < w * bpp)
        return -1;
    fb = (uint8_t *)(uintptr_t)base;
    width = w;
    height = h;
    stride = pitch;
    format = fmt;
    dot = w / 360 ? w / 360 : 1;
    if (dot > 4)
        dot = 4;
    cols = w / (8 * dot);
    rows = h / (8 * dot);
    cx = cy = 0;
    wrap_due = 0;
    /* The bootloader's logo goes: text over it would not be read */
    for (uint32_t y = 0; y < h; y++)
        memset(fb + (uint64_t)y * stride, 0, (size_t)w * bpp);
    return 0;
}

static void cell(uint32_t col, uint32_t row, unsigned char c)
{
    const uint8_t *glyph = c >= 0x20 && c <= 0x7E ? font8x8[c - 0x20]
                                                  : font8x8['?' - 0x20];
    for (uint32_t r = 0; r < 8 * dot; r++) {
        uint8_t bits = glyph[r / dot];
        uint8_t *p = fb + (uint64_t)(row * 8 * dot + r) * stride +
                     (uint64_t)col * 8 * dot * bpp;
        for (uint32_t x = 0; x < 8 * dot; x++, p += bpp) {
            int on = (bits >> (x / dot)) & 1;
            for (uint32_t k = 0; k < bpp; k++)
                p[k] = on ? ink[k] : 0;
        }
    }
}

/* Up the screen: the source lies above the destination, so a forward
   copy never reads what it has already written. Eight bytes at a time,
   because every access to memory that is not cached goes to the bus */
static void move_up(uint8_t *dst, const uint8_t *src, uint64_t n)
{
    typedef uint64_t __attribute__((may_alias, aligned(1))) word;
    for (; n >= 8; n -= 8, dst += 8, src += 8)
        *(word *)dst = *(const word *)src;
    while (n--)
        *dst++ = *src++;
}

static void new_line(void)
{
    cx = 0;
    wrap_due = 0;
    if (++cy < rows)
        return;
    uint32_t keep = rows / 2, lines = 8 * dot;
    uint64_t row_bytes = (uint64_t)lines * stride;
    move_up(fb, fb + (uint64_t)(rows - keep) * row_bytes, keep * row_bytes);
    for (uint32_t y = keep * lines; y < rows * lines; y++)
        memset(fb + (uint64_t)y * stride, 0, (size_t)width * bpp);
    cy = keep;
}

void fbcon_putc(char ch)
{
    if (!fb)
        return;
    if (ch == '\n') {
        new_line();
        return;
    }
    if (ch == '\r') {
        cx = 0;
        wrap_due = 0;
        return;
    }
    if (ch == '\t') {
        do
            fbcon_putc(' ');
        while (cx % 8 && !wrap_due);
        return;
    }
    /* A line exactly as long as the screen is wide takes no empty row
       after it: the wrap waits for the next character */
    if (wrap_due)
        new_line();
    cell(cx, cy, (unsigned char)ch);
    if (++cx == cols) {
        cx = cols - 1;
        wrap_due = 1;
    }
}
