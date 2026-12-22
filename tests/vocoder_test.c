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


/* ------------------------------------------------------------ the other algorithms (1.2) --- */
static void algo(uint32_t a, uint32_t res, uint32_t spread)   /* the knobs' path (no gen override) */
{
    prm[P_VATK] = prm[P_VREL] = VSLEW_DEF;      /* (the slew at MOOG's 2 / 20 ms, no SHIFT) */
    prm[P_SHIFT] = 128;
    memset(&vc, 0, sizeof vc);
    vc.rng = 0x9E3779B9u;
    vc.t_q = -1.0f;
    vc.algo = 0xFF;                              /* (a fresh start: vc_process resets on the change) */
    prm[P_ALGO] = (uint8_t)a;
    prm[P_RES] = (uint8_t)res;
    prm[P_GAIN] = 0;                             /* gain x1 */
    prm[P_NOISE] = 0;
    prm[P_SPREAD] = (uint8_t)spread;
}

static void block_run(uint32_t n)                /* car / mod from 0 .. n through vc_process into out / outr */
{
    uint32_t i;
    for (i = 0; i + CTL <= n; i += CTL)
        vc_process(car + i, mod + i, out + i, outr + i, CTL);
}

static uint32_t loudest_band(void)
{
    uint32_t k, best = 0;
    for (k = 1; k < VBMAX; k++)
        if (vc.b[k].held > vc.b[best].held)
            best = k;
    return best;
}

static double tone_level(const float *x, uint32_t n, double hz)   /* |DFT| at one frequency, normalised */
{
    double re = 0, im = 0;
    uint32_t i;
    for (i = 0; i < n; i++) {
        double w = 0.5 - 0.5 * cos(2 * M_PI * i / n);
        re += x[i] * w * cos(2 * M_PI * hz * i / 44100.0);
        im += x[i] * w * sin(2 * M_PI * hz * i / 44100.0);
    }
    return sqrt(re * re + im * im) / n;
}

