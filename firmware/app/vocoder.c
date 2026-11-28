/* SPDX-License-Identifier: GPL-3.0-only
 * Copyright (C) 2026 R. Luke DuBois */
/* The vocoder (docs/SPEC.md "v0.2"): R. Luke DuBois's gen~ design (the Max patch lukevocoder, its subpatchers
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
 * soft float). The main loop never computes a float: it sets the knob values (0 .. 100), the ISR maps them. */
#define VB 16                    /* bands */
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

typedef struct {
    float mx1, mx2, my1, my2;    /* the modulator's resonator */
    float cx1, cx2, cy1, cy2;    /* the carrier's resonator */
    float env, held;             /* the follower, and what the latch holds (= env unless frozen) */
    float dx1, dy1;              /* the DC block */
} vband_t;

static struct {
    vband_t b[VB];
    float q1, q2, q3;            /* Q through the three smoothing stages */
    float nenv;                  /* the noise's follower */
    uint32_t rng;
    uint8_t started;             /* the smoothing starts at the first Q (gen starts at 0: a ~100 ms sweep) */
    /* set by the main loop (ui.c), read per block */
    volatile uint8_t k_res, k_gain, k_noise, k_spread;   /* KNOB 1..4, 0 .. 100 */
    volatile uint8_t freeze;     /* REC: the envelopes held */
    /* or, for the tests: gen's own values (q >= 0 overrides the knobs) */
    float t_q, t_gain, t_noise, t_spread;
    volatile uint8_t pub_env[VB];   /* the held envelopes for the screen, 0 .. 255 (log scale, 60 dB) */
} vc = {.rng = 0x9E3779B9u, .t_q = -1.0f};

static FM1_FPU float vc_abs(float x) { return x < 0.0f ? -x : x; }

static FM1_FPU float vc_exp_small(float x)       /* e^x for -0.05 < x <= 0 (r = exp(-2 pi bw / sr), Q >= 15) */
{
    return 1.0f + x * (1.0f + x * (0.5f + x * (1.0f / 6.0f + x * (1.0f / 24.0f))));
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

/* n frames (n <= CTL): carrier and modulator in (float, about -1 .. 1), the vocoder's output out (left, right) */
static FM1_FPU __attribute__((noinline)) void vc_process(const float *car, const float *mod, float *out_l, float *out_r,
                                                         uint32_t n)
{
    float c[CTL], q, gain, noise, qt, far, comp;
    uint32_t sp;
    uint32_t i, k;
    int frozen = vc.freeze != 0;
    if (vc.t_q >= 0.0f) {                        /* (the tests: gen's values) */
        qt = vc.t_q;
        gain = vc.t_gain;
        noise = vc.t_noise;
        sp = (uint32_t)(vc.t_spread * 100.0f + 0.5f);
    } else {                                     /* the knobs, 0 .. 1 onto gen's ranges */
        qt = 15.0f + 0.35f * (float)vc.k_res;
        gain = 1.0f + 0.49f * (float)vc.k_gain;
        noise = 0.01f * (float)vc.k_noise;
        sp = vc.k_spread;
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
    for (k = 0; k < VB; k++) {
        vband_t *b = &vc.b[k];
        float r = vc_exp_small(-6.2831853f * VC_FC[k] / (q * VC_FS));
        float gl = k & 1u ? far : comp, gr = k & 1u ? comp : far;   /* k even: band 1, 3, .. (odd): left */
        float g1 = 1.0f - r, c1 = r * VC_2COS[k], c2 = -r * r;
        float mx1 = b->mx1, mx2 = b->mx2, my1 = b->my1, my2 = b->my2;
        float cx1 = b->cx1, cx2 = b->cx2, cy1 = b->cy1, cy2 = b->cy2;
        float env = b->env, held = b->held, dx1 = b->dx1, dy1 = b->dy1;
        for (i = 0; i < n; i++) {
            float x = mod[i], y, a, cy, p, d;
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
            env += (a > env ? VC_UP : VC_DOWN) * (a - env);
            if (!frozen)
                held = env;
            p = cy * held;
            d = p - dx1 + VC_DC * dy1;
            dx1 = p;
            dy1 = d;
            out_l[i] += d * gl;
            out_r[i] += d * gr;
        }
        if (vc_abs(my1) < VC_TINY && vc_abs(my2) < VC_TINY)
            my1 = my2 = 0.0f;
        if (vc_abs(cy1) < VC_TINY && vc_abs(cy2) < VC_TINY)
            cy1 = cy2 = 0.0f;
        if (env < VC_TINY)
            env = 0.0f;
        if (vc_abs(dy1) < VC_TINY)
            dy1 = 0.0f;
        b->mx1 = mx1, b->mx2 = mx2, b->my1 = my1, b->my2 = my2;
        b->cx1 = cx1, b->cx2 = cx2, b->cy1 = cy1, b->cy2 = cy2;
        b->env = env, b->held = held, b->dx1 = dx1, b->dy1 = dy1;
        vc.pub_env[k] = vc_env_byte(held * 4.0f);   /* (x 4: a band's envelope of a loud voice is ~0.1 .. 0.25) */
    }
}

static FM1_FPU __attribute__((noinline)) void vc_reset(void)   /* app_audio_stop: every state to silence */
{
    uint32_t k;
    for (k = 0; k < VB; k++) {
        vband_t *b = &vc.b[k];
        b->mx1 = b->mx2 = b->my1 = b->my2 = b->cx1 = b->cx2 = b->cy1 = b->cy2 = 0.0f;
        b->env = b->held = b->dx1 = b->dy1 = 0.0f;
    }
    vc.nenv = 0.0f;
}
