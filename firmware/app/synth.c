/* SPDX-License-Identifier: GPL-3.0-only
 * Copyright (C) 2026 R. Luke DuBois */
/* The carrier synth (docs/SPEC.md "v0.3"): 6 voices, each two oscillators -> a 2-pole non-resonant low-pass -> an
 * amplifier; one ADSR setting (a running envelope per voice), one LFO. The notes come from the keys (the octave at the
 * press), MIDI notes in (any channel), hold and the arpeggiator (seq.c); the oldest voice is taken when all 6 sound.
 *
 *   oscillator  one band-limited pulse u (PolyBLEP at both edges), high for the first w of the cycle, w = 1 - SHAPE
 *               (kept within 2 .. 98 %). The pulse side is -u (high for SHAPE of the cycle: SHAPE is the width); the
 *               saw side is u's zero-mean form integrated (leaky) and scaled to +-1: it rises for w and falls for
 *               1 - w, so SHAPE 0 is a rising saw, 0.5 a triangle, 1 a falling saw, all alias-free (the integral of a
 *               band-limited pulse). WAVE crossfades saw side (0) to pulse side (1).
 *   oscillator 2 the same controls, at oscillator 1's pitch x 2^(COARSE / 12 + FINE / 1200); MIX 0 osc 1 .. 1 osc 2
 *   filter      Percolator's one-knob filter, per voice: FILTER 0 .. 0.5 a low-pass (199 Hz .. 18 kHz), 0.5 off, 0.5 ..
 *               1 a high-pass (20 Hz .. 5.1 kHz); a state-variable filter (TPT), Q 0.707 (no resonance), its cutoff
 *               moved in octaves by KEY TRACK x (note - 60) / 12 + ENV x 6 x the envelope + LFO x 3 x the LFO (in
 *               either mode: the envelope opens a low-pass and thins a high-pass), set per block
 *   ADSR        exponential segments (attack aims past 1 and stops there), per block with a linear ramp across it
 *   LFO         one, free-running: sine, saw up, saw down, triangle, square, random (sample and hold); vibrato on
 *               both oscillators (+-1 semitone at 1), the filter, and VCA: the amplifier = envelope x (1 - VCA + VCA x
 *               the LFO 0 .. 1)
 * Float on the FPU (FM1_FPU on everything an ISR runs here). The parameters come from prm[] (params.c), mapped here,
 * once a block. */
#define NV 6u                    /* (8 overran the render with the vocoder: above 80 % CPU, 2026-11-28) */
#define NOTE_KEY0 53u            /* note key 0 is F3 (hal/fm1_input.h fm1_in.notes) */
#define KEY_VEL 100u             /* the keys have no velocity: they play (and send) this; a voice's level x vel / 100 */
#define VLEVEL 0.25f             /* a voice's level into the vocoder (the v0.2 saw's: -12 dB) */
#define SY_FS 44100.0f
#define LEAK 0.9999f             /* the saw side's integrator: a 0.23 s leak (its DC), far below the lowest note */
#define ENV_END 0.0001f          /* a released envelope below this ends: the voice is free */
#define W_MIN 0.02f
enum { VS_IDLE, VS_ATK, VS_DEC, VS_REL };

/* phase increments of C4 .. B4 (2^32 f / FS); other octaves shift */
static const uint32_t OCT4_INC[12] = {25480119u, 26995246u, 28600467u, 30301139u, 32102938u, 34011878u,
                                      36034330u, 38177043u, 40447168u, 42852281u, 45400411u, 48100060u};

typedef struct {
    uint32_t ph1, ph2;           /* the oscillators' phases */
    float c1, c2;                /* their integrators (the saw side) */
    float env;                   /* the envelope, 0 .. 1 */
    uint8_t fresh;               /* started from silence: the integrators to their cycle's start (voice_render) */
    uint8_t vel;                 /* its note's velocity (the keys: 100), the level x vel / 100 */
    float ic1, ic2;              /* the filter's states */
    uint32_t age;
    uint8_t note, stage;
    uint16_t cw;                 /* COMB: its delay line's write index */
} voice_t;

