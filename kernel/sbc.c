/* SBC: the encoder (A2DP 1.3, chapter 12 and appendix B)
 *
 * A frame is sixteen (or four, eight, twelve) blocks of eight samples a
 * channel. Each block goes through the analysis filter into eight
 * subband samples; each subband gets a scale factor - the power of two
 * its loudest sample stays under - and a number of bits from the
 * frame's bitpool, handed out by the allocation the specification
 * fixes, because the sink works out the same numbers from the scale
 * factors alone and reads the samples with them.
 *
 * In integers: the kernel does not touch the FPU. The window is kept
 * at 28 fraction bits and the cosines at 14; a block's sum fits a
 * 64-bit integer with room to spare (a full-scale input reaches about
 * 2^60), and the subband samples come out with 12 fraction bits.
 */

#include <stdint.h>
#include "include/sbc.h"
#include "include/string.h"

/* Proto_8_80, the window of the eight-band analysis filter: appendix B,
   in the order X is kept in (the newest sample at index 0). The signs
   are the specification's: the prototype is symmetric, and every other
   run of sixteen has its sign turned. */
#define W(x) ((int32_t)((x) * 268435456.0 + ((x) < 0 ? -0.5 : 0.5)))
static const int32_t proto[80] = {
    W(0.00000000E+00), W(1.56575398E-04), W(3.43256425E-04), W(5.54620202E-04),
    W(8.23919506E-04), W(1.13992507E-03), W(1.47640169E-03), W(1.78371725E-03),
    W(2.01182542E-03), W(2.10371989E-03), W(1.99454554E-03), W(1.61656283E-03),
    W(9.02154502E-04), W(-1.78805361E-04), W(-1.64973098E-03), W(-3.49717454E-03),
    W(5.65949473E-03), W(8.02941163E-03), W(1.04584443E-02), W(1.27472335E-02),
    W(1.46525263E-02), W(1.59045603E-02), W(1.62208471E-02), W(1.53184106E-02),
    W(1.29371806E-02), W(8.85757540E-03), W(2.92408442E-03), W(-4.91578024E-03),
    W(-1.46404076E-02), W(-2.61098752E-02), W(-3.90751381E-02), W(-5.31873032E-02),
    W(6.79989431E-02), W(8.29847578E-02), W(9.75753918E-02), W(1.11196689E-01),
    W(1.23264548E-01), W(1.33264415E-01), W(1.40753505E-01), W(1.45389847E-01),
    W(1.46955068E-01), W(1.45389847E-01), W(1.40753505E-01), W(1.33264415E-01),
    W(1.23264548E-01), W(1.11196689E-01), W(9.75753918E-02), W(8.29847578E-02),
    W(-6.79989431E-02), W(-5.31873032E-02), W(-3.90751381E-02), W(-2.61098752E-02),
    W(-1.46404076E-02), W(-4.91578024E-03), W(2.92408442E-03), W(8.85757540E-03),
    W(1.29371806E-02), W(1.53184106E-02), W(1.62208471E-02), W(1.59045603E-02),
    W(1.46525263E-02), W(1.27472335E-02), W(1.04584443E-02), W(8.02941163E-03),
    W(-5.65949473E-03), W(-3.49717454E-03), W(-1.64973098E-03), W(-1.78805361E-04),
    W(9.02154502E-04), W(1.61656283E-03), W(1.99454554E-03), W(2.10371989E-03),
    W(2.01182542E-03), W(1.78371725E-03), W(1.47640169E-03), W(1.13992507E-03),
    W(8.23919506E-04), W(5.54620202E-04), W(3.43256425E-04), W(1.56575398E-04),
};
#undef W

/* cos(j * pi / 16) for j = 0..16, at 14 fraction bits: the matrix
   M[k][i] = cos((k + 0.5) * (i - 4) * pi / 8) is cos(m * pi / 16) with
   m = (2k + 1) * (i - 4), so these seventeen are all of it */
static const int32_t cos16[17] = {
    16384, 16069, 15137, 13623, 11585, 9102, 6270, 3196, 0,
    -3196, -6270, -9102, -11585, -13623, -15137, -16069, -16384,
};

static int32_t matrix[SBC_SUBBANDS][16];

static void make_matrix(void)
{
    for (int k = 0; k < SBC_SUBBANDS; k++)
        for (int i = 0; i < 16; i++) {
            int m = ((2 * k + 1) * (i - 4)) % 32;
            if (m < 0)
                m += 32;
            matrix[k][i] = m <= 16 ? cos16[m] : cos16[32 - m];
        }
}

/* The loudness allocation's offsets (12.6.3), by sampling rate */
static const int offset8[4][8] = {
    { -2, 0, 0, 0, 0, 0, 0, 1 },
    { -3, 0, 0, 0, 0, 0, 1, 2 },
    { -4, 0, 0, 0, 0, 0, 1, 2 },
    { -4, 0, 0, 0, 0, 0, 1, 2 },
};

