/* SPDX-License-Identifier: GPL-3.0-only
 * Copyright (C) 2026 R. Luke DuBois */
/* The settings record (docs/SPEC.md "v0.3"): SAVE stores every parameter (prm[], params.c) in the store's slot 0
 * under APP_ID; power-on loads it. The record: a version byte, then prm[] in id order (append only: an older, shorter
 * record leaves the newer parameters at their defaults). Every value is checked on load (another firmware's data, a
 * damaged copy, a future version's values). */
#define DATA_VER 2u               /* 2: FILTER (LP / off / HP) where version 1 had CUTOFF (a low-pass's cutoff) */

typedef struct {
    uint8_t ver;
    uint8_t p[NPRM];
} rec_t;

static void data_load(void)                      /* app_init: the defaults, then the record over them */
{
    rec_t r;
    int32_t got;
    uint32_t i;
    prm_defaults();
    memset(&r, 0, sizeof r);
    got = store_load(0, APP_ID, &r, sizeof r);
    if (got >= 2 && (r.ver == DATA_VER || r.ver == 1u)) {
        for (i = 0; i < NPRM && 1 + (int32_t)i < got; i++)
            prm[i] = r.p[i];
        if (r.ver == 1u && P_CUT + 1 < got && r.p[P_CUT] <= 100u) {   /* v1's cutoff: the low-pass nearest it */
            uint32_t hz = cut_hz(r.p[P_CUT]), k, best = 49u, bd = 0xFFFFFFFFu;
            for (k = 0; k < 50u; k++) {
                uint32_t f = filt_hz(k), d = f > hz ? f - hz : hz - f;
                if (d < bd)
                    bd = d, best = k;
            }
            prm[P_CUT] = (uint8_t)(r.p[P_CUT] == 100u ? 50u : best);   /* (fully open: the filter off) */
        }
    }
    prm[P_USBM] = 0;                             /* USB: COMPUTER at every boot, whatever was stored (params.c) */
    prm_check();
    if (got < 2 + (int32_t)P_PRESET)             /* (a record from before 1.6: F1 if the sound is F1's, else NEW) */
        prm[P_PRESET] = 0, prm[P_PRESET] = (uint8_t)(preset_edited() ? PCODE_NEW : 0u);
    prm[P_PRESET] = (uint8_t)preset_code(preset_cur());   /* (a code from nowhere: NEW) */
}

static int data_save(void)                       /* SAVE: 0 = stored and read back */
{
    rec_t r;
    uint32_t i;
    r.ver = DATA_VER;
    for (i = 0; i < NPRM; i++)
        r.p[i] = prm[i];
    return store_save(0, APP_ID, &r, sizeof r);
}