/* COMB (1.3): a delay line a voice, 2048 samples (down to ~22 Hz; the pool, zero at boot) */
#define SC_LEN 2048u
static float syn_comb[NV][SC_LEN] __attribute__((section(".pool")));
enum { SRC_OSC, SRC_SINE, SRC_COMB, SRC_NONE };  /* what a voice sounds: its oscillators, a sine, a comb on the voice;
                                                  * nothing (LPC, PSOLA: resyn.c sounds the notes, the envelopes run) */

static struct {
    voice_t v[NV];
    uint32_t age;
    uint32_t keys;               /* the keys as the last block saw them */
    uint8_t key_note[27];        /* the note each held key sounds (the octave at its press: its off matches) */
    uint32_t keyset[4], midiset[4];   /* the notes held: by the keys, by MIDI in */
    uint8_t vel[128];            /* each note's velocity, as its note-on set it (the keys: KEY_VEL) */
    float lfo_ph, lfo_sh;        /* the LFO: its phase (0 .. 1), the random value it holds */
    uint32_t rng;
    float nenv;                  /* COMB: the voice's follower (NOISE into the combs) */
    float vib_now, vca_now;      /* this block's vibrato (a pitch ratio) and LFO level (VCA): resyn.c's notes */
    volatile uint8_t stop_req;   /* app_audio_stop: every voice silent and forgotten */
    volatile uint8_t sounding;   /* voices with an envelope (the screen) */
    volatile uint8_t pc_req;     /* a Program Change in: 1 + its program, for the main loop (ui.c: a carrier preset) */
    volatile uint32_t lit;       /* the note keys that sound (their LEDs) */
} syn = {.rng = 0x2545F491u};

/* ------------------------------------------------------------ float helpers (FPU) --- */
static FM1_FPU float sy_exp2(float x)            /* 2^x, -24 < x < 24: no libm */
{
    int32_t n = (int32_t)(x < 0.0f ? x - 1.0f : x);
    float f = x - (float)n, p = 1.0f + f * (0.6931472f + f * (0.2402265f + f * (0.0555041f + f * 0.0096181f)));
    for (; n > 0; n--)
        p *= 2.0f;
    for (; n < 0; n++)
        p *= 0.5f;
    return p;
}

/* PolyBLEP: the step's correction near t = 0 (t in 0 .. 1; rdt = 1 / dt, once a block: no divide per sample) */
#define SY_HOT __attribute__((always_inline)) inline   /* the per-sample helpers: -Os would leave them as calls */

static FM1_FPU SY_HOT float sy_blep(float t, float dt, float rdt)
{
    if (t < dt) {
        t *= rdt;
        return t + t - t * t - 1.0f;
    }
    if (t > 1.0f - dt) {
        t = (t - 1.0f) * rdt;
        return t * t + t + t + 1.0f;
    }
    return 0.0f;
}

/* a per-block multiplier for a time knob: exp(-32 / (tau FS)) = 2^(-32 x 1.4427 x k / (t FS)), tau = t / k. Decay and
 * release: k = 4 (-35 dB in t). Attack: k = ln 6 = 1.79 (aiming at 1.2 from 0, it reaches 1 in t) */
static FM1_FPU float sy_time_mult(uint32_t v, float lo_s, float log2_span, float k)
{
    float t = lo_s * sy_exp2(log2_span * 0.01f * (float)v);   /* seconds */
    return sy_exp2(-46.1664f * k / (t * SY_FS));
}

static FM1_FPU float sy_lfo(float ph, uint32_t shape)   /* the LFO's value, -1 .. 1 */
{
    float x;
    switch (shape) {
    case 1: return 2.0f * ph - 1.0f;             /* saw up */
    case 2: return 1.0f - 2.0f * ph;             /* saw down */
    case 3: return ph < 0.5f ? 4.0f * ph - 1.0f : 3.0f - 4.0f * ph;   /* triangle */
    case 4: return ph < 0.5f ? 1.0f : -1.0f;     /* square */
    case 5: return syn.lfo_sh;                   /* random: held for the cycle */
    default:                                     /* sine: a parabola per half, refined (|error| < 0.1 %) */
        x = ph < 0.5f ? 16.0f * ph * (0.5f - ph) : -16.0f * (ph - 0.5f) * (1.0f - ph);
        return x * (0.775f + 0.225f * (x < 0.0f ? -x : x));
    }
}

