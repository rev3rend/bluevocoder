/* SPDX-License-Identifier: GPL-3.0-only
 * Copyright (C) 2026 R. Luke DuBois */
/* The audio ISR's part (docs/SPEC.md "Sound"): the keys and MIDI in, the test synth (a stand-in for the carrier:
 * 4 voices of a band-limited saw, a one-pole low-pass and an AR envelope), the USB input after its mode and gain,
 * the mix, the MASTER level, the meters, and the stream that goes to the host (the synth plus the latency ping:
 * never the received input, or a host that loops it back would feed it round for ever).
 *
 * Per block (32 frames): requests from the main loop, MIDI, the keys' edges, each voice's envelope target; then the
 * per-sample loop. No divides in it (one reciprocal per voice per block, for the saw's PolyBLEP), the dB, filter
 * and release values from build/gen/bv_tables.h. */
#define NV 4u
#define NOTE_KEY0 53u            /* note key 0 is F3 (hal/fm1_input.h fm1_in.notes) */
#define VAMP 12000               /* a voice's peak, Q15 (~ -9 dB, as the kit's start app): four at once fit at the
                                  * default level (-6 dB); louder chords saturate and count as clips */
#define ATT_STEP 4681            /* attack per block, of 32767: 7 blocks, ~5 ms */
#define ENV_FLOOR 8              /* a released envelope below this ends: exact silence, the voice is free */
#define KEY_VEL 100u             /* the keys have no velocity: MIDI out sends this */
enum { SRC_KEY, SRC_MIDI };
#define IABS(x) ((x) < 0 ? -(x) : (x))
enum { PK_INL, PK_INR, PK_SYN, PK_OUTL, PK_OUTR, NPK };

/* phase increments of C4 .. B4 (2^32 f / FS); other octaves shift */
static const uint32_t OCT4_INC[12] = {25480119u, 26995246u, 28600467u, 30301139u, 32102938u, 34011878u,
                                      36034330u, 38177043u, 40447168u, 42852281u, 45400411u, 48100060u};

typedef struct {
    uint32_t phase, inc, age;
    int32_t env;                 /* Q15, 0 = free (with gate 0) */
    int32_t lp;                  /* the low-pass state, Q15 */
    uint8_t note, gate, src, key;   /* key: the note key that plays it (SRC_KEY) */
} voice_t;

static struct {
    voice_t v[NV];
    uint32_t t;                  /* frames since boot: the ping's clock */
    uint32_t keys;               /* the keys as the last block saw them */
    uint8_t key_note[27];        /* the note each held key sounds (the octave at its press: its off matches) */
    uint32_t age;
    int32_t pk_acc[NPK];
    volatile int32_t pk_pub[NPK];   /* the peaks since the last take (the main loop asks with pk_req) */
    volatile uint8_t pk_req;
    volatile uint8_t stop_req;   /* app_audio_stop: every voice silent and forgotten */
    volatile uint8_t reset_req;  /* EDIT: the counters (clips, rx's) and the latency statistics */
    volatile uint8_t last_midi;  /* the last note-on received, 0: none */
    volatile uint32_t clips;     /* output samples that reached full scale */
    volatile uint32_t lit;       /* the note keys whose voice sounds (their LEDs) */
    volatile int32_t master_q8;  /* the MASTER pot, 0 .. 256 (ui.c) */
} snd = {.master_q8 = 256};

static uint32_t note_inc(uint32_t n)             /* MIDI note -> phase increment */
{
    uint32_t oct = n / 12u, inc = OCT4_INC[n % 12u];
    return oct >= 5u ? inc << (oct - 5u) : inc >> (5u - oct);
}

static __attribute__((noinline)) void note_on(uint32_t note, uint32_t src, uint32_t key)
{
    uint32_t i, best = 0;
    for (i = 0; i < NV; i++) {                   /* a free voice, else the oldest (its envelope goes on: no click) */
        if (!snd.v[i].gate && !snd.v[i].env) {
            best = i;
            break;
        }
        if (snd.v[i].age < snd.v[best].age)
            best = i;
    }
    snd.v[best].note = (uint8_t)note;
    snd.v[best].inc = note_inc(note);
    snd.v[best].gate = 1;
    snd.v[best].src = (uint8_t)src;
    snd.v[best].key = (uint8_t)key;
    snd.v[best].age = ++snd.age;
}

