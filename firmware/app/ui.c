/* SPDX-License-Identifier: GPL-3.0-only
 * Copyright (C) 2026 R. Luke DuBois */
/* The panel (docs/SPEC.md "Controls", "Screens"): the controls, the LEDs, the MASTER pot, and the three pages
 * METERS, LINK and LATENCY under a top bar and above a footer.
 *
 * Lazy drawing, by rows: every page is a list of rows (a strip of the screen each), every row has a signature of
 * what it shows; a frame draws only the rows whose signature changed (a meter row is 240 x 22: ~7 ms on the SPI,
 * where the whole screen is ~75 ms), and everything after a page change or when the platform sets app_redraw. */
#define PAL_ICE 3u               /* tools/gen_ui_palettes.py PALETTES: GREY GREEN AMBER ICE .. (dark blue, blue values,
                                  * a warm accent for warnings; ids are append-only) */
#define TOP_H 26
#define FOOT_Y 214
#define FOOT_H 26
#define HOLD_MS 1000u            /* PLAY held this long: repeating pings */
#define PING_EVERY_MS 500u
#define MSG_MS 1500u
#define BAR_X 60                 /* the meters' bars: x, width (-60 .. 0 dBFS) */
#define BAR_W 168
#define RING_SCALE 256u          /* the LINK page's ring bar: 0 .. this many frames */

typedef struct {
    uint8_t y, h;
    uint32_t (*sig)(uint32_t arg);
    void (*draw)(uint32_t arg);
    uint32_t arg;
} row_t;

static struct {
    uint32_t last_buttons, frames;
    uint8_t drawn_page;          /* the page on the screen (0xFF: none: draw all) */
    uint32_t sig[16];            /* the drawn rows' signatures, by index in the page's list */
    char msg[40];
    uint32_t msg_until;
    uint8_t msg_warn;
    int8_t saved;                /* 1 SAVED, -1 SAVE FAILED, 0 nothing (cleared by any change) */
    uint32_t play_t0;
    uint8_t play_down, play_long, cont;
    uint32_t next_ping;
    int32_t px[NPK], hold[NPK];  /* the meters: bar and hold, pixels */
    uint32_t hold_t[NPK];
    uint8_t hot[NPK];            /* the peak reached -1 dBFS (red) */
    uint32_t pkts_prev, pps, pps_t;   /* packets per second, measured over a second */
    uint32_t drift_in0, drift_el0;    /* the drift's reference point (1 s into the stream) */
    uint8_t drift_ref;
} ui = {.drawn_page = 0xFF};

/* ------------------------------------------------------------ helpers --- */
static uint32_t sig_mix(uint32_t h, uint32_t v) { return (h ^ v) * 16777619u; }

static char *num(char *b, int32_t v)             /* signed decimal; returns the end */
{
    char t[12];
    uint32_t n = 0, u = v < 0 ? (uint32_t)-v : (uint32_t)v;
    if (v < 0)
        *b++ = '-';
    do
        t[n++] = (char)('0' + u % 10u);
    while ((u /= 10u) && n < sizeof t);
    while (n)
        *b++ = t[--n];
    *b = 0;
    return b;
}

static char *unum(char *b, uint32_t u)          /* unsigned decimal (a counter); returns the end */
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

static char *cat(char *b, const char *s)         /* append; returns the end */
{
    while (*s)
        *b++ = *s++;
    *b = 0;
    return b;
}

static char *num_signed(char *b, int32_t v)      /* "+3", "0", "-12" */
{
    if (v > 0)
        *b++ = '+';
    return num(b, v);
}

static char *ms10(char *b, uint32_t frames)      /* frames -> "12.3" (ms, one decimal); up to 4 s (32-bit) */
{
    uint32_t t = ((frames > 4u * FS ? 4u * FS : frames) * 10000u + FS / 2u) / FS;
    b = num(b, (int32_t)(t / 10u));
    *b++ = '.';
    *b++ = (char)('0' + t % 10u);
    *b = 0;
    return b;
}

static char *db_text(char *b, int32_t db)        /* "+3 DB", "OFF" */
{
    if (db <= DB_OFF)
        return cat(b, "OFF");
    b = num_signed(b, db);
    return cat(b, " DB");
}

static void msg(const char *s, int warn)
{
    str_cpy(ui.msg, s, sizeof ui.msg);
    ui.msg_until = fm1_ms + MSG_MS;
    ui.msg_warn = (uint8_t)warn;
}

