/* SPDX-License-Identifier: GPL-3.0-only
 * Copyright (C) 2026 M-Vave-OP1 contributors
 * Copyright (C) 2026 R. Luke DuBois */
/* Host test of Blue Vocoder v0.3 (firmware/app/, docs/SPEC.md) on the host platform (tests/host_platform.h). The
 * vocoder's DSP is checked against the author's gen~ export in tests/vocoder_test.c; here the rest:
 *   input     the USB audio from the host (uac_out_packet; the simulated host): priming, a gap, a stop, overruns,
 *             bad packets; a host clock 400 ppm slow and 500 ppm fast for 30 s
 *   synth     pitch, the two oscillators (shape: rising saw / triangle / falling saw; pulse width; coarse, fine), the
 *             filter (cutoff, key track, envelope), the ADSR (attack time, sustain, release to silence), the LFO
 *             (vibrato, VCA), 8 voices (the oldest taken), MIDI in (any channel, CC 123, a lost stream), MIDI out
 *   seq       hold (SEQ), the arpeggiator (ARP: one note at a time, its step at the tempo, up / down)
 *   output    the vocoder in the app (no key = silence; key + voice = sound; freeze); the reverb (a tail, exact
 *             silence after, none at MIX 0); the routing (INTERNAL / USB / BOTH)
 *   panel     the pages (SELECT, the jump buttons, ARP held, ARP + PRESETS), the knobs on each page's parameters, the
 *             settings record (SAVE, power-on, another app's, a shorter one, damaged values), every page at its
 *             widest values (the layout lint, no label into its value), HOME at power-on; PNGs in build/shots/
 * Prove each new check can fail once.
 *   cc -O1 -Ibuild/gen -Ifirmware/src -Ifirmware/app -Itests -o build/host/app_test tests/app_test.c -lm */
#include "host_platform.h"
#include <math.h>

static int failed;
static void check(const char *what, int ok)
{
    printf("%-70s %s\n", what, ok ? "ok" : "FAIL");
    failed += !ok;
}

static int32_t buf[2u * FS * 2u];
static float carb[2u * FS];                      /* the synth's output, as rendered (render_car) */

/* ------------------------------------------------------------ helpers --- */
static uint32_t ink_rows(uint32_t y0, uint32_t y1)
{
    uint32_t x, y, n = 0;
    for (y = y0; y < y1; y++)
        for (x = 0; x < 240u; x++)
            if (host_fb[y * 240u + x] != T_BG) {
                n++;
                break;
            }
    return n;
}

static void frames(uint32_t n)
{
    while (n--)
        host_frame();
}

static void tap(uint32_t b)
{
    host_press(b, 1);
    host_frame();
    host_press(b, 0);
    host_frame();
}

static void save_all(void)                       /* SAVE held (1.6): every setting stored (a tap: the preset screen) */
{
    uint32_t t0 = fm1_ms;
    host_press(B_SAVE, 1);
    while (fm1_ms - t0 < SAVE_HOLD_MS + 50u)
        host_frame();
    host_press(B_SAVE, 0);
    host_frame();
}

static void run(uint32_t total)                  /* audio and frames: a frame every ~16 ms of audio */
{
    uint32_t b = 0;
    while (total >= CTL) {
        host_render(buf, CTL);
        total -= CTL;
        if (++b % 22u == 0)
            host_frame();
    }
}

static void render_car(uint32_t n)               /* n frames; the synth's output kept in carb */
{
    uint32_t i;
    for (i = 0; i + CTL <= n; i += CTL) {
        host_render(buf, CTL);
        memcpy(carb + i, snd.car, sizeof snd.car);
    }
}

static float fpeak(const float *b, uint32_t n)
{
    float m = 0;
    uint32_t i;
    for (i = 0; i < n; i++)
        m = fabsf(b[i]) > m ? fabsf(b[i]) : m;
    return m;
}

static double frms(const float *b, uint32_t n)
{
    double s = 0;
    uint32_t i;
    for (i = 0; i < n; i++)
        s += (double)b[i] * b[i];
    return sqrt(s / n);
}

static int32_t peak(const int32_t *b, uint32_t n, uint32_t stride)
{
    int32_t m = 0;
    uint32_t i;
    for (i = 0; i < n; i++)
        m = abs(b[i * stride]) > m ? abs(b[i * stride]) : m;
    return m;
}

static double fpitch(const float *b, uint32_t n)   /* rising crossings of the mean per second */
{
    uint32_t i, k = 0, first = 0, last = 0;
    double mean = 0;
    for (i = 0; i < n; i++)
        mean += b[i];
    mean /= n;
    for (i = 1; i < n; i++)
        if (b[i - 1u] - mean < 0 && b[i] - mean >= 0) {
            if (!k)
                first = i;
            last = i;
            k++;
        }
    return k > 1u ? (double)(k - 1u) * FS / (double)(last - first) : 0.0;
}

static double rising_share(const float *b, uint32_t n)   /* the share of samples that rise */
{
    uint32_t i, up = 0;
    for (i = 1; i < n; i++)
        up += b[i] > b[i - 1u];
    return (double)up / (n - 1u);
}

static uint32_t voices_gated(void)
{
    uint32_t i, k = 0;
    for (i = 0; i < NV; i++)
        k += syn.v[i].stage == VS_ATK || syn.v[i].stage == VS_DEC;
    return k;
}

static void drain_midi_out(void)
{
    uint32_t pkt;
    while (host_midi_out(&pkt))
        ;
}

static void power_cycle(void)
{
    memset(&ui, 0, sizeof ui);
    memset(&snd, 0, sizeof snd);
    memset(&rx, 0, sizeof rx);
    memset(&syn, 0, sizeof syn);
    memset(&arp, 0, sizeof arp);
    memset(&vc, 0, sizeof vc);
    memset(&rv, 0, sizeof rv);
    memset(rx_ring, 0, sizeof rx_ring);
    memset(rv_buf, 0, sizeof rv_buf);
    memset(rv_ap, 0, sizeof rv_ap);
    arp.note = arp.note_pub = -1;
    syn.rng = 0x2545F491u;
    vc.rng = 0x9E3779B9u;
    vc.t_q = -1.0f;
    rx.step = STEP_ONE;
    rx_midi_only = 0;
    snd.master_q8 = 256;
    fm1_in.notes = fm1_in.buttons = 0;
    host_boot();
    sim.on = 0;
    sim.ppm = 0;
    sim.signal = 1;
    host_frame();
}

static void plain_synth(void)                    /* oscillator 1 alone, a saw, the filter off, no reverb */
{
    prm_defaults();
    prm[P_MIX] = 0;
    prm[P_FINE] = 50;
    prm[P_RVMIX] = 0;
}

static void feed_block(int16_t l, int16_t r)
{
    int16_t p[2u * CTL];
    uint32_t i;
    for (i = 0; i < CTL; i++)
        p[2u * i] = l, p[2u * i + 1u] = r;
    uac_out_packet(p, CTL);
}

static void feed(int16_t l, int16_t r, uint32_t blocks)
{
    uint32_t b;
    for (b = 0; b < blocks; b++) {
        feed_block(l, r);
        host_render(buf, CTL);
    }
}

static int in_is(int32_t l, int32_t r)
{
    uint32_t i;
    for (i = 0; i < CTL; i++)
        if (snd.in[2u * i] != l || snd.in[2u * i + 1u] != r)
            return 0;
    return 1;
}

/* ------------------------------------------------------------ the input --- */
static void input(void)
{
    uint32_t i, b;
    power_cycle();
    host_render(buf, 4096);
    check("no stream: the input silent", in_is(0, 0) && rx_state() == ST_IDLE);
    feed(10000, -5000, 4);
    check("a new stream: silent while it primes", in_is(0, 0) && rx.streaming && !rx.primed);
    feed(10000, -5000, 40);
    check("primed: the host's frames", rx.primed && in_is(10000, -5000));
    b = rx.underruns;
    for (i = 0; i < 20u; i++)
        host_render(buf, CTL);
    check("a gap: faded to silence, not counted yet", in_is(0, 0) && rx.underruns == b);
    feed(10000, -5000, 24);
    check("the packets back: one underrun counted", rx.underruns == b + 1u && in_is(10000, -5000));
    b = rx.underruns;
    run(2048);
    check("a stop: the stream ends after 20 ms, not an underrun", !rx.streaming && rx.underruns == b);
    b = rx.overruns;
    for (i = 0; i < RX_N / CTL + 2u; i++)
        feed_block(1, 1);
    check("too much: overruns counted", rx.overruns == b + 2u);
    {
        int16_t p[2u * (RX_MAXP + 1u)] = {0};
        b = rx.bad;
        uac_out_packet(p, 0);
        uac_out_packet(p, RX_MAXP + 1u);
        check("empty and oversized packets: bad", rx.bad == b + 2u);
    }
    run(4096);
    tap(B_EDIT);
    host_render(buf, CTL);
    check("EDIT: the dropouts shown from zero again (the producer's from a baseline)", drops() == 0u && !rx.underruns);
    b = drops();
    for (i = 0; i < RX_N / CTL + 1u; i++)        /* (a ring full again: one more overrun counts) */
        feed_block(1, 1);
    check("  and they count on from there", drops() == b + 1u);
    run(4096);
}

static void clocks(void)
{
    static const int32_t PPM[2] = {-400, 500};
    uint32_t k;
    for (k = 0; k < 2u; k++) {
        uint32_t u, o, nb = 0;
        int64_t sum = 0;
        int32_t avg;
        power_cycle();
        sim.on = 1;
        sim.ppm = PPM[k];
        run(20u * FS);
        u = rx.underruns;
        o = rx.overruns;
        rx.fill_min = 0xFFFFFFFFu;
        while (nb < 30u * FS / CTL) {
            host_render(buf, CTL);
            sum += rx.step - STEP_ONE;
            if (++nb % 22u == 0)
                host_frame();
        }
        avg = (int32_t)(sum * 15259 / 1000 / (int64_t)nb);
        printf("  (host %+d ppm: the step's mean %+d ppm, half-start fill from %u)\n", PPM[k], avg, rx.fill_min);
        check(k ? "a host 500 ppm fast: 30 s clean, the step's mean +500 ppm (+-20)"
                : "a host 400 ppm slow: 30 s clean, the step's mean -400 ppm (+-20)",
              rx.underruns == u && rx.overruns == o && abs(avg - PPM[k]) <= 20 && rx.fill_min >= 160u);
    }
}

