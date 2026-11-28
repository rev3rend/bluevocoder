/* SPDX-License-Identifier: GPL-3.0-only
 * Copyright (C) 2026 R. Luke DuBois */
/* The settings record (docs/SPEC.md "v0.3"): SAVE stores every parameter (prm[], params.c) in the store's slot 0
 * under APP_ID; power-on loads it. The record: a version byte, then prm[] in id order (append only: an older, shorter
 * record leaves the newer parameters at their defaults). Every value is checked on load (another firmware's data, a
 * damaged copy, a future version's values). */
#define DATA_VER 1u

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
    if (got >= 2 && r.ver == DATA_VER)
        for (i = 0; i < NPRM && 1 + (int32_t)i < got; i++)
            prm[i] = r.p[i];
    prm_check();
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
