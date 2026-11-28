/* SPDX-License-Identifier: GPL-3.0-only
 * Copyright (C) 2026 R. Luke DuBois */
/* The reverb (docs/SPEC.md "v0.3"), after the vocoder and its spread: Solinaesque's (the same author's FM-1
 * firmware) four-line feedback delay network (Jot's form) behind two allpass diffusers, with shorter lines for a
 * tight room: mutually prime lengths of 23 .. 34 ms, mixed by a 4 x 4 Hadamard matrix (lossless: the decay is the gain
 * alone), each through a one-pole low-pass (DAMP), fed back with the input. SIZE sets the gain (0.30 .. 0.90 of the
 * matrix: ~0.2 s .. ~2 s to -60 dB); MIX adds it to the dry (0 .. 0.35 of the wet). Lines 1 + 3 left, 2 + 4 right.
 * Float on the FPU, in -1 .. 1; tails end in exact silence (below 1e-6, a thirtieth of an LSB, a state is 0). */
#define RV_N 4u
#define RV_L0 1031u
#define RV_L1 1153u
#define RV_L2 1301u
#define RV_L3 1489u
#define RV_A0 241u
#define RV_A1 83u
#define RV_TOTAL (RV_L0 + RV_L1 + RV_L2 + RV_L3)
#define RV_TAIL (3u * FS)        /* samples it runs on after MIX went to 0 (its lines decay to nothing) */
#define RV_FLOOR 1e-6f
static const uint16_t RV_LEN[RV_N] = {RV_L0, RV_L1, RV_L2, RV_L3};
static const uint16_t RV_BASE[RV_N] = {0, RV_L0, RV_L0 + RV_L1, RV_L0 + RV_L1 + RV_L2};
static float rv_buf[RV_TOTAL] __attribute__((section(".pool")));   /* 20 KB, zero at boot */
static float rv_ap[RV_A0 + RV_A1] __attribute__((section(".pool")));

static struct {
    uint16_t pos[RV_N], appos[2];
    float lp[RV_N];
    uint32_t tail;
} rv;

static FM1_FPU float rv_flush(float x) { return x > -RV_FLOOR && x < RV_FLOOR ? 0.0f : x; }

/* l / r (n frames, -1 .. 1): the reverb added */
static FM1_FPU __attribute__((noinline)) void fx_block(float *l, float *r, uint32_t n)
{
    float s = 0.01f * (float)prm[P_RVSIZE], g = 0.5f * (0.30f + 0.60f * s);   /* (the Hadamard's 1/2 in g) */
    float c = 0.9f - 0.75f * 0.01f * (float)prm[P_RVDAMP], mix = 0.0035f * (float)prm[P_RVMIX];
    float in_g = prm[P_RVMIX] ? 0.25f : 0.0f;
    uint32_t i, k;
    if (prm[P_RVMIX])
        rv.tail = RV_TAIL;
    if (!rv.tail)
        return;
    rv.tail = rv.tail > n ? rv.tail - n : 0u;
    for (i = 0; i < n; i++) {
        float x = in_g * (l[i] + r[i]), d[RV_N], h[RV_N], v;
        uint32_t a = rv.appos[0];
        v = rv_ap[a] - 0.7f * x;                 /* two allpasses: y = buf - g x; buf = x + g y */
        rv_ap[a] = rv_flush(x + 0.7f * v);
        rv.appos[0] = (uint16_t)(a + 1u >= RV_A0 ? 0u : a + 1u);
        x = v;
        a = rv.appos[1];
        v = rv_ap[RV_A0 + a] - 0.7f * x;
        rv_ap[RV_A0 + a] = rv_flush(x + 0.7f * v);
        rv.appos[1] = (uint16_t)(a + 1u >= RV_A1 ? 0u : a + 1u);
        x = v;
        for (k = 0; k < RV_N; k++)
            d[k] = rv_buf[RV_BASE[k] + rv.pos[k]];
        h[0] = d[0] + d[1] + d[2] + d[3];
        h[1] = d[0] - d[1] + d[2] - d[3];
        h[2] = d[0] + d[1] - d[2] - d[3];
        h[3] = d[0] - d[1] - d[2] + d[3];
        for (k = 0; k < RV_N; k++) {
            float lp = rv.lp[k] + (h[k] * g - rv.lp[k]) * c, w = (k & 1u ? -x : x) + lp;
            rv.lp[k] = rv_flush(lp);
            rv_buf[RV_BASE[k] + rv.pos[k]] = rv_flush(w);
            rv.pos[k] = (uint16_t)(rv.pos[k] + 1u >= RV_LEN[k] ? 0u : rv.pos[k] + 1u);
        }
        l[i] += mix * (d[0] + d[2]);
        r[i] += mix * (d[1] + d[3]);
    }
}

static __attribute__((noinline)) void fx_reset(void)   /* app_audio_stop: every tail silenced at once */
{
    memset(rv_buf, 0, sizeof rv_buf);
    memset(rv_ap, 0, sizeof rv_ap);
    memset(&rv, 0, sizeof rv);
}
