/* SPDX-License-Identifier: GPL-3.0-only
 * Copyright (C) 2026 R. Luke DuBois */
/* Carrier presets (docs/SPEC.md "Carrier presets", 1.6; the author: "presets just for the carrier synth (the vocoder
 * algorithms and settings are independent) ... similar in scope to solinaesque"). A preset is the synth's sound: the
 * 20 parameters of OSC 1, OSC 2, FILTER, ENV, LFO and LFO 2 (CAR[]) and a name. Nothing else: the vocoder, MIX, the
 * reverb, the arpeggiator, GLOBAL and MIDI stay as they are when a preset loads. 16 factory sounds (F1..F16, here) and
 * 32 user slots (U01..U32, the store's slot 1); PRESETS browses them (ui.c), Program Change 0..47 picks them, a tap on
 * SAVE stores one (ui.c's SAVE screen), SAVE held stores every setting (data.c, slot 0) with prm[P_PRESET], the code
 * of the preset the sound came from. Modelled on Solinaesque's data.c (the same author's FM-1 firmware). */
#define NCAR 20u                 /* a preset's parameters (CAR) */
#define NCAR_STORED 24u          /* room in a stored preset for parameters added later */
#define NAME_LEN 12u             /* a name, 0-terminated (10 characters edited and shown) */
#define NAME_EDIT 10u
#define NFACT 16u
#define NUSER 32u
#define NPRESETS (NFACT + NUSER) /* PRESETS browses F1..F16, then U01..U32 (Program Change 0..47) */
#define PRESET_NEW NPRESETS      /* a sound from no preset (prm[P_PRESET] PCODE_NEW) */
#define PCODE_USER 64u           /* prm[P_PRESET]: factory f: f; user u: 64 + u (stable if the factory count changes) */
#define PCODE_NEW 255u
#define REC_PRESETS 1u           /* the store's slot for the user presets (slot 0: the settings, data.c) */
#define PRESETS_VER 1u

static const uint8_t CAR[NCAR] = {P_W1,  P_S1,  P_MIX, P_W2,  P_S2,  P_COARSE, P_FINE, P_CUT,    P_KEYT, P_FENV,
                                  P_FLFO, P_ATK, P_DEC, P_SUS, P_REL, P_LRATE,  P_LSHAPE, P_VIB, P_VCA,  P_LSYNC};

typedef struct {
    char name[NAME_LEN];
    uint8_t p[NCAR_STORED];      /* CAR order; the tail beyond NCAR is 0 */
} preset_t;

/* the factory sounds, in CAR order:
 *   OSC 1 WAVE SHAPE MIX | OSC 2 WAVE SHAPE COARSE FINE | FILTER KEY-TRACK ENV LFO | ATTACK DECAY SUSTAIN RELEASE |
 *   LFO RATE SHAPE VIBRATO VCA SYNC
 * Indexes, not units (synth.c): WAVE 0 the saw side, 100 the pulse (SHAPE its width: 50 square, 12 narrow); COARSE 24
 * unison, 12 an octave down, 31 a fifth up, 36 an octave up; FINE 50 in tune, 56 +6 cents; FILTER 50 off, below a
 * low-pass (40 ~7.3 kHz, 30 ~3 kHz, 18 ~1 kHz, 12 ~620 Hz), above a high-pass (72 ~230 Hz); ATTACK and DECAY 1 ms x
 * 2^(12.3 v / 100) (45 ~46 ms, 66 ~270 ms, 85 ~1.4 s), RELEASE to 8 s (50 ~90 ms, 72 ~650 ms, 84 ~1.9 s); LFO RATE
 * 0.05 Hz x 2^(8.6 v / 100) (50 1 Hz, 76 ~4.8 Hz); SHAPE 0 sine, 3 triangle; VIBRATO 100 +-1 semitone; SYNC 6 1/8.
 * Bright and sustained for vocoding first; designed from the engine, to be tuned by ear on the unit. */
