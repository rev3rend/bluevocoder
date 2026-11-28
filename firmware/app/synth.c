/* SPDX-License-Identifier: GPL-3.0-only
 * Copyright (C) 2026 R. Luke DuBois */
/* The test carrier (docs/SPEC.md "v0.2"): a plain sawtooth, 16 voices, played by the keys (OCT- / OCT+: the octave)
 * and by MIDI notes in (any channel); the keys also send their notes out over USB-MIDI. No envelope, no filter: a
 * note sounds while its key is down. Two things only against harshness: the saw is band-limited at its edge
 * (PolyBLEP: one reciprocal per voice per block, no divide in the sample loop) and its gain ramps over 2 ms when a
 * note starts or ends (no click). All 16 sounding: the oldest voice is taken (its ramp continues: no click).
 * Integer, in the audio ISR; the vocoder takes the sum as float. */
#define NV 16u
#define NOTE_KEY0 53u            /* note key 0 is F3 (hal/fm1_input.h fm1_in.notes) */
#define VAMP 8192                /* a voice's peak, Q15 (-12 dB, 0.25 as the vocoder sees it) */
#define RAMP_STEP 3              /* gain steps (of 256) per frame: 85 frames, ~2 ms */
#define KEY_VEL 100u             /* the keys have no velocity: MIDI out sends this */
#define OCT_MIN (-3)
#define OCT_MAX 3
enum { SRC_KEY, SRC_MIDI };

/* phase increments of C4 .. B4 (2^32 f / FS); other octaves shift */
static const uint32_t OCT4_INC[12] = {25480119u, 26995246u, 28600467u, 30301139u, 32102938u, 34011878u,
                                      36034330u, 38177043u, 40447168u, 42852281u, 45400411u, 48100060u};

typedef struct {
    uint32_t phase, inc, age;
    int32_t gain;                /* 0 .. 256, ramping to 256 (gate on) or 0 */
    uint8_t note, gate, src, key;   /* key: the note key that plays it (SRC_KEY) */
} voice_t;

static struct {
    voice_t v[NV];
    uint32_t keys;               /* the keys as the last block saw them */
    uint8_t key_note[27];        /* the note each held key sounds (the octave at its press: its off matches) */
    uint32_t age;
    volatile int8_t octave;      /* OCT- / OCT+ (ui.c) */
    volatile uint8_t stop_req;   /* app_audio_stop: every voice silent and forgotten */
    volatile uint8_t sounding;   /* voices with a gain (the screen) */
    volatile uint32_t lit;       /* the note keys whose voice sounds (their LEDs) */
} syn;

static uint32_t note_inc(uint32_t n)             /* MIDI note -> phase increment */
{
    uint32_t oct = n / 12u, inc = OCT4_INC[n % 12u];
    return oct >= 5u ? inc << (oct - 5u) : inc >> (5u - oct);
}

static __attribute__((noinline)) void note_on(uint32_t note, uint32_t src, uint32_t key)
{
    uint32_t i, best = 0;
    for (i = 0; i < NV; i++) {                   /* a free voice, else the oldest */
        if (!syn.v[i].gate && !syn.v[i].gain) {
            best = i;
            break;
        }
        if (syn.v[i].age < syn.v[best].age)
            best = i;
    }
    syn.v[best].note = (uint8_t)note;
    syn.v[best].inc = note_inc(note);
    syn.v[best].gate = 1;
    syn.v[best].src = (uint8_t)src;
    syn.v[best].key = (uint8_t)key;
    syn.v[best].age = ++syn.age;
}

static __attribute__((noinline)) void note_off(uint32_t note, uint32_t src, uint32_t key)
{
    uint32_t i;
    for (i = 0; i < NV; i++)
        if (syn.v[i].gate && syn.v[i].src == src && (src == SRC_KEY ? syn.v[i].key == key : syn.v[i].note == note))
            syn.v[i].gate = 0;
}

static __attribute__((noinline)) void all_off(int midi_only)
{
    uint32_t i;
    for (i = 0; i < NV; i++)
        if (!midi_only || syn.v[i].src == SRC_MIDI)
            syn.v[i].gate = 0;
}

