/* SPDX-License-Identifier: GPL-3.0-only
 * Copyright (C) 2026 R. Luke DuBois */
/* LPC, PSOLA and HARMONIZE (docs/SPEC.md "More algorithms", 1.3): the voice resynthesised, played by the keys (synth.c's
 * voices give the notes, their envelopes, velocity, vibrato and VCA; they sound nothing themselves: SRC_NONE). No note:
 * nothing. Included after synth.c; sound.c calls resyn_block in place of the vocoder for these two.
 *
 *   the voice      kept (RS_RING samples), and a copy at an eighth of the rate for the pitch tracker
 *   pitch          YIN (de Cheveigne and Kawahara), after the author's lukelpc (pitch.c): the cumulative mean
 *                  normalised difference over lags 60 .. 800 Hz on the eighth-rate copy, its first dip under 0.15
 *                  (else its minimum), parabolic; the dip's depth is the aperiodicity (UNVOICED's threshold)
 *   (the work)     spread over a frame's 16 blocks (resyn_step), never more than ~3k multiply-adds in one
 *   LPC            every RS_HOP samples: the last RS_N samples, pre-emphasised (0.9) and Hann-windowed, their
 *                  autocorrelation and Levinson-Durbin to ORDER reflection coefficients (the author's lukelpc,
 *                  lpcmath.c); between frames the coefficients are interpolated (reflection coefficients: the filter
 *                  stays stable), turned into the all-pole's each block. The source: a band-limited impulse train
 *                  (the derivative of a PolyBLEP sawtooth, synth.c's sy_blep) at the tracked pitch x the note's
 *                  ratio from C4 (60) x the vibrato, gliding (GLIDE) to it, when voiced (the aperiodicity under
 *                  UNVOICED's threshold); white noise when not; its level the residual's. De-emphasised. Monophonic:
 *                  the newest note. After the LPC-Toolkit (Mark Cartwright, CCRMA 2007: mbc.lpc~, mbc.blit~,
 *                  mbc.allpole~, mbc.pitch~; GPL-2.0-or-later by its author's leave): its design, not its code.
 *                  FREEZE holds the filter, its level and the pitch (the keys still play it)
 *   PSOLA          the voice's pitch marks (a period apart, each at the largest |x| within a quarter period of
 *                  its due place); each note plays grains (Hann, GRAIN periods long, centred on the newest mark) a
 *                  target period apart: the tracked pitch x the note's ratio from C4, pulled to the nearest semitone
 *                  (A 440) by GRID (0: none, 1: fully). Unvoiced: a 10 ms period, no grid. Up to RH_G grains a note;
 *                  their overlap normalised. FREEZE holds the mark: the same grain, over and over
 *   HARMONIZE      no pitch estimate: the author's gen~ Harmonizer (sources/fxbank, Harmonizer.cpp), polyphonic. The
 *                  voice into one delay line; each note reads it with two taps half a cycle apart, swept by a phasor
 *                  at (1 - ratio) / WINDOW (ratio: the note's from C4, x vibrato) across WINDOW on top of DELAY, each
 *                  under clamp(1.1 sin(pi phase) - 0.1, 0, 1) and its DC block: transposition by resampling. A note
 *                  starts its phasor at 0 (C4, unison: one tap, the voice as it is, as the patch's reset). FEEDBACK
 *                  sends the notes' sum back into the line. FREEZE stops the line: the taps sweep what it holds */

