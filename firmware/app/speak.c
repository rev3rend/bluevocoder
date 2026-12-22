/* SPDX-License-Identifier: GPL-3.0-only
 * Copyright (C) 2026 R. Luke DuBois */
/* What the screen reader says (main loop, after ui_frame, only while a reader listens: sr.c, the FM-1 Screen Reader
 * https://charlesvestal.github.io/fm1-reader/). Each frame compares what the screen shows with the last frame and
 * says what changed, in full words (fm1-reader's rules: no abbreviations or symbols, the important thing first, short):
 *   a page        its name and its values ("filter page. filter low pass 1.2 kilohertz, key tracking 0 percent, ...")
 *   a message     the footer's line when it changes, said after it settles (a knob turned: "oscillator 2 coarse plus 7
 *                 semitones"; a button: "freeze on, the shape held"); a failure or USB MIDI only as a warning (KEEP)
 *   the stream    the USB audio from the host starting and stopping ("U S B audio streaming", "U S B audio idle")
 *   WHERE         the whole screen: the page, then the status (freeze, hold, arpeggiator, voices, octave, the load)
 *   a preset      (1.6) on the synth pages after the page's name ("factory 3, choir, edited"); loaded: "factory 3 choir"
 *   SAVE screen   (1.6) all of it when it opens, then what changes: the slot, the source, the name, the cursor
 * The words come from the screen's own texts through spk(), which spells out what the small screen abbreviates.
 * Modelled on Solinaesque's and Percolator's speak.c (the same author's FM-1 firmware). */

static const char *const SPK_TOK[][2] = {        /* the screen's tokens and how they are said */
    {"RES", "resonance"},          {"OSC", "oscillator"},         {"ENV", "envelope"},
    {"LFO", "L F O"},              {"ARP", "arpeggiator"},        {"VCA", "V C A"},
    {"LP", "low pass"},            {"HP", "high pass"},           {"HZ", "hertz"},
    {"KHZ", "kilohertz"},          {"MS", "milliseconds"},        {"S", "seconds"},
    {"ST", "semitones"},           {"CT", "cents"},               {"%", "percent"},
    {"BPM", "beats per minute"},   {"USB", "U S B"},              {"MIDI", "MIDI"},
    {"CPU", "C P U"},              {"VOC", "vocoder load"},       {"OCT", "octave"},
    {"UP-DOWN", "up down"},        {"PLAYED", "as played"},       {"OMNI", "omni"},
    {"EXT", "external"},           {"INT", "internal"},           {"PROGRAM", "program"},
    {"1/2", "half notes"},         {"1/4", "quarter notes"},      {"1/8", "eighth notes"},
    {"1/16", "sixteenth notes"},   {"1/32", "thirty second notes"}, {"1/4.", "dotted quarter notes"},
    {"1/8.", "dotted eighth notes"}, {"1/4T", "quarter note triplets"}, {"1/8T", "eighth note triplets"},
    {"1/16T", "sixteenth note triplets"}, {"X", "times"},         {"Q", "Q"},
    {"K1", "knob 1"},              {"K2", "knob 2"},              {"K3", "knob 3"},
    {"K4", "knob 4"},              {"KNOBS", "knobs"},            {"1-4", "1 to 4"},
    {"GLO", "global"},             {"SEQ", "sequence button"},    {"REC", "record button"},
    {"-/+", "minus and plus"},     {"44.1K", "44.1 kilohertz"},
    {"FFT128", "F F T 128"},       {"FFT512", "F F T 512"},       {"PAIA", "P A I A"},
    {"EMS", "E M S"},
    {"RINGSINE", "ring sine"},     {"LPC", "L P C"},              {"PSOLA", "P S O L A"},   /* (1.3) */
    {"P", "periods"},              {"A0", "A 0"},                 {"C8", "C 8"},
};
#define NSPK (sizeof SPK_TOK / sizeof SPK_TOK[0])

static void sp_cat(char *d, unsigned max, const char *s)   /* append within max (with its 0) */
{
    unsigned n = str_len(d);
    while (*s && n + 1u < max)
        d[n++] = *s++;
    d[n] = 0;
}