static void algorithms(void)
{
    static const char *const NAME[NBANK] = {"MOOG", "ROLAND", "KORG", "PAIA", "EMS", "BARK"};
    static const uint8_t NB[NBANK] = {16, 10, 20, 8, 16, 24};
    char what[160];
    uint32_t a, k, i, bad;
    uint32_t rng = 1;
    double moog_rms;
    /* each bank: its size, and a sine at each band's centre loudest in that band (edges: below / above them) */
    for (a = 1; a < NBANK; a++) {
        const vbank_t *bk = &VBANK[a];
        bad = 0;
        for (k = 0; k < bk->n; k++) {
            double hz = (k == 0 && bk->edge_lo) ? 70.0 : (k + 1u == bk->n && bk->edge_hi) ? 11000.0 : bk->fc[k];
            algo(a, 50, 0);
            for (i = 0; i < 16384; i++) {
                rng = rng * 1664525u + 1013904223u;
                car[i] = (float)(int32_t)rng * (0.5f / 2147483648.0f);
                mod[i] = 0.5f * (float)sin(2 * M_PI * hz * i / 44100.0);
            }
            block_run(16384);
            if (loudest_band() != k) {
                bad++;
                printf("  %s: %.0f Hz loudest in band %u, not %u\n", NAME[a], hz, loudest_band(), k);
            }
        }
        snprintf(what, sizeof what, "%s: %u bands, a sine at each band (an edge: past it) loudest in that band",
                 NAME[a], bk->n);
        check(what, bk->n == NB[a] && vc.pub_n == NB[a] && !bad);
    }
    check("the lists: ROLAND's 2000 Hz band, its top a 6 kHz high-pass; EMS 140 low-pass, 5388 high-pass",
          VBANK[1].fc[6] == 2000.0f && VBANK[1].edge_hi && VBANK[1].fc[9] == 6000.0f && VBANK[4].edge_lo &&
              VBANK[4].fc[0] == 140.0f && VBANK[4].fc[15] == 5388.0f && VBANK[4].edge_hi);
    check("KORG: the VC-10's channels from its capacitors (219 Hz .. 8.56 kHz)",
          fabsf(VBANK[2].fc[0] - 218.7f) < 1.0f && fabsf(VBANK[2].fc[19] - 8564.0f) < 5.0f);
    check("BARK: the 24 critical bands' centres, 50 Hz .. 13.5 kHz",
          VBANK[5].fc[0] == 50.0f && VBANK[5].fc[12] == 1850.0f && VBANK[5].fc[23] == 13500.0f);
    /* RES: every bank's Q 15 .. 50, as MOOG's: a sine at a ROLAND band reaches its neighbour more at RES 0 */
    {
        double wide, narrow;
        for (i = 0; i < 16384; i++) {
            rng = rng * 1664525u + 1013904223u;
            car[i] = (float)(int32_t)rng * (0.5f / 2147483648.0f);
            mod[i] = 0.5f * (float)sin(2 * M_PI * VBANK[1].fc[3] * i / 44100.0);
        }
        algo(1, 0, 0);
        block_run(16384);
        wide = vc.b[2].held / (vc.b[3].held + 1e-9);
        algo(1, 100, 0);
        block_run(16384);
        narrow = vc.b[2].held / (vc.b[3].held + 1e-9);
        check("RES: wider at 0, narrower at 100 (every bank's Q 15 .. 50, as MOOG's)", wide > narrow * 1.5);
    }
    /* stable everywhere: every bank and both FFTs, RES 0 and 100, a full-scale carrier and voice */
    bad = 0;
    for (i = 0; i < VSIG_N; i++)
        car[i] = (float)(vsig_carrier((int)i) / 0.6), mod[i] = (float)vsig_modulator((int)i);
    for (a = 1; a < 8; a++)
        for (k = 0; k <= 100; k += 100) {
            float m = 0;
            algo(a, k, 50);
            block_run(VSIG_N);
            for (i = 0; i < VSIG_N; i++) {
                bad += !(out[i] == out[i] && outr[i] == outr[i]);
                m = fabsf(out[i]) > m ? fabsf(out[i]) : m;
            }
            bad += m > 100.0f;
        }
    check("every algorithm, RES 0 and 100, full scale: finite and bounded", !bad);

    /* the FFTs: with the modulator's magnitudes all 1, every window gives back the carrier (overlap-add exact) */
    for (i = 0; i < VSIG_N; i++)
        car[i] = (float)vsig_carrier((int)i), mod[i] = (float)vsig_modulator((int)i);
    for (a = 6; a < 8; a++) {
        double worst = -999;
        uint32_t N = a == 6 ? 128u : 512u, w, dl, best_d = 0;
        for (w = 0; w < 5; w++) {
            double e, r = 0, best = 1e30, db;
            algo(a, w * 20u + 5u, 0);
            vc.t_flat = 1;
            block_run(VSIG_N);
            for (i = 4096; i < VSIG_N - 2 * N; i++)
                r += (double)car[i] * car[i];
            for (dl = 0; dl <= 2 * N; dl++) {      /* the latency: where the output is the carrier */
                e = 0;
                for (i = 4096; i < VSIG_N - 2 * N; i++) {
                    double d = out[i + dl] - car[i];
                    e += d * d;
                }
                if (e < best)
                    best = e, best_d = dl;
            }
            db = 10 * log10(best / r + 1e-30);
            worst = db > worst ? db : worst;
        }
        snprintf(what, sizeof what, "FFT%u: magnitudes 1 give the carrier back, any SMOOTH (worst %.0f dB, latency %u)",
                 N, worst, best_d);
        check(what, worst < -80.0 && best_d == N);
    }
    /* cross-synthesis: a 1 kHz voice on a noise carrier: the output is the carrier around 1 kHz */
    for (a = 6; a < 8; a++) {
        double at, off;
        for (i = 0; i < 16384; i++) {
            rng = rng * 1664525u + 1013904223u;
            car[i] = (float)(int32_t)rng * (0.5f / 2147483648.0f);
            mod[i] = 0.5f * (float)sin(2 * M_PI * 1000.0 * i / 44100.0);
        }
        algo(a, 50, 0);
        block_run(16384);
        at = tone_level(out + 8192, 8192, 1000.0);
        off = tone_level(out + 8192, 8192, 5000.0) + tone_level(out + 8192, 8192, 300.0);
        snprintf(what, sizeof what, "FFT%u: a 1 kHz voice shapes a noise carrier around 1 kHz (%.0f dB above)",
                 a == 6 ? 128u : 512u, 20 * log10(at / (off + 1e-12)));
        check(what, at > off * 10.0);
    }
    /* frame edges: a 110 Hz saw under a steady three-formant voice: the output is the saw's harmonics, shaped; frames
     * whose edges are not tapered on the way out (1.2's first try: the way in only, overlap 2) buzz, filling the gaps
     * between the harmonics (11 dB under them then). HANN: well under; RECT, its edges abrupt: clearly worse */
    for (a = 6; a < 8; a++) {
        static float sc[65536], sm[65536], sl[65536], sr[65536];
        double db[5];
        uint32_t w = 0, kk, n2 = 32768;
        {
            double ph = 0, tot = 0, harm = 0;
            for (i = 0; i < 65536; i++) {
                ph += 110.0 / 44100.0;
                if (ph >= 1)
                    ph -= 1;
                sc[i] = (float)(0.5 * (2 * ph - 1));
                sm[i] = (float)(0.2 * sin(2 * M_PI * 500.0 * i / 44100.0) + 0.15 * sin(2 * M_PI * 1500.0 * i / 44100.0) +
                                0.1 * sin(2 * M_PI * 2500.0 * i / 44100.0));
            }
            algo(a, 0, 0);                       /* (SMOOTH 0) */
            for (i = 0; i + CTL <= 65536; i += CTL)
                vc_process(sc + i, sm + i, sl + i, sr + i, CTL);
            for (kk = 1; kk < (uint32_t)(6000.0 * n2 / 44100.0); kk++) {   /* 0 .. 6 kHz, Blackman-Harris */
                double f = kk * 44100.0 / n2, re = 0, im = 0, p;
                uint32_t hh;
                for (i = 0; i < n2; i++) {
                    double bw = 0.35875 - 0.48829 * cos(2 * M_PI * i / n2) + 0.14128 * cos(4 * M_PI * i / n2) -
                                0.01168 * cos(6 * M_PI * i / n2);
                    re += sl[32768 + i] * bw * cos(2 * M_PI * kk * i / n2);
                    im += sl[32768 + i] * bw * sin(2 * M_PI * kk * i / n2);
                }
                p = re * re + im * im;
                tot += p;
                hh = (uint32_t)(f / 110.0 + 0.5);
                if (hh && fabs(f - 110.0 * hh) < 6.0)
                    harm += p;
            }
            db[w] = 10 * log10(harm / (tot - harm));
        }
        snprintf(what, sizeof what, "FFT%u: no buzz from the frames' edges (between the harmonics %.0f dB under them)",
                 a == 6 ? 128u : 512u, db[0]);
        check(what, db[0] > (a == 6 ? 22.0 : 27.0));
    }
    /* SMOOTH: a 2 kHz voice on a noise carrier: at 0 the output narrow around 2 kHz; at 1 spread (~1.5 kHz wide) */
    for (a = 6; a < 8; a++) {
        double sharp, soft;
        uint32_t s2;
        for (s2 = 0; s2 < 2; s2++) {
            double at, side;
            for (i = 0; i < 16384; i++) {
                rng = rng * 1664525u + 1013904223u;
                car[i] = (float)(int32_t)rng * (0.5f / 2147483648.0f);
                mod[i] = 0.5f * (float)sin(2 * M_PI * 2000.0 * i / 44100.0);
            }
            algo(a, s2 ? 100 : 0, 0);
            block_run(16384);
            at = tone_level(out + 8192, 8192, 2000.0);
            side = tone_level(out + 8192, 8192, 2700.0) + tone_level(out + 8192, 8192, 1300.0);
            if (s2)
                soft = side / at;
            else
                sharp = side / at;
        }
        snprintf(what, sizeof what, "FFT%u: SMOOTH 1 spreads the voice's spectrum (700 Hz off: %.0f dB more than at 0)",
                 a == 6 ? 128u : 512u, 20 * log10(soft / sharp));
        check(what, soft > sharp * 3.0);
    }
    /* level: the FFTs within 6 dB of MOOG on the author's signals */
    for (i = 0; i < VSIG_N; i++)
        car[i] = (float)vsig_carrier((int)i), mod[i] = (float)vsig_modulator((int)i);
    algo(0, 50, 0);
    block_run(VSIG_N);
    moog_rms = rms(out + 8192, VSIG_N - 8192);
    for (a = 1; a <= VA_RING; a++) {
        double r;
        algo(a, 50, 0);
        block_run(VSIG_N);
        r = 20 * log10(rms(out + 8192, VSIG_N - 8192) / moog_rms);
        snprintf(what, sizeof what, "%s: level against MOOG's %+.1f dB", ALGO_N[a], r);
        check(what, r > -1.5 && r < 1.5);   /* (VTRIM, VF_SCALE) */
    }
    /* freeze: the spectrum held (the voice gone, the output goes on), but not static (the dither) */
    {
        double before, after, same;
        for (i = 0; i < 32768; i++) {
            rng = rng * 1664525u + 1013904223u;
            car[i] = 0.5f * (float)sin(2 * M_PI * i / 64.0);   /* a period of 64: every hop of FFT512 the same */
            mod[i] = i < 16384 ? (float)(int32_t)rng * (0.3f / 2147483648.0f) : 0.0f;
        }
        algo(7, 50, 0);
        block_run(8192);
        vc.freeze = 1;
        block_run(16384);
        before = rms(out + 8192, 8192);
        for (i = 16384; i < 32768; i += CTL)
            vc_process(car + i, mod + i, out + i - 16384, outr + i - 16384, CTL);
        after = rms(out + 8192, 8192);
        same = 0;
        for (i = 4096; i < 8192; i++)
            same += fabs(out[i] - out[i + 256]);
        check("FFT512 frozen: the voice gone, the held spectrum goes on", after > before * 0.5);
        check("  and not static: the dither moves it a little (each hop differs)", same / 4096 > 1e-5 * before);
        vc.freeze = 0;
    }
    /* spread 1: bins alternate sides. With the magnitudes 1 the two sides are the carrier's even and odd bins (x the
     * spread's 1.414): together the carrier exactly, the two alike (overlapping frames: not each half the power) */
    {
        double sum = 0, ref = 0, l, r;
        for (i = 0; i < 16384; i++) {
            rng = rng * 1664525u + 1013904223u;
            car[i] = (float)(int32_t)rng * (0.3f / 2147483648.0f);
            mod[i] = 0.0f;
        }
        algo(6, 0, 100);
        vc.t_flat = 1;
        block_run(16384);
        for (i = 4096; i < 16000; i++) {
            double d = out[i + 128] + outr[i + 128] - 1.41421356 * car[i];
            sum += d * d, ref += 2.0 * car[i] * car[i];
        }
        l = rms(out + 4096, 8192);
        r = rms(outr + 4096, 8192);
        check("FFT spread 1: even bins one side, odd the other (together the carrier exactly, the sides alike)",
              sum < ref * 1e-6 && l > 0.6 * r && r > 0.6 * l);
    }
    /* VOCODER 2's slew: a 1 kHz voice for 0.2 s, then none. ATTACK 1.0 (500 ms) rises slower than 0.2 (2 ms); RELEASE
     * 1.0 (5 s) still holds most of it 0.2 s after, 0.2 (20 ms) has let go. The banks' followers and the FFTs' magnitudes */
    {
        static const uint8_t AL[3] = {2, 7, 0};   /* KORG, FFT512, MOOG */
        uint32_t t;
        for (t = 0; t < 3; t++) {
            double rise[2], tail[2];
            uint32_t s2;
            for (s2 = 0; s2 < 2; s2++) {
                double e1, e2;
                for (i = 0; i < 26460; i++) {
                    rng = rng * 1664525u + 1013904223u;
                    car[i] = (float)(int32_t)rng * (0.5f / 2147483648.0f);
                    mod[i] = i < 8820 ? 0.5f * (float)sin(2 * M_PI * 1000.0 * i / 44100.0) : 0.0f;
                }
                algo(AL[t], 50, 0);
                prm[P_VATK] = s2 ? 100 : 20;
                prm[P_VREL] = s2 ? 100 : 20;
                block_run(26460);
                e1 = rms(out + 1100, 900);       /* 25 .. 45 ms in */
                e2 = rms(out + 17640, 4410);     /* 0.2 .. 0.3 s after the voice stopped */
                rise[s2] = e1 / (rms(out + 6000, 2000) + 1e-12);
                tail[s2] = e2 / (rms(out + 6000, 2000) + 1e-12);
            }
            snprintf(what, sizeof what, "%s: ATTACK 500 ms rises slower, RELEASE 5 s holds on (%.2f / %.2f, %.3f / %.3f)",
                     ALGO_N[AL[t]], rise[1], rise[0], tail[1], tail[0]);
            check(what, rise[1] < rise[0] * 0.7 && tail[1] > tail[0] * 5.0 + 0.05);
        }
        prm[P_VATK] = prm[P_VREL] = 20;
    }
    /* SHIFT: its reach the banks' bands - 1 and the FFTs' bins - 1; the voice's band (bin) drives the carrier's that far
     * up; past the end, silence */
    {
        double at_src, at_dst;
        bad = 0;
        for (a = 0; a < NBANK; a++)
            bad += SHIFT_LIM[a] != VBANK[a].n - 1u;
        check("SHIFT's reach: each bank's bands - 1, FFT128 63 bins, FFT512 127 (a byte's worth)",
              !bad && SHIFT_LIM[6] == 63 && SHIFT_LIM[7] == 127);
        for (i = 0; i < 16384; i++) {
            rng = rng * 1664525u + 1013904223u;
            car[i] = (float)(int32_t)rng * (0.5f / 2147483648.0f);
            mod[i] = 0.5f * (float)sin(2 * M_PI * VBANK[2].fc[5] * i / 44100.0);
        }
        algo(2, 50, 0);
        prm[P_SHIFT] = 128 + 3;
        block_run(16384);
        at_src = tone_level(out + 8192, 8192, VBANK[2].fc[5]);
        at_dst = tone_level(out + 8192, 8192, VBANK[2].fc[8]);
        snprintf(what, sizeof what, "KORG SHIFT +3: a voice in band 6 sounds in band 9 (%.0f dB more there)",
                 20 * log10(at_dst / (at_src + 1e-12)));
        check(what, at_dst > at_src * 2.5 && vc.pub_env[8] > vc.pub_env[5]);   /* (neighbours overlap at Q 7) */
        for (i = 0; i < 16384; i++)
            mod[i] = 0.5f * (float)sin(2 * M_PI * 1000.0 * i / 44100.0);
        algo(7, 0, 0);
        prm[P_SHIFT] = 128 + 12;
        block_run(16384);
        at_src = tone_level(out + 8192, 8192, 1000.0);
        at_dst = tone_level(out + 8192, 8192, 1000.0 + 12 * 44100.0 / 512);
        snprintf(what, sizeof what, "FFT512 SHIFT +12 bins: a 1 kHz voice sounds at 2.03 kHz (%.0f dB more there)",
                 20 * log10(at_dst / (at_src + 1e-12)));
        check(what, at_dst > at_src * 10.0);
        for (i = 0; i < 16384; i++)
            mod[i] = 0.5f * (float)sin(2 * M_PI * VBANK[3].fc[4] * i / 44100.0);
        algo(3, 50, 0);
        block_run(16384);
        at_src = rms(out + 8192, 8192);
        algo(3, 50, 0);
        prm[P_SHIFT] = 128 + 7;                  /* PAIA band 5 -> 12: past the top */
        block_run(16384);
        snprintf(what, sizeof what, "PAIA SHIFT +7: a voice in band 5 shifted past the top: gone (%.0f dB down; its low "
                 "neighbours' leakage left)", 20 * log10(rms(out + 8192, 8192) / at_src));
        check(what, rms(out + 8192, 8192) < 0.25 * at_src);
        prm[P_SHIFT] = 128;
    }
    /* CPU (1.2): while the carrier is silent the banks skip its filters and only follow the voice; a note then finds
     * the envelopes current: the output from its first sample as if the carrier had never been skipped (a run whose
     * carrier is not quite silent, 1e-30, never skips) */
    {
        static float ref_l[16384];
        double e = 0, r = 0;
        uint32_t pass;
        for (pass = 0; pass < 2; pass++) {
            for (i = 0; i < 16384; i++) {
                rng = rng * 1664525u + 1013904223u;
                mod[i] = 0.4f * (float)sin(2 * M_PI * 700.0 * i / 44100.0);
                car[i] = i < 8192 ? (pass ? 0.0f : 1e-30f) : 0.5f * (float)sin(2 * M_PI * 110.0 * i / 44100.0);
            }
            rng = 7;
            algo(5, 50, 0);
            block_run(16384);
            if (!pass)
                memcpy(ref_l, out, sizeof ref_l);
        }
        for (i = 8192; i < 8192 + 2048; i++)
            e += (out[i] - ref_l[i]) * (out[i] - ref_l[i]), r += ref_l[i] * ref_l[i];
        snprintf(what, sizeof what, "BARK: the carrier's silence skipped; a note after it as if not (%.0f dB apart)",
                 10 * log10(e / (r + 1e-30) + 1e-30));
        check(what, r > 0 && e < r * 1e-6);
    }
    /* RING (1.3): carrier x voice: a 300 Hz carrier and a 1 kHz voice give 700 and 1300 Hz, neither of their own */
    {
        double sum, dif, c0, m0;
        for (i = 0; i < 16384; i++) {
            car[i] = 0.5f * (float)sin(2 * M_PI * 300.0 * i / 44100.0);
            mod[i] = 0.5f * (float)sin(2 * M_PI * 1000.0 * i / 44100.0);
        }
        algo(VA_RING, 50, 0);
        block_run(16384);
        sum = tone_level(out + 8192, 8192, 1300.0), dif = tone_level(out + 8192, 8192, 700.0);
        c0 = tone_level(out + 8192, 8192, 300.0), m0 = tone_level(out + 8192, 8192, 1000.0);
        check("RING: 300 Hz x 1 kHz = 700 and 1300 Hz (neither input left)", sum > 100 * (c0 + m0) && dif > 100 * (c0 + m0));
    }
    /* FREEZE on the voice (RING .. COMB): the voice's last 46 ms looped, the seam crossfaded */
    {
        float m2[CTL];
        double before = 0, after = 0, jump = 0;
        memset(&vh, 0, sizeof vh);
        for (i = 0; i < 8192; i += CTL) {        /* a 220 Hz voice */
            uint32_t j;
            for (j = 0; j < CTL; j++)
                m2[j] = 0.5f * (float)sin(2 * M_PI * 220.0 * (i + j) / 44100.0);
            vc_hold(m2, CTL, 0);
            for (j = 0; j < CTL; j++)
                before += m2[j] * m2[j];
        }
        for (i = 0; i < 16384; i += CTL) {       /* frozen, the voice gone: the loop plays */
            uint32_t j;
            for (j = 0; j < CTL; j++)
                m2[j] = 0.0f;
            vc_hold(m2, CTL, 1);
            for (j = 0; j < CTL; j++) {
                after += m2[j] * m2[j];
                if (i + j)
                    jump = fabs(m2[j] - out[0]) > jump ? fabs(m2[j] - out[0]) : jump;
                out[0] = m2[j];
            }
        }
        check("FREEZE on the voice: frozen, it loops on after the voice stops, no jump at the seam",
              after / 16384 > 0.8 * before / 8192 && jump < 0.05);
        memset(&vh, 0, sizeof vh);
    }
    /* an algorithm change starts from silence: no state of the last one carried over */
    {
        algo(5, 50, 0);
        block_run(4096);
        prm[P_ALGO] = 7;
        vc_process(car, mod, out, outr, CTL);
        check("a change of algorithm: from silence (no state carried over)", vc.algo == 7 && vc.b[3].held == 0.0f);
    }
    prm[P_ALGO] = 0;
}

