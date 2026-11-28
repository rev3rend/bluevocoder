/* SPDX-License-Identifier: GPL-3.0-only
 * Copyright (C) 2026 R. Luke DuBois */
/* Host test of the vocoder (firmware/app/vocoder.c) against the author's gen~ design: the export Max makes of it
 * (Vocoder.cpp, outside this repository), run on the same signals (tests/vocoder_sig.h) by tools/vocoder_ref.cpp,
 * gave tests/vocoder_ref.h; the FM-1's float code (Q from res smoothed, coefficients per 32-frame block) must give
 * the same output within -60 dB of error (it measures ~-80), case by case (two settings of res and gain, one with the freeze going on
 * midway). And what the comparison cannot see: the freeze holds the envelopes, a silent carrier gives exact silence,
 * a silent modulator lets the output die away, the noise follows the carrier, no state blows up at Q 50.
 *   cc -O1 -Ibuild/gen -Ifirmware/src -Ifirmware/app -Itests -o build/host/vocoder_test tests/vocoder_test.c -lm */
#include "host_platform.h"
#include "vocoder_sig.h"
#include "vocoder_ref.h"

static int failed;
static void check(const char *what, int ok)
{
    printf("%-70s %s\n", what, ok ? "ok" : "FAIL");
    failed += !ok;
}

static float car[VSIG_N], mod[VSIG_N], out[VSIG_N], outr[VSIG_N], keep_l[VSIG_N], keep_r[VSIG_N], mono0[VSIG_N];
static float half_l[VSIG_N], half_r[VSIG_N];

static void fresh(double q, double gain, double noise)
{
    memset(&vc, 0, sizeof vc);
    vc.rng = 0x9E3779B9u;
    vc.t_q = (float)q;
    vc.t_gain = (float)gain;
    vc.t_noise = (float)noise;
}

static void run(int freeze_at, uint32_t from, uint32_t to)
{
    uint32_t i;
    for (i = from; i < to; i += CTL) {
        if (freeze_at >= 0 && (int)i >= freeze_at)
            vc.freeze = 1;
        vc_process(car + i, mod + i, out + i, outr + i, CTL);
    }
}

static double rms(const float *a, uint32_t n)
{
    double s = 0;
    uint32_t i;
    for (i = 0; i < n; i++)
        s += (double)a[i] * a[i];
    return sqrt(s / n);
}

