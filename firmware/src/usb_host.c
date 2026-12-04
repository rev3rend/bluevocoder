/* SPDX-License-Identifier: GPL-3.0-only
 * Copyright (C) 2026 Kerem Kilic (Ellic Studio), recursivefieldinstruments
 * Copyright (C) 2026 R. Luke DuBois */
/* USB audio host on USB0 (FELUCCA_UAC_HOST, Blue Vocoder): the FM-1's USB-C port as the host of one class compliant
 * USB microphone (UAC1), plugged straight in, so the vocoder hears a voice without a computer. Included by usb.c
 * after the SIE helpers.
 *
 * The control side (the waits, the control transfer, the bus reset, the port's host setup and its undoing) is
 * ChoralRoot's USB MIDI host (Quixotic7/ChoralRootFM1, firmware/src/usb_host.c, GPL-3.0; itself Melodee 3fe570d's by
 * Kerem Kilic, Ellic Studio, with recursivefieldinstruments' enumeration and hub handling), cut down: one hub at most
 * (many powered OTG adapters are a hub inside: the author's is), no MIDI. What is new:
 * the audio descriptor walk, the sampling frequency request (a control transfer with an OUT data stage), the
 * device's name, and the isochronous IN endpoint whose packets go to the app's receive ring (uac_out_packet, as the
 * computer's audio does).
 *
 * The port is either the computer-facing device (usb.c) or, while uh.want (the app's USB setting) is on, the host.
 * The choice is not stored by the app: every boot is a device, so the update paths always work.
 *   main loop (uh_task)   switches the port; waits for a device on the line, resets the bus, and enumerates it with
 *                         blocking EP0 transfers (the screen stops for up to a second or two meanwhile; the sound
 *                         does not); a hub: powers its ports and takes the first microphone on them (resets the port,
 *                         enumerates what is there), then reads its ports twice a second while it has none;
 *                         picks the microphone's 16-bit PCM input, asks for 44.1 kHz, starts the endpoint
 *   TIMER5 (uh_poll)      once uh.run is 1 the SIE is the ISR's alone (usb_poll at 2 kHz and nested in the render,
 *                         as the computer's audio): host EP4 asks for a packet every 1 ms frame (ReqPkt), takes it
 *                         when RxPktRdy, to the app's ring (mono doubled to both sides). The line idle, a stall or
 *                         200 ms without a packet set uh.fault; the main loop resets the bus and looks again.
 *
 * Register sequences: the AC79 SDK's USB0 host (usb_h_sie_init, usb_h_chirp_and_reset, usb_ctlXfer) through
 * ChoralRoot for the control side; for the isochronous IN, the Mentor MUSB host endpoint as the SDK's headers
 * define it (RXTYPE protocol 1 = isochronous, RXINTERVAL, ReqPkt / RxPktRdy / Error / DataError in RXCSR1), on host
 * EP4 with its own receive DMA register as the device side's audio output uses it. At full speed a device behind a
 * hub is addressed as any other (USB0 has one FADDR; no split transactions). Not driven: VBUS (the port needs power
 * from outside: a powered OTG adapter), low-speed devices, a hub behind a hub. The isochronous IN as host has not run on a
 * unit before Blue Vocoder 1.1: tests/usb_host_test.c checks it against a model of the SIE only. */
#if FELUCCA_UAC_HOST

/* what the app is told (usbh_msg_take), once each */
enum { UH_MSG_NONE, UH_MSG_ON, UH_MSG_OFF, UH_MSG_MIC, UH_MSG_LOST, UH_MSG_NOLINE, UH_MSG_NOANSWER, UH_MSG_LOW,
       UH_MSG_HUB, UH_MSG_NOAUDIO, UH_MSG_FORMAT, UH_MSG_EMPTY };   /* HUB: a hub behind the hub; EMPTY: no device on it */
/* the port's state (usbh_state) */
enum { UH_ST_OFF, UH_ST_LOOKING, UH_ST_FAILED, UH_ST_STREAM };
enum { S_DEVCTL = 15, S_RXTYPE = 26, S_RXINTERVAL = 27 };
#define UH_ADDR 1u                                      /* the device on the port (a microphone or the hub) */
#define UH_DEV_ADDR 2u                                  /* a device on the hub's ports */
#define UH_HUB_PORTS 7u                                 /* hub ports looked at */
#define UH_HUB_POLL_MS 500u
#define UH_ROOT_TRIES 4u                                /* resets of a device that does not answer at all */
#define UH_NOLINE_MS 3000u                              /* nothing on the line this long after switching: said once */
#define UH_QUIET_POLLS 400u                             /* 200 ms at 2 kHz without a packet: the device stopped */
#define UH_MAXF 49u                                     /* frames in the largest packet taken (48 kHz: 48 or 49) */