/* ------------------------------------------------------------ notes --- */
static uint32_t note_inc(uint32_t n)             /* MIDI note -> phase increment */
{
    uint32_t oct = n / 12u, inc = OCT4_INC[n % 12u];
    return oct >= 5u ? inc << (oct - 5u) : inc >> (5u - oct);
}

static __attribute__((noinline)) void voice_on(uint32_t note)
{
    uint32_t i, best = 0;
    for (i = 0; i < NV; i++)                     /* sounding already (a retrigger): its attack again */
        if (syn.v[i].stage != VS_IDLE && syn.v[i].note == note) {
            syn.v[i].stage = VS_ATK;
            syn.v[i].vel = syn.vel[note] ? syn.vel[note] : KEY_VEL;
            syn.v[i].age = ++syn.age;
            return;
        }
    for (i = 0; i < NV; i++) {                   /* a free voice, else the oldest (its envelope goes on: no click) */
        if (syn.v[i].stage == VS_IDLE) {
            best = i;
            break;
        }
        if (syn.v[i].age < syn.v[best].age)
            best = i;
    }
    if (syn.v[best].stage == VS_IDLE) {          /* from silence: the oscillators from their cycle's start */
        syn.v[best].ph1 = syn.v[best].ph2 = 0;
        syn.v[best].c1 = syn.v[best].c2 = 0.0f;
        syn.v[best].ic1 = syn.v[best].ic2 = 0.0f;
        syn.v[best].env = 0.0f;
        syn.v[best].fresh = 1;
    }
    syn.v[best].note = (uint8_t)note;
    syn.v[best].vel = syn.vel[note] ? syn.vel[note] : KEY_VEL;
    syn.v[best].stage = VS_ATK;
    syn.v[best].age = ++syn.age;
}

static __attribute__((noinline)) void voice_off(uint32_t note)
{
    uint32_t i;
    for (i = 0; i < NV; i++)
        if ((syn.v[i].stage == VS_ATK || syn.v[i].stage == VS_DEC) && syn.v[i].note == note)
            syn.v[i].stage = VS_REL;
}

/* a CC on the channel: a parameter (PRM_CC, 0..127 onto its range), a switch (>= 64 on), all notes / sound off */
static __attribute__((noinline)) void syn_cc(uint32_t d1, uint32_t d2)
{
    uint32_t id, w;
    if (d1 == 123u || d1 == 120u) {
        for (w = 0; w < 4u; w++)
            syn.midiset[w] = syn.keyset[w] = arp.latched[w] = 0;
        return;
    }
    if (d1 == CC_FREEZE) {
        vc.freeze = d2 >= 64u;
        return;
    }
    if (d1 == CC_ARP) {
        arp.on = d2 >= 64u;
        return;
    }
    if (d1 == CC_HOLD) {
        arp.hold = d2 >= 64u;
        return;
    }
    for (id = 0; id < NPRM; id++)
        if (PRM_CC[id] == d1) {
            prm[id] = (uint8_t)prm_from_cc(id, d2);
            return;
        }
}

/* one message: real-time (any channel: clock, start, continue, stop); a channel message on the MIDI page's channel
 * (OMNI: any): notes with their velocity, CCs */
static __attribute__((noinline)) void syn_midi(uint32_t pkt)
{
    uint32_t st = (pkt >> 8) & 0xF0u, ch = (pkt >> 8) & 0x0Fu, d1 = (pkt >> 16) & 0x7Fu, d2 = (pkt >> 24) & 0x7Fu, w;
    if (pkt == MIDI_LOST) {
        for (w = 0; w < 4u; w++)
            syn.midiset[w] = 0;
        return;
    }
    if ((pkt & 0xFu) == 0xFu && ((pkt >> 8) & 0xFFu) >= 0xF8u) {
        seq_rt((pkt >> 8) & 0xFFu);
        return;
    }
    if (prm[P_MCHAN] && ch != prm[P_MCHAN] - 1u)
        return;
    if (st == 0x90u && d2) {
        syn.vel[d1] = (uint8_t)d2;
        seq_bit(syn.midiset, d1);
    } else if (st == 0x80u || st == 0x90u)
        syn.midiset[d1 >> 5] &= ~(1u << (d1 & 31u));
    else if (st == 0xB0u)
        syn_cc(d1, d2);
    else if (st == 0xC0u)                        /* a carrier preset (presets.c), loaded by the main loop */
        syn.pc_req = (uint8_t)(d1 + 1u);
}

