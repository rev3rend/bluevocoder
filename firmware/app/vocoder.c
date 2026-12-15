/* SPDX-License-Identifier: GPL-3.0-only
 * Copyright (C) 2026 R. Luke DuBois */
/* The vocoder (docs/SPEC.md "v0.2", "Vocoder algorithms"), eight algorithms on ALGORITHM (prm[P_ALGO]):
 *   MOOG             R. Luke DuBois's gen~ design (below), as before 1.2 but for RES's reach: Q 3 .. 32.5 over
 *                    RES 0 .. 0.5 (gen's 15 .. 32.5 before), 32.5 .. 50 over 0.5 .. 1 as gen's; every bank the same
 *                    (the author, 2026-12-12); gen's export within float rounding (-80 dB) at and above RES 0.5
 *   RING RINGSINE    (1.3) the carrier (the synth; RINGSINE: its voices' sines, synth.c) times the voice, sample by
 *                    sample; mono
 *   COMB             (1.3) the carrier is the synth's combs on the voice (synth.c: a comb a note, RES its feedback):
 *                    through, mono. These three: FREEZE holds the voice (vc_hold: its last 46 ms, looped)
 *   (all)            VOCODER 2's ATTACK / RELEASE (1.2) set the followers' slide, 0.5 .. 500 ms / 5 ms .. 5 s; at
 *                    their defaults MOOG's 2 / 20 ms exactly (the same constants). The FFTs:
 *                    the voice's magnitudes slew bin by bin at those rates, frame to frame
 *   (all)            VOCODER 2's SHIFT (1.2): the voice's band k drives the carrier's band k + SHIFT (the FFTs: its
 *                    bin k the carrier's bin k + SHIFT); past either end, silence. 0: the fused loop
 *   ROLAND KORG PAIA EMS BARK   the same channel (resonator, follower, latch, DC block, spread) over another bank of
 *                    bands (voc_banks.h, tools/gen_voc_banks.py): one resonator a band, constant Q from band to band
 *                    and MOOG's range on RES (the author, 2026-12-12; 1.2's first builds gave each band a natural Q
 *                    from its spacing); an edge band (EMS's low-pass 140 Hz,
 *                    ROLAND's / EMS's high-pass) a fixed 2-pole Butterworth
 *   FFT128 FFT512    cross-synthesis: the carrier's and the modulator's spectra (one complex FFT of both, a Hamming
 *                    window), the carrier's bins times the modulator's magnitudes (held while frozen; smoothed across
 *                    the bins by RES, shown as SMOOTH: 0 .. ~1.5 kHz wide; with a little dither so a frozen spectrum
 *                    still moves), back by an inverse
 *                    FFT, the window again (the frame's edges tapered: the spectrum's change spreads over the whole
 *                    frame) and overlap-add, overlap 4 (hop N / 4), normalised by the summed squared windows at each
 *                    position: flat for every window. (1.2's first try windowed the way in only, at overlap 2: the
 *                    frames' edges buzzed, 11 dB of inharmonic energy where it is now 24 / 30: tests/vocoder_test.c
 *                    "between the harmonics"; overlap 8 made FFT128 33 dB but overloaded the CPU on the unit.) The
 *                    window and the normalisation are tables, made when the size changes. (1.2's first build let RES
 *                    pick among five windows: with both sides windowed they differed by only 17 .. 25 dB, inaudible;
 *                    the author chose spectral smoothing for the knob and Hamming throughout)
 * MOOG's description, from 1.0: R. Luke DuBois's gen~ design (the Max patch lukevocoder, its subpatchers
 * vocoderchannel and genreson), reimplemented here in float on the FPU. Not the code Max exports: the same
 * signal flow, checked against that export's output in tests/vocoder_test.c (tests/vocoder_ref.h, made by
 * tools/vocoder_ref.cpp).
 *
 *   carrier stage   c = carrier x gain, plus white noise x noise x an envelope follower on |c| (up 10, down 400
 *                   samples): noise that follows the synth
 *   16 bands        constant Q (res, smoothed: three one-pole stages, ~30 Hz). Each band: the modulator through a
 *                   two-pole resonator (gen's reson: y = (1 - r)(x - r x[n-2]) + 2 r cos w y[n-1] - r^2 y[n-2],
 *                   r = exp(-2 pi (Fc / Q) / sr)), |.| through an envelope follower (up 2 ms, down 20 ms), a latch
 *                   (freeze: the envelope held), times c through the same resonator, a DC block
 *   out             the 16 summed, into two sides: spread 0 both get every band (mono); towards 1 the odd bands
 *                   (band 1 = 104.5 Hz) fade out of the right side and the even ones out of the left (spread 1: odd
 *                   left, even right). The near side keeps its band at unity, the far side 1 - spread, and both
 *                   are lifted by sqrt(2 / (1 + (1 - spread)^2)) (VC_SPREAD_COMP) so each side's level stays about
 *                   the mono one (the bands are mostly uncorrelated: power adds): x1 at 0, +3 dB at 1.
 *
 * Unlike the export, which computes exp and cos per band per sample, the cosines are constants here and r is
 * recomputed once per block (32 frames) from the smoothed Q. The loop runs band by band over the block, so a band's
 * state stays in registers. Everything an ISR touches is FM1_FPU (platform.h: an unmarked float helper would run as
 * soft float). The main loop never computes a float: it sets the knob values (prm[], 0 .. 100), the ISR maps them. */
