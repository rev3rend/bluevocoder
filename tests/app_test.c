/* SPDX-License-Identifier: GPL-3.0-only
 * Copyright (C) 2026 M-Vave-OP1 contributors
 * Copyright (C) 2026 R. Luke DuBois */
/* Host test of Blue Vocoder v0.1 (firmware/app/, docs/SPEC.md) on the host platform (tests/host_platform.h): the USB
 * audio echo. What a host sends (here through uac_out_packet, as usb.c hands it each packet, or the simulated host)
 * must come out of the speaker (at the MASTER level) and go back to the host (at unity: snd.echo is the block
 * uac_tap gets on the unit), through a ring that primes, follows the host's clock (a host 400 ppm slow, as the
 * FM-1's I2S makes it; 500 ppm fast), fades over a gap and counts it, ends with the stream, drops what does not fit.
 * And the screen (drawn, lazy, redrawn, the layout lint at the widest values, PNGs in build/shots/), EDIT, HOME at
 * power-on (USB MIDI only), MASTER, the LEDs, app_audio_stop. Prove each new check can fail once.
 *   cc -O1 -Ibuild/gen -Ifirmware/src -Ifirmware/app -Itests -o build/host/app_test tests/app_test.c -lm
 *   build/host/app_test */
#include "host_platform.h"
#include <math.h>

static int failed;
static void check(const char *what, int ok)
{
    printf("%-70s %s\n", what, ok ? "ok" : "FAIL");
    failed += !ok;
}

static int32_t buf[2u * FS * 2u];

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

/* audio and frames together, as on the unit: a main-loop pass every ~16 ms of audio (22 blocks) */
static void run(uint32_t total)
{
    uint32_t b = 0;
    while (total >= CTL) {
        host_render(buf, CTL);
        total -= CTL;
        if (++b % 22u == 0)
            host_frame();
    }
}

static int32_t peak(const int32_t *b, uint32_t n)
{
    int32_t m = 0;
    uint32_t i;
    for (i = 0; i < 2u * n; i++)
        m = abs(b[i]) > m ? abs(b[i]) : m;
    return m;
}

static int32_t max_step(const int32_t *b, uint32_t n)   /* the largest jump between two samples, left: a click */
{
    int32_t m = 0;
    uint32_t i;
    for (i = 1; i < n; i++)
        m = abs(b[2u * i] - b[2u * (i - 1u)]) > m ? abs(b[2u * i] - b[2u * (i - 1u)]) : m;
    return m;
}

static void power_cycle(void)
{
    memset(&ui, 0, sizeof ui);
    memset(&snd, 0, sizeof snd);
    memset(&rx, 0, sizeof rx);
    memset(rx_ring, 0, sizeof rx_ring);
    rx.step = STEP_ONE;
    rx_midi_only = 0;
    snd.master_q8 = 256;
    host_boot();
    sim.on = 0;
    host_frame();
}

/* a host that sends packets of one frame value at our rate: one 32-frame packet per block */
static void feed_block(int16_t l, int16_t r)
{
    int16_t p[2u * CTL];
    uint32_t i;
    for (i = 0; i < CTL; i++)
        p[2u * i] = l, p[2u * i + 1u] = r;
    uac_out_packet(p, CTL);
}

static void feed(int16_t l, int16_t r, uint32_t blocks, int32_t *out)
{
    uint32_t b;
    for (b = 0; b < blocks; b++) {
        feed_block(l, r);
        host_render(out + 2u * CTL * b, CTL);
    }
}

static int echo_is(int32_t l, int32_t r)        /* the last block back to the host: every frame (l, r) */
{
    uint32_t i;
    for (i = 0; i < CTL; i++)
        if (snd.echo[2u * i] != l || snd.echo[2u * i + 1u] != r)
            return 0;
    return 1;
}