static __attribute__((noinline)) void syn_keys(uint32_t keys)  /* the keys' edges -> keyset (the octave at the press) */
{
    uint32_t down = keys & ~syn.keys, up = syn.keys & ~keys, k;
    syn.keys = keys;
    while (up) {
        uint32_t n;
        k = (uint32_t)__builtin_ctz(up);
        up &= up - 1u;
        n = syn.key_note[k];
        syn.keyset[n >> 5] &= ~(1u << (n & 31u));
    }
    while (down) {
        int32_t note;
        k = (uint32_t)__builtin_ctz(down);
        down &= down - 1u;
        note = (int32_t)(NOTE_KEY0 + k) + 12 * ((int32_t)prm[P_OCT] - 3);
        note = note < 0 ? 0 : note > 127 ? 127 : note;
        syn.key_note[k] = (uint8_t)note;
        syn.vel[note] = KEY_VEL;
        seq_bit(syn.keyset, (uint32_t)note);
    }
}

static __attribute__((noinline)) void syn_stop(void)
{
    uint32_t i;
    syn.stop_req = 0;
    for (i = 0; i < NV; i++)
        syn.v[i].stage = VS_IDLE, syn.v[i].env = 0.0f;
    for (i = 0; i < 4u; i++)
        syn.midiset[i] = syn.keyset[i] = arp.latched[i] = 0;
    syn.keys = fm1_in.notes;                     /* a key still held plays again only when pressed again */
    syn.sounding = 0;                            /* (the screen, the LEDs: syn_block may not run, INPUT EXTERNAL) */
    syn.lit = 0;
}

/* the notes: keys, MIDI, hold, the arp -> the voices' gates, MIDI out */
static __attribute__((noinline)) void syn_notes(uint32_t n)
{
    uint32_t phys[4], in[4], want[4], out[4], w, i;
    if (fm1_in.notes != syn.keys)
        syn_keys(fm1_in.notes);
    for (w = 0; w < 4u; w++)
        phys[w] = syn.keyset[w] | syn.midiset[w];
    seq_hold(phys, in);
    if (arp.on)
        arp_block(in, want, n);
    else {
        for (w = 0; w < 4u; w++)
            want[w] = in[w];
        arp.note = -1;
        arp.note_pub = -1;
    }
    for (i = 0; i < NV; i++) {                   /* gates off for the notes no longer wanted */
        uint32_t nt = syn.v[i].note;
        if ((syn.v[i].stage == VS_ATK || syn.v[i].stage == VS_DEC) && !((want[nt >> 5] >> (nt & 31u)) & 1u))
            voice_off(nt);
    }
    for (w = 0; w < 4u; w++) {                   /* and on for the new ones */
        uint32_t bits = want[w];
        while (bits) {
            uint32_t b = (uint32_t)__builtin_ctz(bits), nt = (w << 5) + b, on = 0;
            bits &= bits - 1u;
            for (i = 0; i < NV; i++)
                on |= (syn.v[i].stage == VS_ATK || syn.v[i].stage == VS_DEC) && syn.v[i].note == nt;
            if (!on)
                voice_on(nt);
        }
    }
    for (w = 0; w < 4u; w++)                     /* MIDI out: the panel's notes, or the arp's (MIDI's not echoed) */
        out[w] = arp.on ? want[w] : want[w] & ~(syn.midiset[w] & ~syn.keyset[w] & ~arp.latched[w]);
    seq_out(out);
}

/* ------------------------------------------------------------ the voices (FPU) --- */
typedef struct {                 /* a block's settings, mapped once from prm[] */
    float w1, w2;                /* the pulses' widths w = 1 - SHAPE (2 .. 98 %) */
    float wv1, wv2;              /* WAVE: saw side 0 .. pulse side 1 */
    float mix, ratio2, vib, base_oct, keyt, fenv, flfo, vca, sus, m_atk, m_dec, m_rel, lfo;
    uint32_t fmode;              /* the filter: 0 off, 1 low-pass, 2 high-pass */
    uint32_t src;                /* SRC_*: ALGORITHM RINGSINE a sine, COMB a comb (vocoder.c) */
    float fb;                    /* COMB: the feedback, 0 .. 0.999 (RES) */
    float noise;                 /* COMB: NOISE's amount into the combs */
} syn_set_t;