#define VB 16                    /* MOOG's bands */
#include "voc_banks.h"
#define VC_FS 44100.0f
#define VC_QSMOOTH 0.0042742627f /* gen: sin(188.5 / sr), the Q smoothing's coefficient */
#define VC_UP (1.0f / 88.2f)     /* the bands' followers: 2 ms up, 20 ms down (gen slide, in samples) */
#define VC_DOWN (1.0f / 882.0f)
#define VC_NUP (1.0f / 10.0f)    /* the noise's follower: 10 samples up, 400 down */
#define VC_NDOWN (1.0f / 400.0f)
#define VC_DC 0.9997f            /* gen's dcblock */
#define VC_TINY 1e-20f           /* below this a decaying state is set to 0 (no denormals: they are slow) */

/* the band centres (Hz) of the gen patch, and 2 cos(2 pi Fc / 44100) for each */
static const float VC_FC[VB] = {104.5f, 179.5f, 226.0f, 284.5f, 358.5f, 452.0f, 569.5f, 717.5f,
                                904.0f, 1139.0f, 1435.0f, 1808.0f, 2260.0f, 2852.0f, 3616.0f, 4556.0f};
static const float VC_2COS[VB] = {1.999778330f, 1.999345985f, 1.998963279f, 1.998357189f, 1.997391646f, 1.995854191f,
                                  1.993419912f, 1.989558855f, 1.983433950f, 1.973722944f, 1.958344437f, 1.934010235f,
                                  1.897211662f, 1.837146269f, 1.740395589f, 1.593232101f};

/* sqrt(2 / (1 + (1 - s)^2)) for spread s = 0, 0.01, .. 1 (tools: python, exact to 6 places): no sqrt in the ISR */
static const float VC_SPREAD_COMP[101] = {
    1.000000f, 1.005012f, 1.010049f, 1.015111f, 1.020196f, 1.025304f, 1.030435f, 1.035589f,
    1.040764f, 1.045960f, 1.051177f, 1.056413f, 1.061669f, 1.066944f, 1.072236f, 1.077545f,
    1.082870f, 1.088211f, 1.093566f, 1.098934f, 1.104315f, 1.109708f, 1.115111f, 1.120523f,
    1.125943f, 1.131371f, 1.136804f, 1.142242f, 1.147683f, 1.153126f, 1.158569f, 1.164011f,
    1.169451f, 1.174886f, 1.180316f, 1.185738f, 1.191152f, 1.196554f, 1.201944f, 1.207319f,
    1.212678f, 1.218019f, 1.223339f, 1.228637f, 1.233910f, 1.239156f, 1.244374f, 1.249561f,
    1.254714f, 1.259832f, 1.264911f, 1.269950f, 1.274946f, 1.279897f, 1.284800f, 1.289652f,
    1.294451f, 1.299194f, 1.303880f, 1.308504f, 1.313064f, 1.317559f, 1.321984f, 1.326337f,
    1.330616f, 1.334817f, 1.338939f, 1.342978f, 1.346931f, 1.350796f, 1.354571f, 1.358252f,
    1.361837f, 1.365323f, 1.368708f, 1.371989f, 1.375163f, 1.378229f, 1.381184f, 1.384025f,
    1.386750f, 1.389358f, 1.391845f, 1.394211f, 1.396452f, 1.398567f, 1.400555f, 1.402413f,
    1.404140f, 1.405734f, 1.407195f, 1.408521f, 1.409710f, 1.410761f, 1.411675f, 1.412449f,
    1.413084f, 1.413578f, 1.413931f, 1.414143f, 1.414214f};

#define VPUB 240u                /* the screen's bars at most: FFT512's first 240 bins, a pixel each */
typedef struct {
    float mx1, mx2, my1, my2;    /* the modulator's resonator (an edge band: its biquad's x1 x2 y1 y2) */
    float cx1, cx2, cy1, cy2;    /* the carrier's */
    float env, held;             /* the follower, and what the latch holds (= env unless frozen) */
} vband_t;

enum { VA_MOOG, VA_ROLAND, VA_KORG, VA_PAIA, VA_EMS, VA_BARK, VA_FFT128, VA_FFT512, VA_RING, VA_RINGSINE, VA_COMB,
       VA_LPC, VA_PSOLA, VA_HARMONIZE, NALGO };              /* prm[P_ALGO] (params.c AL_*, ALGO_MAX the last offered) */
#define VRING_TRIM 0.114f         /* RING / RINGSINE: carrier x voice, to MOOG's level (tests/vocoder_test.c) */
#define VCOMB_TRIM 0.0098f       /* COMB: the combs (synth.c) keep the voice's level on average: the vocoder's GAIN
                                  * (x25.5 at 0.5) taken back out, MAKEUP's x2, and 6 dB down (a harmonic voice: ~+11 dB
                                  * over MOOG at RES 0.5, ~-11 at 1.0 where the peaks are narrow: app_test) */
#define VF_NMAX 512u
#define VF_DITHER 0.05f          /* the modulator's magnitudes x (1 +- this), each frame: a frozen spectrum moves */
/* the levels against MOOG's at RES 0.5 on the author's test signals (tests/vocoder_test.c measures them): the banks
 * have more or fewer bands, further apart, at MOOG's Q; RES moves their level as it moves MOOG's (gen's) */
static const float VTRIM[NBANK] = {1.0f, 1.136f, 0.8699f, 2.571f, 1.413f, 1.413f};
static const float VF_SCALE[2] = {0.160f, 0.500f};   /* FFT128, FFT512 (at SMOOTH 0.5: smoothing lowers the peaks) */