int main(void)
{
    static const struct { const char *name; double res, gain, noise; int freeze_at; } CASES[VSIG_NCASES] = VSIG_CASES;
    static const float *const REF[VSIG_NCASES] = {VREF_A, VREF_B, VREF_C};
    uint32_t i, c;
    char what[128];
    for (i = 0; i < VSIG_N; i++) {
        car[i] = (float)vsig_carrier((int)i);
        mod[i] = (float)vsig_modulator((int)i);
    }
    for (c = 0; c < VSIG_NCASES; c++) {
        double e = 0, r = 0, db;
        fresh(CASES[c].res, CASES[c].gain, CASES[c].noise);
        run(CASES[c].freeze_at, 0, VSIG_N);
        for (i = VSIG_SKIP; i < VSIG_N; i++) {
            double d = (double)out[i] - REF[c][i - VSIG_SKIP];
            e += d * d;
            r += (double)REF[c][i - VSIG_SKIP] * REF[c][i - VSIG_SKIP];
        }
        db = 10.0 * log10(e / (r > 0 ? r : 1e-30) + 1e-30);
        snprintf(what, sizeof what, "case %s (Q %.0f, gain %.0f%s): the gen~ export's output, error %.1f dB",
                 CASES[c].name, CASES[c].res, CASES[c].gain, CASES[c].freeze_at >= 0 ? ", freeze midway" : "", db);
        check(what, db < -60.0);
    }

    /* spread: 0 = mono (both sides the export's output: above, left; here, right too); 1 = odd bands left, even right
     * (so left + right at 1 = the mono sum); 0.5 = each band at half on its far side */
    {
        double e0 = 0, e5 = 0, sum = 0, diff = 0;
        fresh(30, 5, 0);
        run(-1, 0, VSIG_N);
        for (i = 0; i < VSIG_N; i++)
            e0 += fabs((double)out[i] - outr[i]);
        check("spread 0: left = right (mono)", e0 == 0.0);
        memcpy(keep_l, out, sizeof out);         /* (the mono sum) */
        memcpy(mono0, out, sizeof out);
        fresh(30, 5, 0);
        vc.t_spread = 1.0f;
        run(-1, 0, VSIG_N);
        for (i = VSIG_SKIP; i < VSIG_N; i++) {   /* (both sides lifted by sqrt 2 at spread 1) */
            sum += fabs(((double)out[i] + outr[i]) / VC_SPREAD_COMP[100] - keep_l[i]);
            diff += fabs((double)out[i] - outr[i]);
        }
        check("spread 1: left + right = the mono sum x sqrt 2 (odd bands left, even right)",
              sum < 1e-3 * (VSIG_N - VSIG_SKIP) && fabs(VC_SPREAD_COMP[100] - sqrt(2.0)) < 1e-5);
        check("spread 1: the sides differ", diff > 10.0);
        memcpy(keep_r, outr, sizeof outr);
        memcpy(keep_l, out, sizeof out);         /* (spread 1: L = odd bands, R = even bands) */
        fresh(30, 5, 0);
        vc.t_spread = 0.5f;
        run(-1, 0, VSIG_N);
        {   /* (keep_l / keep_r: spread 1's sides, each x sqrt 2; at 0.5 each side x comp(0.5)) */
            double k5 = VC_SPREAD_COMP[50] / VC_SPREAD_COMP[100];
            for (i = VSIG_SKIP; i < VSIG_N; i++)
                e5 += fabs((double)out[i] - k5 * (keep_l[i] + 0.5 * keep_r[i])) +
                      fabs((double)outr[i] - k5 * (keep_r[i] + 0.5 * keep_l[i]));
        }
        check("spread 0.5: each side its bands + half of the other side's (x the compensation)",
              e5 < 1e-3 * (VSIG_N - VSIG_SKIP));
        memcpy(half_l, out, sizeof out);
        memcpy(half_r, outr, sizeof outr);
        {   /* the level at spread 0.5 and 1 against the mono output (the compensation) */
            double m0 = 0, l1 = 0, r1 = 0, l5 = 0, r5 = 0;
            for (i = VSIG_SKIP; i < VSIG_N; i++) {   /* (the runs themselves: spread 0, 1, 0.5) */
                double mono = mono0[i], hl = half_l[i], hr = half_r[i];
                m0 += mono * mono;
                l1 += (double)keep_l[i] * keep_l[i];
                r1 += (double)keep_r[i] * keep_r[i];
                l5 += hl * hl;
                r5 += hr * hr;
            }
            /* (each side's own level follows the voice's spectrum: this one's energy sits in a few bands; what
             * the compensation holds is the two sides together, against two mono sides) */
            snprintf(what, sizeof what, "spread level (L + R against mono): 1 %+.1f dB, 0.5 %+.1f dB (sides %+.1f %+.1f)",
                     10 * log10((l1 + r1) / (2 * m0)), 10 * log10((l5 + r5) / (2 * m0)), 10 * log10(l1 / m0),
                     10 * log10(r1 / m0));
            check(what, fabs(10 * log10((l1 + r1) / (2 * m0))) < 1.0 && fabs(10 * log10((l5 + r5) / (2 * m0))) < 1.0);
        }
        {   /* which bands go where: a modulator at 452 Hz (band 6: even) at spread 1 lands on the right */
            double l = 0, r = 0;
            for (i = 0; i < VSIG_N; i++)
                mod[i] = (float)(0.3 * sin(VSIG_TWOPI * 452.0 * i / VSIG_SR));
            fresh(50, 5, 0);
            vc.t_spread = 1.0f;
            run(-1, 0, VSIG_N);
            for (i = VSIG_SKIP; i < VSIG_N; i++)
                l += (double)out[i] * out[i], r += (double)outr[i] * outr[i];
            check("spread 1, a voice at 452 Hz (band 6, even): mostly right (> 6 dB)", r > 4.0 * l);
            for (i = 0; i < VSIG_N; i++)
                mod[i] = (float)vsig_modulator((int)i);
        }
    }

    /* the freeze: after it, the band envelopes stay as they were, whatever the modulator does */
    fresh(30, 5, 0);
    run(-1, 0, 16384);
    vc.freeze = 1;
    {
        float held[VB];
        for (i = 0; i < VB; i++)
            held[i] = vc.b[i].held;
        memset(mod, 0, sizeof mod);              /* the voice stops */
        run(-1, 16384, 24576);
        for (i = 0; i < VB && vc.b[i].held == held[i]; i++)
            ;
        check("freeze: the envelopes held while the voice stops", i == VB && held[2] > 0.0f);
        check("freeze: the carrier still sounds through the held shape", rms(out + 20480, 4096) > 0.01);
        vc.freeze = 0;
        run(-1, 24576, VSIG_N);
        check("freeze off: the envelopes follow again (the voice gone: they fall)", vc.b[2].held < held[2] * 0.01f);
    }
    /* a silent carrier: exact silence (nothing to filter); a silent modulator: the output dies away */
    for (i = 0; i < VSIG_N; i++)
        mod[i] = (float)vsig_modulator((int)i);
    fresh(30, 5, 0);
    memset(car, 0, sizeof car);
    run(-1, 0, 8192);
    for (i = 0; i < 8192 && out[i] == 0.0f; i++)
        ;
    check("no carrier: exact silence", i == 8192);
    for (i = 0; i < VSIG_N; i++)
        car[i] = (float)vsig_carrier((int)i);
    fresh(30, 5, 0);
    memset(mod, 0, sizeof mod);
    run(-1, 0, VSIG_N);
    check("no modulator: silence (below -100 dB)", rms(out + VSIG_N - 4096, 4096) < 1e-5);
    /* the noise: on with the carrier, gone without it */
    for (i = 0; i < VSIG_N; i++)
        mod[i] = (float)vsig_modulator((int)i);
    {
        double with_noise, without;
        fresh(15, 5, 0);
        run(-1, 0, 8192);
        without = rms(out + 4096, 4096);
        fresh(15, 5, 1);
        run(-1, 0, 8192);
        with_noise = rms(out + 4096, 4096);
        check("noise 1: more output than noise 0 (the noise through the bands)", with_noise > without * 1.05);
        memset(car, 0, sizeof car);
        fresh(15, 5, 1);
        run(-1, 0, 8192);
        check("noise 1, no carrier: silence (the noise follows the carrier)", rms(out + 4096, 4096) == 0.0);
    }
    /* the extremes: Q 50 and gain 50 on a full-scale carrier stay finite and bounded */
    for (i = 0; i < VSIG_N; i++)
        car[i] = (float)(vsig_carrier((int)i) / 0.6), mod[i] = (float)vsig_modulator((int)i);
    fresh(50, 50, 1);
    run(-1, 0, VSIG_N);
    {
        float m = 0;
        int finite = 1;
        for (i = 0; i < VSIG_N; i++) {
            finite &= out[i] == out[i] && out[i] < 1e6f && out[i] > -1e6f;
            m = fabsf(out[i]) > m ? fabsf(out[i]) : m;
        }
        snprintf(what, sizeof what, "Q 50, gain 50, noise 1, full-scale carrier: finite (peak %.1f)", m);
        check(what, finite && m < 1000.0f);
    }
    puts(failed ? "VOCODER TEST FAILED" : "vocoder test passed");
    return failed != 0;
}
