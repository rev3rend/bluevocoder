/* SPDX-License-Identifier: GPL-3.0-only
 * Copyright (C) 2026 R. Luke DuBois */
/* The panel (docs/SPEC.md "v0.3"): pages under a top bar (the name, the page, the stream's dot), above a status row
 * (FREEZE, HOLD, ARP, the voices, the octave), a load row (CPU, VOC, the output's meter) and a footer.
 *   VOCODER  the stream from the host, the voice's meter, the 16 bands' envelopes (held while frozen), RES / GAIN /
 *            NOISE / SPREAD
 *   the rest the four knobs' parameters (params.c PAGE_KNOB): name, value, a bar
 * SELECT turns the pages, HOME back to VOCODER; ENV, FX (REVERB) jump to theirs, LFO to LFO / LFO 2, GLO to MIX /
 * GLOBAL / MIDI, ARP held to ARP; PLAY the transport
 * (and with ARP held, PRESETS sets the tempo). ARP tap: the arp on / off; SEQ: hold; REC: the freeze; OCT- / OCT+;
 * EDIT: the counters; MASTER: the internal output's level. HOME held in the first seconds after power-on: USB MIDI
 * only; later: the carrier preset reverted.
 * Carrier presets (1.6, presets.c): PRESETS browses F1..F16, U01..U32 (loads on turning; the synth pages show the
 * preset under the top bar, "*" when edited); a tap on SAVE opens the SAVE screen (PRESETS the slot, ALGORITHM what to
 * store, KNOB 1..4 the name, SAVE stores, any other button cancels); SAVE held stores every setting (data.c).
 * Lazy drawing, by rows: a row is drawn when its signature changes, every row when the page changes or app_redraw. */
#define PAL_ICE 3u               /* tools/gen_ui_palettes.py PALETTES: GREY GREEN AMBER ICE .. (ids are append-only) */
#define TOP_H 26
#define FOOT_Y 218
#define FOOT_H 22
#define MSG_MS 2000u
#define BAR_X 60
#define BAR_W 168
#define BANDS_Y 66
#define BANDS_H 76
#define BAND_MAX_H 56u           /* the tallest bar (the strip less the labels' line and the floor) */
#define SAFE_WINDOW_MS 3000u     /* HOME held within this long after power-on ... */
#define SAFE_HOLD_MS 500u        /* ... for this long: the plain MIDI device */
#define ARP_HOLD_MS 500u         /* ARP held this long: its page (a shorter press toggles the arp) */
#define ROW_Y 28                 /* the parameter pages' four rows: from here, 37 px each */
#define ROW_H 37
#define SROW_Y 44                /* the synth pages: the preset's name (28 .. 44), then the four rows, 34 px each */
#define SROW_H 34
#define SAVE_HOLD_MS 1000u       /* SAVE held this long: every setting stored (a tap: the preset SAVE screen) */
#define REVERT_MS 700u           /* HOME held this long (after the power-on window): the preset reverted */
#define SAVE_SCREEN 0xFEu        /* ui.drawn_page for the SAVE screen */
#define SRC_INIT (NFACT + 1u)    /* ui.save_src: 0 the current sound, 1..NFACT a factory sound, SRC_INIT INIT (clear) */
static const char NAME_CHARS[] = " ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789-.";
static const char *const NAME_WORDS[] = {"STRINGS", "CHOIR", "PAD", "BRASS", "ROBOT", "BUZZ", "BASS", "LEAD", "PLUCK",
                                         "SWELL", "DRONE", "VOICE", "MY SOUND"};
#define NWORDS (sizeof NAME_WORDS / sizeof NAME_WORDS[0])

typedef struct {
    uint8_t y, h;
    uint32_t (*sig)(uint32_t arg);
    void (*draw)(uint32_t arg);
    uint32_t arg;
} row_t;

static struct {
    uint32_t last_buttons, frames, t0;
    uint8_t page, drawn_page;    /* drawn_page 0xFF: draw everything */
    uint32_t sig[16];
    char msg[40];
    uint32_t msg_until;
    uint8_t msg_warn;
    uint32_t home_t0, arp_t0;
    uint8_t home_down, arp_down, arp_long;
    int8_t saved;
    int32_t px[NPK], hold[NPK];
    uint32_t hold_t[NPK];
    uint8_t hot[NPK];
    uint8_t band_h[VPUB];
    uint32_t overlaps;
    uint32_t drops_base;         /* the producer's dropouts when EDIT was pressed */
    /* carrier presets (1.6) */
    uint8_t saving;              /* the SAVE screen is up */
    uint8_t save_slot;           /* 0..31: U01..U32 */
    uint8_t save_src;            /* what SAVE stores (SRC_INIT) */
    char nm[NAME_EDIT + 1u];     /* the name being edited, space-padded */
    uint8_t nm_cur, nm_word;     /* the cursor; the last word KNOB 3 gave (NWORDS: none yet) */
    uint8_t save_down, save_long, home_long, home_prev;
    uint32_t save_t0;
} ui = {.drawn_page = 0xFF};

static int syn_page(uint32_t p) { return p >= PG_OSC1 && p <= PG_LFO2; }   /* the carrier's pages: the preset shown */

/* ------------------------------------------------------------ helpers --- */
static uint32_t sig_mix(uint32_t h, uint32_t v) { return (h ^ v) * 16777619u; }

static char *unum(char *b, uint32_t u)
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

static char *snum(char *b, int32_t v)
{
    if (v > 0)
        *b++ = '+';
    else if (v < 0)
        *b++ = '-';
    return unum(b, v < 0 ? (uint32_t)-v : (uint32_t)v);
}

static char *cat(char *b, const char *s)
{
    while (*s)
        *b++ = *s++;
    *b = 0;
    return b;
}

static char *cnum(char *b, uint32_t u) { return u > 99999u ? cat(b, "99999+") : unum(b, u); }

static char *fix(char *b, uint32_t v, uint32_t div)   /* v / div, one or two decimals */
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

static void mic_frame(void)                      /* main loop, each frame */
{
    static const char *const MSG[] = {
        [UH_MSG_ON] = "USB MIC: PLUG IN A MIC",    [UH_MSG_OFF] = "USB: COMPUTER",
        [UH_MSG_LOST] = "MIC GONE",                [UH_MSG_NOLINE] = "NO MIC: POWERED ADAPTER?",
        [UH_MSG_NOANSWER] = "MIC NOT ANSWERING",   [UH_MSG_LOW] = "LOW-SPEED USB: NOT SUPPORTED",
        [UH_MSG_HUB] = "A HUB ON A HUB: NOT SUPPORTED", [UH_MSG_NOAUDIO] = "NOT A USB MIC",
        [UH_MSG_FORMAT] = "MIC FORMAT NOT SUPPORTED", [UH_MSG_EMPTY] = "NO MIC ON THE ADAPTER"};
    uint32_t m, rate;
    usbh_want(prm[P_USBM]);
    rate = usbh_state() == UH_ST_STREAM ? MIC_RATE() : FS;
    rx.center = (int32_t)(rate * (uint32_t)STEP_ONE / (uint32_t)FS);   /* (48000 x 65536 fits in 32 bits) */
    m = usbh_msg_take();
    if (m == UH_MSG_MIC) {
        char b[40];
        cat(cat(b, "MIC: "), MIC_NAME()[0] ? MIC_NAME() : "CONNECTED");
        msg(b, 0);
    } else if (m && m < sizeof MSG / sizeof MSG[0] && MSG[m]) {
        msg(MSG[m], m >= UH_MSG_NOLINE);
    }
}

