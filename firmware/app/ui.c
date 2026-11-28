/* SPDX-License-Identifier: GPL-3.0-only
 * Copyright (C) 2026 R. Luke DuBois */
/* The panel (docs/SPEC.md "v0.2"): one page under a top bar and above a footer: the stream from the host, the
 * modulator's meter, the 16 bands' envelopes as bars (held while frozen), res / gain / noise, FREEZE, the voices,
 * the octave, the audio load, the output's meter.
 *   KNOB 1 res, KNOB 2 gain, KNOB 3 noise, KNOB 4 spread (0 .. 1 in steps of 0.01; the vocoder maps them)
 *   REC the freeze (toggle, its LED lit while frozen); OCT- / OCT+ the keys' octave; EDIT the counters to zero
 *   HOME held in the first seconds after power-on: the plain MIDI device (a way to the update path)
 *   MASTER the internal output's level
 * Lazy drawing, by rows: every row has a signature of what it shows; a frame sends only the rows whose signature
 * changed, everything when app_redraw is set. */
#define PAL_ICE 3u               /* tools/gen_ui_palettes.py PALETTES: GREY GREEN AMBER ICE .. (ids are append-only) */
#define TOP_H 26
#define FOOT_Y 218
#define FOOT_H 22
#define MSG_MS 2000u
#define BAR_X 60                 /* the meters' bars: x, width (-60 .. 0 dBFS) */
#define BAR_W 168
#define BANDS_Y 66
#define BANDS_H 76
#define BAND_MAX_H 56u           /* the tallest bar (the strip less the labels' line and the floor)*/
#define SAFE_WINDOW_MS 3000u     /* HOME held within this long after power-on ... */
#define SAFE_HOLD_MS 500u        /* ... for this long: the plain MIDI device */
#define K_GAIN0 8u               /* gain's knob at power-on: 1 + 49 x 0.08 = 4.9 (gen's default 5) */

typedef struct {
    uint8_t y, h;
    uint32_t (*sig)(uint32_t arg);
    void (*draw)(uint32_t arg);
    uint32_t arg;
} row_t;

static struct {
    uint32_t last_buttons, frames, t0;
    uint8_t drawn;               /* 0: draw everything */
    uint32_t sig[16];
    char msg[40];
    uint32_t msg_until;
    uint8_t msg_warn;
    uint32_t home_t0;
    uint8_t home_down;
    int32_t px[NPK], hold[NPK];  /* the meters: bar and hold, pixels */
    uint32_t hold_t[NPK];
    uint8_t hot[NPK];            /* the peak reached -1 dBFS (red) */
    uint8_t band_h[VB];          /* the bands' bars, pixels */
    uint32_t overlaps;           /* label / value rows whose texts would meet (lv_overlap) */
} ui;

/* ------------------------------------------------------------ helpers --- */
static uint32_t sig_mix(uint32_t h, uint32_t v) { return (h ^ v) * 16777619u; }

static char *unum(char *b, uint32_t u)           /* unsigned decimal; returns the end */
{
    char t[12];
    uint32_t n = 0;
    do
        t[n++] = (char)('0' + u % 10u);
    while ((u /= 10u) && n < sizeof t);
    while (n)
        *b++ = t[--n];
    *b = 0;
    return b;
}

static char *snum(char *b, int32_t v)            /* "+3", "0", "-12" */
{
    if (v > 0)
        *b++ = '+';
    else if (v < 0)
        *b++ = '-';
    return unum(b, v < 0 ? (uint32_t)-v : (uint32_t)v);
}

static char *cat(char *b, const char *s)         /* append; returns the end */
{
    while (*s)
        *b++ = *s++;
    *b = 0;
    return b;
}

static char *cnum(char *b, uint32_t u)           /* a counter on screen: at most "99999+" */
{
    return u > 99999u ? cat(b, "99999+") : unum(b, u);
}

static char *fix(char *b, uint32_t v, uint32_t div)   /* v / div with one or two decimals: "0.25", "23.8" */
{
    b = unum(b, v / div);
    *b++ = '.';
    if (div == 100u)
        *b++ = (char)('0' + v % 100u / 10u);
    *b++ = (char)('0' + v % 10u);
    *b = 0;
    return b;
}

static void msg(const char *s, int warn)
{
    str_cpy(ui.msg, s, sizeof ui.msg);
    ui.msg_until = fm1_ms + MSG_MS;
    ui.msg_warn = (uint8_t)warn;
}

