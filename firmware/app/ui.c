/* SPDX-License-Identifier: GPL-3.0-only
 * Copyright (C) 2026 R. Luke DuBois */
/* The panel (docs/SPEC.md "Screen", "Controls"): one page under a top bar and above a footer: the stream from the
 * host and its meters, the receive buffer, the dropouts, the clock, the stream back to the host, the speaker's
 * meters. EDIT resets the counters; HOME held in the first seconds after power-on presents the plain MIDI device
 * (a way to the update path if a host does not take the audio device); the MASTER pot is the speaker's level.
 *
 * Lazy drawing, by rows: every row has a signature of what it shows; a frame sends only the rows whose signature
 * changed (a meter row is 240 x 18: ~6 ms on the SPI, the whole screen ~75 ms), everything when app_redraw is set. */
#define PAL_ICE 3u               /* tools/gen_ui_palettes.py PALETTES: GREY GREEN AMBER ICE .. (ids are append-only) */
#define TOP_H 26
#define FOOT_Y 218
#define FOOT_H 22
#define MSG_MS 2000u
#define BAR_X 60                 /* the meters' bars: x, width (-60 .. 0 dBFS) */
#define BAR_W 168
#define RING_SCALE 384u          /* the buffer bar: 0 .. this many frames */
#define SAFE_WINDOW_MS 3000u     /* HOME held within this long after power-on ... */
#define SAFE_HOLD_MS 500u        /* ... for this long: the plain MIDI device */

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

static char *ms10(char *b, uint32_t frames)      /* frames -> "12.3" (ms, one decimal); up to 4 s */
{
    uint32_t t = ((frames > 4u * FS ? 4u * FS : frames) * 10000u + FS / 2u) / FS;
    b = unum(b, t / 10u);
    *b++ = '.';
    *b++ = (char)('0' + t % 10u);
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
    return st == ST_STREAM ? "44.1K 16-BIT STEREO" : st == ST_SIM ? "SIMULATED 44.1K" :
           st == ST_IDLE ? "IDLE" : "OFF: USB MIDI ONLY";
}

/* a label at x 8 and a value right-aligned at 232 must not meet (the host lint sees cut text, not two texts
 * running into each other): counted here, 0 in the tests at the widest values */
static void lv_overlap(const char *label, const char *value)
{
    if (8 + text_w(&AF_S, label) + 8 > 232 - text_w(&AF_S, value))
        ui.overlaps++;
}

static void row_lv(uint32_t y, uint32_t h, const char *label, const char *value, uint16_t vc)
{
    lv_overlap(label, value);
    cv_begin(240, h, T_BG);
    cv_text(8, CAP_IN(S, (int32_t)h), &AF_S, label, T_MID);
    cv_text_r(232, CAP_IN(S, (int32_t)h), &AF_S, value, vc, T_BG);
    cv_blit(0, y);
}

/* the stream back to the host: 0 idle, 1 open (alt 1, not read yet), 2 recording; and its glitches */
static uint32_t back_state(void)
{
#if FELUCCA_UAC
    return !uac.alt ? 0u : uac.flowing ? 2u : 1u;
#else
    return 0;
#endif
}

static uint32_t back_drops(void)
{
#if FELUCCA_UAC
    return uac.underruns + uac.overruns + uac.missed;
#else
    return 0;
#endif
}

/* ------------------------------------------------------------ rows --- */
enum { R_FROM, R_BUF, R_DROPS, R_CLOCK, R_BACK };
static const char *const PK_NAME[NPK] = {"IN L", "IN R", "SPK L", "SPK R"};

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
               on ? ui.msg : rx_midi_only ? "USB MIDI ONLY UNTIL POWER-OFF" : "MASTER: SPEAKER \xB7 EDIT: RESET",
               on ? (ui.msg_warn ? T_ACCENT : T_TEXT) : rx_midi_only ? T_ACCENT : T_DIM, T_BG);
    cv_blit(0, FOOT_Y);
}

static uint32_t sig_meter(uint32_t k)
{
    return sig_mix(sig_mix(sig_mix(2166136261u, (uint32_t)ui.px[k]), (uint32_t)ui.hold[k]), ui.hot[k]);
}

static void draw_meter(uint32_t k)
{
    static const uint8_t Y[NPK] = {48, 66, 181, 199};
    cv_begin(240, 18, T_BG);
    cv_text(8, CAP_IN(S, 18), &AF_S, PK_NAME[k], T_MID);
    cv_rect(BAR_X, 5, BAR_W, 8, T_LINE);
    if (ui.px[k])
        cv_rect(BAR_X, 5, ui.px[k], 8, ui.hot[k] ? T_REC : T_THEME);
    if (ui.hold[k] > 1)
        cv_rect(BAR_X + ui.hold[k] - 2, 3, 2, 12, ui.hot[k] ? T_REC : T_TEXT);
    cv_blit(0, Y[k]);
}

static uint32_t sig_info(uint32_t k)
{
    uint32_t h = sig_mix(2166136261u, k);
    switch (k) {
    case R_FROM: return sig_mix(h, rx_state());
    case R_BUF: return sig_mix(sig_mix(sig_mix(h, rx.fill_now / 4u), rx.fill_min), rx.fill_max);
    case R_DROPS: return sig_mix(sig_mix(h, rx.underruns), rx.overruns + rx.bad);
    case R_CLOCK: return sig_mix(sig_mix(h, (uint32_t)rx_ppm()), rx.streaming ? rx.elapsed / FS : 0xFFFFFFFFu);
    default: return sig_mix(sig_mix(h, back_state()), back_drops());
    }
}