/* a peak (Q15) -> dBFS x 10, -600 and below for silence: log2 from the leading bit and a corrected mantissa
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

static int32_t db10_px(int32_t db10) { return clampi((db10 + 600) * BAR_W / 600, 0, BAR_W); }

static uint16_t state_colour(uint32_t st)
{
    return st == ST_STREAM ? T_THEME : st == ST_SIM ? T_ACCENT : st == ST_IDLE ? T_MID : T_DIM;
}

static const char *state_text(uint32_t st)
{
    return st == ST_STREAM ? "44.1K 16-BIT STEREO" : st == ST_SIM ? "SIMULATED 44.1K" :
           st == ST_IDLE ? "IDLE" : "OFF: SOON (M1)";
}

/* a label on the left and a value on the right, AF_S, in a strip of h */
static void row_lv(uint32_t y, uint32_t h, const char *label, const char *value, uint16_t vc)
{
    cv_begin(240, h, T_BG);
    cv_text(8, CAP_IN(S, (int32_t)h), &AF_S, label, T_MID);
    cv_text_r(232, CAP_IN(S, (int32_t)h), &AF_S, value, vc, T_BG);
    cv_blit(0, y);
}

/* ------------------------------------------------------------ common rows --- */
static uint32_t sig_top(uint32_t a)
{
    (void)a;
    return sig_mix(sig_mix(2166136261u, cfg.page), rx_state());
}

static void draw_top(uint32_t a)
{
    (void)a;
    cv_begin(240, TOP_H, T_BG);
    cv_text(8, CAP_IN(M, TOP_H - 1), &AF_M, APP_NAME, T_TEXT);
    cv_text_r(214, CAP_IN(S, TOP_H - 1), &AF_S, PAGE_NAME[cfg.page], T_MID, T_BG);
    cv_rrect(222, 8, 10, 10, 5, state_colour(rx_state()), T_BG);
    cv_rect(0, TOP_H - 1, 240, 1, T_LINE);
    cv_blit(0, 0);
}

static const char *const HINT[NPAGES] = {
    "K1 GAIN \xB7 K2 SYNTH \xB7 K3 CUT \xB7 K4 REL",
    "EDIT: RESET COUNTERS \xB7 SELECT: PAGE",
    "PLAY: PING \xB7 HOLD: REPEAT \xB7 EDIT: RESET"};

static int msg_on(void) { return ui.msg[0] && (int32_t)(ui.msg_until - fm1_ms) > 0; }

static uint32_t sig_foot(uint32_t a)
{
    uint32_t h = sig_mix(2166136261u, cfg.page), i;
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
    cv_text_in(0, CAP_IN(S, FOOT_H) + 1, 240, &AF_S, on ? ui.msg : HINT[cfg.page],
               on ? (ui.msg_warn ? T_ACCENT : T_TEXT) : T_DIM, T_BG);
    cv_blit(0, FOOT_Y);
}

/* ------------------------------------------------------------ METERS --- */
static const char *const PK_NAME[NPK] = {"IN L", "IN R", "SYNTH", "OUT L", "OUT R"};

static uint32_t sig_meter(uint32_t k)
{
    return sig_mix(sig_mix(sig_mix(2166136261u, (uint32_t)ui.px[k]), (uint32_t)ui.hold[k]), ui.hot[k]);
}

static void draw_meter(uint32_t k)
{
    cv_begin(240, 22, T_BG);
    cv_text(8, CAP_IN(S, 22), &AF_S, PK_NAME[k], T_MID);
    cv_rect(BAR_X, 7, BAR_W, 8, T_LINE);
    if (ui.px[k])
        cv_rect(BAR_X, 7, ui.px[k], 8, ui.hot[k] ? T_REC : T_THEME);
    if (ui.hold[k] > 1)
        cv_rect(BAR_X + ui.hold[k] - 2, 5, 2, 12, ui.hot[k] ? T_REC : T_TEXT);
    cv_blit(0, 32u + 22u * k);
}

static uint32_t sig_info(uint32_t line)
{
    uint32_t h = sig_mix(2166136261u, line);
    if (line == 0)
        return sig_mix(sig_mix(sig_mix(h, cfg.in_mode), (uint32_t)cfg.in_gain), (uint32_t)cfg.octave);
    if (line == 1)
        return sig_mix(sig_mix(h, (uint32_t)cfg.syn_level), snd.clips);
    return sig_mix(sig_mix(h, cfg.cutoff), cfg.release);
}