/* one oscillator, one sample: the pulse (PolyBLEP at its edges) and its integral; WAVE crossfades */
static FM1_FPU SY_HOT float osc_tick(uint32_t *ph, float *c, uint32_t inc, float w, float wave, float norm, float dt,
                                     float rdt)
{
    float t = (float)(*ph >> 8) * (1.0f / 16777216.0f), u, t2, tri;
    u = t < w ? 1.0f : -1.0f;
    u += sy_blep(t, dt, rdt);                    /* the rising edge at 0 */
    t2 = t - w;
    if (t2 < 0.0f)
        t2 += 1.0f;
    u -= sy_blep(t2, dt, rdt);                   /* the falling edge at w */
    *c = (*c + (0.5f * (u + 1.0f) - w) * dt) * LEAK;   /* the zero-mean pulse, integrated */
    tri = *c * norm;
    *ph += inc;
    return tri + wave * (-u - tri);
}

/* an oscillator from silence: in the middle of its longer straight segment, where the integral is 0 by symmetry and
 * far from both edges (at phase 0 the band-limiting of a narrow segment makes the integral's true value unknown: a
 * DC step that drains through the leak, a thump), half a sample's step back (the integrator steps before it is
 * read). Measured (python, the same code): the first cycles' mean within 2 % of the swing, 87 Hz .. 2.8 kHz */
static FM1_FPU void osc_start(uint32_t *ph, float *c, float w, float dt)
{
    float t;
    if (w >= 0.5f) {
        t = 0.5f * w;
        *c = -0.5f * (1.0f - w) * dt;
    } else {
        t = w + 0.5f * (1.0f - w);
        *c = 0.5f * w * dt;
    }
    *ph = (uint32_t)(t * 16777216.0f) << 8;
}

/* RINGSINE: sin(2 pi phase), a parabola refined (within 0.1 %) */
static FM1_FPU SY_HOT float sy_sine(uint32_t ph)
{
    float t = (float)(int32_t)ph * (1.0f / 2147483648.0f), y = 4.0f * t * (1.0f - (t < 0.0f ? -t : t));
    return 0.225f * (y * (y < 0.0f ? -y : y) - y) + y;   /* (t 0 .. 1: 0 .. pi; -1 .. 0: pi .. 2 pi) */
}

