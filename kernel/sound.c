/* Where the sound goes: the codec, or Bluetooth headphones
 *
 * The codec's stream (hda.c) is a DMA ring the controller reads at its
 * own pace, and a write waits for the half it may fill. Headphones get
 * their sound from a ring of 16384 frames in kernel/a2dp.c, emptied by
 * the Bluetooth driver at 48000 a second as RTP packets go out; a
 * write here waits while that ring is full, which paces a program
 * exactly as the codec does.
 *
 * Loudness on the codec is its amplifier's. Headphones are sent the
 * samples, so loudness is applied to them here: the percentage as
 * 0.4 dB a step below full, the codec's own shape - 50% is -20 dB, 1%
 * is -39.6 dB, and 0 or muted is silence.
 */

#include <stdint.h>
#include "include/sound.h"
#include "include/hda.h"
#include "include/bt.h"
#include "include/task.h"
#include "../kernel64/task64.h"

/* The headphones took nothing for this long: gone, or stuck. Longer
   than the 3 s a pause of theirs holds the stream (HELD_MS in a2dp.c),
   after which the rest is played, not thrown away. */
#define STALLED_MS      8000

static volatile int bt_owner = -1;      /* the program playing to them */
static uint8_t bt_peaks[HDA_LEVELS];

int sound_present(void)
{
    return hda_present() || bt_audio_ready();
}

/* 0.4 dB a percentage point below 100, in Q15: 10^(-0.02) = 0.954993 */
static int32_t gain_q15(void)
{
    int v = hda_volume();
    if (hda_muted() || v <= 0)
        return 0;
    int32_t g = 32768;
    for (int i = v; i < 100; i++)
        g = (int32_t)(((int64_t)g * 31293 + 16384) >> 15);
    return g;
}

/* Samples to the headphones, as fast as they take them. 0 = all of
   them taken; -1 = they went away or stopped taking any */
static int bt_feed(const int16_t *samples, uint32_t frames)
{
    static int16_t scaled[256 * 2];
    int32_t g = gain_q15();
    int peak[HDA_LEVELS] = { 0 };
    uint32_t done = 0, idle = 0;
    while (done < frames) {
        uint32_t n = frames - done;
        if (n > 256)
            n = 256;
        for (uint32_t i = 0; i < n * 2; i++) {
            int32_t s = samples[(done + i / 2) * 2 + (i & 1)];
            int a = s < 0 ? -s : s;
            int q = (int)((done + i / 2) * HDA_LEVELS / frames);
            if (a > peak[q])
                peak[q] = a;
            scaled[i] = (int16_t)((s * g) >> 15);
        }
        uint32_t put = 0;
        while (put < n) {
            int k = bt_audio_put(scaled + put * 2, n - put);
            if (k < 0)
                return -1;
            if (k == 0) {
                if (task_killed() || ++idle > STALLED_MS / 2)
                    return -1;
                task_sleep(2);
                continue;
            }
            idle = 0;
            put += (uint32_t)k;
        }
        done += n;
    }
    for (int q = 0; q < HDA_LEVELS; q++)
        bt_peaks[q] = (uint8_t)(peak[q] > 32767 ? 255 : peak[q] * 255 / 32767);
    return 0;
}

int sound_begin(void)
{
    if (bt_audio_ready()) {
        if (bt_owner >= 0 || hda_stream_who() >= 0)
            return -1;
        bt_owner = task_current_group();
        return 0;
    }
    return hda_stream_begin();
}

static int bt_mine(void)
{
    return bt_owner >= 0 && bt_owner == task_current_group();
}

int sound_owned(void)
{
    return bt_mine() || hda_stream_owned();
}

int sound_write(const int16_t *samples, uint32_t frames)
{
    if (!bt_mine())
        return hda_stream_write(samples, frames);
    if (frames > HDA_STREAM_MAX_FRAMES || (frames && !samples))
        return -1;
    if (bt_feed(samples, frames) < 0) {
        bt_audio_drop();
        bt_owner = -1;
        return -1;
    }
    return 0;
}

int sound_end(void)
{
    if (!bt_mine())
        return hda_stream_end();
    /* The rest plays out before the stream is let go */
    for (int t = 0; t < STALLED_MS && bt_audio_queued() && !task_killed();
         t += 5)
        task_sleep(5);
    bt_owner = -1;
    return 0;
}

void sound_abort(int task_id)
{
    if (bt_owner >= 0 && bt_owner == task_id) {
        bt_audio_drop();
        bt_owner = -1;
    }
    hda_stream_abort(task_id);
}

int sound_who(void)
{
    return bt_owner >= 0 ? bt_owner : hda_stream_who();
}

void sound_levels(uint8_t out[HDA_LEVELS])
{
    if (bt_owner < 0) {
        hda_stream_levels(out);
        return;
    }
    for (int q = 0; q < HDA_LEVELS; q++)
        out[q] = bt_peaks[q];
}

/* hda_beep's square wave, to the headphones; it waits until played */
int sound_beep(uint32_t hz, uint32_t ms)
{
    if (!bt_audio_ready() || bt_owner >= 0)
        return hda_beep(hz, ms);
    static int16_t tone[256 * 2];
    if (!hz || ms > 2000)
        return -1;
    if (hz >= 24000)
        return -1;
    /* The phase in a 32-bit turn, not a period in whole samples: 48000
       / 880 is 54.5, and a period of 54 beeps at 889 Hz - an A that is
       a sixth of a semitone sharp */
    uint32_t frames = 48000 * ms / 1000, phase = 0;
    uint32_t step = (uint32_t)(((uint64_t)hz << 32) / 48000);
    for (uint32_t at = 0; at < frames; at += 256) {
        uint32_t n = frames - at < 256 ? frames - at : 256;
        for (uint32_t i = 0; i < n; i++, phase += step) {
            int16_t v = phase < 0x80000000u ? 8000 : -8000;
            tone[i * 2] = v;
            tone[i * 2 + 1] = v;
        }
        if (bt_feed(tone, n) < 0)
            return -1;
    }
    for (int t = 0; t < STALLED_MS && bt_audio_queued(); t += 5)
        task_sleep(5);
    return 0;
}

const char *sound_where(void)
{
    return bt_audio_ready() ? bt_audio_name() : "speaker";
}
