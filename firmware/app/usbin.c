/* SPDX-License-Identifier: GPL-3.0-only
 * Copyright (C) 2026 R. Luke DuBois */
/* The USB audio input (docs/SPEC.md "Sound", "Latency measurement"): the receive ring between the USB side and the
 * audio ISR, the stream's state and counters, and the latency ping's detector. In v0.1's skeleton nothing on the
 * target feeds the ring yet (RX_USB 0: the isochronous OUT endpoint is milestone M1, the packets M2); on the host
 * platform (the host tests, the browser emulator) a simulated host does, through the same rx_packet the USB side
 * will call, so everything after it (priming, underruns, overruns, meters, the latency loop) runs and is tested now.
 *
 * Who runs what: rx_packet is the producer (the USB poll in the TIMER5 ISR from M2; the simulation at the start of
 * the audio ISR on the host); rx_block is the consumer, in the audio ISR. The USB poll never runs inside the audio
 * ISR (main.c: TIMER5's scan nests into it, the USB poll waits until it ends), so the consumer may also reset the
 * producer's counters. The producer writes the frames, then w; the consumer reads w, then the frames. */
#ifndef RX_USB
#define RX_USB 0                 /* 1 once usb.c has the audio OUT endpoint (M1): until then the state reads OFF */
#endif
#define RX_N 1024u               /* ring, frames (16-bit L | R << 16), a power of two: 23 ms, far more than the band */
#define RX_TARGET 96u            /* frames held before the output starts reading (2.2 ms): two packets and some; the
                                  * clock correction (M3) keeps the fill around here, the FM-1's share of the latency */
#define RX_MAXP 64u              /* frames in the largest packet a host may send (44.1 kHz: 44 or 45, +-1 for drift) */
#define RX_QUIET (FS / 50u)      /* 20 ms without a packet: the stream has stopped */
#define RX_FADE 8                /* fade steps per frame (of 256): 32 frames, 0.7 ms, at a start, an underrun, a stop */
#define PING_N 4u                /* the ping: four full-scale samples of alternating sign (a burst at Nyquist) */
#define PING_AMP 30000
#define DET_STEP 20000           /* a step between two received samples this big, three times in a row with
                                  * alternating sign, is the ping (music does not do that; a host volume more than
                                  * ~3 dB down hides it) */
#define PING_TIMEOUT FS          /* 1 s without the ping coming back: a timeout */

enum { LS_NONE, LS_WAIT, LS_OK, LS_TIMEOUT };            /* the latency status, for the screen */
enum { ST_OFF, ST_IDLE, ST_STREAM, ST_SIM };              /* the stream's state, for the screen */

static uint32_t rx_ring[RX_N] __attribute__((section(".pool")));   /* 4 KB; zero at boot (silence), as everything
                                                                     * in the pool */

static struct {
    volatile uint32_t w;         /* producer: frames written (wraps) */
    volatile uint32_t r;         /* consumer: frames read */
    volatile uint32_t pkts, overruns, bad, in_frames;   /* producer's counters (in_frames: since the stream began) */
    /* the consumer's (audio ISR) */
    uint8_t streaming, primed, starved;   /* starved: the ring ran empty; an underrun if packets come back before
                                          * the stream reads stopped (a gap), not if they do not (the host stopped) */
    uint32_t seen_pkts, quiet;
    int32_t fade, last_l, last_r;
    volatile uint32_t underruns, fill_now, fill_min, fill_max, fill_avg_q4, elapsed;   /* elapsed: frames of the stream */
    /* the latency ping */
    volatile uint8_t ping_req;   /* main loop -> ISR: send one ping (taken when none is out) */
    uint8_t ping_pos;            /* PING_N: not sending */
    int8_t det_sign;
    uint8_t det_run;
    int32_t det_prev;
    uint32_t ping_t;             /* the frame the ping's first sample left in */
    volatile uint8_t lat_status; /* LS_* */
    volatile uint32_t lat_last, lat_min, lat_max, lat_sum, lat_count, timeouts;   /* frames */
} rx = {.ping_pos = PING_N};

/* ------------------------------------------------------------ producer --- */
/* one packet of interleaved 16-bit L R frames; a packet that does not fit is dropped whole (an overrun) */
static void rx_packet(const int16_t *lr, uint32_t frames)
{
    uint32_t w = rx.w, i;
    if (!frames || frames > RX_MAXP) {
        rx.bad++;
        return;
    }
    if (RX_N - (w - rx.r) < frames) {            /* (a stale r only makes the space look smaller: safe) */
        rx.overruns++;
        return;
    }
    for (i = 0; i < frames; i++)
        rx_ring[(w + i) & (RX_N - 1u)] = (uint16_t)lr[2u * i] | (uint32_t)(uint16_t)lr[2u * i + 1u] << 16;
    rx.in_frames += frames;
    rx.pkts++;
    rx.w = w + frames;
}