/* ------------------------------------------------------------ LPC and PSOLA (1.3, resyn.c) --- */
static float big_m[88200], big_o[88200], big_r[88200];

static double est_pitch(const float *x, uint32_t n)   /* the strongest periodicity, 60 .. 800 Hz (normalised
                                                       * autocorrelation, parabolic) */
{
    double best = -1, r[800], bt = 0;
    uint32_t lag, i;
    for (lag = 50; lag < 740; lag++) {
        double a = 0, e0 = 0, e1 = 0;
        for (i = 0; i + lag < n; i++)
            a += x[i] * x[i + lag], e0 += x[i] * x[i], e1 += x[i + lag] * x[i + lag];
        r[lag] = a / sqrt(e0 * e1 + 1e-30);
    }
    for (lag = 56; lag < 735; lag++)             /* the first strong peak (an octave error would be its double) */
        if (r[lag] > 0.8 && r[lag] >= r[lag - 1] && r[lag] >= r[lag + 1]) {
            best = r[lag];
            bt = lag + 0.5 * (r[lag - 1] - r[lag + 1]) / (r[lag - 1] - 2 * r[lag] + r[lag + 1]);
            break;
        }
    return best < 0 ? 0 : 44100.0 / bt;
}

static void notes_on(const uint8_t *nt, uint32_t k)   /* synth.c's voices as the keys would leave them, sustaining */
{
    uint32_t i;
    memset(syn.v, 0, sizeof syn.v);
    for (i = 0; i < k; i++) {
        syn.v[i].note = nt[i];
        syn.v[i].stage = VS_DEC;
        syn.v[i].env = 1.0f;
        syn.v[i].vel = 100;
        syn.v[i].age = i + 1u;
    }
    syn.vib_now = 1.0f;
    syn.vca_now = 1.0f;
}