/* a parameter's value as shown (its unit: params.c) */
static void prm_text(char *b, uint32_t id)
{
    uint32_t v = prm[id];
    char *p;
    switch (PRM[id].fmt) {
    case F_ENUM: str_cpy(b, PRM[id].names[v], 24); break;
    case F_SEMI: cat(snum(b, (int32_t)v - 24), " ST"); break;
    case F_CENT: cat(snum(b, (int32_t)v - 50), " CT"); break;
    case F_PCT: cat(unum(b, v), " %"); break;
    case F_BPM: cat(unum(b, v), " BPM"); break;
    case F_OCTN: snum(b, (int32_t)v - 3); break;
    case F_MCH:                                  /* MIDI channel: OMNI, 1..16 */
        if (v)
            unum(b, v);
        else
            str_cpy(b, "OMNI", 24);
        break;
    case F_HZ: {                                 /* the LFO's rate, milli-Hz */
        uint32_t m = lrate_mhz(v);
        p = m < 10000u ? fix(b, m / 10u, 100u) : fix(b, m / 100u, 10u);
        cat(p, " HZ");
        break;
    }
    case F_FILT: {                               /* LP 1.2 KHZ / OFF / HP 320 HZ */
        uint32_t h = filt_hz(v);
        if (v == 50u) {
            str_cpy(b, "OFF", 24);
            break;
        }
        p = cat(b, v < 50u ? "LP " : "HP ");
        p = h < 1000u ? unum(p, h) : fix(p, h / 100u, 10u);
        cat(p, h < 1000u ? " HZ" : " KHZ");
        break;
    }
    case F_MS: {
        uint32_t ms = env_ms(v, id == P_REL);
        p = ms < 1000u ? unum(b, ms) : fix(b, ms / 10u, 100u);
        cat(p, ms < 1000u ? " MS" : " S");
        break;
    }
    case F_SHIFT: {                              /* VOCODER 2: "+3 BANDS", "-12 BINS", "0" */
        int32_t sh = shift_now();
        if (!sh) {
            str_cpy(b, "0", 24);
            break;
        }
        p = snum(b, sh);
        cat(p, algo_fft() ? (sh == 1 || sh == -1 ? " BIN" : " BINS")
                                       : (sh == 1 || sh == -1 ? " BAND" : " BANDS"));
        break;
    }
    case F_INT: unum(b, v); break;               /* LPC ORDER */
    case F_MSI: cat(unum(b, v), " MS"); break;   /* HARMONIZE WINDOW, DELAY */
    case F_GLIDE: cat(unum(b, v * 5u), " MS"); break;   /* LPC GLIDE: 5 ms a step */
    case F_GRAIN: cat(fix(b, 10u + 3u * v / 10u, 10u), " P"); break;   /* PSOLA GRAIN: 1.0 .. 4.0 periods */
    case F_SLEW: {                               /* VOCODER 2: ATTACK 0.5 ms x VSLEW, RELEASE 5 ms x VSLEW */
        uint32_t t10 = VSLEW_T10[v > 100u ? 100u : v];   /* 0.1 ms */
        t10 = id == P_VREL ? t10 : (t10 + 5u) / 10u;
        p = t10 < 100u ? fix(b, t10, 10u) : t10 < 10000u ? unum(b, (t10 + 5u) / 10u) : fix(b, t10 / 100u, 100u);
        cat(p, t10 < 10000u ? " MS" : " S");
        break;
    }
    default: fix(b, v, 100u); break;             /* F_N01: 0.00 .. 1.00 */
    }
}

static int32_t peak_db10(int32_t p)
{
    int32_t n, f, l2;
    if (p <= 0)
        return -999;
    n = 31 - __builtin_clz((uint32_t)p);
    f = (int32_t)(((uint32_t)p << (31 - n)) >> 23) - 256;
    l2 = n * 256 + f + (f * (256 - f) * 87 >> 16);
    return (l2 - 3840) * 15413 >> 16;
}

static int32_t db10_px(int32_t db10, int32_t w)
{
    int32_t px = (db10 + 600) * w / 600;
    return px < 0 ? 0 : px > w ? w : px;
}

static uint16_t state_colour(uint32_t st)
{
    return st == ST_STREAM ? T_THEME : st == ST_SIM ? T_ACCENT : st == ST_IDLE ? T_MID : T_DIM;
}

static const char *state_text(uint32_t st)
{
    if (mic_on()) {                              /* USB: MIC (usbin.c) */
        uint32_t h = usbh_state();
        if (h == UH_ST_FAILED) {                 /* why, as long as it lasts (the footer's message goes) */
            uint32_t w = usbh_why();
            return w == UH_MSG_NOANSWER ? "NOT ANSWERING" : w == UH_MSG_LOW ? "LOW SPEED" : w == UH_MSG_HUB ?
                   "HUB ON A HUB" : w == UH_MSG_NOAUDIO ? "NOT A MIC" : w == UH_MSG_FORMAT ? "WRONG FORMAT" :
                   "NOT USABLE";
        }
        return h == UH_ST_LOOKING ? "NONE" : st != ST_STREAM &&
               st != ST_SIM ? "STARTING" : MIC_RATE() == 48000u ? "48K" : MIC_RATE() == 44100u ? "44.1K" : "OTHER RATE";
    }
    return st == ST_STREAM ? "44.1K" : st == ST_SIM ? "SIMULATED" : st == ST_IDLE ? "IDLE" : "MIDI ONLY";
}

static void lv_overlap(const char *label, const aafont_t *lf, const char *value, const aafont_t *vf)
{
    if (8 + text_w(lf, label) + 8 > 232 - text_w(vf, value))
        ui.overlaps++;
}

/* the dropouts: the ring's (underruns, overruns, bad packets) and, on the unit, packets lost before it (a packet
 * overwritten in EP4 before it was read: usb.c uaco). The producer's counters (the USB side's) are only ever written
 * there: EDIT takes a baseline (drops_base) instead of zeroing them */
static uint32_t drops_prod(void)
{
#if FELUCCA_UAC_OUT
    return rx.overruns + rx.bad + uaco.overruns + uaco.bad;
#else
    return rx.overruns + rx.bad;
#endif
}

static uint32_t drops(void) { return rx.underruns + (drops_prod() - ui.drops_base); }
static uint32_t cpu_pct(void) { return audio_cpu_q8 * 100u / 256u; }   /* the whole audio ISR (audio.c) */
static uint32_t voc_pct(void) { return snd.voc_q8 * 100u / 256u; }     /* the vocoder alone (sound.c) */

