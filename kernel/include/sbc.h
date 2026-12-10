#ifndef THREADOS_SBC_H
#define THREADOS_SBC_H

#include <stdint.h>

/* SBC, the low-complexity subband codec every Bluetooth headphone takes
 * (A2DP 1.3, chapter 12 and appendix B). The encoder only: sound goes
 * from this machine to headphones, never the other way.
 *
 * Eight subbands, always: a sink must take both four and eight, and
 * eight sounds better for the same bits. The rest is what the sink
 * agreed to - the sampling rate, the blocks per frame, mono, two
 * channels or stereo, the allocation and the bitpool.
 */

#define SBC_SUBBANDS    8

/* The codes the frame header and AVDTP use */
#define SBC_FREQ_16000  0
#define SBC_FREQ_32000  1
#define SBC_FREQ_44100  2
#define SBC_FREQ_48000  3

#define SBC_MONO        0
#define SBC_DUAL        1
#define SBC_STEREO      2
#define SBC_JOINT       3               /* no subband joined: stereo frames
                                           with joint's header */

#define SBC_LOUDNESS    0
#define SBC_SNR         1

#define SBC_MAX_FRAME   520             /* two channels, bitpool 250 */

struct sbc_enc {
    int freq, blocks, mode, alloc, bitpool;
    int channels;
    int32_t x[2][80];                   /* the analysis filter's history */
};

/* 0 = set up; -1 = something a frame cannot say */
int sbc_enc_init(struct sbc_enc *e, int freq, int blocks, int mode,
                 int alloc, int bitpool);
/* Samples per channel one frame takes */
int sbc_frame_samples(const struct sbc_enc *e);
/* Bytes one frame is (every frame of a stream is the same size) */
int sbc_frame_bytes(const struct sbc_enc *e);
/* One frame from sbc_frame_samples() samples per channel, 16-bit,
   interleaved when there are two; returns its length in bytes */
int sbc_encode(struct sbc_enc *e, const int16_t *pcm, uint8_t *out);

#endif
