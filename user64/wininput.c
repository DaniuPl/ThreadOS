/* wininput - a window that asks for its own input (win_input) and says
 * on its output what it heard, one line an event
 *
 * For scripts/tests/t_wininput.py: the test presses keys and moves the
 * pointer through QEMU, and reads here what the window was told. The
 * window is one flat colour, so that the test finds it on the screen
 * and can see whether the pointer is drawn over it.
 *
 * c (its key, not its character) asks for the pointer to itself, r
 * gives it back.
 */

#include "usys64.h"

#define W 240
#define H 160
#define FILL 0x00306C9Au        /* the test looks for it */

#define USAGE_C 0x06
#define USAGE_R 0x15

static uint32_t px[W * H];

/* A blit takes 1024 pixels at most: four rows at a time */
static void paint(int w)
{
    for (int y = 0; y < H; y += 4)
        win_blit32(w, 0, y, W, 4, px + y * W);
}

static void put_int(char *line, int *n, int64_t v)
{
    char num[24];
    if (v < 0) {
        line[(*n)++] = '-';
        v = -v;
    }
    utoa((uint64_t)v, num);
    for (int k = 0; num[k]; k++)
        line[(*n)++] = num[k];
}

/* "[wininput] what a b c" */
static void say(const char *what, int argc, int64_t a, int64_t b, int64_t c)
{
    char line[96];
    int n = 0;
    for (const char *p = "[wininput] "; *p; p++)
        line[n++] = *p;
    for (const char *p = what; *p; p++)
        line[n++] = *p;
    int64_t v[3] = { a, b, c };
    for (int i = 0; i < argc; i++) {
        line[n++] = ' ';
        put_int(line, &n, v[i]);
    }
    line[n++] = '\n';
    line[n] = 0;
    print(line);
}

void _start(void)
{
    int w = (int)win_create(W, H, "Input");
    if (w < 0) {
        print("[wininput] no window\n");
        sys_exit(1);
    }
    win_truecolour(w);
    for (int i = 0; i < W * H; i++)
        px[i] = FILL;
    paint(w);
    int base = WIN_INPUT_KEYS | WIN_INPUT_POINTER;
    if (win_input(w, base) != 0) {
        print("[wininput] win_input refused\n");
        sys_exit(1);
    }
    /* What it may not ask for: a flag nobody defined */
    say("bad flags", 1, win_input(w, 8), 0, 0);
    say("ready", 0, 0, 0, 0);

    int64_t tx = 0, ty = 0;           /* all the movement held */
    for (;;) {
        struct win_event ev;
        while (win_poll(w, &ev) == 1) {
            switch (ev.type) {
            case WEV_KEYDOWN:
                say("keydown", 2, ev.val, ev.x, 0);
                if (ev.val == USAGE_C) {
                    say("capture", 1, win_input(w, base | WIN_INPUT_CAPTURE),
                        0, 0);
                    tx = ty = 0;
                } else if (ev.val == USAGE_R) {
                    say("release", 1, win_input(w, base), 0, 0);
                }
                break;
            case WEV_KEYUP:
                say("keyup", 2, ev.val, ev.x, 0);
                break;
            case WEV_KEY:
                say("key", 2, ev.val, ev.x, 0);
                break;
            case WEV_MOVE:
                say("move", 2, ev.x, ev.y, 0);
                break;
            case WEV_BUTTON:
                say("button", 3, ev.val, ev.x, ev.y);
                break;
            case WEV_MOTION:
                tx += ev.x;
                ty += ev.y;
                say("motion", 2, tx, ty, 0);
                break;
            case WEV_FOCUS:
                say("focus", 1, ev.val, 0, 0);
                break;
            case WEV_LEAVE:
                say("leave", 0, 0, 0, 0);
                break;
            case WEV_CLICK:
                say("click", 3, ev.val, ev.x, ev.y);
                break;
            case WEV_SIZE:
            case WEV_LOOK:
                paint(w);
                break;
            case WEV_CLOSE:
                sys_exit(0);
            }
        }
        sys_sleep(10);
    }
}