int sbc_enc_init(struct sbc_enc *e, int freq, int blocks, int mode,
                 int alloc, int bitpool)
{
    if (freq < 0 || freq > 3 || (blocks != 4 && blocks != 8 &&
        blocks != 12 && blocks != 16) || mode < 0 || mode > 3 ||
        alloc < 0 || alloc > 1 || bitpool < 2)
        return -1;
    int channels = mode == SBC_MONO ? 1 : 2;
    /* 12.5: at most 16 bits a subband sample, and a stereo frame's pool
       is shared by both channels */
    int shared = mode == SBC_STEREO || mode == SBC_JOINT;
    int most = 16 * SBC_SUBBANDS * (shared ? 2 : 1);
    if (bitpool > most || bitpool > 250)
        return -1;
    memset(e, 0, sizeof(*e));
    e->freq = freq;
    e->blocks = blocks;
    e->mode = mode;
    e->alloc = alloc;
    e->bitpool = bitpool;
    e->channels = channels;
    if (!matrix[0][0])
        make_matrix();
    return 0;
}

int sbc_frame_samples(const struct sbc_enc *e)
{
    return e->blocks * SBC_SUBBANDS;
}

int sbc_frame_bytes(const struct sbc_enc *e)
{
    /* 12.9: the header, the scale factors, then the samples */
    int n = 4 + (4 * SBC_SUBBANDS * e->channels) / 8;
    if (e->mode == SBC_JOINT)
        n += (SBC_SUBBANDS + e->blocks * e->bitpool + 7) / 8;
    else if (e->mode == SBC_STEREO)
        n += (e->blocks * e->bitpool + 7) / 8;
    else
        n += (e->blocks * e->channels * e->bitpool + 7) / 8;
    return n;
}

/* Eight new samples of one channel in, eight subband samples out */
static void analyse(int32_t *x, const int16_t *in, int step, int32_t *s)
{
    for (int i = 79; i >= SBC_SUBBANDS; i--)
        x[i] = x[i - SBC_SUBBANDS];
    /* the first of the eight goes deepest: X[7] .. X[0] */
    for (int i = SBC_SUBBANDS - 1; i >= 0; i--, in += step)
        x[i] = *in;
    int64_t y[16];
    for (int i = 0; i < 16; i++) {
        int64_t v = 0;
        for (int j = 0; j < 5; j++)
            v += (int64_t)proto[i + 16 * j] * x[i + 16 * j];
        y[i] = v;
    }
    for (int k = 0; k < SBC_SUBBANDS; k++) {
        int64_t v = 0;
        for (int i = 0; i < 16; i++)
            v += matrix[k][i] * y[i];
        /* 28 + 14 fraction bits down to 12 */
        s[k] = (int32_t)((v + ((int64_t)1 << 29)) >> 30);
    }
}

/* 12.6.3: the bits each subband gets. 'chs' channels share the pool
   (two for stereo, one for mono and for each channel of dual) */
static void allocate(const struct sbc_enc *e, int (*sf)[SBC_SUBBANDS],
                     int chs, int bits[][SBC_SUBBANDS])
{
    int need[2][SBC_SUBBANDS];
    int most = 0;
    for (int ch = 0; ch < chs; ch++)
        for (int sb = 0; sb < SBC_SUBBANDS; sb++) {
            int n;
            if (e->alloc == SBC_SNR) {
                n = sf[ch][sb];
            } else if (sf[ch][sb] == 0) {
                n = -5;
            } else {
                int loud = sf[ch][sb] - offset8[e->freq][sb];
                n = loud > 0 ? loud / 2 : loud;
            }
            need[ch][sb] = n;
            if (n > most)
                most = n;
        }

    int count = 0, slices = 0, slice = most + 1;
    do {
        slice--;
        count += slices;
        slices = 0;
        for (int ch = 0; ch < chs; ch++)
            for (int sb = 0; sb < SBC_SUBBANDS; sb++) {
                if (need[ch][sb] > slice + 1 && need[ch][sb] < slice + 16)
                    slices++;
                else if (need[ch][sb] == slice + 1)
                    slices += 2;
            }
    } while (count + slices < e->bitpool);
    if (count + slices == e->bitpool) {
        count += slices;
        slice--;
    }

    for (int ch = 0; ch < chs; ch++)
        for (int sb = 0; sb < SBC_SUBBANDS; sb++) {
            if (need[ch][sb] < slice + 2) {
                bits[ch][sb] = 0;
            } else {
                int b = need[ch][sb] - slice;
                bits[ch][sb] = b > 16 ? 16 : b;
            }
        }

    /* What is left of the pool, a subband at a time, the channels
       taking turns in each */
    int ch = 0, sb = 0;
    while (count < e->bitpool && sb < SBC_SUBBANDS) {
        if (bits[ch][sb] >= 2 && bits[ch][sb] < 16) {
            bits[ch][sb]++;
            count++;
        } else if (need[ch][sb] == slice + 1 && e->bitpool > count + 1) {
            bits[ch][sb] = 2;
            count += 2;
        }
        if (ch + 1 < chs) {
            ch++;
        } else {
            ch = 0;
            sb++;
        }
    }
    ch = 0;
    sb = 0;
    while (count < e->bitpool && sb < SBC_SUBBANDS) {
        if (bits[ch][sb] < 16) {
            bits[ch][sb]++;
            count++;
        }
        if (ch + 1 < chs) {
            ch++;
        } else {
            ch = 0;
            sb++;
        }
    }
}