/* three lines under the meters, a value on each side: the input (mode, gain) and the octave; the synth level and
 * the clips; the synth's cutoff and release */
static void draw_info(uint32_t line)
{
    char a[32], b[32];
    uint16_t bc = T_TEXT;
    if (line == 0) {
        db_text(cat(cat(cat(a, IM_NAME[cfg.in_mode]), " \xB7 "), "GAIN "), cfg.in_gain);
        num_signed(cat(b, "OCTAVE "), cfg.octave);
    } else if (line == 1) {
        db_text(cat(a, "SYNTH "), cfg.syn_level);
        unum(cat(b, "CLIPS "), snd.clips);
        bc = snd.clips ? T_REC : T_TEXT;
    } else {
        cat(num(cat(a, "CUTOFF "), BV_CUT_HZ[cfg.cutoff]), " HZ");
        cat(num(cat(b, "RELEASE "), BV_REL_MS[cfg.release]), " MS");
    }
    cv_begin(240, 20, T_BG);
    cv_text(8, CAP_IN(S, 20), &AF_S, a, T_TEXT);
    cv_text_r(232, CAP_IN(S, 20), &AF_S, b, bc, T_BG);
    cv_blit(0, 148u + 20u * line);
}

/* ------------------------------------------------------------ LINK --- */
enum { LK_STREAM, LK_RING, LK_UNDER, LK_OVER, LK_PPS, LK_BAD, LK_DRIFT, LK_UP };

static int32_t drift_ppm(int *valid)            /* the host's clock against the FM-1's, from 1 s into the stream */
{
    uint32_t din, del;
    *valid = 0;
    if (!ui.drift_ref || !rx.streaming)
        return 0;
    din = rx.in_frames - ui.drift_in0;
    del = rx.elapsed - ui.drift_el0;
    if (del < 5u * FS)
        return 0;
    *valid = 1;                                  /* (32-bit: the target has no 64-bit divide; |diff| clamped so
                                                  * diff x 10^6 fits, +-2000 frames is far past any real clock) */
    return clampi((int32_t)(din - del), -2000, 2000) * 1000000 / (int32_t)del;
}

static uint32_t sig_link(uint32_t k)
{
    uint32_t h = sig_mix(2166136261u, k);
    int v;
    switch (k) {
    case LK_STREAM: return sig_mix(h, rx_state());
    case LK_RING: return sig_mix(sig_mix(sig_mix(h, rx.fill_now / 4u), rx.fill_min), rx.fill_max);
    case LK_UNDER: return sig_mix(h, rx.underruns);
    case LK_OVER: return sig_mix(h, rx.overruns);
    case LK_PPS: return sig_mix(h, ui.pps);
    case LK_BAD: return sig_mix(h, rx.bad);
    case LK_DRIFT: return sig_mix(sig_mix(h, (uint32_t)drift_ppm(&v)), (uint32_t)v);
    default: return sig_mix(h, rx.streaming ? rx.elapsed / FS : 0xFFFFFFFFu);
    }
}

static void draw_ring(uint32_t y)
{
    char b[32], *p;
    int32_t x0 = 8, w = 224, fx;
    uint32_t f = rx.fill_now;
    p = unum(b, f);
    p = cat(p, " FR \xB7 ");
    p = ms10(p, f);
    cat(p, " MS");
    cv_begin(240, 38, T_BG);
    cv_text(8, CAP_IN(S, 20), &AF_S, "RING", T_MID);
    cv_text_r(232, CAP_IN(S, 20), &AF_S, b, T_TEXT, T_BG);
    cv_rect(x0, 24, w, 8, T_LINE);
    fx = (int32_t)((f > RING_SCALE ? RING_SCALE : f) * (uint32_t)w / RING_SCALE);
    if (fx)
        cv_rect(x0, 24, fx, 8, T_THEME);
    cv_rect(x0 + (int32_t)(RX_TARGET * (uint32_t)w / RING_SCALE), 21, 1, 14, T_TEXT);   /* the target */
    if (rx.fill_max >= rx.fill_min) {            /* min and max since the stream began (or EDIT) */
        uint32_t lo = rx.fill_min > RING_SCALE ? RING_SCALE : rx.fill_min;
        uint32_t hi = rx.fill_max > RING_SCALE ? RING_SCALE : rx.fill_max;
        cv_rect(x0 + (int32_t)(lo * (uint32_t)w / RING_SCALE), 33, 2, 4, T_ACCENT);
        cv_rect(x0 + (int32_t)(hi * (uint32_t)w / RING_SCALE) - 2, 33, 2, 4, T_ACCENT);
    }
    cv_blit(0, y);
}