static void spk_tok(char *d, unsigned max, const char *t)   /* one token of screen text, spoken */
{
    char w[24];
    unsigned i, n = str_len(t);
    if (!n)
        return;
    if (str_len(d) && d[str_len(d) - 1u] != ' ')   /* (one space between words) */
        sp_cat(d, max, " ");
    for (i = 0; i < NSPK; i++)
        if (str_eq(t, SPK_TOK[i][0])) {
            sp_cat(d, max, SPK_TOK[i][1]);
            return;
        }
    if ((t[0] == 'F' || t[0] == 'U') && n >= 2u && n <= 3u && t[1] >= '0' && t[1] <= '9' &&
        (n == 2u || (t[2] >= '0' && t[2] <= '9'))) {   /* F3 U07: a carrier preset */
        const char *num = t + 1;
        while (num[0] == '0' && num[1])
            num++;
        sp_cat(d, max, t[0] == 'F' ? "factory " : "user ");
        sp_cat(d, max, num);
        return;
    }
    if ((t[0] == '+' || t[0] == '-') && n > 1u && t[1] >= '0' && t[1] <= '9') {   /* "+7" "-4": plus, minus */
        sp_cat(d, max, t[0] == '+' ? "plus " : "minus ");
        t++;
    } else if (t[n - 1u] == ':') {               /* "PLAY:" -> "play," */
        str_cpy(w, t, sizeof w);
        w[n - 1u < sizeof w ? n - 1u : sizeof w - 1u] = 0;
        t = w;
        for (i = 0; w[i]; i++)
            if (w[i] >= 'A' && w[i] <= 'Z')
                w[i] = (char)(w[i] - 'A' + 'a');
        sp_cat(d, max, w);
        sp_cat(d, max, ",");
        return;
    }
    for (i = 0; t[i] && i + 1u < sizeof w; i++)  /* the rest as written, in small letters */
        w[i] = t[i] >= 'A' && t[i] <= 'Z' ? (char)(t[i] - 'A' + 'a') : t[i];
    w[i] = 0;
    sp_cat(d, max, w);
}

static void spk(char *d, unsigned max, const char *s)   /* screen text, spoken: by tokens; the middle dot a comma */
{
    char t[24];
    unsigned k = 0;
    for (;; s++) {
        int end = !*s || *s == ' ' || (uint8_t)*s == 0xB7u;
        if (!end && k + 1u < sizeof t) {
            t[k++] = *s;
            continue;
        }
        t[k] = 0;
        spk_tok(d, max, t);
        k = 0;
        if ((uint8_t)*s == 0xB7u)
            sp_cat(d, max, ",");
        if (!*s)
            break;
    }
}

static void spk_page(char *d, unsigned max)      /* "filter page. filter low pass 1.2 kilohertz, key tracking ..." */
{
    char v[32];
    uint32_t k, first = 1;
    spk(d, max, PAGE_NAME[ui.page]);
    sp_cat(d, max, " page.");
    if (syn_page(ui.page)) {                     /* the carrier preset: "factory 3, choir, edited." */
        char l[4];
        uint32_t i = preset_cur();
        preset_label(l, i);
        sp_cat(d, max, " ");
        spk(d, max, i < NPRESETS ? l : "NEW SOUND");
        if (i < NPRESETS) {
            sp_cat(d, max, ",");
            spk(d, max, preset_at(i)->name);
        }
        sp_cat(d, max, preset_edited() ? ", edited." : ".");
    }
    for (k = 0; k < 4u; k++) {
        uint32_t id = page_knob(ui.page, k);
        if (id == NONE)
            continue;
        sp_cat(d, max, first ? " " : ", ");
        first = 0;
        spk(d, max, prm_label(id));
        prm_text(v, id);
        sp_cat(d, max, " ");
        spk(d, max, v);
    }
}