static uint32_t uh_rx[(UH_MAXF * 2u * 2u) / 4u + 2u] __attribute__((aligned(4)));   /* one packet, stereo 16-bit */

/* the microphone's input as the descriptor walk found it */
typedef struct {
    uint8_t found;               /* a usable alternate setting */
    uint8_t cfg, iface, alt;     /* bConfigurationValue, its streaming interface and alternate setting */
    uint8_t ep, interval;        /* the isochronous IN endpoint's number, bInterval */
    uint8_t ch;                  /* 1 or 2 channels, 16-bit PCM */
    uint8_t sr_ctrl;             /* the endpoint takes a sampling frequency (its class-specific descriptor) */
    uint16_t mps;
    uint32_t rate;               /* the rate asked for: 44.1 kHz when it is offered, else 48 */
    uint8_t audio, fmt_bad;      /* (diagnostics) an audio streaming interface was seen; none of it was usable */
} uh_mic_t;

/* the walk: each descriptor's first 32 bytes (a format descriptor lists up to 8 discrete rates in them), the
 * alternate setting being read (judged at the next interface descriptor, or the end) */
typedef struct {
    uh_mic_t *m;
    uint8_t hd[32];
    uint8_t pos, len, done, hub, cfg, if_cls, if_sub, nif;
    uint8_t as, iface, alt, pcm, ch, sub, bits, ep, interval, sr_ctrl, ep_seen;
    uint16_t mps;
    uint32_t rate;               /* the best rate of this alternate setting (0 none usable) */
} uh_walk_t;

static struct {
    uint8_t want;                /* the app (main loop) */
    uint8_t on;                  /* the port is a host */
    volatile uint8_t run;        /* TIMER5 owns host EP4 */
    volatile uint8_t fault;      /* TIMER5 -> main loop: reset the bus and look again */
    uint8_t seen, tried, answered, stage, line_said, msg;
    uint8_t why;                 /* the last search's outcome, when it found no microphone (a UH_MSG_*) */
    uint8_t dev;                 /* the microphone's address */
    uint8_t hub, hub_mps, hub_ports;   /* a hub on the port (hub: 1), its EP0 size and ports used */
    uint32_t hub_poll_ms;
    uint8_t line_idle;
    uint8_t ep, ch;
    uint8_t cls[3];              /* the last device's bDeviceClass, first interface class / subclass (diagnostics) */
    char name[24];               /* the device's product string, ASCII ("" none) */
    uint32_t rate;
    uint32_t t_ms, retry_ms, line_ms;
    volatile uint32_t quiet;     /* polls since the last packet */
    volatile uint32_t pkts, errors, bad, starts;
} uh;

/* ------------------------------------------------ main loop: control --- */
static void uh_wait(uint32_t ms)                        /* main loop only */
{
    uint32_t t = fm1_ms;
    while (fm1_ms - t < ms)
        fm1_wdt_feed();
}

/* CSR0 (host) until want_set bits are all set and want_clr are all clear: >= 0 the CSR0, < 0 a stall / error / timeout */
static int uh_csr0(uint32_t want_set, uint32_t want_clr)
{
    uint32_t t = fm1_ms, v;
    for (;;) {
        v = sie_rd(S_CSR0);
        if (v & 0x04u) {                                /* RxStall */
            sie_wr(S_CSR0, 0);
            return -2;
        }
        if (v & 0x10u) {                                /* Error: no answer */
            sie_wr(S_CSR0, 0);
            return -1;
        }
        if ((v & want_set) == want_set && !(v & want_clr))
            return (int)v;
        if (fm1_ms - t > 500u)
            return -3;
        fm1_wdt_feed();
    }
}

/* One control transfer to `addr`: SETUP, a data stage (IN into `io`, or OUT from it when rt's bit 7 is clear), the
 * status stage. Bytes moved, or < 0. With `walk` an IN data stage goes to the descriptor walk instead, which may end
 * it early once it has read enough. OUT data stages carry at most one packet (the sampling frequency's 3 bytes). */