static __attribute__((noinline)) void note_off(uint32_t note, uint32_t src, uint32_t key)
{
    uint32_t i;
    for (i = 0; i < NV; i++)
        if (snd.v[i].gate && snd.v[i].src == src && (src == SRC_KEY ? snd.v[i].key == key : snd.v[i].note == note))
            snd.v[i].gate = 0;
}

static __attribute__((noinline)) void all_off(int midi_only)
{
    uint32_t i;
    for (i = 0; i < NV; i++)
        if (!midi_only || snd.v[i].src == SRC_MIDI)
            snd.v[i].gate = 0;
}

static __attribute__((noinline)) void snd_midi(uint32_t pkt)   /* one channel message (any channel) */
{
    uint32_t st = (pkt >> 8) & 0xF0u, d1 = (pkt >> 16) & 0x7Fu, d2 = (pkt >> 24) & 0x7Fu;
    if (pkt == MIDI_LOST)
        all_off(1);
    else if (st == 0x90u && d2) {
        note_on(d1, SRC_MIDI, 0);
        snd.last_midi = (uint8_t)d1;
    } else if (st == 0x80u || st == 0x90u)
        note_off(d1, SRC_MIDI, 0);
    else if (st == 0xB0u && (d1 == 123u || d1 == 120u))   /* all notes off, all sound off */
        all_off(0);
}

static __attribute__((noinline)) void snd_keys(uint32_t keys)  /* the keys' edges: notes and MIDI out */
{
    uint32_t down = keys & ~snd.keys, up = snd.keys & ~keys, k;
    snd.keys = keys;
    while (up) {
        k = (uint32_t)__builtin_ctz(up);
        up &= up - 1u;
        note_off(0, SRC_KEY, k);
        midi_out(0x80, snd.key_note[k], 0);
    }
    while (down) {
        uint32_t note;
        k = (uint32_t)__builtin_ctz(down);
        down &= down - 1u;
        note = (uint32_t)((int32_t)(NOTE_KEY0 + k) + 12 * cfg.octave);
        snd.key_note[k] = (uint8_t)note;
        note_on(note, SRC_KEY, k);
        midi_out(0x90, note, KEY_VEL);
    }
}

static __attribute__((noinline)) void snd_requests(void)
{
    uint32_t i;
    if (snd.stop_req) {                          /* (after the MIDI queue: what came before the stop goes too) */
        snd.stop_req = 0;
        for (i = 0; i < NV; i++)
            snd.v[i].gate = 0, snd.v[i].env = 0, snd.v[i].lp = 0;
        snd.keys = fm1_in.notes;                 /* a key still held plays again only when pressed again */
    }
    if (snd.reset_req) {
        snd.reset_req = 0;
        snd.clips = 0;
        rx_reset_counters();
    }
    if (snd.pk_req) {
        snd.pk_req = 0;
        for (i = 0; i < NPK; i++)
            snd.pk_pub[i] = snd.pk_acc[i], snd.pk_acc[i] = 0;
    }
}

/* one voice, n frames, added into syn[]: the saw (PolyBLEP at its edge), the low-pass, the envelope ramped from
 * env to its target across the block (no zipper, no click) */
static void voice_render(voice_t *v, int32_t *syn, uint32_t n, uint32_t rel_q16, int32_t a_q14)
{
    uint32_t i, dt = v->inc >> 16, rinv = dt ? 0x80000000u / dt : 0;   /* the block's one divide */
    int32_t target, e20, de;
    if (v->gate)
        target = v->env + ATT_STEP > 32767 ? 32767 : v->env + ATT_STEP;
    else {
        target = (int32_t)((uint32_t)v->env * rel_q16 >> 16);
        if (target < ENV_FLOOR)
            target = 0;
    }
    e20 = v->env << 5;
    de = target - v->env;                        /* per frame: de / 32 in Q15, de in Q20 */
    for (i = 0; i < n; i++) {
        uint32_t t = v->phase >> 16;
        int32_t s = (int32_t)t - 32768, x, d;
        if (t < dt) {                            /* just after the edge: x = t / dt in Q15 */
            x = (int32_t)(t * rinv >> 16);
            s -= x + x - (x * x >> 15) - 32768;
        } else if (t > 65535u - dt) {            /* just before it: x = (t - 1) / dt, -1 .. 0 */
            x = (int32_t)((int64_t)((int32_t)t - 65536) * (int64_t)rinv >> 16);
            s -= (x * x >> 15) + x + x + 32768;
        }
        d = (s - v->lp) * a_q14;                 /* the low-pass (Q14: the PolyBLEP's overshoot x a stays in 31
                                                  * bits), rounded towards zero (no limit cycle) */
        v->lp += (d + (d < 0 ? 16383 : 0)) >> 14;
        e20 += de;
        syn[i] += (v->lp * VAMP >> 15) * (e20 >> 5) >> 15;
        v->phase += v->inc;
    }
    v->env = target;
    if (!v->gate && !target)
        v->lp = 0;
}

