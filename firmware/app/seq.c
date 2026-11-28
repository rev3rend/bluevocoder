/* SPDX-License-Identifier: GPL-3.0-only
 * Copyright (C) 2026 R. Luke DuBois */
/* Notes before they sound (audio ISR, once per block, from synth.c): hold, the arpeggiator and its clock, MIDI note
 * out. Ported from Solinaesque's seq.c (the same author's FM-1 firmware), without its chord memory and its PLAY
 * transport (MIDI clock out): docs/SPEC.md "v0.3".
 *   hold      SEQ: the notes let go keep sounding; a new chord, pressed after every key was up, replaces them
 *   arp       ARP on: the held (and latched) notes one at a time, UP, DOWN, UP-DOWN (the ends once), RANDOM or PLAYED
 *             (the order they went down), over 1..4 octaves, a step every RATE (1/4 .. 1/32, triplets) of the tempo,
 *             sounding GATE % of it. It free-runs on the internal tempo (40 .. 240 BPM, counted in samples); while
 *             MIDI clock comes in (24 a quarter) it follows that, and MIDI start / continue / stop run and stop it.
 *             Steps land on block boundaries (32 frames, 0.7 ms); the first key steps at once.
 *   MIDI out  the panel's notes (the keys, hold keeping them) or, with the arp on, its notes, on channel 1; notes
 *             that came in over MIDI are not echoed (no loops through a DAW), except as the arp's input. */
#define ARP_MAXN 16u             /* notes the arp takes (the lowest 16) and the PLAYED order remembers */
#define OUT_VEL 100u
#define OUT_PER_BLOCK 16u        /* MIDI out messages a block at most (the ring holds 64; the rest goes next block) */

static struct {
    volatile uint8_t on;         /* ARP (ui.c) */
    volatile uint8_t hold;       /* SEQ (ui.c) */
    uint32_t latched[4];         /* hold's notes */
    uint32_t prev_phys[4];       /* the notes physically held last block */
    uint32_t ph_q8;              /* the internal clock: samples into the step, x 256 */
    uint32_t idx;                /* the position in the pattern */
    int32_t note;                /* the note the arp sounds now, -1: none */
    uint32_t gate_q8;            /* samples left in its gate, x 256 */
    uint8_t order[ARP_MAXN], n_order;   /* PLAYED: the notes in the order they went down */
    uint32_t prev_in[4];
    uint32_t ticks;              /* MIDI clock ticks since start */
    uint32_t since_tick;         /* samples since the last tick (> FS / 2: the external clock has stopped) */
    uint32_t tick_q8;            /* samples a tick, smoothed, x 256 */
    uint32_t step_due;
    uint32_t rnd;
    uint32_t out[4];             /* the notes on at MIDI out */
    uint32_t prev_any;
    uint8_t ext, halt;           /* MIDI clock coming in; its transport stopped */
    volatile int32_t note_pub;   /* the arp's note now (the screen, the tests) */
    volatile uint8_t ext_pub;
} arp = {.note = -1, .note_pub = -1};

static void seq_bit(uint32_t *s, uint32_t n) { s[n >> 5] |= 1u << (n & 31u); }
static int seq_any(const uint32_t *s) { return (s[0] | s[1] | s[2] | s[3]) != 0u; }

static const uint8_t ARP_TPS[6] = {24, 12, 8, 6, 4, 3};   /* MIDI clock ticks a step: 1/4 1/8 1/8T 1/16 1/16T 1/32 */

static uint32_t arp_step_q8(void)                /* the step in samples x 256 at the internal tempo */
{
    uint32_t bpm = prm[P_TEMPO] < 40u ? 40u : prm[P_TEMPO];
    /* a tick: FS x 60 / (bpm x 24) samples; a step: tps ticks (32-bit: 28 224 000 x 24 < 2^32; no 64-bit divide on
     * the target) */
    return (uint32_t)FS * 60u * 256u / 24u * ARP_TPS[prm[P_ARPRATE] % 6u] / bpm;
}

/* a system real-time message: the clock, start, continue, stop */
static __attribute__((noinline)) void seq_rt(uint32_t st)
{
    if (st == 0xF8u) {                           /* a tick: a step every tps of them, from the first after start */
        uint32_t tps = ARP_TPS[prm[P_ARPRATE] % 6u];
        if (arp.ext && arp.since_tick < FS / 2u)
            arp.tick_q8 = arp.tick_q8 ? arp.tick_q8 - (arp.tick_q8 >> 3) + (arp.since_tick << 5) : arp.since_tick << 8;
        if (arp.ticks % tps == 0u)
            arp.step_due++;
        arp.ticks++;
        arp.since_tick = 0;
        arp.ext = 1;
    } else if (st == 0xFAu) {
        arp.halt = 0;
        arp.ticks = 0;
        arp.idx = 0;
        arp.step_due = 0;
    } else if (st == 0xFBu)
        arp.halt = 0;
    else if (st == 0xFCu) {
        arp.halt = 1;
        arp.note = -1;
    }
}

/* hold: phys (the notes held now) -> in (what plays): the latched notes kept, replaced by a new chord */
static void seq_hold(const uint32_t *phys, uint32_t *in)
{
    uint32_t w;
    int was = seq_any(arp.prev_phys), now = seq_any(phys);
    if (!arp.hold)
        arp.latched[0] = arp.latched[1] = arp.latched[2] = arp.latched[3] = 0;
    else if (now) {
        if (!was)                                /* every key was up: a new chord replaces the old */
            for (w = 0; w < 4u; w++)
                arp.latched[w] = phys[w];
        else
            for (w = 0; w < 4u; w++)
                arp.latched[w] |= phys[w];
    }
    for (w = 0; w < 4u; w++) {
        in[w] = phys[w] | arp.latched[w];
        arp.prev_phys[w] = phys[w];
    }
}