static int uh_walk_feed(uh_walk_t *w, const uint8_t *d, uint32_t n);
static int uh_xfer(uint8_t addr, uint8_t rt, uint8_t rq, uint16_t val, uint16_t idx, uint16_t len, uint8_t *io,
                   uh_walk_t *walk, uint8_t mps)
{
    uint32_t got = 0, n, k, i, stop = 0;
    int r;
    sie_wr(S_FADDR, addr);
    sie_wr(S_INDEX, 0);
    ep0buf[0] = rt;
    ep0buf[1] = rq;
    ep0buf[2] = (uint8_t)val;
    ep0buf[3] = (uint8_t)(val >> 8);
    ep0buf[4] = (uint8_t)idx;
    ep0buf[5] = (uint8_t)(idx >> 8);
    ep0buf[6] = (uint8_t)len;
    ep0buf[7] = (uint8_t)(len >> 8);
    fm1_usb_ep0_send(ep0buf, 8);
    sie_wr(S_CSR0, 0x0Au);                              /* SetupPkt | TxPktRdy */
    r = uh_csr0(0, 0x02u);
    if (r < 0)
        return r;
    if (len && (rt & 0x80u)) {
        while (got < len) {
            sie_wr(S_CSR0, 0x20u);                      /* ReqPkt */
            r = uh_csr0(0x01u, 0);
            if (r < 0)
                return r;
            n = sie_rd(S_COUNT0);
            if (n > 64u)
                n = 64u;
            fm1_usb_rx_sync();
            k = got + n > len ? len - got : n;
            if (walk)
                stop = (uint32_t)uh_walk_feed(walk, ep0buf, k);
            else
                for (i = 0; i < k; i++)
                    io[got + i] = ep0buf[i];
            sie_wr(S_CSR0, 0);                          /* RxPktRdy done */
            got += n;
            if (n < mps || stop)
                break;
        }
        if (got > len)
            got = len;
        sie_wr(S_CSR0, 0x42u);                          /* status: StatusPkt | TxPktRdy (zero-length OUT) */
        r = uh_csr0(0, 0x02u);
    } else {
        if (len) {                                      /* OUT data stage: one packet */
            n = len > mps ? mps : len;
            for (i = 0; i < n; i++)
                ep0buf[i] = io[i];
            fm1_usb_ep0_send(ep0buf, n);
            sie_wr(S_CSR0, 0x02u);                      /* TxPktRdy */
            r = uh_csr0(0, 0x02u);
            if (r < 0)
                return r;
            got = n;
        }
        sie_wr(S_CSR0, 0x60u);                          /* status: StatusPkt | ReqPkt (zero-length IN) */
        r = uh_csr0(0x01u, 0);
        if (r >= 0)
            sie_wr(S_CSR0, 0);
    }
    return r < 0 ? r : (int)got;
}

static int uh_ctl(uint8_t addr, uint8_t rt, uint8_t rq, uint16_t val, uint16_t idx, uint16_t len, uint8_t *io,
                  uint8_t mps)
{
    return uh_xfer(addr, rt, rq, val, idx, len, io, 0, mps);
}

/* ------------------------------------------------- the descriptor walk --- */
static uint32_t uh_rd3(const uint8_t *p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16; }

/* the alternate setting just read, judged: 16-bit PCM, 1 or 2 channels, an isochronous IN endpoint whose packets
 * fit, a rate the resampler takes. 44.1 kHz beats 48; the first usable setting is kept */
static void uh_walk_judge(uh_walk_t *w)
{
    uh_mic_t *m = w->m;
    uint32_t need;
    if (!w->as || !w->alt)
        return;
    m->audio = 1;
    need = (w->rate / 1000u + 1u) * w->ch * 2u;         /* the largest packet at that rate */
    if (!w->pcm || w->sub != 2u || w->bits != 16u || !w->ch || w->ch > 2u || !w->ep || !w->rate || w->mps < need ||
        w->mps > sizeof uh_rx / (3u - w->ch)) {         /* (the DMA writes a whole packet; mono doubles in place) */
        m->fmt_bad = 1;
        return;
    }
    if (m->found && (m->rate == 44100u || w->rate != 44100u))
        return;
    m->found = 1;
    m->cfg = w->cfg;
    m->iface = w->iface;
    m->alt = w->alt;
    m->ep = w->ep;
    m->interval = w->interval ? w->interval : 1u;
    m->ch = w->ch;
    m->sr_ctrl = w->sr_ctrl;
    m->mps = w->mps;
    m->rate = w->rate;
}