static int32_t sat16(int32_t s) { return s > 32767 ? 32767 : s < -32767 ? -32767 : s; }

static void snd_block(int32_t *out, uint32_t n)
{
    int32_t in[2u * CTL], syn[CTL];
    uint32_t pkt, i, lit = 0;
    int32_t g_in, g_syn, master, a_q14, pk[NPK];
    uint32_t rel_q16, mode, clips = 0;
    while (midi_in_take(&pkt, 0))
        snd_midi(pkt);
    if (snd.stop_req | snd.reset_req | snd.pk_req)
        snd_requests();
    if (fm1_in.notes != snd.keys)
        snd_keys(fm1_in.notes);
#if FM1_HOST
    sim_block(n);
#endif
    rx_block(in, n, snd.t);

    rel_q16 = BV_REL_Q16[cfg.release & 127u];
    a_q14 = BV_CUT_Q15[cfg.cutoff & 127u] >> 1;
    for (i = 0; i < n; i++)
        syn[i] = 0;
    for (i = 0; i < NV; i++)
        if (snd.v[i].gate || snd.v[i].env) {
            voice_render(&snd.v[i], syn, n, rel_q16, a_q14);
            if (snd.v[i].src == SRC_KEY && (snd.v[i].gate || snd.v[i].env))
                lit |= 1u << snd.v[i].key;
        }
    snd.lit = lit;

    g_in = db_q14(cfg.in_gain);
    g_syn = db_q14(cfg.syn_level);
    master = snd.master_q8;
    mode = cfg.in_mode;
    for (i = 0; i < NPK; i++)
        pk[i] = snd.pk_acc[i];
    for (i = 0; i < n; i++) {
        int32_t l = in[2u * i], r = in[2u * i + 1u], s, ol, or_, h;
        if (mode == IM_MONO)
            l = r = (l + r) >> 1;
        else if (mode == IM_LEFT)
            r = l;
        else if (mode == IM_RIGHT)
            l = r;
        l = sat16(l * g_in >> 14);
        r = sat16(r * g_in >> 14);
        s = sat16(syn[i] * g_syn >> 14);
        ol = (l + s) * master >> 8;
        or_ = (r + s) * master >> 8;
        clips += (ol > 32766 || ol < -32766) + (or_ > 32766 || or_ < -32766);
        ol = sat16(ol);
        or_ = sat16(or_);
        out[2u * i] = ol;
        out[2u * i + 1u] = or_;
        pk[PK_INL] = IABS(l) > pk[PK_INL] ? IABS(l) : pk[PK_INL];
        pk[PK_INR] = IABS(r) > pk[PK_INR] ? IABS(r) : pk[PK_INR];
        pk[PK_SYN] = IABS(s) > pk[PK_SYN] ? IABS(s) : pk[PK_SYN];
        pk[PK_OUTL] = IABS(ol) > pk[PK_OUTL] ? IABS(ol) : pk[PK_OUTL];
        pk[PK_OUTR] = IABS(or_) > pk[PK_OUTR] ? IABS(or_) : pk[PK_OUTR];
        h = rx_ping_tap(s, snd.t + i);           /* to the host: the synth and the ping (M4: the UAC IN stream) */
#if FM1_HOST
        sim_sent(h, h);
#else
        (void)h;
#endif
    }
    for (i = 0; i < NPK; i++)
        snd.pk_acc[i] = pk[i];
    if (clips)
        snd.clips += clips;
    snd.t += n;
}