static const preset_t FACTORY[NFACT] = {
    /* F1 the power-on sound: two saws, 6 cents apart, the filter off */
    {"CLASSIC", {0, 0, 50, 0, 0, 24, 56, 50, 0, 0, 0, 0, 50, 100, 25, 50, 0, 0, 0, 0}},
    /* F2 saws 12 cents apart, a ~270 ms bow, a little 5 Hz vibrato, a long release */
    {"STRINGS", {0, 0, 50, 0, 0, 24, 62, 38, 0, 0, 0, 66, 50, 100, 72, 76, 0, 8, 0, 0}},
    /* F3 a saw and a 30 % pulse, softened to ~3 kHz, a slow swell, vibrato and a touch of VCA */
    {"CHOIR", {0, 0, 45, 100, 30, 24, 54, 30, 30, 0, 0, 72, 50, 100, 76, 78, 0, 12, 6, 0}},
    /* F4 squares an octave apart, instant on and off: the robot voice */
    {"ROBOT", {100, 50, 40, 100, 50, 12, 50, 50, 0, 0, 0, 0, 50, 100, 20, 50, 0, 0, 0, 0}},
    /* F5 the filter envelope bites and falls back to ~1 kHz, tracking the keys */
    {"BRASS", {0, 0, 50, 0, 0, 24, 55, 18, 50, 45, 0, 45, 66, 70, 50, 74, 0, 4, 0, 0}},
    /* F6 pulses at 35 % and 65 %, detuned, a soft attack */
    {"PULSE PAD", {100, 35, 50, 100, 65, 24, 58, 40, 0, 0, 0, 60, 50, 100, 70, 70, 0, 5, 0, 0}},
    /* F7 a saw and a saw an octave up */
    {"OCTAVES", {0, 0, 50, 0, 0, 36, 52, 42, 0, 0, 0, 10, 50, 100, 40, 50, 0, 0, 0, 0}},
    /* F8 a saw and a saw a fifth up: every note a power chord */
    {"FIFTHS", {0, 0, 50, 0, 0, 31, 50, 50, 0, 0, 0, 5, 50, 100, 35, 50, 0, 0, 0, 0}},
    /* F9 saws under a ~700 Hz low-pass that follows the keys fully */
    {"DARK", {0, 0, 50, 0, 0, 24, 57, 14, 100, 0, 0, 55, 50, 100, 66, 50, 0, 0, 0, 0}},
    /* F10 narrow pulses (12 %, 10 %), every harmonic: the most intelligible */
    {"BUZZ", {100, 12, 50, 100, 10, 24, 53, 50, 0, 0, 0, 0, 50, 100, 25, 50, 0, 0, 0, 0}},
    /* F11 a saw over a square an octave down, ~1.7 kHz, a short punch */
    {"SUB BASS", {0, 0, 55, 100, 50, 12, 50, 24, 50, 0, 0, 0, 60, 80, 30, 50, 0, 0, 0, 0}},
    /* F12 the LFO (a 3.7 Hz triangle) on the VCA */
    {"TREMOLO", {0, 0, 50, 0, 0, 24, 56, 50, 0, 0, 0, 0, 50, 100, 30, 72, 3, 0, 70, 0}},
    /* F13 the LFO on the filter, synced to eighth notes */
    {"WOBBLE", {0, 0, 50, 0, 0, 24, 55, 22, 30, 0, 50, 0, 50, 100, 30, 50, 3, 0, 0, 6}},
    /* F14 a 1.4 s attack opening the filter with it, a 2 s release */
    {"SWELL", {0, 0, 50, 0, 0, 24, 58, 14, 40, 40, 0, 85, 85, 100, 84, 50, 0, 0, 0, 0}},
    /* F15 a saw and a 25 % pulse through a ~230 Hz high-pass: thin, a telephone */
    {"THIN", {0, 0, 50, 100, 25, 24, 54, 72, 0, 0, 0, 0, 50, 100, 30, 50, 0, 0, 0, 0}},
    /* F16 no sustain: the filter envelope plucks (for the arpeggiator) */
    {"PLUCK", {0, 0, 50, 0, 0, 24, 54, 12, 50, 60, 0, 0, 62, 0, 58, 50, 0, 0, 0, 0}},
};

/* INIT (an empty user slot; ALGORITHM's INIT on the SAVE screen clears one): one saw, the filter off, no LFO */
static const preset_t INIT_SOUND = {"INIT", {0, 0, 0, 0, 0, 24, 50, 50, 0, 0, 0, 0, 50, 100, 25, 50, 0, 0, 0, 0}};

static preset_t user[NUSER];     /* the user slots as they are in the store */

typedef struct {                 /* the store's slot 1 */
    uint8_t ver;                 /* PRESETS_VER */
    uint8_t npar;                /* the parameters each preset holds (NCAR when saved): a later firmware with more
                                  * gives the ones an older record lacks their INIT values */
    uint8_t pad[2];
    preset_t u[NUSER];
} prec_t;

