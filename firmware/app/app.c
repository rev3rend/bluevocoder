/* SPDX-License-Identifier: GPL-3.0-only
 * Copyright (C) 2026 M-Vave-OP1 contributors
 * Copyright (C) 2026 R. Luke DuBois */
/* Blue Vocoder (docs/SPEC.md): a vocoder whose modulator streams in over USB audio (a voice from the computer) and
 * whose carrier is the FM-1's own synth. v0.3: the author's gen~ vocoder (16 bands, res / gain / noise / spread,
 * freeze) on an 8-voice, two-oscillator synth with a filter, an ADSR, an LFO, an arpeggiator and hold, then a tight
 * stereo reverb. The app contract's five hooks (app.h) and the parts, in dependency order:
 *   params.c  every setting: ranges, defaults, pages, the units shown
 *   usbin.c   the audio from the host: the receive ring, the stream's counters, the resampler; a simulated host
 *   vocoder.c the vocoder, float on the FPU (checked against the gen~ export: tests/vocoder_test.c)
 *   seq.c     hold, the arpeggiator and its clock (Solinaesque's), MIDI note out
 *   synth.c   the carrier: 8 voices x 2 oscillators, filter, ADSR, LFO (float on the FPU)
 *   fx.c      the reverb (Solinaesque's network, shorter lines)
 *   sound.c   the audio ISR: MIDI, synth, vocoder, reverb, the output's routing, the meters and loads
 *   data.c    the settings record (SAVE, power-on)
 *   sr.c      the screen reader link (the fm1-reader protocol): SysEx in and out, never blocking
 *   ui.c      the panel: pages, controls, LEDs, lazy drawing by rows
 *   speak.c   what the screen reader says: what changed on the screen, in full words */
#ifndef APP_NAME
#define APP_NAME "BLUE VOCODER"
#endif
#ifndef APP_VERSION
#define APP_VERSION "v1.6"       /* build.py --release X.Y */
#endif
#define APP_ID 0x46048AECu       /* this app's records in the store (store.c): every app its own (setup/new_project.py
                                  * drew it), so another firmware's data in the same flash reads as empty */
#ifndef FM1_HOST
#define FM1_HOST 0               /* 1 on the host platform (tests/host_platform.h): the host tests, the emulator */
#endif

#include "params.c"
#include "usbin.c"
#include "vocoder.c"
#include "seq.c"
#include "synth.c"
#include "resyn.c"
#include "fx.c"
#include "sound.c"
#include "presets.c"
#include "data.c"
#include "sr.c"
#include "ui.c"
#include "speak.c"

static void app_init(void)
{
    presets_load();
    data_load();
    ui_init();
    ui_draw();
}

static void app_frame(void)
{
    ui_frame();
    speak_frame();                               /* (speak.c: what changed, to a listening screen reader) */
}

static void app_sysex(void)                      /* the reader's frames; the rest stays for the update entry */
{
    const uint8_t *p;
    uint32_t n;
    if (ota_frame_get(&p, &n) && sr_frame(p, n, fm1_ms))
        ota_frame_done();
}

static void app_audio(int32_t *out, uint32_t n) { snd_block(out, n); }

static void app_audio_stop(void)
{
    syn.stop_req = 1;
    snd.stopped = 1;
}

static const char *app_fault_name(void) { return APP_NAME " CRASH"; }