/* ------------------------------------------------------------ the echo --- */
static void echo(void)
{
    uint32_t i, b;
    power_cycle();
    host_adc[FM1_ADC_MASTER] = 1023;             /* MASTER fully up (read every 4th frame, smoothed) */
    frames(400);
    check("MASTER fully up: 256", snd.master_q8 == 256);
    host_render(buf, 4096);
    check("no stream: silence, out and back", peak(buf, 4096) == 0 && echo_is(0, 0) && rx_state() == ST_IDLE);

    feed(10000, -5000, 4, buf);
    check("a new stream: silent while it primes (below the target fill)", peak(buf, 4u * CTL) == 0 && rx.streaming &&
          !rx.primed);
    feed(10000, -5000, 40, buf);
    check("primed: playing", rx.primed);
    check("primed: faded in, no click", max_step(buf, 40u * CTL) <= 10000 * RX_FADE / 256 + 1);
    check("to the speaker: L 10000, R -5000 (MASTER 256)", buf[2u * (40u * CTL - 1u)] == 10000 &&
          buf[2u * (40u * CTL - 1u) + 1u] == -5000);
    check("back to the host: the same samples", echo_is(10000, -5000));
    snd.master_q8 = 128;
    feed(10000, -5000, 2, buf);
    check("MASTER at half: the speaker at half", buf[2u * (2u * CTL - 1u)] == 5000);
    check("MASTER at half: the host still gets unity", echo_is(10000, -5000));
    snd.master_q8 = 0;
    feed(10000, -5000, 2, buf);
    check("MASTER down: the speaker silent, the host still gets it", peak(buf, 2u * CTL) == 0 && echo_is(10000, -5000));
    snd.master_q8 = 256;
    feed(32767, -32768, 16, buf);               /* (16 blocks: more than the ring holds, so these reach the output) */
    check("full scale: the speaker saturates and counts clips, the host gets it all", snd.clips > 0u &&
          echo_is(32767, -32768));
    feed(10000, -5000, 16, buf);

    /* a gap: the host pauses 5 ms (less than a stop) */
    b = rx.underruns;                            /* (the ring's ~256 frames play out, then it runs dry: 15 ms) */
    for (i = 0; i < 20u; i++)
        host_render(buf + 2u * CTL * i, CTL);
    check("a gap: faded to silence, no click", max_step(buf, 20u * CTL) <= 10000 * RX_FADE / 256 + 1 &&
          buf[2u * (20u * CTL - 1u)] == 0);
    check("a gap: not counted until the packets come back (it may be a stop)", rx.underruns == b && rx.streaming);
    feed(10000, -5000, 24, buf);
    check("the packets back: one underrun counted, playing again", rx.underruns == b + 1u && rx.primed &&
          buf[2u * (24u * CTL - 1u)] == 10000);

    /* the host stops: after 20 ms the stream reads stopped */
    b = rx.underruns;
    run(2048);
    check("a stop: the stream ends after 20 ms quiet, its rest dropped", !rx.streaming && rx.w == rx.r);
    check("a stop: not counted as an underrun", rx.underruns == b);
    feed(1000, 1000, 1, buf);
    check("a start after a stop: a fresh stream (priming again)", rx.streaming && !rx.primed && rx.elapsed == CTL);
    run(4096);

    /* overruns and bad packets */
    b = rx.overruns;
    for (i = 0; i < RX_N / CTL + 2u; i++)
        feed_block(1, 1);
    check("a host that sends too much: overruns counted, the ring full", rx.overruns == b + 2u && rx.w - rx.r == RX_N);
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
    check("EDIT: the counters to zero", !rx.underruns && !rx.overruns && !rx.bad && !snd.clips);
}

/* ------------------------------------------------------------ the clocks --- */
static void clocks(void)
{
    static const int32_t PPM[2] = {-400, 500};
    uint32_t k;
    for (k = 0; k < 2u; k++) {
        uint32_t u, o, s;
        int32_t avg_ppm;
        power_cycle();
        host_adc[FM1_ADC_MASTER] = 1023;
        sim.on = 1;
        sim.signal = 1;
        sim.ppm = PPM[k];
        run(20u * FS);                           /* settles (a period of ~6 s) */
        u = rx.underruns;
        o = rx.overruns;
        rx.fill_min = 0xFFFFFFFFu;
        rx.fill_max = 0;
        {   /* 30 s, the step averaged (it moves with the fill's swing from half to half) */
            int64_t sum = 0;
            uint32_t nb = 0;
            while (nb < 30u * FS / CTL) {
                host_render(buf, CTL);
                sum += rx.step - STEP_ONE;
                if (++nb % 22u == 0)
                    host_frame();
            }
            avg_ppm = (int32_t)(sum * 15259 / 1000 / (int64_t)nb);
        }
        s = rx.fill_avg_q4 >> 4;
        printf("  (host %+d ppm: the step's mean %+d ppm, fill %u (target %u), half-start range %u..%u)\n", PPM[k],
               avg_ppm, s, RX_TARGET, rx.fill_min, rx.fill_max);
        check(k ? "a host 500 ppm fast: 30 s without an underrun or overrun, once settled"
                : "a host 400 ppm slow (the unit's case): 30 s without an underrun or overrun",
              rx.underruns == u && rx.overruns == o && rx.streaming && rx.primed);
        check(k ? "  the step follows: +500 ppm (+-20, its mean)" : "  the step follows: -400 ppm (+-20, its mean)",
              abs(avg_ppm - PPM[k]) <= 20);
        check("  never closer than a half's 128 frames + 32 to empty", rx.fill_min >= 128u + 32u);
        check("  the fill holds the target (+-16 frames)", abs((int32_t)s - (int32_t)RX_TARGET) <= 16);
    }
    {   /* the signal through the resampler: the 220 Hz sine on the left stays 220 Hz, its level kept */
        uint32_t i, n = 0, first = 0, last = 0;
        sim.ppm = -400;
        sim.am = 0xF0000000u;                    /* (its loudest point, am = 0, inside the quarter second) */
        run(CTL * 64u);
        host_render(buf, FS / 4u / CTL * CTL);
        for (i = 1; i < FS / 4u / CTL * CTL; i++)
            if (buf[2u * (i - 1u)] < 0 && buf[2u * i] >= 0) {
                if (!n)
                    first = i;
                last = i;
                n++;
            }
        check("through the resampler: the 220 Hz sine still 220 Hz (+-1 %)", n > 10u &&
              fabs((double)(n - 1u) * FS / (double)(last - first) - 220.0) < 2.2);
        check("through the resampler: its level kept (peak about -6 dB)", peak(buf, FS / 4u / CTL * CTL) > 12000);
    }
    sim.ppm = 0;
}

