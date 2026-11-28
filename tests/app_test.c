/* SPDX-License-Identifier: GPL-3.0-only
 * Copyright (C) 2026 M-Vave-OP1 contributors
 * Copyright (C) 2026 R. Luke DuBois */
/* Host test of Blue Vocoder v0.2 (firmware/app/, docs/SPEC.md) on the host platform (tests/host_platform.h). The
 * vocoder's DSP itself is checked against the author's gen~ export in tests/vocoder_test.c; here the app around it:
 *   input     the USB audio from the host (uac_out_packet, as usb.c hands it each packet; the simulated host): a
 *             ring that primes, follows the host's clock (400 ppm slow, as a unit sees it; 500 ppm fast), fades over
 *             a gap and counts it, ends with the stream, drops what does not fit
 *   synth     the 16-voice saw: pitch, level, the 2 ms ramps (no click), silence after, the oldest voice taken,
 *             the octave, MIDI notes in on any channel, CC 123, a lost stream, the keys' MIDI out, app_audio_stop
 *   vocoder   through the app: no key = silence whatever the voice; key + voice = sound; no voice = silence; the
 *             freeze on REC (toggle, LED) holds the shape; the knobs onto res / gain / noise; MASTER on the speaker
 *             only (the host gets unity)
 *   screen    drawn, lazy, redrawn, the layout lint and no label running into its value at the widest values;
 *             HOME at power-on (USB MIDI only); PNGs in build/shots/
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
static int32_t carb[FS];                         /* the synth's output, as rendered (render_car) */

/* ------------------------------------------------------------ helpers --- */
static uint32_t ink_rows(uint32_t y0, uint32_t y1)   /* rows in y0..y1 with anything but the background */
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

static void run(uint32_t total)                  /* audio and frames together: a frame every ~16 ms of audio */
{
    uint32_t b = 0;
    while (total >= CTL) {
        host_render(buf, CTL);
        total -= CTL;
        if (++b % 22u == 0)
            host_frame();
    }
}

static void render_car(uint32_t n)               /* n frames rendered; the synth's output kept in carb */
{
    uint32_t i;
    for (i = 0; i + CTL <= n; i += CTL) {
        host_render(buf + 2u * i, CTL);
        memcpy(carb + i, snd.car, sizeof snd.car);
    }
}

static int32_t peak(const int32_t *b, uint32_t n, uint32_t stride)
{
    int32_t m = 0;
    uint32_t i;
    for (i = 0; i < n; i++)
        m = abs(b[i * stride]) > m ? abs(b[i * stride]) : m;
    return m;
}

static double pitch(const int32_t *b, uint32_t n)   /* rising zero crossings per second (mono) */
{
    uint32_t i, k = 0, first = 0, last = 0;
    for (i = 1; i < n; i++)
        if (b[i - 1u] < 0 && b[i] >= 0) {
            if (!k)
                first = i;
            last = i;
            k++;
        }
    return k > 1u ? (double)(k - 1u) * FS / (double)(last - first) : 0.0;
}

static uint32_t voices_on(void)
{
    uint32_t i, n = 0;
    for (i = 0; i < NV; i++)
        n += syn.v[i].gate;
    return n;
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
    memset(&vc, 0, sizeof vc);
    memset(rx_ring, 0, sizeof rx_ring);
    vc.rng = 0x9E3779B9u;
    vc.t_q = -1.0f;
    rx.step = STEP_ONE;
    rx_midi_only = 0;
    snd.master_q8 = 256;
    host_boot();
    sim.on = 0;
    sim.ppm = 0;
    sim.signal = 1;
    host_frame();
}

static void feed_block(int16_t l, int16_t r)     /* a host at our rate: one 32-frame packet per block */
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
        host_render(buf + 2u * CTL * b, CTL);
    }
}

