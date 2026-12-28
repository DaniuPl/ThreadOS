#ifndef THREADOS_BACKLIGHT_H
#define THREADOS_BACKLIGHT_H

#include <stdint.h>

/* How bright a laptop's screen is (kernel/backlight.c). A monitor on a
   cable has a knob of its own, and nothing here. */

/* From the power thread, once ACPICA runs the firmware's AML */
void backlight_start(void);
/* ... and every now and then from there: writes down what was chosen */
void backlight_tick(void);

int backlight_present(void);
/* Counts whenever somebody sets it, to what it was too: for the desktop,
   which shows it then */
uint32_t backlight_moves(void);
/* 0..100. 0 is the dimmest it goes and still shows something. */
int backlight_level(void);
void backlight_set(int percent);
/* A key: a tenth up or down, or as little as the firmware has */
void backlight_step(int up);
/* No light at all, while nobody looks; 0 = as it was */
void backlight_dark(int on);

/* The shell's 'brightness' */
void backlight_command(const char *arg);

/* kernel/rust/intelbl.rs: the pulse of Intel's graphics, in thousandths */
int intelbl_find(void);
int intelbl_get(void);
void intelbl_set(int thousandths);

#endif