/* ------------------------------------------------------------ the synth --- */
static void synth(void)
{
    uint32_t pkt, i, n = FS / CTL * CTL / 2u;
    power_cycle();
    plain_synth();
    drain_midi_out();
    render_car(1024);
    check("no key: silent", fpeak(carb, 1024) == 0.0f && syn.sounding == 0);
    fm1_in.notes = 1u;                           /* F3: 174.61 Hz */
    render_car(n);
    check("key F3, oscillator 1 a saw: 174.6 Hz (+-0.5)", fabs(fpitch(carb + 4096, n - 4096) - 174.61) < 0.5);
    check("  its level about VLEVEL (0.25)", fpeak(carb + 4096, n - 4096) > 0.18f && fpeak(carb + 4096, n - 4096) < 0.36f);
    check("  SHAPE 0: a rising saw (most samples rise)", rising_share(carb + 4096, 8192) > 0.9);
    {   /* no DC step at a note's start (a thump through the filter): the first 50 ms' mean, from silence */
        double m = 0;
        for (i = 0; i < 2205u; i++)
            m += carb[i];
        m /= 2205.0;
        check("  a note from silence: no DC step (first 50 ms' mean < 2 % of the level)", fabs(m) < 0.02 * 0.25);
    }
    check("  MIDI out: note-on 53, channel 1", host_midi_out(&pkt) && pkt == (0x09u | 0x90u << 8 | 53u << 16 | OUT_VEL << 24));
    host_frame();
    check("  its LED lit", host_led[14] == 1);
    prm[P_S1] = 50;
    render_car(n);
    check("SHAPE 0.5: a triangle (half the samples rise)", fabs(rising_share(carb + 4096, 8192) - 0.5) < 0.05);
    prm[P_S1] = 100;
    render_car(n);
    check("SHAPE 1: a falling saw (most samples fall)", rising_share(carb + 4096, 8192) < 0.1);
    prm[P_W1] = 100;                             /* the pulse side */
    prm[P_S1] = 25;
    render_car(n);
    {
        uint32_t hi = 0;
        float mid = 0;
        for (i = 4096; i < n; i++)
            mid += carb[i];
        mid /= (float)(n - 4096);
        for (i = 4096; i < n; i++)
            hi += carb[i] > mid;
        check("WAVE 1, SHAPE 0.25: a pulse, high 25 % of the cycle (+-3)", fabs((double)hi / (n - 4096) - 0.25) < 0.03);
    }
    prm[P_W1] = 0;
    prm[P_S1] = 0;
    prm[P_MIX] = 100;                            /* oscillator 2 alone */
    prm[P_COARSE] = 36;                          /* +12 */
    render_car(n);
    check("oscillator 2, COARSE +12: 349.2 Hz", fabs(fpitch(carb + 4096, n - 4096) - 349.23) < 1.0);
    prm[P_COARSE] = 24;
    prm[P_FINE] = 100;                           /* +50 cents */
    render_car(n);
    check("oscillator 2, FINE +50 cents: 179.7 Hz", fabs(fpitch(carb + 4096, n - 4096) - 179.73) < 0.6);
    prm[P_FINE] = 50;
    prm[P_MIX] = 0;

    /* the filter: Percolator's one knob, LP / off / HP */
    {
        double open, closed, tracked, hp;
        render_car(n);
        open = frms(carb + 4096, 8192);
        check("FILTER 0.50: off (the default)", prm[P_CUT] == 50u);
        prm[P_CUT] = 49;                         /* LP at 16 kHz: about the same */
        render_car(n);
        check("FILTER 0.49: a low-pass at 16 kHz, the saw about as loud (+-5 %)",
              fabs(frms(carb + 4096, 8192) / open - 1.0) < 0.05);
        fm1_in.notes = 0;                        /* (F5, 698 Hz: well above the low-pass's floor of 199 Hz) */
        render_car(8192);
        fm1_in.notes = 1u << 24;
        prm[P_CUT] = 50;
        render_car(n);
        open = frms(carb + 4096, 8192);
        prm[P_CUT] = 0;                          /* LP 199 Hz */
        render_car(n);
        closed = frms(carb + 4096, 8192);
        check("FILTER 0 (LP 199 Hz), F5: the saw much quieter (< 0.2 x)", closed < 0.2 * open);
        fm1_in.notes = 0;
        render_car(8192);
        fm1_in.notes = 1u;
        prm[P_CUT] = 50;
        render_car(n);
        open = frms(carb + 4096, 8192);
        prm[P_CUT] = 90;                         /* HP ~1.7 kHz */
        render_car(n);
        hp = frms(carb + 4096, 8192);
        check("FILTER 0.90 (HP ~1.7 kHz): the saw's low end gone (< 0.3 x)", hp < 0.3 * open);
        check("  the high-pass keeps the highs: not silent (> 0.02 x)", hp > 0.02 * open);
        prm[P_CUT] = 5;
        prm[P_KEYT] = 100;                       /* (keyt: + (note - 60) / 12 octaves) */
        fm1_in.notes = 0;
        render_car(8192);
        fm1_in.notes = 1u << 24;                 /* F5: 1.4 octaves above C4, the cutoff with it */
        render_car(n);
        tracked = frms(carb + 4096, 8192);
        prm[P_KEYT] = 0;
        fm1_in.notes = 0;
        render_car(8192);
        fm1_in.notes = 1u << 24;
        render_car(n);
        check("KEY TRACK 1: a high note through a low cutoff louder than without", tracked > 2.0 * frms(carb + 4096, 8192));
        fm1_in.notes = 0;                        /* the envelope opens the low-pass (F5 at LP 199 Hz) */
        render_car(8192);
        fm1_in.notes = 1u << 24;
        prm[P_CUT] = 0;
        prm[P_FENV] = 100;
        render_car(n);
        check("ENV 1: the envelope opens the low-pass (louder)", frms(carb + 4096, 8192) > 2.0 * closed);
        prm[P_CUT] = 50;
        prm[P_FENV] = 0;
    }
    fm1_in.notes = 0;
    render_car(8192);

    /* the ADSR */
    prm[P_ATK] = 50;                             /* ~70 ms */
    prm[P_SUS] = 50;
    fm1_in.notes = 1u;
    render_car(FS / 2u / CTL * CTL);
    {   /* the envelope's peak (500-frame windows): at ~70 ms (+-20 %) */
        float early = fpeak(carb, 256), late = fpeak(carb + 15000, 4000), best = 0;
        uint32_t at = 0;
        for (i = 0; i + 500u <= 8000u; i += 250u)
            if (fpeak(carb + i, 500) > best)
                best = fpeak(carb + i, 500), at = i + 250u;
        printf("  (attack: peak at %u frames, %.0f ms)\n", at, at * 1000.0 / FS);
        check("ATTACK ~70 ms: quiet at first, the peak at 56 .. 84 ms", early < 0.08f && at > 2470u && at < 3700u);
        check("SUSTAIN 0.5: the level settles at half (+-25 %)", late > 0.5f * 0.25f * 0.75f && late < 0.5f * 0.25f * 1.25f);
    }
    prm[P_REL] = 25;                             /* ~90 ms */
    fm1_in.notes = 0;
    render_car(FS / CTL * CTL);
    check("RELEASE ~90 ms: exact silence within 1 s, the voice free", fpeak(carb + FS / 2u, FS / 2u) == 0.0f &&
          syn.sounding == 0);
    plain_synth();

    /* the LFO */
    prm[P_VIB] = 100;
    prm[P_LRATE] = 60;                           /* ~1.7 Hz */
    fm1_in.notes = 1u;
    render_car(FS / CTL * CTL);
    {   /* the period of each cycle over a second: vibrato makes them vary by ~ +-6 % */
        uint32_t lo = 0xFFFFFFFFu, hi = 0, last = 0, k;
        for (k = 1; k < FS / CTL * CTL; k++)
            if (carb[k - 1u] < 0 && carb[k] >= 0) {
                if (last) {
                    uint32_t p = k - last;
                    lo = p < lo ? p : lo;
                    hi = p > hi ? p : hi;
                }
                last = k;
            }
        check("VIBRATO 1: the period varies (> 6 %)", hi > lo + lo / 16u);
    }
    prm[P_VIB] = 0;
    prm[P_VCA] = 100;
    prm[P_LSHAPE] = 4;                           /* square: the level jumps between 0 and full */
    render_car(FS / CTL * CTL);
    {
        float a = 0, b = 1;
        for (i = 0; i < FS / CTL * CTL - 2048u; i += 2048) {
            float p = fpeak(carb + i, 2048);
            a = p > a ? p : a;
            b = p < b ? p : b;
        }
        check("VCA 1, a square LFO: the level from full to silence", a > 0.18f && b < 0.02f);
    }
    fm1_in.notes = 0;
    plain_synth();
    render_car(FS / CTL * CTL);

    /* 6 voices, the oldest taken */
    fm1_in.notes = (1u << 7) - 1u;
    render_car(CTL);
    {
        int has0 = 0, has8 = 0;
        for (i = 0; i < NV; i++) {
            has0 |= (syn.v[i].stage == VS_ATK || syn.v[i].stage == VS_DEC) && syn.v[i].note == NOTE_KEY0;
            has8 |= syn.v[i].stage != VS_IDLE && syn.v[i].note == NOTE_KEY0 + 6u;
        }
        check("7 keys: 6 voices, the newest sounds, the oldest taken", voices_gated() == 6u && has8 && !has0);
    }
    fm1_in.notes = 0;
    render_car(FS / CTL * CTL);
    check("all released: silence", syn.sounding == 0);

    /* MIDI in */
    drain_midi_out();
    host_midi(0x95, 69, 100);                    /* A4 on channel 6 */
    render_car(n);
    check("MIDI A4 (channel 6): 440 Hz", fabs(fpitch(carb + 4096, n - 4096) - 440.0) < 1.0);
    check("  not echoed to MIDI out", !host_midi_out(&pkt));
    host_midi(0x95, 69, 0);
    render_car(FS / CTL * CTL);
    check("note-on velocity 0: off", syn.sounding == 0);
    host_midi(0x90, 60, 100);
    host_midi(0x90, 64, 100);
    render_car(CTL);
    host_midi(0xB0, 123, 0);
    render_car(FS / CTL * CTL);
    check("CC 123: every note off", syn.sounding == 0);
    host_midi(0x90, 62, 100);
    render_car(CTL);
    midi_in_overflow = 1;
    render_car(FS / CTL * CTL);
    check("MIDI ring overflow: every MIDI note released", syn.sounding == 0);
    for (i = 0; i < 4u; i++)
        tap(B_OCTUP);
    check("OCT+ up to +3", prm[P_OCT] == 6u);
    for (i = 0; i < 8u; i++)
        tap(B_OCTDN);
    check("OCT- down to -3", prm[P_OCT] == 0u);
    prm[P_OCT] = 3;
}

/* ------------------------------------------------------------ hold, arp --- */
static void seq(void)
{
    uint32_t i, steps = 0, first = 0, last = 0, maxv = 0;
    int32_t prev = -1, notes[8] = {0};
    power_cycle();
    plain_synth();
    tap(B_SEQ);
    check("SEQ: hold on, its LED lit", arp.hold && host_led[panel.btn[B_SEQ]]);
    fm1_in.notes = 1u | 1u << 4;
    render_car(4096);
    fm1_in.notes = 0;
    render_car(FS / 2u / CTL * CTL);
    check("hold: the keys let go, the chord still sounds", voices_gated() == 2u);
    fm1_in.notes = 1u << 7;                      /* a new chord after every key was up: replaces */
    render_car(4096);
    fm1_in.notes = 0;
    render_car(4096);
    check("hold: a new chord replaces the held one", voices_gated() == 1u);
    tap(B_SEQ);
    render_car(FS / CTL * CTL);
    check("SEQ again: hold off, the notes released", !arp.hold && syn.sounding == 0);

    prm[P_TEMPO] = 120;                          /* 1/16 at 120 BPM: 5512.5 samples a step */
    prm[P_ARPRATE] = 3;
    tap(B_ARP);
    check("ARP tapped: the arp on, its LED lit", arp.on && host_led[panel.btn[B_ARP]]);
    fm1_in.notes = 1u | 1u << 4 | 1u << 7;       /* F3, A3, C4 */
    for (i = 0; i < 2u * FS / CTL; i++) {
        host_render(buf, CTL);
        if (arp.note_pub >= 0 && arp.note_pub != prev) {
            if (steps < 8u)
                notes[steps] = arp.note_pub;
            if (!steps)
                first = i;
            last = i;
            steps++;
        }
        prev = arp.note_pub;
        maxv = voices_gated() > maxv ? voices_gated() : maxv;
    }
    check("arp: one note at a time", maxv == 1u);
    check("arp UP: F3, A3, C4, F3 ...", steps >= 4u && notes[0] == 53 && notes[1] == 57 && notes[2] == 60 && notes[3] == 53);
    {
        double per = steps > 1u ? (double)(last - first) * CTL / (steps - 1u) : 0;
        printf("  (arp: %u steps in 2 s, %.1f samples a step)\n", steps, per);
        check("arp at 120 BPM, 1/16: a step every ~5512 samples (+-1 block)", fabs(per - 5512.5) < CTL);
    }
    prm[P_ARPMODE] = 1;                          /* DOWN */
    fm1_in.notes = 0;
    render_car(8192);
    fm1_in.notes = 1u | 1u << 4 | 1u << 7;
    for (steps = 0, prev = -1, i = 0; i < FS / CTL && steps < 3u; i++) {
        host_render(buf, CTL);
        if (arp.note_pub >= 0 && arp.note_pub != prev)
            notes[steps++] = arp.note_pub;
        prev = arp.note_pub;
    }
    check("arp DOWN: C4, A3, F3", steps == 3u && notes[0] == 60 && notes[1] == 57 && notes[2] == 53);
    fm1_in.notes = 0;
    tap(B_ARP);
    render_car(FS / CTL * CTL);
    check("ARP again: off, silence", !arp.on && syn.sounding == 0);
    host_press(B_ARP, 1);
    frames(40);
    check("ARP held 0.5 s: the ARP page, the arp not toggled", ui.page == PG_ARP && !arp.on);
    host_turn(EN_PRESET, 10);
    host_frame();
    host_press(B_ARP, 0);
    host_frame();
    check("ARP + PRESETS: the tempo (130 BPM), no toggle", prm[P_TEMPO] == 130u && !arp.on &&
          !strcmp(ui.msg, "TEMPO 130 BPM"));
}

