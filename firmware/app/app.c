/* SPDX-License-Identifier: GPL-3.0-only
 * Copyright (C) 2026 M-Vave-OP1 contributors
 * Copyright (C) 2026 R. Luke DuBois */
/* Blue Vocoder (docs/SPEC.md): a vocoder whose modulator streams in over USB audio and whose carrier is an internal
 * polysynth. v0.1 is the I/O test: USB audio in, out of the speaker and headphones next to a test synth, and the
 * round-trip latency measured on the unit. The app contract's five hooks (app.h) and the parts, in dependency order:
 *   data.c    the settings record (slot 0), its defaults and checks, the generated tables (bv_tables.h)
 *   usbin.c   the USB input: the receive ring, the stream's state and counters, the latency ping and its detector;
 *             on the host platform a simulated host that streams and loops back
 *   sound.c   the audio ISR: keys and MIDI, the test synth, the input's mode and gain, the mix, MASTER, the meters
 *   ui.c      the panel: controls, LEDs, the METERS / LINK / LATENCY pages, lazy drawing by rows */
#ifndef APP_NAME
#define APP_NAME "BLUE VOCODER"
#endif
#ifndef APP_VERSION
#define APP_VERSION "v0.1"       /* build.py --release X.Y */
#endif
#define APP_ID 0x46048AECu       /* this app's records in the store (store.c): every app its own (setup/new_project.py
                                  * drew it), so another firmware's data in the same flash reads as empty */
#ifndef FM1_HOST
#define FM1_HOST 0               /* 1 on the host platform (tests/host_platform.h): the host tests, the emulator */
#endif

#include "data.c"
#include "usbin.c"
#include "sound.c"
#include "ui.c"

static void app_init(void)
{
    data_load();
    ui_init();
    ui_draw();
}

static void app_frame(void) { ui_frame(); }

static void app_audio(int32_t *out, uint32_t n) { snd_block(out, n); }

static void app_audio_stop(void) { snd.stop_req = 1; }

static const char *app_fault_name(void) { return APP_NAME " CRASH"; }