/* ------------------------------------------------------------ consumer --- */
static __attribute__((noinline)) void rx_reset_counters(void)   /* EDIT (via snd.reset_req): counters and latency */
{
    rx.underruns = rx.overruns = rx.bad = 0;
    rx.fill_min = 0xFFFFFFFFu;
    rx.fill_max = 0;
    rx.lat_last = rx.lat_min = rx.lat_max = rx.lat_sum = rx.lat_count = rx.timeouts = 0;
    if (rx.lat_status != LS_WAIT)
        rx.lat_status = LS_NONE;
}

static __attribute__((noinline)) void rx_stream_edge(int start)
{
    if (start) {                                 /* the first packet after a quiet: prime again, a fresh uptime */
        rx.streaming = 1;
        rx.primed = 0;
        rx.elapsed = 0;
        rx.in_frames = rx.w - rx.r;
        rx.fill_min = 0xFFFFFFFFu;
        rx.fill_max = 0;
    } else {                                     /* the host stopped: what is left is dropped (it fades out) */
        rx.streaming = 0;
        rx.primed = 0;
        rx.starved = 0;
        rx.r = rx.w;
    }
}

static __attribute__((noinline)) void rx_ping_found(uint32_t t)
{
    uint32_t lat = t - (PING_N - 1u) - rx.ping_t;   /* from the ping's first sample out to its first sample back */
    rx.lat_last = lat;
    rx.lat_min = !rx.lat_count || lat < rx.lat_min ? lat : rx.lat_min;
    rx.lat_max = lat > rx.lat_max ? lat : rx.lat_max;
    rx.lat_sum += lat;
    rx.lat_count++;
    rx.lat_status = LS_OK;
    rx.det_run = 0;
}

/* n frames of the received stream, raw (before the input mode and gain), into in[2i] L / in[2i + 1] R; t0 is the
 * frame counter at the block's first frame (the ping's clock) */
static void rx_block(int32_t *in, uint32_t n, uint32_t t0)
{
    uint32_t i, fill;
    if (rx.pkts != rx.seen_pkts) {
        rx.seen_pkts = rx.pkts;
        rx.quiet = 0;
        if (!rx.streaming)
            rx_stream_edge(1);
        else if (rx.starved) {                   /* packets again after the ring ran dry: that was a gap */
            rx.starved = 0;
            rx.underruns++;
        }
    } else if (rx.streaming && (rx.quiet += n) > RX_QUIET)
        rx_stream_edge(0);
    fill = rx.w - rx.r;
    if (rx.streaming && !rx.primed && fill >= RX_TARGET)
        rx.primed = 1;
    if (rx.primed) {                             /* the fill at a block's start: the low point of the saw tooth */
        rx.fill_min = fill < rx.fill_min ? fill : rx.fill_min;
        rx.fill_max = fill > rx.fill_max ? fill : rx.fill_max;
    }
    if (rx.streaming)
        rx.elapsed += n;
    for (i = 0; i < n; i++) {
        int32_t l, r;
        if (rx.primed && rx.r != rx.w) {
            uint32_t f = rx_ring[rx.r & (RX_N - 1u)];
            rx.r = rx.r + 1u;
            l = rx.last_l = (int16_t)f;
            r = rx.last_r = (int16_t)(f >> 16);
            rx.fade = rx.fade < 256 - RX_FADE ? rx.fade + RX_FADE : 256;
        } else {                                 /* nothing to play: the last frame fades to silence (no click) */
            if (rx.primed) {
                rx.primed = 0;                   /* ran dry: prime to RX_TARGET again before playing; counted as an
                                                  * underrun when the next packet comes (rx_block's start) */
                rx.starved = 1;
            }
            l = rx.last_l;
            r = rx.last_r;
            rx.fade = rx.fade > RX_FADE ? rx.fade - RX_FADE : 0;
            if (!rx.fade)
                rx.last_l = rx.last_r = 0;
        }
        in[2u * i] = l * rx.fade >> 8;
        in[2u * i + 1u] = r * rx.fade >> 8;
        if (rx.lat_status == LS_WAIT && rx.primed) {   /* the ping detector, on the raw left channel */
            int32_t d = l - rx.det_prev;
            if ((d > DET_STEP && rx.det_sign <= 0) || (d < -DET_STEP && rx.det_sign >= 0)) {
                rx.det_sign = d > 0 ? 1 : -1;
                if (++rx.det_run >= PING_N - 1u)
                    rx_ping_found(t0 + i);
            } else {
                rx.det_run = 0;
                rx.det_sign = 0;
            }
            rx.det_prev = l;
        }
    }
    fill = rx.w - rx.r;
    rx.fill_now = fill;
    if (rx.primed)                               /* the mean fill (Q4, ~1/32 per block: ~23 ms) */
        rx.fill_avg_q4 = (uint32_t)((int32_t)rx.fill_avg_q4 + (((int32_t)(fill << 4) - (int32_t)rx.fill_avg_q4) >> 5));
    if (rx.lat_status == LS_WAIT && t0 + n - rx.ping_t > PING_TIMEOUT) {
        rx.lat_status = LS_TIMEOUT;
        rx.timeouts++;
    }
}