static void draw_buf(void)
{
    char b[32], *p;
    int32_t x0 = 8, w = 224, fx;
    uint32_t f = rx.fill_now;
    p = unum(b, f);
    p = cat(p, " FR \xB7 ");
    cat(ms10(p, f), " MS");
    cv_begin(240, 36, T_BG);
    lv_overlap("BUFFER", b);
    cv_text(8, CAP_IN(S, 20), &AF_S, "BUFFER", T_MID);
    cv_text_r(232, CAP_IN(S, 20), &AF_S, b, T_TEXT, T_BG);
    cv_rect(x0, 22, w, 8, T_LINE);
    fx = (int32_t)((f > RING_SCALE ? RING_SCALE : f) * (uint32_t)w / RING_SCALE);
    if (fx)
        cv_rect(x0, 22, fx, 8, T_THEME);
    cv_rect(x0 + (int32_t)(RX_TARGET * (uint32_t)w / RING_SCALE), 19, 1, 14, T_TEXT);   /* the target */
    if (rx.fill_max >= rx.fill_min) {            /* the half-start fill's range since the stream began (or EDIT) */
        uint32_t lo = rx.fill_min > RING_SCALE ? RING_SCALE : rx.fill_min;
        uint32_t hi = rx.fill_max > RING_SCALE ? RING_SCALE : rx.fill_max;
        cv_rect(x0 + (int32_t)(lo * (uint32_t)w / RING_SCALE), 31, 2, 4, T_ACCENT);
        cv_rect(x0 + (int32_t)(hi * (uint32_t)w / RING_SCALE) - 2, 31, 2, 4, T_ACCENT);
    }
    cv_blit(0, 86);
}

static void draw_info(uint32_t k)
{
    char b[40], *p;
    uint32_t st;
    switch (k) {
    case R_FROM:
        st = rx_state();
        row_lv(28, 20, "FROM HOST", state_text(st), state_colour(st));
        break;
    case R_BUF: draw_buf(); break;
    case R_DROPS:
        p = cnum(cat(b, "UNDER "), rx.underruns);   /* (OVER: packets dropped, the ring full or a bad one) */
        cnum(cat(p, " \xB7 OVER "), rx.overruns + rx.bad);
        row_lv(124, 19, "DROPS", b, rx.underruns | rx.overruns | rx.bad ? T_REC : T_TEXT);
        break;
    case R_CLOCK:
        if (rx.streaming) {
            uint32_t s = rx.elapsed / FS;
            p = cat(snum(b, rx_ppm()), " PPM \xB7 ");
            p = unum(p, s / 60u);
            *p++ = ':';
            *p++ = (char)('0' + s % 60u / 10u);
            *p++ = (char)('0' + s % 10u);
            *p = 0;
        } else
            str_cpy(b, "--", sizeof b);
        row_lv(143, 19, "CLOCK \xB7 UP", b, T_TEXT);
        break;
    default:
        st = back_state();
        p = cat(b, st == 2u ? "RECORDING" : st == 1u ? "OPEN" : "IDLE");
        if (back_drops())
            cnum(cat(p, " \xB7 DROPS "), back_drops());
        row_lv(162, 19, "TO HOST", b, back_drops() ? T_REC : st == 2u ? T_THEME : T_MID);
        break;
    }
}

static const row_t ROWS[] = {
    {0, TOP_H, sig_top, draw_top, 0},
    {28, 20, sig_info, draw_info, R_FROM},
    {48, 18, sig_meter, draw_meter, PK_INL}, {66, 18, sig_meter, draw_meter, PK_INR},
    {86, 36, sig_info, draw_info, R_BUF},
    {124, 19, sig_info, draw_info, R_DROPS}, {143, 19, sig_info, draw_info, R_CLOCK},
    {162, 19, sig_info, draw_info, R_BACK},
    {181, 18, sig_meter, draw_meter, PK_OUTL}, {199, 18, sig_meter, draw_meter, PK_OUTR},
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
static void ui_master(void)                      /* the MASTER pot as the speaker's level, 0 .. 256 (as Percolator) */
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

static void ui_buttons(void)
{
    uint32_t now = fm1_in.buttons, pressed = now & ~ui.last_buttons;
    ui.last_buttons = now;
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

static void ui_meters(void)                      /* the peaks since the last frame -> bars and holds */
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
}

static void ui_leds(void)                        /* what is held is lit (ids: 0..13 buttons, 14..40 keys) */
{
    uint32_t i;
    for (i = 0; i < 14u; i++)
        fm1_led_key(i, (int)((fm1_in.buttons >> i) & 1u));
    for (i = 0; i < 27u; i++)
        fm1_led_key(14u + i, (int)((fm1_in.notes >> i) & 1u));
}

static void ui_init(void)
{
    palette_set(PAL_ICE);
    ui.drawn = 0;
    ui.t0 = fm1_ms;
}

static void ui_frame(void)
{
    ui.frames++;
    ui_master();
    ui_buttons();
    ui_meters();
    ui_leds();
    if (app_redraw) {
        app_redraw = 0;
        ui.drawn = 0;
    }
    ui_draw();
}