static __attribute__((noinline)) void syn_midi(uint32_t pkt)   /* one channel message (any channel) */
{
    uint32_t st = (pkt >> 8) & 0xF0u, d1 = (pkt >> 16) & 0x7Fu, d2 = (pkt >> 24) & 0x7Fu;
    if (pkt == MIDI_LOST)
        all_off(1);
    else if (st == 0x90u && d2)
        note_on(d1, SRC_MIDI, 0);
    else if (st == 0x80u || st == 0x90u)
        note_off(d1, SRC_MIDI, 0);
    else if (st == 0xB0u && (d1 == 123u || d1 == 120u))   /* all notes off, all sound off */
        all_off(0);
}

static __attribute__((noinline)) void syn_keys(uint32_t keys)  /* the keys' edges: notes and MIDI out */
{
    uint32_t down = keys & ~syn.keys, up = syn.keys & ~keys, k;
    syn.keys = keys;
    while (up) {
        k = (uint32_t)__builtin_ctz(up);
        up &= up - 1u;
        note_off(0, SRC_KEY, k);
        midi_out(0x80, syn.key_note[k], 0);
    }
    while (down) {
        int32_t note;
        k = (uint32_t)__builtin_ctz(down);
        down &= down - 1u;
        note = (int32_t)(NOTE_KEY0 + k) + 12 * syn.octave;
        note = note < 0 ? 0 : note > 127 ? 127 : note;
        syn.key_note[k] = (uint8_t)note;
        note_on((uint32_t)note, SRC_KEY, k);
        midi_out(0x90, (uint32_t)note, KEY_VEL);
    }
}

static __attribute__((noinline)) void syn_stop(void)
{
    uint32_t i;
    syn.stop_req = 0;
    for (i = 0; i < NV; i++)
        syn.v[i].gate = 0, syn.v[i].gain = 0;
    syn.keys = fm1_in.notes;                     /* a key still held plays again only when pressed again */
}

/* one voice, n frames, added into o[]: the saw with PolyBLEP at its edge, the gain ramping to its target */
static void voice_render(voice_t *v, int32_t *o, uint32_t n)
{
    uint32_t i, dt = v->inc >> 16, rinv = dt ? 0x80000000u / dt : 0;   /* the block's one divide */
    int32_t target = v->gate ? 256 : 0, g = v->gain;
    for (i = 0; i < n; i++) {
        uint32_t t = v->phase >> 16;
        int32_t s = (int32_t)t - 32768, x;
        if (t < dt) {                            /* just after the edge: x = t / dt in Q15 */
            x = (int32_t)(t * rinv >> 16);
            s -= x + x - (x * x >> 15) - 32768;
        } else if (t > 65535u - dt) {            /* just before it: x = (t - 1) / dt, -1 .. 0 */
            x = (int32_t)((int64_t)((int32_t)t - 65536) * (int64_t)rinv >> 16);
            s -= (x * x >> 15) + x + x + 32768;
        }
        if (g != target)
            g += g < target ? (g + RAMP_STEP > target ? target - g : RAMP_STEP)
                            : (g - RAMP_STEP < target ? target - g : -RAMP_STEP);
        o[i] += (s * VAMP >> 15) * g >> 8;
        v->phase += v->inc;
    }
    v->gain = g;
}

/* n frames of the carrier (mono, Q15 scale, not saturated: 16 voices reach 4 x full scale) into o[] */
static void syn_block(int32_t *o, uint32_t n)
{
    uint32_t i, lit = 0, on = 0;
    if (syn.stop_req)
        syn_stop();
    if (fm1_in.notes != syn.keys)
        syn_keys(fm1_in.notes);
    for (i = 0; i < n; i++)
        o[i] = 0;
    for (i = 0; i < NV; i++)
        if (syn.v[i].gate || syn.v[i].gain) {
            voice_render(&syn.v[i], o, n);
            on++;
            if (syn.v[i].src == SRC_KEY && syn.v[i].gate)
                lit |= 1u << syn.v[i].key;
        }
    syn.sounding = (uint8_t)on;
    syn.lit = lit;
}
