/* SPDX-License-Identifier: GPL-3.0-only
 * Copyright (C) 2026 M-Vave-OP1 contributors
 * Copyright (C) 2026 R. Luke DuBois */
/* Host test of Blue Vocoder (firmware/app/, docs/SPEC.md) on the host platform (tests/host_platform.h):
 *   screens   the three pages drawn, lazy (by rows), redrawn after the platform drew over them, the layout lint at
 *             the widest values, the footer's messages, the palette; PNGs in build/shots/
 *   controls  the controls table: the pages, the knobs and their ranges, the input mode, the octave, PLAY (tap,
 *             hold, again), EDIT, the "SOON" buttons, the LEDs
 *   flash     the settings record: SAVE, a power cycle, another app's record, damaged fields, an older shorter
 *             record, no flash, the latency result kept
 *   sound     the test synth (pitch, level, attack and release without clicks, silence after, four voices, the
 *             octave, MIDI in on any channel, note-offs, CC 123, a lost stream, app_audio_stop, MIDI out of the keys)
 *   input     the USB input's path (priming, the modes, the gain, an underrun faded, a stopped stream, overruns,
 *             bad packets), what goes to the host (never the input), the latency loop (a ping back, a timeout),
 *             the drift shown for a fast host clock
 * Prove each new check can fail once (break the code, watch it go red).
 *   cc -O1 -Ibuild/gen -Ifirmware/src -Ifirmware/app -Itests -o build/host/app_test tests/app_test.c -lm
 *   build/host/app_test */
#include "host_platform.h"
#include <math.h>

static int failed;
static void check(const char *what, int ok)
{
    printf("%-66s %s\n", what, ok ? "ok" : "FAIL");
    failed += !ok;
}

#define SECS 2u
static int32_t buf[2u * FS * SECS];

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
static void run_frames(uint32_t total)
{
    uint32_t b = 0;
    while (total >= CTL) {
        host_render(buf, CTL);
        total -= CTL;
        if (++b % 22u == 0)
            host_frame();
    }
}

static void quiet_input(void)                    /* no simulated host, the ring empty, the stream stopped */
{
    sim.on = 0;
    run_frames(4096);
}