static int msg_on(void) { return ui.msg[0] && (int32_t)(ui.msg_until - fm1_ms) > 0; }

/* a peak (Q15) -> dBFS x 10, -999 for silence: log2 from the leading bit and a corrected mantissa
 * (log2(1 + f) ~ f + 0.34 f (1 - f): within 0.1 dB), then x 6.02 */
static int32_t peak_db10(int32_t p)
{
    int32_t n, f, l2;
    if (p <= 0)
        return -999;
    n = 31 - __builtin_clz((uint32_t)p);
    f = (int32_t)(((uint32_t)p << (31 - n)) >> 23) - 256;   /* 0 .. 255: the mantissa's fraction, Q8 */
    l2 = n * 256 + f + (f * (256 - f) * 87 >> 16);
    return (l2 - 3840) * 15413 >> 16;            /* (log2 32767 = 15.0 -> 3840 in Q8; 60.2 / 256 x 65536 = 15413) */
}

static int32_t db10_px(int32_t db10)
{
    int32_t px = (db10 + 600) * BAR_W / 600;
    return px < 0 ? 0 : px > BAR_W ? BAR_W : px;
}

static uint16_t state_colour(uint32_t st)
{
    return st == ST_STREAM ? T_THEME : st == ST_SIM ? T_ACCENT : st == ST_IDLE ? T_MID : T_DIM;
}

static const char *state_text(uint32_t st)
{
    return st == ST_STREAM ? "44.1K" : st == ST_SIM ? "SIMULATED" : st == ST_IDLE ? "IDLE" : "OFF: USB MIDI ONLY";
}

/* a label at x 8 and a value right-aligned at 232 must not meet (the host lint sees cut text, not two texts
 * running into each other): counted here, 0 in the tests at the widest values */
static void lv_overlap(const char *label, const char *value)
{
    if (8 + text_w(&AF_S, label) + 8 > 232 - text_w(&AF_S, value))
        ui.overlaps++;
}

static void row_lv(uint32_t y, uint32_t h, const char *label, const char *value, uint16_t vc_)
{
    lv_overlap(label, value);
    cv_begin(240, h, T_BG);
    cv_text(8, CAP_IN(S, (int32_t)h), &AF_S, label, T_MID);
    cv_text_r(232, CAP_IN(S, (int32_t)h), &AF_S, value, vc_, T_BG);
    cv_blit(0, y);
}

static uint32_t drops(void) { return rx.underruns + rx.overruns + rx.bad; }

static uint32_t cpu_pct(void) { return audio_cpu_q8 * 100u / 256u; }   /* the whole audio ISR (audio.c) */
static uint32_t voc_pct(void) { return snd.voc_q8 * 100u / 256u; }     /* the vocoder alone (sound.c) */

/* ------------------------------------------------------------ rows --- */
enum { R_FROM, R_PARAMS, R_STATUS };
static const char *const PK_NAME[NPK] = {"VOICE", "SYNTH", "OUT"};

static uint32_t sig_top(uint32_t a)
{
    (void)a;
    return sig_mix(2166136261u, rx_state());
}

static void draw_top(uint32_t a)
{
    (void)a;
    cv_begin(240, TOP_H, T_BG);
    cv_text(8, CAP_IN(M, TOP_H - 1), &AF_M, APP_NAME, T_TEXT);
    cv_text_r(214, CAP_IN(S, TOP_H - 1), &AF_S, APP_VERSION, T_MID, T_BG);
    cv_rrect(222, 8, 10, 10, 5, state_colour(rx_state()), T_BG);
    cv_rect(0, TOP_H - 1, 240, 1, T_LINE);
    cv_blit(0, 0);
}

static uint32_t sig_foot(uint32_t a)
{
    uint32_t h = sig_mix(2166136261u, rx_midi_only), i;
    (void)a;
    if (msg_on())
        for (i = 0; ui.msg[i]; i++)
            h = sig_mix(h, (uint8_t)ui.msg[i]);
    return sig_mix(h, (uint32_t)msg_on() << 1 | ui.msg_warn);
}

static void draw_foot(uint32_t a)
{
    int on = msg_on();
    (void)a;
    cv_begin(240, FOOT_H, T_BG);
    cv_rect(0, 0, 240, 1, T_LINE);
    cv_text_in(0, CAP_IN(S, FOOT_H) + 1, 240, &AF_S,
               on ? ui.msg : rx_midi_only ? "USB MIDI ONLY UNTIL POWER-OFF" : "KNOBS 1-4 \xB7 REC FREEZE \xB7 OCT -/+",
               on ? (ui.msg_warn ? T_ACCENT : T_TEXT) : rx_midi_only ? T_ACCENT : T_DIM, T_BG);
    cv_blit(0, FOOT_Y);
}