/* ------------------------------------------------------------ the output --- */
static void output(void)
{
    power_cycle();
    host_adc[FM1_ADC_MASTER] = 1023;
    frames(400);
    prm[P_RVMIX] = 0;
    sim.on = 1;
    run(FS / 2u);
    check("a voice, no key: exact silence", peak(buf, CTL, 2) == 0 && snd.echo[0] == 0);
    fm1_in.notes = 1u | 1u << 7 | 1u << 12;
    run(FS / 2u);
    host_render(buf, 8192);
    check("a voice and a chord: the vocoder sounds", peak(buf, 8192, 2) > 1000);
    check("  the host gets it at unity", buf[2u * 8191u] == snd.echo[2u * 31u]);
    host_frame();
    host_png("build/shots/vocoding.png");
    tap(B_REC);
    sim.signal = 0;
    run(FS / 2u);
    host_render(buf, 8192);
    check("REC: frozen, the voice gone: the chord still sounds", vc.freeze && peak(buf, 8192, 2) > 1000);
    host_frame();
    host_png("build/shots/frozen.png");
    tap(B_REC);
    sim.signal = 1;
    run(FS / 4u);

    /* the routing */
    prm[P_OUT] = 0;                              /* INTERNAL */
    host_render(buf, 2048);
    check("OUTPUT INTERNAL: the speaker sounds, the host gets silence", peak(buf, 2048, 2) > 500 &&
          peak(snd.echo, 64, 1) == 0);
    prm[P_OUT] = 1;                              /* USB */
    host_render(buf, 2048);
    check("OUTPUT USB: the speaker silent, the host gets it", peak(buf, 2048, 2) == 0 && peak(snd.echo, 64, 1) > 500);
    prm[P_OUT] = 2;
    host_render(buf, 2048);
    check("OUTPUT BOTH: both", peak(buf, 2048, 2) > 500 && peak(snd.echo, 64, 1) > 500);

    /* the reverb: a tail after the chord stops, exact silence later; none at MIX 0 */
    {
        int32_t tail_mix0, tail_mix;
        prm[P_REL] = 0;                          /* (the voices end within a block or two; the vocoder's resonators */
        prm[P_RES] = 0;                          /* ring a while, less at Q 15: the reverb's tail 0.2 s after) */
        fm1_in.notes = 0;
        host_render(buf, 8192);
        host_render(buf, 4096);
        tail_mix0 = peak(buf, 4096, 2);
        prm[P_RVMIX] = 100;
        prm[P_RVSIZE] = 50;
        fm1_in.notes = 1u | 1u << 7;
        run(FS / 2u);
        fm1_in.notes = 0;
        host_render(buf, 8192);
        host_render(buf, 4096);
        tail_mix = peak(buf, 4096, 2);
        printf("  (after the notes: %d at MIX 0, %d at MIX 1)\n", tail_mix0, tail_mix);
        check("reverb MIX 1: a tail 0.2 s after the notes end (none at MIX 0)", tail_mix > 20 && tail_mix0 == 0);
        prm[P_RVMIX] = 0;                        /* (MIX to 0: the tail runs out, then the reverb stops) */
        run(4u * FS);
        host_render(buf, 4096);
        check("reverb: the tail ends in exact silence", peak(buf, 4096, 2) == 0 && rv.lp[0] == 0.0f && rv.tail == 0);
    }
    /* the mix: the defaults (vocoder 100 %, the others 0); the dry synth alone; the dry voice alone; all reverberated */
    check("MIX defaults: CARRIER 0 %, VOCODER 100 %, PROGRAM 0 %", PRM[P_LSYN].def == 0u && PRM[P_LVOC].def == 100u &&
          PRM[P_LMOD].def == 0u);
    prm_defaults();
    prm[P_RVMIX] = 0;
    sim.on = 0;
    run(FS / 4u);
    fm1_in.notes = 1u;                           /* a key, no voice: the vocoder silent */
    run(FS / 4u);
    host_render(buf, 4096);
    check("a key, no voice, MIX at its defaults: silence", peak(buf, 4096, 2) == 0);
    prm[P_LSYN] = 100;
    host_render(buf, 4096);
    host_render(buf, 4096);
    check("CARRIER 100 %: the dry synth heard (a saw at ~-12 dB a voice)", peak(buf, 4096, 2) > 5000 && peak(buf, 4096, 2) < 14000);
    check("  mono: left = right", buf[1000] == buf[1001]);
    fm1_in.notes = 0;
    prm[P_LSYN] = 0;
    run(FS / 2u);
    sim.on = 1;                                  /* a voice, no key */
    run(FS / 2u);
    host_render(buf, 4096);
    check("a voice, no key, PROGRAM 0 %: silence", peak(buf, 4096, 2) == 0);
    prm[P_LMOD] = 100;
    host_render(buf, 4096);
    host_render(buf, 4096);
    check("PROGRAM 100 %: the dry voice heard (the input's channel 1)", peak(buf, 4096, 2) > 3000);
    prm[P_LVOC] = 0;                             /* (the voice through the reverb, the vocoder off) */
    prm[P_RVMIX] = 100;
    prm[P_RVSIZE] = 80;
    run(FS / 2u);
    sim.on = 0;                                  /* the stream stops: its ring plays out and fades (~30 ms) */
    run(3072);
    host_render(buf, 4096);
    check("the names: CARRIER, VOCODER, PROGRAM", !strcmp(PRM[P_LSYN].name, "CARRIER") &&
          !strcmp(PRM[P_LVOC].name, "VOCODER") && !strcmp(PRM[P_LMOD].name, "PROGRAM"));
    check("the dry voice goes through the reverb: a tail after it stops", peak(buf, 4096, 2) > 20 && rx.fade == 0);
    /* INPUT EXTERNAL: the carrier from USB channel 2, the modulator (and PROGRAM) from channel 1 alone; the synth off */
    sim.on = 0;
    prm_defaults();
    prm[P_RVMIX] = 0;
    run(4u * FS);
    check("INPUT: INTERNAL by default, on the GLOBAL page above OUTPUT", prm[P_INPUT] == 0u &&
          PAGE_KNOB[PG_GLO][0] == P_INPUT && PAGE_KNOB[PG_GLO][1] == P_OUT);
    fm1_in.notes = 1u;                           /* a synth note: it ends when EXTERNAL is chosen */
    run(8192);
    prm[P_INPUT] = 1;
    {   /* a host: channel 1 a 300 Hz square-ish voice (its bands), channel 2 a 110 Hz buzz (the carrier) */
        int16_t p[2u * CTL];
        uint32_t b2, k, ph = 0;
        int32_t cmax = 0;
        for (b2 = 0; b2 < FS / CTL; b2++) {
            for (k = 0; k < CTL; k++, ph++) {
                p[2u * k] = (int16_t)(((ph / 74u) & 1u) ? 8000 : -8000);
                p[2u * k + 1u] = (int16_t)((int32_t)(ph % 401u) * 40 - 8000);
            }
            uac_out_packet(p, CTL);
            host_render(buf, CTL);
            cmax = snd.car_pk > cmax ? snd.car_pk : cmax;
        }
        check("EXTERNAL: the synth off (its voices ended), the carrier USB channel 2 (peak ~8000)", syn.sounding == 0 &&
              cmax > 7500 && cmax < 8500);
        host_render(buf, 4096);              /* (the ring's leftovers: the last packets) */
        for (b2 = 0; b2 < 64u; b2++) {
            for (k = 0; k < CTL; k++, ph++) {
                p[2u * k] = (int16_t)(((ph / 74u) & 1u) ? 8000 : -8000);
                p[2u * k + 1u] = (int16_t)((int32_t)(ph % 401u) * 40 - 8000);
            }
            uac_out_packet(p, CTL);
            host_render(buf + 2u * CTL * (b2 % 32u), CTL);
        }
        check("EXTERNAL: USB channel 2 vocoded by channel 1 (sound, no key held)", peak(buf, 1024, 2) > 1000);
        prm[P_LVOC] = 0;
        prm[P_LMOD] = 100;
        for (b2 = 0; b2 < 64u; b2++) {          /* PROGRAM: channel 1 only (channel 2 at full scale must not show) */
            for (k = 0; k < CTL; k++)
                p[2u * k] = 3000, p[2u * k + 1u] = 30000;
            uac_out_packet(p, CTL);
            host_render(buf + 2u * CTL * (b2 % 32u), CTL);
        }
        check("EXTERNAL: PROGRAM is channel 1 alone (3000, not (3000 + 30000) / 2)", abs(buf[2u * 1000u] - 3000) < 30);
        prm[P_INPUT] = 0;
        for (b2 = 0; b2 < 64u; b2++) {
            for (k = 0; k < CTL; k++)
                p[2u * k] = 3000, p[2u * k + 1u] = 30000;
            uac_out_packet(p, CTL);
            host_render(buf + 2u * CTL * (b2 % 32u), CTL);
        }
        check("INTERNAL: PROGRAM is channel 1 alone too (3000)", abs(buf[2u * 1000u] - 3000) < 30);
    }
    fm1_in.notes = 0;
    prm_defaults();
    run(FS / 2u);
    fm1_in.notes = 1u;
    run(8192);
    app_audio_stop();
    host_render(buf, 1024);
    check("app_audio_stop: silent at once", peak(buf, 1024, 2) == 0);
    fm1_in.notes = 0;
}

/* ------------------------------------------------------- USB: MIC (a microphone on the port, no computer) --- */
/* usbin.c's stand-in for usb_host.c (tests/usb_host_test.c tests that against a model of the SIE) */
static void mic(void)
{
    static const char *const LONG[] = {"USB MIC: PLUG IN A MIC", "NO MIC: POWERED ADAPTER?",
                                       "LOW-SPEED USB: NOT SUPPORTED", "A HUB ON A HUB: NOT SUPPORTED",
                                       "NO MIC ON THE ADAPTER",
                                       "MIC FORMAT NOT SUPPORTED", "MIC: ABCDEFGHIJKLMNOPQRSTUVW"};
    uint32_t i;
    power_cycle();
    host_adc[FM1_ADC_MASTER] = 1023;
    mic_sim.present = 1;
    mic_sim.rate = 44100;
    sim.on = 1;
    check("USB: COMPUTER by default, KNOB 3 on GLOBAL (beside INPUT and OUTPUT)",
          prm[P_USBM] == 0u && PAGE_KNOB[PG_GLO][2] == P_USBM && !mic_on());
    set_page(PG_GLO);
    host_turn(EN_K3, 1);
    host_frame();
    check("KNOB 3 to MIC: the port the microphone's, its name in the footer",
          prm[P_USBM] == 1u && mic_on() && !strcmp(ui.msg, "MIC: SENNHEISER XS LAV USB-C"));
    host_png("build/shots/mic_global.png");
    run(FS / 4u);
    set_page(PG_VOC);
    ui.drawn_page = 0xFF;
    host_frame();
    check("VOCODER: the MIC row streaming (44.1K)", rx_state() == ST_STREAM && !strcmp(state_text(rx_state()), "44.1K"));
    host_png("build/shots/mic_vocoder.png");
    prm[P_RVMIX] = 0;
    prm[P_OUT] = 1;                              /* OUTPUT USB: no computer to hear it */
    fm1_in.notes = 1u | 1u << 7 | 1u << 12;
    run(FS / 2u);
    host_render(buf, 4096);
    check("OUTPUT USB with USB MIC: the speaker plays (no computer on the port)", peak(buf, 4096, 2) > 500);
    fm1_in.notes = 0;
    prm[P_OUT] = 2;
    mic_sim.rate = 48000;
    host_frame();
    check("a 48 kHz microphone: the resampler steers around 48000 / 44100", rx.center == 71331);
    mic_sim.rate = 44100;
    host_frame();
    check("  and 44.1 kHz around 1:1", rx.center == STEP_ONE);
    mic_sim.present = 0;                         /* unplugged: nothing comes */
    host_frame();
    run(FS / 4u);
    host_frame();
    check("no microphone: MIC NONE, the input silent", !strcmp(state_text(rx_state()), "NONE") && in_is(0, 0));
    mic_sim.why = UH_MSG_FORMAT;
    check("a microphone it cannot use: the MIC row keeps why (WRONG FORMAT)",
          !strcmp(state_text(rx_state()), "WRONG FORMAT"));
    mic_sim.why = 0;
    host_clipped = 0;
    for (i = 0; i < sizeof LONG / sizeof LONG[0]; i++) {
        msg(LONG[i], 1);
        ui_draw();
    }
    check("its messages fit the footer (a 23-letter name too)", host_clipped == 0u);
    if (host_clipped)
        printf("  (%u, the last: %s)\n", host_clipped, host_clip_what);
    mic_sim.present = 1;
    host_nor_erase();
    save_all();
    power_cycle();
    check("USB MIC is not kept: COMPUTER after a power cycle (the update path always there)",
          ui.saved == 0 && prm[P_USBM] == 0u && !mic_on());
    set_page(PG_GLO);
    host_turn(EN_K3, 1);
    host_frame();
    host_turn(EN_K3, -1);
    host_frame();
    check("KNOB 3 back to COMPUTER: the computer's port again, said", !mic_on() && !strcmp(ui.msg, "USB: COMPUTER"));
    host_nor_erase();
}