/* one whole descriptor, its first 32 bytes (or fewer) in w->hd */
static void uh_walk_one(uh_walk_t *w)
{
    const uint8_t *d = w->hd;
    uint32_t l = w->len, i, n;
    if (d[1] == 2u && l >= 9u) {                        /* configuration */
        w->cfg = d[5];
    } else if (d[1] == 4u && l >= 9u) {                 /* interface: the last alternate setting ends */
        uh_walk_judge(w);
        if (!w->nif++) {
            w->if_cls = d[5];
            w->if_sub = d[6];
        }
        if (d[5] == 9u)
            w->hub = 1;
        w->as = d[5] == 1u && d[6] == 2u;               /* audio streaming */
        w->iface = d[2];
        w->alt = d[3];
        w->pcm = 1;                                     /* (PCM unless its AS_GENERAL says otherwise) */
        w->ch = w->sub = w->bits = w->ep = w->interval = w->sr_ctrl = w->ep_seen = 0;
        w->mps = 0;
        w->rate = 0;
    } else if (!w->as) {
        return;
    } else if (d[1] == 0x24u && l >= 7u && d[2] == 1u) {   /* AS_GENERAL: wFormatTag */
        w->pcm = d[5] == 1u && d[6] == 0u;
    } else if (d[1] == 0x24u && l >= 8u && d[2] == 2u && d[3] == 1u) {   /* FORMAT_TYPE I */
        w->ch = d[4];
        w->sub = d[5];
        w->bits = d[6];
        n = d[7];
        if (!n && l >= 14u) {                           /* a continuous range */
            if (uh_rd3(d + 8) <= 44100u && uh_rd3(d + 11) >= 44100u)
                w->rate = 44100u;
            else if (uh_rd3(d + 8) <= 48000u && uh_rd3(d + 11) >= 48000u)
                w->rate = 48000u;
        }
        for (i = 0; i < n && 8u + 3u * i + 3u <= l && 8u + 3u * i + 3u <= sizeof w->hd; i++) {
            uint32_t r = uh_rd3(d + 8u + 3u * i);
            if (r == 44100u || (r == 48000u && w->rate != 44100u))
                w->rate = r;
        }
    } else if (d[1] == 5u && l >= 7u && !w->ep_seen) {  /* the setting's first endpoint */
        w->ep_seen = 1;
        if ((d[2] & 0x80u) && (d[3] & 3u) == 1u && (d[2] & 15u)) {
            w->ep = d[2] & 15u;
            w->mps = (uint16_t)((d[4] | d[5] << 8) & 0x7FFu);
            w->interval = d[6];
        }
    } else if (d[1] == 0x25u && l >= 4u && d[2] == 1u) {   /* CS endpoint: its sampling frequency control */
        w->sr_ctrl = d[3] & 1u;
    }
}

static void uh_walk_start(uh_walk_t *w, uh_mic_t *m)
{
    *w = (uh_walk_t){.m = m};
    *m = (uh_mic_t){0};
}

/* the next n bytes of the configuration; 1 once the walk is done (a zero-length descriptor ends it) */
static int uh_walk_feed(uh_walk_t *w, const uint8_t *d, uint32_t n)
{
    uint32_t i;
    for (i = 0; i < n && !w->done; i++) {
        if (!w->pos) {
            w->len = d[i];
            if (w->len < 2u) {
                w->done = 1;
                break;
            }
        }
        if (w->pos < sizeof w->hd)
            w->hd[w->pos] = d[i];
        if (++w->pos == w->len) {
            uh_walk_one(w);
            w->pos = 0;
        }
    }
    return w->done;
}

static void uh_walk_end(uh_walk_t *w) { uh_walk_judge(w); }   /* the last alternate setting */

/* d / len: a whole configuration descriptor in memory (the host tests) */
static int uh_parse_mic(const uint8_t *d, uint32_t len, uh_mic_t *m)
{
    uh_walk_t w;
    uh_walk_start(&w, m);
    uh_walk_feed(&w, d, len);
    uh_walk_end(&w);
    return m->found;
}

/* ---------------------------------------------------- enumeration --- */
/* the product string (UTF-16LE) as ASCII capitals in uh.name (the screen's style), anything else as '?'; "" when
 * there is none */
static void uh_get_name(uint8_t addr, uint8_t idx, uint8_t mps)
{
    uint8_t b[48];
    int r, i, k = 0;
    uh.name[0] = 0;
    if (!idx)
        return;
    r = uh_ctl(addr, 0x80, 6, (uint16_t)(0x0300u | idx), 0x0409, sizeof b, b, mps);
    if (r < 4 || b[1] != 3u)
        return;
    if (r > b[0])
        r = b[0];
    for (i = 2; i + 1 < r && k < (int)sizeof uh.name - 1; i += 2) {
        uint32_t c = (uint32_t)(b[i] | b[i + 1] << 8);
        if (c >= 'a' && c <= 'z')
            c -= 'a' - 'A';
        uh.name[k++] = (char)(c >= 32u && c < 127u ? c : '?');
    }
    while (k && uh.name[k - 1] == ' ')
        k--;
    uh.name[k] = 0;
}

/* The device at address 0 (just reset): give it `addr`, read its device descriptor and configuration (into the walk:
 * *m) and its name. 0 = it answered (*hubcfg: its bConfigurationValue if it is a hub, else 0; *mps: its EP0 size),
 * -1 = it did not finish answering */
