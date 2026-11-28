/* SPDX-License-Identifier: GPL-3.0-only
 * Copyright (C) 2026 M-Vave-OP1 contributors
 * Copyright (C) 2026 R. Luke DuBois */
/* Blue Vocoder (docs/SPEC.md). v0.1 is the USB audio test: what a computer sends to the FM-1 over USB (the FM-1 as a
 * class-compliant speaker) comes out of the speaker and the headphones and goes straight back to the computer over
 * USB (the FM-1 as a microphone), so the round trip can be measured on the computer. The vocoder comes later. The
 * app contract's five hooks (app.h) and the parts, in dependency order:
 *   usbin.c   the audio from the host: the receive ring, the stream's state and counters, the resampler that
 *             follows the host's clock; on the host platform a simulated host
 *   sound.c   the audio ISR: the echo to the speaker (MASTER) and back to the host (unity), the meters
 *   ui.c      the panel: one status page, EDIT, HOME at power-on (USB MIDI only), MASTER, lazy drawing by rows */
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

#include "usbin.c"
#include "sound.c"
#include "ui.c"

static void app_init(void)
{
    ui_init();
    ui_draw();
}

static void app_frame(void) { ui_frame(); }

static void app_audio(int32_t *out, uint32_t n) { snd_block(out, n); }

static void app_audio_stop(void) { snd.stopped = 1; }

static const char *app_fault_name(void) { return APP_NAME " CRASH"; }