/* ------------------------------------------------------------ the panel --- */
static void panel_pages(void)
{
    static const char *const SHOT[NPAGES] = {"p00_vocoder", "p01_vocoder2", "p02_osc1", "p03_osc2", "p04_filter",
                                             "p05_env", "p06_lfo", "p07_lfo2", "p08_arp", "p09_reverb", "p10_mix",
                                             "p11_global", "p12_midi"};
    char name[64];
    uint32_t p, k;
    power_cycle();
    check("boot: VOCODER, the ICE palette, the rows drawn", ui.page == PG_VOC && T_BG == UI_PALETTES[PAL_ICE].bg &&
          ink_rows(28, 216) > 60u);
    snprintf(name, sizeof name, "build/shots/%s.png", SHOT[0]);
    host_png(name);
    frames(70);
    host_frame();
    check("lazy: nothing changed, nothing sent", host_blits == 0u);
    for (p = 1; p < NPAGES; p++) {
        host_turn(EN_SELECT, 1);
        host_frame();
        if (ui.page != p)
            break;
        snprintf(name, sizeof name, "build/shots/%s.png", SHOT[p]);
        host_png(name);
    }
    check("SELECT: through every page", p == NPAGES && ui.page == PG_MIDI);
    host_turn(EN_SELECT, 1);
    host_frame();
    check("SELECT wraps to VOCODER", ui.page == PG_VOC);
    tap(B_ENV);
    check("ENV: the ENV page", ui.page == PG_ENV);
    tap(B_LFO);
    check("LFO: the LFO page", ui.page == PG_LFO);
    tap(B_LFO);
    check("LFO again: LFO 2 (SYNC)", ui.page == PG_LFO2);
    tap(B_LFO);
    check("LFO a third time: LFO", ui.page == PG_LFO);
    tap(B_FX);
    check("FX: the REVERB page", ui.page == PG_REV);
    tap(B_GLO);
    check("GLO: the MIX page", ui.page == PG_MIX);
    tap(B_GLO);
    check("GLO again: the GLOBAL page", ui.page == PG_GLO);
    tap(B_GLO);
    check("GLO a third time: MIDI", ui.page == PG_MIDI);
    tap(B_GLO);
    check("GLO a fourth time: MIX again", ui.page == PG_MIX);
    tap(B_GLO);
    memset(host_fb, 0, sizeof host_fb);
    app_redraw = 1;
    host_frame();
    check("app_redraw: the page drawn again", ink_rows(0, 26) > 8u && !app_redraw);
    tap(B_HOME);
    check("HOME: VOCODER", ui.page == PG_VOC);

    /* the knobs drive their page's parameters */
    set_page(PG_OSC2);
    host_turn(EN_K3, 7);
    host_turn(EN_K4, -10);
    host_frame();
    check("OSC 2: KNOB 3 COARSE +7, KNOB 4 FINE -10", prm[P_COARSE] == 31u && prm[P_FINE] == 46u &&
          !strcmp(ui.msg, "OSC 2 FINE -4 CT"));
    host_turn(EN_K3, 100);
    host_frame();
    check("COARSE clamped at +24", prm[P_COARSE] == 48u && !strcmp(ui.msg, "OSC 2 COARSE +24 ST"));
    set_page(PG_LFO);
    host_turn(EN_K2, 4);
    host_frame();
    check("LFO: KNOB 2 SHAPE, a detent a shape (SQUARE)", prm[P_LSHAPE] == 4u && !strcmp(ui.msg, "LFO SHAPE SQUARE"));
    set_page(PG_FILT);
    host_turn(EN_K1, -50);
    host_frame();
    check("FILTER: KNOB 1 down to LP 199 HZ", prm[P_CUT] == 0u && !strcmp(ui.msg, "FILTER LP 199 HZ"));
    set_page(PG_OSC1);
    host_turn(EN_K4, 5);
    host_frame();
    check("an empty knob (OSC 1 KNOB 4): nothing", prm[P_MIX] == 50u);
    set_page(PG_VOC);
    check("the vocoder's defaults: RES 0.5, GAIN 0.5, NOISE 0.2, SPREAD 0.5", prm[P_RES] == 50u && prm[P_GAIN] == 50u &&
          prm[P_NOISE] == 20u && prm[P_SPREAD] == 50u);
    host_turn(EN_K1, 25);
    host_frame();
    check("VOCODER: KNOB 1 RES 0.75 \xB7 Q 41.3", prm[P_RES] == 75u && !strcmp(ui.msg, "RES 0.75 \xB7 Q 41.3"));
    host_turn(EN_K1, -80);
    host_frame();
    check("  RES 0: Q 3.0 (1.2: 3 .. 32.5 .. 50, the default 32.5 at 0.5)", prm[P_RES] == 0u &&
                                                                          !strcmp(ui.msg, "RES 0.00 \xB7 Q 3.0"));
    host_turn(EN_K1, 75);
    host_frame();

    /* the settings record */
    host_nor_erase();
    save_all();
    check("SAVE: stored, shown", ui.saved == 1 && !strcmp(ui.msg, "SAVED: EVERY SETTING"));
    power_cycle();
    check("power-on: the saved settings back", prm[P_RES] == 75u && prm[P_COARSE] == 48u && prm[P_CUT] == 0u &&
          prm[P_LSHAPE] == 4u && prm[P_FINE] == 46u);
    {
        uint8_t other[1 + NPRM];
        memset(other, 7, sizeof other);
        host_nor_erase();
        store_save(0, 0x12345678u, other, sizeof other);
        power_cycle();
        check("another app's record: the defaults", prm[P_RES] == PRM[P_RES].def && prm[P_CUT] == PRM[P_CUT].def);
    }
    {
        uint8_t old[1 + 3] = {DATA_VER, 40, 41, 42};   /* an older, shorter record: its 3 values, the rest default */
        store_save(0, APP_ID, old, sizeof old);
        power_cycle();
        check("a shorter record: its values, the rest default", prm[P_RES] == 40u && prm[P_NOISE] == 42u &&
              prm[P_CUT] == PRM[P_CUT].def);
    }
    {
        uint8_t bad[1 + NPRM];
        memset(bad, 200, sizeof bad);
        bad[0] = DATA_VER;
        bad[1 + P_LSHAPE] = 2;
        store_save(0, APP_ID, bad, sizeof bad);
        power_cycle();
        check("damaged values: each back to its default, the good ones kept", prm[P_RES] == PRM[P_RES].def &&
              prm[P_TEMPO] == 200u && prm[P_LSHAPE] == 2u && prm[P_OUT] == PRM[P_OUT].def);
    }
    {   /* a version 1 record (v0.3): its CUTOFF becomes the nearest low-pass; 1.0 (open): off */
        uint8_t v1[1 + NPRM];
        uint32_t j;
        for (j = 0; j < NPRM; j++)
            v1[1 + j] = PRM[j].def;
        v1[0] = 1;
        v1[1 + P_CUT] = 60;                      /* 20 x 900^0.6 = 1182 Hz */
        store_save(0, APP_ID, v1, sizeof v1);
        power_cycle();
        check("a v0.3 record: CUTOFF 0.60 (1.2 kHz) -> FILTER LP 1.1 .. 1.2 kHz (the nearest step)",
              prm[P_CUT] == 19u || prm[P_CUT] == 20u);
        v1[1 + P_CUT] = 100;
        store_save(0, APP_ID, v1, sizeof v1);
        power_cycle();
        check("a v0.3 record: CUTOFF 1.00 (open) -> FILTER OFF", prm[P_CUT] == 50u);
    }
    flash_ok = 0;
    save_all();
    check("no flash: SAVE FAILED", ui.saved == -1 && !strcmp(ui.msg, "SAVE FAILED"));
    flash_ok = 1;
    host_nor_erase();

    /* every page at its widest: the lint */
    power_cycle();
    for (k = 0; k < NPRM; k++) {                 /* each parameter at its longest text */
        uint32_t v, best = PRM[k].min, bw = 0;
        char b[32];
        for (v = PRM[k].min; v <= PRM[k].max; v++) {
            prm[k] = (uint8_t)v;
            prm_text(b, k);
            if ((uint32_t)text_w(&AF_M, b) > bw)
                bw = (uint32_t)text_w(&AF_M, b), best = v;
        }
        prm[k] = (uint8_t)best;
    }
    for (k = 0; k < NPK; k++)
        ui.px[k] = ui.hold[k] = BAR_W, ui.hot[k] = 1;
    for (k = 0; k < VB; k++)
        ui.band_h[k] = BAND_MAX_H;
    rx.underruns = 4000000000u;
    rx.streaming = 1;
    vc.freeze = 1;
    arp.hold = arp.on = 1;
    syn.sounding = 6;
    audio_cpu_q8 = 255;
    snd.voc_q8 = 255;
    host_clipped = 0;
    ui.overlaps = 0;
    for (p = 0; p < NPAGES; p++) {
        set_page(p);
        ui.drawn_page = 0xFF;
        ui_draw();
        snprintf(name, sizeof name, "build/shots/widest_%s.png", SHOT[p]);
        host_png(name);
    }
    msg("OSC 2 COARSE +24 ST", 0);
    ui_draw();
    prm[P_ALGO] = 7;                             /* the widest top row and RES value: FFT512, MIC NOT ANSWERING */
    prm[P_RES] = 100;
    set_page(PG_VOC);
    ui.drawn_page = 0xFF;
    ui_draw();
    host_png("build/shots/widest_fft512.png");
    prm[P_ALGO] = 0;
    prm[P_RES] = 50;
    check("layout: every page at its widest, nothing cut", host_clipped == 0u);
    if (host_clipped)
        printf("  (%u, the last: %s)\n", host_clipped, host_clip_what);
    check("layout: no label running into its value", ui.overlaps == 0u);
    audio_cpu_q8 = 0;

    /* HOME at power-on */
    power_cycle();
    host_press(B_HOME, 1);
    frames(40);
    host_press(B_HOME, 0);
    host_frame();
    check("HOME held at power-on: USB MIDI only", rx_midi_only && rx_state() == ST_OFF);
}

/* ------------------------------------------------------------ MIDI --- */
static int out_find(uint32_t status, uint32_t d1, uint32_t *d2)   /* a message MIDI out sent (drains the queue) */
{
    uint32_t pkt;
    int found = 0;
    while (host_midi_out(&pkt))
        if (!found && ((pkt >> 8) & 0xFFu) == status && (d1 == 0x100u || ((pkt >> 16) & 0x7Fu) == d1)) {
            found = 1;
            if (d2)
                *d2 = (pkt >> 24) & 0x7Fu;
        }
    return found;
}

static uint32_t count_out(uint32_t status)       /* messages of a status MIDI out sent (drains the queue) */
{
    uint32_t pkt, n = 0;
    while (host_midi_out(&pkt))
        n += ((pkt >> 8) & 0xFFu) == status;
    return n;
}

static void midi(void)
{
    uint32_t v = 0, i;
    power_cycle();
    plain_synth();
    drain_midi_out();
    /* CCs in: 0..127 onto the range, on the channel (OMNI: any) */
    host_midi(0xB4, 74, 0);
    host_render(buf, CTL);
    check("CC 74 (FILTER) 0 on channel 5, OMNI: LP at its bottom", prm[P_CUT] == 0u);
    host_midi(0xB0, 74, 127);
    host_midi(0xB0, 71, 64);
    host_render(buf, CTL);
    check("CC 74 127: FILTER 1.00 (HP top); CC 71 64: RES 0.50", prm[P_CUT] == 100u && prm[P_RES] == 50u);
    host_midi(0xB0, 80, 127);
    host_render(buf, CTL);
    check("CC 80 (FREEZE before 1.2): nothing now", !vc.freeze);
    host_midi(0xB0, 64, 127);                    /* a sustain pedal down */
    host_midi(0xB0, CC_ARP, 127);
    host_midi(0xB0, CC_HOLD, 100);
    host_render(buf, CTL);
    check("CC 64 (a sustain pedal) / 107 / 108 >= 64: FREEZE, ARP, HOLD on", vc.freeze && arp.on && arp.hold);
    host_midi(0xB0, 64, 0);
    host_midi(0xB0, CC_ARP, 0);
    host_midi(0xB0, CC_HOLD, 63);
    host_render(buf, CTL);
    check("  < 64: off", !vc.freeze && !arp.on && !arp.hold);
    check("  a CC received is not sent back", !out_find(0xB0, 0x100u, 0));
    prm[P_CUT] = 50;
    /* the channel */
    prm[P_MCHAN] = 3;
    host_midi(0xB0, 71, 0);                      /* channel 1: ignored */
    host_midi(0x90, 60, 100);
    host_render(buf, CTL);
    check("MIDI channel 3: a CC and a note on channel 1 ignored", prm[P_RES] == 50u && syn.sounding == 0);
    host_midi(0xB2, 71, 0);
    host_midi(0x92, 60, 100);
    host_render(buf, CTL);
    check("  on channel 3: taken", prm[P_RES] == 0u && syn.sounding == 1u);
    host_midi(0x82, 60, 0);
    render_car(FS / CTL * CTL);
    drain_midi_out();
    set_page(PG_VOC);
    host_turn(EN_K1, 10);                        /* a knob: its CC out on channel 3 */
    host_frame();
    host_render(buf, CTL);
    check("a knob turned: its CC out on the channel (CC 71, RES 0.10 = 13)", out_find(0xB2, 71, &v) && v == 13u);
    fm1_in.notes = 1u;
    host_render(buf, CTL);
    check("a key: note-on 53 velocity 100 on channel 3", out_find(0x92, 53, &v) && v == 100u);
    fm1_in.notes = 0;
    host_render(buf, CTL);
    prm[P_MIDIOUT] = 0;
    host_turn(EN_K1, 10);
    host_frame();
    fm1_in.notes = 1u;
    host_render(buf, CTL);
    fm1_in.notes = 0;
    host_render(buf, CTL);
    check("MIDI OUT off: no CC, no note", count_out(0xB2) == 0u && count_out(0x92) == 0u);
    prm[P_MIDIOUT] = 1;
    prm[P_MCHAN] = 0;
    render_car(FS / CTL * CTL);

    /* velocity: the level x vel / 100 */
    {
        float loud, soft;
        host_midi(0x90, 60, 127);
        render_car(8192);
        loud = fpeak(carb + 4096, 4096);
        host_midi(0x80, 60, 0);
        render_car(FS / CTL * CTL);
        host_midi(0x90, 60, 40);
        render_car(8192);
        soft = fpeak(carb + 4096, 4096);
        host_midi(0x80, 60, 0);
        render_car(FS / CTL * CTL);
        printf("  (velocity 127: %.3f, 40: %.3f)\n", loud, soft);
        check("velocity: 127 against 40, the level x 3.2 (+-10 %)", fabs(loud / soft - 127.0 / 40.0) < 0.32);
    }

    /* the transport: PLAY, MIDI Start, clock (24 a quarter: 48 a second at 120 BPM), Stop */
    drain_midi_out();
    prm[P_TEMPO] = 120;
    tap(B_PLAY);
    host_render(buf, FS / CTL * CTL);
    {
        uint32_t pkt, starts = 0, ticks = 0;
        while (host_midi_out(&pkt)) {
            starts += ((pkt >> 8) & 0xFFu) == 0xFAu;
            ticks += ((pkt >> 8) & 0xFFu) == 0xF8u;
        }
        printf("  (transport: %u start, %u ticks in 1 s)\n", starts, ticks);
        check("PLAY: MIDI Start, then 48 clocks a second at 120 BPM (+-1)", starts == 1u && ticks >= 47u && ticks <= 49u);
    }
    host_frame();
    check("  PLAY's LED lit while it runs", host_led[panel.btn[B_PLAY]] == 1 && arp.run_pub);
    tap(B_PLAY);
    host_render(buf, CTL);
    check("PLAY again: MIDI Stop", out_find(0xFC, 0x100u, 0) && !arp.run);
    prm[P_CLKOUT] = 0;
    tap(B_PLAY);
    host_render(buf, FS / 4u / CTL * CTL);
    check("CLOCK OUT off: the transport runs, nothing sent", arp.run && count_out(0xF8) == 0u && count_out(0xFA) == 0u);
    tap(B_PLAY);
    host_render(buf, CTL);
    prm[P_CLKOUT] = 1;
    drain_midi_out();

    /* the clock's source */
    prm[P_CLKSRC] = 0;                           /* INTERNAL */
    for (i = 0; i < 4u; i++) {
        host_midi(0xF8, 0, 0);
        host_render(buf, 512);
    }
    check("CLOCK INTERNAL: an incoming clock ignored", !arp.ext);
    prm[P_CLKSRC] = 2;                           /* AUTO */
    for (i = 0; i < 4u; i++) {
        host_midi(0xF8, 0, 0);
        host_render(buf, 512);
    }
    check("CLOCK AUTO: an incoming clock followed", arp.ext);
    host_render(buf, FS / CTL * CTL);
    check("  and let go 0.5 s after it stops", !arp.ext);

    /* the LFO's sync: 1/4 at 120 BPM = 2 cycles a second; a start restarts it */
    prm[P_LSYNC] = 5;
    {
        float prev = syn.lfo_ph;
        uint32_t wraps = 0, b2;
        fm1_in.notes = 1u;                       /* (the synth runs: its settings advance the LFO) */
        for (b2 = 0; b2 < FS / CTL; b2++) {
            host_render(buf, CTL);
            wraps += syn.lfo_ph < prev;
            prev = syn.lfo_ph;
        }
        check("LFO SYNC 1/4 at 120 BPM: 2 cycles a second", wraps == 2u);
        prm[P_TEMPO] = 60;
        for (wraps = 0, b2 = 0; b2 < 2u * FS / CTL; b2++) {
            host_render(buf, CTL);
            wraps += syn.lfo_ph < prev;
            prev = syn.lfo_ph;
        }
        check("  at 60 BPM: 1 a second", wraps == 2u);
        host_render(buf, 4096);
        tap(B_PLAY);
        host_render(buf, CTL);
        check("  PLAY (a start): the cycle from its top", syn.lfo_ph < 0.01f);
        tap(B_PLAY);
        fm1_in.notes = 0;
    }
    prm_defaults();
    render_car(FS / CTL * CTL);
    drain_midi_out();
}

