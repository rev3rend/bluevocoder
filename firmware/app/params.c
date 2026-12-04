/* SPDX-License-Identifier: GPL-3.0-only
 * Copyright (C) 2026 R. Luke DuBois */
/* Every setting (docs/SPEC.md "v0.3"): one byte each in prm[], its range, its default, the page and knob it sits on
 * and how the screen shows it. The main loop writes prm[] (the knobs, a loaded record); the audio ISR reads it (a byte
 * is never torn) and maps it onto the DSP's units in float there (the main loop computes no floats). SAVE stores
 * prm[] whole (data.c). The ids are stored: append only. */
enum {
    P_RES, P_GAIN, P_NOISE, P_SPREAD,            /* the vocoder */
    P_W1, P_S1, P_MIX,                           /* oscillator 1, the mix */
    P_W2, P_S2, P_COARSE, P_FINE,                /* oscillator 2 */
    P_CUT, P_KEYT, P_FENV, P_FLFO,               /* the filter */
    P_ATK, P_DEC, P_SUS, P_REL,                  /* the ADSR */
    P_LRATE, P_LSHAPE, P_VIB, P_VCA,             /* the LFO */
    P_ARPMODE, P_ARPRATE, P_ARPOCT, P_ARPGATE,   /* the arpeggiator */
    P_RVMIX, P_RVSIZE, P_RVDAMP,                 /* the reverb */
    P_OUT,                                       /* the output routing */
    P_TEMPO,                                     /* the arp's internal tempo, BPM */
    P_OCT,                                       /* the keys' octave, 0..6 = -3..+3 */
    P_LSYN, P_LVOC, P_LMOD,                      /* the mix: CARRIER (the dry synth), VOCODER, PROGRAM (the dry modulator) */
    P_INPUT,                                     /* the carrier: INTERNAL (the synth) / EXTERNAL (USB channel 2) */
    P_LSYNC,                                     /* the LFO: FREE (RATE in Hz) or a tempo division */
    P_MCHAN, P_CLKSRC, P_CLKOUT, P_MIDIOUT,       /* MIDI: the channel (0 OMNI), the clock's source, clock out, MIDI out */
    P_USBM,                                      /* the USB port: COMPUTER (the device) / MIC (the host of a USB microphone;
                                                  * never kept: data.c loads COMPUTER, so every boot can be updated) */
    NPRM
};
enum { F_N01, F_ENUM, F_SEMI, F_CENT, F_HZ, F_MS, F_PCT, F_OCTN, F_BPM, F_SIGNED, F_FILT, F_MCH };   /* how a value is shown */
enum { PG_VOC, PG_OSC1, PG_OSC2, PG_FILT, PG_ENV, PG_LFO, PG_LFO2, PG_ARP, PG_REV, PG_MIX, PG_GLO, PG_MIDI, NPAGES };

static volatile uint8_t prm[NPRM];

typedef struct {
    const char *name;
    uint8_t min, max, def, fmt;
    const char *const *names;    /* F_ENUM: the value's names */
} prm_t;

static const char *const LSHAPE_N[6] = {"SINE", "SAW UP", "SAW DOWN", "TRIANGLE", "SQUARE", "RANDOM"};
static const char *const ARPM_N[5] = {"UP", "DOWN", "UP-DOWN", "RANDOM", "PLAYED"};
static const char *const ARPR_N[6] = {"1/4", "1/8", "1/8T", "1/16", "1/16T", "1/32"};
static const char *const OUT_N[3] = {"INTERNAL", "USB", "BOTH"};
static const char *const IN_N[2] = {"INTERNAL", "EXTERNAL"};
static const char *const USBM_N[2] = {"COMPUTER", "MIC"};
/* LFO SYNC: FREE, then a cycle of so many quarter notes (LSYNC_Q4 x 1/12: exact in twelfths) */
static const char *const LSYNC_N[13] = {"FREE", "4 BARS", "2 BARS", "1 BAR", "1/2", "1/4", "1/8", "1/16", "1/4.",
                                        "1/8.", "1/4T", "1/8T", "1/16T"};