static void draw_link(uint32_t k)
{
    char b[32], *p;
    int v;
    int32_t ppm;
    static const uint8_t Y[] = {32, 56, 96, 115, 134, 153, 172, 191};
    uint32_t y = Y[k];
    switch (k) {
    case LK_STREAM: row_lv(y, 20, "STREAM", state_text(rx_state()), state_colour(rx_state())); break;
    case LK_RING: draw_ring(y); break;
    case LK_UNDER:
        unum(b, rx.underruns);
        row_lv(y, 19, "UNDERRUNS", b, rx.underruns ? T_REC : T_TEXT);
        break;
    case LK_OVER:
        unum(b, rx.overruns);
        row_lv(y, 19, "OVERRUNS", b, rx.overruns ? T_REC : T_TEXT);
        break;
    case LK_PPS:
        unum(b, ui.pps);
        row_lv(y, 19, "PACKETS / S", b, T_TEXT);
        break;
    case LK_BAD:
        unum(b, rx.bad);
        row_lv(y, 19, "BAD PACKETS", b, rx.bad ? T_REC : T_TEXT);
        break;
    case LK_DRIFT:
        ppm = drift_ppm(&v);
        p = b;
        if (v)
            p = cat(num_signed(p, ppm), " PPM");
        else
            p = cat(p, "--");
        cat(p, " \xB7 FIX: SOON (M3)");
        row_lv(y, 19, "DRIFT", b, T_TEXT);
        break;
    default:
        if (rx.streaming) {
            uint32_t s = rx.elapsed / FS;
            p = num(b, (int32_t)(s / 60u));
            *p++ = ':';
            *p++ = (char)('0' + s % 60u / 10u);
            *p++ = (char)('0' + s % 10u);
            *p = 0;
        } else
            str_cpy(b, "--", sizeof b);
        row_lv(y, 19, "UPTIME", b, T_TEXT);
        break;
    }
}

/* ------------------------------------------------------------ LATENCY --- */
enum { LT_BIG, LT_FRAMES, LT_LABELS, LT_VALUES, LT_COUNT, LT_SHARE, LT_STATUS, LT_HELP };

static uint32_t sig_lat(uint32_t k)
{
    uint32_t h = sig_mix(2166136261u, k);
    switch (k) {
    case LT_BIG:
    case LT_FRAMES: return sig_mix(sig_mix(h, rx.lat_last), rx.lat_count);
    case LT_LABELS:
    case LT_VALUES:
        return sig_mix(sig_mix(sig_mix(sig_mix(h, rx.lat_min), rx.lat_max), rx.lat_count), cfg.lat_count);
    case LT_COUNT: return sig_mix(sig_mix(h, rx.lat_count), rx.timeouts);
    case LT_SHARE: return sig_mix(h, rx.fill_avg_q4 >> 4);
    case LT_STATUS: return sig_mix(sig_mix(h, rx.lat_status), ui.cont);
    default: return h;
    }
}