static int in_is(int32_t l, int32_t r)           /* the last block from the host: every frame (l, r) */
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
    check("primed: the host's frames, faded in", rx.primed && in_is(10000, -5000));
    b = rx.underruns;                            /* a gap: the ring's ~256 frames play out, then it runs dry */
    for (i = 0; i < 20u; i++)
        host_render(buf, CTL);
    check("a gap: faded to silence, not counted yet (it may be a stop)", in_is(0, 0) && rx.underruns == b);
    feed(10000, -5000, 24);
    check("the packets back: one underrun counted, the input again", rx.underruns == b + 1u && in_is(10000, -5000));
    b = rx.underruns;
    run(2048);
    check("a stop: the stream ends after 20 ms quiet, not an underrun", !rx.streaming && rx.w == rx.r &&
          rx.underruns == b);
    b = rx.overruns;
    for (i = 0; i < RX_N / CTL + 2u; i++)
        feed_block(1, 1);
    check("too much: overruns counted, the ring full", rx.overruns == b + 2u && rx.w - rx.r == RX_N);
    {
        int16_t p[2u * (RX_MAXP + 1u)] = {0};
        b = rx.bad;
        uac_out_packet(p, 0);
        uac_out_packet(p, RX_MAXP + 1u);
        check("empty and oversized packets: counted as bad", rx.bad == b + 2u);
    }
    run(4096);
    tap(B_EDIT);
    host_render(buf, CTL);
    check("EDIT: the counters to zero", !rx.underruns && !rx.overruns && !rx.bad);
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
        rx.fill_max = 0;
        while (nb < 30u * FS / CTL) {
            host_render(buf, CTL);
            sum += rx.step - STEP_ONE;
            if (++nb % 22u == 0)
                host_frame();
        }
        avg = (int32_t)(sum * 15259 / 1000 / (int64_t)nb);
        printf("  (host %+d ppm: the step's mean %+d ppm, half-start fill %u..%u, target %u)\n", PPM[k], avg,
               rx.fill_min, rx.fill_max, RX_TARGET);
        check(k ? "a host 500 ppm fast: 30 s clean, the step's mean +500 ppm (+-20)"
                : "a host 400 ppm slow (the unit's case): 30 s clean, the step's mean -400 ppm (+-20)",
              rx.underruns == u && rx.overruns == o && abs(avg - PPM[k]) <= 20 && rx.fill_min >= 128u + 32u);
    }
}

/* ------------------------------------------------------------ the synth --- */
static void synth(void)
{
    uint32_t pkt, i;
    power_cycle();
    drain_midi_out();
    render_car(1024);
    check("no key: the synth silent", peak(carb, 1024, 1) == 0 && syn.sounding == 0);
    fm1_in.notes = 1u;                           /* key 0: F3, 174.61 Hz */
    render_car(FS / CTL * CTL);
    check("key F3: a saw at 174.6 Hz (+-0.5)", fabs(pitch(carb, FS / CTL * CTL) - 174.61) < 0.5);
    check("key F3: peak about VAMP (8192: -12 dB a voice)", peak(carb, FS / CTL * CTL, 1) > 7500 &&
          peak(carb, FS / CTL * CTL, 1) < 10000);
    check("key F3: ramps in over ~2 ms (no click)", abs(carb[0]) < 400 && peak(carb, 16, 1) < 2000);
    check("key F3: its LED lit (id 14), MIDI out note-on 53 on channel 1",
          (host_frame(), host_led[14]) && host_midi_out(&pkt) && pkt == (0x09u | 0x90u << 8 | 53u << 16 | KEY_VEL << 24));
    fm1_in.notes = 0;
    render_car(1024);
    check("released: ramps out within 2 ms, then exact silence", peak(carb + 96, 1024 - 96, 1) == 0 &&
          abs(carb[1] - carb[0]) < 3000 && syn.sounding == 0);
    check("released: MIDI out note-off 53", host_midi_out(&pkt) && pkt == (0x08u | 0x80u << 8 | 53u << 16));

    syn.octave = 1;
    fm1_in.notes = 1u;
    render_car(FS / CTL * CTL);
    check("OCT+: key F3 plays F4, 349.2 Hz", fabs(pitch(carb, FS / CTL * CTL) - 349.23) < 1.0);
    syn.octave = 0;                              /* changed while held: the off matches the note it started */
    fm1_in.notes = 0;
    render_car(1024);
    check("the octave changed while held: released all the same", syn.sounding == 0);
    for (i = 0; i < 6u; i++)
        tap(B_OCTUP);
    check("OCT+ up to +3", syn.octave == OCT_MAX);
    for (i = 0; i < 8u; i++)
        tap(B_OCTDN);
    check("OCT- down to -3", syn.octave == OCT_MIN);
    syn.octave = 0;
    drain_midi_out();

    fm1_in.notes = (1u << 17) - 1u;              /* 17 keys: 16 voices, the oldest taken */
    render_car(CTL);
    {
        int has0 = 0, has16 = 0;
        for (i = 0; i < NV; i++) {
            has0 |= syn.v[i].gate && syn.v[i].key == 0;
            has16 |= syn.v[i].gate && syn.v[i].key == 16;
        }
        check("17 keys: 16 voices, the newest plays, the oldest taken", voices_on() == 16u && has16 && !has0);
    }
    fm1_in.notes = 0;
    render_car(1024);
    check("all released: silence", syn.sounding == 0 && peak(carb + 128, 896, 1) == 0);
    drain_midi_out();

    host_midi(0x90, 69, 100);                    /* A4 over USB-MIDI */
    render_car(FS / CTL * CTL);
    check("MIDI A4: 440 Hz (+-1)", fabs(pitch(carb, FS / CTL * CTL) - 440.0) < 1.0);
    host_midi(0x80, 60, 0);
    render_car(1024);
    check("note-off of another note: A4 goes on", peak(carb + 512, 512, 1) > 5000);
    host_midi(0x90, 69, 0);
    render_car(1024);
    check("note-on velocity 0: off", syn.sounding == 0);
    host_midi(0x91, 57, 100);
    host_midi(0x9F, 64, 100);
    render_car(1024);
    check("channels 2 and 16 play too", voices_on() == 2u);
    host_midi(0xB3, 123, 0);
    render_car(1024);
    check("CC 123: every note off", syn.sounding == 0);
    host_midi(0x90, 62, 100);
    render_car(CTL);
    midi_in_overflow = 1;
    render_car(1024);
    check("MIDI ring overflow: every MIDI note released", syn.sounding == 0);
}