/* the FFTs' buffers (the pool: zero at boot, 14 KB) */
static float vf_in_c[VF_NMAX] __attribute__((section(".pool")));
static float vf_in_m[VF_NMAX] __attribute__((section(".pool")));
static float vf_out_l[VF_NMAX] __attribute__((section(".pool")));
static float vf_out_r[VF_NMAX] __attribute__((section(".pool")));
static float vf_re[VF_NMAX] __attribute__((section(".pool")));
static float vf_im[VF_NMAX] __attribute__((section(".pool")));
static float vf_mag[VF_NMAX / 2u + 1u] __attribute__((section(".pool")));   /* the voice's magnitudes (held: frozen) */
static float vf_sm[VF_NMAX / 2u + 1u] __attribute__((section(".pool")));    /* the same, smoothed across the bins */
#define VF_OV 4u                 /* overlap: a frame every N / 4 samples */
static float vf_norm[VF_NMAX / VF_OV] __attribute__((section(".pool")));   /* 1 / (N sum_r w[j + r hop]^2), per window */
static float vf_wtab[VF_NMAX] __attribute__((section(".pool")));   /* the window, for the window and size in use */

static struct {
    vband_t b[VBMAX];
    float q1, q2, q3;            /* Q through the three smoothing stages */
    float nenv;                  /* the noise's follower */
    float dc_x[2], dc_y[2];      /* the DC blocks of the even and the odd bands' sums */
    uint32_t rng;
    uint8_t started;             /* the smoothing starts at the first Q (gen starts at 0: a ~100 ms sweep) */
    uint8_t algo;                /* the algorithm running (a change: every state silenced first) */
    uint8_t vf_normed;           /* the size vf_wtab / vf_norm are for (1 + size bit; 0 none) */
    float vf_wsum;               /* the window's sum */
    uint16_t vf_fill;            /* the FFT's samples into the frame being gathered (0 .. the hop) */
    /* the knobs: prm[P_RES .. P_SPREAD] (params.c), read per block */
    volatile uint8_t freeze;     /* REC: the envelopes held */
    /* or, for the tests: gen's own values (q >= 0 overrides the knobs) */
    float t_q, t_gain, t_noise, t_spread;
    uint8_t t_flat;              /* (tests) the FFTs' modulator magnitudes all 1, no dither: the output is the carrier */
    volatile uint8_t pub_env[VPUB];   /* the held envelopes for the screen, 0 .. 255 (log scale, 60 dB) */
    volatile uint8_t pub_n;      /* how many (the bank's bands; FFT128 its 64 bins, FFT512 its first 240) */
} vc = {.rng = 0x9E3779B9u, .t_q = -1.0f, .pub_n = VB};

static FM1_FPU float vc_abs(float x) { return x < 0.0f ? -x : x; }

static FM1_FPU float vc_exp_small(float x)       /* e^x for -0.05 < x <= 0 (r = exp(-2 pi bw / sr), Q >= 15) */
{
    return 1.0f + x * (1.0f + x * (0.5f + x * (1.0f / 6.0f + x * (1.0f / 24.0f))));
}

static FM1_FPU float vc_exp(float x)             /* e^x for -20 < x <= 0 (the other banks' low Qs): 2^(x log2 e) */
{
    float y = x * 1.44269504f, f, p;
    int32_t n = (int32_t)y;
    if (y < (float)n)
        n--;                                     /* floor */
    f = y - (float)n;                            /* 0 .. 1 */
    p = 1.0f + f * (0.693147182f + f * (0.240226507f + f * (0.0555041087f + f * (0.00961812911f +
                                                                                f * 0.00133335581f))));
    for (; n < 0; n++)
        p *= 0.5f;
    return p;
}

static FM1_FPU float vc_sqrt(float x)            /* sqrt for x >= 0, no divide: x / sqrt(x), the inverse from the
                                                  * exponent's guess and three Newtons (~1e-7) */
{
    union { float f; uint32_t u; } v = {x};
    float y;
    if (x <= 1e-30f)
        return 0.0f;
    v.u = 0x5F3759DFu - (v.u >> 1);
    y = v.f;
    y = y * (1.5f - 0.5f * x * y * y);
    y = y * (1.5f - 0.5f * x * y * y);
    y = y * (1.5f - 0.5f * x * y * y);
    return x * y;
}

static FM1_FPU float vc_noise(void)              /* white, -1 .. 1 (a 32-bit LCG's top bits) */
{
    vc.rng = vc.rng * 1664525u + 1013904223u;
    return (float)(int32_t)vc.rng * (1.0f / 2147483648.0f);
}

static FM1_FPU uint8_t vc_env_byte(float e)      /* an envelope (0 .. ~1) -> 0 .. 255 over -60 .. 0 dB, for the bars */
{
    int32_t k = 0;
    if (e <= 0.001f)
        return 0;
    while (e < 1.0f && k < 60) {                 /* (no log: 1 dB steps by repeated x 1.122) */
        e *= 1.1220185f;
        k++;
    }
    return (uint8_t)(255 - k * 255 / 60);
}

static FM1_FPU uint8_t vc_env_fast(float e)      /* vc_env_byte without its loop (the FFTs' 240 bars): 20 log10 from
                                                  * the float's exponent and mantissa (log2 ~ e + m, within 0.5 dB) */
{
    union { float f; uint32_t u; } v = {e};
    float l2, db;
    int32_t b;
    if (e <= 0.001f)
        return 0;
    l2 = (float)((int32_t)(v.u >> 23) - 127) + (float)(v.u & 0x7FFFFFu) * (1.0f / 8388608.0f);
    db = 6.0206f * l2;                           /* -60 .. 0 dB onto 0 .. 255 */
    b = (int32_t)(255.0f + db * (255.0f / 60.0f));
    return (uint8_t)(b < 0 ? 0 : b > 255 ? 255 : b);
}