/* ------------------------------------------------------------ common rows --- */
static uint32_t sig_top(uint32_t a)
{
    (void)a;
    return sig_mix(sig_mix(2166136261u, rx_state()), ui.page);
}

static void draw_top(uint32_t a)
{
    char b[16], *p;
    (void)a;
    p = unum(cat(cat(b, PAGE_NAME[ui.page]), " "), ui.page + 1u);   /* "OSC 2 3/9" */
    unum(cat(p, "/"), NPAGES);
    cv_begin(240, TOP_H, T_BG);
    cv_text(8, CAP_IN(M, TOP_H - 1), &AF_M, APP_NAME, T_TEXT);
    cv_text_r(214, CAP_IN(S, TOP_H - 1), &AF_S, b, T_MID, T_BG);
    cv_rrect(222, 8, 10, 10, 5, state_colour(rx_state()), T_BG);
    cv_rect(0, TOP_H - 1, 240, 1, T_LINE);
    cv_blit(0, 0);
}

#define HINT_NAV "SELECT: PAGES \xB7 HOME: VOCODER"
#define HINT_SND "PRESETS: SOUNDS \xB7 SAVE: STORE ONE"
static const char *const HINT[NPAGES] = {
    "ALGORITHM \xB7 HOME AGAIN: VOCODER 2", "HOME AGAIN: VOCODER \xB7 REC FREEZE", HINT_SND, HINT_SND, HINT_SND, HINT_SND, "LFO AGAIN: LFO 2 (SYNC)",
    "LFO AGAIN: LFO \xB7 PLAY: TRANSPORT", "ARP TAP: ON / OFF \xB7 ARP + PRESETS: TEMPO", HINT_NAV, "GLO AGAIN: GLOBAL",
    "GLO AGAIN: MIDI \xB7 SAVE HELD: STORE ALL", "PLAY: START / STOP \xB7 GLO AGAIN: MIX"};

static uint32_t sig_foot(uint32_t a)
{
    uint32_t h = sig_mix(sig_mix(2166136261u, rx_midi_only), ui.page), i;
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
               on ? ui.msg : rx_midi_only ? "USB MIDI ONLY UNTIL POWER-OFF" : HINT[ui.page],
               on ? (ui.msg_warn ? T_ACCENT : T_TEXT) : rx_midi_only ? T_ACCENT : T_DIM, T_BG);
    cv_blit(0, FOOT_Y);
}

static uint32_t sig_status(uint32_t a)
{
    (void)a;
    return sig_mix(sig_mix(sig_mix(sig_mix(sig_mix(sig_mix(2166136261u, vc.freeze), arp.hold), arp.on), syn.sounding),
                           prm[P_OCT]), prm[P_INPUT]);
}

static void chip(int32_t x, int32_t w, const char *s, int on)
{
    if (on) {
        cv_rrect(x, 2, w, 15, 4, T_ACCENT, T_BG);
        cv_text_in(x, CAP_IN(S, 19), w, &AF_S, s, T_INK, T_ACCENT);
    } else
        cv_text_in(x, CAP_IN(S, 19), w, &AF_S, s, T_DIM, T_BG);
}

static void draw_status(uint32_t a)              /* FREEZE, HOLD, ARP, the voices, the octave */
{
    char b[16];
    (void)a;
    cv_begin(240, 19, T_BG);
    chip(4, 54, "FREEZE", vc.freeze);
    chip(62, 42, "HOLD", arp.hold);
    chip(108, 36, "ARP", arp.on);
    if (prm[P_INPUT])                            /* EXTERNAL: no synth, the carrier from USB */
        str_cpy(b, "EXT", sizeof b);
    else
        cat(unum(cat(b, "V "), syn.sounding), "/6");
    cv_text_in(146, CAP_IN(S, 19), 44, &AF_S, b, syn.sounding ? T_TEXT : T_DIM, T_BG);
    snum(cat(b, "OCT "), (int32_t)prm[P_OCT] - 3);
    cv_text_in(190, CAP_IN(S, 19), 46, &AF_S, b, T_TEXT, T_BG);
    cv_blit(0, 180);
}

static void load_preset_text(char *b)           /* the load row's preset: "F3 CHOIR *" */
{
    char l[4];
    uint32_t i = preset_cur();
    preset_label(l, i);
    b = cat(cat(cat(b, l), " "), i < NPRESETS ? preset_at(i)->name : "SOUND");
    if (preset_edited())
        cat(b, " *");
}

static uint32_t sig_load(uint32_t a)
{
    char b[24];
    uint32_t h, i;
    (void)a;
    h = sig_mix(sig_mix(sig_mix(sig_mix(2166136261u, cpu_pct()), voc_pct()), (uint32_t)ui.px[PK_OUT]),
                (uint32_t)ui.hold[PK_OUT] << 8 | ui.hot[PK_OUT]);
    b[0] = 0;
    load_preset_text(b);
    for (i = 0; b[i]; i++)
        h = sig_mix(h, (uint8_t)b[i]);
    return h;
}

/* CPU / VOC (the audio ISR, the vocoder's share), the carrier preset in the middle (1.6; the author: "CPU/VOC 19%/13%
 * to save a little space and the PRESET name is in the center of that row, with the output meter shortened"), the
 * output's meter */
static void draw_load(uint32_t a)
{
    char b[24];
    int32_t x0 = 192, w = 40, px, hd, l, r, tw;
    (void)a;
    cv_begin(240, 17, T_BG);
    cat(unum(cat(unum(cat(b, "CPU/VOC "), cpu_pct()), "%/"), voc_pct()), "%");
    cv_text(8, CAP_IN(S, 17), &AF_S, b, cpu_pct() > 80u || voc_pct() > 80u ? T_REC : T_MID);
    l = 8 + text_w(&AF_S, b) + 8;                /* the preset: centred between the loads and the meter */
    r = x0 - 8;
    b[0] = 0;
    load_preset_text(b);
    tw = text_w(&AF_S, b);
    tw = tw > r - l ? r - l : tw;
    cv_free_text(l + (r - l - tw) / 2, CAP_IN(S, 17), &AF_S, b, T_THEME, T_BG, r - l);
    px = ui.px[PK_OUT] * w / BAR_W;
    hd = ui.hold[PK_OUT] * w / BAR_W;
    cv_rect(x0, 5, w, 7, T_LINE);
    if (px)
        cv_rect(x0, 5, px, 7, ui.hot[PK_OUT] ? T_REC : T_THEME);
    if (hd > 1)
        cv_rect(x0 + hd - 2, 3, 2, 11, ui.hot[PK_OUT] ? T_REC : T_TEXT);
    cv_blit(0, 199);
}

/* ------------------------------------------------------------ VOCODER page rows --- */
static uint32_t sig_host(uint32_t a)
{
    (void)a;
    return sig_mix(sig_mix(sig_mix(sig_mix(2166136261u, rx_state()), drops()),
                           usbh_why() << 24 | usbh_state() << 20 | MIC_RATE()), prm[P_ALGO]);
}