static void resyn_run(uint32_t a, uint32_t n)    /* big_m through resyn_block into big_o */
{
    uint32_t i;
    prm[P_ALGO] = (uint8_t)a;
    for (i = 0; i + CTL <= n; i += CTL)
        resyn_block(big_m + i, big_o + i, big_r + i, CTL);
}

static void saw_voice(double f, uint32_t n)
{
    uint32_t i;
    double ph = 0;
    for (i = 0; i < n; i++) {
        ph += f / 44100.0;
        if (ph >= 1)
            ph -= 1;
        big_m[i] = (float)(0.3 * (2 * ph - 1));
    }
}

static void lpc_harmony(void)
{
    static const uint8_t C4[1] = {60}, C5[1] = {72}, G4[1] = {67}, CE[2] = {60, 64};
    char what[160];
    uint32_t i;
    double f;
    prm[P_LORD] = 16, prm[P_LUNV] = 30, prm[P_LGLIDE] = 0, prm[P_GAIN] = 50, prm[P_HGRID] = 0, prm[P_HGRAIN] = 33;
    vc.freeze = 0;
    /* the pitch tracker */
    saw_voice(150.0, 22050);
    notes_on(C4, 1);
    resyn_run(AL_LPC, 22050);
    snprintf(what, sizeof what, "pitch: a 150 Hz voice tracked (%.1f Hz), voiced", rs.f0);
    check(what, fabs(rs.f0 - 150.0) < 3.0 && rs.voiced);
    for (i = 0; i < 22050; i++) {
        static uint32_t r = 99;
        r = r * 1664525u + 1013904223u;
        big_m[i] = (float)(int32_t)r * (0.3f / 2147483648.0f);
    }
    resyn_run(AL_LPC, 22050);
    check("  a noise voice: unvoiced", !rs.voiced);
    /* LPC: C4 untransposed, C5 an octave up; ORDER's coefficients on the bars */
    saw_voice(150.0, 44100);
    notes_on(C4, 1);
    resyn_run(AL_LPC, 44100);
    f = est_pitch(big_o + 30000, 8192);
    snprintf(what, sizeof what, "LPC: C4 plays the voice's pitch (%.1f Hz of 150), ORDER 16 on the bars", f);
    check(what, fabs(f - 150.0) < 4.0 && vc.pub_n == 16 && rms(big_o + 30000, 8192) > 1e-4);
    notes_on(C5, 1);
    resyn_run(AL_LPC, 44100);
    f = est_pitch(big_o + 30000, 8192);
    snprintf(what, sizeof what, "  C5: an octave up (%.1f Hz of 300)", f);
    check(what, fabs(f - 300.0) < 8.0);
    notes_on(C4, 0);
    resyn_run(AL_LPC, 22050);
    check("  no note: nothing", rms(big_o + 11025, 8192) == 0.0);
    /* LPC keeps the formants: a 120 Hz pulse through a 700 Hz resonance, transposed an octave: still loudest near 700 */
    {
        double y1 = 0, y2 = 0, lo, hi;
        for (i = 0; i < 44100; i++) {
            double x = (i % 368) == 0 ? 1.0 : 0.0, y = x + 1.9398 * y1 - 0.9608 * y2;   /* (a resonator at 700 Hz) */
            y2 = y1, y1 = y;
            big_m[i] = (float)(0.05 * y);
        }
        notes_on(C5, 1);
        resyn_run(AL_LPC, 44100);
        lo = tone_level(big_o + 30000, 8192, 720.0), hi = tone_level(big_o + 30000, 8192, 2160.0);
        snprintf(what, sizeof what, "  the formant kept: a 700 Hz resonance an octave up, 720 Hz %.0f dB over 2160 Hz",
                 20 * log10(lo / (hi + 1e-12)));
        check(what, lo > hi * 4.0);
    }
    /* FREEZE: the filter and pitch held, the voice gone */
    saw_voice(150.0, 44100);
    notes_on(C4, 1);
    resyn_run(AL_LPC, 22050);
    vc.freeze = 1;
    for (i = 22050; i < 44100; i++)
        big_m[i] = 0.0f;
    for (i = 22050; i + CTL <= 44100; i += CTL)
        resyn_block(big_m + i, big_o + i, big_r + i, CTL);
    f = est_pitch(big_o + 35000, 8192);
    snprintf(what, sizeof what, "  FREEZE: the voice gone, the held vowel goes on at its pitch (%.1f Hz)", f);
    check(what, rms(big_o + 35000, 8192) > 0.3 * rms(big_o + 12000, 8192) && fabs(f - 150.0) < 4.0);
    vc.freeze = 0;
    /* PSOLA: G4 a fifth over C4; two notes, two pitches; the grid; no note, nothing */
    saw_voice(200.0, 44100);
    notes_on(G4, 1);
    resyn_run(AL_PSOLA, 44100);
    f = est_pitch(big_o + 30000, 8192);
    snprintf(what, sizeof what, "PSOLA: G4 a fifth over a 200 Hz voice (%.1f Hz of 299.7)", f);
    check(what, fabs(f - 299.7) < 6.0);
    notes_on(CE, 2);
    resyn_run(AL_PSOLA, 44100);
    {
        double a = tone_level(big_o + 30000, 8192, 200.0), b = tone_level(big_o + 30000, 8192, 252.0),
               x = tone_level(big_o + 30000, 8192, 226.0);
        check("  C4 and E4: the voice and a third over it, together", a > 4 * x && b > 4 * x);
    }
    saw_voice(205.0, 44100);                     /* between G#3 (207.65) and G3 (196) */
    notes_on(C4, 1);
    prm[P_HGRID] = 100;
    resyn_run(AL_PSOLA, 44100);
    f = est_pitch(big_o + 30000, 8192);
    snprintf(what, sizeof what, "  GRID 100 %%: a 205 Hz voice pulled to G#3 (%.1f Hz of 207.65)", f);
    check(what, fabs(f - 207.65) < 1.5);
    prm[P_HGRID] = 0;
    resyn_run(AL_PSOLA, 44100);
    f = est_pitch(big_o + 30000, 8192);
    snprintf(what, sizeof what, "  GRID 0: left at 205 (%.1f Hz)", f);
    check(what, fabs(f - 205.0) < 1.5);
    notes_on(C4, 0);
    resyn_run(AL_PSOLA, 22050);
    check("  no note: nothing", rms(big_o + 11025, 8192) == 0.0);
    /* HARMONIZE (no pitch estimate: the gen~ Harmonizer's two taps, a note each) */
    prm[P_ZWIN] = 80, prm[P_ZDELAY] = 0, prm[P_ZFB] = 0;
    saw_voice(200.0, 44100);
    notes_on(G4, 1);
    resyn_reset();
    resyn_run(AL_HARMONIZE, 44100);
    f = est_pitch(big_o + 30000, 8192);
    snprintf(what, sizeof what, "HARMONIZE: G4 a fifth over a 200 Hz voice by resampling (%.1f Hz of 299.7)", f);
    check(what, fabs(f - 299.7) < 3.0);
    notes_on(C4, 1);
    resyn_reset();
    resyn_run(AL_HARMONIZE, 44100);
    f = est_pitch(big_o + 30000, 8192);
    snprintf(what, sizeof what, "  C4: unison, one tap (%.1f Hz)", f);
    check(what, fabs(f - 200.0) < 1.0 && rs.hz_ph[0] == 0.0f);
    notes_on(CE, 2);
    resyn_reset();
    resyn_run(AL_HARMONIZE, 44100);
    {
        double a2 = tone_level(big_o + 30000, 8192, 200.0), b2 = tone_level(big_o + 30000, 8192, 252.0),
               x2 = tone_level(big_o + 30000, 8192, 226.0);
        check("  C4 and E4 together: the voice and a third over it", a2 > 4 * x2 && b2 > 4 * x2);
    }
    for (i = 0; i < 44100; i++)                  /* (no pitch to find: noise transposes as well) */
        big_m[i] = (float)((i * 2654435761u >> 9) & 0xFFFF) * (0.3f / 65536.0f) - 0.15f;
    notes_on(G4, 1);
    prm[P_ZFB] = 95;
    resyn_reset();
    resyn_run(AL_HARMONIZE, 44100);
    {
        float m = 0;
        for (i = 0; i < 44100; i++)
            m = fabsf(big_o[i]) > m ? fabsf(big_o[i]) : m;
        check("  FEEDBACK 0.95 on a noise voice: finite, bounded", m == m && m < 10.0f);
    }
    prm[P_ZFB] = 0;
    saw_voice(200.0, 44100);
    resyn_reset();
    resyn_run(AL_HARMONIZE, 22050);
    vc.freeze = 1;
    for (i = 22050; i < 44100; i++)
        big_m[i] = 0.0f;
    for (i = 22050; i + CTL <= 44100; i += CTL)
        resyn_block(big_m + i, big_o + i, big_r + i, CTL);
    check("  FREEZE: the line held, the taps go on sweeping it", rms(big_o + 35000, 8192) > 0.3 * rms(big_o + 12000, 8192));
    vc.freeze = 0;
    notes_on(C4, 0);
    resyn_run(AL_HARMONIZE, 22050);
    check("  no note: nothing", rms(big_o + 11025, 8192) == 0.0);
    /* levels against MOOG's here, on gen's test carrier (a C4 held, GAIN 0.5; ORDER 16; GRAIN 2 periods): ~+19 .. 22 dB, as
     * the test carrier is far quieter than the FM-1's synth; matched to MOOG on the synth itself in tests/app_test.c
     * (1.6; the author: "too quiet") */
    {
        uint32_t a;
        double m;
        for (i = 0; i < VSIG_N; i++)
            car[i] = (float)vsig_carrier((int)i), mod[i] = (float)vsig_modulator((int)i);
        algo(0, 50, 0);
        block_run(VSIG_N);
        m = rms(out + 8192, VSIG_N - 8192);
        for (a = AL_LPC; a <= AL_HARMONIZE; a++) {
            double r;
            for (i = 0; i < VSIG_N; i++)
                big_m[i] = mod[i];
            notes_on(C4, 1);
            resyn_reset();
            prm[P_GAIN] = 50;                    /* (GAIN: the output's level here, squared: x4 at 0.5) */
            resyn_run(a, VSIG_N);
            r = 20 * log10(rms(big_o + 8192, VSIG_N - 8192) / m);
            snprintf(what, sizeof what, "%s: level against MOOG's %+.1f dB (a C4 held)", ALGO_N[a], r);
            check(what, r > 15.0 && r < 26.0);
        }
    }
    /* their bars: the notes sounding, A0 .. C8 (resyn.c vc_pub_keys) */
    notes_on(CE, 2);
    resyn_run(AL_HARMONIZE, 22050);
    vc_pub_keys();
    {
        uint32_t lit = 0;
        for (i = 0; i < 88; i++)
            lit += vc.pub_env[i] != 0;
        check("bars: C4 and E4 held, two of 88 lit (keys 39 and 43)", vc.pub_n == 88 && lit == 2 &&
              vc.pub_env[39] > 100 && vc.pub_env[43] > 100);
    }
    prm[P_ALGO] = 0;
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
    algorithms();
    lpc_harmony();
    puts(failed ? "VOCODER TEST FAILED" : "vocoder test passed");
    return failed != 0;
}