static void draw_lat(uint32_t k)
{
    char b[40], *p;
    int session = rx.lat_count != 0;
    uint32_t mn = session ? rx.lat_min : cfg.lat_min, mx = session ? rx.lat_max : cfg.lat_max;
    uint32_t mean = session ? rx.lat_sum / rx.lat_count : cfg.lat_mean;
    switch (k) {
    case LT_BIG:
        if (session)
            cat(ms10(b, rx.lat_last), " MS");
        else
            str_cpy(b, "--.- MS", sizeof b);
        cv_begin(240, 36, T_BG);
        cv_text_in(0, CAP_IN(L, 36), 240, &AF_L, b, session ? T_THEME : T_DIM, T_BG);
        cv_blit(0, 32);
        break;
    case LT_FRAMES:
        if (session)
            cat(unum(cat(b, "LAST ROUND TRIP: "), rx.lat_last), " FRAMES");
        else
            str_cpy(b, "LAST ROUND TRIP", sizeof b);
        cv_begin(240, 18, T_BG);
        cv_text_in(0, CAP_IN(S, 18), 240, &AF_S, b, T_MID, T_BG);
        cv_blit(0, 70);
        break;
    case LT_LABELS:
        cv_begin(240, 16, T_BG);
        cv_text_in(0, CAP_IN(S, 16), 80, &AF_S, session || !cfg.lat_count ? "MIN" : "SAVED MIN", T_MID, T_BG);
        cv_text_in(80, CAP_IN(S, 16), 80, &AF_S, "MEAN", T_MID, T_BG);
        cv_text_in(160, CAP_IN(S, 16), 80, &AF_S, "MAX", T_MID, T_BG);
        cv_blit(0, 92);
        break;
    case LT_VALUES:
        cv_begin(240, 22, T_BG);
        if (session || cfg.lat_count) {
            ms10(b, mn);
            cv_text_in(0, CAP_IN(M, 22), 80, &AF_M, b, T_TEXT, T_BG);
            ms10(b, mean);
            cv_text_in(80, CAP_IN(M, 22), 80, &AF_M, b, T_TEXT, T_BG);
            ms10(b, mx);
            cv_text_in(160, CAP_IN(M, 22), 80, &AF_M, b, T_TEXT, T_BG);
        } else
            cv_text_in(0, CAP_IN(M, 22), 240, &AF_M, "--", T_DIM, T_BG);
        cv_blit(0, 108);
        break;
    case LT_COUNT:
        p = unum(cat(b, "PINGS "), rx.lat_count);
        unum(cat(p, " \xB7 TIMEOUTS "), rx.timeouts);
        cv_begin(240, 19, T_BG);
        cv_text_in(0, CAP_IN(S, 19), 240, &AF_S, b, rx.timeouts ? T_ACCENT : T_TEXT, T_BG);
        cv_blit(0, 134);
        break;
    case LT_SHARE:                               /* the FM-1's own part: the ring's mean wait + one output half */
        cat(ms10(cat(b, "FM-1 SHARE ~"), (rx.fill_avg_q4 >> 4) + HALF_FRAMES), " MS");
        cv_begin(240, 19, T_BG);
        cv_text_in(0, CAP_IN(S, 19), 240, &AF_S, b, T_MID, T_BG);
        cv_blit(0, 153);
        break;
    case LT_STATUS:
        p = cat(b, rx.lat_status == LS_WAIT ? "WAITING" : rx.lat_status == LS_OK ? "OK" :
                   rx.lat_status == LS_TIMEOUT ? "TIMEOUT: NO PING BACK" : "PRESS PLAY");
        if (ui.cont)
            cat(p, " \xB7 REPEAT");
        cv_begin(240, 20, T_BG);
        cv_text_in(0, CAP_IN(M, 20), 240, &AF_M, b, rx.lat_status == LS_TIMEOUT ? T_ACCENT : T_TEXT, T_BG);
        cv_blit(0, 172);
        break;
    default:
        cv_begin(240, 20, T_BG);
        cv_text_in(0, CAP_IN(S, 20), 240, &AF_S, "LOOP USB IN TO OUT ON THE HOST", T_DIM, T_BG);
        cv_blit(0, 192);
        break;
    }
}

/* ------------------------------------------------------------ pages --- */
static const row_t ROWS_METERS[] = {
    {0, TOP_H, sig_top, draw_top, 0},
    {32, 22, sig_meter, draw_meter, PK_INL}, {54, 22, sig_meter, draw_meter, PK_INR},
    {76, 22, sig_meter, draw_meter, PK_SYN}, {98, 22, sig_meter, draw_meter, PK_OUTL},
    {120, 22, sig_meter, draw_meter, PK_OUTR},
    {148, 20, sig_info, draw_info, 0}, {168, 20, sig_info, draw_info, 1}, {188, 20, sig_info, draw_info, 2},
    {FOOT_Y, FOOT_H, sig_foot, draw_foot, 0}};
static const row_t ROWS_LINK[] = {
    {0, TOP_H, sig_top, draw_top, 0},
    {32, 20, sig_link, draw_link, LK_STREAM}, {56, 38, sig_link, draw_link, LK_RING},
    {96, 19, sig_link, draw_link, LK_UNDER}, {115, 19, sig_link, draw_link, LK_OVER},
    {134, 19, sig_link, draw_link, LK_PPS}, {153, 19, sig_link, draw_link, LK_BAD},
    {172, 19, sig_link, draw_link, LK_DRIFT}, {191, 19, sig_link, draw_link, LK_UP},
    {FOOT_Y, FOOT_H, sig_foot, draw_foot, 0}};