/* VOCODER's top row: the algorithm on the left; the port on the right, its label beside its state ("HOST 44.1K",
 * "MIC NONE"), or the dropouts in red ("DROPS 12") */
static void draw_host(uint32_t a)
{
    char b[40], *p;
    uint32_t st = rx_state(), d = drops();
    int32_t lw;
    (void)a;
    p = cat(b, mic_on() ? "MIC" : "HOST");
    p = cat(p, " ");
    if (d)
        cnum(cat(b, "DROPS "), d);
    else
        cat(p, state_text(st));
    lv_overlap(ALGO_N[algo_now()], &AF_S, b, &AF_S);
    cv_begin(240, 19, T_BG);
    cv_text(8, CAP_IN(S, 19), &AF_S, ALGO_N[algo_now()], T_THEME);
    lw = d ? 0 : text_w(&AF_S, mic_on() ? "MIC " : "HOST ");   /* the label dim, its state in its colour */
    cv_text_r(232, CAP_IN(S, 19), &AF_S, b + (d ? 0 : (mic_on() ? 4 : 5)), d ? T_REC : state_colour(st), T_BG);
    if (lw)
        cv_text(232 - text_w(&AF_S, b + (mic_on() ? 4 : 5)) - lw, CAP_IN(S, 19), &AF_S, mic_on() ? "MIC" : "HOST",
                T_MID);
    cv_blit(0, 28);
}

static uint32_t sig_voice(uint32_t a)
{
    (void)a;
    return sig_mix(sig_mix(sig_mix(2166136261u, (uint32_t)ui.px[PK_MOD]), (uint32_t)ui.hold[PK_MOD]), ui.hot[PK_MOD]);
}

static void draw_voice(uint32_t a)
{
    (void)a;
    int32_t x = 84, w = 228 - x, px = ui.px[PK_MOD] * w / BAR_W, hd = ui.hold[PK_MOD] * w / BAR_W;
    cv_begin(240, 17, T_BG);
    cv_text(8, CAP_IN(S, 17), &AF_S, "PROGRAM", T_MID);   /* (VOICE before 1.6: the modulator, as MIX calls it) */
    cv_rect(x, 5, w, 7, T_LINE);                  /* (past the longer label: the meter scaled to fit) */
    if (px)
        cv_rect(x, 5, px, 7, ui.hot[PK_MOD] ? T_REC : T_THEME);
    if (hd > 1)
        cv_rect(x + hd - 2, 3, 2, 11, ui.hot[PK_MOD] ? T_REC : T_TEXT);
    cv_blit(0, 47);
}

static uint32_t sig_bands(uint32_t a)
{
    uint32_t h = sig_mix(sig_mix(sig_mix(2166136261u, vc.freeze), prm[P_ALGO]), vc.pub_n), k;
    (void)a;
    for (k = 0; k < VPUB; k++)
        h = sig_mix(h, ui.band_h[k]);
    return h;
}

static void draw_bands(uint32_t a)
{
    uint32_t k;
    uint16_t c = vc.freeze ? T_ACCENT : T_THEME;
    int32_t ly = BANDS_H - (int32_t)AF_S.h, floor = ly - 1;
    (void)a;
    static const char *const LO[14] = {"100", "200", "220", "200", "140", "50", "345", "86", "A0", "A0", "A0", "",
                                       "A0", "A0"};
    static const char *const HI[14] = {"4.5K", "6K", "8.6K", "4.9K", "5.4K", "13.5K", "22K", "20.7K", "C8", "C8",
                                       "C8", "", "C8", "C8"};   /* the edges' Hz; the newer ones: the notes, A0 .. C8
                                                                 * (resyn.c vc_pub_keys; LPC: its coefficients) */
    uint32_t n = vc.pub_n ? vc.pub_n : 1u, al = algo_now();
    int32_t span = n > 56u ? 240 : 224;          /* the FFTs' bins: the whole width (FFT512: a pixel a bin) */
    int32_t pitch = span / (int32_t)n, x0 = (240 - span) / 2 + (span - pitch * (int32_t)n) / 2;
    int32_t w = n > 56u ? (pitch > 1 ? pitch - 1 : 1) : (pitch - 3 > 20 ? 20 : pitch - 3);
    cv_begin(240, BANDS_H, T_BG);
    for (k = 0; k < (vc.pub_n ? n : 0u); k++) {   /* the algorithm's bands, or the FFTs' bins */
        int32_t x = x0 + (int32_t)k * pitch + (pitch - w) / 2, h = ui.band_h[k];
        cv_rect(x, floor, w, 1, T_LINE);
        if (h)
            cv_rect(x, floor - h, w, h, c);
    }
    cv_text(8, ly, &AF_S, LO[al], T_DIM);
    cv_text_r(232, ly, &AF_S, HI[al], T_DIM, T_BG);
    if (vc.freeze)
        cv_text_in(0, ly, 240, &AF_S, "FROZEN", T_ACCENT, T_BG);
    cv_blit(0, BANDS_Y);
}

static uint32_t sig_vparams(uint32_t a)
{
    (void)a;
    return sig_mix(sig_mix(sig_mix(sig_mix(sig_mix(sig_mix(sig_mix(2166136261u, prm[P_RES]), prm[P_GAIN]), prm[P_NOISE]),
                                           prm[P_SHIFT]), prm[P_ALGO]),
                           prm[P_LORD] | prm[P_LUNV] << 8 | prm[P_LGLIDE] << 16),
                   prm[P_HGRID] | prm[P_HGRAIN] << 8 | prm[P_ZWIN] << 16 | ((uint32_t)prm[P_ZDELAY] << 24 ^ prm[P_ZFB]));
}

static void draw_vparams(uint32_t a)             /* RES, GAIN, NOISE, SPREAD: KNOB 1..4 */
{
    char b[12];
    uint32_t k;
    (void)a;
    cv_begin(240, 34, T_BG);
    for (k = 0; k < 4u; k++) {
        uint32_t id = page_knob(PG_VOC, k);
        if (id == NONE)                          /* (PSOLA's KNOB 4) */
            continue;
        cv_text_in((int32_t)k * 60, 0, 60, &AF_S, prm_label(id), T_MID, T_BG);
        if (id == P_SHIFT)                       /* (the column's width: "+3", "50", "2.0": the footer has the unit) */
            snum(b, shift_now());
        else if (id == P_LGLIDE)
            unum(b, prm[id] * 5u);
        else if (id == P_ZWIN || id == P_ZDELAY)
            unum(b, prm[id]);
        else if (id == P_HGRAIN)
            fix(b, 10u + 3u * prm[id] / 10u, 10u);
        else
            prm_text(b, id);
        cv_text_in((int32_t)k * 60, 15, 60, &AF_M, b, T_THEME, T_BG);
    }
    cv_blit(0, 144);
}

/* ------------------------------------------------------------ parameter page rows --- */
static uint32_t sig_prow(uint32_t k)
{
    uint32_t id = page_knob(ui.page, k);
    return sig_mix(sig_mix(sig_mix(2166136261u, ui.page), k), id == NONE ? 0xFFFFu : prm[id]);
}

