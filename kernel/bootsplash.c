/* The loading screen of a boot to the desktop or the installer
 *
 * The mark and a bar, as a Mac starts: black over the whole framebuffer
 * the loader set, ThreadOS's mark (art/threados-mark.svg - a cog with
 * threads running out of it) large and white in the middle, and under
 * it a thin bar with round ends that fills as the boot goes on. No
 * words: what the kernel is doing goes to the serial port, where it
 * always has. It used to be the 8x8 bitmap font blown up three times on
 * flat navy, the one screen that looked like none of the system. The
 * one exception is a step that takes minutes - a disk moved from TFS3,
 * which formats the partition - which says under the bar what it is
 * doing and how far it is: a bar that stands for minutes looks like a
 * machine that has stopped, and gets switched off.
 *
 * The mark is kernel/mark.c's, made from the SVG at build time.
 * Nothing needs the initrd, so all of it is there from the first
 * moment. It is drawn
 * straight onto the loader's framebuffer, whatever its format; logical
 * pixels (video_w(), video_h()) place things, and on a panel of more
 * pixels than that the mark and the bar are drawn at its size, as the
 * desktop draws them.
 *
 * A start that stops leaves the bar where it was, and on a machine
 * without a serial port that is all anybody sees: the words went to a
 * port nobody reads. So the timer counts the seconds the bar has not
 * moved, and past SPLASH_STALL_S the picture gives way to the console
 * - the last lines the kernel said, which step it was in and what
 * inside it, and (from the timer, which knows the PC's registers) the
 * addresses of the boot thread's place, to be looked up in the kernel
 * that was built. A picture of the screen then says where it stands.
 */

#include <stdint.h>
#include "include/bootsplash.h"
#include "include/gfx.h"
#include "include/printk.h"
#include "include/video.h"
#include "include/mark.h"
#include "include/uitext.h"

/* Logical pixels, from the middle of the screen; t_bootsplash reads them */
#define SPLASH_LOGO_D     96       /* the mark's box (its longer side) */
#define SPLASH_LOGO_DY    24       /* its middle above the screen's */
#define SPLASH_BAR_W      200
#define SPLASH_BAR_H      6
#define SPLASH_BAR_DY     64       /* the bar's top below the middle */

#define SPLASH_BG         0x000000
#define SPLASH_MARK       0xFFFFFF
#define SPLASH_FILL       0xFFFFFF
#define SPLASH_TRACK_A    56       /* the bar's empty part: white this strong */

/* A step that takes minutes says what it is doing and how far it is,
   on a line from the bar's left end: the baseline this far below the
   bar's top, in the desktop's sans at its size, grey. t_tfs3big reads
   it there. */
#define SPLASH_TEXT_DY    26
#define SPLASH_TEXT_GREY  160      /* of 255, on the black */

/* Seconds without a step before the log is shown. The slowest step of
   a sound start - USB found and asked, a disk mounted - is a few
   seconds on a laptop and well under this on QEMU without KVM; a
   person who has looked at a still bar for this long has stopped
   expecting it to move. t_bootstall reads it. */
#define SPLASH_STALL_S    40

static volatile int active;
static volatile int quiet_s;               /* since the bar last moved */
static const char *volatile step_name;
static const char *volatile step_note;     /* where inside the step */
static int lw, lh, cy;
static int bar_x, bar_w, bar_y;
static const char *shown_what;             /* on the line under the bar */
static int shown_pct = -1;

void boot_splash_start(int requested)
{
    if (!requested || !video_have_loader_lfb())
        return;
    lw = video_w();
    lh = video_h();
    if (lw < 1 || lh < 1)
        return;

    active = 1;
    cy = lh / 2;
    bar_w = lw - 64 < SPLASH_BAR_W ? lw - 64 : SPLASH_BAR_W;
    if (bar_w < 80)
        bar_w = lw - 16;
    bar_x = (lw - bar_w) / 2;
    bar_y = cy + SPLASH_BAR_DY;
    int d = lh >= 400 ? SPLASH_LOGO_D : SPLASH_LOGO_D * 2 / 3;

    printk_screen_output(0);
    video_fill_rect_rgb(0, 0, lw, lh, SPLASH_BG);
    mark_draw((const struct gfx_surface *)0, (lw - d) / 2,
              cy - SPLASH_LOGO_DY - d / 2, d, SPLASH_MARK, 255);
    video_present();
    printk("[boot] visual loading screen active\n");
    boot_splash_update(3, "Starting the kernel");
}

