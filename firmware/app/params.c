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
    P_ALGO,                                      /* the vocoder's algorithm (ALGORITHM; vocoder.c VA_*) */
    P_VATK, P_VREL,                              /* VOCODER 2: the followers' attack and release (the FFTs: the
                                                  * magnitudes' slew), 0 .. 100 on VSLEW (20: MOOG's 2 ms / 20 ms) */
    P_SHIFT,                                     /* VOCODER 2: the voice's spectrum shifted, 128 + bands (bins), within
                                                  * the algorithm's SHIFT_LIM either way */
    P_LORD, P_LUNV, P_LGLIDE,                    /* LPC (1.3): ORDER (4 .. 32), UNVOICED (the threshold), GLIDE (0 .. 500
                                                  * ms) on VOCODER KNOB 1, 3, 4 */
    P_ZWIN, P_ZDELAY, P_ZFB,                     /* HARMONIZE (1.3): WINDOW (10 .. 200 ms), DELAY (0 .. 150 ms), FEEDBACK
                                                  * (0 .. 0.95) on VOCODER KNOB 1, 3, 4 */
    P_HGRID, P_HGRAIN,                           /* PSOLA (1.3): GRID (the pitch grid's strength), GRAIN (its size, in
                                                  * periods) on VOCODER KNOB 1, 3 */
    P_SCROUT,                                    /* GLOBAL KNOB 4 (1.4): the screen on USB channels 3-4; only with USB
                                                  * COMPUTER (MIC turns it off: ui.c) */
    P_PRESET,                                    /* (1.6) the carrier preset the sound came from, as a code (presets.c:
                                                  * factory f, user 64 + u, 255 none); on no page, no CC; kept by SAVE */
    NPRM
};
enum { F_N01, F_ENUM, F_SEMI, F_CENT, F_HZ, F_MS, F_PCT, F_OCTN, F_BPM, F_SIGNED, F_FILT, F_MCH, F_SLEW, F_SHIFT, F_INT,
       F_GLIDE, F_GRAIN, F_MSI };   /* how a value is shown */
enum { PG_VOC, PG_VOC2, PG_OSC1, PG_OSC2, PG_FILT, PG_ENV, PG_LFO, PG_LFO2, PG_ARP, PG_REV, PG_MIX, PG_GLO, PG_MIDI,
       NPAGES };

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
static const char *const ALGO_N[14] = {"MOOG", "ROLAND", "KORG", "PAIA", "EMS", "BARK", "FFT128", "FFT512",
                                        "RING", "RINGSINE", "COMB", "LPC", "PSOLA", "HARMONIZE"};
#define ALGO_MAX 13u             /* the last one offered */
enum { AL_FFT128 = 6, AL_FFT512, AL_RING, AL_RINGSINE, AL_COMB, AL_LPC, AL_PSOLA, AL_HARMONIZE };   /* (vocoder.c VA_*) */
static uint32_t algo_now(void) { return prm[P_ALGO] <= ALGO_MAX ? prm[P_ALGO] : 0u; }
static int algo_fft(void) { return algo_now() == AL_FFT128 || algo_now() == AL_FFT512; }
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
    [P_INPUT] = {"CARRIER INPUT", 0, 1, 0, F_ENUM, IN_N},   /* (INPUT before 1.6: the carrier's source) */
    [P_LSYNC] = {"SYNC", 0, 12, 0, F_ENUM, LSYNC_N},
    [P_MCHAN] = {"CHANNEL", 0, 16, 0, F_MCH, 0},
    [P_CLKSRC] = {"CLOCK", 0, 2, 2, F_ENUM, CLKSRC_N},
    [P_CLKOUT] = {"CLOCK OUT", 0, 1, 1, F_ENUM, ONOFF_N},
    [P_MIDIOUT] = {"MIDI OUT", 0, 1, 1, F_ENUM, ONOFF_N},
    [P_USBM] = {"USB", 0, 1, 0, F_ENUM, USBM_N},
    [P_ALGO] = {"ALGORITHM", 0, ALGO_MAX, 0, F_ENUM, ALGO_N},
    [P_VATK] = {"ATTACK", 0, 100, 20, F_SLEW, 0}, [P_VREL] = {"RELEASE", 0, 100, 20, F_SLEW, 0},
    [P_SHIFT] = {"SHIFT", 0, 255, 128, F_SHIFT, 0},
    [P_LORD] = {"ORDER", 4, 32, 16, F_INT, 0},   [P_LUNV] = {"UNVOICED", 0, 100, 30, F_N01, 0},
    [P_LGLIDE] = {"GLIDE", 0, 100, 10, F_GLIDE, 0},   /* 5 ms a step */
    [P_ZWIN] = {"WINDOW", 10, 200, 80, F_MSI, 0}, [P_ZDELAY] = {"DELAY", 0, 150, 0, F_MSI, 0},
    [P_ZFB] = {"FEEDBACK", 0, 95, 0, F_N01, 0},
    [P_HGRID] = {"GRID", 0, 100, 0, F_PCT, 0},   [P_HGRAIN] = {"GRAIN", 0, 100, 33, F_GRAIN, 0},   /* 1 + 3 x: 1 .. 4 periods */
    [P_SCROUT] = {"SCREEN OUT", 0, 1, 0, F_ENUM, ONOFF_N},
    [P_PRESET] = {"PRESET", 0, 255, 0, F_INT, 0},   /* (0: F1, the power-on sound's defaults above) */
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
    [P_ALGO] = 81, [P_VATK] = 82, [P_VREL] = 83, [P_SHIFT] = 84,
    [P_LORD] = 88, [P_LUNV] = 89, [P_LGLIDE] = 90, [P_HGRID] = 92, [P_HGRAIN] = 93,
    [P_ZWIN] = 94, [P_ZDELAY] = 95, [P_ZFB] = 118,
};
/* SHIFT's reach per algorithm: a bank's bands - 1, FFT128's usable bins - 1, FFT512's 127 (half its bins, ~11 kHz:
 * the setting is a byte; vocoder_test checks them against the banks); its CC: 64 none, 0 .. 127 over -reach .. +reach */
