/* SPDX-License-Identifier: GPL-3.0-only
 * Copyright (C) 2026 R. Luke DuBois */
/* The MIDItoSpeech sidecar (IDMNYU/synthaccess, MIDItoSpeech/devices, a JSON file) for what Blue Vocoder SENDS over
 * USB-MIDI with MIDI OUT on (the MIDI page), generated from the firmware's tables so it never drifts from them:
 *   a CC per parameter (params.c PRM_CC), "enumsplit": every CC value 0..127 mapped onto the parameter
 *     (prm_from_cc) and shown as the screen shows it (ui.c prm_text), in the screen reader's words (speak.c spk());
 *     a new entry where the words change. Its label: the page and the parameter, spoken ("oscillator 2 coarse")
 *   FREEZE, ARP, HOLD (CC 80, 107, 108): "offon"
 * Notes and the clock are left out: MIDItoSpeech reads controls.
 *   cc -O1 -Ibuild/gen -Ifirmware/src -Ifirmware/app -Itests -o build/host/gen_synthaccess tools/gen_synthaccess.c -lm
 *   build/host/gen_synthaccess > docs/synthaccess/BlueVocoder.json   (tests/synthaccess_check.py checks it) */
#include "host_platform.h"

static void put_str(const char *s)               /* a JSON string (the words are ASCII, no quotes or backslashes) */
{
    putchar('"');
    for (; *s; s++)
        putchar(*s == '"' || *s == '\\' ? '\'' : *s);
    putchar('"');
}

static uint32_t prm_page(uint32_t id)            /* the page a parameter sits on (NPAGES: none) */
{
    uint32_t p, k;
    for (p = 0; p < NPAGES; p++)
        for (k = 0; k < 4u; k++)
            if (PAGE_KNOB[p][k] == id)
                return p;
    return NPAGES;
}

static void label(char *d, unsigned max, uint32_t id)   /* "oscillator 2 coarse"; on VOCODER and FILTER's own: the name;
                                                          * an algorithm's own (1.3): its name first ("L P C order") */
{
    uint32_t p = prm_page(id);
    d[0] = 0;
    if (id >= P_LORD && id <= P_LGLIDE)
        spk(d, max, "LPC ");
    else if (id >= P_ZWIN && id <= P_ZFB)
        spk(d, max, "HARMONIZE ");
    else if (id == P_HGRID || id == P_HGRAIN)
        spk(d, max, "PSOLA ");
    if (p != NPAGES && p != PG_VOC && id != P_CUT) {
        spk(d, max, p == PG_LFO2 ? "LFO" : PAGE_NAME[p]);   /* ("L F O sync": the page's number is the screen's) */
        sp_cat(d, max, " ");
    }
    spk(d, max, PRM[id].name);
}

int main(void)
{
    static const struct { uint8_t cc; const char *name; } SW[3] = {{CC_FREEZE, "freeze"}, {CC_ARP, "arpeggiator"},
                                                                   {CC_HOLD, "hold"}};
    char d[64], w[64], prev[64], key[8];
    uint32_t cc, id, v, first = 1, k;
    host_boot();
    printf("{\n  \"device\": {\n");
    printf("    \"name\": \"Blue Vocoder\",\n    \"manufacturer\": \"R. Luke DuBois (custom firmware for the M-VAVE FM-1)\",\n");
    printf("    \"language\": \"en-US\",\n    \"version\": 1,\n    \"CC\": {\n");
    for (cc = 0; cc < 128u; cc++) {              /* by CC number */
        for (id = 0; id < NPRM && PRM_CC[id] != cc; id++)
            ;
        for (k = 0; k < 3u && SW[k].cc != cc; k++)
            ;
        if ((id == NPRM || !cc) && k == 3u)
            continue;
        unum(key, cc);
        printf("%s      ", first ? "" : ",\n");
        first = 0;
        put_str(key);
        printf(": {\n        \"label\": ");
        if (k < 3u) {
            put_str(SW[k].name);
            printf(",\n        \"data\": \"offon\"\n      }");
            continue;
        }
        label(d, sizeof d, id);
        put_str(d);
        printf(",\n        \"data\": \"enumsplit\",\n        \"split\": [");
        {   /* the CC values where the words change, then the words */
            uint8_t keep = prm[id];
            char words[128][48];
            uint32_t at[128], n = 0, i;
            prev[0] = 0;
            for (v = 0; v < 128u; v++) {
                prm[id] = (uint8_t)prm_from_cc(id, v);
                prm_text(w, id);
                d[0] = 0;
                spk(d, sizeof d, w);
                if (!v || !str_eq(d, prev)) {
                    at[n] = v;
                    str_cpy(words[n], d, sizeof words[n]);
                    n++;
                    str_cpy(prev, d, sizeof prev);
                }
            }
            prm[id] = keep;
            for (i = 0; i < n; i++)
                printf("%s%u", i ? ", " : "", at[i]);
            printf("],\n        \"enum\": [");
            for (i = 0; i < n; i++) {
                printf("%s", i ? ", " : "");
                put_str(words[i]);
            }
            printf("]\n      }");
        }
    }
    printf("\n    }\n  }\n}\n");
    return 0;
}