/* ------------------------------------------------------------ the screen reader (fm1-reader) --- */
static void sr_hello(void)
{
    static const uint8_t HELLO[5] = {0x7D, 0x53, 0x52, 1, 1};   /* (between F0 and F7) */
    host_sysex_in(HELLO, sizeof HELLO);
}

/* the SAYs sent since the last call, joined with " | " into out; the flags of the last one */
static uint32_t sr_heard(char *out, uint32_t max, uint32_t *flags)
{
    static uint32_t pos;
    uint32_t i = pos, n = 0, says = 0;
    out[0] = 0;
    while (i + 6u < host_sx_out_len) {
        if (host_sx_out[i] == 0xF0 && host_sx_out[i + 1u] == 0x7D && host_sx_out[i + 4u] == 16u) {
            uint32_t j = i + 6u;
            if (flags)
                *flags = host_sx_out[i + 5u];
            if (says++ && n + 3u < max)
                out[n++] = ' ', out[n++] = '|', out[n++] = ' ';
            while (j < host_sx_out_len && host_sx_out[j] != 0xF7 && n + 1u < max)
                out[n++] = (char)host_sx_out[j++];
            out[n] = 0;
            i = j;
        }
        i++;
    }
    pos = host_sx_out_len;
    return says;
}

static void reader(void)
{
    char said[2048];
    uint32_t fl = 0;
    power_cycle();
    host_sx_out_len = 0;
    frames(10);
    check("no reader: nothing sent (a DAW on the port sees no bytes)", host_sx_out_len == 0u);
    sr_hello();
    frames(2);
    check("HELLO: answered with the name and version", host_sx_out_len > 10u && host_sx_out[4] == 1u &&
          !memcmp(host_sx_out + 6, APP_NAME " " APP_VERSION, sizeof(APP_NAME " " APP_VERSION) - 1u));
    sr_heard(said, sizeof said, &fl);
    printf("  (on HELLO: \"%s\")\n", said);
    check("  then the whole screen (in parts: SAYs of 160 at most): the page, its values, the status",
          strstr(said, "vocoder page.") && strstr(said, "resonance 0.50, gain 0.50, noise 0.20, shift 0.") && strstr(said, "freeze off") &&
          strstr(said, "0 of 6 voices") && strstr(said, "U S B audio idle") && !strstr(said, "  "));
    set_page(PG_FILT);
    frames(20);
    sr_heard(said, sizeof said, &fl);
    printf("  (a page: \"%s\")\n", said);
    check("a page: its name and values in full words",
          !strcmp(said, "filter page. factory 1, classic. filter off, key track 0 percent, envelope 0.00, L F O 0.00"));
    set_page(PG_OSC2);
    frames(20);
    sr_heard(said, sizeof said, 0);
    host_turn(EN_K3, 7);
    frames(20);
    sr_heard(said, sizeof said, &fl);
    printf("  (a knob: \"%s\")\n", said);
    check("a knob: its value, spelled out (oscillator 2 coarse plus 7 semitones)",
          !strcmp(said, "oscillator 2 coarse plus 7 semitones") && fl == SR_NOW);
    set_page(PG_FILT);
    frames(20);
    sr_heard(said, sizeof said, 0);
    host_turn(EN_K1, -45);
    frames(20);
    sr_heard(said, sizeof said, 0);
    check("  the filter: \"filter low pass 312 hertz\"", !strcmp(said, "filter low pass 312 hertz"));
    tap(B_REC);
    frames(20);
    sr_heard(said, sizeof said, 0);
    check("a button: \"freeze on, the shape held\"", !strcmp(said, "freeze on, the shape held"));
    flash_ok = 0;
    save_all();
    frames(2);
    sr_heard(said, sizeof said, &fl);
    flash_ok = 1;
    check("a failure: said as a warning (KEEP)", !strcmp(said, "save failed") && fl == SR_KEEP);
    {
        static const uint8_t WHERE[4] = {0x7D, 0x53, 0x52, 3};
        host_sysex_in(WHERE, sizeof WHERE);
        frames(2);
        sr_heard(said, sizeof said, 0);
        check("WHERE: the whole screen again", strstr(said, "filter page.") && strstr(said, "freeze on"));
    }
    {   /* no upper-case abbreviations left in any page's readout (the rules: full words) */
        uint32_t p2, bad = 0, i;
        for (p2 = 0; p2 < NPAGES; p2++) {
            char d[SR_MAX * 3u];
            set_page(p2);
            d[0] = 0;
            spk_page(d, sizeof d);
            for (i = 0; d[i]; i++)
                if (d[i] >= 'A' && d[i] <= 'Z' && !(d[i] == 'L' || d[i] == 'F' || d[i] == 'O' || d[i] == 'V' ||
                                                    d[i] == 'C' || d[i] == 'A' || d[i] == 'U' || d[i] == 'S' ||
                                                    d[i] == 'B' || d[i] == 'M' || d[i] == 'I' || d[i] == 'D' ||
                                                    d[i] == 'P' || d[i] == 'Q'))
                    bad++;
            if (p2 == PG_MIDI)
                printf("  (MIDI page: \"%s\")\n", d);
        }
        check("every page's readout: no abbreviation left (only spelled letters: L F O, U S B, MIDI)", bad == 0u);
    }
    {   /* 1.3: the new algorithms' names and knobs in words (VOCODER on LPC, PSOLA, HARMONIZE; the status) */
        static const struct { uint8_t al; const char *say; } A13[] = {
            {AL_RINGSINE, "algorithm ring sine"}, {AL_LPC, "algorithm L P C"}, {AL_LPC, "order 16"}, {AL_PSOLA, "P S O L A"},
            {AL_PSOLA, "grain 1.9 periods"}, {AL_HARMONIZE, "window 80 milliseconds"}, {AL_COMB, "resonance 0.50"}};
        uint32_t i, ok = 1, keep = prm[P_ALGO];
        set_page(PG_VOC);
        for (i = 0; i < sizeof A13 / sizeof A13[0]; i++) {
            char d[SR_MAX * 3u];
            prm[P_ALGO] = A13[i].al;
            d[0] = 0;
            spk_page(d, sizeof d);
            sp_cat(d, sizeof d, ". ");
            spk_status(d, sizeof d);
            if (!strstr(d, A13[i].say))
                ok = 0, printf("  (missing \"%s\" in \"%s\")\n", A13[i].say, d);
        }
        prm[P_ALGO] = (uint8_t)keep;
        check("screen reader: RINGSINE, LPC, PSOLA, HARMONIZE, COMB's RES in words", ok);
    }
    host_sx_out_len = 0;
    frames(400);                                 /* 6.4 s without a HELLO: the reader is gone */
    {
        uint32_t before = host_sx_out_len;
        tap(B_REC);
        frames(20);
        check("no HELLO for 5 s: the reader gone, nothing more sent", !sr_on() && host_sx_out_len == before);
    }
}

/* ------------------------------------------------------- ALGORITHM (1.2): eight vocoders --- */
static void algorithms(void)
{
    static const char *const SHOT[8] = {"moog", "roland", "korg", "paia", "ems", "bark", "fft128", "fft512"};
    char name[64];
    uint32_t a, v;
    power_cycle();
    host_adc[FM1_ADC_MASTER] = 1023;
    sim.on = 1;
    check("ALGORITHM: MOOG by default, the VOCODER page's top row", prm[P_ALGO] == 0u && ui.page == PG_VOC);
    drain_midi_out();
    host_turn(EN_ALGO, 2);
    host_frame();
    host_render(buf, CTL);                       /* (the CC leaves with the next block) */
    check("ALGORITHM turned: KORG, said, sent as CC 81", prm[P_ALGO] == 2u && !strcmp(ui.msg, "ALGORITHM KORG") &&
                                                           out_find(0xB0, 81, &v) && v == prm_to_cc(P_ALGO));
    host_midi(0xB0, 81, 127);
    host_render(buf, CTL);
    check("CC 81 127: the last offered (0..127 over them all)", prm[P_ALGO] == ALGO_MAX);
    prm[P_ALGO] = 7;                             /* FFT512 */
    host_frame();
    check("  the FFTs' RES: SMOOTH", prm[P_RES] == 50u && !strcmp(prm_label(P_RES), "SMOOTH"));
    host_turn(EN_K1, 30);
    host_frame();
    check("  KNOB 1 on an FFT: SMOOTH 0.80 \xB7 768 HZ (its width)", !strcmp(ui.msg, "SMOOTH 0.80 \xB7 768 HZ"));
    host_turn(EN_K1, -30);
    for (a = 0; a < 8u; a++) {                   /* each one sounding, and its screen */
        prm[P_ALGO] = (uint8_t)a;
        fm1_in.notes = 1u | 1u << 7 | 1u << 12;
        run(FS / 4u);
        host_render(buf, 4096);
        set_page(PG_VOC);
        ui.drawn_page = 0xFF;
        host_frame();
        snprintf(name, sizeof name, "build/shots/algo_%s.png", SHOT[a]);
        host_png(name);
        snprintf(name, sizeof name, "%s: sounds, its bars (%u: the bands; FFT128 all 64 bins, FFT512 the first 240)",
                 ALGO_N[a], vc.pub_n);
        check(name, peak(buf, 4096, 2) > 500 && vc.pub_n == (a < 6u ? VBANK[a].n : a == 6u ? 64u : 240u));
    }
    fm1_in.notes = 0;
    /* VOCODER 2: the slew */
    set_page(PG_VOC);
    tap(B_HOME);
    host_frame();
    check("HOME on VOCODER: VOCODER 2, ATTACK 2.0 MS and RELEASE 20 MS by default (MOOG's)", ui.page == PG_VOC2 &&
          PAGE_KNOB[PG_VOC2][0] == P_VATK && (prm_text(name, P_VATK), !strcmp(name, "2.0 MS")) &&
          (prm_text(name, P_VREL), !strcmp(name, "20 MS")));
    host_png("build/shots/vocoder2.png");
    drain_midi_out();
    host_turn(EN_K1, 80);
    host_turn(EN_K2, 80);
    host_frame();
    host_render(buf, CTL);
    check("  KNOB 1 / 2 to the top: ATTACK 500 MS, RELEASE 5.00 S, sent as CC 82 / 83",
          (prm_text(name, P_VATK), !strcmp(name, "500 MS")) && !strcmp(ui.msg, "VOCODER 2 RELEASE 5.00 S") &&
              out_find(0xB0, 83, &v) && v == 127u);
    host_midi(0xB0, 82, 0);
    host_render(buf, CTL);
    check("  CC 82 0: ATTACK 0.5 MS", prm[P_VATK] == 0u && (prm_text(name, P_VATK), !strcmp(name, "0.5 MS")));
    check("  KNOB 3: SPREAD (swapped with SHIFT)", PAGE_KNOB[PG_VOC2][2] == P_SPREAD);
    set_page(PG_VOC);
    check("VOCODER KNOB 4: SHIFT, 0 by default", PAGE_KNOB[PG_VOC][3] == P_SHIFT &&
                                                  (prm_text(name, P_SHIFT), !strcmp(name, "0")));
    prm[P_ALGO] = 0;
    host_turn(EN_K4, 3);
    host_frame();
    check("  SHIFT +3 on MOOG: SHIFT +3 BANDS", !strcmp(ui.msg, "SHIFT +3 BANDS"));
    host_turn(EN_K4, 40);
    host_frame();
    check("  its reach on MOOG: +15 BANDS", prm[P_SHIFT] == 128u + 15u);
    prm[P_ALGO] = 7;
    host_midi(0xB0, 84, 127);
    host_render(buf, CTL);
    check("  CC 84 127 on FFT512: +127 BINS (the reach follows the algorithm)",
          prm[P_SHIFT] == 255u && (prm_text(name, P_SHIFT), !strcmp(name, "+127 BINS")));
    prm[P_ALGO] = 3;
    check("  PAIA after that: +7 BANDS (within its reach)", (prm_text(name, P_SHIFT), !strcmp(name, "+7 BANDS")));
    host_midi(0xB0, 84, 64);
    host_render(buf, CTL);
    check("  CC 84 64: none", prm[P_SHIFT] == 128u);
    prm[P_ALGO] = 0;
    set_page(PG_VOC2);
    tap(B_HOME);
    host_frame();
    check("  HOME again: VOCODER", ui.page == PG_VOC);
    prm[P_ALGO] = 4;
    host_nor_erase();
    save_all();
    power_cycle();
    check("SAVE keeps the algorithm (EMS after a power cycle)", prm[P_ALGO] == 4u);
    check("  and the slew (ATTACK 0.5 MS, RELEASE 5.00 S)", prm[P_VATK] == 0u && prm[P_VREL] == 100u);
    host_nor_erase();
}

/* ------------------------------------------------------- RING, RINGSINE, COMB (1.3) --- */
static double buf_tone(uint32_t n, double hz)    /* |DFT| of buf's left channel at hz (Hann), normalised */
{
    double re = 0, im = 0;
    uint32_t i;
    for (i = 0; i < n; i++) {
        double w = 0.5 - 0.5 * cos(2 * M_PI * i / n), x = (double)buf[2u * i] / 32768.0;
        re += x * w * cos(2 * M_PI * hz * i / 44100.0);
        im += x * w * sin(2 * M_PI * hz * i / 44100.0);
    }
    return sqrt(re * re + im * im) / n;
}