static const uint16_t LSYNC_Q12[13] = {0, 192, 96, 48, 24, 12, 6, 3, 18, 9, 8, 4, 2};   /* twelfths of a quarter */
static const char *const CLKSRC_N[3] = {"INTERNAL", "EXTERNAL", "AUTO"};
static const char *const ONOFF_N[2] = {"OFF", "ON"};
static const char *const ARPO_N[4] = {"1", "2", "3", "4"};

static const prm_t PRM[NPRM] = {
    [P_RES] = {"RES", 0, 100, 50, F_N01, 0},     [P_GAIN] = {"GAIN", 0, 100, 50, F_N01, 0},
    [P_NOISE] = {"NOISE", 0, 100, 20, F_N01, 0}, [P_SPREAD] = {"SPREAD", 0, 100, 50, F_N01, 0},
    [P_W1] = {"WAVE", 0, 100, 0, F_N01, 0},      [P_S1] = {"SHAPE", 0, 100, 0, F_N01, 0},
    [P_MIX] = {"MIX", 0, 100, 50, F_N01, 0},
    [P_W2] = {"WAVE", 0, 100, 0, F_N01, 0},      [P_S2] = {"SHAPE", 0, 100, 0, F_N01, 0},
    [P_COARSE] = {"COARSE", 0, 48, 24, F_SEMI, 0},   [P_FINE] = {"FINE", 0, 100, 56, F_CENT, 0},
    [P_CUT] = {"FILTER", 0, 100, 50, F_FILT, 0}, [P_KEYT] = {"KEY TRACK", 0, 100, 0, F_PCT, 0},
    [P_FENV] = {"ENV", 0, 100, 0, F_N01, 0},     [P_FLFO] = {"LFO", 0, 100, 0, F_N01, 0},
    [P_ATK] = {"ATTACK", 0, 100, 0, F_MS, 0},    [P_DEC] = {"DECAY", 0, 100, 50, F_MS, 0},
    [P_SUS] = {"SUSTAIN", 0, 100, 100, F_N01, 0},   [P_REL] = {"RELEASE", 0, 100, 25, F_MS, 0},
    [P_LRATE] = {"RATE", 0, 100, 50, F_HZ, 0},   [P_LSHAPE] = {"SHAPE", 0, 5, 0, F_ENUM, LSHAPE_N},
    [P_VIB] = {"VIBRATO", 0, 100, 0, F_N01, 0},  [P_VCA] = {"VCA", 0, 100, 0, F_N01, 0},
    [P_ARPMODE] = {"MODE", 0, 4, 0, F_ENUM, ARPM_N},   [P_ARPRATE] = {"RATE", 0, 5, 3, F_ENUM, ARPR_N},
    [P_ARPOCT] = {"OCTAVES", 0, 3, 0, F_ENUM, ARPO_N}, [P_ARPGATE] = {"GATE", 10, 100, 50, F_PCT, 0},
    [P_RVMIX] = {"MIX", 0, 100, 20, F_N01, 0},   [P_RVSIZE] = {"SIZE", 0, 100, 40, F_N01, 0},
    [P_RVDAMP] = {"DAMP", 0, 100, 50, F_N01, 0},
    [P_OUT] = {"OUTPUT", 0, 2, 2, F_ENUM, OUT_N},
    [P_TEMPO] = {"TEMPO", 40, 240, 120, F_BPM, 0},
    [P_OCT] = {"OCTAVE", 0, 6, 3, F_OCTN, 0},
    [P_LSYN] = {"CARRIER", 0, 100, 0, F_PCT, 0}, [P_LVOC] = {"VOCODER", 0, 100, 100, F_PCT, 0},
    [P_LMOD] = {"PROGRAM", 0, 100, 0, F_PCT, 0},
    [P_INPUT] = {"INPUT", 0, 1, 0, F_ENUM, IN_N},
    [P_LSYNC] = {"SYNC", 0, 12, 0, F_ENUM, LSYNC_N},
    [P_MCHAN] = {"CHANNEL", 0, 16, 0, F_MCH, 0},
    [P_CLKSRC] = {"CLOCK", 0, 2, 2, F_ENUM, CLKSRC_N},
    [P_CLKOUT] = {"CLOCK OUT", 0, 1, 1, F_ENUM, ONOFF_N},
    [P_MIDIOUT] = {"MIDI OUT", 0, 1, 1, F_ENUM, ONOFF_N},
    [P_USBM] = {"USB", 0, 1, 0, F_ENUM, USBM_N},
};