static uint32_t sig_meter(uint32_t k)
{
    return sig_mix(sig_mix(sig_mix(2166136261u, (uint32_t)ui.px[k]), (uint32_t)ui.hold[k]), ui.hot[k]);
}

static void draw_meter(uint32_t k)
{
    static const uint8_t Y[NPK] = {47, 0, 199};
    cv_begin(240, 17, T_BG);
    cv_text(8, CAP_IN(S, 17), &AF_S, PK_NAME[k], T_MID);
    cv_rect(BAR_X, 5, BAR_W, 7, T_LINE);
    if (ui.px[k])
        cv_rect(BAR_X, 5, ui.px[k], 7, ui.hot[k] ? T_REC : T_THEME);
    if (ui.hold[k] > 1)
        cv_rect(BAR_X + ui.hold[k] - 2, 3, 2, 11, ui.hot[k] ? T_REC : T_TEXT);
    cv_blit(0, Y[k]);
}

static uint32_t sig_bands(uint32_t a)
{
    uint32_t h = sig_mix(2166136261u, vc.freeze), k;
    (void)a;
    for (k = 0; k < VB; k++)
        h = sig_mix(h, ui.band_h[k]);
    return h;
}

static void draw_bands(uint32_t a)               /* the 16 envelopes, low to high, 14 px a band */
{
    uint32_t k;
    uint16_t c = vc.freeze ? T_ACCENT : T_THEME;
    (void)a;
    int32_t ly = BANDS_H - (int32_t)AF_S.h, floor = ly - 1;   /* the labels' line at the bottom, the bars above */
    cv_begin(240, BANDS_H, T_BG);
    for (k = 0; k < VB; k++) {
        int32_t x = 9 + (int32_t)k * 14, h = ui.band_h[k];
        cv_rect(x, floor, 11, 1, T_LINE);
        if (h)
            cv_rect(x, floor - h, 11, h, c);
    }
    cv_text(8, ly, &AF_S, "100", T_DIM);
    cv_text_r(232, ly, &AF_S, "4.5K", T_DIM, T_BG);
    if (vc.freeze)
        cv_text_in(0, ly, 240, &AF_S, "FROZEN", T_ACCENT, T_BG);
    cv_blit(0, BANDS_Y);
}

static uint32_t sig_info(uint32_t k)
{
    uint32_t h = sig_mix(2166136261u, k);
    switch (k) {
    case R_FROM: return sig_mix(sig_mix(h, rx_state()), drops());
    case R_PARAMS: return sig_mix(sig_mix(sig_mix(sig_mix(h, vc.k_res), vc.k_gain), vc.k_noise), vc.k_spread);
    default:
        return sig_mix(sig_mix(sig_mix(sig_mix(sig_mix(h, vc.freeze), syn.sounding), (uint32_t)syn.octave),
                               cpu_pct()), voc_pct());
    }
}

static void draw_params(void)                    /* four columns: RES, GAIN, NOISE, SPREAD (0 .. 1): KNOB 1..4 */
{
    static const char *const L[4] = {"RES", "GAIN", "NOISE", "SPREAD"};
    uint8_t v[4];
    char b[12];
    uint32_t k;
    v[0] = vc.k_res;
    v[1] = vc.k_gain;
    v[2] = vc.k_noise;
    v[3] = vc.k_spread;
    cv_begin(240, 34, T_BG);
    for (k = 0; k < 4u; k++) {
        cv_text_in((int32_t)k * 60, 0, 60, &AF_S, L[k], T_MID, T_BG);
        fix(b, v[k], 100u);
        cv_text_in((int32_t)k * 60, 15, 60, &AF_M, b, T_THEME, T_BG);
    }
    cv_blit(0, 144);
}

/* FREEZE, the voices, the octave, and the load: CPU the whole audio ISR, VOC the vocoder's filter bank alone (both
 * a share of the time a half buffer lasts, averaged over ~93 ms; red over 80 %) */