static const row_t ROWS_LAT[] = {
    {0, TOP_H, sig_top, draw_top, 0},
    {32, 36, sig_lat, draw_lat, LT_BIG}, {70, 18, sig_lat, draw_lat, LT_FRAMES},
    {92, 16, sig_lat, draw_lat, LT_LABELS}, {108, 22, sig_lat, draw_lat, LT_VALUES},
    {134, 19, sig_lat, draw_lat, LT_COUNT}, {153, 19, sig_lat, draw_lat, LT_SHARE},
    {172, 20, sig_lat, draw_lat, LT_STATUS}, {192, 20, sig_lat, draw_lat, LT_HELP},
    {FOOT_Y, FOOT_H, sig_foot, draw_foot, 0}};
static const row_t *const PAGE_ROWS[NPAGES] = {ROWS_METERS, ROWS_LINK, ROWS_LAT};
static const uint8_t PAGE_NROWS[NPAGES] = {sizeof ROWS_METERS / sizeof ROWS_METERS[0],
                                           sizeof ROWS_LINK / sizeof ROWS_LINK[0],
                                           sizeof ROWS_LAT / sizeof ROWS_LAT[0]};

static void ui_draw(void)                        /* the rows that changed; everything after a page change */
{
    const row_t *rows = PAGE_ROWS[cfg.page];
    uint32_t i, n = PAGE_NROWS[cfg.page], s;
    int all = ui.drawn_page != cfg.page;
    if (all) {
        lcd_fill(0, 0, 240, 240, T_BG);
        ui.drawn_page = cfg.page;
    }
    for (i = 0; i < n; i++) {
        s = rows[i].sig(rows[i].arg);
        if (!all && s == ui.sig[i])
            continue;
        ui.sig[i] = s;
        rows[i].draw(rows[i].arg);
    }
}

/* ------------------------------------------------------------ input --- */
static void ui_master(void)                      /* the MASTER pot as the output level, 0 .. 256 (as Percolator) */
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

static void set_page(uint32_t p)
{
    cfg.page = (uint8_t)p;
}

static void ping_now(void)
{
    rx.ping_req = 1;
    set_page(PG_LAT);
}

static void ui_knobs(void)
{
    char b[40];
    int32_t s;
    if ((s = panel_enc(EN_SELECT)) != 0)
        set_page((uint32_t)(((int32_t)cfg.page + s % NPAGES + NPAGES) % NPAGES));
    if ((s = panel_enc(EN_K1)) != 0) {
        cfg.in_gain = (int8_t)clampi(cfg.in_gain + s, DB_OFF, GAIN_MAX);
        db_text(cat(b, "IN GAIN "), cfg.in_gain);
        msg(b, 0);
    }
    if ((s = panel_enc(EN_K2)) != 0) {
        cfg.syn_level = (int8_t)clampi(cfg.syn_level + s, DB_OFF, 0);
        db_text(cat(b, "SYNTH "), cfg.syn_level);
        msg(b, 0);
    }
    if ((s = panel_enc(EN_K3)) != 0) {
        cfg.cutoff = (uint8_t)clampi(cfg.cutoff + s, 0, 127);
        cat(num(cat(b, "CUTOFF "), BV_CUT_HZ[cfg.cutoff]), " HZ");
        msg(b, 0);
    }
    if ((s = panel_enc(EN_K4)) != 0) {
        cfg.release = (uint8_t)clampi(cfg.release + s, 0, 127);
        cat(num(cat(b, "RELEASE "), BV_REL_MS[cfg.release]), " MS");
        msg(b, 0);
    }
    if ((s = panel_enc(EN_ALGO)) != 0) {
        cfg.in_mode = (uint8_t)(((int32_t)cfg.in_mode + s % NIMODES + NIMODES) % NIMODES);
        cat(cat(b, "INPUT "), IM_NAME[cfg.in_mode]);
        msg(b, 0);
    }
    if (panel_enc(EN_PRESET))
        msg("PRESETS: SOON", 1);
}