static void spk_status(char *d, unsigned max)    /* "freeze on, hold off, ..., C P U 40 percent" */
{
    char b[16];
    sp_cat(d, max, "algorithm ");
    spk(d, max, ALGO_N[algo_now()]);
    sp_cat(d, max, vc.freeze ? ", freeze on" : ", freeze off");
    sp_cat(d, max, arp.hold ? ", hold on" : ", hold off");
    sp_cat(d, max, arp.on ? ", arpeggiator on" : ", arpeggiator off");
    if (prm[P_INPUT] && algo_now() < AL_RINGSINE)   /* (RINGSINE on: the synth's notes, whatever INPUT says) */
        sp_cat(d, max, ", carrier external");
    else {
        unum(b, syn.sounding);
        sp_cat(d, max, ", ");
        sp_cat(d, max, b);
        sp_cat(d, max, " of 6 voices");
    }
    sp_cat(d, max, ", octave ");
    snum(b, (int32_t)prm[P_OCT] - 3);
    spk_tok(d, max, b);
    {
        uint32_t st = rx_state();
        sp_cat(d, max, st == ST_STREAM || st == ST_SIM ? ", U S B audio streaming" :
                       st == ST_IDLE ? ", U S B audio idle" : ", U S B MIDI only");
    }
    sp_cat(d, max, ", C P U ");
    unum(b, cpu_pct());
    sp_cat(d, max, b);
    sp_cat(d, max, " percent");
}

/* the SAVE screen (1.6) */
static void spk_save_name(char *d, unsigned max)  /* "name strings" or "name empty" */
{
    char n[NAME_EDIT + 1u];
    uint32_t k = NAME_EDIT;
    memcpy(n, ui.nm, NAME_EDIT + 1u);
    while (k && n[k - 1u] == ' ')
        n[--k] = 0;
    sp_cat(d, max, "name ");
    if (k)
        spk(d, max, n);
    else
        sp_cat(d, max, "empty");
}

static void spk_save_src(char *d, unsigned max)   /* "from the current sound" */
{
    char b[32];
    b[0] = 0;
    save_source_text(b);
    sp_cat(d, max, "from ");
    spk(d, max, ui.save_src > NFACT ? "INIT, CLEARING THE SLOT" : b);
}

static void spk_save_slot(char *d, unsigned max)  /* "save to user 5, now holding init" */
{
    char l[4];
    preset_label(l, NFACT + ui.save_slot);
    sp_cat(d, max, "save to ");
    spk(d, max, l);
    sp_cat(d, max, ", now holding");
    spk(d, max, user[ui.save_slot].name);
}

static void spk_save_cursor(char *d, unsigned max)   /* "position 3, letter c" / "position 4, space" */
{
    char b[4], c[2] = {ui.nm[ui.nm_cur], 0};
    unum(b, ui.nm_cur + 1u);
    sp_cat(d, max, "position ");
    sp_cat(d, max, b);
    sp_cat(d, max, c[0] == ' ' ? ", space" : ", ");
    if (c[0] != ' ') {
        if (c[0] >= 'A' && c[0] <= 'Z')
            c[0] = (char)(c[0] - 'A' + 'a');
        sp_cat(d, max, c[0] == '-' ? "dash" : c[0] == '.' ? "dot" : c);
    }
}

static void spk_save(char *d, unsigned max)       /* the whole SAVE screen */
{
    spk_save_slot(d, max);
    sp_cat(d, max, ". ");
    spk_save_src(d, max);
    sp_cat(d, max, ". ");
    spk_save_name(d, max);
    sp_cat(d, max, ". knob 1 moves the cursor, knob 2 changes the letter, knob 3 picks a word, knob 4 clears the "
                   "name, presets picks the slot, algorithm picks what to store. save stores, any other button "
                   "cancels.");
}

static struct {
    uint8_t page, on, state;
    char msg[40];                /* the footer's message last said ("" none) */
    uint8_t saving, slot, src, cur;   /* the SAVE screen as last said */
    char nm[NAME_EDIT + 1u];
} sk = {.page = 0xFF};