/* the ping into the stream that goes to the host: called per frame by the mix (sound.c) with the synth's sample;
 * returns what leaves for the host. A request is taken when no ping is out (one at a time). */
static inline int32_t rx_ping_tap(int32_t s, uint32_t t)
{
    if (rx.ping_pos < PING_N) {
        s = rx.ping_pos & 1u ? -PING_AMP : PING_AMP;
        rx.ping_pos++;
    } else if (rx.ping_req && rx.lat_status != LS_WAIT) {
        rx.ping_req = 0;
        rx.ping_t = t;
        rx.ping_pos = 1;
        rx.lat_status = LS_WAIT;
        rx.det_run = 0;
        rx.det_sign = 0;
        s = PING_AMP;
    }
    return s;
}

/* ------------------------------------------------------- the simulated host (host platform only) --- */
#if FM1_HOST
/* A computer streaming to the FM-1, for the host tests and the browser emulator: one packet per 1 ms of its own
 * clock (44 or 45 frames, the 44.1 pattern, offset by ppm to play a drifting clock), carrying a test signal (a
 * 110 Hz buzz, its level rising and falling twice a second: a stand-in modulator) plus, as the latency test asks of
 * the real host, what the FM-1 sent it, looped back after SIM_LOOP frames of its own buffering. */
#define SIM_LOOP 256u            /* the simulated host's loopback delay, frames (5.8 ms) */
#define SIM_N 1024u
static uint32_t sim_back[SIM_N];  /* what the FM-1 sent the host (its UAC IN stream), 16-bit L | R << 16 */
static struct {
    uint8_t on, signal, loop;    /* streaming at all, the test signal in it, the loopback in it */
    int32_t ppm;                 /* the host's clock against the FM-1's */
    uint32_t t_acc, f_acc, ph, am, bw, br;
} sim = {1, 1, 1};

static void sim_block(uint32_t n)                /* start of app_audio: the packets due in these n frames */
{
    int16_t pkt[2u * RX_MAXP];
    if (!sim.on)
        return;
    sim.t_acc += n * 1000u;
    while (sim.t_acc >= (uint32_t)FS) {
        uint32_t i, frames;
        sim.t_acc -= FS;
        sim.f_acc += (uint32_t)((int32_t)FS + (int32_t)((int64_t)FS * sim.ppm / 1000000));
        frames = sim.f_acc / 1000u;
        sim.f_acc %= 1000u;
        if (frames > RX_MAXP)
            frames = RX_MAXP;
        if (sim.bw - sim.br > SIM_N - RX_MAXP || sim.bw - sim.br < SIM_LOOP)
            sim.br = sim.bw - SIM_LOOP;          /* (the host's loopback buffer: SIM_LOOP behind what arrived) */
        for (i = 0; i < frames; i++) {
            int32_t s = 0, l, r, a;
            if (sim.signal) {
                sim.ph += 10727426u;             /* 110 Hz (2^32 x 110 / FS) */
                sim.am += 194783u;               /* 2 Hz */
                a = (int32_t)(sim.am >> 17) - 16384;
                a = a < 0 ? -a : a;              /* 0 .. 16384 .. 0 */
                s = ((int32_t)(sim.ph >> 16) - 32768) * a >> 16;   /* ~ -6 dB at its loudest */
            }
            l = r = s;
            if (sim.loop) {
                uint32_t b = sim_back[sim.br++ & (SIM_N - 1u)];
                l += (int16_t)b;
                r += (int16_t)(b >> 16);
            }
            pkt[2u * i] = (int16_t)clampi(l, -32768, 32767);
            pkt[2u * i + 1u] = (int16_t)clampi(r, -32768, 32767);
        }
        rx_packet(pkt, frames);
    }
}

#ifdef __EMSCRIPTEN__
/* the browser emulator's switch (web/emu/emu_test.mjs: off for its silence checks); the page starts with it on */
__attribute__((used, visibility("default"))) void web_sim(uint32_t on) { sim.on = (uint8_t)(on != 0); }
#endif

static void sim_sent(int32_t l, int32_t r)      /* one frame the FM-1 sends the host */
{
    sim_back[sim.bw++ & (SIM_N - 1u)] = (uint16_t)l | (uint32_t)(uint16_t)r << 16;
}
#endif

static uint32_t rx_state(void)
{
#if FM1_HOST
    if (sim.on)
        return rx.streaming ? ST_SIM : ST_IDLE;
#endif
    if (!RX_USB)
        return ST_OFF;
    return rx.streaming ? ST_STREAM : ST_IDLE;
}