#define RS_RING 4096u            /* the voice kept (93 ms) */
#define RS_N 512u                /* LPC: the analysis frame (11.6 ms) */
#define RS_HOP 512u              /* a frame every 11.6 ms: 16 blocks, the analysis spread over them (resyn_step) */
#define RS_DEC 8u                /* the pitch tracker's rate: FS / 8 */
#define RS_DRING 256u
#define RS_TMIN 6u               /* (5512 / 800 Hz) */
#define RS_TMAX 92u              /* (5512 / 60 Hz) */
#define RS_LAG_STEPS 6u          /* the autocorrelation over blocks 1 .. 6, Levinson-Durbin in 7, YIN over 8 .. 15 */
#define RS_YIN_STEPS 8u
#define RS_PMAX 32u              /* ORDER's maximum */
#define RS_PRE 0.9f              /* pre-emphasis (and its undoing) */
#define RS_TRIM_LPC 0.0661f      /* the levels: MOOG's through the whole chain, the FM-1's own synth at its defaults as the
                                  * carrier, the simulated voice, a C4 held, GAIN 0.5 (tests/app_test.c). 1.3 matched a
                                  * test carrier, far quieter than the synth, and sat 6 .. 9 dB under (the author: "too
                                  * quiet"); 1.6 levels all fourteen on sung vowels (tests/app_test.c levels()) */
#define RS_TRIM_HARM 0.0842f     /* (PSOLA) */
#define RH_G 4u                  /* PSOLA: grains a note at once */
#define HZ_LEN 16384u            /* HARMONIZE: the line (371 ms: WINDOW 200 + DELAY 150 ms) */
#define RS_TRIM_HZ 0.0504f       /* HARMONIZE's level against MOOG's (RS_TRIM_LPC) */
#define RH_DEF_P 441.0f          /* PSOLA: unvoiced, a 10 ms period */

static float rs_in[RS_RING] __attribute__((section(".pool")));
static float rs_dec[RS_DRING] __attribute__((section(".pool")));
static float rs_frame[RS_N] __attribute__((section(".pool")));
static float rs_dsnap[2u * RS_TMAX] __attribute__((section(".pool")));   /* YIN's samples, taken at the frame */
static float rs_cm[RS_TMAX + 2u] __attribute__((section(".pool")));      /* its normalised difference */
static float hz_line[HZ_LEN] __attribute__((section(".pool")));          /* HARMONIZE's delay line (64 KB) */

typedef struct {
    float pos;                   /* the grain's next read position (absolute sample index) */
    float t, step;               /* its window's phase (0 .. 512: VCOS512's index) and its step a sample */
    uint8_t on;
} rh_grain_t;

static struct {
    uint32_t w;                  /* the voice's samples kept (wraps) */
    uint32_t since;              /* samples since the last frame */
    uint32_t dw, dn;             /* the quarter-rate copy: samples written, the current one's count */
    float dacc, lp1, lp2;        /* its low-pass and sum */
    uint8_t step;                /* the analysis' block within the frame (0 .. 15; 16: done until the next) */
    float R[RS_PMAX + 1u];       /* the autocorrelation as it is computed */
    float run, wsum;             /* YIN's running sum; the window's energy */
    uint8_t quiet;               /* the frame too quiet to track */
    float f0, ap;                /* the tracked pitch (Hz, 0: none) and its aperiodicity */
    uint8_t voiced;
    /* LPC */
    float k_old[RS_PMAX + 1u], k_new[RS_PMAX + 1u], g_old, g_new;
    uint32_t hop_pos;            /* samples into the interpolation from k_old to k_new */
    float a[RS_PMAX + 1u], y[RS_PMAX];   /* the all-pole's coefficients and its past outputs (a ring) */
    uint32_t yi;
    float de, pre;               /* the de-emphasis' state; the pre-emphasis' last input */
    float ph, saw1, logf, vmix;  /* the impulse train: its phase, its last saw; the pitch (log2 Hz); voiced 0 .. 1 */
    uint8_t order;
    /* PSOLA */
    uint32_t mark;               /* the newest pitch mark (absolute) */
    rh_grain_t g[NV][RH_G];
    float next[NV];              /* samples until each note's next grain */
    /* HARMONIZE */
    uint32_t hz_w;               /* the line's samples written */
    float hz_ph[NV];             /* each note's phasor, 0 .. 1 */
    float hz_dx[NV][2], hz_dy[NV][2];   /* each tap's DC block */
    float hz_fb;                 /* the last output (FEEDBACK's) */
    uint32_t rng;
} rs = {.rng = 0x1234567u, .logf = 7.78f};

static FM1_FPU float rs_log2(float x)            /* log2 for x > 0: the exponent, and a polynomial in the mantissa
                                                  * (1 .. 2; within ~1e-6: pitches to a hundredth of a cent) */
{
    union { float f; uint32_t u; } v = {x};
    int32_t e = (int32_t)(v.u >> 23) - 127;
    float t;
    v.u = (v.u & 0x7FFFFFu) | 0x3F800000u;       /* the mantissa, 1 .. 2 */
    t = v.f - 1.0f;
    return (float)e + t * (1.4425449f + t * (-0.7181452f + t * (0.4575485f + t * (-0.2779042f + t * (0.1217970f -
                                                                                                   t * 0.0258411f)))));
}

static FM1_FPU float rs_noise(void)
{
    rs.rng = rs.rng * 1664525u + 1013904223u;
    return (float)(int32_t)rs.rng * (1.0f / 2147483648.0f);
}

static FM1_FPU __attribute__((noinline)) void resyn_reset(void)   /* an algorithm change, app_audio_stop */
{
    uint32_t i, k;
    for (i = 0; i < RS_RING; i++)
        rs_in[i] = 0.0f;
    for (i = 0; i < RS_DRING; i++)
        rs_dec[i] = 0.0f;
    for (i = 0; i <= RS_PMAX; i++)
        rs.k_old[i] = rs.k_new[i] = rs.a[i] = 0.0f;
    for (i = 0; i < RS_PMAX; i++)
        rs.y[i] = 0.0f;
    for (i = 0; i < NV; i++) {
        rs.next[i] = 0.0f;
        for (k = 0; k < RH_G; k++)
            rs.g[i][k].on = 0;
    }
    rs.g_old = rs.g_new = rs.de = rs.pre = rs.vmix = 0.0f;
    for (i = 0; i < HZ_LEN; i++)
        hz_line[i] = 0.0f;
    for (i = 0; i < NV; i++)
        rs.hz_ph[i] = 0.0f, rs.hz_dx[i][0] = rs.hz_dx[i][1] = rs.hz_dy[i][0] = rs.hz_dy[i][1] = 0.0f;
    rs.hz_fb = 0.0f;
    rs.f0 = 0.0f, rs.voiced = 0, rs.step = 16, rs.since = 0;
}

/* the voice in: kept, and its eighth-rate copy (two one-poles at ~1.2 kHz, then every 8th) */
static FM1_FPU void rs_input(const float *m, uint32_t n)
{
    uint32_t i;
    for (i = 0; i < n; i++) {
        rs_in[rs.w & (RS_RING - 1u)] = m[i];
        rs.w++;
        rs.lp1 += 0.16f * (m[i] - rs.lp1);
        rs.lp2 += 0.16f * (rs.lp1 - rs.lp2);
        if (++rs.dn == RS_DEC) {
            rs.dn = 0;
            rs_dec[rs.dw & (RS_DRING - 1u)] = rs.lp2;
            rs.dw++;
        }
    }
    rs.since += n;
}

/* The analysis, one step a block, so no block carries it all (1.3's first build did it in two blocks, ~34k
 * multiply-adds each: the audio missed its deadline on the unit, dropped buffers and silence). At most ~3k a block:
 *   step 0      the frame: the newest RS_N samples pre-emphasised and Hann-windowed; YIN's samples taken
 *   1 .. 6      the autocorrelation, a sixth of the lags each (LPC only)
 *   7           Levinson-Durbin (the author's lpcmath.c) to ORDER reflection coefficients and the residual's level
 *   8 .. 15     YIN (the author's pitch.c): an eighth of the lags each; at 15, the dip, the pitch, the voicing */
static FM1_FPU __attribute__((noinline)) void resyn_step(uint32_t p, int lpc, float thr, int frozen)
{
    uint32_t st = rs.step, i, j;
    if (st >= 16u)
        return;
    rs.step++;
    if (st == 0u) {
        uint32_t start = rs.w - RS_N, dbase = rs.dw - 2u * RS_TMAX;
        float prev = rs_in[(start - 1u) & (RS_RING - 1u)], e = 0.0f;
        rs.wsum = 0.0f;
        if (lpc)
            for (i = 0; i < RS_N; i++) {         /* pre-emphasised, Hann (VCOS512: the 512-point frame's own) */
                float x = rs_in[(start + i) & (RS_RING - 1u)], w = 0.5f - 0.5f * VCOS512[i];
                rs_frame[i] = (x - RS_PRE * prev) * w;
                prev = x;
                rs.wsum += w * w;
            }
        for (i = 0; i < 2u * RS_TMAX; i++) {
            rs_dsnap[i] = rs_dec[(dbase + i) & (RS_DRING - 1u)];
            if (i < RS_TMAX)
                e += rs_dsnap[i] * rs_dsnap[i];
        }
        rs.quiet = e < 1e-6f * (float)RS_TMAX;
        rs.run = 0.0f;
        rs_cm[0] = 1.0f;
        if (!lpc)
            rs.step = 8;                         /* (PSOLA: the pitch only) */
        return;
    }
    if (st <= RS_LAG_STEPS) {                    /* the autocorrelation, lags [a, b) */
        uint32_t per = (p + RS_LAG_STEPS) / RS_LAG_STEPS, a = (st - 1u) * per, b = a + per;
        b = b > p + 1u ? p + 1u : b;
        for (j = a; j < b; j++) {
            float sum = 0.0f;
            for (i = 0; i + j < RS_N; i++)
                sum += rs_frame[i] * rs_frame[i + j];
            rs.R[j] = sum;
        }
        return;
    }
    if (st == 7u) {                              /* Levinson-Durbin */
        float a[RS_PMAX + 1u], tmp[RS_PMAX + 1u], E, t = (float)(rs.hop_pos < RS_HOP ? rs.hop_pos : RS_HOP) *
                                                         (1.0f / (float)RS_HOP);
        if (frozen)
            return;
        for (i = 0; i <= RS_PMAX; i++)           /* the interpolation goes on from where it is */
            rs.k_old[i] = rs.k_old[i] + (rs.k_new[i] - rs.k_old[i]) * t;
        rs.g_old = rs.g_old + (rs.g_new - rs.g_old) * t;
        rs.hop_pos = 0;
        rs.R[0] *= 1.0001f;                      /* (a little white noise: well conditioned) */
        E = rs.R[0];
        for (i = 0; i <= RS_PMAX; i++)
            a[i] = 0.0f, rs.k_new[i] = 0.0f;
        if (E < 1e-9f) {
            rs.g_new = 0.0f;
            return;
        }
        for (i = 1; i <= p; i++) {
            float acc = rs.R[i], ki;
            for (j = 1; j < i; j++)
                acc -= a[j] * rs.R[i - j];
            ki = acc / E;
            ki = ki > 0.9999f ? 0.9999f : ki < -0.9999f ? -0.9999f : ki;
            for (j = 1; j < i; j++)
                tmp[j] = a[j] - ki * a[i - j];
            for (j = 1; j < i; j++)
                a[j] = tmp[j];
            a[i] = ki;
            rs.k_new[i] = ki;
            E *= 1.0f - ki * ki;
        }
        rs.g_new = vc_sqrt(E / (rs.wsum > 1e-6f ? rs.wsum : 1e-6f));   /* the residual's level a sample */
        return;
    }
    {                                            /* YIN, lags [a, b) */
        uint32_t per = (RS_TMAX + RS_YIN_STEPS - 1u) / RS_YIN_STEPS, a = 1u + (st - 8u) * per, b = a + per, tau, best = 0;
        float best_v = 1e30f;
        b = b > RS_TMAX + 1u ? RS_TMAX + 1u : b;
        for (tau = a; tau < b; tau++) {
            float sum = 0.0f;
            for (j = 0; j < RS_TMAX; j++) {
                float d = rs_dsnap[j] - rs_dsnap[j + tau];
                sum += d * d;
            }
            rs.run += sum;
            rs_cm[tau] = rs.run > 0.0f ? sum * (float)tau / rs.run : 1.0f;
        }
        if (st != 15u || frozen)
            return;
        if (rs.quiet) {                          /* too quiet: nothing to track */
            rs.f0 = 0.0f, rs.ap = 1.0f, rs.voiced = 0;
            return;
        }
        for (tau = RS_TMIN; tau < RS_TMAX; tau++)   /* the first dip under 0.15, to its bottom; else the minimum */
            if (rs_cm[tau] < 0.15f) {
                while (tau + 1u < RS_TMAX && rs_cm[tau + 1u] < rs_cm[tau])
                    tau++;
                best = tau;
                break;
            }
        if (!best)
            for (tau = RS_TMIN; tau < RS_TMAX; tau++)
                if (rs_cm[tau] < best_v)
                    best_v = rs_cm[tau], best = tau;
        {
            float t = (float)best, s0 = rs_cm[best - 1u], s1 = rs_cm[best], s2 = rs_cm[best + 1u];
            float den = s0 - 2.0f * s1 + s2;
            if (den > 1e-9f || den < -1e-9f) {
                float off = 0.5f * (s0 - s2) / den;
                if (off > -1.0f && off < 1.0f)
                    t += off;
            }
            rs.ap = s1;
            rs.f0 = (FS / (float)RS_DEC) / t;
            rs.voiced = s1 < thr;
        }
    }
}

/* the newest sounding note (LPC's monophonic voice): its index, or NV */
static uint32_t rs_newest(void)
{
    uint32_t i, best = NV;
    for (i = 0; i < NV; i++)
        if (syn.v[i].stage != VS_IDLE && (best == NV || syn.v[i].age > syn.v[best].age))
            best = i;
    return best;
}

/* LPC's block: the coefficients where the interpolation is, the source, the all-pole, the note's envelope */
static FM1_FPU void rs_lpc_block(float *out, uint32_t n, uint32_t p, float glide, float outg)
{
    float k[RS_PMAX + 1u], tmp[RS_PMAX + 1u], f, dt, rdt, g, env, gl;
    uint32_t i, j, v = rs_newest();
    float t = (float)(rs.hop_pos < RS_HOP ? rs.hop_pos : RS_HOP) * (1.0f / RS_HOP);
    for (i = 1; i <= p; i++) {                   /* the step-up: reflection coefficients to the all-pole's */
        float ki = rs.k_old[i] + (rs.k_new[i] - rs.k_old[i]) * t;
        k[i] = ki;
        for (j = 1; j < i; j++)
            tmp[j] = rs.a[j] - ki * rs.a[i - j];
        for (j = 1; j < i; j++)
            rs.a[j] = tmp[j];
        rs.a[i] = ki;
    }
    for (i = p + 1u; i <= RS_PMAX; i++)
        rs.a[i] = 0.0f;
    g = rs.g_old + (rs.g_new - rs.g_old) * t;
    rs.hop_pos += n;
    if (v < NV) {                                /* the pitch: the voice's x the note's ratio from C4 x the vibrato */
        float f_in = rs.f0 > 0.0f ? rs.f0 : 130.81f;
        float target = rs_log2(f_in) + ((float)syn.v[v].note - 60.0f) * (1.0f / 12.0f) + rs_log2(syn.vib_now);
        rs.logf += glide * (target - rs.logf);
    }
    f = sy_exp2(rs.logf);
    dt = f * (1.0f / FS);
    dt = dt > 0.45f ? 0.45f : dt < 1e-4f ? 1e-4f : dt;
    rdt = 1.0f / dt;
    rs.vmix += 0.25f * ((rs.voiced ? 1.0f : 0.0f) - rs.vmix);
    gl = g * vc_sqrt(rdt);                       /* an impulse a period: power dt; to the residual's level */
    env = v < NV ? syn.v[v].env * 0.01f * (float)syn.v[v].vel * syn.vca_now * outg : 0.0f;
    for (i = 0; i < n; i++) {
        float saw, imp, e, y = 0.0f;
        rs.ph += dt;
        if (rs.ph >= 1.0f)
            rs.ph -= 1.0f;
        saw = 2.0f * rs.ph - 1.0f - sy_blep(rs.ph, dt, rdt);   /* a PolyBLEP sawtooth; its fall, band-limited */
        imp = 0.5f * (2.0f * dt - (saw - rs.saw1)) - dt;   /* its derivative's spike: the impulse train, mean 0 */
        rs.saw1 = saw;
        e = rs.vmix * gl * imp + (1.0f - rs.vmix) * g * 1.732f * rs_noise();   /* (uniform noise: x sqrt 3, power 1) */
        for (j = 1; j <= p; j++)                 /* the all-pole: y = e + sum a_j y[n - j] */
            y += rs.a[j] * rs.y[(rs.yi - j) & (RS_PMAX - 1u)];
        y += e;
        rs.y[rs.yi & (RS_PMAX - 1u)] = y;
        rs.yi++;
        rs.de = y + RS_PRE * rs.de;              /* the pre-emphasis undone */
        out[i] = rs.de * env * RS_TRIM_LPC;
    }
    vc.pub_n = (uint8_t)p;                       /* the bars: the reflection coefficients' sizes */
    for (i = 1; i <= p; i++)
        vc.pub_env[i - 1u] = (uint8_t)(255.0f * (k[i] < 0.0f ? -k[i] : k[i]));
}

/* PSOLA: the voice's pitch marks up to where a grain still has all of its samples */
static FM1_FPU void rs_marks(float period, int frozen)
{
    uint32_t P = (uint32_t)period, half = P / 4u, lim = rs.w - P * 3u, i;
    if (frozen)
        return;
    if (rs.w - rs.mark > RS_RING / 2u)           /* (lost track: start near the newest) */
        rs.mark = lim;
    while ((int32_t)(rs.mark + P - lim) <= 0) {  /* the next a period on, at the largest |x| near it */
        uint32_t c = rs.mark + P, best = c;
        float bv = -1.0f;
        for (i = c - half; i <= c + half; i++) {
            float x = rs_in[i & (RS_RING - 1u)];
            x = x < 0.0f ? -x : x;
            if (x > bv)
                bv = x, best = i;
        }
        rs.mark = best;
    }
}

static FM1_FPU void rs_harm_block(float *out, uint32_t n, float grid, float grain, float outg, int frozen)
{
    float period = rs.voiced && rs.f0 > 0.0f ? FS / rs.f0 : RH_DEF_P;
    uint32_t vi, i, k;
    rs_marks(period, frozen);
    for (i = 0; i < n; i++)
        out[i] = 0.0f;
    for (vi = 0; vi < NV; vi++) {
        voice_t *v = &syn.v[vi];
        float ratio, tp, len, norm, env;
        if (v->stage == VS_IDLE) {               /* (its grains end with it) */
            for (k = 0; k < RH_G; k++)
                rs.g[vi][k].on = 0;
            rs.next[vi] = 0.0f;
            continue;
        }
        ratio = sy_exp2(((float)v->note - 60.0f) * (1.0f / 12.0f)) * syn.vib_now;   /* from C4 */
        if (grid > 0.0f && rs.voiced && rs.f0 > 0.0f) {   /* the grid: towards the nearest semitone of A 440 */
            float st = 12.0f * rs_log2(rs.f0 * ratio * (1.0f / 440.0f)), sn = (float)(int32_t)(st + (st < 0.0f ? -0.5f : 0.5f));
            ratio *= sy_exp2(grid * (sn - st) * (1.0f / 12.0f));
        }
        tp = period / ratio;                     /* the grains' spacing */
        tp = tp < 16.0f ? 16.0f : tp;
        len = grain * period;                    /* their length */
        len = len > (float)(RS_RING / 2u) ? (float)(RS_RING / 2u) : len < 32.0f ? 32.0f : len;
        norm = 2.0f * tp / len;                  /* (Hann grains len long, tp apart, sum to len / 2 tp) */
        norm = norm > 1.0f ? 1.0f : norm;
        env = v->env * 0.01f * (float)v->vel * syn.vca_now * outg * norm * RS_TRIM_HARM;
        for (i = 0; i < n; i++) {
            float s = 0.0f;
            rs.next[vi] -= 1.0f;
            if (rs.next[vi] <= 0.0f) {           /* a new grain, centred on the newest mark */
                uint32_t slot = 0;               /* a free one, else the oldest (the furthest along) */
                for (k = 0; k < RH_G && rs.g[vi][k].on; k++)
                    if (rs.g[vi][k].t > rs.g[vi][slot].t)
                        slot = k;
                if (k < RH_G)
                    slot = k;
                rs.g[vi][slot].on = 1;
                rs.g[vi][slot].pos = (float)rs.mark - 0.5f * len;
                rs.g[vi][slot].t = 0.0f;
                rs.g[vi][slot].step = 512.0f / len;
                rs.next[vi] += tp;
            }
            for (k = 0; k < RH_G; k++) {
                rh_grain_t *gr = &rs.g[vi][k];
                uint32_t pi, ti;
                if (!gr->on)
                    continue;
                pi = (uint32_t)(int32_t)gr->pos;
                ti = (uint32_t)gr->t;
                s += rs_in[pi & (RS_RING - 1u)] * (0.5f - 0.5f * VCOS512[ti & 511u]);
                gr->pos += 1.0f;
                gr->t += gr->step;
                if (gr->t >= 512.0f)
                    gr->on = 0;
            }
            out[i] += s * env;
        }
    }
    vc.pub_n = 0;
}

/* HARMONIZE: the line, then each note's two taps (the gen~ patch's, a voice each) */
static FM1_FPU SY_HOT float hz_win(float ph)      /* clamp(1.1 sin(pi ph) - 0.1, 0, 1), sin from the cosine table */
{
    float w = 1.1f * VCOS512[((int32_t)(ph * 256.0f) - 128) & 511] - 0.1f;
    return w < 0.0f ? 0.0f : w > 1.0f ? 1.0f : w;
}

static FM1_FPU SY_HOT float hz_read(float d)     /* the line d samples back (linear) */
{
    float rp = (float)rs.hz_w - d, fr;
    uint32_t r0;
    rp = rp < 0.0f ? 0.0f : rp;
    r0 = (uint32_t)rp;
    fr = rp - (float)r0;
    return hz_line[r0 & (HZ_LEN - 1u)] + fr * (hz_line[(r0 + 1u) & (HZ_LEN - 1u)] - hz_line[r0 & (HZ_LEN - 1u)]);
}

static FM1_FPU void rs_hz_block(const float *mod, float *out, uint32_t n, float outg, int frozen)
{
    float win = (float)prm[P_ZWIN] * (0.001f * FS), dly = (float)prm[P_ZDELAY] * (0.001f * FS) + 2.0f;
    float fb = 0.01f * (float)(prm[P_ZFB] > 95u ? 95u : prm[P_ZFB]), inc[NV], env[NV];
    uint32_t i, vi;
    float fbn = outg > 0.0f ? fb / (RS_TRIM_HZ * outg) : 0.0f;   /* (a divide a block) */
    win = win < 64.0f ? 64.0f : win;
    for (vi = 0; vi < NV; vi++) {                /* each note's sweep and level this block */
        voice_t *v = &syn.v[vi];
        if (v->stage == VS_IDLE) {
            rs.hz_ph[vi] = 0.0f;                 /* (the next note from 0: unison one tap) */
            rs.hz_dx[vi][0] = rs.hz_dx[vi][1] = rs.hz_dy[vi][0] = rs.hz_dy[vi][1] = 0.0f;
            env[vi] = 0.0f;
            continue;
        }
        inc[vi] = (1.0f - sy_exp2(((float)v->note - 60.0f) * (1.0f / 12.0f)) * syn.vib_now) / win;
        env[vi] = v->env * 0.01f * (float)v->vel * syn.vca_now * outg * RS_TRIM_HZ;
    }
    for (i = 0; i < n; i++) {
        float y = 0.0f;
        if (!frozen) {                           /* the voice (and FEEDBACK) into the line */
            hz_line[rs.hz_w & (HZ_LEN - 1u)] = mod[i] + rs.hz_fb;
            rs.hz_w++;
        }
        for (vi = 0; vi < NV; vi++) {
            float p1, p2, t1, t2, d;
            if (env[vi] == 0.0f)
                continue;
            p1 = rs.hz_ph[vi] + inc[vi];
            p1 -= (float)(int32_t)p1;
            if (p1 < 0.0f)
                p1 += 1.0f;
            rs.hz_ph[vi] = p1;
            p2 = p1 + 0.5f;
            p2 -= p2 >= 1.0f ? 1.0f : 0.0f;
            t1 = hz_read(p1 * win + dly) * hz_win(p1);
            t2 = hz_read(p2 * win + dly) * hz_win(p2);
            d = t1 - rs.hz_dx[vi][0] + 0.9997f * rs.hz_dy[vi][0];   /* (gen's dcblock, each tap) */
            rs.hz_dx[vi][0] = t1, rs.hz_dy[vi][0] = d;
            y += d * env[vi];
            d = t2 - rs.hz_dx[vi][1] + 0.9997f * rs.hz_dy[vi][1];
            rs.hz_dx[vi][1] = t2, rs.hz_dy[vi][1] = d;
            y += d * env[vi];
        }
        rs.hz_fb = y * fbn;                      /* (FEEDBACK at the taps' own level: GAIN and the trim taken out) */
        out[i] = y;
    }
    vc.pub_n = 0;
}

/* the screen for the ones with no bands or bins (RING, RINGSINE, COMB, PSOLA, HARMONIZE; the author: "88 bars ...
 * representing the MIDI range of the notes sounding on the keyboard ... velocity / voice amplitude could map to
 * height"): A0 .. C8, each voice's envelope x velocity / 127 x the LFO's VCA, the loudest on a note */
static FM1_FPU __attribute__((noinline)) void vc_pub_keys(void)
{
    uint8_t h[88];
    uint32_t k, vi;
    for (k = 0; k < 88u; k++)
        h[k] = 0;
    for (vi = 0; vi < NV; vi++) {
        const voice_t *v = &syn.v[vi];
        float a;
        uint32_t q;
        if (v->stage == VS_IDLE || v->note < 21u || v->note > 108u)
            continue;
        a = v->env * (float)v->vel * (1.0f / 127.0f) * syn.vca_now;
        q = a >= 1.0f ? 255u : a <= 0.0f ? 0u : (uint32_t)(a * 255.0f);
        if (q > h[v->note - 21u])
            h[v->note - 21u] = (uint8_t)q;
    }
    for (k = 0; k < 88u; k++)
        vc.pub_env[k] = h[k];
    vc.pub_n = 88;
}

/* sound.c, for LPC, PSOLA, HARMONIZE: the voice in, n frames out (mono) */
static FM1_FPU __attribute__((noinline)) void resyn_block(const float *mod, float *out_l, float *out_r, uint32_t n)
{
    static uint8_t last = 0xFF;
    uint32_t i, a = algo_now(), p = prm[P_LORD] < 4u ? 4u : prm[P_LORD] > RS_PMAX ? RS_PMAX : prm[P_LORD];
    int frozen = vc.freeze != 0;
    float outg = 0.04f * (float)prm[P_GAIN];     /* GAIN, squared: x1 at 0.25, x4 (+12 dB) at 0.5, x16 at 1 (the author:
                                                  * these three "notably quieter than the other algorithms") */
    outg *= outg;
    if (a != last) {
        resyn_reset();
        last = (uint8_t)a;
    }
    if (a == AL_HARMONIZE) {                     /* (no analysis: resampling alone) */
        rs_hz_block(mod, out_l, n, outg, frozen);
        for (i = 0; i < n; i++)
            out_r[i] = out_l[i];
        return;
    }
    rs_input(mod, n);
    if (rs.since >= RS_HOP) {                    /* a frame's worth: the analysis starts over (resyn_step) */
        rs.since -= RS_HOP;
        rs.step = 0;
    }
    resyn_step(p, a == AL_LPC, 0.05f + 0.006f * (float)(prm[P_LUNV] > 100u ? 100u : prm[P_LUNV]), frozen);
    if (a == AL_LPC) {
        float gs = 0.005f * (float)prm[P_LGLIDE];   /* GLIDE: 0 .. 500 ms, a one-pole on the pitch a block */
        rs_lpc_block(out_l, n, p, gs > 0.0f ? 1.0f - vc_exp(-(float)CTL / (gs * FS)) : 1.0f, outg);
    } else
        rs_harm_block(out_l, n, 0.01f * (float)prm[P_HGRID], 1.0f + 0.03f * (float)prm[P_HGRAIN], outg, frozen);
    for (i = 0; i < n; i++)
        out_r[i] = out_l[i];
}