static int speak_save(void)                      /* the SAVE screen: 1 while it is up (nothing else said) */
{
    char d[SR_MAX * 3u];
    if (!ui.saving) {
        if (sk.saving) {                         /* closed: its result is the footer's message; the page again */
            sk.saving = 0;
            sk.page = ui.page;
        }
        return 0;
    }
    d[0] = 0;
    if (!sk.saving)
        spk_save(d, sizeof d);
    else if (ui.save_slot != sk.slot)
        spk_save_slot(d, sizeof d);
    else if (ui.save_src != sk.src) {
        spk_save_src(d, sizeof d);
        sp_cat(d, sizeof d, ". ");
        spk_save_name(d, sizeof d);
    } else if (!str_eq(ui.nm, sk.nm) && ui.nm_cur == sk.cur && memcmp(ui.nm, sk.nm, NAME_EDIT) &&
               ui.nm[ui.nm_cur] != sk.nm[ui.nm_cur]) {
        int whole = 0;                           /* one letter changed: it; a word or a clear: the name */
        uint32_t i;
        for (i = 0; i < NAME_EDIT; i++)
            whole |= i != ui.nm_cur && ui.nm[i] != sk.nm[i];
        if (whole)
            spk_save_name(d, sizeof d);
        else
            spk_save_cursor(d, sizeof d);
    } else if (!str_eq(ui.nm, sk.nm))
        spk_save_name(d, sizeof d);
    else if (ui.nm_cur != sk.cur)
        spk_save_cursor(d, sizeof d);
    if (d[0])
        sr_later(d, SR_NOW, sk.saving ? 120u : 200u, fm1_ms);
    sk.saving = 1;
    sk.slot = ui.save_slot;
    sk.src = ui.save_src;
    sk.cur = ui.nm_cur;
    memcpy(sk.nm, ui.nm, sizeof sk.nm);
    return 1;
}

static void speak_frame(void)
{
    char d[SR_MAX * 3u];
    uint32_t st = rx_state();
    sr_tick(fm1_ms);
    if (!sr_on()) {
        sk.on = 0;
        return;
    }
    if (ui.saving && sr_where()) {               /* WHERE on the SAVE screen: all of it */
        d[0] = 0;
        spk_save(d, sizeof d);
        sr_say_long(d, SR_NOW);
        return;
    }
    if (speak_save())
        return;
    if (sr_where() || !sk.on) {                  /* the whole screen: the first HELLO, or the reader asked */
        sk.on = 1;
        d[0] = 0;
        spk_page(d, sizeof d);
        sp_cat(d, sizeof d, ". ");
        spk_status(d, sizeof d);
        sr_say_long(d, SR_NOW);
        sk.page = ui.page;
        sk.state = (uint8_t)st;
        str_cpy(sk.msg, msg_on() ? ui.msg : "", sizeof sk.msg);
        return;
    }
    if (ui.page != sk.page) {                    /* a page: its name and values, after 200 ms on it */
        sk.page = ui.page;
        d[0] = 0;
        spk_page(d, sizeof d);
        sr_later(d, SR_NOW, 200u, fm1_ms);
        str_cpy(sk.msg, msg_on() ? ui.msg : "", sizeof sk.msg);   /* (the page's jump message: said with it) */
        return;
    }
    if (msg_on() && !str_eq(ui.msg, sk.msg)) {   /* a message: a knob or a button; said once it settles */
        str_cpy(sk.msg, ui.msg, sizeof sk.msg);
        d[0] = 0;
        spk(d, sizeof d, ui.msg);
        if (ui.msg_warn && (str_eq(ui.msg, "SAVE FAILED") || ui.msg[0] == 'U'))   /* a failure, USB MIDI only */
            sr_say(d, SR_KEEP);
        else
            sr_later(d, SR_NOW, 120u, fm1_ms);
    } else if (!msg_on())
        sk.msg[0] = 0;
    if (st != sk.state) {                        /* the USB audio from the host */
        sk.state = (uint8_t)st;
        d[0] = 0;
        sp_cat(d, sizeof d, st == ST_STREAM || st == ST_SIM ? "U S B audio streaming" :
                            st == ST_IDLE ? "U S B audio idle" : "U S B MIDI only");
        sr_say(d, 0);
    }
}