static int uh_enum(uint8_t addr, uh_mic_t *m, uint8_t *hubcfg, uint8_t *mps)
{
    uint8_t d18[18], c9[9];
    uint32_t total;
    uh_walk_t walk;
    int r;
    *hubcfg = 0;
    uh.stage = 'D';
    r = uh_ctl(0, 0x80, 6, 0x0100, 0, 8, d18, 8);       /* GET_DESCRIPTOR(device), first 8 bytes */
    if (r < 8)
        return -1;
    uh.answered = 1;
    uh.stage = 'A';
    *mps = d18[7] == 16u || d18[7] == 32u || d18[7] == 64u ? d18[7] : 8u;
    if (uh_ctl(0, 0x00, 5, addr, 0, 0, 0, *mps) < 0)    /* SET_ADDRESS */
        return -1;
    uh_wait(10);                                        /* the device settles to its new address */
    uh.stage = 'C';
    if (uh_ctl(addr, 0x80, 6, 0x0100, 0, 18, d18, *mps) < 18)
        d18[15] = 0;                                    /* (no product string then) */
    r = uh_ctl(addr, 0x80, 6, 0x0200, 0, 9, c9, *mps);
    if (r < 9)
        return -1;
    total = (uint32_t)(c9[2] | c9[3] << 8);             /* the whole configuration, walked as it arrives */
    uh_walk_start(&walk, m);
    uh.stage = 'W';
    if (total > 9u && uh_xfer(addr, 0x80, 6, 0x0200, 0, (uint16_t)total, 0, &walk, *mps) < 9)
        return -1;
    uh_walk_end(&walk);
    uh.cls[0] = d18[4];
    uh.cls[1] = walk.if_cls;
    uh.cls[2] = walk.if_sub;
    if (d18[4] == 9u || walk.hub) {
        *hubcfg = c9[5] ? c9[5] : 1u;
        uh.stage = 'H';
        return 0;
    }
    uh_get_name(addr, d18[15], *mps);
    return 0;
}

/* The enumerated device at `addr`: if it has a usable microphone input, the stream on and the rate asked for.
 * 1 = ready (*m), 0 = not usable (uh.why says why), -1 = it stopped answering */
static int uh_take(uint8_t addr, uh_mic_t *m, uint8_t mps)
{
    uint8_t rate[3];
    if (!m->found) {
        uh.stage = 'N';
        uh.why = m->audio ? UH_MSG_FORMAT : UH_MSG_NOAUDIO;
        return 0;
    }
    uh.stage = 'S';
    if (uh_ctl(addr, 0x00, 9, m->cfg, 0, 0, 0, mps) < 0)          /* SET_CONFIGURATION */
        return -1;
    if (uh_ctl(addr, 0x01, 11, m->alt, m->iface, 0, 0, mps) < 0)  /* SET_INTERFACE: the stream on */
        return -1;
    uh.stage = 'R';
    if (m->sr_ctrl) {                                   /* SET_CUR sampling frequency, then read it back */
        rate[0] = (uint8_t)m->rate;
        rate[1] = (uint8_t)(m->rate >> 8);
        rate[2] = (uint8_t)(m->rate >> 16);
        if (uh_ctl(addr, 0x22, 0x01, 0x0100, (uint16_t)(0x80u | m->ep), 3, rate, mps) >= 0 &&
            uh_ctl(addr, 0xA2, 0x81, 0x0100, (uint16_t)(0x80u | m->ep), 3, rate, mps) == 3) {
            uint32_t got = uh_rd3(rate);
            if (got >= 8000u && got <= 48000u)
                m->rate = got;                          /* what it runs at (the resampler follows either way) */
        }
    }
    uh.dev = addr;
    uh.stage = 'K';
    return 1;
}

/* ---------------------------------------------------------- the hub --- */
/* Configure and power the hub on the port (ChoralRoot's uh_hub_probe, one level). 0 = ready, -1 = it did not answer */
static int uh_hub_init(uint8_t cfg, uint8_t mps)
{
    uint8_t b[16], p;                                   /* (the hub descriptor: 9 bytes with <= 7 ports) */
    uint32_t good;
    if (uh_ctl(UH_ADDR, 0x00, 9, cfg, 0, 0, 0, mps) < 0)
        return -1;
    if (uh_ctl(UH_ADDR, 0xA0, 6, 0x2900, 0, 9, b, mps) < 7)   /* hub descriptor */
        return -1;
    uh.hub = 1;
    uh.hub_mps = mps;
    uh.hub_ports = b[2] > UH_HUB_PORTS ? UH_HUB_PORTS : b[2];
    good = (uint32_t)b[5] * 2u;                         /* bPwrOn2PwrGood, in 2 ms */
    for (p = 1; p <= uh.hub_ports; p++)
        uh_ctl(UH_ADDR, 0x23, 3, 8, p, 0, 0, mps);      /* SET_FEATURE(PORT_POWER) */
    uh_wait((good < 100u ? 100u : good) + 100u);        /* power good, then the devices announce themselves */
    return 0;
}

/* One hub port: its status read and its change acknowledged; a device there reset and enumerated, a microphone
 * taken. 1 = ready (*m), 0 = nothing usable there (uh.why says why, when something is there), -1 = no answer */