static FM1_FPU void voice_render(voice_t *v, const syn_set_t *s, float *o, uint32_t n, const float *in)
{
    float e0 = v->env, e1, de, f_oct, f, g, a1, a2, a3, x, gain0, dt1, dt2, r1, r2;
    float w1 = s->w1, w2 = s->w2, n1, n2;
    uint32_t i, inc1, inc2;
    /* the envelope's block: attack towards 1.2 (stops at 1), decay towards SUSTAIN, release towards 0 */
    if (v->stage == VS_ATK) {
        e1 = 1.2f + (e0 - 1.2f) * s->m_atk;
        if (e1 >= 1.0f)
            e1 = 1.0f, v->stage = VS_DEC;
    } else if (v->stage == VS_DEC)
        e1 = s->sus + (e0 - s->sus) * s->m_dec;
    else {
        e1 = e0 * s->m_rel;
        if (e1 < ENV_END)
            e1 = 0.0f, v->stage = VS_IDLE;
    }
    de = (e1 - e0) * (1.0f / (float)CTL);
    if (s->src == SRC_NONE) {                    /* LPC, PSOLA: the envelope alone (resyn.c reads it) */
        v->env = e1;
        (void)o, (void)in;
        return;
    }
    /* pitch: the note, vibrato; oscillator 2 at its ratio (kept below ~0.45 FS) */
    {
        float p = (float)note_inc(v->note) * s->vib, p2 = p * s->ratio2, lim = 0.45f * 4294967296.0f;
        p = p > lim ? lim : p;
        p2 = p2 > lim ? lim : p2;
        inc1 = (uint32_t)p;
        inc2 = (uint32_t)p2;
        dt1 = p * (1.0f / 4294967296.0f);
        dt2 = p2 * (1.0f / 4294967296.0f);
    }
    dt1 = dt1 < 1e-7f ? 1e-7f : dt1;
    dt2 = dt2 < 1e-7f ? 1e-7f : dt2;
    r1 = 1.0f / dt1;
    r2 = 1.0f / dt2;
    n1 = 2.0f / (w1 * (1.0f - w1));              /* the integral's swing w (1 - w) / 2 each way -> +-1 */
    n2 = 2.0f / (w2 * (1.0f - w2));
    if (v->fresh) {                              /* from silence: osc_start (no DC step at the note's start) */
        v->fresh = 0;
        osc_start(&v->ph1, &v->c1, w1, dt1);
        osc_start(&v->ph2, &v->c2, w2, dt2);
        if (s->src == SRC_COMB) {                /* (a comb from silence: nothing of the last note's) */
            uint32_t k;
            float *d = syn_comb[v - syn.v];
            for (k = 0; k < SC_LEN; k++)
                d[k] = 0.0f;
        }
    }
    /* the filter: cutoff in octaves above 20 Hz, its coefficients (TPT state-variable, k = 1 / Q = sqrt 2) */
    f_oct = s->base_oct + s->keyt * ((float)v->note - 60.0f) * (1.0f / 12.0f) + s->fenv * 6.0f * e0 +
            s->flfo * 3.0f * s->lfo;
    f_oct = f_oct < 0.0f ? 0.0f : f_oct > 9.81f ? 9.81f : f_oct;   /* (20 Hz .. 18 kHz) */
    f = 20.0f * sy_exp2(f_oct);
    x = 3.14159265f * f / SY_FS;                 /* g = tan(x): a Pade fit, < 1 % to 18 kHz */
    g = x * (15.0f - x * x) / (15.0f - 6.0f * x * x);
    a1 = 1.0f / (1.0f + g * (g + 1.41421356f));
    a2 = g * a1;
    a3 = g * a2;
    gain0 = VLEVEL * (1.0f - s->vca + s->vca * 0.5f * (s->lfo + 1.0f)) * 0.01f * (float)v->vel;   /* (vel 100 = 1) */
    if (s->src == SRC_COMB) {                    /* COMB: y = x + fb y[n - D], D the note's period (its vibrato too) */
        float *d = syn_comb[v - syn.v], per = 1.0f / dt1, fb = s->fb, norm = vc_sqrt(1.0f - fb * fb);
        uint32_t w = v->cw;
        per = per < 2.0f ? 2.0f : per > (float)(SC_LEN - 2u) ? (float)(SC_LEN - 2u) : per;
        for (i = 0; i < n; i++) {
            float rp = (float)w - per, fr, y, v1, v2, v3;
            uint32_t r0;
            if (rp < 0.0f)
                rp += (float)SC_LEN;
            r0 = (uint32_t)rp;
            fr = rp - (float)r0;
            y = d[r0 & (SC_LEN - 1u)];
            y = in[i] + fb * (y + fr * (d[(r0 + 1u) & (SC_LEN - 1u)] - y));
            d[w] = y;
            w = (w + 1u) & (SC_LEN - 1u);
            y *= norm;                           /* (its power gain 1 / (1 - fb^2): the voice's level kept on average;
                                                  * 1.3's first build x (1 - fb): its peaks at 1, the whole far quieter) */
            if (s->fmode) {
                v3 = y - v->ic2;
                v1 = a1 * v->ic1 + a2 * v3;
                v2 = v->ic2 + a2 * v->ic1 + a3 * v3;
                v->ic1 = 2.0f * v1 - v->ic1;
                v->ic2 = 2.0f * v2 - v->ic2;
                y = s->fmode == 1u ? v2 : y - 1.41421356f * v1 - v2;
            }
            e0 += de;
            o[i] += y * e0 * gain0 * 4.0f;       /* (x 4: VLEVEL is the oscillators' level, the voice is ~1) */
        }
        v->cw = (uint16_t)w;
        n = 0;                                   /* (the loop below has nothing left to do) */
    }
    if (s->src == SRC_SINE) {                    /* RINGSINE: oscillator 1's pitch as a sine (the filter, the rest) */
        for (i = 0; i < n; i++) {
            float y = sy_sine(v->ph1), v1, v2, v3;
            v->ph1 += inc1;
            if (s->fmode) {
                v3 = y - v->ic2;
                v1 = a1 * v->ic1 + a2 * v3;
                v2 = v->ic2 + a2 * v->ic1 + a3 * v3;
                v->ic1 = 2.0f * v1 - v->ic1;
                v->ic2 = 2.0f * v2 - v->ic2;
                y = s->fmode == 1u ? v2 : y - 1.41421356f * v1 - v2;
            }
            e0 += de;
            o[i] += y * e0 * gain0;
        }
        n = 0;
    }
    for (i = 0; i < n; i++) {                    /* the oscillators (1.0's loop) */
        float o1 = osc_tick(&v->ph1, &v->c1, inc1, w1, s->wv1, n1, dt1, r1);
        float o2 = osc_tick(&v->ph2, &v->c2, inc2, w2, s->wv2, n2, dt2, r2);
        float y = o1 + s->mix * (o2 - o1), v1, v2, v3;
        if (s->fmode) {                          /* the filter: low-pass v2, high-pass y - k v1 - v2 */
            v3 = y - v->ic2;
            v1 = a1 * v->ic1 + a2 * v3;
            v2 = v->ic2 + a2 * v->ic1 + a3 * v3;
            v->ic1 = 2.0f * v1 - v->ic1;
            v->ic2 = 2.0f * v2 - v->ic2;
            y = s->fmode == 1u ? v2 : y - 1.41421356f * v1 - v2;
        }
        e0 += de;
        o[i] += y * e0 * gain0;
    }
    if (!s->fmode)
        v->ic1 = v->ic2 = 0.0f;
    v->env = e1;
    if (v->stage == VS_IDLE)
        v->ic1 = v->ic2 = 0.0f;
}

