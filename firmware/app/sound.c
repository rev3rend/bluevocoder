/* SPDX-License-Identifier: GPL-3.0-only
 * Copyright (C) 2026 R. Luke DuBois */
/* The audio ISR's part (docs/SPEC.md "v0.3"): MIDI in to the synth, the synth (synth.c) as the carrier, the USB
 * input's channel 1 (usbin.c, left) as the modulator, the vocoder (vocoder.c, stereo by its spread); the MIX page's
 * levels: the vocoder (x MAKEUP), the dry synth and the dry voice (the modulator), summed; the reverb (fx.c) on that
 * sum; a soft clip; then the output as GLOBAL's OUTPUT routes it: INTERNAL (the speaker and the headphones, at the
 * MASTER level), USB (back to the host, at unity), or BOTH. */
#define IABS(x) ((x) < 0 ? -(x) : (x))
#define MAKEUP 2.0f              /* the vocoder's output x this, then the soft clip (gen's output: ~0.1 .. 0.4) */
/* each algorithm's output level on top of its own trims (1.6; the author: "level all of them"): measured through the
 * whole chain, the FM-1's synth at its power-on defaults as the carrier, sung vowels ("ah", "ee", ~-16 dBFS), a C4
 * held, RES and GAIN 0.5 (tests/app_test.c levels(): all within 1.5 dB of MOOG); the trims inside matched test signals,
 * not the synth and a voice. LPC, PSOLA and HARMONIZE are levelled by their own trims (resyn.c) */
static const float SND_LEVEL[ALGO_MAX + 1u] = {1.000f, 1.123f, 0.822f, 0.871f, 0.610f, 0.881f, 0.596f, 0.544f, 0.795f, 0.427f, 1.188f, 1.000f, 1.000f, 1.000f};
enum { PK_MOD, PK_CAR, PK_OUT, NPK };

static struct {
    int32_t in[2u * CTL];        /* the host's block (stereo Q15) */
    float car[CTL];              /* the synth's block (float, about -1 .. 1) */
    float mod[CTL];              /* the voice, USB channel 1 (float; FREEZE's hold on it in RING .. COMB) */
    int32_t car_pk;              /* its peak this block, Q15 (snd_vocode: floats stay in FPU code) */
    int32_t echo[2u * CTL];      /* the output, as it goes back to the host (Q15) */
    uint32_t blocks;             /* blocks since boot: every HALF_FRAMES / CTL-th starts a half buffer */
    int32_t pk_acc[NPK];
    volatile int32_t pk_pub[NPK];   /* the peaks since the last take (the main loop asks with pk_req) */
    volatile uint8_t pk_req;
    volatile uint8_t stopped;    /* app_audio_stop (an update is coming): silence from here on */
    volatile uint32_t clips;     /* output samples into the soft clip's knee (reset with rx's counters) */
    volatile int32_t master_q8;  /* the MASTER pot, 0 .. 256 (ui.c) */
    uint32_t voc_ticks;          /* TIMER4 ticks in the vocoder this half buffer (24 MHz) */
    uint32_t voc_rem;
    volatile uint32_t voc_q8;    /* the vocoder's share of a half buffer's time, /256, averaged over ~93 ms (as
                                  * audio.c's audio_cpu_q8 for the whole render): the screen's VOC */
} snd = {.master_q8 = 256};

#define VOC_HALF_TICKS (HALF_FRAMES * 544u)   /* a half buffer in TIMER4 ticks (audio.c DAC_TICKS: 544 a frame) */
#define VOC_AVG 32u                            /* halves averaged (~93 ms) */

static __attribute__((noinline)) void snd_voc_load(void)   /* a half's start: the last half's vocoder time */
{
    uint32_t load = snd.voc_q8 * (VOC_AVG - 1u) + snd.voc_ticks * 256u / VOC_HALF_TICKS + snd.voc_rem;
    snd.voc_q8 = load / VOC_AVG;
    snd.voc_rem = load % VOC_AVG;
    snd.voc_ticks = 0;
}

static int32_t sat16(int32_t s) { return s > 32767 ? 32767 : s < -32767 ? -32767 : s; }
enum { OUT_INTERNAL, OUT_USB, OUT_BOTH };        /* prm[P_OUT] (params.c OUT_N) */