static int uh_hub_port(uint8_t p, uh_mic_t *m)
{
    uint8_t b[4], cfg, mps, hm = uh.hub_mps;
    uint32_t t;
    if (uh_ctl(UH_ADDR, 0xA3, 0, 0, p, 4, b, hm) < 4)   /* GET_STATUS(port) */
        return -1;
    if (b[2] & 1u)
        uh_ctl(UH_ADDR, 0x23, 1, 16, p, 0, 0, hm);      /* CLEAR_FEATURE(C_PORT_CONNECTION) */
    if (!(b[0] & 1u))
        return 0;                                       /* nothing there */
    if (b[1] & 0x02u) {                                 /* low speed: not supported */
        uh.why = UH_MSG_LOW;
        return 0;
    }
    if (uh_ctl(UH_ADDR, 0x23, 3, 4, p, 0, 0, hm) < 0)   /* SET_FEATURE(PORT_RESET) */
        return -1;
    t = fm1_ms;
    for (;;) {
        if (uh_ctl(UH_ADDR, 0xA3, 0, 0, p, 4, b, hm) >= 4 && (b[2] & 0x10u))   /* C_PORT_RESET */
            break;
        if (fm1_ms - t > 500u)
            return -1;
        uh_wait(10);
    }
    uh_ctl(UH_ADDR, 0x23, 1, 20, p, 0, 0, hm);          /* CLEAR_FEATURE(C_PORT_RESET) */
    if (uh_ctl(UH_ADDR, 0xA3, 0, 0, p, 4, b, hm) < 4 || !(b[0] & 0x02u))   /* enabled? */
        return -1;
    uh_wait(20);                                        /* reset recovery */
    if (uh_enum(UH_DEV_ADDR, m, &cfg, &mps) < 0)
        return -1;
    if (cfg) {                                          /* a hub behind the hub */
        uh.why = UH_MSG_HUB;
        return 0;
    }
    return uh_take(UH_DEV_ADDR, m, mps);
}

/* every port of the hub until a microphone is ready: 1 (*m), else 0 with uh.why (UH_MSG_EMPTY: nothing on them) */
static int uh_hub_scan(uh_mic_t *m)
{
    uint8_t p, fail = 0;
    int r;
    uh.why = 0;
    for (p = 1; p <= uh.hub_ports; p++) {
        r = uh_hub_port(p, m);
        if (r > 0)
            return 1;
        fail |= r < 0;
    }
    if (!uh.why)
        uh.why = fail ? UH_MSG_NOANSWER : UH_MSG_EMPTY;
    return 0;
}

/* the hub while it has no microphone (main loop, twice a second): a port whose connection changed to a device
 * starts a scan. 1 = a microphone is ready (*m), 0 = something was plugged in and is not usable (uh.why), -1 = no
 * device came */
static int uh_hub_poll(uh_mic_t *m)
{
    uint8_t b[4], p, plugged = 0;
    for (p = 1; p <= uh.hub_ports; p++) {
        if (uh_ctl(UH_ADDR, 0xA3, 0, 0, p, 4, b, uh.hub_mps) < 4)
            return -1;                                  /* (the hub gone: the line tells the main loop) */
        if (b[2] & 1u) {
            uh_ctl(UH_ADDR, 0x23, 1, 16, p, 0, 0, uh.hub_mps);
            plugged |= b[0] & 1u;
        }
    }
    if (!plugged)
        return -1;
    return uh_hub_scan(m);
}

/* Host EP4 asks the microphone's endpoint for a packet each frame (bInterval) */
static void uh_start_ep(const uh_mic_t *m)
{
    uh.ep = m->ep;
    uh.ch = m->ch;
    uh.rate = m->rate;
    sie_wr(S_FADDR, uh.dev);
    fm1_usb_ep4_rxbuf(uh_rx);
    sie_wr(S_INDEX, 4);
    sie_wr(S_RXMAXP, 0xFF);                             /* AC79 USB0's DMA maximum, as everywhere in this driver */
    sie_wr(S_RXCSR1, 0x90);                             /* ClrDataTog | FlushFIFO */
    sie_wr(S_RXCSR2, 0);
    sie_wr(S_RXTYPE, (uint32_t)(1u << 4 | m->ep));      /* protocol 1: isochronous; the target endpoint */
    sie_wr(S_RXINTERVAL, m->interval);
    fm1_usb_ep_enable(1u << 4);
    uh.quiet = 0;
    uh.fault = 0;
    uh.starts++;
    RING_PUBLISH();
    uh.run = 1;
    sie_wr(S_RXCSR1, 0x20u);                            /* ReqPkt: the first IN */
}

static void uh_session_end(void)
{
    uh.run = 0;
    RING_PUBLISH();
}