static FM1_FPU __attribute__((noinline)) void vc_reset(void)   /* app_audio_stop, an algorithm change: silence */
{
    uint32_t k;
    for (k = 0; k < VBMAX; k++) {
        vband_t *b = &vc.b[k];
        b->mx1 = b->mx2 = b->my1 = b->my2 = b->cx1 = b->cx2 = b->cy1 = b->cy2 = 0.0f;
        b->env = b->held = 0.0f;
    }
    vc.dc_x[0] = vc.dc_x[1] = vc.dc_y[0] = vc.dc_y[1] = 0.0f;
    for (k = 0; k < VPUB; k++)
        vc.pub_env[k] = 0;
    vc.nenv = 0.0f;
    for (k = 0; k < VF_NMAX; k++)
        vf_in_c[k] = vf_in_m[k] = vf_out_l[k] = vf_out_r[k] = 0.0f;
    for (k = 0; k <= VF_NMAX / 2u; k++)
        vf_mag[k] = 0.0f;
    vc.vf_fill = 0;
    vc.vf_normed = 0;
}

/* ------------------------------------------------------------ the filter banks --- */
/* one block of the bank's bands (MOOG, k_bank 0, exactly as 1.0: its constant Q and gen's exp; the others: each
 * band at MOOG's Q, an edge band its biquad), summed into out_l / out_r */
static float vc_envbuf[VBMAX][CTL];              /* SHIFT: each band's held envelope over the block (3 KB) */

/* band k's two filters as a biquad (y = b0 x + b1 x1 + b2 x2 - a1 y1 - a2 y2): an edge's, or gen's reson at its Q */
static FM1_FPU void vc_coef(const vbank_t *bk, int moog, uint32_t k, float q, float *bq)
{
    if ((k == 0u && bk->edge_lo) || (k + 1u == bk->n && bk->edge_hi)) {
        const float *e = k == 0u && bk->edge_lo ? bk->lo : bk->hi;
        bq[0] = e[0], bq[1] = e[1], bq[2] = e[2], bq[3] = e[3], bq[4] = e[4];
    } else {
        float qb = q;                            /* (every band: one Q, 3 .. 50 on RES) */
        float r = moog && qb >= 15.0f ? vc_exp_small(-6.2831853f * VC_FC[k] / (qb * VC_FS))
                       : vc_exp(-6.2831853f * (moog ? VC_FC[k] : bk->fc[k]) / ((qb < 0.3f ? 0.3f : qb) * VC_FS));
        float g1 = 1.0f - r;
        bq[0] = g1, bq[1] = 0.0f, bq[2] = -g1 * r, bq[3] = -r * (moog ? VC_2COS[k] : bk->two_cos[k]), bq[4] = r * r;
    }
}

/* The banks' bands go into two sums, the even bands' and the odd bands' (k even: band 1, 3, .. : left). Each sum is
 * DC-blocked (gen's dcblock was per band; it is linear, so after the sum it is the same: 24 blocks become 2), then the
 * spread mixes them: the near side x comp, the far x far (1.2: from 2 multiplies and a load / store per band per
 * sample to one add) */
static float vc_acc[2][CTL];

static FM1_FPU void vc_acc_clear(uint32_t n)
{
    uint32_t i;
    for (i = 0; i < n; i++)
        vc_acc[0][i] = vc_acc[1][i] = 0.0f;
}

static FM1_FPU void vc_mix(float *out_l, float *out_r, uint32_t n, float far, float comp)
{
    uint32_t i, s;
    for (s = 0; s < 2u; s++) {
        float x1 = vc.dc_x[s], y1 = vc.dc_y[s], *a = vc_acc[s];
        for (i = 0; i < n; i++) {
            float d = a[i] - x1 + VC_DC * y1;
            x1 = a[i];
            y1 = d;
            a[i] = d;
        }
        vc.dc_x[s] = x1;
        vc.dc_y[s] = vc_abs(y1) < VC_TINY ? 0.0f : y1;
    }
    for (i = 0; i < n; i++) {
        out_l[i] = comp * vc_acc[0][i] + far * vc_acc[1][i];
        out_r[i] = far * vc_acc[0][i] + comp * vc_acc[1][i];
    }
}

/* the voice's follower alone (the carrier silent and the band's carrier filter at rest: nothing to multiply; the
 * envelope still follows, so a note finds it current) */
static FM1_FPU void vc_follow(const float *mod, uint32_t n, const float *bq, vband_t *b, int frozen, float up, float dn)
{
    float mx1 = b->mx1, mx2 = b->mx2, my1 = b->my1, my2 = b->my2, env = b->env, held = b->held;
    uint32_t i;
    for (i = 0; i < n; i++) {
        float x = mod[i], y = bq[0] * x + bq[1] * mx1 + bq[2] * mx2 - bq[3] * my1 - bq[4] * my2, a;
        my2 = my1, my1 = y, mx2 = mx1, mx1 = x;
        a = vc_abs(y);
        env += (a > env ? up : dn) * (a - env);
        if (!frozen)
            held = env;
    }
    if (vc_abs(my1) < VC_TINY && vc_abs(my2) < VC_TINY)
        my1 = my2 = 0.0f;
    b->mx1 = mx1, b->mx2 = mx2, b->my1 = my1, b->my2 = my2;
    b->env = env < VC_TINY ? 0.0f : env, b->held = held;
}

/* SHIFT on: the voice's followers first (each band's envelope over the block kept), then the carrier's bands, band j
 * times the envelope of band j - sh (none past either end) */