static void draw_status(void)
{
    char b[16];
    cv_begin(240, 19, T_BG);
    if (vc.freeze) {
        cv_rrect(4, 2, 54, 15, 4, T_ACCENT, T_BG);
        cv_text_in(4, CAP_IN(S, 19), 54, &AF_S, "FREEZE", T_INK, T_ACCENT);
    } else
        cv_text_in(4, CAP_IN(S, 19), 54, &AF_S, "FREEZE", T_DIM, T_BG);
    unum(cat(b, "V"), syn.sounding);
    cv_text_in(60, CAP_IN(S, 19), 32, &AF_S, b, syn.sounding ? T_TEXT : T_DIM, T_BG);
    snum(cat(b, "OCT "), syn.octave);
    cv_text_in(92, CAP_IN(S, 19), 44, &AF_S, b, T_TEXT, T_BG);
    cat(unum(cat(b, "CPU "), cpu_pct()), "%");
    cv_text_in(136, CAP_IN(S, 19), 52, &AF_S, b, cpu_pct() > 80u ? T_REC : T_MID, T_BG);
    cat(unum(cat(b, "VOC "), voc_pct()), "%");
    cv_text_in(188, CAP_IN(S, 19), 50, &AF_S, b, voc_pct() > 80u ? T_REC : T_MID, T_BG);
    cv_blit(0, 180);
}

static void draw_info(uint32_t k)
{
    char b[40], *p;
    uint32_t st;
    switch (k) {
    case R_FROM:
        st = rx_state();
        p = cat(b, state_text(st));
        if (drops())
            cnum(cat(p, " \xB7 DROPS "), drops());
        row_lv(28, 19, "HOST", b, drops() ? T_REC : state_colour(st));
        break;
    case R_PARAMS: draw_params(); break;
    default: draw_status(); break;
    }
}

static const row_t ROWS[] = {
    {0, TOP_H, sig_top, draw_top, 0},
    {28, 19, sig_info, draw_info, R_FROM},
    {47, 17, sig_meter, draw_meter, PK_MOD},
    {BANDS_Y, BANDS_H, sig_bands, draw_bands, 0},
    {144, 34, sig_info, draw_info, R_PARAMS},
    {180, 19, sig_info, draw_info, R_STATUS},
    {199, 17, sig_meter, draw_meter, PK_OUT},
    {FOOT_Y, FOOT_H, sig_foot, draw_foot, 0}};
#define NROWS (sizeof ROWS / sizeof ROWS[0])

static void ui_draw(void)                        /* the rows that changed; everything after app_redraw */
{
    uint32_t i, s;
    int all = !ui.drawn;
    if (all) {
        lcd_fill(0, 0, 240, 240, T_BG);
        ui.drawn = 1;
    }
    for (i = 0; i < NROWS; i++) {
        s = ROWS[i].sig(ROWS[i].arg);
        if (!all && s == ui.sig[i])
            continue;
        ui.sig[i] = s;
        ROWS[i].draw(ROWS[i].arg);
    }
}

/* ------------------------------------------------------------ input --- */
static void ui_master(void)                      /* the MASTER pot as the internal output's level, 0 .. 256 */
{
    static int32_t avg = -1;
    int32_t v, q;
    if (ui.frames & 3u)
        return;
    v = fm1_adc_read(FM1_ADC_MASTER);
    if (v < 0)
        return;
    avg = avg < 0 ? v << 4 : avg + v - (avg >> 4);
    q = (avg >> 4) * 257 >> 10;
    if (q - snd.master_q8 > 2 || snd.master_q8 - q > 2 || q == 0 || q == 256)
        snd.master_q8 = q > 256 ? 256 : q;
}

static void usb_audio_off(void)                  /* the plain MIDI device until the next power-on */
{
    rx_midi_only = 1;
#if FELUCCA_UAC_OUT
    usb_uac_switch(0);
#endif
    msg("USB: MIDI ONLY (AUDIO OFF)", 1);
}

static uint8_t knob(uint32_t role, uint8_t v)    /* a knob's detents onto 0 .. 100 */
{
    int32_t s = panel_enc(role), n = (int32_t)v + s;
    return (uint8_t)(n < 0 ? 0 : n > 100 ? 100 : n);
}