/* ------------------------------------------------------------ the screen --- */
static void screen(void)
{
    uint32_t k;
    power_cycle();
    frames(2);
    check("boot: the ICE palette (dark blue)", T_BG == UI_PALETTES[PAL_ICE].bg && T_THEME == UI_PALETTES[PAL_ICE].theme);
    check("boot: the top bar, the rows and the footer drawn", ink_rows(0, 26) > 8u && ink_rows(28, 216) > 100u &&
          ink_rows(FOOT_Y + 2u, 240) > 4u);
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
    memset(host_fb, 0, sizeof host_fb);          /* the platform drew over the screen (UBOOT countdown) */
    app_redraw = 1;
    host_frame();
    check("app_redraw: the whole page drawn again", ink_rows(0, 26) > 8u && ink_rows(28, 216) > 100u && !app_redraw);

    sim.on = 1;
    host_adc[FM1_ADC_MASTER] = 700;
    frames(200);
    run(3u * FS);
    host_frame();
    check("the simulated host: SIMULATED, the meters move", rx_state() == ST_SIM && ui.px[PK_INL] > 60 &&
          ui.px[PK_OUTL] > 40 && ui.px[PK_OUTL] < ui.px[PK_INL]);
    host_png("build/shots/streaming.png");

    /* the LEDs */
    fm1_in.notes = 1u;
    host_press(B_ARP, 1);
    host_frame();
    check("a key and a button held: their LEDs lit, the others dark", host_led[14] && !host_led[15] &&
          host_led[panel.btn[B_ARP]]);
    fm1_in.notes = 0;
    host_press(B_ARP, 0);
    host_frame();
    check("released: dark again", !host_led[14] && !host_led[panel.btn[B_ARP]]);

    /* everything at its widest */
    for (k = 0; k < NPK; k++)
        ui.px[k] = ui.hold[k] = BAR_W, ui.hot[k] = 1;
    rx.underruns = rx.overruns = rx.bad = 4000000000u;
    snd.clips = 4000000000u;
    rx.fill_now = 1023u;
    rx.fill_min = 0;
    rx.fill_max = 1023u;
    rx.streaming = 1;
    rx.elapsed = 999u * 60u * FS + 59u * FS;
    rx.step = STEP_ONE - STEP_MAX;
    sim.on = 0;
    host_clipped = 0;
    ui.overlaps = 0;
    ui.drawn = 0;
    ui_draw();
    msg("USB: MIDI ONLY (AUDIO OFF)", 1);
    ui_draw();
    host_png("build/shots/widest.png");
    check("layout: nothing cut or outside its canvas", host_clipped == 0u);
    check("layout: no label running into its value", ui.overlaps == 0u);
    if (host_clipped)
        printf("  (%u, the last: %s)\n", host_clipped, host_clip_what);
}

/* ------------------------------------------------------------ HOME, stop --- */
static void home_and_stop(void)
{
    power_cycle();
    host_press(B_HOME, 1);                       /* HOME held from power-on */
    frames(40);                                  /* 0.64 s */
    host_press(B_HOME, 0);
    host_frame();
    check("HOME held at power-on: USB MIDI only, shown", rx_midi_only && rx_state() == ST_OFF && msg_on());
    frames(200);
    host_png("build/shots/midi_only.png");
    check("  the footer keeps saying so", ink_rows(FOOT_Y + 2u, 240) > 4u && rx_midi_only);
    power_cycle();
    frames(250);                                 /* 4 s after power-on */
    host_press(B_HOME, 1);
    frames(60);
    host_press(B_HOME, 0);
    host_frame();
    check("HOME held later: nothing (the audio device stays)", !rx_midi_only);
    tap(B_HOME);
    power_cycle();
    host_press(B_HOME, 1);
    frames(10);                                  /* a tap at power-on, 0.16 s: not a hold */
    host_press(B_HOME, 0);
    frames(40);
    check("HOME tapped at power-on: nothing", !rx_midi_only);

    sim.on = 1;
    run(FS);
    check("before app_audio_stop: sound", peak(buf, CTL) >= 0 && rx.primed);
    app_audio_stop();
    host_render(buf, 1024);
    check("app_audio_stop (an update): silent at once, out and back", peak(buf, 1024) == 0 && echo_is(0, 0));
    sim.on = 0;
}

int main(void)
{
    if (system("mkdir -p build/shots"))
        return 1;
    echo();
    clocks();
    screen();
    home_and_stop();
    puts(failed ? "APP TEST FAILED" : "app test passed");
    return failed ? 1 : 0;
}