static FM1_FPU __attribute__((noinline)) void vc_bank_shift(const vbank_t *bk, int moog, const float *c,
                                                            const float *mod, float *out_l, float *out_r, uint32_t n,
                                                            float q, float far, float comp, int frozen,
                                                            float up, float dn, int32_t sh, int csil)
{
    uint32_t i, k;
    float bq[5];
    vc_acc_clear(n);
    for (k = 0; k < bk->n; k++) {                /* the voice */
        vband_t *b = &vc.b[k];
        float mx1 = b->mx1, mx2 = b->mx2, my1 = b->my1, my2 = b->my2, env = b->env, held = b->held;
        vc_coef(bk, moog, k, q, bq);
        for (i = 0; i < n; i++) {
            float x = mod[i], y = bq[0] * x + bq[1] * mx1 + bq[2] * mx2 - bq[3] * my1 - bq[4] * my2, a;
            my2 = my1, my1 = y, mx2 = mx1, mx1 = x;
            a = vc_abs(y);
            env += (a > env ? up : dn) * (a - env);
            if (!frozen)
                held = env;
            vc_envbuf[k][i] = held;
        }
        if (vc_abs(my1) < VC_TINY && vc_abs(my2) < VC_TINY)
            my1 = my2 = 0.0f;
        if (env < VC_TINY)
            env = 0.0f;
        b->mx1 = mx1, b->mx2 = mx2, b->my1 = my1, b->my2 = my2, b->env = env, b->held = held;
    }
    for (k = 0; k < bk->n; k++) {                /* the carrier, each band under its shifted envelope */
        vband_t *b = &vc.b[k];
        int32_t src = (int32_t)k - sh;
        const float *e = src >= 0 && src < (int32_t)bk->n ? vc_envbuf[src] : 0;
        float cx1 = b->cx1, cx2 = b->cx2, cy1 = b->cy1, cy2 = b->cy2, *acc = vc_acc[k & 1u];
        vc.pub_env[k] = e ? vc_env_byte(e[n - 1u] * 4.0f) : 0;
        if (csil && cx1 == 0.0f && cx2 == 0.0f && cy1 == 0.0f && cy2 == 0.0f)
            continue;                            /* (the carrier silent, its filter at rest: nothing) */
        vc_coef(bk, moog, k, q, bq);
        for (i = 0; i < n; i++) {
            float x = c[i], cy = bq[0] * x + bq[1] * cx1 + bq[2] * cx2 - bq[3] * cy1 - bq[4] * cy2;
            cy2 = cy1, cy1 = cy, cx2 = cx1, cx1 = x;
            if (e)
                acc[i] += cy * e[i];
        }
        if (vc_abs(cy1) < VC_TINY && vc_abs(cy2) < VC_TINY)
            cy1 = cy2 = 0.0f;
        b->cx1 = cx1, b->cx2 = cx2, b->cy1 = cy1, b->cy2 = cy2;
    }
    vc_mix(out_l, out_r, n, far, comp);
}

static FM1_FPU __attribute__((noinline)) void vc_bank(const vbank_t *bk, int moog, const float *c, const float *mod,
                                                      float *out_l, float *out_r, uint32_t n, float q,
                                                      float far, float comp, int frozen, float up, float dn, int csil)
{
    uint32_t i, k;
    vc_acc_clear(n);
    for (k = 0; k < bk->n; k++) {
        vband_t *b = &vc.b[k];
        int edge = (k == 0u && bk->edge_lo) || (k + 1u == bk->n && bk->edge_hi);
        float mx1 = b->mx1, mx2 = b->mx2, my1 = b->my1, my2 = b->my2;
        float cx1 = b->cx1, cx2 = b->cx2, cy1 = b->cy1, cy2 = b->cy2;
        float env = b->env, held = b->held, *acc = vc_acc[k & 1u];
        if (csil && cx1 == 0.0f && cx2 == 0.0f && cy1 == 0.0f && cy2 == 0.0f) {   /* nothing to multiply */
            float bq[5];
            vc_coef(bk, moog, k, q, bq);
            vc_follow(mod, n, bq, b, frozen, up, dn);
            vc.pub_env[k] = vc_env_byte(b->held * 4.0f);
            continue;
        }
        if (!edge) {                             /* gen's reson at this band's Q (1.0's loop) */
            float qb = q;                            /* (every band: one Q, 3 .. 50 on RES) */
            float r = moog && qb >= 15.0f ? vc_exp_small(-6.2831853f * VC_FC[k] / (qb * VC_FS))
                           : vc_exp(-6.2831853f * (moog ? VC_FC[k] : bk->fc[k]) / ((qb < 0.3f ? 0.3f : qb) * VC_FS));
            float g1 = 1.0f - r, c1 = r * (moog ? VC_2COS[k] : bk->two_cos[k]), c2 = -r * r;
            for (i = 0; i < n; i++) {
                float x = mod[i], y, a, cy;
                y = g1 * (x - r * mx2) + c1 * my1 + c2 * my2;
                my2 = my1;
                my1 = y;
                mx2 = mx1;
                mx1 = x;
                cy = g1 * (c[i] - r * cx2) + c1 * cy1 + c2 * cy2;
                cy2 = cy1;
                cy1 = cy;
                cx2 = cx1;
                cx1 = c[i];
                a = vc_abs(y);
                env += (a > env ? up : dn) * (a - env);
                if (!frozen)
                    held = env;
                acc[i] += cy * held;
            }
        } else {                                 /* a fixed 2-pole Butterworth: y = b0 x + b1 x1 + b2 x2 - a1 y1 - a2 y2 */
            const float *e = k == 0u && bk->edge_lo ? bk->lo : bk->hi;
            float b0 = e[0], b1 = e[1], b2 = e[2], a1 = e[3], a2 = e[4];
            for (i = 0; i < n; i++) {
                float x = mod[i], y, a, cy;
                y = b0 * x + b1 * mx1 + b2 * mx2 - a1 * my1 - a2 * my2;
                my2 = my1;
                my1 = y;
                mx2 = mx1;
                mx1 = x;
                cy = b0 * c[i] + b1 * cx1 + b2 * cx2 - a1 * cy1 - a2 * cy2;
                cy2 = cy1;
                cy1 = cy;
                cx2 = cx1;
                cx1 = c[i];
                a = vc_abs(y);
                env += (a > env ? up : dn) * (a - env);
                if (!frozen)
                    held = env;
                acc[i] += cy * held;
            }
        }
        if (vc_abs(my1) < VC_TINY && vc_abs(my2) < VC_TINY)
            my1 = my2 = 0.0f;
        if (vc_abs(cy1) < VC_TINY && vc_abs(cy2) < VC_TINY)
            cy1 = cy2 = 0.0f;
        if (env < VC_TINY)
            env = 0.0f;
        b->mx1 = mx1, b->mx2 = mx2, b->my1 = my1, b->my2 = my2;
        b->cx1 = cx1, b->cx2 = cx2, b->cy1 = cy1, b->cy2 = cy2;
        b->env = env, b->held = held;
        vc.pub_env[k] = vc_env_byte(held * 4.0f);   /* (x 4: a band's envelope of a loud voice is ~0.1 .. 0.25) */
    }
    vc_mix(out_l, out_r, n, far, comp);
}