static void draw_prow(uint32_t k)                /* a knob's parameter: name, value, a bar */
{
    uint32_t id = page_knob(ui.page, k);
    int32_t rh = syn_page(ui.page) ? SROW_H : ROW_H, ry = syn_page(ui.page) ? SROW_Y + (int32_t)k * SROW_H :
                                                                              ROW_Y + (int32_t)k * ROW_H;
    char b[24];
    cv_begin(240, (uint32_t)rh, T_BG);
    if (id != NONE) {
        int32_t span = PRM[id].max - PRM[id].min, w = span ? (int32_t)(prm[id] - PRM[id].min) * 224 / span : 0;
        prm_text(b, id);
        lv_overlap(prm_label(id), &AF_S, b, &AF_M);
        cv_text(8, 2, &AF_S, prm_label(id), T_MID);
        cv_text_r(232, 0, &AF_M, b, T_THEME, T_BG);
        cv_rect(8, 24, 224, 6, T_LINE);
        if (id == P_CUT) {                       /* centre-off (LP left, HP right): a bar from the middle, a tick there */
            int32_t c = 8 + 112, x = 8 + w;
            if (x != c)
                cv_rect(x < c ? x : c, 24, x < c ? c - x : x - c, 6, T_THEME);
            cv_rect(c - 1, 21, 2, 12, T_TEXT);
        } else if (w)
            cv_rect(8, 24, w, 6, T_THEME);
    }
    cv_blit(0, ry);
}

/* the synth pages: the carrier preset under the top bar ("F3  CHOIR *": "*" edited since it was loaded) */
static void pname_text(char *b)
{
    char l[4];
    uint32_t i = preset_cur();
    preset_label(l, i);
    b = cat(cat(cat(b, l), "  "), i < NPRESETS ? preset_at(i)->name : "SOUND");   /* (cat: writes at b, returns the end) */
    if (preset_edited())
        cat(b, " *");
}

static uint32_t sig_pname(uint32_t a)
{
    char b[24];
    uint32_t h = 2166136261u, i;
    (void)a;
    b[0] = 0;
    pname_text(b);
    for (i = 0; b[i]; i++)
        h = sig_mix(h, (uint8_t)b[i]);
    return h;
}

static void draw_pname(uint32_t a)
{
    char b[24];
    (void)a;
    b[0] = 0;
    pname_text(b);
    cv_begin(240, SROW_Y - ROW_Y, T_BG);
    cv_text_in(0, CAP_IN(S, SROW_Y - ROW_Y), 240, &AF_S, b, T_THEME, T_BG);
    cv_blit(0, ROW_Y);
}

/* ------------------------------------------------------------ the SAVE screen (carrier presets) --- */
static const preset_t *save_source(void)          /* what SAVE would store */
{
    static preset_t now;
    if (!ui.save_src) {
        preset_take(&now);
        return &now;
    }
    return ui.save_src <= NFACT ? &FACTORY[ui.save_src - 1u] : &INIT_SOUND;
}

static void save_source_text(char *b)
{
    char l[4];
    if (!ui.save_src)
        cat(b, "THE CURRENT SOUND");
    else if (ui.save_src > NFACT)
        cat(b, "INIT (CLEAR THE SLOT)");
    else {
        preset_label(l, ui.save_src - 1u);
        cat(cat(cat(b, l), " "), FACTORY[ui.save_src - 1u].name);
    }
}

static uint32_t sig_save(void)
{
    uint32_t h = sig_mix(sig_mix(sig_mix(sig_mix(2166136261u, ui.save_slot), ui.save_src), ui.nm_cur),
                         (uint32_t)msg_on() << 1 | ui.msg_warn), i;
    for (i = 0; ui.nm[i]; i++)
        h = sig_mix(h, (uint8_t)ui.nm[i]);
    for (i = 0; user[ui.save_slot].name[i]; i++)
        h = sig_mix(h, (uint8_t)user[ui.save_slot].name[i]);
    if (msg_on())
        for (i = 0; ui.msg[i]; i++)
            h = sig_mix(h, (uint8_t)ui.msg[i]);
    return h;
}

static void draw_save(void)
{
    char b[40], l[4];
    uint32_t i;
    cv_begin(240, 124, T_BG);
    cv_text_in(0, 6, 240, &AF_S, "SAVE THE CARRIER PRESET TO", T_MID, T_BG);
    preset_label(l, NFACT + ui.save_slot);
    cv_text_in(0, 24, 240, &AF_M, l, T_ACCENT, T_BG);
    b[0] = 0;
    cat(cat(b, "NOW: "), user[ui.save_slot].name);
    cv_text_in(0, 48, 240, &AF_S, b, T_MID, T_BG);
    b[0] = 0;
    save_source_text(cat(b, "FROM: "));
    cv_text_in(0, 66, 240, &AF_S, b, T_TEXT, T_BG);
    for (i = 0; i < NAME_EDIT; i++) {            /* the name, a cell a character, the cursor under one */
        char c[2] = {ui.nm[i], 0};
        int32_t x = 40 + (int32_t)i * 16;        /* 10 cells of 16 px: room for a W */
        if (c[0] != ' ')
            cv_text_in(x, 90, 16, &AF_M, c, T_TEXT, T_BG);
        cv_rect(x + 2, 113, 12, i == ui.nm_cur ? 3 : 1, i == ui.nm_cur ? T_ACCENT : T_LINE);
    }
    cv_blit(0, 0);
    cv_begin(240, 116, T_BG);
    cv_text_in(0, 6, 240, &AF_S, "K1 CURSOR   K2 LETTER   K3 WORD", T_MID, T_BG);
    cv_text_in(0, 24, 240, &AF_S, "K4 CLEAR   PRESETS: THE SLOT", T_MID, T_BG);
    cv_text_in(0, 42, 240, &AF_S, "ALGORITHM: WHAT TO STORE", T_MID, T_BG);
    cv_text_in(0, 64, 240, &AF_S, "SAVE: STORE \xB7 OTHER BUTTONS: CANCEL", T_TEXT, T_BG);
    cv_rect(0, 93, 240, 1, T_LINE);
    if (msg_on())
        cv_text_in(0, 94 + CAP_IN(S, FOOT_H), 240, &AF_S, ui.msg, ui.msg_warn ? T_ACCENT : T_TEXT, T_BG);
    cv_blit(0, 124);
}

static const row_t ROWS_VOC[] = {
    {0, TOP_H, sig_top, draw_top, 0},          {28, 19, sig_host, draw_host, 0},
    {47, 17, sig_voice, draw_voice, 0},        {BANDS_Y, BANDS_H, sig_bands, draw_bands, 0},
    {144, 34, sig_vparams, draw_vparams, 0},   {180, 19, sig_status, draw_status, 0},
    {199, 17, sig_load, draw_load, 0},         {FOOT_Y, FOOT_H, sig_foot, draw_foot, 0}};