/* MIDI CC for each parameter (0: none), in and out: 0..127 onto the parameter's range (prm_from_cc / prm_to_cc).
 * Solinaesque's numbers where the meaning is the same (resonance 71, cutoff 74, the ADSR 73 75 70 72, LFO rate 76,
 * vibrato 77, the arp 102..105, tempo 106, reverb 91). The switches: CC_FREEZE, CC_ARP, CC_HOLD (>= 64 on). USB has
 * none: a CC that turns the port into a microphone's host would cut off the MIDI that sent it */
static const uint8_t PRM_CC[NPRM] = {
    [P_RES] = 71, [P_GAIN] = 26, [P_NOISE] = 27, [P_SPREAD] = 28,
    [P_W1] = 12, [P_S1] = 13, [P_MIX] = 14, [P_W2] = 15, [P_S2] = 16, [P_COARSE] = 17, [P_FINE] = 18,
    [P_CUT] = 74, [P_KEYT] = 19, [P_FENV] = 20, [P_FLFO] = 21,
    [P_ATK] = 73, [P_DEC] = 75, [P_SUS] = 70, [P_REL] = 72,
    [P_LRATE] = 76, [P_LSHAPE] = 22, [P_VIB] = 77, [P_VCA] = 78, [P_LSYNC] = 79,
    [P_ARPMODE] = 102, [P_ARPRATE] = 103, [P_ARPOCT] = 104, [P_ARPGATE] = 105, [P_TEMPO] = 106,
    [P_RVMIX] = 91, [P_RVSIZE] = 116, [P_RVDAMP] = 117,
    [P_LSYN] = 85, [P_LVOC] = 86, [P_LMOD] = 87,
};
#define CC_FREEZE 80
#define CC_ARP 107
#define CC_HOLD 108

static uint32_t prm_from_cc(uint32_t id, uint32_t v)   /* 0..127 -> the parameter's range (rounded) */
{
    uint32_t span = (uint32_t)(PRM[id].max - PRM[id].min);
    return PRM[id].min + (v * span + 63u) / 127u;
}

static uint32_t prm_to_cc(uint32_t id)           /* the parameter -> 0..127 (rounded) */
{
    uint32_t span = (uint32_t)(PRM[id].max - PRM[id].min);
    return span ? ((uint32_t)(prm[id] - PRM[id].min) * 127u + span / 2u) / span : 0u;
}

#define NONE 0xFFu
static const char *const PAGE_NAME[NPAGES] = {"VOCODER", "OSC 1", "OSC 2", "FILTER", "ENV", "LFO", "LFO 2", "ARP",
                                              "REVERB", "MIX", "GLOBAL", "MIDI"};