/* the controller's port as a host with nothing attached yet */
static void uh_host_up(void)
{
    usb.timeouts = 0;
    fm1_usb_reset();
    uh_wait(25);
    fm1_usb_host_attach(ep0buf);
    uh_wait(25);
    sie_wr(S_INTRUSBE, 0);
    sie_wr(S_INTRTX1E, 0);
    sie_wr(S_INTRTX2E, 0);
    sie_wr(S_INTRRX1E, 0);
    sie_wr(S_INTRRX2E, 0);
    fm1_usb_ep_enable(0x1Fu);
    sie_wr(S_FADDR, 0);
    sie_wr(S_DEVCTL, 0x03u);                            /* session + host request */
    uh.seen = 0;
    uh.line_idle = 0;
}

/* host -> device: undo what host mode wrote and the device driver never writes, before the port is switched off
 * (ChoralRoot 3y262: the SIE's reset line alone may not clear the OTG block, and a computer then saw nothing) */
static void uh_host_down(void)
{
    sie_wr(S_DEVCTL, 0);
    sie_wr(S_INDEX, 4);
    sie_wr(S_RXTYPE, 0);
    sie_wr(S_RXINTERVAL, 0);
    sie_wr(S_RXCSR1, 0x10u);                            /* (flush: nothing of the device's left in the FIFO) */
    sie_wr(S_INDEX, 0);
    sie_wr(S_FADDR, 0);
    sie_wr(S_POWER, 0);
}

/* a device is on the line: reset the bus and set up its microphone (on the port, or on a hub's port) */
static void uh_connect(void)
{
    uh_mic_t m;
    uint32_t t;
    uint8_t hubcfg = 0, mps = 8;
    int r = -1;
    uh.name[0] = 0;
    uh.hub = 0;
    uh.why = 0;
    uh.tried = 1;
    if (sie_rd(S_DEVCTL) & 0x20u) {                     /* low speed (LSDev, bit 5) */
        uh.why = uh.msg = UH_MSG_LOW;
        return;
    }
    for (t = 0; t < UH_ROOT_TRIES; t++) {               /* a device that does not answer gets a longer recovery */
        sie_wr(S_POWER, 0x08u);                         /* bus reset (>= 50 ms, USB 2.0 TDRSTR) */
        uh_wait(50);
        sie_wr(S_POWER, 0);
        uh_wait(100u << t);                             /* 100, 200, 400, 800 ms */
        uh.answered = 0;
        if ((r = uh_enum(UH_ADDR, &m, &hubcfg, &mps)) >= 0 || uh.answered)
            break;
    }
    if (r >= 0) {
        if (!hubcfg)
            r = uh_take(UH_ADDR, &m, mps);
        else if ((r = uh_hub_init(hubcfg, mps)) >= 0)
            r = uh_hub_scan(&m);
        uh.hub_poll_ms = fm1_ms;
    }
    if (r > 0) {
        uh_start_ep(&m);
        uh.msg = UH_MSG_MIC;
        uh.tried = 0;
        return;
    }
    if (r < 0)
        uh.why = UH_MSG_NOANSWER;
    if (uh.why != UH_MSG_EMPTY || uh.msg != UH_MSG_LOST)   /* (a microphone pulled from the hub: MIC GONE says it) */
        uh.msg = uh.why;
}

/* Main loop (usb.c usb_retry). uh.want switches the port; as a host this finds and keeps a microphone. */
static void uh_task(uint32_t now)
{
    if (uh.want != uh.on) {
        uh_session_end();
        uh.fault = 0;
        uh.tried = 0;
        if (uh.want) {
            usb.up = 0;                                 /* TIMER5 leaves the device's SIE */
            RING_PUBLISH();
            usb.config = 0;
            usb.suspended = 0;
            usb.sx_on = 0;
#if FELUCCA_UAC
            uac_stream(0);
#endif
#if FELUCCA_UAC_OUT
            uaco.alt = 0;
#endif
            fm1_usb_off();
            uh.on = 1;
            uh_host_up();
            uh.retry_ms = now;
            uh.line_ms = now;
            uh.line_said = 0;
            uh.name[0] = 0;
            uh.msg = UH_MSG_ON;
        } else {
            uh.on = 0;
            uh_host_down();
            fm1_usb_off();
            usb_retry_t = now;                          /* usb_retry makes the port a device a second later: off the
                                                         * bus that long, a computer sees a clean attach */
            uh.name[0] = 0;
            uh.msg = UH_MSG_OFF;
        }
        return;
    }
    if (!uh.on)
        return;
    if (uh.fault) {                                     /* unplugged, or the microphone stopped (TIMER5 cleared run) */
        uh_session_end();
        uh.fault = 0;
        uh_host_up();
        uh.retry_ms = now + 500u;
        uh.line_ms = now;
        uh.line_said = 1;
        uh.msg = UH_MSG_LOST;
        return;
    }
    if (uh.run)
        return;
    if ((int32_t)(now - uh.t_ms) < 20 || (int32_t)(now - uh.retry_ms) < 0)
        return;
    uh.t_ms = now;
    if (!fm1_usb_line()) {                              /* nothing pulls D+ or D- up: nothing attached (or unpowered) */
        uh.seen = 0;
        if (!uh.line_said && (uint32_t)(now - uh.line_ms) >= UH_NOLINE_MS) {
            uh.line_said = 1;
            uh.msg = UH_MSG_NOLINE;
        }
        if (uh.line_idle < 5u && ++uh.line_idle == 5u) {   /* 100 ms gone: a replug is a new attach */
            uh.tried = 0;
            uh.name[0] = 0;
        }
        return;
    }
    uh.line_idle = 0;
    uh.line_said = 1;
    if (uh.tried) {                                     /* a device that failed waits for its unplug; a hub is read */
        uh_mic_t m;
        if (uh.hub && (uint32_t)(now - uh.hub_poll_ms) >= UH_HUB_POLL_MS) {
            uh.hub_poll_ms = now;
            int r = uh_hub_poll(&m);
            if (r > 0) {
                uh_start_ep(&m);
                uh.msg = UH_MSG_MIC;
                uh.tried = 0;
            } else if (!r) {
                uh.msg = uh.why;                        /* something plugged in that is not usable (said once: the
                                                         * next poll finds no change) */
            }
        }
        return;
    }
    if (uh.seen < 5u) {                                 /* 100 ms of a steady line before the bus reset */
        uh.seen++;
        return;
    }
    uh.seen = 0;
    uh_connect();
}

