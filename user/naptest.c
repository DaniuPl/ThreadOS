/* A program that never stops of its own accord, for t_lid: it computes,
   says once a second that it does, and notices when it did not - the
   machine was asleep, or so it was meant to be. It ends when it has been
   woken as many times as it was told to wait for.

     naptest N         N naps to come
     naptest N tone    the same, and a tone all the while */

#include "uapi.h"

#define HALF 1024                        /* frames in one write */

static void say(const char *what, uint32_t n)
{
    char out[80];
    int p = 0, t = 0;
    char digit[12];
    for (const char *s = "[nap] "; *s; s++)
        out[p++] = *s;
    while (*what)
        out[p++] = *what++;
    do {
        digit[t++] = (char)('0' + n % 10);
        n /= 10;
    } while (n);
    while (t)
        out[p++] = digit[--t];
    out[p++] = '\n';
    out[p] = 0;
    print(out);
}

void _start(int argc, char **argv)
{
    int naps = argc > 1 && argv[1][0] >= '1' && argv[1][0] <= '9'
                   ? argv[1][0] - '0' : 1;
    uint32_t last = sys_getticks(), told = last, seconds = 0;
    static int16_t tone[HALF * 2];
    int playing = argc > 2 && sys_snd_stream(SND_STREAM_BEGIN, 0, 0) == 0;
    for (int i = 0; i < HALF; i++)       /* 750 Hz, whole periods of it */
        tone[i * 2] = tone[i * 2 + 1] = i % 64 < 32 ? 8000 : -8000;
    say(playing ? "playing, naps to come: " : "computing, naps to come: ",
        (uint32_t)naps);
    while (naps) {
        if (playing)
            playing = sys_snd_stream(SND_STREAM_WRITE, tone, HALF) == 0;
        else
            for (volatile int i = 0; i < 20000; i++)
                ;
        uint32_t now = sys_getticks();
        /* Two seconds: more than any other program can keep it waiting */
        if (now - last >= 200) {
            say("stood still for ticks: ", now - last);
            naps--;
            told = now;
        }
        last = now;
        if (now - told >= 100) {
            told = now;
            say("seconds of work: ", ++seconds);
        }
    }
    if (playing)
        sys_snd_stream(SND_STREAM_END, 0, 0);
    say(playing ? "played to the end, " : "done after ", seconds);
    sys_exit(0);
}