static float rms_q15(const int32_t *b, uint32_t n)   /* the left channel's level, 0 .. 1 */
{
    double e = 0;
    uint32_t i;
    for (i = 0; i < n; i++)
        e += (double)b[2u * i] * b[2u * i];
    return (float)(sqrt(e / n) / 32768.0);
}

static void feed_noise(uint32_t blocks, int16_t amp)   /* the voice: white noise (amp < 0: a steady -amp), CTL frames
                                                         * a block, rendered; the last 8192 frames kept in buf */
{
    static uint32_t r = 12345;
    static int32_t keep[2u * 8192u];
    int16_t p[2u * CTL];
    uint32_t b, i, k = 0;
    for (b = 0; b < blocks; b++) {
        for (i = 0; i < CTL; i++) {
            r = r * 1664525u + 1013904223u;
            p[2u * i] = p[2u * i + 1u] = amp < 0 ? (int16_t)-amp : (int16_t)((int32_t)(r >> 16) * amp / 32768);
        }
        uac_out_packet(p, CTL);
        host_render(buf, CTL);
        if (b + 8192u / CTL >= blocks)
            memcpy(keep + 2u * CTL * k++, buf, sizeof(int32_t) * 2u * CTL);
    }
    memcpy(buf, keep, sizeof keep);
}

/* a sung vowel for the levels: a 150 Hz pulse train (5 Hz vibrato, +-1 %) through three formants (two-pole
 * resonators), "ah" (700, 1220, 2600 Hz) and "ee" (300, 2300, 3000) by turns, half a second each, ~-16 dBFS RMS; k: its
 * sample index (0 starts it over, the same for every algorithm and note) */
static int16_t sing(uint32_t k)
{
    static double ph, y[3][2];
    static const double F[2][3] = {{700, 1220, 2600}, {300, 2300, 3000}}, G[3] = {1.0, 0.5, 0.25};
    double t = k / (double)FS, x, out = 0;
    uint32_t j, v = (k / (FS / 2u)) & 1u;
    if (!k)
        ph = 0, memset(y, 0, sizeof y);
    ph += 150.0 * (1.0 + 0.01 * sin(2 * M_PI * 5.0 * t)) / FS;
    x = 0;
    if (ph >= 1.0)
        ph -= 1.0, x = 1.0;                      /* (one pulse a period) */
    for (j = 0; j < 3; j++) {
        double r = exp(-M_PI * 80.0 / FS), c = 2 * r * cos(2 * M_PI * F[v][j] / FS), o = x * (1 - r) + c * y[j][0] - r * r * y[j][1];
        y[j][1] = y[j][0], y[j][0] = o;
        out += G[j] * o;
    }
    out *= 110000.0;
    return (int16_t)(out > 32767 ? 32767 : out < -32767 ? -32767 : out);
}

/* every algorithm's level against MOOG's through the whole chain (1.6; the author: "level all of them"): the FM-1's
 * own synth at its power-on defaults as the carrier, the sung vowels above, the reverb off; one note at a time, six
 * across the keys (C3 F3 C4 G4 C5 G5: each vocoder's bands catch the synth's harmonics differently from note to note,
 * up to ~8 dB), their levels in dB averaged. SND_LEVEL (sound.c) and the resynthesis trims (resyn.c) keep each
 * algorithm's average within 1 dB of MOOG's */
#define LV_NOTES 6u
static void levels(void)
{
    static const uint8_t OCT[LV_NOTES] = {2, 3, 3, 3, 3, 3}, BIT[LV_NOTES] = {7, 0, 7, 14, 19, 26};
    static const char *const NN[LV_NOTES] = {"C3", "F3", "C4", "G4", "C5", "G5"};
    double db[ALGO_MAX + 1u][LV_NOTES], avg[ALGO_MAX + 1u], worst = 0;
    char what[220];
    uint32_t a, b, i, k, nt;
    int len = 0;
    power_cycle();
    host_adc[FM1_ADC_MASTER] = 1023;
    sim.on = 0;
    prm[P_RVMIX] = 0;
    for (a = 0; a <= ALGO_MAX; a++) {
        prm[P_ALGO] = (uint8_t)a;
        avg[a] = 0;
        for (nt = 0; nt < LV_NOTES; nt++) {
            int16_t p[2u * CTL];
            double e = 0;
            uint32_t n = 0;
            fm1_in.notes = 0;
            run(FS / 8u);                        /* (the last note released) */
            prm[P_OCT] = OCT[nt];
            fm1_in.notes = 1u << BIT[nt];
            run(FS / 8u);                        /* (its attack) */
            for (k = 0, b = 0; k < 5u * FS / 4u; b++) {   /* 0.25 s in, then 1 s measured: half "ah", half "ee" */
                for (i = 0; i < CTL; i++, k++)
                    p[2u * i] = p[2u * i + 1u] = sing(k);
                uac_out_packet(p, CTL);
                host_render(buf, CTL);
                if (k > FS / 4u)
                    for (i = 0; i < 2u * CTL; i++)
                        e += (double)buf[i] * buf[i], n++;
            }
            db[a][nt] = 20 * log10(sqrt(e / n) / 32768 + 1e-9);
            avg[a] += db[a][nt] / LV_NOTES;
        }
    }
    fm1_in.notes = 0;
    prm[P_OCT] = 3;
    printf("  level by note, dBFS RMS: ");
    for (nt = 0; nt < LV_NOTES; nt++)
        printf("%6s", NN[nt]);
    printf("\n");
    for (a = 0; a <= ALGO_MAX; a++) {
        printf("  %-24s", ALGO_N[a]);
        for (nt = 0; nt < LV_NOTES; nt++)
            printf("%6.1f", db[a][nt]);
        printf("\n");
    }
    for (a = 1; a <= ALGO_MAX; a++) {
        double r = avg[a] - avg[0];
        worst = fabs(r) > fabs(worst) ? r : worst;
        len += snprintf(what + len, sizeof what - (size_t)len, "%s%s %+.1f", a == 1 ? "" : " ", ALGO_N[a], r);
    }
    printf("  levels against MOOG's (dB): %s\n", what);
    snprintf(what, sizeof what, "levels: all thirteen within 1 dB of MOOG on average (worst %+.1f; the synth, sung vowels, "
             "six notes)", worst);
    check(what, fabs(worst) < 1.0);
    prm[P_ALGO] = 0;
}

/* carrier presets (1.6, presets.c): PRESETS, the "*", revert, the SAVE screen, a power cycle, SAVE held, Program
 * Change in and out, a record from before 1.6, the screen reader */
static uint32_t pc_out(void)                     /* the last Program Change sent since the last call (0x100: none) */
{
    uint32_t pkt, got = 0x100u;
    while (host_midi_out(&pkt))
        if (((pkt >> 8) & 0xF0u) == 0xC0u)
            got = (pkt >> 16) & 0x7Fu;
    return got;
}

static int matches(uint32_t index)               /* the synth's parameters are that preset's */
{
    uint32_t i;
    for (i = 0; i < NCAR; i++)
        if (prm[CAR[i]] != preset_at(index)->p[i])
            return 0;
    return 1;
}

static void presets(void)
{
    char b[48], said[2048];
    uint32_t i, ok = 1, t0;
    host_nor_erase();
    power_cycle();
    run(CTL * 8u);
    pc_out();
    for (i = 0; i < NFACT; i++) {                /* the factory sounds: within every range, names that fit */
        preset_t p = FACTORY[i];
        preset_check(&p, NCAR);
        ok &= !memcmp(&p, &FACTORY[i], sizeof p) && strlen(FACTORY[i].name) <= NAME_EDIT;
    }
    check("presets: 16 factory sounds, every value in range, names of 10 at most", ok);
    check("power-on (nothing stored): F1 CLASSIC, the synth's defaults, not edited", preset_cur() == 0u && matches(0) &&
          !preset_edited() && !strcmp(FACTORY[0].name, "CLASSIC"));
    for (i = 0, ok = 1; i < NUSER; i++)
        ok &= !strcmp(user[i].name, "INIT") && !memcmp(user[i].p, INIT_SOUND.p, sizeof INIT_SOUND.p);
    check("  the 32 user slots: INIT", ok);
    /* PRESETS: loads as it turns; the vocoder and everything else stay */
    prm[P_ALGO] = 3, prm[P_RES] = 77, prm[P_RVMIX] = 33, prm[P_ARPRATE] = 4, prm[P_LVOC] = 80;
    set_page(PG_OSC1);
    host_turn(EN_PRESET, 2);
    frames(2);
    run(CTL * 8u);
    check("PRESETS +2: F3 CHOIR, its sound, a Program Change 2 out", preset_cur() == 2u && matches(2) &&
          !strcmp(ui.msg, "F3 CHOIR") && pc_out() == 2u);
    check("  the vocoder, reverb, arp and mix untouched", prm[P_ALGO] == 3u && prm[P_RES] == 77u && prm[P_RVMIX] == 33u &&
          prm[P_ARPRATE] == 4u && prm[P_LVOC] == 80u);
    b[0] = 0;
    pname_text(b);
    check("  the synth pages show it: \"F3  CHOIR\"", !strcmp(b, "F3  CHOIR"));
    ui.drawn_page = 0xFF;
    frames(1);
    host_png("build/shots/preset_osc1.png");
    host_turn(EN_K1, 5);                         /* OSC 1 WAVE turned: edited */
    frames(2);
    b[0] = 0;
    pname_text(b);
    check("a knob turned: edited (\"F3  CHOIR *\")", preset_edited() && !strcmp(b, "F3  CHOIR *"));
    host_turn(EN_PRESET, -100);
    frames(2);
    check("PRESETS to the start: F1, no wrap", preset_cur() == 0u && matches(0));
    host_turn(EN_PRESET, 100);
    frames(2);
    check("  to the end: U32", preset_cur() == NPRESETS - 1u && !strcmp(ui.msg, "U32 INIT"));
    host_turn(EN_PRESET, -(int32_t)(NPRESETS - 1u - 4u));   /* F5 BRASS */
    frames(2);
    /* revert: HOME held (after the power-on window) */
    host_turn(EN_K2, -7);                        /* (OSC 1 SHAPE) */
    frames(200);                                 /* (3.2 s: past the window) */
    set_page(PG_FILT);
    t0 = fm1_ms;
    host_press(B_HOME, 1);
    while (fm1_ms - t0 < REVERT_MS + 50u)
        host_frame();
    host_press(B_HOME, 0);
    frames(2);
    check("HOME held: reverted to F5 BRASS, the page kept", preset_cur() == 4u && matches(4) && !preset_edited() &&
          ui.page == PG_FILT && !strcmp(ui.msg, "REVERTED: F5 BRASS"));
    /* the SAVE screen: a tap opens it */
    host_turn(EN_K1, -10);                       /* (FILTER: an edit to keep) */
    frames(2);
    tap(B_SAVE);
    check("SAVE tapped: the SAVE screen (U01, the current sound, its preset's name)", ui.saving && ui.save_slot == 0u &&
          ui.save_src == 0u && !strncmp(ui.nm, "BRASS     ", NAME_EDIT));
    ui.drawn_page = 0xFF;
    frames(1);
    host_png("build/shots/preset_save.png");
    host_turn(EN_PRESET, 2);                     /* U03 */
    host_turn(EN_K3, 2);                         /* the second word: CHOIR */
    frames(2);
    host_turn(EN_K1, 6);                         /* the cursor to the 7th cell */
    host_turn(EN_K2, 2);                         /* space -> A -> B */
    frames(2);
    check("  PRESETS the slot, KNOB 3 a word, KNOB 1 / 2 a letter: U03 \"CHOIR B\"", ui.save_slot == 2u &&
          !strncmp(ui.nm, "CHOIR B   ", NAME_EDIT));
    tap(B_SAVE);
    check("SAVE: stored in U03, the sound now from it", !ui.saving && !strcmp(user[2].name, "CHOIR B") &&
          preset_cur() == NFACT + 2u && !preset_edited() && !strcmp(ui.msg, "SAVED U03 CHOIR B"));
    {   /* the stored sound is the one that was playing */
        preset_t now;
        preset_take(&now);
        check("  with the edited sound", !memcmp(now.p, user[2].p, sizeof now.p) && user[2].p[7] == FACTORY[4].p[7] - 10u);
    }
    /* cancel: any other button */
    tap(B_SAVE);
    host_turn(EN_K4, 1);
    frames(2);
    i = vc.freeze;
    tap(B_REC);
    check("another button cancels: nothing stored, the button not acted on", !ui.saving && !strcmp(user[2].name, "CHOIR B") &&
          vc.freeze == i && !strcmp(ui.msg, "SAVE CANCELLED"));
    /* a factory sound into a slot, then INIT clearing it: the sound playing stays */
    tap(B_SAVE);
    host_turn(EN_PRESET, 2);                     /* U05 (it opens on U03, where the sound came from) */
    host_turn(EN_ALGO, 9);                       /* F9 DARK */
    frames(2);
    check("  ALGORITHM: what to store (F9 DARK, its name)", ui.save_src == 9u && !strncmp(ui.nm, "DARK      ", NAME_EDIT));
    tap(B_SAVE);
    check("  stored: U05 = DARK, the sound playing still U03's", !strcmp(user[4].name, "DARK") &&
          !memcmp(user[4].p, FACTORY[8].p, sizeof user[4].p) && preset_cur() == NFACT + 2u &&
          !strcmp(ui.msg, "U05 = DARK"));
    tap(B_SAVE);
    host_turn(EN_PRESET, 2);
    host_turn(EN_ALGO, 40);                      /* to INIT */
    frames(2);
    tap(B_SAVE);
    check("  INIT clears a slot (U05 CLEARED)", !strcmp(user[4].name, "INIT") && !strcmp(ui.msg, "U05 CLEARED"));
    /* the user slots survive a power cycle (no SAVE held: they are stored at once) */
    power_cycle();
    run(CTL * 8u);
    pc_out();
    check("power cycle: U03 CHOIR B still there; the settings (not saved) back to F1", !strcmp(user[2].name, "CHOIR B") &&
          preset_cur() == 0u);
    host_midi(0xC0, 18, 0);                      /* Program Change 18: U03 */
    run(CTL * 8u);
    frames(2);
    run(CTL * 8u);
    check("Program Change 18 in: U03, not echoed", preset_cur() == NFACT + 2u && matches(NFACT + 2u) && pc_out() == 0x100u);
    host_midi(0xC0, 100, 0);
    run(CTL * 8u);
    frames(2);
    check("  Program Change 100: none (U03 stays)", preset_cur() == NFACT + 2u);
    /* SAVE held: every setting, the preset and its edits with them */
    set_page(PG_ENV);
    host_turn(EN_K4, 9);                         /* RELEASE: edited */
    frames(2);
    save_all();
    check("SAVE held: every setting (not the SAVE screen)", !ui.saving && !strcmp(ui.msg, "SAVED: EVERY SETTING"));
    power_cycle();
    check("  power-on: U03, edited as it was", preset_cur() == NFACT + 2u && preset_edited());
    /* the screen reader: the preset on the synth pages, the SAVE screen */
    {
        uint32_t fl;
        static const uint8_t HELLO[4] = {0x7D, 0x53, 0x52, 1};
        host_sysex_in(HELLO, sizeof HELLO);
        frames(20);
        sr_heard(said, sizeof said, 0);
        set_page(PG_OSC2);
        frames(20);
        sr_heard(said, sizeof said, &fl);
        printf("  (a synth page: \"%s\")\n", said);
        check("screen reader: a synth page says its preset (user 3, choir b, edited)",
              !strncmp(said, "oscillator 2 page. user 3, choir b, edited.", 43));
        tap(B_SAVE);
        frames(20);
        sr_heard(said, sizeof said, 0);
        printf("  (the SAVE screen: \"%.80s...\")\n", said);
        check("  the SAVE screen when it opens: the slot, the source, the name", strstr(said, "save to user 3, now holding choir b") &&
              strstr(said, "from the current sound") && strstr(said, "name choir b"));
        host_turn(EN_PRESET, 1);
        frames(20);
        sr_heard(said, sizeof said, 0);
        check("  a slot turned: \"save to user 4, now holding init\"", !strcmp(said, "save to user 4, now holding init"));
        host_turn(EN_K1, 1);
        frames(20);
        sr_heard(said, sizeof said, 0);
        check("  the cursor: \"position 2, h\"", !strcmp(said, "position 2, h"));
        tap(B_HOME);
        frames(20);
        sr_heard(said, sizeof said, 0);
        check("  cancelled: said", strstr(said, "save cancelled") != 0);
    }
    /* a settings record from before 1.6 (no P_PRESET): F1 if the sound is F1's, else NEW */
    {
        uint8_t r[1 + NPRM];
        prm_defaults();
        r[0] = DATA_VER;
        memcpy(r + 1, prm, NPRM);
        r[1 + P_W1] = 100;                       /* (not F1's) */
        store_save(0, APP_ID, r, 1 + P_PRESET);
        power_cycle();
        check("a record from before 1.6, an edited sound: NEW", preset_cur() == PRESET_NEW && prm[P_W1] == 100u);
        b[0] = 0;
        pname_text(b);
        check("  shown \"NEW  SOUND\"", !strcmp(b, "NEW  SOUND"));
        host_turn(EN_PRESET, 1);
        frames(2);
        check("  PRESETS from NEW: F1", preset_cur() == 0u);
    }
    host_nor_erase();
    power_cycle();
}