/* The band of the line under the bar */
static void clear_line(void)
{
    int base = bar_y + SPLASH_TEXT_DY;
    video_fill_rect_rgb(0, base - ui_ascent() - 4, lw,
                        ui_ascent() + ui_descent() + 8, SPLASH_BG);
    shown_what = (const char *)0;
    shown_pct = -1;
}

/* 'status' is the step's name; the screen shows only how far along it
   is, and the serial port has the words */
void boot_splash_update(int progress, const char *status)
{
    if (!active || !status)
        return;
    step_name = status;
    step_note = (const char *)0;
    quiet_s = 0;
    if (progress < 0)
        progress = 0;
    if (progress > 100)
        progress = 100;
    if (shown_what)
        clear_line();

    /* The bar from the background up: the track, then the filled part */
    video_fill_rect_rgb(bar_x - 2, bar_y - 2, bar_w + 4, SPLASH_BAR_H + 4,
                        SPLASH_BG);
    gfx_rrect(bar_x, bar_y, bar_w, SPLASH_BAR_H, SPLASH_BAR_H / 2, 0xFFFFFF,
              SPLASH_TRACK_A);
    int filled = bar_w * progress / 100;
    if (filled > 0) {
        if (filled < SPLASH_BAR_H)
            filled = SPLASH_BAR_H;         /* a dot, not a sliver */
        gfx_rrect(bar_x, bar_y, filled, SPLASH_BAR_H, SPLASH_BAR_H / 2,
                  SPLASH_FILL, 255);
    }
    video_present();
}

void boot_splash_note(const char *what)
{
    step_note = what;
}

void boot_splash_progress(const char *what, uint32_t done, uint32_t total)
{
    if (!active || !what || !total)
        return;
    /* moving, however slowly: the stall count starts again, and a
       report that does come names this as where it stood */
    quiet_s = 0;
    step_note = what;
    int pct = (int)((uint64_t)(done > total ? total : done) * 100 / total);
    if (what == shown_what && pct == shown_pct)
        return;
    char line[96];
    int n = 0;
    while (what[n] && n < 80) {
        line[n] = what[n];
        n++;
    }
    line[n++] = ' ';
    line[n++] = '-';
    line[n++] = ' ';
    if (pct >= 100)
        line[n++] = '1';
    if (pct >= 10)
        line[n++] = (char)('0' + pct / 10 % 10);
    line[n++] = (char)('0' + pct % 10);
    line[n++] = '%';
    line[n] = '\0';
    clear_line();
    ui_font_text(UI_SANS, UI_PX, bar_x, bar_y + SPLASH_TEXT_DY, line,
                 SPLASH_TEXT_GREY * 0x010101u);
    shown_what = what;
    shown_pct = pct;
    video_present();
}

/* The screen is somebody else's from here: what stands after this is
   not the start any more */
void boot_splash_end(void)
{
    active = 0;
}

/* From the timer, once a second. It runs with interrupts off and the
   boot thread wherever it was - which is the point: whatever holds the
   start up, the tick still comes. Taking the console back is what an
   error at boot does; the only drawing is the console's own. */
int boot_splash_second(void)
{
    if (!active || ++quiet_s < SPLASH_STALL_S)
        return 0;
    active = 0;
    printk_screen_output(1);
    const char *note = step_note;
    printk("[boot] Nothing has moved for %u s: '%s'%s%s\n",
           (uint32_t)quiet_s, step_name ? step_name : "?",
           note ? " - " : "", note ? note : "");
    return 1;
}
