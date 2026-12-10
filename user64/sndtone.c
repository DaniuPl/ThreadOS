/* sndtone - plays a tone through the sound calls: one frequency on the
 * left, another on the right
 *
 *   sndtone <milliseconds> <left Hz> <right Hz> [amplitude]
 *
 * A different note on each side is what shows that the channels arrive
 * where they should, wherever the sound goes - the codec, or Bluetooth
 * headphones that get it encoded and sent over the air. The tests take
 * what came out apart again (an SBC decoder of their own) and look for
 * the two notes, so the waveform has to be a clean sine: a square or a
 * triangle would bring harmonics with it. User programs here have no
 * libm, so the sine is Bhaskara's rational approximation, within 0.2% of
 * the real one - its harmonics are more than 50 dB down.
 */

#include "usys64.h"
#include "compat64.h"

#define RATE  48000
#define CHUNK SND_STREAM_MAX_FRAMES

static int16_t out[CHUNK * 2];

/* sin(2 pi phase / 2^32) * amp */
static int16_t sine(uint32_t phase, int32_t amp)
{
    /* u in [0, 1) across one half of the cycle, Q16 */
    int64_t u = (phase << 1) >> 16;
    int64_t t = (u * (65536 - u)) >> 16;            /* u (1 - u), Q16 */
    int64_t s = ((16 * t) << 16) / (5 * 65536 - 4 * t);
    int64_t v = (s * amp) >> 16;
    return (int16_t)(phase & 0x80000000u ? -v : v);
}

void _start(int argc, char **argv)
{
    if (argc < 4) {
        print("usage: sndtone <milliseconds> <left Hz> <right Hz> "
              "[amplitude]\n");
        sys_exit(2);
    }
    int64_t ms = uatoi(argv[1]);
    int64_t fl = uatoi(argv[2]), fr = uatoi(argv[3]);
    int64_t amp = argc > 4 ? uatoi(argv[4]) : 16000;
    if (ms <= 0 || ms > 600000 || fl < 0 || fr < 0 || fl >= RATE / 2 ||
        fr >= RATE / 2 || amp < 0 || amp > 32767) {
        print("sndtone: out of range\n");
        sys_exit(2);
    }
    if (sys_snd_stream(SND_STREAM_BEGIN, 0, 0) != 0) {
        print("sndtone: no sound (or it is in use)\n");
        sys_exit(1);
    }
    uint32_t total = (uint32_t)(ms * RATE / 1000);
    uint32_t pl = 0, pr = 0;
    uint32_t il = (uint32_t)(((uint64_t)fl << 32) / RATE);
    uint32_t ir = (uint32_t)(((uint64_t)fr << 32) / RATE);
    int failed = 0;
    for (uint32_t at = 0; at < total && !failed; at += CHUNK) {
        uint32_t n = total - at < CHUNK ? total - at : CHUNK;
        for (uint32_t i = 0; i < n; i++) {
            out[i * 2] = sine(pl, (int32_t)amp);
            out[i * 2 + 1] = sine(pr, (int32_t)amp);
            pl += il;
            pr += ir;
        }
        failed = sys_snd_stream(SND_STREAM_WRITE, out, n) < 0;
    }
    sys_snd_stream(SND_STREAM_END, 0, 0);
    if (failed) {
        print("sndtone: the sound stopped\n");
        sys_exit(1);
    }
    print("sndtone: ");
    print_dec(total);
    print(" frames played\n");
    sys_exit(0);
}