static void ui_knobs(void)
{
    char b[40], *p;
    uint8_t v;
    if ((v = knob(EN_K1, vc.k_res)) != vc.k_res) {   /* res: Q = 15 + 35 x (shown x 10 in integers) */
        vc.k_res = v;
        p = fix(cat(b, "RES "), v, 100u);
        fix(cat(p, " \xB7 Q "), 150u + (35u * v + 5u) / 10u, 10u);
        msg(b, 0);
    }
    if ((v = knob(EN_K2, vc.k_gain)) != vc.k_gain) {   /* gain: 1 + 49 x */
        vc.k_gain = v;
        p = fix(cat(b, "GAIN "), v, 100u);
        fix(cat(p, " \xB7 X"), 10u + (49u * v + 5u) / 10u, 10u);
        msg(b, 0);
    }
    if ((v = knob(EN_K3, vc.k_noise)) != vc.k_noise) {
        vc.k_noise = v;
        fix(cat(b, "NOISE "), v, 100u);
        msg(b, 0);
    }
    if ((v = knob(EN_K4, vc.k_spread)) != vc.k_spread) {
        vc.k_spread = v;
        p = fix(cat(b, "SPREAD "), v, 100u);
        cat(p, v ? (v == 100u ? " \xB7 ODD L, EVEN R" : "") : " \xB7 MONO");
        msg(b, 0);
    }
}

static void ui_buttons(void)
{
    char b[24];
    uint32_t now = fm1_in.buttons, pressed = now & ~ui.last_buttons;
    ui.last_buttons = now;
    if (pressed & panel_mask(B_REC)) {
        vc.freeze = !vc.freeze;
        msg(vc.freeze ? "FREEZE ON: THE SHAPE HELD" : "FREEZE OFF", 0);
    }
    if (pressed & panel_mask(B_OCTDN) && syn.octave > OCT_MIN) {
        syn.octave--;
        snum(cat(b, "OCTAVE "), syn.octave);
        msg(b, 0);
    }
    if (pressed & panel_mask(B_OCTUP) && syn.octave < OCT_MAX) {
        syn.octave++;
        snum(cat(b, "OCTAVE "), syn.octave);
        msg(b, 0);
    }
    if (pressed & panel_mask(B_EDIT)) {
        rx.reset_req = 1;
#if FELUCCA_UAC
        uac.underruns = uac.overruns = uac.missed = 0;   /* (main loop: a count lost to a race is harmless) */
#endif
        msg("COUNTERS RESET", 0);
    }
    if (pressed & panel_mask(B_HOME)) {
        ui.home_t0 = fm1_ms;
        ui.home_down = 1;
    }
    if (!panel_held(B_HOME))
        ui.home_down = 0;
    if (ui.home_down && !rx_midi_only && ui.home_t0 - ui.t0 < SAFE_WINDOW_MS && fm1_ms - ui.home_t0 >= SAFE_HOLD_MS)
        usb_audio_off();
}

static void ui_meters(void)                      /* the peaks since the last frame -> bars and holds; the bands */
{
    uint32_t k;
    for (k = 0; k < NPK; k++) {
        int32_t p = snd.pk_pub[k], px = db10_px(peak_db10(p));
        ui.px[k] = px;
        ui.hot[k] = p >= 29204;                  /* -1 dBFS */
        if (px >= ui.hold[k]) {
            ui.hold[k] = px;
            ui.hold_t[k] = fm1_ms;
        } else if (fm1_ms - ui.hold_t[k] > 1000u)
            ui.hold[k] = ui.hold[k] > 3 ? ui.hold[k] - 3 : 0;
    }
    snd.pk_req = 1;                              /* the ISR publishes the next peaks at its next block */
    for (k = 0; k < VB; k++)                     /* 0 .. 255 (60 dB) -> 0 .. 56 px, in 4 px steps (fewer redraws) */
        ui.band_h[k] = (uint8_t)(vc.pub_env[k] * BAND_MAX_H / 255u & ~3u);
}

static void ui_leds(void)                        /* held buttons, REC while frozen, the keys whose voice sounds */
{
    uint32_t b, k;
    for (b = 0; b < NB; b++)
        fm1_led_key(panel.btn[b], panel_held(b) || (b == B_REC && vc.freeze));
    for (k = 0; k < 27u; k++)
        fm1_led_key(14u + k, (int)((syn.lit >> k) & 1u));
}

static void ui_init(void)
{
    palette_set(PAL_ICE);
    ui.drawn = 0;
    ui.t0 = fm1_ms;
    vc.k_gain = K_GAIN0;
}

static void ui_frame(void)
{
    ui.frames++;
    ui_master();
    ui_knobs();
    ui_buttons();
    ui_meters();
    ui_leds();
    if (app_redraw) {
        app_redraw = 0;
        ui.drawn = 0;
    }
    ui_draw();
}