struct bits_out {
    uint8_t *p;
    int at;                             /* bits written */
};

static void put(struct bits_out *b, uint32_t v, int n)
{
    for (int i = n - 1; i >= 0; i--, b->at++) {
        if (!(b->at & 7))
            b->p[b->at >> 3] = 0;
        if ((v >> i) & 1)
            b->p[b->at >> 3] |= (uint8_t)(0x80 >> (b->at & 7));
    }
}

/* 12.9: CRC-8, x^8 + x^4 + x^3 + x^2 + 1, from 0x0F, over the header
   after the sync word (bitpool included, the CRC itself left out) and
   the scale factors, bit by bit */
static uint8_t crc_bits(const uint8_t *p, int nbits)
{
    uint8_t crc = 0x0F;
    for (int i = 0; i < nbits; i++) {
        int bit = (p[i >> 3] >> (7 - (i & 7))) & 1;
        int top = (crc >> 7) & 1;
        crc = (uint8_t)(crc << 1);
        if (top ^ bit)
            crc ^= 0x1D;
    }
    return crc;
}

int sbc_encode(struct sbc_enc *e, const int16_t *pcm, uint8_t *out)
{
    int32_t s[16][2][SBC_SUBBANDS];
    int chs = e->channels;
    for (int blk = 0; blk < e->blocks; blk++)
        for (int ch = 0; ch < chs; ch++)
            analyse(e->x[ch], pcm + blk * SBC_SUBBANDS * chs + ch, chs,
                    s[blk][ch]);

    /* The scale factors: the subband's loudest sample is under
       2^(sf + 1), samples having 12 fraction bits */
    int sf[2][SBC_SUBBANDS];
    for (int ch = 0; ch < chs; ch++)
        for (int sb = 0; sb < SBC_SUBBANDS; sb++) {
            int32_t most = 0;
            for (int blk = 0; blk < e->blocks; blk++) {
                int32_t v = s[blk][ch][sb];
                if (v < 0)
                    v = -v;
                if (v > most)
                    most = v;
            }
            int f = 0;
            while (f < 15 && most >= ((int32_t)1 << (f + 1 + 12)))
                f++;
            sf[ch][sb] = f;
        }

    int bits[2][SBC_SUBBANDS];
    if (e->mode == SBC_STEREO || e->mode == SBC_JOINT) {
        allocate(e, sf, 2, bits);
    } else {
        for (int ch = 0; ch < chs; ch++)
            allocate(e, &sf[ch], 1, &bits[ch]);
    }

    struct bits_out b = { out, 0 };
    put(&b, 0x9C, 8);                   /* the sync word */
    put(&b, (uint32_t)e->freq, 2);
    put(&b, (uint32_t)(e->blocks / 4 - 1), 2);
    put(&b, (uint32_t)e->mode, 2);
    put(&b, (uint32_t)e->alloc, 1);
    put(&b, 1, 1);                      /* eight subbands */
    put(&b, (uint32_t)e->bitpool, 8);
    put(&b, 0, 8);                      /* the CRC, below */
    /* Joint stereo could send a subband as sum and difference; none is,
       so a sink that takes only joint frames still gets plain stereo */
    int join = e->mode == SBC_JOINT ? SBC_SUBBANDS : 0;
    put(&b, 0, join);
    for (int ch = 0; ch < chs; ch++)
        for (int sb = 0; sb < SBC_SUBBANDS; sb++)
            put(&b, (uint32_t)sf[ch][sb], 4);

    /* The CRC's bits: bytes 1 and 2, then the join flags and the scale
       factors (from bit 32 on), as one run without the CRC byte */
    uint8_t run[2 + 9];
    run[0] = out[1];
    run[1] = out[2];
    int sfbits = join + 4 * SBC_SUBBANDS * chs;
    for (int i = 0; i < (sfbits + 7) / 8; i++)
        run[2 + i] = out[4 + i];
    out[3] = crc_bits(run, 16 + sfbits);

    for (int blk = 0; blk < e->blocks; blk++)
        for (int ch = 0; ch < chs; ch++)
            for (int sb = 0; sb < SBC_SUBBANDS; sb++) {
                int n = bits[ch][sb];
                if (!n)
                    continue;
                /* (s / 2^(sf+1) + 1) * levels / 2, rounded down */
                int64_t levels = ((int64_t)1 << n) - 1;
                int shift = sf[ch][sb] + 1 + 12;
                int64_t v = (int64_t)s[blk][ch][sb] + ((int64_t)1 << shift);
                int64_t q = (v * levels) >> (shift + 1);
                if (q < 0)
                    q = 0;
                if (q > levels - 1)
                    q = levels - 1;
                put(&b, (uint32_t)q, n);
            }
    while (b.at & 7)
        put(&b, 0, 1);
    return b.at >> 3;
}
