/* SPDX-License-Identifier: GPL-3.0-only
 * Copyright (C) 2026 R. Luke DuBois */
/* Notes before they sound (audio ISR, once per block, from synth.c): hold, the arpeggiator and its clock, the
 * transport (PLAY) and MIDI clock in and out, MIDI out (notes, and the CCs the main loop queues). Ported from
 * Solinaesque's seq.c (the same author's FM-1 firmware), without its chord memory: docs/SPEC.md "v0.3", "MIDI".
 *   hold      SEQ: the notes let go keep sounding; a new chord, pressed after every key was up, replaces them
 *   arp       ARP on: the held (and latched) notes one at a time, UP, DOWN, UP-DOWN (the ends once), RANDOM or PLAYED
 *             (the order they went down), over 1..4 octaves, a step every RATE (1/4 .. 1/32, triplets) of the tempo,
 *             sounding GATE % of it. It free-runs on the internal tempo (40 .. 240 BPM, counted in samples); while
 *             the transport runs its steps lock to the clock the FM-1 sends; following MIDI clock (24 a quarter) it
 *             steps on that, and MIDI start / continue / stop run and stop it. Steps land on block boundaries
 *             (32 frames, 0.7 ms); the first key steps at once.
 *   clock     MIDI page CLOCK: INTERNAL (incoming clock ignored), EXTERNAL (only an incoming clock: nothing steps
 *             without one), AUTO (an incoming clock followed while it comes, 0.5 s after the last tick the internal
 *             one again). PLAY: the transport: MIDI Start (and the pattern's top), MIDI clock at 24 a quarter of the
 *             internal tempo (CLOCK OUT on), Stop; following MIDI clock, PLAY stops / continues the arp instead and
 *             nothing is sent (no loops through a DAW). A start (sent or received) restarts a synced LFO's cycle.
 *   MIDI out  (MIDI OUT on) the panel's notes (the keys, hold keeping them) or, with the arp on, its notes, on the
 *             MIDI page's channel (OMNI: 1), velocity 100; then the CCs the main loop queued (a knob turned); notes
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
    uint8_t run;                 /* the FM-1's own transport runs (PLAY): MIDI clock goes out */
    uint32_t clk_ph_q8, clk_step;   /* its clock: samples into the tick (x 256); ticks to the arp's next step */
    volatile uint8_t play_req;   /* main loop -> ISR: PLAY pressed */
    volatile uint8_t lfo_restart;   /* ISR -> synth.c: a start: a synced LFO from its cycle's top */
    volatile int32_t note_pub;   /* the arp's note now (the screen, the tests) */
    volatile uint8_t ext_pub, run_pub, halt_pub;
} arp = {.note = -1, .note_pub = -1};

/* the CCs the main loop sends (a knob turned): midi_out is for one context, the ISR's, so the main loop queues them
 * and seq_out sends them after the notes. One writer each: the main loop moves w, the ISR r */
#define CCQ 32u
static struct {
    volatile uint32_t q[CCQ];    /* d1 | d2 << 8 (a control change on the MIDI channel); CCQ_PC | program: a Program
                                  * Change (a carrier preset loaded, presets.c) */
    volatile uint32_t w, r;
} ccq;

#define CCQ_PC (1u << 16)
static int ccq_push(uint32_t cc, uint32_t v)     /* main loop: 0 queued, -1 full (dropped: the next turn sends) */
{
    if (ccq.w - ccq.r >= CCQ)
        return -1;
    ccq.q[ccq.w % CCQ] = (cc & (CCQ_PC | 0x7Fu)) | (v & 0x7Fu) << 8;
    RING_PUBLISH();
    ccq.w++;
    return 0;
}

static uint32_t seq_out_ch(void) { return prm[P_MCHAN] ? prm[P_MCHAN] - 1u : 0u; }   /* (OMNI: channel 1) */

static void seq_bit(uint32_t *s, uint32_t n) { s[n >> 5] |= 1u << (n & 31u); }
static int seq_any(const uint32_t *s) { return (s[0] | s[1] | s[2] | s[3]) != 0u; }

static const uint8_t ARP_TPS[6] = {24, 12, 8, 6, 4, 3};   /* MIDI clock ticks a step: 1/4 1/8 1/8T 1/16 1/16T 1/32 */

static uint32_t arp_tick_q8(void)                /* a MIDI clock tick in samples x 256 at the internal tempo */
{
    uint32_t bpm = prm[P_TEMPO] < 40u ? 40u : prm[P_TEMPO];
    return (uint32_t)FS * 60u * 256u / 24u / bpm;
}

/* a tick in samples x 256 now: the incoming clock's (smoothed) while following one, else the internal tempo's (the
 * LFO's sync) */
static uint32_t seq_tick_q8(void) { return arp.ext && arp.tick_q8 ? arp.tick_q8 : arp_tick_q8(); }

