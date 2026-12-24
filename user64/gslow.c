/* gslow - an application that listens, slowly
 *
 * It looks at its window's events once every three seconds - as a game
 * drawing in software on a busy machine does, once a frame - and ends
 * when it finds that it is being closed. The desktop gives a program
 * as long to answer as it has lately gone between two looks, two
 * seconds more: this one must hear the close, not be killed waiting
 * for its next look.
 *
 * 'run gslow stop' is the other side of that. It waits six seconds
 * before its second look, then looks every 20 ms for three seconds,
 * then stops looking and sleeps for seven. By then the long gap is
 * forgotten, so a close it does not answer takes it away after two
 * seconds; if it wakes, it was given the time of a gap it no longer
 * has.
 */

#include "usys64.h"

#define C_BG   8
#define C_TEXT 15

/* Every event waiting; whether one of them was the close */
static int asked_to_close(int w)
{
    struct win_event ev;
    int asked = 0;
    while (win_poll(w, &ev) == 1)
        if (ev.type == WEV_CLOSE)
            asked = 1;
    return asked;
}

static void heard(void)
{
    print("[gslow] heard the close\n");
    sys_exit(0);
}

void _start(int argc, char **argv)
{
    int stop = argc > 1 && argv[1][0] == 's';
    int w = (int)win_create(120, 40, stop ? "Stops" : "Slow");
    if (w < 0)
        sys_exit(1);
    win_rect(w, 0, 0, 120, 40, C_BG);
    win_text(w, 4, 4, stop ? "stops looking" : "looks slowly", C_TEXT);

    if (stop) {
        if (asked_to_close(w))
            heard();
        sys_sleep(6000);
        for (int i = 0; i < 150; i++) {
            if (asked_to_close(w))
                heard();
            sys_sleep(20);
        }
        print("[gslow] stopped looking\n");
        sys_sleep(7000);
        print("[gslow] woke, not taken away\n");
        sys_exit(0);
    }

    for (;;) {
        if (asked_to_close(w))
            heard();
        print("[gslow] looked\n");
        sys_sleep(3000);
    }
}