/* ------------------------------------------------------------ the FFTs --- */
static FM1_FPU float vf_cos(uint32_t k) { return VCOS512[k & 511u]; }   /* cos(2 pi k / 512) */

static FM1_FPU float vf_hamming(uint32_t j, uint32_t nlog)   /* the window at j of N = 2^nlog (periodic) */
{
    return 0.54f - 0.46f * vf_cos(j << (9u - nlog));   /* (cos(2 pi j / N) = VCOS512[j x 512 / N]) */
}

/* an in-place radix-2 complex FFT of N = 2^nlog points (inv: the inverse, unscaled) */
static FM1_FPU __attribute__((noinline)) void vf_fft(float *re, float *im, uint32_t nlog, int inv)
{
    uint32_t n = 1u << nlog, i, j, len, half, k, st;
    for (i = 1, j = 0; i < n; i++) {             /* bit reversal */
        uint32_t bit = n >> 1;
        for (; j & bit; bit >>= 1)
            j ^= bit;
        j |= bit;
        if (i < j) {
            float t = re[i];
            re[i] = re[j], re[j] = t;
            t = im[i];
            im[i] = im[j], im[j] = t;
        }
    }
    for (len = 2, st = VF_NMAX / 2u; len <= n; len <<= 1, st >>= 1) {   /* st: the twiddle's step in the 512 table */
        half = len >> 1;
        for (k = 0; k < half; k++) {
            float wr = vf_cos(k * st), wi = vf_cos(k * st + 128u);   /* -sin(x) = cos(x + a quarter turn) */
            if (inv)
                wi = -wi;
            for (i = k; i < n; i += len) {
                uint32_t m = i + half;
                float tr = re[m] * wr - im[m] * wi, ti = re[m] * wi + im[m] * wr;
                re[m] = re[i] - tr, im[m] = im[i] - ti;
                re[i] += tr, im[i] += ti;
            }
        }
    }
}