static const uint8_t PAGE_KNOB[NPAGES][4] = {
    {P_RES, P_GAIN, P_NOISE, P_SPREAD},   {P_W1, P_S1, P_MIX, NONE},       {P_W2, P_S2, P_COARSE, P_FINE},
    {P_CUT, P_KEYT, P_FENV, P_FLFO},      {P_ATK, P_DEC, P_SUS, P_REL},    {P_LRATE, P_LSHAPE, P_VIB, P_VCA},
    {P_LSYNC, NONE, NONE, NONE},
    {P_ARPMODE, P_ARPRATE, P_ARPOCT, P_ARPGATE}, {P_RVMIX, P_RVSIZE, P_RVDAMP, NONE}, {P_LSYN, P_LVOC, P_LMOD, NONE},
    {P_INPUT, P_OUT, P_USBM, NONE},       {P_MCHAN, P_CLKSRC, P_CLKOUT, P_MIDIOUT}};

static void prm_defaults(void)
{
    uint32_t i;
    for (i = 0; i < NPRM; i++)
        prm[i] = PRM[i].def;
}

static void prm_check(void)                      /* every value within its range (a loaded record, a bug) */
{
    uint32_t i;
    for (i = 0; i < NPRM; i++)
        if (prm[i] < PRM[i].min || prm[i] > PRM[i].max)
            prm[i] = PRM[i].def;
}

/* ---- the values as the screen shows them (main loop, integers only) ---- */
/* the exponential ranges in integers: lo x (hi / lo)^(v / 100), from a 2^(k / 100) table (k 0..99) and shifts */
static const uint16_t EXP2_100[100] = {     /* 2^(k / 100) x 32768 (python, rounded) */
    32768, 32996, 33225, 33457, 33689, 33924, 34160, 34397, 34636, 34877, 35120, 35364, 35610, 35858, 36107, 36358,
    36611, 36866, 37122, 37381, 37641, 37902, 38166, 38431, 38699, 38968, 39239, 39512, 39787, 40063, 40342, 40623,
    40905, 41190, 41476, 41765, 42055, 42348, 42642, 42939, 43238, 43538, 43841, 44146, 44453, 44762, 45074, 45387,
    45703, 46021, 46341, 46663, 46988, 47315, 47644, 47975, 48309, 48645, 48983, 49324, 49667, 50012, 50360, 50711,
    51063, 51419, 51776, 52136, 52499, 52864, 53232, 53602, 53975, 54350, 54728, 55109, 55492, 55878, 56267, 56658,
    57052, 57449, 57849, 58251, 58656, 59064, 59475, 59889, 60305, 60725, 61147, 61573, 62001, 62432, 62866, 63304,
    63744, 64187, 64634, 65083};

static uint32_t exp2_q(uint32_t x100, uint32_t base)   /* base x 2^(x100 / 100) (integers) */
{
    uint32_t oct = x100 / 100u, v = base;
    v = (uint32_t)(((uint64_t)v * EXP2_100[x100 % 100u]) >> 15);
    while (oct--)
        v <<= 1;
    return v;
}

/* the units: FILTER (Percolator's one knob) 0..49 a low-pass, 199 Hz x 2^(6.5 v / 50) (18 kHz at the middle), 50 off,
 * 51..100 a high-pass, 20 Hz x 2^(8 (v - 50) / 50) (5.1 kHz at 100); LFO RATE 0.05 Hz x 400^(v/100) (log2 400 =
 * 8.644); ATTACK / DECAY 1 ms x 5000^(v/100) (12.288); RELEASE 1 ms x 8000^(v/100) (12.966). v0.3's CUTOFF (20 Hz x
 * 900^(v/100)) only to convert an older record (data.c) */
static uint32_t filt_hz(uint32_t v) { return v < 50u ? exp2_q(v * 13u, 199u) : exp2_q((v - 50u) * 16u, 20u); }
static uint32_t cut_hz(uint32_t v) { return exp2_q(v * 9814u / 1000u, 20u); }
static uint32_t lrate_mhz(uint32_t v) { return exp2_q(v * 8644u / 1000u, 50u); }   /* (milli-Hz) */
static uint32_t env_ms(uint32_t v, int rel) { return exp2_q(v * (rel ? 12966u : 12288u) / 1000u, 1000u) / 1000u; }