/* the block's settings from prm[]; the LFO one block on */
static FM1_FPU void syn_settings(syn_set_t *s, uint32_t n)
{
    uint32_t shape = prm[P_LSHAPE], sync = prm[P_LSYNC];
    if (arp.lfo_restart) {                       /* a start (PLAY, MIDI Start): a synced LFO from its cycle's top */
        arp.lfo_restart = 0;
        if (sync)
            syn.lfo_ph = 0.0f;
    }
    if (sync && sync < 13u) {                    /* SYNC: a cycle of LSYNC_Q12 / 12 quarters of the tempo now */
        float tick = (float)seq_tick_q8() * (1.0f / 256.0f);   /* samples a MIDI clock tick (24 a quarter) */
        syn.lfo_ph += (float)n / ((float)LSYNC_Q12[sync] * 2.0f * tick);   /* (q12 / 12 x 24 ticks) */
    } else {
        float rate = 0.05f * sy_exp2(8.644f * 0.01f * (float)prm[P_LRATE]);   /* 0.05 .. 20 Hz */
        syn.lfo_ph += rate * (float)n * (1.0f / SY_FS);
    }
    if (syn.lfo_ph >= 1.0f) {                    /* a new cycle: the random shape's next value */
        syn.lfo_ph -= 1.0f;
        syn.rng = syn.rng * 1664525u + 1013904223u;
        syn.lfo_sh = (float)(int32_t)syn.rng * (1.0f / 2147483648.0f);
    }
    s->lfo = sy_lfo(syn.lfo_ph, shape);
    s->w1 = 1.0f - 0.01f * (float)prm[P_S1];
    s->w2 = 1.0f - 0.01f * (float)prm[P_S2];
    s->w1 = s->w1 < W_MIN ? W_MIN : s->w1 > 1.0f - W_MIN ? 1.0f - W_MIN : s->w1;
    s->w2 = s->w2 < W_MIN ? W_MIN : s->w2 > 1.0f - W_MIN ? 1.0f - W_MIN : s->w2;
    s->wv1 = 0.01f * (float)prm[P_W1];
    s->wv2 = 0.01f * (float)prm[P_W2];
    s->mix = 0.01f * (float)prm[P_MIX];
    s->ratio2 = sy_exp2(((float)prm[P_COARSE] - 24.0f) * (1.0f / 12.0f) + ((float)prm[P_FINE] - 50.0f) * (1.0f / 1200.0f));
    s->vib = sy_exp2(0.01f * (float)prm[P_VIB] * s->lfo * (1.0f / 12.0f));   /* +-1 semitone at 1 */
    {   /* FILTER: below the middle a low-pass (log2 18000 / 20 = 9.814, down 6.5 octaves), above a high-pass (up 8) */
        uint32_t f = prm[P_CUT];
        s->fmode = f == 50u ? 0u : f < 50u ? 1u : 2u;
        s->base_oct = f < 50u ? 9.814f - 6.5f * 0.02f * (float)(50u - f) : 8.0f * 0.02f * (float)(f - 50u);
    }
    s->keyt = 0.01f * (float)prm[P_KEYT];
    s->fenv = 0.01f * (float)prm[P_FENV];
    s->flfo = 0.01f * (float)prm[P_FLFO];
    s->vca = 0.01f * (float)prm[P_VCA];
    s->sus = 0.01f * (float)prm[P_SUS];
    s->m_atk = sy_time_mult(prm[P_ATK], 0.001f, 12.288f, 1.7918f);   /* 1 ms .. 5 s, to the peak */
    s->m_dec = sy_time_mult(prm[P_DEC], 0.001f, 12.288f, 4.0f);
    s->m_rel = sy_time_mult(prm[P_REL], 0.001f, 12.966f, 4.0f);      /* 1 ms .. 8 s */
    s->src = algo_now() == AL_RINGSINE ? SRC_SINE : algo_now() == AL_COMB ? SRC_COMB :
             algo_now() >= AL_LPC ? SRC_NONE : SRC_OSC;
    syn.vib_now = s->vib;
    syn.vca_now = 1.0f - s->vca + s->vca * 0.5f * (s->lfo + 1.0f);
    {   /* COMB: RES is the feedback, 0.999 x its fourth root (1.6; the author: "logarithmic scaling so that it
         * resonates faster ... if the knob reads 0.5, it should probably be 0.84"): 0.25 -> 0.71, 0.5 -> 0.84, 1 -> 0.999 */
        float r = 0.01f * (float)(prm[P_RES] > 100u ? 100u : prm[P_RES]);
        s->fb = 0.999f * vc_sqrt(vc_sqrt(r));
    }
    s->noise = 0.01f * (float)prm[P_NOISE];      /* COMB: NOISE into the combs, following the voice's level */
}