static void arp_order(const uint32_t *in)        /* PLAYED: the press order */
{
    uint32_t w, i, j;
    for (i = j = 0; i < arp.n_order; i++)
        if ((in[arp.order[i] >> 5] >> (arp.order[i] & 31u)) & 1u)
            arp.order[j++] = arp.order[i];
    arp.n_order = (uint8_t)j;
    for (w = 0; w < 4u; w++) {
        uint32_t bits = in[w] & ~arp.prev_in[w];
        while (bits && arp.n_order < ARP_MAXN) {
            arp.order[arp.n_order++] = (uint8_t)((w << 5) + (uint32_t)__builtin_ctz(bits));
            bits &= bits - 1u;
        }
        arp.prev_in[w] = in[w];
    }
}

static __attribute__((noinline)) int32_t arp_next(const uint32_t *in)   /* the pattern's next note (once a step) */
{
    uint8_t list[ARP_MAXN];
    uint32_t c = 0, w, len, k, pos = arp.idx++, mode = prm[P_ARPMODE], oct = prm[P_ARPOCT] + 1u;
    int32_t n;
    if (mode == 4u) {
        for (c = 0; c < arp.n_order; c++)
            list[c] = arp.order[c];
    } else
        for (w = 0; w < 4u && c < ARP_MAXN; w++) {
            uint32_t bits = in[w];
            while (bits && c < ARP_MAXN) {
                list[c++] = (uint8_t)((w << 5) + (uint32_t)__builtin_ctz(bits));
                bits &= bits - 1u;
            }
        }
    if (!c)
        return -1;
    len = c * oct;
    switch (mode) {
    case 1: k = len - 1u - pos % len; break;
    case 2:
        if (len < 2u)
            k = 0;
        else {
            uint32_t m = pos % (2u * len - 2u);
            k = m < len ? m : 2u * len - 2u - m;
        }
        break;
    case 3:
        arp.rnd ^= arp.rnd << 13;
        arp.rnd ^= arp.rnd >> 17;
        arp.rnd ^= arp.rnd << 5;
        k = arp.rnd % len;
        break;
    default: k = pos % len;
    }
    n = (int32_t)list[k % c] + 12 * (int32_t)(k / c);
    while (n > 127)
        n -= 12;
    return n;
}

/* the arp for one block: in (the held / latched notes) -> out (what sounds) */
static void arp_block(const uint32_t *in, uint32_t *out, uint32_t n)
{
    uint32_t any = (uint32_t)seq_any(in), step = arp_step_q8();
    if (!arp.rnd)
        arp.rnd = 0x9E3779B9u;
    arp_order(in);
    arp.since_tick += n;
    if (arp.since_tick > FS / 2u && arp.ext) {   /* no tick for half a second: the internal clock again */
        arp.ext = 0;
        arp.halt = 0;
    }
    if (!arp.ext) {
        if (arp.note < 0 && !arp.step_due && any && !arp.prev_any)
            arp.step_due = 1, arp.ph_q8 = 0;     /* the first key: a step at once */
        arp.ph_q8 += n << 8;
        if (arp.ph_q8 >= step) {
            arp.ph_q8 -= step;
            if (arp.ph_q8 >= step)
                arp.ph_q8 = 0;
            arp.step_due++;
        }
    }
    arp.prev_any = any;
    if (arp.note >= 0) {
        uint32_t d = n << 8;
        arp.gate_q8 = arp.gate_q8 > d ? arp.gate_q8 - d : 0u;
        if (!arp.gate_q8)
            arp.note = -1;
    }
    if (arp.step_due) {
        arp.step_due = 0;
        if (!arp.halt) {
            uint32_t len = arp.ext && arp.tick_q8 ? arp.tick_q8 * ARP_TPS[prm[P_ARPRATE] % 6u] : step;
            arp.note = arp_next(in);
            arp.gate_q8 = (len >> 8) * (prm[P_ARPGATE] * 256u / 100u);
            if (!any)
                arp.idx = 0;
        }
    }
    if (!any || arp.halt)
        arp.note = -1;
    if (!any)
        arp.idx = 0;
    out[0] = out[1] = out[2] = out[3] = 0;
    if (arp.note >= 0)
        seq_bit(out, (uint32_t)arp.note);
    arp.note_pub = arp.note;
    arp.ext_pub = arp.ext;
}

/* MIDI out: the notes that changed since the last block (offs first), at most OUT_PER_BLOCK a block */
static void seq_out(const uint32_t *want)
{
    uint32_t w, sent = 0;
    for (w = 0; w < 4u && sent < OUT_PER_BLOCK; w++) {
        uint32_t off = arp.out[w] & ~want[w];
        while (off && sent < OUT_PER_BLOCK) {
            uint32_t b = (uint32_t)__builtin_ctz(off);
            off &= off - 1u;
            midi_out(0x80u, (w << 5) + b, 0);
            arp.out[w] &= ~(1u << b);
            sent++;
        }
    }
    for (w = 0; w < 4u && sent < OUT_PER_BLOCK; w++) {
        uint32_t on = want[w] & ~arp.out[w];
        while (on && sent < OUT_PER_BLOCK) {
            uint32_t b = (uint32_t)__builtin_ctz(on);
            on &= on - 1u;
            midi_out(0x90u, (w << 5) + b, OUT_VEL);
            arp.out[w] |= 1u << b;
            sent++;
        }
    }
}