static void ring_comb(void)
{
    uint32_t i;
    double h1, h2, mid;
    char name[64];
    power_cycle();
    host_adc[FM1_ADC_MASTER] = 1023;
    sim.on = 0;
    prm[P_RVMIX] = 0;
    check("ALGORITHM: RING, RINGSINE, COMB, LPC, PSOLA, HARMONIZE after FFT512", PRM[P_ALGO].max == AL_HARMONIZE &&
          !strcmp(ALGO_N[AL_RING], "RING") && !strcmp(ALGO_N[AL_RINGSINE], "RINGSINE") && !strcmp(ALGO_N[AL_COMB], "COMB") &&
          !strcmp(ALGO_N[AL_LPC], "LPC") && !strcmp(ALGO_N[AL_PSOLA], "PSOLA") &&
          !strcmp(ALGO_N[AL_HARMONIZE], "HARMONIZE"));
    /* RINGSINE: the voices are sines: with a steady voice (DC), A3 alone, no 440 */
    prm[P_ALGO] = AL_RINGSINE;
    prm[P_CUT] = 50;                             /* (the filter off) */
    fm1_in.notes = 1u << 4;                      /* A3, 220 Hz */
    feed_noise(800, -8000);                      /* (a steady voice) */
    h1 = buf_tone(8192, 220.0), h2 = buf_tone(8192, 440.0) + buf_tone(8192, 660.0);
    check("RINGSINE: A3 x a steady voice: a sine (harmonics 40 dB under)", h1 > 0.001 && h2 < h1 * 0.01);
    prm[P_ALGO] = AL_RING;                       /* RING: the synth's saws, their harmonics */
    feed_noise(800, -8000);
    h1 = buf_tone(8192, 220.0), h2 = buf_tone(8192, 440.0);
    check("RING: A3's saw x a steady voice: its harmonics there", h2 > h1 * 0.1);
    /* COMB: noise in; no note: nothing; A3: its harmonics ring (RES the feedback) */
    prm[P_ALGO] = AL_COMB;
    fm1_in.notes = 0;
    feed_noise(400, 8000);
    check("COMB: no note, the voice in: nothing out (the carrier disengaged)", peak(buf, 8192, 2) == 0);
    prm[P_RES] = 95;
    fm1_in.notes = 1u << 4;
    feed_noise(900, 1500);                       /* (the last 8192 frames of it in buf; quiet: COMB levelled on sung
                                                  * vowels rings white noise far louder, into the soft clip) */
    h1 = buf_tone(8192, 220.0) + buf_tone(8192, 440.0) + buf_tone(8192, 660.0);
    mid = buf_tone(8192, 330.0) + buf_tone(8192, 550.0) + buf_tone(8192, 770.0);
    {
        char what[96];
        snprintf(what, sizeof what, "COMB A3, RES 0.95: noise rings at 220 Hz's harmonics (%.0f dB over between)",
                 20 * log10(h1 / (mid + 1e-12)));
        check(what, h1 > mid * 5.0);
    }
    {   /* RES stays RES on COMB (1.6), the feedback its fourth root x 0.999: 0.84 at 0.50 */
        syn_set_t st;
        prm[P_RES] = 50;
        syn_settings(&st, CTL);
        check("  RES is RES on COMB; 0.50 is feedback 0.84 (0.999 x its fourth root)", !strcmp(prm_label(P_RES), "RES") &&
              fabsf(st.fb - 0.840f) < 0.002f);
        prm[P_RES] = 100;
        syn_settings(&st, CTL);
        check("  RES 1.00: feedback 0.999", fabsf(st.fb - 0.999f) < 0.0005f);
        prm[P_RES] = 0;
        syn_settings(&st, CTL);
        check("  RES 0: no feedback", st.fb == 0.0f);
        prm[P_RES] = 50;
    }
    /* COMB's level against MOOG's: a C4 held, a noise voice, RES 0.5 and 1.0 (feedback 0.999: no blowing up) */
    {
        double moog, comb, top;
        char what[120];
        uint32_t j, finite = 1;
        prm[P_RES] = 50;
        fm1_in.notes = 1u << 7;                  /* C4 */
        sim.on = 1;                              /* (the simulated voice: harmonic, as a singer's) */
        prm[P_ALGO] = 0;
        run(FS);                                 /* (the stream from feed_noise gone, the voice's level settled first) */
        run(FS / 2u);
        host_render(buf, 8192);
        moog = (double)rms_q15(buf, 8192);
        prm[P_ALGO] = AL_COMB;
        run(FS / 2u);
        host_render(buf, 8192);
        comb = (double)rms_q15(buf, 8192);
        prm[P_RES] = 100;
        run(FS);
        host_render(buf, 8192);
        top = (double)rms_q15(buf, 8192);
        sim.on = 0;
        for (j = 0; j < 2u * 8192u; j++)
            finite &= buf[j] > -40000 && buf[j] < 40000;
        snprintf(what, sizeof what, "COMB: level against MOOG's %+.1f dB at RES 0.5, %+.1f at 1.0 (feedback 0.999)",
                 20 * log10(comb / moog), 20 * log10(top / moog));
        check(what, comb > moog * 0.5 && comb < moog * 4.0 && top > moog * 0.05 && finite);   /* (its level: levels()) */
        prm[P_RES] = 50;
    }
    fm1_in.notes = 0;
    /* LPC and PSOLA: VOCODER's knobs follow the algorithm; their screens */
    prm[P_ALGO] = AL_LPC;
    set_page(PG_VOC);
    check("LPC: VOCODER's knobs ORDER, GAIN, UNVOICED, GLIDE", page_knob(PG_VOC, 0) == P_LORD &&
          page_knob(PG_VOC, 1) == P_GAIN && page_knob(PG_VOC, 2) == P_LUNV && page_knob(PG_VOC, 3) == P_LGLIDE);
    host_turn(EN_K1, 8);
    host_frame();
    check("  KNOB 1: ORDER 24", prm[P_LORD] == 24u && !strcmp(ui.msg, "ORDER 24"));
    host_turn(EN_K4, 20);
    host_frame();
    check("  KNOB 4: GLIDE 150 MS", !strcmp(ui.msg, "GLIDE 150 MS"));
    ui.drawn_page = 0xFF;
    host_frame();
    host_png("build/shots/algo_lpc.png");
    prm[P_ALGO] = AL_PSOLA;
    check("PSOLA: GRID, GAIN, GRAIN (KNOB 4 none)", page_knob(PG_VOC, 0) == P_HGRID && page_knob(PG_VOC, 2) == P_HGRAIN &&
                                                          page_knob(PG_VOC, 3) == NONE);
    host_turn(EN_K3, 80);
    host_frame();
    check("  KNOB 3 to the top: GRAIN 4.0 P (periods)", prm[P_HGRAIN] == 100u && !strcmp(ui.msg, "GRAIN 4.0 P"));
    ui.drawn_page = 0xFF;
    host_frame();
    host_png("build/shots/algo_harmony.png");
    prm[P_ALGO] = AL_HARMONIZE;
    check("HARMONIZE: WINDOW, GAIN, DELAY, FEEDBACK (80 MS by default)", page_knob(PG_VOC, 0) == P_ZWIN &&
          page_knob(PG_VOC, 2) == P_ZDELAY && page_knob(PG_VOC, 3) == P_ZFB && (prm_text(name, P_ZWIN), !strcmp(name, "80 MS")));
    ui.drawn_page = 0xFF;
    host_frame();
    host_png("build/shots/algo_harmonize.png");
    prm[P_ALGO] = AL_RING;                       /* the notes on 88 bars, A0 .. C8 */
    fm1_in.notes = 1u << 7 | 1u << 11 | 1u << 14;   /* (C4, E4, G4) */
    run(FS / 4u);
    ui.drawn_page = 0xFF;
    host_frame();
    host_png("build/shots/algo_ring_keys.png");
    {
        uint32_t lit = 0;
        for (i = 0; i < 88u; i++)
            lit += ui.band_h[i] != 0;
        check("RING: the notes on 88 bars (C4 E4 G4: three lit), A0 .. C8", vc.pub_n == 88u && lit == 3u);
    }
    fm1_in.notes = 0;
    run(FS);
    host_clipped = 0;
    ui.overlaps = 0;
    prm[P_LORD] = 32, prm[P_LUNV] = 100, prm[P_LGLIDE] = 100, prm[P_HGRID] = 100, prm[P_HGRAIN] = 100;
    prm[P_ZWIN] = 200, prm[P_ZDELAY] = 150, prm[P_ZFB] = 95;
    for (i = AL_LPC; i <= AL_HARMONIZE; i++) {
        prm[P_ALGO] = (uint8_t)i;
        ui.drawn_page = 0xFF;
        ui_draw();
    }
    check("  their widest values fit (nothing cut, no label into its value)", host_clipped == 0u && ui.overlaps == 0u);
    if (host_clipped)
        printf("  (%u, the last: %s)\n", host_clipped, host_clip_what);
    prm_defaults();
    prm[P_ALGO] = 0;
    prm[P_RES] = 50;
}

/* ---------------------------------------------------------------- USB audio --- */
/* the USB audio input (usb.c, Felucca's) fed by the app (sound.c snd_usb_tap): a simulated host takes a packet a ms
 * (44 / 45 frames, +-1 to hold the ring) while the renders run in halves, as audio.c and TIMER5 do on the unit */