static void ui_buttons(void)
{
    char b[40];
    uint32_t now = fm1_in.buttons, pressed = now & ~ui.last_buttons, k;
    static const uint8_t SOON[] = {B_FX, B_SCL, B_ENV, B_LFO, B_GLO, B_ARP, B_SEQ, B_REC};
    ui.last_buttons = now;
    if (pressed & panel_mask(B_HOME))
        set_page(PG_METERS);
    if (pressed & panel_mask(B_OCTDN) && cfg.octave > OCT_MIN) {
        cfg.octave--;
        num_signed(cat(b, "OCTAVE "), cfg.octave);
        msg(b, 0);
    }
    if (pressed & panel_mask(B_OCTUP) && cfg.octave < OCT_MAX) {
        cfg.octave++;
        num_signed(cat(b, "OCTAVE "), cfg.octave);
        msg(b, 0);
    }
    if (pressed & panel_mask(B_EDIT)) {
        snd.reset_req = 1;
        ui.drift_ref = 0;
        msg("COUNTERS RESET", 0);
    }
    for (k = 0; k < sizeof SOON; k++)
        if (pressed & panel_mask(SOON[k])) {
            cat(cat(b, B_NAME[SOON[k]]), ": SOON");
            msg(b, 1);
        }
    /* PLAY: a tap sends one ping; held 1 s, repeating pings every 500 ms until PLAY is pressed again */
    if (pressed & panel_mask(B_PLAY)) {
        if (ui.cont) {
            ui.cont = 0;
            msg("REPEAT OFF", 0);
        } else {
            ui.play_down = 1;
            ui.play_long = 0;
            ui.play_t0 = fm1_ms;
        }
    }
    if (ui.play_down && panel_held(B_PLAY) && !ui.play_long && fm1_ms - ui.play_t0 >= HOLD_MS) {
        ui.play_long = 1;
        ui.cont = 1;
        ui.next_ping = fm1_ms;
        msg("REPEAT ON", 0);
    }
    if (ui.play_down && !panel_held(B_PLAY)) {
        if (!ui.play_long) {
            ping_now();
            msg("PING", 0);
        }
        ui.play_down = 0;
    }
    if (ui.cont && (int32_t)(fm1_ms - ui.next_ping) >= 0) {
        ping_now();
        ui.next_ping = fm1_ms + PING_EVERY_MS;
    }
    if (pressed & panel_mask(B_SAVE)) {          /* ~50 ms: the audio fades out and in around the erase */
        if (rx.lat_count) {
            cfg.lat_min = rx.lat_min;
            cfg.lat_max = rx.lat_max;
            cfg.lat_mean = rx.lat_sum / rx.lat_count;
            cfg.lat_count = rx.lat_count;
        }
        ui.saved = data_save() ? -1 : 1;
        msg(ui.saved > 0 ? "SAVED" : "SAVE FAILED", ui.saved < 0);
    }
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

static void ui_stats(void)                       /* packets per second, the drift's reference point */
{
    if (fm1_ms - ui.pps_t >= 1000u) {
        uint32_t p = rx.pkts;
        ui.pps = (p - ui.pkts_prev) * 1000u / (fm1_ms - ui.pps_t);
        ui.pkts_prev = p;
        ui.pps_t = fm1_ms;
    }
    if (!rx.streaming)
        ui.drift_ref = 0;
    else if (!ui.drift_ref && rx.elapsed >= (uint32_t)FS) {
        ui.drift_in0 = rx.in_frames;
        ui.drift_el0 = rx.elapsed;
        ui.drift_ref = 1;
    }
}

static void ui_leds(void)
{
    uint32_t b, k, blink = (fm1_ms / 250u) & 1u;
    for (b = 0; b < NB; b++) {
        int on = panel_held(b);
        if (b == B_PLAY && ui.cont)
            on |= rx.lat_status == LS_WAIT ? (int)blink : 1;
        fm1_led_key(panel.btn[b], on);
    }
    for (k = 0; k < 27u; k++)
        fm1_led_key(14u + k, (int)((snd.lit >> k) & 1u));
}

static void ui_init(void)
{
    palette_set(PAL_ICE);
    ui.drawn_page = 0xFF;
    ui.pps_t = fm1_ms;
    ui.pkts_prev = rx.pkts;
}

static void ui_frame(void)
{
    uint8_t before = cfg.page;
    ui.frames++;
    ui_master();
    ui_knobs();
    ui_buttons();
    ui_meters();
    ui_stats();
    ui_leds();
    if (cfg.page != before)
        ui.saved = 0;
    if (app_redraw) {
        app_redraw = 0;
        ui.drawn_page = 0xFF;
    }
    ui_draw();
}