static uint32_t arp_step_q8(void)                /* the step in samples x 256 at the internal tempo */
{
    uint32_t bpm = prm[P_TEMPO] < 40u ? 40u : prm[P_TEMPO];
    /* a tick: FS x 60 / (bpm x 24) samples; a step: tps ticks (32-bit: 28 224 000 x 24 < 2^32; no 64-bit divide on
     * the target) */
    return (uint32_t)FS * 60u * 256u / 24u * ARP_TPS[prm[P_ARPRATE] % 6u] / bpm;
}

/* a system real-time message: the clock, start, continue, stop (CLOCK INTERNAL: ignored) */
static __attribute__((noinline)) void seq_rt(uint32_t st)
{
    if (prm[P_CLKSRC] == 0u)
        return;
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
        arp.lfo_restart = 1;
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
    if (!arp.ext && !arp.run && prm[P_CLKSRC] != 1u) {   /* free-running (not CLOCK EXTERNAL waiting for one) */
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

/* every block, the arp on or off: PLAY, the transport, MIDI clock out, the external clock's timeout */
static void seq_clock(uint32_t n)
{
    if (arp.play_req) {
        arp.play_req = 0;
        if (arp.ext)                             /* following MIDI clock: PLAY stops / continues the arp */
            arp.halt ^= 1u;
        else if (!arp.run) {                     /* start: MIDI Start, the first tick at once, the pattern's top */
            arp.run = 1;
            arp.clk_step = 0;
            arp.clk_ph_q8 = arp_tick_q8();
            arp.idx = 0;
            arp.step_due = 0;
            arp.lfo_restart = 1;
            if (prm[P_CLKOUT])
                midi_out(0xFAu, 0, 0);
        } else {                                 /* stop: MIDI Stop (the arp free-runs again) */
            arp.run = 0;
            arp.ph_q8 = 0;
            if (prm[P_CLKOUT])
                midi_out(0xFCu, 0, 0);
        }
    }
    arp.since_tick += n;
    if (arp.since_tick > FS / 2u && arp.ext) {   /* no tick for half a second: the internal clock again */
        arp.ext = 0;
        arp.halt = 0;
    }
    if (arp.run && !arp.ext) {                   /* the FM-1 leads: its ticks, and the arp's steps on them */
        uint32_t tick = arp_tick_q8();
        arp.clk_ph_q8 += n << 8;
        if (arp.clk_ph_q8 >= tick) {             /* (at most one a block: 459 samples at 240 BPM) */
            arp.clk_ph_q8 -= tick;
            if (arp.clk_ph_q8 >= tick)
                arp.clk_ph_q8 = 0;
            if (prm[P_CLKOUT])
                midi_out(0xF8u, 0, 0);
            if (!arp.clk_step) {                 /* every tps-th tick, from the first: a step (a countdown, no divide) */
                if (arp.on)
                    arp.step_due++;
                arp.clk_step = ARP_TPS[prm[P_ARPRATE] % 6u];
            }
            arp.clk_step--;
        }
    }
    if (!arp.on)
        arp.step_due = 0;                        /* (nothing kept for an arp turned on later) */
    arp.halt_pub = arp.halt;
    arp.ext_pub = arp.ext;
    arp.run_pub = arp.run;
}

/* MIDI out: the notes that changed since the last block (offs first), at most OUT_PER_BLOCK a block, then the main
 * loop's CCs. MIDI OUT off: the notes still on are turned off, then nothing (the CCs are dropped) */
static void seq_out(const uint32_t *want_in)
{
    uint32_t w, sent = 0, ch = seq_out_ch(), want[4];
    for (w = 0; w < 4u; w++)
        want[w] = prm[P_MIDIOUT] ? want_in[w] : 0u;
    for (w = 0; w < 4u && sent < OUT_PER_BLOCK; w++) {
        uint32_t off = arp.out[w] & ~want[w];
        while (off && sent < OUT_PER_BLOCK) {
            uint32_t b = (uint32_t)__builtin_ctz(off);
            off &= off - 1u;
            midi_out(0x80u | ch, (w << 5) + b, 0);
            arp.out[w] &= ~(1u << b);
            sent++;
        }
    }
    for (w = 0; w < 4u && sent < OUT_PER_BLOCK; w++) {
        uint32_t on = want[w] & ~arp.out[w];
        while (on && sent < OUT_PER_BLOCK) {
            uint32_t b = (uint32_t)__builtin_ctz(on);
            on &= on - 1u;
            midi_out(0x90u | ch, (w << 5) + b, OUT_VEL);
            arp.out[w] |= 1u << b;
            sent++;
        }
    }
    while (ccq.r != ccq.w && sent < OUT_PER_BLOCK) {
        uint32_t m = ccq.q[ccq.r % CCQ];
        RING_PUBLISH();
        if (prm[P_MIDIOUT])
            midi_out((m & CCQ_PC ? 0xC0u : 0xB0u) | ch, m & 0x7Fu, m & CCQ_PC ? 0u : (m >> 8) & 0x7Fu);
        ccq.r++;
        sent++;
    }
}