#define UH_MAX (2u * 44100u)
static uint32_t uh_got[UH_MAX];                          /* the frames the host received (L | R << 16) */
static uint32_t uh_34[UH_MAX];                           /* ... their channels 3 | 4 << 16 */
static uint32_t uh_n;
static int32_t uh_out[2u * UH_MAX];                     /* what the codec got, in the same time */
static uint32_t uh_out_n;
static void usb_run(uint32_t halves)
{
    static uint64_t rendered, taken_ms;
    uint32_t h, k;
    for (h = 0; h < halves; h++) {
        uac_render_start();
        host_render(uh_out + 2u * uh_out_n, HALF_FRAMES);
        uh_out_n += HALF_FRAMES;
        rendered += HALF_FRAMES;
        while (taken_ms < rendered * 1000u / 44100u) {  /* the host's 1 ms frames in that time */
            uint32_t d[64 * UA_W], n = uac_packet(d);
            for (k = 0; k < n && uh_n < UH_MAX; k++) {
                uh_got[uh_n] = d[k * UA_W];
                uh_34[uh_n++] = UA_W > 1u ? d[k * UA_W + 1u] : 0u;
            }
            taken_ms++;
        }
    }
}
static void uh_start(void)                              /* a host selects alt 1 and reads */
{
    usb.up = 1;
    usb.config = 1;
    uac_stream(1);
    uac.flowing = 1;
    uh_n = uh_out_n = 0;
}
static int16_t uh_l(uint32_t i) { return (int16_t)(uh_got[i] & 0xFFFFu); }
static int16_t uh_r(uint32_t i) { return (int16_t)(uh_got[i] >> 16); }
static int32_t uh_peak(uint32_t from)                   /* the stream's left peak from frame from on */
{
    int32_t pk = 0;
    uint32_t i;
    for (i = from; i < uh_n; i++)
        if (abs(uh_l(i)) > pk)
            pk = abs(uh_l(i));
    return pk;
}
static void master(uint32_t v)                          /* the MASTER pot, read and settled */
{
    host_adc[FM1_ADC_MASTER] = v;
    frames(400);
}

/* a decoder as a computer's would be (docs/SCREEN_STREAM.md), from the host's words alone: find a block's sync, check
 * the header and the Fletcher-32 (plain mod 65535 here, not the firmware's folds), draw its half from the palette */
static uint16_t dec_img[240 * 240];
static uint16_t dec_w[2][UH_MAX];
/* 1-bit (FELUCCA_SCROUT_BITS 1, version 2): a block of 1838 words a half, the colours of 0 and 1, 16 pixels a word */
static int dec_half(const uint16_t *w, uint32_t n, uint32_t from, uint32_t want_half, uint32_t *frame, uint32_t *at)
{
    uint32_t p, i;
    for (p = from; p + SO_BLOCK <= n; p++) {
        uint32_t s1 = 0, s2 = 0;
        if (w[p] != 0x464Du || w[p + 1] != 0x3120u || w[p + 2] != 0x5343u || w[p + 3] != 0x524Eu)
            continue;
        if (w[p + 4] != (2u << 8 | want_half) || w[p + 6] != 120u * want_half || w[p + 7] != 120u)
            continue;
        for (i = 4; i < 1810u; i++) {
            s1 = (s1 + w[p + i]) % 65535u;
            s2 = (s2 + s1) % 65535u;
        }
        if (w[p + 1810] != s1 || w[p + 1811] != s2)
            continue;
        for (i = 0; i < 1800u; i++) {
            uint32_t word = w[p + 10 + i], k;
            for (k = 0; k < 16u; k++)
                dec_img[(120u * want_half + i / 15u) * 240u + (i % 15u) * 16u + k] = w[p + 8 + ((word >> (15 - k)) & 1u)];
        }
        *frame = w[p + 5];
        *at = p;
        return 1;
    }
    return 0;
}

static uint16_t ss_expect(uint16_t c)                  /* the rule: a fifth of the way from the background to white */
{
    uint32_t lb = so_lum(so_token(0));
    return so_lum(c) > lb + (255u - lb) / 5u ? (uint16_t)FELUCCA_SCROUT_FG : so_token(0);
}

static void ss_words(void)                             /* the capture's channels 3 and 4 as words */
{
    uint32_t i;
    for (i = 0; i < uh_n; i++) {
        dec_w[0][i] = (uint16_t)(uh_34[i] & 0xFFFFu);
        dec_w[1][i] = (uint16_t)(uh_34[i] >> 16);
    }
}

static void ss_capture(uint32_t halves)
{
    uh_n = uh_out_n = 0;
    usb_run(halves);
    ss_words();
}

static void ss_mid_block(void)                         /* a fresh capture, run on to the middle of a block begun in it */
{
    uint32_t f = so.frame;
    uh_n = uh_out_n = 0;
    while (so.frame == f)
        usb_run(1);
    while (so.pos < 600u)
        usb_run(1);
}

static int ss_frame(uint32_t want, uint16_t *img)      /* frame want (both halves) from the capture into img */
{
    uint32_t a = 0, f = 0, got = 0, h;
    for (h = 0; h < 2u; h++)
        for (a = 0; dec_half(dec_w[h], uh_n, a, h, &f, &a); a++)
            if (f == (want & 0xFFFFu)) {
                memcpy(img + 120u * 240u * h, dec_img + 120u * 240u * h, 120u * 240u * sizeof *img);
                got++;
                break;
            }
    return got == 2u;
}

static void screen_stream(void)
{
    static uint16_t before[240 * 240], img[240 * 240];
    uint32_t i, f0 = 0, f1 = 0, a0 = 0, a1 = 0, f0b = 0, a0b = 0, same = 0, ones = 0, ok0, ok1, fr;
    prm[P_SCROUT] = 1;                                 /* SCREEN OUT (off by default) */
    frames(4);                                          /* the page drawn into the copy */
    ss_capture(60);                                     /* 7 680 frames: four blocks and more */
    {   /* the capture as a 4-channel WAV, for tools/scrout_decode.py (run_tests.sh decodes it) */
        FILE *f = fopen("build/screen_stream.wav", "wb");
        uint32_t bytes = uh_n * 8u, v;
        if (f) {
            fwrite("RIFF", 1, 4, f);
            v = 36u + bytes; fwrite(&v, 4, 1, f);
            fwrite("WAVEfmt ", 1, 8, f);
            v = 16; fwrite(&v, 4, 1, f);
            v = 1u | 4u << 16; fwrite(&v, 4, 1, f);                 /* PCM, 4 channels */
            v = 44100; fwrite(&v, 4, 1, f);
            v = 44100u * 8u; fwrite(&v, 4, 1, f);
            v = 8u | 16u << 16; fwrite(&v, 4, 1, f);                /* block 8 bytes, 16-bit */
            fwrite("data", 1, 4, f);
            fwrite(&bytes, 4, 1, f);
            for (i = 0; i < uh_n; i++) {
                fwrite(&uh_got[i], 4, 1, f);
                fwrite(&uh_34[i], 4, 1, f);
            }
            fclose(f);
        }
    }
    ok0 = (uint32_t)dec_half(dec_w[0], uh_n, 0, 0, &f0, &a0);
    ok1 = (uint32_t)dec_half(dec_w[1], uh_n, 0, 1, &f1, &a1);
    check("screen stream (1-bit): both halves found by sync, version 2 header and checksum", ok0 && ok1);
    check("screen stream: a frame's halves side by side (same sample, frame)", a0 == a1 && f0 == f1);
    check("screen stream: the next block 1838 samples on (24 a second), frame + 1",
          dec_half(dec_w[0], uh_n, a0 + 1u, 0, &f0b, &a0b) && a0b == a0 + 1838u && f0b == ((f0 + 1u) & 0xFFFFu));
    for (i = 0; i < 240u * 240u; i++) {
        same += dec_img[i] == ss_expect(host_fb[i]);
        ones += dec_img[i] != so_token(0);
    }
    printf("   (screen: %u of 57600 pixels as the rule says, %u lit)\n", same, ones);
    check("screen stream: every pixel 1 or 0 as its colour's brightness says (a fifth of the way to white)",
          same == 240u * 240u && ones > 2000u && ones < 30000u);
    check("screen stream: the colours sent: 0 the background, 1 FELUCCA_SCROUT_FG",
          dec_w[1][a1 + 8u] == so_token(0) && dec_w[1][a1 + 9u] == (uint16_t)FELUCCA_SCROUT_FG &&
          so_token(0) == T_BG && dec_w[1][a1 + 9u] != dec_w[1][a1 + 8u]);
    host_png("build/shots/screen_stream_panel.png");
    memcpy(before, host_fb, sizeof before);
    memcpy(host_fb, dec_img, sizeof host_fb);
    host_png("build/shots/screen_stream_decoded.png");
    memcpy(host_fb, before, sizeof host_fb);
    dec_w[0][a0 + 500u] ^= 0x0100u;                     /* one pixel changed in transit: the checksum says so */
    check("screen stream: one damaged word fails the checksum", !dec_half(dec_w[0], a0 + 1838u, a0, 0, &f0b, &a0b));

    /* tear-free: the frame being sent when the screen changes is the screen before it, whole; the next one after */
    ss_mid_block();
    fr = so.frame;
    lcd_fill(0, 0, 240, 240, 0xFFFFu);                  /* (the copy all 1, as the panel will be white) */
    usb_run(40);
    ss_words();
    for (i = 0, same = 1; ss_frame(fr, img) && i < 240u * 240u; i++)
        same &= img[i] == ss_expect(before[i]);
    check("tear-free: the frame sent while the screen changed is the screen before it, whole",
          i == 240u * 240u && same);
    for (i = 0, same = 1; ss_frame(fr + 1u, img) && i < 240u * 240u; i++)
        same &= img[i] == (uint16_t)FELUCCA_SCROUT_FG;
    check("  and the next frame the screen after it", i == 240u * 240u && same);
    ss_mid_block();
    fr = so.frame;
    lcd_fill(0, 0, 240, 240, so_token(0));              /* (the copy all 0 ...) */
    so_busy = 1;                                        /* (... and still being written when the next block starts) */
    usb_run(40);
    so_busy = 0;
    ss_words();
    for (i = 0, same = 1; ss_frame(fr + 1u, img) && i < 240u * 240u; i++)
        same &= img[i] == (uint16_t)FELUCCA_SCROUT_FG;
    check("tear-free: a block starting mid-write sends the last snapshot again (never a half-written one)",
          i == 240u * 240u && same);
    app_redraw = 1;                                     /* (the panel again) */
    frames(2);

    prm[P_SCROUT] = 0;
    frames(1);
    uh_n = uh_out_n = 0;
    usb_run(20);
    for (i = 1024u; i < uh_n && !uh_34[i]; i++)      /* (after what the ring held at the switch, ~3 ms) */
        ;
    check("screen stream off: channels 3-4 send 0", i == uh_n && uh_n > 2000u);
    prm[P_SCROUT] = 1;
    app_redraw = 0;
    frames(1);
    check("screen stream on again: a full redraw asked for", so_on);
    prm[P_SCROUT] = 0;
    frames(1);
}

static void screen_out(void)
{
    uint32_t i, j, same = 1, first;
    power_cycle();
    host_adc[FM1_ADC_MASTER] = 1023;
    frames(400);
    check("SCREEN OUT: off by default, GLOBAL's KNOB 4", prm[P_SCROUT] == 0u && PAGE_KNOB[PG_GLO][3] == P_SCROUT && !so_on);
    set_page(PG_GLO);
    host_turn(EN_K4, 1);
    host_frame();
    check("KNOB 4: SCREEN OUT on, the stream kept", prm[P_SCROUT] == 1u && so_on);
    host_frame();
    host_png("build/shots/global_screen_out.png");
    check("GLOBAL with SCREEN OUT: nothing cut", host_clipped == 0u);

    /* the stream: channels 1-2 what the host got before (snd.echo), 3-4 the screen */
    prm[P_RVMIX] = 0;
    sim.on = 1;
    fm1_in.notes = 1u | 1u << 7 | 1u << 12;
    run(FS / 2u);
    uh_start();
    usb_run(200);
    for (i = 0; i < uh_n && !uh_got[i]; i++)
        ;
    first = i;
    for (j = 0; j < uh_out_n && uh_out[2u * j] == 0 && uh_out[2u * j + 1u] == 0; j++)
        ;
    for (i = first; i < uh_n && j < uh_out_n; i++, j++)
        if (uh_l(i) != uh_out[2u * j] || uh_r(i) != uh_out[2u * j + 1u])
            same = 0;
    check("USB channels 1-2: the vocoder as the codec plays it (MASTER full), frame for frame",
          same && uh_n - first > 20000u);
    check("USB: no glitch (no underrun, overrun or empty frame)", !uac.underruns && !uac.overruns && !uac.missed);
    screen_stream();
    fm1_in.notes = 0;

    /* USB MIC: SCREEN OUT off, and it stays off there */
    set_page(PG_GLO);
    host_turn(EN_K4, 1);
    host_frame();
    check("SCREEN OUT on (before USB MIC)", prm[P_SCROUT] == 1u && so_on);
    host_turn(EN_K3, 1);
    host_frame();
    check("USB to MIC: SCREEN OUT turns off", prm[P_USBM] == 1u && prm[P_SCROUT] == 0u && !so_on);
    host_turn(EN_K4, 1);
    host_frame();
    check("KNOB 4 with USB MIC: stays off, said", prm[P_SCROUT] == 0u && !so_on &&
          !strcmp(ui.msg, "SCREEN OUT: USB COMPUTER ONLY"));
    host_turn(EN_K3, -1);
    host_frame();
    check("USB back to COMPUTER: SCREEN OUT still off (turned off, not paused)", prm[P_USBM] == 0u && prm[P_SCROUT] == 0u);
    host_turn(EN_K4, 1);
    host_frame();
    check("  KNOB 4 turns it on again", prm[P_SCROUT] == 1u && so_on);

    host_nor_erase();                            /* SAVE keeps it (as every setting) */
    save_all();
    power_cycle();
    frames(2);
    check("SCREEN OUT: kept by SAVE, back at power-on", ui.saved == 0 && prm[P_SCROUT] == 1u && so_on);
    host_nor_erase();
    power_cycle();
    frames(2);
    check("SCREEN OUT: an older record (none): off", prm[P_SCROUT] == 0u && !so_on);
    so_set_on(0);
}

int main(void)
{
    if (system("mkdir -p build/shots"))
        return 1;
    input();
    clocks();
    synth();
    seq();
    output();
    midi();
    reader();
    mic();
    algorithms();
    ring_comb();
    levels();
    presets();
    panel_pages();
    screen_out();
    puts(failed ? "APP TEST FAILED" : "app test passed");
    return failed ? 1 : 0;
}