/* ------------------------------------------------------ TIMER5 ISR --- */
static void uh_fail(void)
{
    uh.run = 0;
    uh.fault = 1;
}

/* usb_poll (2 kHz) and usb_audio_nested (in the render): one packet at most, to the app */
static __attribute__((noinline)) void uh_poll(void)
{
    uint32_t csr, n, frames, i;
    if (!uh.run)
        return;
    if (!fm1_usb_line()) {
        /* EOP also drives SE0 briefly: 8 ms of idle samples, not one sample during a packet */
        if (++uh.line_idle >= 16u)
            uh_fail();
        return;
    }
    uh.line_idle = 0;
    sie_wr(S_INDEX, 4);
    csr = sie_rd(S_RXCSR1);
    if (csr & 0x40u) {                                  /* RxStall: the endpoint is gone */
        uh_fail();
        return;
    }
    if (csr & 0x01u) {                                  /* a packet is in uh_rx */
        n = sie_rd(S_RXCOUNT1) | (sie_rd(S_RXCOUNT2) << 8);
        if (n > sizeof uh_rx / (3u - uh.ch))            /* (never with the endpoint's own size: uh_walk_judge) */
            n = sizeof uh_rx / (3u - uh.ch), uh.bad++;
        fm1_usb_rx_sync();
        frames = n / (2u * uh.ch);
        if (frames) {
            if (uh.ch == 1u) {                          /* mono: the same sample on both sides, back to front in
                                                         * place (frame i's pair lands at or above sample i) */
                int16_t *s = (int16_t *)uh_rx;
                for (i = frames; i-- > 0;) {
                    int16_t v = s[i];
                    s[2u * i] = v;
                    s[2u * i + 1u] = v;
                }
            }
            uac_out_packet((const int16_t *)uh_rx, frames);
        }
        uh.pkts++;
        uh.quiet = 0;
        sie_wr(S_RXCSR1, 0x10u);                        /* release the packet */
        sie_wr(S_RXCSR1, 0x20u);                        /* and ask for the next */
        return;
    }
    if (++uh.quiet >= UH_QUIET_POLLS) {                 /* answering nothing for 200 ms */
        uh_fail();
        return;
    }
    if (csr & 0x0Cu) {                                  /* Error / DataError (a lost or damaged packet): ask again */
        uh.errors++;
        sie_wr(S_RXCSR1, 0x20u);
        return;
    }
    if (!(csr & 0x20u))                                 /* nothing pending: ask */
        sie_wr(S_RXCSR1, 0x20u);
}

/* ------------------------------------------------------ the app's view --- */
static void usbh_want(uint32_t on) { uh.want = (uint8_t)(on != 0); }
static uint32_t usbh_state(void)
{
    return !uh.on ? UH_ST_OFF : uh.run ? UH_ST_STREAM : uh.tried && uh.why != UH_MSG_EMPTY ? UH_ST_FAILED
                                                                                          : UH_ST_LOOKING;
}
static uint32_t usbh_why(void) { return uh.why; }       /* why a search found no microphone (UH_ST_FAILED) */
static uint32_t usbh_msg_take(void)
{
    uint32_t m = uh.msg;
    uh.msg = UH_MSG_NONE;
    return m;
}
#endif /* FELUCCA_UAC_HOST */
