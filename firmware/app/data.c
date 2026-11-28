/* SPDX-License-Identifier: GPL-3.0-only
 * Copyright (C) 2026 R. Luke DuBois */
/* Blue Vocoder's settings: the one record in the store (slot 0, APP_ID), its defaults, the checks on load, SAVE.
 * docs/SPEC.md "What is stored". The audio ISR reads the fields it needs straight from cfg (each a single byte or
 * an aligned word: a torn read is impossible, and a value one block late is harmless); only the main loop writes. */
#include "bv_tables.h"

enum { PG_METERS, PG_LINK, PG_LAT, NPAGES };              /* stored: append only */
enum { IM_STEREO, IM_MONO, IM_LEFT, IM_RIGHT, NIMODES };  /* stored: append only */
#define DB_OFF (-41)             /* the gain steps below -40 dB: off (silence) */
#define GAIN_MAX 12
#define OCT_MIN (-2)
#define OCT_MAX 2

static const char *const PAGE_NAME[NPAGES] = {"METERS", "LINK", "LATENCY"};
static const char *const IM_NAME[NIMODES] = {"STEREO", "MONO", "LEFT", "RIGHT"};

typedef struct {                 /* the record: new fields at the end only (the length tells a reader what is there) */
    int8_t in_gain;              /* USB input gain, DB_OFF .. +12 dB */
    uint8_t in_mode;             /* IM_* */
    int8_t syn_level;            /* test synth level, DB_OFF .. 0 dB */
    uint8_t cutoff;              /* test synth low-pass, 0 .. 127 (BV_CUT_HZ) */
    uint8_t release;             /* test synth release, 0 .. 127 (BV_REL_MS) */
    int8_t octave;               /* the keys' octave, OCT_MIN .. OCT_MAX */
    uint8_t page;                /* the page shown at power-on, PG_* */
    uint8_t pad;
    uint32_t lat_min, lat_mean, lat_max, lat_count;   /* the last latency result, frames; count 0: none */
} cfg_t;

static cfg_t cfg;

static void cfg_defaults(cfg_t *c)
{
    memset(c, 0, sizeof *c);
    c->in_gain = 0;
    c->in_mode = IM_STEREO;
    c->syn_level = -6;
    c->cutoff = 90;
    c->release = 30;
    c->octave = 0;
    c->page = PG_METERS;
}

static int32_t clampi(int32_t v, int32_t lo, int32_t hi) { return v < lo ? lo : v > hi ? hi : v; }

/* every field checked on its own: a damaged or out-of-range one goes back to its default, the rest are kept */
static void cfg_check(cfg_t *c)
{
    cfg_t d;
    cfg_defaults(&d);
    if (c->in_gain < DB_OFF || c->in_gain > GAIN_MAX)
        c->in_gain = d.in_gain;
    if (c->in_mode >= NIMODES)
        c->in_mode = d.in_mode;
    if (c->syn_level < DB_OFF || c->syn_level > 0)
        c->syn_level = d.syn_level;
    if (c->cutoff > 127u)
        c->cutoff = d.cutoff;
    if (c->release > 127u)
        c->release = d.release;
    if (c->octave < OCT_MIN || c->octave > OCT_MAX)
        c->octave = d.octave;
    if (c->page >= NPAGES)
        c->page = d.page;
    if (!c->lat_count || c->lat_min > c->lat_mean || c->lat_mean > c->lat_max || c->lat_max > (uint32_t)FS)
        c->lat_min = c->lat_mean = c->lat_max = c->lat_count = 0;   /* (a latency over 1 s is a timeout, never stored) */
}

static void data_load(void)      /* app_init: defaults, then the record over them (a shorter one leaves the rest) */
{
    cfg_t c;
    cfg_defaults(&c);
    store_load(0, APP_ID, &c, sizeof c);         /* -1 (none, damaged, another app's): the defaults stay */
    cfg_check(&c);
    cfg = c;
}

static int data_save(void) { return store_save(0, APP_ID, &cfg, sizeof cfg); }   /* 0 = saved and read back */

static int32_t db_q14(int32_t db)               /* a gain step -> Q14 (0 for DB_OFF) */
{
    return db <= DB_OFF ? 0 : BV_DB_Q14[clampi(db, -40, GAIN_MAX) + 40];
}