/* ------------------------------------------------------------ the vocoder in the app --- */
static void vocoder(void)
{
    uint32_t i;
    power_cycle();
    host_adc[FM1_ADC_MASTER] = 1023;
    frames(400);
    sim.on = 1;                                  /* a voice-like modulator from the simulated host */
    run(FS / 2u);
    check("a voice, no key: exact silence (nothing to filter)", peak(buf, CTL, 2) == 0 && snd.echo[0] == 0);
    fm1_in.notes = 1u | 1u << 7 | 1u << 12;      /* a chord */
    run(FS / 2u);
    host_render(buf, 8192);
    check("a voice and a chord: the vocoder sounds", peak(buf, 8192, 2) > 1000);
    check("  spread 0: left = right (mono)", buf[2000] == buf[2001] && buf[9001] == buf[9000]);
    host_turn(EN_K4, 100);
    host_frame();
    check("KNOB 4: spread 1.00, shown", vc.k_spread == 100 && !strcmp(ui.msg, "SPREAD 1.00 \xB7 ODD L, EVEN R"));
    host_render(buf, 8192);
    {
        uint32_t d = 0;
        for (i = 0; i < 8192u; i++)
            d += buf[2u * i] != buf[2u * i + 1u];
        check("  spread 1: left and right differ", d > 4000u);
    }
    host_turn(EN_K4, -100);
    host_frame();
    check("KNOB 4 back: spread 0.00 \xB7 MONO", vc.k_spread == 0 && !strcmp(ui.msg, "SPREAD 0.00 \xB7 MONO"));
    host_render(buf, 2048);
    check("  the host gets the same at unity (MASTER 256)", buf[2u * 2047u] == snd.echo[2u * 31u]);
    snd.master_q8 = 64;
    host_render(buf, CTL);
    check("  MASTER at a quarter: the speaker a quarter, the host unity",
          buf[2u * 31u] == (snd.echo[2u * 31u] * 64 >> 8) && snd.echo[2u * 31u] != buf[2u * 31u]);
    snd.master_q8 = 256;
    host_frame();
    host_png("build/shots/vocoding.png");

    tap(B_REC);
    check("REC: freeze on, its LED lit, shown", vc.freeze && host_led[panel.btn[B_REC]] && msg_on());
    sim.signal = 0;                              /* the voice stops; the frozen shape goes on */
    run(FS / 2u);
    host_render(buf, 8192);
    check("frozen, the voice gone: the chord still sounds through the held shape", peak(buf, 8192, 2) > 1000);
    host_frame();
    host_png("build/shots/frozen.png");
    tap(B_REC);
    run(FS / 2u);
    host_render(buf, 8192);
    check("REC again: freeze off; no voice: silence (below -80 dB)", !vc.freeze && peak(buf, 8192, 2) < 4 &&
          !host_led[panel.btn[B_REC]]);
    sim.signal = 1;

    /* the knobs: 0 .. 100 (0 .. 1), the message with gen's value */
    host_turn(EN_K1, 25);
    host_frame();
    check("KNOB 1: res 0.25, Q 23.8 shown", vc.k_res == 25 && !strcmp(ui.msg, "RES 0.25 \xB7 Q 23.8"));
    host_turn(EN_K1, 500);
    host_turn(EN_K2, -500);
    host_turn(EN_K3, 500);
    host_frame();
    check("KNOB 1..3: clamped to 0 .. 1", vc.k_res == 100 && vc.k_gain == 0 && vc.k_noise == 100);
    check("KNOB 3: noise 1.00 shown", !strcmp(ui.msg, "NOISE 1.00"));
    host_turn(EN_K2, 8);
    host_frame();
    check("KNOB 2: gain 0.08 = x4.9 shown", !strcmp(ui.msg, "GAIN 0.08 \xB7 X4.9"));
    run(FS / 4u);
    host_render(buf, 8192);
    {
        int finite = 1;
        for (i = 0; i < 8192u; i++)
            finite &= abs(buf[2u * i]) <= 32767;
        check("res 1, noise 1: still bounded (the soft clip)", finite && peak(buf, 8192, 2) > 0);
    }
    fm1_in.notes = 0;
    run(8192);
    app_audio_stop();
    host_render(buf, 1024);
    check("app_audio_stop (an update): silent at once", peak(buf, 1024, 2) == 0 && snd.echo[0] == 0);
    sim.on = 0;
}