static void preset_check(preset_t *p, uint32_t npar)   /* never trust what was stored: ranges, the name's characters */
{
    uint32_t i, end = 0;
    for (i = 0; i < NCAR_STORED; i++) {
        if (i >= NCAR) {
            p->p[i] = 0;
            continue;
        }
        if (i >= npar)                           /* (a parameter added after this record was written) */
            p->p[i] = INIT_SOUND.p[i];
        if (p->p[i] < PRM[CAR[i]].min || p->p[i] > PRM[CAR[i]].max)
            p->p[i] = (uint8_t)PRM[CAR[i]].def;
    }
    for (i = 0; i < NAME_LEN && !end; i++) {
        if (!p->name[i])
            end = 1;
        else if (p->name[i] < 32 || p->name[i] > 126)
            p->name[i] = '?';
    }
    p->name[NAME_LEN - 1u] = 0;
    if (!p->name[0])
        str_cpy(p->name, "INIT", NAME_LEN);
}

static void presets_load(void)                   /* app_init: the user slots (empty, damaged or none: INIT) */
{
    static prec_t r;                             /* (1.2 KB: off the stack) */
    int32_t got;
    uint32_t i, n;
    memset(&r, 0, sizeof r);
    got = store_load(REC_PRESETS, APP_ID, &r, sizeof r);
    n = got >= 4 && r.ver == PRESETS_VER && r.npar ? (uint32_t)(got - 4) / sizeof(preset_t) : 0u;
    for (i = 0; i < NUSER; i++) {
        if (i < n) {
            user[i] = r.u[i];
            preset_check(&user[i], r.npar);
        } else
            user[i] = INIT_SOUND;
    }
}

static int presets_save(void)                    /* 0: stored and read back */
{
    static prec_t r;
    memset(&r, 0, sizeof r);
    r.ver = PRESETS_VER;
    r.npar = NCAR;
    memcpy(r.u, user, sizeof r.u);
    return store_save(REC_PRESETS, APP_ID, &r, sizeof r);
}

static uint32_t preset_code(uint32_t index)
{
    return index < NFACT ? index : index < NPRESETS ? PCODE_USER + index - NFACT : PCODE_NEW;
}

static uint32_t preset_of_code(uint32_t code)    /* anything else: NEW */
{
    return code < NFACT ? code : code >= PCODE_USER && code < PCODE_USER + NUSER ? NFACT + code - PCODE_USER : PRESET_NEW;
}

static uint32_t preset_cur(void) { return preset_of_code(prm[P_PRESET]); }   /* the preset the sound came from */

static const preset_t *preset_at(uint32_t index)
{
    return index < NFACT ? &FACTORY[index] : index < NPRESETS ? &user[index - NFACT] : &INIT_SOUND;
}

static void preset_label(char *b, uint32_t index)   /* "F1", "F16", "U07", "NEW" */
{
    uint32_t n = index < NFACT ? index + 1u : index - NFACT + 1u;
    if (index >= NPRESETS) {
        str_cpy(b, "NEW", 4);
        return;
    }
    b[0] = index < NFACT ? 'F' : 'U';
    if (index < NFACT && n < 10u)
        b[1] = (char)('0' + n), b[2] = 0;
    else
        b[1] = (char)('0' + n / 10u), b[2] = (char)('0' + n % 10u), b[3] = 0;
}

static int preset_edited(void)                   /* the sound differs from the preset it came from (the "*") */
{
    const preset_t *p;
    uint32_t i;
    if (preset_cur() >= NPRESETS)
        return 0;
    p = preset_at(preset_cur());
    for (i = 0; i < NCAR; i++)
        if (prm[CAR[i]] != p->p[i])
            return 1;
    return 0;
}

static void preset_apply(const preset_t *p, uint32_t index)   /* main loop: the sound into prm[] (the ISR reads bytes) */
{
    uint32_t i;
    for (i = 0; i < NCAR; i++)
        prm[CAR[i]] = p->p[i];
    prm[P_PRESET] = (uint8_t)preset_code(index);
}

static void preset_take(preset_t *p)             /* the sound playing, as a preset (its name: the caller's) */
{
    uint32_t i;
    memset(p, 0, sizeof *p);
    for (i = 0; i < NCAR; i++)
        p->p[i] = prm[CAR[i]];
}