static const row_t ROWS_PRM[] = {
    {0, TOP_H, sig_top, draw_top, 0},
    {ROW_Y, ROW_H, sig_prow, draw_prow, 0},    {ROW_Y + ROW_H, ROW_H, sig_prow, draw_prow, 1},
    {ROW_Y + 2 * ROW_H, ROW_H, sig_prow, draw_prow, 2}, {ROW_Y + 3 * ROW_H, ROW_H, sig_prow, draw_prow, 3},
    {180, 19, sig_status, draw_status, 0},     {199, 17, sig_load, draw_load, 0},
    {FOOT_Y, FOOT_H, sig_foot, draw_foot, 0}};

static const row_t ROWS_SYN[] = {             /* the synth pages: the preset's name, rows 3 px shorter */
    {0, TOP_H, sig_top, draw_top, 0},          {ROW_Y, SROW_Y - ROW_Y, sig_pname, draw_pname, 0},
    {SROW_Y, SROW_H, sig_prow, draw_prow, 0},  {SROW_Y + SROW_H, SROW_H, sig_prow, draw_prow, 1},
    {SROW_Y + 2 * SROW_H, SROW_H, sig_prow, draw_prow, 2}, {SROW_Y + 3 * SROW_H, SROW_H, sig_prow, draw_prow, 3},
    {180, 19, sig_status, draw_status, 0},     {199, 17, sig_load, draw_load, 0},
    {FOOT_Y, FOOT_H, sig_foot, draw_foot, 0}};

