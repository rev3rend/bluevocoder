/* SPDX-License-Identifier: GPL-3.0-only
 * Copyright (C) 2026 M-Vave-OP1 contributors
 * Copyright (C) 2026 R. Luke DuBois */
/* Blue Vocoder (docs/SPEC.md): a vocoder whose modulator streams in over USB audio (a voice from the computer) and
 * whose carrier is the FM-1's own synth. v0.2: the author's gen~ vocoder (16 bands, res / gain / noise, a freeze) on a
 * plain 16-voice saw. The app contract's five hooks (app.h) and the parts, in dependency order:
 *   usbin.c   the audio from the host: the receive ring, the stream's state and counters, the resampler that
 *             follows the host's clock; on the host platform a simulated host
 *   vocoder.c the vocoder, in float on the FPU (checked against the gen~ export: tests/vocoder_test.c)
 *   synth.c   the carrier: 16 voices of a band-limited saw, keys (OCT- / OCT+) and MIDI notes in, MIDI out
 *   sound.c   the audio ISR: MIDI, the synth, the vocoder, the output to the speaker (MASTER) and back to the host
 *   ui.c      the panel: one page, KNOB 1..3 res / gain / noise, REC freeze, EDIT, HOME at power-on, MASTER */
#ifndef APP_NAME
#define APP_NAME "BLUE VOCODER"
#endif
#ifndef APP_VERSION
#define APP_VERSION "v0.2"       /* build.py --release X.Y */
#endif
#define APP_ID 0x46048AECu       /* this app's records in the store (store.c): every app its own (setup/new_project.py
                                  * drew it), so another firmware's data in the same flash reads as empty */
#ifndef FM1_HOST
#define FM1_HOST 0               /* 1 on the host platform (tests/host_platform.h): the host tests, the emulator */
#endif

#include "usbin.c"
#include "vocoder.c"
#include "synth.c"
#include "sound.c"
#include "ui.c"

static void app_init(void)
{
    ui_init();
    ui_draw();
}

static void app_frame(void) { ui_frame(); }

static void app_audio(int32_t *out, uint32_t n) { snd_block(out, n); }

static void app_audio_stop(void)
{
    syn.stop_req = 1;
    snd.stopped = 1;
}

static const char *app_fault_name(void) { return APP_NAME " CRASH"; }