static double pitch(const int32_t *b, uint32_t n)   /* rising zero crossings per second, left channel */
{
    uint32_t i, k = 0, first = 0, last = 0;
    for (i = 1; i < n; i++)
        if (b[2u * (i - 1u)] < 0 && b[2u * i] >= 0) {
            if (!k)
                first = i;
            last = i;
            k++;
        }
    return k > 1u ? (double)(k - 1u) * FS / (double)(last - first) : 0.0;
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

static uint32_t voices_on(void)
{
    uint32_t i, n = 0;
    for (i = 0; i < NV; i++)
        n += snd.v[i].gate;
    return n;
}

static void drain_midi_out(void)
{
    uint32_t pkt;
    while (host_midi_out(&pkt))
        ;
}

/* ------------------------------------------------------------ screens --- */
static void screens(void)
{
    host_boot();
    sim.on = 0;
    frames(2);
    check("boot: the ICE palette (dark blue)", T_BG == UI_PALETTES[PAL_ICE].bg && T_THEME == UI_PALETTES[PAL_ICE].theme);
    check("boot: METERS shown, the top bar and the meters drawn", cfg.page == PG_METERS && ink_rows(0, 26) > 8u &&
          ink_rows(32, 142) > 40u);
    {   /* the large face is sparse (tools/gen_aa_font.py L_CHARS): a character it lacks draws as a space */
        const char *c = APP_NAME;
        int all = 1;
        for (; *c; c++)
            all &= glyph_at(&AF_L, (uint8_t)*c) >= 0;
        check("every character of APP_NAME is in the large font", all);
    }
    check("the footer shows the page's hint", ink_rows(FOOT_Y + 2u, 240) > 4u);
    host_png("build/shots/meters.png");
    frames(70);                                  /* (the meters' holds settle) */
    host_frame();
    check("lazy: nothing changed, nothing sent to the panel", host_blits == 0u);

    host_turn(EN_SELECT, 1);
    host_frame();
    check("SELECT: LINK", cfg.page == PG_LINK && ink_rows(32, 210) > 60u);
    check("no simulated host: the stream reads OFF (as on the target until M1)", rx_state() == ST_OFF);
    host_png("build/shots/link.png");
    host_turn(EN_SELECT, 1);
    host_frame();
    check("SELECT: LATENCY", cfg.page == PG_LAT && ink_rows(32, 212) > 60u);
    host_png("build/shots/latency.png");
    host_turn(EN_SELECT, 1);
    host_frame();
    check("SELECT wraps: METERS", cfg.page == PG_METERS);
    host_turn(EN_SELECT, -1);
    host_frame();
    check("SELECT back: LATENCY", cfg.page == PG_LAT);
    tap(B_HOME);
    check("HOME: METERS", cfg.page == PG_METERS);

    memset(host_fb, 0, sizeof host_fb);          /* the platform drew over the screen (UBOOT countdown) */
    app_redraw = 1;
    host_frame();
    check("app_redraw: the whole page drawn again", ink_rows(0, 26) > 8u && ink_rows(32, 142) > 40u && !app_redraw);

    host_turn(EN_K1, 3);
    host_frame();
    check("a knob turned: its value in the footer", !strcmp(ui.msg, "IN GAIN +3 DB") && ink_rows(FOOT_Y + 2u, 240) > 4u);
    frames(100);                                 /* 1.6 s: the message goes, the hint comes back */
    check("the message times out", !msg_on());
    host_turn(EN_K1, -3);
    frames(100);

    /* everything at its widest: every page, the lint */
    {
        uint32_t p;
        cfg.in_gain = 12;
        cfg.syn_level = -40;
        cfg.octave = -2;
        cfg.cutoff = 127;
        cfg.release = 127;
        cfg.in_mode = IM_STEREO;
        snd.clips = 999999999u;
        for (p = 0; p < NPK; p++)
            ui.px[p] = ui.hold[p] = BAR_W, ui.hot[p] = 1;
        rx.underruns = rx.overruns = rx.bad = 4000000000u;
        rx.fill_now = 1000u;
        rx.fill_min = 0;
        rx.fill_max = 1000u;
        rx.streaming = 1;
        rx.elapsed = 999u * 60u * FS;
        rx.in_frames = rx.elapsed + 9u * FS;
        ui.drift_ref = 1;
        ui.drift_in0 = ui.drift_el0 = 0;
        ui.pps = 99999u;
        rx.lat_last = rx.lat_min = rx.lat_max = 4u * FS;
        rx.lat_sum = 4u * FS;
        rx.lat_count = 1;
        rx.timeouts = 99999u;
        rx.fill_avg_q4 = 1000u << 4;
        rx.lat_status = LS_TIMEOUT;
        ui.cont = 1;
        sim.on = 1;
        host_clipped = 0;
        for (p = 0; p < NPAGES; p++) {
            static const char *const SHOT[NPAGES] = {"build/shots/widest_meters.png", "build/shots/widest_link.png",
                                                     "build/shots/widest_latency.png"};
            set_page(p);
            ui_draw();                           /* (straight, without a frame: the ISR's values stay as set) */
            host_png(SHOT[p]);
        }
        rx.elapsed = 5u * FS;                    /* the largest drift the screen can show: +9070 ppm */
        rx.in_frames = rx.elapsed + 9u * FS;
        set_page(PG_LINK);
        ui_draw();
        msg("SAVE FAILED: SOME LONG WORDS HERE", 1);
        ui_draw();
        check("layout: nothing cut or outside its canvas, on every page", host_clipped == 0u);
        if (host_clipped)
            printf("  (%u, the last: %s)\n", host_clipped, host_clip_what);
        ui.cont = 0;
        ui.msg[0] = 0;
    }
}

/* ------------------------------------------------------------ power cycle --- */
static void power_cycle(void)                    /* the app's RAM gone, the flash kept */
{
    memset(&cfg, 0, sizeof cfg);
    memset(&ui, 0, sizeof ui);
    memset(&snd, 0, sizeof snd);
    memset(&rx, 0, sizeof rx);
    rx.ping_pos = PING_N;
    snd.master_q8 = 256;
    host_boot();
    sim.on = 0;
    host_frame();
}

/* ------------------------------------------------------------ controls --- */
static void controls(void)
{
    uint32_t i;
    power_cycle();
    host_turn(EN_K1, 100);
    host_frame();
    check("KNOB 1: input gain up to +12 dB", cfg.in_gain == 12);
    host_turn(EN_K1, -100);
    host_frame();
    check("KNOB 1: down to OFF (-41)", cfg.in_gain == DB_OFF && !strcmp(ui.msg, "IN GAIN OFF"));
    host_turn(EN_K1, 41);
    host_turn(EN_K2, 5);
    host_frame();
    check("KNOB 2: synth level, at most 0 dB", cfg.syn_level == -1);
    host_turn(EN_K2, 50);
    host_frame();
    check("KNOB 2: clamped at 0 dB", cfg.syn_level == 0);
    host_turn(EN_K3, -200);
    host_turn(EN_K4, 200);
    host_frame();
    check("KNOB 3 / 4: cutoff and release clamped to 0 .. 127", cfg.cutoff == 0 && cfg.release == 127);
    check("KNOB 4: the release shown in ms", !strcmp(ui.msg, "RELEASE 2000 MS"));
    host_turn(EN_ALGO, 1);
    host_frame();
    check("ALGORITHM: input MONO", cfg.in_mode == IM_MONO && !strcmp(ui.msg, "INPUT MONO"));
    host_turn(EN_ALGO, 3);
    host_frame();
    check("ALGORITHM: wraps (MONO + 3 = STEREO)", cfg.in_mode == IM_STEREO);
    host_turn(EN_ALGO, -1);
    host_frame();
    check("ALGORITHM back: RIGHT", cfg.in_mode == IM_RIGHT);
    host_turn(EN_PRESET, 1);
    host_frame();
    check("PRESETS: SOON", !strcmp(ui.msg, "PRESETS: SOON") && ui.msg_warn);
    for (i = 0; i < 4u; i++)
        tap(B_OCTUP);
    check("OCT+: up to +2", cfg.octave == 2);
    for (i = 0; i < 6u; i++)
        tap(B_OCTDN);
    check("OCT-: down to -2", cfg.octave == -2);
    tap(B_FX);
    check("FX: SOON", !strcmp(ui.msg, "FX: SOON") && ui.msg_warn);
    tap(B_REC);
    check("REC: SOON", !strcmp(ui.msg, "REC: SOON"));

    /* PLAY */
    rx.ping_req = 0;
    tap(B_PLAY);
    check("PLAY tapped: one ping asked, LATENCY shown", rx.ping_req == 1 && cfg.page == PG_LAT && !ui.cont);
    rx.ping_req = 0;
    host_press(B_PLAY, 1);
    frames(70);                                  /* 1.1 s */
    check("PLAY held 1 s: repeating", ui.cont == 1 && !strcmp(ui.msg, "REPEAT ON"));
    host_press(B_PLAY, 0);
    rx.ping_req = 0;
    frames(32);                                  /* 0.5 s */
    check("repeating: another ping asked within 0.5 s", rx.ping_req == 1);
    check("repeating: PLAY's LED lit", host_led[panel.btn[B_PLAY]] == 1);
    tap(B_PLAY);
    check("PLAY again: repeating off, no ping from that press", !ui.cont && !strcmp(ui.msg, "REPEAT OFF"));

    /* EDIT */
    rx.underruns = 5;
    rx.timeouts = 3;
    snd.clips = 9;
    tap(B_EDIT);
    host_render(buf, CTL);
    check("EDIT: counters and latency statistics reset", !rx.underruns && !rx.timeouts && !snd.clips);

    /* LEDs */
    cfg.release = 30;                            /* (21 ms: the 2 s set above would keep the note sounding) */
    fm1_in.notes = 1u;
    host_render(buf, CTL);
    host_press(B_SAVE, 0);
    host_press(B_ARP, 1);
    host_frame();
    check("a key held: its LED lit (id 14), the others dark", host_led[14] && !host_led[15]);
    check("a button held: its LED lit", host_led[panel.btn[B_ARP]]);
    fm1_in.notes = 0;
    host_press(B_ARP, 0);
    host_render(buf, FS / 2u / CTL * CTL);       /* (the release ends) */
    host_frame();
    check("released: the LEDs dark again", !host_led[14] && !host_led[panel.btn[B_ARP]]);
    host_png("build/shots/controls.png");
}

/* ------------------------------------------------------------ flash --- */
static void press_save(void) { tap(B_SAVE); }

static void persistence(void)
{
    host_nor_erase();
    power_cycle();
    check("a fresh unit: the defaults", cfg.in_gain == 0 && cfg.syn_level == -6 && cfg.cutoff == 90 &&
          cfg.release == 30 && cfg.octave == 0 && cfg.in_mode == IM_STEREO && cfg.page == PG_METERS);
    host_turn(EN_K1, 4);
    host_turn(EN_K3, -10);
    host_turn(EN_ALGO, 2);
    tap(B_OCTUP);
    host_turn(EN_SELECT, 1);
    host_frame();
    power_cycle();
    check("not saved: power-on brings the defaults back", cfg.in_gain == 0 && cfg.cutoff == 90);
    host_turn(EN_K1, 4);
    host_turn(EN_K3, -10);
    host_turn(EN_ALGO, 2);
    tap(B_OCTUP);
    host_turn(EN_SELECT, 1);
    host_frame();
    rx.lat_count = 2;                            /* a session's latency result: kept by SAVE */
    rx.lat_min = 300;
    rx.lat_max = 400;
    rx.lat_sum = 700;
    press_save();
    check("SAVE: stored, SAVED shown", ui.saved == 1 && !strcmp(ui.msg, "SAVED") && host_erases > 0u);
    host_png("build/shots/saved.png");
    power_cycle();
    check("power-on: the saved values back", cfg.in_gain == 4 && cfg.cutoff == 80 && cfg.in_mode == IM_LEFT &&
          cfg.octave == 1 && cfg.page == PG_LINK);
    check("power-on: the saved latency result back", cfg.lat_count == 2 && cfg.lat_min == 300 &&
          cfg.lat_mean == 350 && cfg.lat_max == 400);
    set_page(PG_LAT);
    host_frame();
    host_png("build/shots/latency_saved.png");
    {   /* the unit ran another firmware since: its record in the same slot must read as empty */
        uint8_t other[sizeof(cfg_t)];
        memset(other, 0x11, sizeof other);
        host_nor_erase();
        store_save(0, 0x12345678u, other, sizeof other);
        power_cycle();
        check("another app's record: ignored (the defaults)", cfg.in_gain == 0 && cfg.cutoff == 90);
    }
    {   /* damaged fields: each back to its default, the good ones kept */
        cfg_t c;
        cfg_defaults(&c);
        c.in_gain = 100;
        c.in_mode = 9;
        c.syn_level = 5;
        c.cutoff = 200;
        c.release = 7;                           /* (good) */
        c.octave = -9;
        c.page = 3;
        c.lat_count = 1;
        c.lat_min = 900;                         /* min > max: damaged */
        c.lat_max = 100;
        c.lat_mean = 500;
        store_save(0, APP_ID, &c, sizeof c);
        power_cycle();
        check("damaged fields: back to their defaults", cfg.in_gain == 0 && cfg.in_mode == IM_STEREO &&
              cfg.syn_level == -6 && cfg.cutoff == 90 && cfg.octave == 0 && cfg.page == PG_METERS &&
              cfg.lat_count == 0);
        check("damaged record: a good field kept", cfg.release == 7);
    }
    {   /* an older, shorter record (the first two fields): the rest at their defaults */
        int8_t old[2] = {-5, IM_MONO};
        store_save(0, APP_ID, old, sizeof old);
        power_cycle();
        check("a shorter record: its fields, the rest default", cfg.in_gain == -5 && cfg.in_mode == IM_MONO &&
              cfg.syn_level == -6 && cfg.cutoff == 90);
    }
    flash_ok = 0;
    press_save();
    check("no flash: SAVE fails visibly", ui.saved == -1 && !strcmp(ui.msg, "SAVE FAILED"));
    flash_ok = 1;
    host_nor_erase();
    power_cycle();
}

/* ------------------------------------------------------------ sound --- */
static void sound(void)
{
    double f;
    uint32_t pkt, i;
    power_cycle();
    host_adc[FM1_ADC_MASTER] = 1023;             /* MASTER fully up: 256 (read every 4th frame, smoothed) */
    frames(400);
    quiet_input();
    check("MASTER fully up: 256", snd.master_q8 == 256);
    cfg.syn_level = 0;
    host_render(buf, 4096);
    check("silence with nothing held and no stream", peak(buf, 4096) == 0);

    drain_midi_out();
    fm1_in.notes = 1u;                           /* key 0: F3, 174.61 Hz */
    host_render(buf, FS / CTL * CTL);
    f = pitch(buf, FS / CTL * CTL);
    check("key F3: 174.6 Hz (+-0.5)", fabs(f - 174.61) < 0.5);
    check("key F3: peak about VAMP (a saw at 0 dB level)", peak(buf, FS / CTL * CTL) > 9000 &&
          peak(buf, FS / CTL * CTL) < 15000);
    check("key F3: the attack ramps from silence (no click)", peak(buf, 16) < 1000);
    check("key F3: left = right", buf[2000] == buf[2001] && buf[30001] == buf[30000]);
    check("key F3: MIDI out note-on 53 on channel 1", host_midi_out(&pkt) && pkt == (0x09u | 0x90u << 8 | 53u << 16 | KEY_VEL << 24));
    fm1_in.notes = 0;
    host_render(buf, 8192);
    check("released: MIDI out note-off 53", host_midi_out(&pkt) && pkt == (0x08u | 0x80u << 8 | 53u << 16));
    check("released: decays without a click (release 21 ms)", max_step(buf, 64) < 2500 && peak(buf + 2u * 2048u, 1024) < 200);
    check("released: exact silence after", peak(buf + 2u * 4096u, 4096) == 0);
    check("released: the voice is free", snd.v[0].env == 0 && !snd.v[0].gate && voices_on() == 0);

    cfg.octave = 1;
    fm1_in.notes = 1u;
    host_render(buf, FS / CTL * CTL);
    check("octave +1: key F3 plays F4, 349.2 Hz", fabs(pitch(buf, FS / CTL * CTL) - 349.23) < 1.0);
    cfg.octave = 0;                              /* changed while held: the off still matches the note it plays */
    fm1_in.notes = 0;
    host_render(buf, 8192);
    check("octave changed while held: released all the same", voices_on() == 0 && peak(buf + 2u * 4096u, 4096) == 0);
    drain_midi_out();

    fm1_in.notes = 0x1Fu;                        /* five keys: four voices, the oldest stolen */
    host_render(buf, CTL);
    check("five keys: four voices", voices_on() == 4u);
    {
        int has0 = 0, has4 = 0;
        for (i = 0; i < NV; i++) {
            has0 |= snd.v[i].gate && snd.v[i].key == 0;
            has4 |= snd.v[i].gate && snd.v[i].key == 4;
        }
        check("five keys: the newest plays, the oldest was stolen", has4 && !has0);
    }
    cfg.syn_level = -6;                          /* the default level: four voices fit, no clips */
    snd.clips = 0;
    host_render(buf, 8192);
    check("four voices at the default level (-6 dB): no clips", snd.clips == 0 && peak(buf, 8192) > 9000);
    cfg.syn_level = 0;
    fm1_in.notes = 0;
    host_render(buf, 16384);
    check("all released: silence", voices_on() == 0 && peak(buf + 2u * 8192u, 8192) == 0);
    drain_midi_out();

    host_midi(0x90, 69, 100);                    /* A4 over USB-MIDI */
    host_render(buf, FS / CTL * CTL);
    f = pitch(buf, FS / CTL * CTL);
    check("MIDI A4: 440 Hz (+-1)", fabs(f - 440.0) < 1.0);
    check("MIDI A4: the last note kept", snd.last_midi == 69u);
    host_midi(0x80, 60, 0);                      /* another note's off */
    host_render(buf, 2048);
    check("note-off of another note: A4 goes on", peak(buf + 2u * 1024u, 1024) > 3000);
    host_midi(0x90, 69, 0);                      /* note-on velocity 0 = off */
    host_render(buf, 8192);
    check("note-on velocity 0: off", peak(buf + 2u * 4096u, 4096) == 0);
    host_midi(0x91, 57, 100);                    /* any channel */
    host_midi(0x95, 64, 100);
    host_render(buf, 2048);
    check("channels 2 and 6 play too", voices_on() == 2u && peak(buf + 2u * 1024u, 1024) > 3000);
    host_midi(0xB3, 123, 0);                     /* all notes off */
    host_render(buf, 8192);
    check("CC 123: every note off", voices_on() == 0 && peak(buf + 2u * 4096u, 4096) == 0);
    host_midi(0x90, 62, 100);
    host_render(buf, 1024);
    midi_in_overflow = 1;                        /* a broken stream: events lost */
    host_render(buf, 8192);
    check("MIDI ring overflow: every MIDI note released", voices_on() == 0 && peak(buf + 2u * 4096u, 4096) == 0);

    fm1_in.notes = 1u;
    host_render(buf, 1024);
    host_midi(0x90, 64, 100);
    app_audio_stop();
    host_render(buf, 1024);
    check("app_audio_stop: silent at once, the MIDI note forgotten", peak(buf, 1024) == 0 && voices_on() == 0);
    host_render(buf, 1024);
    check("app_audio_stop: a key still held does not start again", peak(buf, 1024) == 0);
    fm1_in.notes = 0;
    host_render(buf, CTL);
    cfg.syn_level = DB_OFF;
    fm1_in.notes = 1u;
    host_render(buf, 4096);
    check("synth level OFF: silent", peak(buf, 4096) == 0);
    fm1_in.notes = 0;
    host_render(buf, 8192);
    cfg.syn_level = -6;
    drain_midi_out();
}

/* ------------------------------------------------------------ input --- */
static void feed_block(int16_t l, int16_t r)     /* one 32-frame packet, then one block rendered: a host at our rate */
{
    int16_t p[2u * CTL];
    uint32_t i;
    for (i = 0; i < CTL; i++)
        p[2u * i] = l, p[2u * i + 1u] = r;
    rx_packet(p, CTL);
}

static void feed(int16_t l, int16_t r, uint32_t blocks, int32_t *out)
{
    uint32_t b;
    for (b = 0; b < blocks; b++) {
        feed_block(l, r);
        host_render(out + 2u * CTL * b, CTL);
    }
}

static void input(void)
{
    uint32_t b, i;
    int32_t ol, or_;
    power_cycle();
    host_adc[FM1_ADC_MASTER] = 1023;
    frames(400);
    quiet_input();
    cfg.syn_level = DB_OFF;

    feed(10000, -5000, 2, buf);
    check("a new stream: silent while it primes (below the target fill)", peak(buf, 2u * CTL) == 0 && rx.streaming && !rx.primed);
    feed(10000, -5000, 40, buf);
    check("primed: playing", rx.primed && rx.fill_now >= RX_TARGET - CTL);
    check("primed: faded in, no click", max_step(buf, 40u * CTL) <= 10000 * RX_FADE / 256 + 1);
    ol = buf[2u * (40u * CTL - 1u)];
    or_ = buf[2u * (40u * CTL - 1u) + 1u];
    check("STEREO at 0 dB: L 10000, R -5000", ol == 10000 && or_ == -5000);
    host_frame();                                /* (the peaks: asked this frame, published at the next block) */
    feed(10000, -5000, 1, buf);
    host_frame();
    check("METERS: IN L and OUT L near -10 dB", ui.px[PK_INL] > db10_px(-120) && ui.px[PK_INL] < db10_px(-80) &&
          ui.px[PK_OUTL] == ui.px[PK_INL]);
    cfg.in_mode = IM_MONO;
    feed(10000, -5000, 2, buf);
    check("MONO: (L + R) / 2 on both", buf[2u * (2u * CTL - 1u)] == 2500 && buf[2u * (2u * CTL - 1u) + 1u] == 2500);
    cfg.in_mode = IM_LEFT;
    feed(10000, -5000, 2, buf);
    check("LEFT: L on both", buf[2u * (2u * CTL - 1u)] == 10000 && buf[2u * (2u * CTL - 1u) + 1u] == 10000);
    cfg.in_mode = IM_RIGHT;
    feed(10000, -5000, 2, buf);
    check("RIGHT: R on both", buf[2u * (2u * CTL - 1u)] == -5000 && buf[2u * (2u * CTL - 1u) + 1u] == -5000);
    cfg.in_mode = IM_STEREO;
    cfg.in_gain = 6;
    feed(10000, -5000, 2, buf);
    check("gain +6 dB: x 2 (+-1 %)", abs(buf[2u * (2u * CTL - 1u)] - 19953) < 200);
    cfg.in_gain = 12;
    feed(20000, -20000, 2, buf);
    check("gain +12 dB on a loud input: saturated, counted as clips", buf[2u * (2u * CTL - 1u)] == 32767 && snd.clips > 0u);
    cfg.in_gain = DB_OFF;
    feed(10000, -5000, 2, buf);
    check("gain OFF: silent", buf[2u * (2u * CTL - 1u)] == 0);
    cfg.in_gain = 0;
    feed(10000, -5000, 8, buf);
    snd.master_q8 = 128;
    feed(10000, -5000, 2, buf);
    check("MASTER at half: half the level", buf[2u * (2u * CTL - 1u)] == 5000);
    snd.master_q8 = 256;
    feed(10000, -5000, 4, buf);

    /* an underrun: the host pauses for 5 ms, less than a stop */
    b = rx.underruns;
    for (i = 0; i < 7u; i++)
        host_render(buf + 2u * CTL * i, CTL);
    check("a gap: faded to silence, no click", max_step(buf, 7u * CTL) <= 10000 * RX_FADE / 256 + 1 &&
          buf[2u * (7u * CTL - 1u)] == 0);
    check("a gap: not counted until the packets come back (it may be a stop)", rx.underruns == b && rx.streaming);
    feed(10000, -5000, 8, buf);
    check("the packets back: one underrun counted", rx.underruns == b + 1u);
    check("after the gap: primed and playing again", rx.primed && buf[2u * (8u * CTL - 1u)] == 10000);

    /* the host stops: after 20 ms the stream reads stopped, and its rest is dropped */
    b = rx.underruns;
    run_frames(2048);
    check("a stop: the stream ends after 20 ms quiet", !rx.streaming && rx.w == rx.r);
    check("a stop: not counted as an underrun", rx.underruns == b);
    feed(1000, 1000, 1, buf);
    check("a new start after a stop: a fresh stream (priming again)", rx.streaming && !rx.primed && rx.elapsed == CTL);
    quiet_input();

    /* overruns and bad packets */
    b = rx.overruns;
    for (i = 0; i < RX_N / CTL + 2u; i++)
        feed_block(1, 1);
    check("a host that sends too much: overruns counted, the ring full", rx.overruns == b + 2u && rx.w - rx.r == RX_N);
    {
        int16_t p[2u * (RX_MAXP + 1u)] = {0};
        b = rx.bad;
        rx_packet(p, 0);
        rx_packet(p, RX_MAXP + 1u);
        check("empty and oversized packets: counted as bad", rx.bad == b + 2u);
    }
    quiet_input();

    /* what goes to the host: the synth (and the ping), never the input (a loopback would feed it round) */
    sim.on = 1;
    sim.signal = 1;
    sim.loop = 1;
    memset(sim_back, 0, sizeof sim_back);
    run_frames(FS / 2u);
    {
        int any = 0;
        for (i = 0; i < SIM_N; i++)
            any |= sim_back[i] != 0;
        check("the simulated host streams (SIM): input heard", rx_state() == ST_SIM && peak(buf, CTL) > 0);
        check("to the host: nothing while the synth is silent (the input never goes back)", !any);
    }
    cfg.syn_level = -12;
    fm1_in.notes = 1u;
    run_frames(4096);
    {
        int any = 0;
        for (i = 0; i < SIM_N; i++)
            any |= sim_back[i] != 0;
        check("to the host: the synth while a key is held", any);
    }
    fm1_in.notes = 0;
    run_frames(8192);
    cfg.syn_level = DB_OFF;

    /* the latency loop: a ping out, back through the simulated host's loopback */
    sim.signal = 0;
    snd.reset_req = 1;
    run_frames(FS / 4u);
    rx.ping_req = 1;
    run_frames(FS / 10u);
    check("ping: back through the loopback (status OK)", rx.lat_status == LS_OK && rx.lat_count == 1u);
    check("ping: round trip = the host's delay + the FM-1's ring (256 + 64 .. 256 + 320 frames)",
          rx.lat_last >= SIM_LOOP + 64u && rx.lat_last <= SIM_LOOP + 320u);
    printf("  (round trip %u frames, %.1f ms; FM-1 ring mean %u frames)\n", rx.lat_last, rx.lat_last * 1000.0 / FS,
           rx.fill_avg_q4 >> 4);
    check("the ring's mean fill: about the target (RX_TARGET .. + 2 packets)", (rx.fill_avg_q4 >> 4) >= RX_TARGET - CTL &&
          (rx.fill_avg_q4 >> 4) <= RX_TARGET + 2u * 45u);
    for (i = 0; i < 4u; i++) {
        rx.ping_req = 1;
        run_frames(FS / 10u);
    }
    check("five pings: min <= mean <= max", rx.lat_count == 5u && rx.lat_min <= rx.lat_sum / 5u &&
          rx.lat_sum / 5u <= rx.lat_max);
    set_page(PG_LAT);
    host_frame();
    host_png("build/shots/latency_sim.png");
    sim.loop = 0;                                /* the host does not loop back: a timeout after 1 s */
    rx.ping_req = 1;
    run_frames(FS + FS / 5u);
    check("no loopback: a timeout after 1 s", rx.lat_status == LS_TIMEOUT && rx.timeouts == 1u && rx.lat_count == 5u);
    host_frame();
    host_png("build/shots/latency_timeout.png");

    /* the drift of a host clock 500 ppm fast, measured from 1 s into the stream */
    quiet_input();
    sim.on = 1;
    sim.signal = 1;
    sim.ppm = 500;
    run_frames(7u * FS);
    {
        int v;
        int32_t ppm = drift_ppm(&v);
        check("a host 500 ppm fast: drift shown about +500 ppm (+-60)", v && abs(ppm - 500) <= 60);
        printf("  (drift %d ppm)\n", ppm);
    }
    set_page(PG_LINK);
    host_frame();
    host_png("build/shots/link_sim.png");
    set_page(PG_METERS);
    host_frame();
    host_png("build/shots/meters_sim.png");
    sim.ppm = 0;
    quiet_input();
}

int main(void)
{
    if (system("mkdir -p build/shots"))
        return 1;
    screens();
    controls();
    persistence();
    sound();
    input();
    puts(failed ? "APP TEST FAILED" : "app test passed");
    return failed ? 1 : 0;
}