static void ui_draw(void)
{
    const row_t *rows = ui.page == PG_VOC ? ROWS_VOC : syn_page(ui.page) ? ROWS_SYN : ROWS_PRM;
    uint32_t i, n = ui.page == PG_VOC ? sizeof ROWS_VOC / sizeof ROWS_VOC[0] :
                    syn_page(ui.page) ? sizeof ROWS_SYN / sizeof ROWS_SYN[0] : sizeof ROWS_PRM / sizeof ROWS_PRM[0], s;
    int all;
    if (ui.saving) {                             /* the SAVE screen: the whole of it */
        s = sig_save();
        if (ui.drawn_page != SAVE_SCREEN)
            lcd_fill(0, 0, 240, 240, T_BG);
        if (ui.drawn_page != SAVE_SCREEN || s != ui.sig[0])
            draw_save();
        ui.drawn_page = SAVE_SCREEN;
        ui.sig[0] = s;
        return;
    }
    all = ui.drawn_page != ui.page;
    if (all) {
        lcd_fill(0, 0, 240, 240, T_BG);
        ui.drawn_page = ui.page;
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
static void ui_master(void)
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

static void usb_audio_off(void)
{
    rx_midi_only = 1;
#if FELUCCA_UAC_OUT
    usb_uac_switch(0);
#endif
    msg("USB: MIDI ONLY (AUDIO OFF)", 1);
}

static void set_page(uint32_t p) { ui.page = (uint8_t)(p % NPAGES); }

static void prm_turn(uint32_t id, int32_t s)     /* a knob turned on a parameter: its range, the message */
{
    char b[40], *p;
    int32_t v = (int32_t)prm[id] + s;
    if (id == P_SHIFT)                           /* (from the shift in force: this algorithm's reach) */
        v = 128 + shift_now() + s, v = v < 128 - SHIFT_LIM[algo_now()] ? 128 - SHIFT_LIM[algo_now()] :
                                         v > 128 + SHIFT_LIM[algo_now()] ? 128 + SHIFT_LIM[algo_now()] : v;
    v = v < PRM[id].min ? PRM[id].min : v > PRM[id].max ? PRM[id].max : v;
    if ((uint8_t)v == prm[id])
        return;
    prm[id] = (uint8_t)v;
    ui.saved = 0;
    if (PRM_CC[id])                              /* out as its CC (MIDI OUT on: seq_out; MIDItoSpeech speaks it) */
        ccq_push(PRM_CC[id], prm_to_cc(id));
    int named = ui.page != PG_VOC && ui.page != PG_GLO && id != P_CUT && id != P_ALGO;   /* "OSC 2 COARSE +7 ST"; "RES 0.25";
                                                                          * "FILTER LP 592 HZ" (not FILTER FILTER) */
    p = named ? cat(cat(b, PAGE_NAME[ui.page]), " ") : b;
    p = cat(cat(p, prm_label(id)), " ");
    prm_text(p, id);
    while (*p)
        p++;
    if (id == P_RES && algo_fft())  /* the FFTs: SMOOTH, its width (vocoder.c: 1500 Hz x res^3) */
        cat(unum(cat(p, " \xB7 "), 1500u * prm[id] * prm[id] * prm[id] / 1000000u), " HZ");
    else if (id == P_RES)                        /* its Q too: 3 .. 32.5 .. 50 (every bank's; vocoder.c) */
        fix(cat(p, " \xB7 Q "), prm[id] <= 50u ? 30u + (59u * prm[id] + 5u) / 10u : 150u + (35u * prm[id] + 5u) / 10u,
            10u);
    else if (id == P_GAIN)
        fix(cat(p, " \xB7 X"), 10u + (49u * prm[id] + 5u) / 10u, 10u);
    else if (id == P_SPREAD && (prm[id] == 0u || prm[id] == 100u))
        cat(p, prm[id] ? " \xB7 ODD L, EVEN R" : " \xB7 MONO");
    msg(b, 0);
}

/* ---- carrier presets (presets.c) ---- */
static void preset_load(uint32_t index, int send)   /* PRESETS, Program Change in (send 0: not echoed) */
{
    char b[24], l[4];
    preset_apply(preset_at(index), index);
    ui.saved = 0;
    if (send)                                    /* out as a Program Change (MIDI OUT on) */
        ccq_push(CCQ_PC | index, 0);
    preset_label(l, index);
    cat(cat(cat(b, l), " "), preset_at(index)->name);
    msg(b, 0);
}

static void preset_browse(int32_t s)             /* PRESETS: F1..F16, U01..U32, no wrap; from NEW: F1 or U32 */
{
    int32_t i = (int32_t)preset_cur();
    i = i >= (int32_t)NPRESETS ? (s > 0 ? s - 1 : (int32_t)NPRESETS + s) : i + s;
    i = i < 0 ? 0 : i >= (int32_t)NPRESETS ? (int32_t)NPRESETS - 1 : i;
    if ((uint32_t)i != preset_cur() || preset_edited())
        preset_load((uint32_t)i, 1);
}

static void preset_revert(void)                  /* HOME held: the preset as stored, again */
{
    char b[24], l[4];
    uint32_t i = preset_cur();
    if (i >= NPRESETS) {
        msg("NEW SOUND: NOTHING TO REVERT", 0);
        return;
    }
    preset_apply(preset_at(i), i);
    preset_label(l, i);
    cat(cat(cat(cat(b, "REVERTED: "), l), " "), preset_at(i)->name);
    msg(b, 0);
}

static void name_set(const char *src)            /* the editor's name from a preset's, space-padded */
{
    uint32_t i, end = 0;
    for (i = 0; i < NAME_EDIT; i++) {
        if (!end && !src[i])                     /* (never read past the terminator) */
            end = 1;
        ui.nm[i] = end ? ' ' : src[i];
    }
    ui.nm[NAME_EDIT] = 0;
}

static void save_open(void)
{
    uint32_t i = preset_cur();
    ui.saving = 1;
    ui.msg_until = fm1_ms;                       /* (the last knob's message: gone) */
    ui.save_slot = (uint8_t)(i >= NFACT && i < NPRESETS ? i - NFACT : 0u);   /* (from a user slot: that one) */
    ui.save_src = 0;
    ui.nm_cur = 0;
    ui.nm_word = NWORDS;
    name_set(i < NPRESETS ? preset_at(i)->name : "");
}

static void save_store(void)
{
    preset_t p = *save_source();
    int32_t k = NAME_EDIT, r;
    char b[32], l[4];
    while (k > 0 && ui.nm[k - 1] == ' ')         /* the name, trimmed (all spaces: NO NAME) */
        k--;
    memset(p.name, 0, sizeof p.name);
    memcpy(p.name, ui.nm, (uint32_t)k);
    if (!k)
        str_cpy(p.name, "NO NAME", NAME_LEN);
    user[ui.save_slot] = p;
    r = presets_save();                          /* (~50 ms: the audio fades out and in around the erase) */
    preset_label(l, NFACT + ui.save_slot);
    if (!ui.save_src) {                          /* the current sound: it now comes from that slot */
        prm[P_PRESET] = (uint8_t)preset_code(NFACT + ui.save_slot);
        cat(cat(cat(cat(b, "SAVED "), l), " "), p.name);
    } else if (ui.save_src > NFACT)              /* INIT into the slot; the sound playing stays */
        cat(cat(b, l), " CLEARED");
    else
        cat(cat(cat(b, l), " = "), p.name);
    ui.saving = 0;
    msg(r ? "SAVE FAILED" : b, r != 0);
}

static void save_knobs(void)                     /* the SAVE screen's knobs */
{
    int32_t s, k;
    if ((s = panel_enc(EN_PRESET)) != 0) {
        k = ui.save_slot + s;
        ui.save_slot = (uint8_t)(k < 0 ? 0 : k >= (int32_t)NUSER ? NUSER - 1 : k);
    }
    if ((s = panel_enc(EN_ALGO)) != 0) {
        k = ui.save_src + s;
        ui.save_src = (uint8_t)(k < 0 ? 0 : k > (int32_t)SRC_INIT ? SRC_INIT : k);
        name_set(save_source()->name[0] ? save_source()->name : "");
        if (!ui.save_src)                        /* (the current sound: its preset's name) */
            name_set(preset_cur() < NPRESETS ? preset_at(preset_cur())->name : "");
        ui.nm_cur = 0;
    }
    if ((s = panel_enc(EN_K1)) != 0) {
        k = ui.nm_cur + s;
        ui.nm_cur = (uint8_t)(k < 0 ? 0 : k >= (int32_t)NAME_EDIT ? NAME_EDIT - 1 : k);
    }
    if ((s = panel_enc(EN_K2)) != 0) {
        const int32_t n = (int32_t)sizeof NAME_CHARS - 1;
        int32_t at = 0;
        while (at < n && NAME_CHARS[at] != ui.nm[ui.nm_cur])
            at++;
        at = ((at == n ? 0 : at) + s) % n;
        ui.nm[ui.nm_cur] = NAME_CHARS[at < 0 ? at + n : at];
    }
    if ((s = panel_enc(EN_K3)) != 0) {
        if (ui.nm_word >= NWORDS)                /* the first turn: the first word (backwards: the last) */
            k = s > 0 ? s - 1 : (int32_t)NWORDS + s;
        else
            k = (int32_t)ui.nm_word + s;
        k %= (int32_t)NWORDS;
        k = k < 0 ? k + (int32_t)NWORDS : k;
        ui.nm_word = (uint8_t)k;
        name_set(NAME_WORDS[k]);
        ui.nm_cur = 0;
    }
    if (panel_enc(EN_K4)) {
        name_set("");
        ui.nm_cur = 0;
    }
    panel_enc(EN_SELECT);                        /* (not used here: dropped) */
}

static void ui_knobs(void)
{
    static const uint8_t KNOB_ROLE[4] = {EN_K1, EN_K2, EN_K3, EN_K4};
    int32_t s;
    uint32_t k;
    if (ui.saving) {
        save_knobs();
        return;
    }
    if ((s = panel_enc(EN_SELECT)) != 0)
        set_page((uint32_t)(((int32_t)ui.page + s % (int32_t)NPAGES + (int32_t)NPAGES) % (int32_t)NPAGES));
    for (k = 0; k < 4u; k++) {
        s = panel_enc(KNOB_ROLE[k]);
        if (s && page_knob(ui.page, k) != NONE)
            prm_turn(page_knob(ui.page, k), s);
    }
    if ((s = panel_enc(EN_PRESET)) != 0 && ui.arp_down) {   /* ARP held + PRESETS: the tempo */
        char b[24];
        int32_t v = (int32_t)prm[P_TEMPO] + s;
        prm[P_TEMPO] = (uint8_t)(v < 40 ? 40 : v > 240 ? 240 : v);
        ccq_push(PRM_CC[P_TEMPO], prm_to_cc(P_TEMPO));
        ui.arp_long = 1;                         /* (this hold was for the tempo: no toggle on release) */
        cat(unum(cat(b, "TEMPO "), prm[P_TEMPO]), " BPM");
        msg(b, 0);
    } else if (s)                                /* PRESETS: the carrier presets */
        preset_browse(s);
    if ((s = panel_enc(EN_ALGO)) != 0)           /* ALGORITHM: the vocoder's (VOCODER's top row shows it) */
        prm_turn(P_ALGO, s);
}

static void ui_buttons(void)
{
    char b[24];
    uint32_t now = fm1_in.buttons, pressed = now & ~ui.last_buttons;
    ui.last_buttons = now;
    if (ui.saving) {                             /* the SAVE screen: SAVE stores, any other button cancels */
        if (pressed & panel_mask(B_SAVE))
            save_store();
        else if (pressed) {
            ui.saving = 0;
            msg("SAVE CANCELLED", 0);
        }
        return;
    }
    if (pressed & panel_mask(B_REC)) {
        vc.freeze = !vc.freeze;
        ccq_push(CC_FREEZE, vc.freeze ? 127u : 0u);
        msg(vc.freeze ? "FREEZE ON: THE SHAPE HELD" : "FREEZE OFF", 0);
    }
    if (pressed & panel_mask(B_SEQ)) {
        arp.hold = !arp.hold;
        ccq_push(CC_HOLD, arp.hold ? 127u : 0u);
        msg(arp.hold ? "HOLD ON" : "HOLD OFF", 0);
    }
    if (pressed & panel_mask(B_ARP)) {           /* a tap toggles the arp; held 0.5 s: its page */
        ui.arp_down = 1;
        ui.arp_long = 0;
        ui.arp_t0 = fm1_ms;
    }
    if (ui.arp_down && panel_held(B_ARP) && !ui.arp_long && fm1_ms - ui.arp_t0 >= ARP_HOLD_MS) {
        ui.arp_long = 1;
        set_page(PG_ARP);
    }
    if (ui.arp_down && !panel_held(B_ARP)) {
        if (!ui.arp_long) {
            arp.on = !arp.on;
            ccq_push(CC_ARP, arp.on ? 127u : 0u);
            msg(arp.on ? "ARP ON" : "ARP OFF", 0);
        }
        ui.arp_down = 0;
    }
    if (pressed & panel_mask(B_ENV))
        set_page(PG_ENV);
    if (pressed & panel_mask(B_LFO))             /* LFO, LFO 2 on a second press */
        set_page(ui.page == PG_LFO ? PG_LFO2 : PG_LFO);
    if (pressed & panel_mask(B_PLAY)) {          /* the transport (seq.c seq_clock) */
        arp.play_req = 1;
        msg(arp.ext_pub ? (arp.halt_pub ? "CLOCK EXT: CONTINUE" : "CLOCK EXT: STOP") :
            arp.run_pub ? "STOP" : (prm[P_CLKOUT] ? "PLAY: MIDI CLOCK OUT" : "PLAY"), 0);
    }
    if (pressed & panel_mask(B_FX))
        set_page(PG_REV);
    if (pressed & panel_mask(B_GLO))             /* MIX, then GLOBAL, then MIDI */
        set_page(ui.page == PG_MIX ? PG_GLO : ui.page == PG_GLO ? PG_MIDI : PG_MIX);
    if (pressed & panel_mask(B_OCTDN) && prm[P_OCT] > 0u) {
        prm[P_OCT]--;
        snum(cat(b, "OCTAVE "), (int32_t)prm[P_OCT] - 3);
        msg(b, 0);
    }
    if (pressed & panel_mask(B_OCTUP) && prm[P_OCT] < 6u) {
        prm[P_OCT]++;
        snum(cat(b, "OCTAVE "), (int32_t)prm[P_OCT] - 3);
        msg(b, 0);
    }
    if (pressed & panel_mask(B_EDIT)) {
        rx.reset_req = 1;
#if FELUCCA_UAC
        uac.underruns = uac.overruns = uac.missed = 0;
#endif
        ui.drops_base = drops_prod();
        msg("COUNTERS RESET", 0);
    }
    if (pressed & panel_mask(B_SAVE)) {          /* a tap: the preset SAVE screen; held: every setting */
        ui.save_down = 1;
        ui.save_long = 0;
        ui.save_t0 = fm1_ms;
    }
    if (ui.save_down && panel_held(B_SAVE) && !ui.save_long && fm1_ms - ui.save_t0 >= SAVE_HOLD_MS) {
        ui.save_long = 1;                        /* ~50 ms: the audio fades out and in around the erase */
        ui.saved = data_save() ? -1 : 1;
        msg(ui.saved > 0 ? "SAVED: EVERY SETTING" : "SAVE FAILED", ui.saved < 0);
    }
    if (ui.save_down && !panel_held(B_SAVE)) {
        if (!ui.save_long)
            save_open();
        ui.save_down = 0;
    }
    if (pressed & panel_mask(B_HOME)) {          /* VOCODER; on it, VOCODER 2 (the slew); on that, VOCODER */
        ui.home_t0 = fm1_ms;
        ui.home_down = 1;
        ui.home_long = 0;
        ui.home_prev = ui.page;
        set_page(ui.page == PG_VOC ? PG_VOC2 : PG_VOC);
    }
    if (!panel_held(B_HOME))
        ui.home_down = 0;
    if (ui.home_down && !rx_midi_only && ui.home_t0 - ui.t0 < SAFE_WINDOW_MS && fm1_ms - ui.home_t0 >= SAFE_HOLD_MS)
        usb_audio_off();
    else if (ui.home_down && !ui.home_long && ui.home_t0 - ui.t0 >= SAFE_WINDOW_MS && fm1_ms - ui.home_t0 >= REVERT_MS) {
        ui.home_long = 1;                        /* held: the preset reverted, the page as it was before the press */
        set_page(ui.home_prev);
        preset_revert();
    }
}

static void ui_meters(void)
{
    uint32_t k;
    for (k = 0; k < NPK; k++) {
        int32_t p = snd.pk_pub[k], px = db10_px(peak_db10(p), BAR_W);
        ui.px[k] = px;
        ui.hot[k] = p >= 29204;
        if (px >= ui.hold[k]) {
            ui.hold[k] = px;
            ui.hold_t[k] = fm1_ms;
        } else if (fm1_ms - ui.hold_t[k] > 1000u)
            ui.hold[k] = ui.hold[k] > 3 ? ui.hold[k] - 3 : 0;
    }
    snd.pk_req = 1;
    for (k = 0; k < VPUB; k++)
        ui.band_h[k] = (uint8_t)(k < vc.pub_n ? vc.pub_env[k] * BAND_MAX_H / 255u & ~3u : 0u);
}

static void ui_leds(void)                        /* held buttons; REC frozen, SEQ hold, ARP on, PLAY running (blinking:
                                                  * following MIDI clock); the keys that sound */
{
    uint32_t b, k, blink = (fm1_ms / 250u) & 1u;
    for (b = 0; b < NB; b++)
        fm1_led_key(panel.btn[b], panel_held(b) || (b == B_REC && vc.freeze) || (b == B_SEQ && arp.hold) ||
                                      (b == B_ARP && arp.on) ||
                                      (b == B_PLAY && (arp.run_pub || (arp.ext_pub && !arp.halt_pub && blink))));
    for (k = 0; k < 27u; k++)
        fm1_led_key(14u + k, (int)((syn.lit >> k) & 1u));
}

static void ui_init(void)
{
    palette_set(PAL_ICE);
    ui.drawn_page = 0xFF;
    ui.page = PG_VOC;
    ui.t0 = fm1_ms;
}

static void ui_frame(void)
{
    ui.frames++;
    ui_master();
    ui_knobs();
    if (prm[P_USBM] && prm[P_SCROUT]) {          /* SCREEN OUT only with USB COMPUTER: MIC turns it off (the port is
                                                  * the microphone's host then, no computer to send it to) */
        prm[P_SCROUT] = 0;
        msg("SCREEN OUT: USB COMPUTER ONLY", 0);
    }
    so_set_on(prm[P_SCROUT]);                    /* GLOBAL's SCREEN OUT: the screen on USB channels 3-4 */
    ui_buttons();
    if (syn.pc_req) {                            /* a Program Change in: 0..47 a carrier preset (not echoed) */
        uint32_t pc = syn.pc_req - 1u;
        syn.pc_req = 0;
        if (pc < NPRESETS && !ui.saving)
            preset_load(pc, 0);
    }
    mic_frame();                                 /* (after the knobs: USB's news follows the knob's own message) */
    ui_meters();
    ui_leds();
    if (app_redraw) {
        app_redraw = 0;
        ui.drawn_page = 0xFF;
    }
    ui_draw();
}
