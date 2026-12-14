#ifndef THREADOS_WELCOME_H
#define THREADOS_WELCOME_H

/* The first start (kernel/welcome.c): the language and the keyboard,
   a network, the profile with its thread and light, the desktop's
   style, and what was chosen - five steps on the whole screen, drawn
   as docs/weave/canvas/Welcome1-5 and Styles draw them, before there
   is anybody to sign in. The desktop calls these while it has no
   account yet (user_setup_required). */

/* A fresh start: every choice as the settings have it now */
void welcome_begin(void);

/* Draws the step on the whole screen. 1 once the profile has been made
   and everything chosen has been put in the settings - the desktop is
   then the new account's - and 0 while the steps go on. Called by the
   desktop's thread, which is the one that makes the account: a key or
   a click only asks for it. */
int welcome_draw(void);

/* A key, as the desktop is given it */
void welcome_key(char c);

/* The left button going down at (x, y) */
void welcome_press(int x, int y);

#endif
