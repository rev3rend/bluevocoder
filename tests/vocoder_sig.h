/* SPDX-License-Identifier: GPL-3.0-only
 * Copyright (C) 2026 R. Luke DuBois */
/* The test signals shared by tools/vocoder_ref.cpp (the author's gen~ export, on the computer) and
 * tests/vocoder_test.c (the FM-1's vocoder.c): a carrier of three naive saws (110, 165, 220.5 Hz) and a modulator
 * of three sines (300 Hz with a 3 Hz tremolo, 900, 2500 Hz), double precision, 44.1 kHz. The cases: gen's parameters
 * (res = Q, gain, noise; noise 0: the two noise generators differ), and the sample where the freeze goes on (-1:
 * never). The first VSIG_SKIP samples are not compared: gen's Q smoothing starts from 0 (the FM-1's at the first Q),
 * and the DC blocks (0.9997: a 75 ms time constant) carry that start for a long while. */
#include <math.h>
#define VSIG_SR 44100.0
#define VSIG_N 40960
#define VSIG_SKIP 36864
#define VSIG_NCASES 3
#define VSIG_CASES {{"A", 15.0, 5.0, 0.0, -1}, {"B", 50.0, 20.0, 0.0, 38912}, {"C", 30.0, 1.0, 0.0, -1}}
#define VSIG_TWOPI 6.283185307179586

static double vsig_saw(double hz, int i)
{
    double p = hz * i / VSIG_SR;
    return 2.0 * (p - floor(p)) - 1.0;
}

static double vsig_carrier(int i) { return 0.2 * (vsig_saw(110.0, i) + vsig_saw(165.0, i) + vsig_saw(220.5, i)); }

static double vsig_modulator(int i)
{
    double t = i / VSIG_SR;
    return 0.3 * sin(VSIG_TWOPI * 300.0 * t) * (0.6 + 0.4 * sin(VSIG_TWOPI * 3.0 * t)) +
           0.2 * sin(VSIG_TWOPI * 900.0 * t) + 0.1 * sin(VSIG_TWOPI * 2500.0 * t);
}