/* ------------------------------------------------------------ the screen --- */
static void screen(void)
{
    uint32_t k;
    power_cycle();
    frames(2);
    check("boot: the ICE palette", T_BG == UI_PALETTES[PAL_ICE].bg && T_THEME == UI_PALETTES[PAL_ICE].theme);
    check("boot: gain at gen's default (knob 0.08 = x4.9)", vc.k_gain == K_GAIN0);
    check("boot: the rows drawn", ink_rows(0, 26) > 8u && ink_rows(28, 216) > 60u && ink_rows(FOOT_Y + 2u, 240) > 4u);
    {   /* the large face is sparse (tools/gen_aa_font.py L_CHARS): a character it lacks draws as a space */
        const char *c = APP_NAME;
        int all = 1;
        for (; *c; c++)
            all &= glyph_at(&AF_L, (uint8_t)*c) >= 0;
        check("every character of APP_NAME is in the large font", all);
    }
    host_png("build/shots/idle.png");
    frames(70);
    host_frame();
    check("lazy: nothing changed, nothing sent to the panel", host_blits == 0u);
    memset(host_fb, 0, sizeof host_fb);
    app_redraw = 1;
    host_frame();
    check("app_redraw: the whole page drawn again", ink_rows(0, 26) > 8u && ink_rows(28, 216) > 60u && !app_redraw);

    /* everything at its widest */
    for (k = 0; k < NPK; k++)
        ui.px[k] = ui.hold[k] = BAR_W, ui.hot[k] = 1;
    for (k = 0; k < VB; k++)
        ui.band_h[k] = BAND_MAX_H;
    rx.underruns = rx.overruns = rx.bad = 4000000000u;
    rx.streaming = 1;
    sim.on = 1;
    vc.freeze = 1;
    vc.k_res = vc.k_gain = vc.k_noise = vc.k_spread = 100;
    syn.sounding = 16;
    syn.octave = -3;
    audio_cpu_q8 = 255;
    snd.voc_q8 = 255;
    host_clipped = 0;
    ui.overlaps = 0;
    ui.drawn = 0;
    ui_draw();
    msg("FREEZE ON: THE SHAPE HELD", 0);
    ui_draw();
    host_png("build/shots/widest.png");
    check("layout: nothing cut or outside its canvas", host_clipped == 0u);
    if (host_clipped)
        printf("  (%u, the last: %s)\n", host_clipped, host_clip_what);
    check("layout: no label running into its value", ui.overlaps == 0u);
    audio_cpu_q8 = 0;
    snd.voc_q8 = 0;
    sim.on = 0;

    /* HOME at power-on: USB MIDI only */
    power_cycle();
    host_press(B_HOME, 1);
    frames(40);
    host_press(B_HOME, 0);
    host_frame();
    check("HOME held at power-on: USB MIDI only, shown", rx_midi_only && rx_state() == ST_OFF && msg_on());
    power_cycle();
    frames(250);
    host_press(B_HOME, 1);
    frames(60);
    host_press(B_HOME, 0);
    host_frame();
    check("HOME held later: nothing", !rx_midi_only);
}

int main(void)
{
    if (system("mkdir -p build/shots"))
        return 1;
    input();
    clocks();
    synth();
    vocoder();
    screen();
    puts(failed ? "APP TEST FAILED" : "app test passed");
    return failed ? 1 : 0;
}