/* one frame: the last N samples of the carrier and the modulator in vf_in_*, the result added into vf_out_* */
static FM1_FPU __attribute__((noinline)) void vf_frame(uint32_t nlog, float pole, float gain_l_even,
                                                       float gain_l_odd, int frozen, float up, float dn, int32_t sh)
{
    uint32_t n = 1u << nlog, h = n >> 1, hop = n / VF_OV, k, j, key = 1u + (nlog == 9u);
    float s;
    if (vc.vf_normed != key) {                   /* the window and the overlap-add's normalisation, once per size */
        float wsum = 0.0f;
        for (j = 0; j < n; j++)
            wsum += vf_wtab[j] = vf_hamming(j, nlog);
        for (j = 0; j < hop; j++) {
            float sw = 0.0f;
            uint32_t r;
            for (r = 0; r < VF_OV; r++)
                sw += vf_wtab[j + r * hop] * vf_wtab[j + r * hop];
            vf_norm[j] = 1.0f / ((float)n * (sw > 0.001f ? sw : 0.001f));
        }
        vc.vf_wsum = wsum;
        vc.vf_normed = (uint8_t)key;
    }
    for (j = 0; j < n; j++) {                    /* both into one complex signal: carrier real, modulator imaginary */
        float w = vf_wtab[j];
        vf_re[j] = vf_in_c[j] * w;
        vf_im[j] = vf_in_m[j] * w;
    }
    vf_fft(vf_re, vf_im, nlog, 0);
    s = VF_SCALE[nlog == 7u ? 0 : 1] * 2.0f / vc.vf_wsum;   /* a sine's magnitude ~A wsum / 2: the voice's level */
    if (!frozen && !vc.t_flat) {                 /* the voice's magnitudes, slewed (held while frozen) */
        float au = 1.0f - vc_exp(-(float)hop * up), ad = 1.0f - vc_exp(-(float)hop * dn);   /* a frame's worth */
        for (k = 0; k <= h; k++) {
            uint32_t nk = (n - k) & (n - 1u);
            float mr = 0.5f * (vf_im[k] + vf_im[nk]), mi = -0.5f * (vf_re[k] - vf_re[nk]);
            float m = vc_sqrt(mr * mr + mi * mi) * s, o = vf_mag[k];
            vf_mag[k] = o + (m > o ? au : ad) * (m - o);
        }
    }
    {   /* SMOOTH: across the bins, a one-pole each way (zero phase, its sum 1); pole 0: as they are */
        float a = 1.0f - pole, y = vf_mag[0];
        for (k = 0; k <= h; k++)
            vf_sm[k] = y = y + a * (vf_mag[k] - y);
        y = vf_sm[h];
        for (k = h + 1u; k-- > 0;)
            vf_sm[k] = y = y + a * (vf_sm[k] - y);
    }
    for (k = 0; k <= h; k++) {                   /* C = (Z[k] + Z*[N-k]) / 2 */
        uint32_t nk = (n - k) & (n - 1u);
        float zr = vf_re[k], zi = vf_im[k], yr = vf_re[nk], yi = vf_im[nk];
        float cr = 0.5f * (zr + yr), ci = 0.5f * (zi - yi);
        float m, gl, gr;
        {   /* SHIFT: the carrier's bin k takes the voice's bin k - sh (none past either end) */
            int32_t src = (int32_t)k - sh;
            m = vc.t_flat ? 1.0f : src >= 0 && src <= (int32_t)h ? vf_sm[src] * (1.0f + VF_DITHER * vc_noise()) : 0.0f;
        }
        cr *= m, ci *= m;
        gl = k & 1u ? gain_l_odd : gain_l_even;  /* the spread: bins alternate sides, as the bands do */
        gr = k & 1u ? gain_l_even : gain_l_odd;
        /* the two outputs' spectra packed into one: Q = L + jR (both Hermitian), Q[N-k] = L* + jR* */
        {
            float lr = cr * gl, li = ci * gl, rr = cr * gr, ri = ci * gr;
            vf_re[k] = lr - ri, vf_im[k] = li + rr;
            if (k && k != h)
                vf_re[n - k] = lr + ri, vf_im[n - k] = rr - li;
        }
    }
    vf_fft(vf_re, vf_im, nlog, 1);
    for (j = 0; j < n; j++) {                    /* the window again, overlap-add, normalised at this position */
        float g = vf_wtab[j] * vf_norm[j & (hop - 1u)];
        vf_out_l[j] += vf_re[j] * g;
        vf_out_r[j] += vf_im[j] * g;
    }
    /* the screen: bins 1 .. 64 (FFT128) or 1 .. 240 (FFT512), the shifted spectrum (what the carrier gets) */
    for (k = 1; k <= (nlog == 7u ? 64u : VPUB); k++) {
        int32_t src = (int32_t)k - sh;
        vc.pub_env[k - 1u] = vc_env_fast((src >= 0 && src <= (int32_t)h ? vf_sm[src] : 0.0f) * 4.0f);
    }
}

/* n frames through the FFT (128 or 512): gather, a frame every hop, play what the frames left */
static FM1_FPU __attribute__((noinline)) void vc_fft(const float *c, const float *mod, float *out_l, float *out_r,
                                                     uint32_t n, uint32_t nlog, float pole, float far, float comp,
                                                     int frozen, float up, float dn, int32_t sh)
{
    uint32_t N = 1u << nlog, hop = N / VF_OV, i, j;
    for (i = 0; i < n; i++) {
        uint32_t f = vc.vf_fill;
        vf_in_c[N - hop + f] = c[i];
        vf_in_m[N - hop + f] = mod[i];
        out_l[i] = vf_out_l[f];
        out_r[i] = vf_out_r[f];
        if (++vc.vf_fill == hop) {
            vc.vf_fill = 0;
            for (j = 0; j < N - hop; j++)        /* the output a hop on */
                vf_out_l[j] = vf_out_l[j + hop], vf_out_r[j] = vf_out_r[j + hop];
            for (; j < N; j++)
                vf_out_l[j] = vf_out_r[j] = 0.0f;
            vf_frame(nlog, pole, comp, far, frozen, up, dn, sh);
            for (j = 0; j < N - hop; j++)        /* the input a hop on */
                vf_in_c[j] = vf_in_c[j + hop], vf_in_m[j] = vf_in_m[j + hop];
        }
    }
    vc.pub_n = (uint8_t)(nlog == 7u ? 64u : VPUB);
}

/* ------------------------------------------------------------ FREEZE on the voice (RING RINGSINE COMB) --- */
/* The voice's last VH_LEN samples always kept; frozen, those are played over and over, the loop's last VH_X samples
 * crossfading into its first (no click at the seam). Unfrozen again: the live voice at once */
#define VH_LEN 2048u
#define VH_X 256u
static float vh_ring[VH_LEN] __attribute__((section(".pool")));
static float vh_seg[VH_LEN] __attribute__((section(".pool")));
static struct {
    uint32_t w, p;
    uint8_t on;
} vh;

static FM1_FPU __attribute__((noinline)) void vc_hold(float *m, uint32_t n, int frozen)
{
    uint32_t i;
    if (frozen && !vh.on) {                      /* the moment it freezes: the last VH_LEN samples, oldest first */
        for (i = 0; i < VH_LEN; i++)
            vh_seg[i] = vh_ring[(vh.w + i) & (VH_LEN - 1u)];
        vh.p = 0;
    }
    vh.on = (uint8_t)(frozen != 0);
    for (i = 0; i < n; i++) {
        if (!frozen) {
            vh_ring[vh.w] = m[i];
            vh.w = (vh.w + 1u) & (VH_LEN - 1u);
            continue;
        }
        if (vh.p >= VH_LEN - VH_X) {             /* the seam: the end fades into the start */
            float a = (float)(vh.p - (VH_LEN - VH_X)) * (1.0f / (float)VH_X);
            m[i] = vh_seg[vh.p] * (1.0f - a) + vh_seg[vh.p - (VH_LEN - VH_X)] * a;
        } else
            m[i] = vh_seg[vh.p];
        if (++vh.p == VH_LEN)
            vh.p = VH_X;                         /* (the first VH_X were just played in the fade) */
    }
}