static FM1_FPU float snd_soft(float z)           /* a soft clip: straight to 0.5, tanh-like to 1 (rational fit) */
{
    float a = z < 0.0f ? -z : z, y;
    if (a <= 0.5f)
        return z;
    a -= 0.5f;                                   /* 0.5 + 0.5 tanh(2 (a - 0.5)) */
    a *= 2.0f;
    y = a > 3.0f ? 1.0f : a * (27.0f + a * a) / (27.0f + 9.0f * a * a);
    y = 0.5f + 0.5f * y;
    return z < 0.0f ? -y : y;
}

/* the modulator (and, INPUT EXTERNAL, the carrier) to float, the vocoder (snd.car the carrier), the mix, the reverb,
 * the output back to Q15 (into echo). The modulator (and PROGRAM) is always USB channel 1 (left). INPUT INTERNAL: the
 * carrier is the synth (already in snd.car); EXTERNAL: the carrier is USB channel 2 (right) */
/* the voice to float (USB channel 1, left), before the synth (COMB takes it); FREEZE in RING .. COMB holds it */
static FM1_FPU __attribute__((noinline)) void snd_voice(uint32_t n)
{
    uint32_t i, a = algo_now();
    for (i = 0; i < n; i++)
        snd.mod[i] = (float)snd.in[2u * i] * (1.0f / 32768.0f);
    if (a >= AL_RING && a <= AL_COMB)
        vc_hold(snd.mod, n, vc.freeze);
}

static FM1_FPU __attribute__((noinline)) uint32_t snd_vocode(uint32_t n)
{
    float *mod = snd.mod, ol[CTL], or_[CTL];
    uint32_t i, knee = 0;
    float cpk = 0.0f;
    int ext = prm[P_INPUT] != 0u && algo_now() < AL_RINGSINE;   /* (RINGSINE, COMB: the synth's, always) */
    for (i = 0; i < n; i++) {
        float a;
        if (ext)
            snd.car[i] = (float)snd.in[2u * i + 1u] * (1.0f / 32768.0f);   /* channel 2 (right) */
        a = snd.car[i] < 0.0f ? -snd.car[i] : snd.car[i];
        cpk = a > cpk ? a : cpk;
    }
    snd.car_pk = cpk >= 1.0f ? 32767 : (int32_t)(cpk * 32767.0f);
    if (algo_now() >= AL_LPC)                    /* LPC, PSOLA: the voice resynthesised (resyn.c) */
        resyn_block(mod, ol, or_, n);
    else
        vc_process(snd.car, mod, ol, or_, n);
    if (algo_now() >= AL_RING && algo_now() != AL_LPC)   /* (no bands or bins: the notes, on 88 bars) */
        vc_pub_keys();
    {   /* the mix: the vocoder (its make-up in its level), the dry synth and the dry voice at unity at 100 % */
        float gv = 0.01f * MAKEUP * SND_LEVEL[algo_now()] * (float)prm[P_LVOC], gs = 0.01f * (float)prm[P_LSYN], gm = 0.01f * (float)prm[P_LMOD];
        for (i = 0; i < n; i++) {
            float d = gs * snd.car[i] + gm * mod[i];
            ol[i] = gv * ol[i] + d;
            or_[i] = gv * or_[i] + d;
        }
    }
    fx_block(ol, or_, n);
    for (i = 0; i < n; i++) {
        float yl = ol[i], yr = or_[i];
        knee += (yl > 0.5f || yl < -0.5f) + (yr > 0.5f || yr < -0.5f);
        snd.echo[2u * i] = (int32_t)(snd_soft(yl) * 32767.0f);
        snd.echo[2u * i + 1u] = (int32_t)(snd_soft(yr) * 32767.0f);
    }
    return knee;
}

#if FELUCCA_UAC
/* the USB audio input, 4 channels (usb.c FELUCCA_UAC_CH): 1-2 the output as the host gets it (snd.echo: OUTPUT
 * INTERNAL has made it silence), 3-4 the screen (scrout.c; SCREEN OUT off or USB MIC: zeros), raw */