static const uint8_t SHIFT_LIM[14] = {15, 9, 19, 7, 15, 23, 63, 127, 0, 0, 0, 0, 0, 0};   /* (none on the newer ones) */
static int32_t shift_now(void)                   /* the shift in force: prm[P_SHIFT] within this algorithm's reach */
{
    int32_t s = (int32_t)prm[P_SHIFT] - 128, l = SHIFT_LIM[algo_now()];
    return s > l ? l : s < -l ? -l : s;
}
/* VOCODER 2's slew: the time at 0 .. 100 over its base (ATTACK 0.5 ms, RELEASE 5 ms): x4 by 20 (MOOG's 2 ms / 20 ms,
 * exactly), then x250 more by 100 (500 ms / 5 s); exponential each side of 20 */
#define VSLEW_DEF 20u
static const uint16_t VSLEW_T10[101] = {         /* RELEASE in 0.1 ms (5 ms x VSLEW); ATTACK a tenth: for the screen (the
                                                  * main loop computes no floats) */
    50u, 54u, 57u, 62u, 66u, 71u, 76u, 81u, 87u, 93u, 100u, 107u, 115u, 123u, 132u, 141u, 152u, 162u, 174u, 187u,
    200u, 214u, 230u, 246u, 264u, 282u, 303u, 324u, 347u, 372u, 399u, 427u, 458u, 491u, 526u, 563u, 603u, 647u,
    693u, 742u, 795u, 852u, 913u, 978u, 1048u, 1123u, 1203u, 1289u, 1381u, 1480u, 1586u, 1699u, 1821u, 1951u, 2090u,
    2239u, 2399u, 2571u, 2755u, 2951u, 3162u, 3388u, 3630u, 3890u, 4168u, 4466u, 4785u, 5126u, 5493u, 5885u, 6306u,
    6756u, 7239u, 7756u, 8311u, 8905u, 9541u, 10223u, 10953u, 11736u, 12574u, 13473u, 14436u, 15467u, 16572u,
    17756u, 19025u, 20385u, 21841u, 23402u, 25074u, 26866u, 28786u, 30843u, 33046u, 35408u, 37938u, 40649u, 43553u,
    46665u, 50000u,
};
static const float VSLEW[101] = {
    1.0f, 1.07177f, 1.1487f, 1.23114f, 1.31951f, 1.41421f, 1.51572f, 1.6245f, 1.7411f, 1.86607f, 2.0f, 2.14355f,
    2.2974f, 2.46229f, 2.63902f, 2.82843f, 3.03143f, 3.24901f, 3.4822f, 3.73213f, 4.0f, 4.28582f, 4.59207f,
    4.9202f, 5.27178f, 5.64848f, 6.05209f, 6.48455f, 6.94791f, 7.44438f, 7.97632f, 8.54627f, 9.15695f, 9.81127f,
    10.5123f, 11.2635f, 12.0684f, 12.9307f, 13.8547f, 14.8447f, 15.9054f, 17.0419f, 18.2597f, 19.5645f, 20.9624f,
    22.4603f, 24.0653f, 25.7849f, 27.6273f, 29.6015f, 31.7167f, 33.983f, 36.4113f, 39.0131f, 41.8008f, 44.7877f,
    47.988f, 51.4171f, 55.0911f, 59.0277f, 63.2456f, 67.7648f, 72.607f, 77.7952f, 83.3541f, 89.3102f, 95.692f,
    102.53f, 109.856f, 117.706f, 126.117f, 135.128f, 144.784f, 155.13f, 166.215f, 178.092f, 190.817f, 204.452f,
    219.062f, 234.715f, 251.487f, 269.457f, 288.711f, 309.341f, 331.445f, 355.129f, 380.505f, 407.694f, 436.827f,
    468.04f, 501.484f, 537.318f, 575.713f, 616.851f, 660.929f, 708.156f, 758.758f, 812.975f, 871.067f, 933.31f,
    1000.0f,
};
#define CC_FREEZE 64       /* the sustain pedal's number: a pedal held freezes (1.2; 80 before) */
#define CC_ARP 107
#define CC_HOLD 108