/* n frames of the carrier (float, about -1 .. 1) into o[]: the notes, then the voices (in: the voice, COMB's input) */
static FM1_FPU __attribute__((noinline)) void syn_block(float *o, uint32_t n, const float *in)
{
    syn_set_t s;
    uint32_t i, on = 0, lit = 0;
    if (syn.stop_req)
        syn_stop();
    syn_notes(n);
    syn_settings(&s, n);
    if (s.src == SRC_COMB) {                     /* the combs' input: the voice, and NOISE following its level (a
                                                  * follower up 10, down 400 samples, as the vocoder's noise) */
        static float xin[CTL];
        for (i = 0; i < n; i++) {
            float a = in[i] < 0.0f ? -in[i] : in[i];
            syn.nenv += (a > syn.nenv ? 0.1f : 0.0025f) * (a - syn.nenv);
            syn.rng = syn.rng * 1664525u + 1013904223u;
            xin[i] = in[i] + s.noise * syn.nenv * (float)(int32_t)syn.rng * (1.0f / 2147483648.0f);
        }
        in = xin;
    }
    for (i = 0; i < n; i++)
        o[i] = 0.0f;
    for (i = 0; i < NV; i++)
        if (syn.v[i].stage != VS_IDLE) {
            voice_render(&syn.v[i], &s, o, n, in);
            on++;
        }
    for (i = 0; i < 27u; i++) {                  /* the keys whose note sounds (their LEDs) */
        uint32_t nt = syn.key_note[i], k;
        if (!((syn.keys >> i) & 1u) && !arp.hold)
            continue;
        for (k = 0; k < NV; k++)
            if (syn.v[k].stage != VS_IDLE && syn.v[k].stage != VS_REL && syn.v[k].note == nt && ((syn.keys >> i) & 1u))
                lit |= 1u << i;
    }
    syn.sounding = (uint8_t)on;
    syn.lit = lit;
}
