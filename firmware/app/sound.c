/* SPDX-License-Identifier: GPL-3.0-only
 * Copyright (C) 2026 R. Luke DuBois */
/* The audio ISR's part (docs/SPEC.md "Audio path"): what the host sends goes out of the speaker and the headphones
 * (at the MASTER level) and back to the host over USB (at unity, before MASTER: what comes back is what went in).
 * MIDI in is read and dropped (the keys and MIDI have no sound in v0.1). */
#define IABS(x) ((x) < 0 ? -(x) : (x))
enum { PK_INL, PK_INR, PK_OUTL, PK_OUTR, NPK };

static struct {
    int32_t echo[2u * CTL];      /* the block from the host, as it goes back (Q15) */
    uint32_t blocks;             /* blocks since boot: every HALF_FRAMES / CTL-th starts a half buffer */
    int32_t pk_acc[NPK];
    volatile int32_t pk_pub[NPK];   /* the peaks since the last take (the main loop asks with pk_req) */
    volatile uint8_t pk_req;
    volatile uint8_t stopped;    /* app_audio_stop (an update is coming): silence from here on */
    volatile uint32_t clips;     /* speaker samples that reached full scale (reset with rx's counters) */
    volatile int32_t master_q8;  /* the MASTER pot, 0 .. 256 (ui.c) */
} snd = {.master_q8 = 256};

static int32_t sat16(int32_t s) { return s > 32767 ? 32767 : s < -32767 ? -32767 : s; }

static void snd_block(int32_t *out, uint32_t n)
{
    uint32_t pkt, i, clips = 0;
    int32_t master = snd.master_q8, pk[NPK];
    while (midi_in_take(&pkt, 0))
        ;
    if (snd.pk_req) {
        snd.pk_req = 0;
        for (i = 0; i < NPK; i++)
            snd.pk_pub[i] = snd.pk_acc[i], snd.pk_acc[i] = 0;
    }
    if (rx.reset_req)
        snd.clips = 0;
#if FM1_HOST
    sim_block(n);
#endif
    rx_block(snd.echo, n, snd.blocks++ % (HALF_FRAMES / CTL) == 0u);
    if (snd.stopped)
        for (i = 0; i < 2u * n; i++)
            snd.echo[i] = 0;
    for (i = 0; i < NPK; i++)
        pk[i] = snd.pk_acc[i];
    for (i = 0; i < n; i++) {
        int32_t l = snd.echo[2u * i], r = snd.echo[2u * i + 1u];
        int32_t ol = l * master >> 8, or_ = r * master >> 8;
        clips += (ol > 32766 || ol < -32766) + (or_ > 32766 || or_ < -32766);
        ol = sat16(ol);
        or_ = sat16(or_);
        out[2u * i] = ol;
        out[2u * i + 1u] = or_;
        pk[PK_INL] = IABS(l) > pk[PK_INL] ? IABS(l) : pk[PK_INL];
        pk[PK_INR] = IABS(r) > pk[PK_INR] ? IABS(r) : pk[PK_INR];
        pk[PK_OUTL] = IABS(ol) > pk[PK_OUTL] ? IABS(ol) : pk[PK_OUTL];
        pk[PK_OUTR] = IABS(or_) > pk[PK_OUTR] ? IABS(or_) : pk[PK_OUTR];
    }
    for (i = 0; i < NPK; i++)
        snd.pk_acc[i] = pk[i];
    if (clips)
        snd.clips += clips;
#if FELUCCA_UAC
    uac_tap(snd.echo, n);                        /* back to the host (usb.c: its ring, fed while the host records) */
#endif
}