static const char *prm_label(uint32_t id)        /* its name as shown and said: RES is SMOOTH on the FFTs */
{
    return id != P_RES ? PRM[id].name : algo_fft() ? "SMOOTH" : PRM[id].name;   /* (COMB: RES, the feedback; FEEDBACK before 1.6) */
}

static uint32_t prm_from_cc(uint32_t id, uint32_t v)   /* 0..127 -> the parameter's range (rounded) */
{
    uint32_t span = (uint32_t)(PRM[id].max - PRM[id].min);
    if (id == P_SHIFT) {                         /* 64: none; the ends: this algorithm's reach */
        int32_t l = SHIFT_LIM[algo_now()], d = (int32_t)v - 64, s = l ? (d * l + (d < 0 ? -31 : 31)) / 63 : 0;
        return (uint32_t)(128 + (s > l ? l : s < -l ? -l : s));
    }
    return PRM[id].min + (v * span + 63u) / 127u;
}

static uint32_t prm_to_cc(uint32_t id)           /* the parameter -> 0..127 (rounded) */
{
    uint32_t span = (uint32_t)(PRM[id].max - PRM[id].min);
    if (id == P_SHIFT) {
        int32_t l = SHIFT_LIM[algo_now()], s = shift_now(), v = l ? 64 + (s * 63 + (s < 0 ? -l / 2 : l / 2)) / l : 64;
        return (uint32_t)(v < 0 ? 0 : v > 127 ? 127 : v);
    }
    return span ? ((uint32_t)(prm[id] - PRM[id].min) * 127u + span / 2u) / span : 0u;
}

#define NONE 0xFFu
static const char *const PAGE_NAME[NPAGES] = {"VOCODER", "VOCODER 2", "OSC 1", "OSC 2", "FILTER", "ENV", "LFO",
                                              "LFO 2", "ARP", "REVERB", "MIX", "GLOBAL", "MIDI"};
static const uint8_t PAGE_KNOB[NPAGES][4] = {
    {P_RES, P_GAIN, P_NOISE, P_SHIFT},    {P_VATK, P_VREL, P_SPREAD, NONE},   /* (1.2: SHIFT and SPREAD swapped) */
    {P_W1, P_S1, P_MIX, NONE},            {P_W2, P_S2, P_COARSE, P_FINE},
    {P_CUT, P_KEYT, P_FENV, P_FLFO},      {P_ATK, P_DEC, P_SUS, P_REL},    {P_LRATE, P_LSHAPE, P_VIB, P_VCA},
    {P_LSYNC, NONE, NONE, NONE},
    {P_ARPMODE, P_ARPRATE, P_ARPOCT, P_ARPGATE}, {P_RVMIX, P_RVSIZE, P_RVDAMP, NONE}, {P_LSYN, P_LVOC, P_LMOD, NONE},
    {P_INPUT, P_OUT, P_USBM, P_SCROUT},   {P_MCHAN, P_CLKSRC, P_CLKOUT, P_MIDIOUT}};

/* a page's knob k: VOCODER's follow the algorithm (LPC: ORDER, GAIN, UNVOICED, GLIDE; PSOLA: GRID, GAIN, GRAIN) */
static uint32_t page_knob(uint32_t p, uint32_t k)
{
    static const uint8_t LPC_K[4] = {P_LORD, P_GAIN, P_LUNV, P_LGLIDE}, HARM_K[4] = {P_HGRID, P_GAIN, P_HGRAIN, NONE},
                         HZ_K[4] = {P_ZWIN, P_GAIN, P_ZDELAY, P_ZFB};
    if (p == PG_VOC && algo_now() == AL_LPC)
        return LPC_K[k & 3u];
    if (p == PG_VOC && algo_now() == AL_PSOLA)
        return HARM_K[k & 3u];
    if (p == PG_VOC && algo_now() == AL_HARMONIZE)
        return HZ_K[k & 3u];
    return PAGE_KNOB[p][k & 3u];
}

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