/* ------------------------------------------------------------ the block --- */
/* n frames (n <= CTL): carrier and modulator in (float, about -1 .. 1), the vocoder's output out (left, right) */
static FM1_FPU __attribute__((noinline)) void vc_process(const float *car, const float *mod, float *out_l, float *out_r,
                                                         uint32_t n)
{
    float c[CTL], q, gain, noise, qt, far, comp, up = VC_UP, dn = VC_DOWN;
    int32_t sh = 0;
    int csil;
    uint32_t sp, algo = algo_now(), res;
    uint32_t i;
    int frozen = vc.freeze != 0;
    if (algo != vc.algo) {                       /* another algorithm: from silence (its states are not this one's) */
        vc_reset();
        vc.algo = (uint8_t)algo;
    }
    if (vc.t_q >= 0.0f) {                        /* (the tests: gen's values) */
        qt = vc.t_q;
        gain = vc.t_gain;
        noise = vc.t_noise;
        sp = (uint32_t)(vc.t_spread * 100.0f + 0.5f);
        res = (uint32_t)((qt - 15.0f) / 0.35f + 0.5f);
    } else {                                     /* the knobs, 0 .. 1 onto gen's ranges */
        uint32_t rr = prm[P_RES] > 100u ? 100u : prm[P_RES];   /* Q 3 .. 32.5 over 0 .. 0.5, 32.5 .. 50 over .. 1 */
        qt = rr <= 50u ? 3.0f + 0.59f * (float)rr : 15.0f + 0.35f * (float)rr;   /* (1.2: 15 .. 50 before) */
        gain = 1.0f + 0.49f * (float)prm[P_GAIN];
        noise = algo == VA_COMB ? 0.0f : 0.01f * (float)prm[P_NOISE];   /* (COMB: into the combs, synth.c) */
        sp = prm[P_SPREAD];
        res = prm[P_RES];
        sh = shift_now();
        if (prm[P_VATK] != VSLEW_DEF || prm[P_VREL] != VSLEW_DEF) {   /* (at the defaults: MOOG's constants) */
            uint32_t va = prm[P_VATK] > 100u ? 100u : prm[P_VATK], vr = prm[P_VREL] > 100u ? 100u : prm[P_VREL];
            up = VC_UP * 4.0f / VSLEW[va];       /* VC_UP is 2 ms (VSLEW 4 x 0.5 ms); VC_DOWN 20 ms (4 x 5 ms) */
            dn = VC_DOWN * 4.0f / VSLEW[vr];
        }
    }
    sp = sp > 100u ? 100u : sp;
    comp = VC_SPREAD_COMP[sp];
    far = (1.0f - 0.01f * (float)sp) * comp;     /* a band's gain on its far side; comp on its near side */
    if (!vc.started) {
        vc.q1 = vc.q2 = vc.q3 = qt;
        vc.started = 1;
    }
    /* the carrier stage, and Q smoothed per sample (its value at the block's end sets the coefficients) */
    for (i = 0; i < n; i++) {
        float g = car[i] * gain, a = vc_abs(g);
        vc.nenv += (a > vc.nenv ? VC_NUP : VC_NDOWN) * (a - vc.nenv);
        c[i] = g + vc.nenv * vc_noise() * noise;
        vc.q1 += VC_QSMOOTH * (qt - vc.q1);
        vc.q2 += VC_QSMOOTH * (vc.q1 - vc.q2);
        vc.q3 += VC_QSMOOTH * (vc.q2 - vc.q3);
        out_l[i] = out_r[i] = 0.0f;
    }
    if (vc.nenv < VC_TINY)
        vc.nenv = 0.0f;
    q = vc.q3 < 1.0f ? 1.0f : vc.q3;
    for (i = 0; i < n && c[i] == 0.0f; i++)       /* the carrier silent this block (no notes): the banks skip it */
        ;
    csil = i == n;
    if (algo >= VA_RING) {                       /* the newer ones: the carrier (synth.c's work) with the voice */
        float t = algo == VA_COMB ? VCOMB_TRIM : VRING_TRIM;
        for (i = 0; i < n; i++)
            out_l[i] = out_r[i] = (algo == VA_COMB ? c[i] : c[i] * mod[i]) * t;
        vc.pub_n = 0;
        return;
    }
    if (algo == VA_FFT128 || algo == VA_FFT512) {   /* RES is SMOOTH: 1500 Hz x res^3 wide, as a pole across the bins */
        uint32_t nlog = algo == VA_FFT128 ? 7u : 9u;
        float r = 0.01f * (float)(res > 100u ? 100u : res);
        float bins = 1500.0f * r * r * r * (float)(1u << nlog) * (1.0f / VC_FS);   /* the width in bins */
        vc_fft(c, mod, out_l, out_r, n, nlog, bins > 0.05f ? vc_exp(-1.0f / bins) : 0.0f, far, comp, frozen, up, dn,
               sh);
        return;
    }
    if (algo != VA_MOOG) {                       /* the trim (above) */
        float t = VTRIM[algo];
        far *= t;
        comp *= t;
    }
    if (sh)
        vc_bank_shift(&VBANK[algo], algo == VA_MOOG, c, mod, out_l, out_r, n, q, far, comp, frozen,
                      up, dn, sh, csil);
    else
        vc_bank(&VBANK[algo], algo == VA_MOOG, c, mod, out_l, out_r, n, q, far, comp, frozen, up,
                dn, csil);
    vc.pub_n = VBANK[algo].n;
}