static int32_t snd_usb[FELUCCA_UAC_CH * CTL];
static __attribute__((noinline)) void snd_usb_tap(uint32_t n)
{
    uint32_t i;
    for (i = 0; i < n; i++) {
        snd_usb[FELUCCA_UAC_CH * i] = snd.echo[2u * i];
        snd_usb[FELUCCA_UAC_CH * i + 1u] = snd.echo[2u * i + 1u];
    }
#if FELUCCA_UAC_CH == 4 && FELUCCA_SCROUT
    so_block(&snd_usb[2], FELUCCA_UAC_CH, n);    /* channels 3-4: the screen; never to a speaker (full-scale data) */
#endif
    uac_tap(snd_usb, n);
}
#endif

static void snd_block(int32_t *out, uint32_t n)
{
    uint32_t pkt, i, knee;
    int32_t master = snd.master_q8, pk[NPK];
    while (midi_in_take(&pkt, 0))
        syn_midi(pkt);
    if (snd.pk_req) {
        snd.pk_req = 0;
        for (i = 0; i < NPK; i++)
            snd.pk_pub[i] = snd.pk_acc[i], snd.pk_acc[i] = 0;
    }
    if (rx.reset_req)
        snd.clips = 0;
    if (snd.stopped == 1u) {                     /* app_audio_stop: the voices end (syn.stop_req), the vocoder */
        snd.stopped = 2;                         /* goes to silence, the reverb's tail too */
        vc_reset();
        fx_reset();
    }
#if FM1_HOST
    sim_block(n);
#endif
    if (snd.blocks % (HALF_FRAMES / CTL) == 0u) {
#if !FM1_HOST
        snd_voc_load();                          /* (the host's renders take no time to speak of: the tests set it) */
#endif
        rx_block(snd.in, n, 1);
    } else
        rx_block(snd.in, n, 0);
    snd.blocks++;
    seq_clock(n);                                /* the transport, MIDI clock out (whatever the carrier) */
    snd_voice(n);
    if (prm[P_INPUT] == 0u || algo_now() >= AL_RINGSINE)   /* INTERNAL: the synth; EXTERNAL: snd_vocode takes USB
                                                            * channel 2 (RINGSINE and COMB: the synth, always) */
        syn_block(snd.car, n, snd.mod);
    else if (syn.sounding || syn.keys != fm1_in.notes)
        syn_stop();                              /* (the synth's notes end; it costs nothing while EXTERNAL) */
#if FM1_HOST
    knee = snd_vocode(n);
#else
    {   /* the filter bank's time (TIMER5's scan, nesting into the render, is counted in: ~1 %) */
        uint32_t t0 = fm1_ticks();
        knee = snd_vocode(n);
        snd.voc_ticks += fm1_ticks() - t0;
    }
#endif
    if (snd.stopped)
        for (i = 0; i < 2u * n; i++)
            snd.echo[i] = 0;
    for (i = 0; i < NPK; i++)
        pk[i] = snd.pk_acc[i];
    if (prm[P_OUT] == OUT_USB && !mic_on())      /* the routing: the speaker gets nothing (MASTER to 0); with USB on
                                                  * MIC there is no computer to hear it, so the speaker plays */
        master = 0;
    for (i = 0; i < n; i++) {
        int32_t m = snd.in[2u * i], c = snd.car_pk;   /* (the modulator: channel 1) */
        int32_t el = snd.echo[2u * i], er = snd.echo[2u * i + 1u], e = IABS(el) > IABS(er) ? IABS(el) : IABS(er);
        out[2u * i] = sat16(el * master >> 8);
        out[2u * i + 1u] = sat16(er * master >> 8);
        pk[PK_MOD] = IABS(m) > pk[PK_MOD] ? IABS(m) : pk[PK_MOD];
        pk[PK_CAR] = IABS(c) > pk[PK_CAR] ? IABS(c) : pk[PK_CAR];
        pk[PK_OUT] = e > pk[PK_OUT] ? e : pk[PK_OUT];
    }
    for (i = 0; i < NPK; i++)
        snd.pk_acc[i] = pk[i];
    if (knee && !snd.stopped)
        snd.clips += knee;
    if (prm[P_OUT] == OUT_INTERNAL)              /* the routing: the host gets silence */
        for (i = 0; i < 2u * n; i++)
            snd.echo[i] = 0;
#if FELUCCA_UAC
    if (uac.feed)                                /* back to the host (usb.c: its ring, fed while the host records) */
        snd_usb_tap(n);
#endif
}
