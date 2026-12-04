/* SPDX-License-Identifier: GPL-3.0-only
 * Copyright (C) 2026 R. Luke DuBois */
/* The audio from the host (docs/SPEC.md "Audio path"): the receive ring between USB and the audio ISR, the
 * stream's state and counters, and a small resampler that follows the host's clock.
 *
 * Who runs what: uac_out_packet is the producer (usb.c calls it from the TIMER5 ISR with each packet, also nested
 * inside the audio ISR's render: main.c usb_audio_nested; on the host platform the simulated host calls it at the
 * start of the audio ISR); rx_block is the consumer, in the audio ISR. One writer each: the producer writes the frames,
 * then w, and its own counters (never reset: the screen counts from a baseline; a new stream's mark goes to it as a
 * request); the consumer reads w, then the frames, and writes r.
 *
 * The clocks: the host sends 44,100 frames a second by its own clock (an adaptive sink: no feedback endpoint); the
 * FM-1's I2S runs at about 44,117.6 Hz (audio.c DAC_TICKS), ~400 ppm faster. Played one for one the ring would run
 * dry every few seconds. So the consumer reads the ring at a rate `step` (input frames per output frame, Q16) by
 * linear interpolation, steered by a PI loop on the ring's fill at the start of each half buffer (when the render's
 * 128 frames are about to be taken): the fill settles at RX_TARGET, the step at the clocks' ratio (~65510 on a
 * unit). Near 1:1 the interpolation is close to transparent, not bit-exact. */
#define RX_N 1024u               /* ring, frames (16-bit L | R << 16), a power of two: 23 ms */
#define RX_TARGET 256u           /* the fill when a half buffer starts: its 128 frames, then room for a packet or two
                                  * (45 frames each) arriving late; the fill at a half's start swings +-66 frames with
                                  * the packets' phase. The FM-1's share of the latency: ~4.3 ms on average (tunable:
                                  * 192 measured clean in the simulation, with 22 frames to spare) */
#define RX_MAXP 64u              /* frames in the largest packet taken (44.1 kHz: 44 or 45) */
#define RX_QUIET (FS / 50u)      /* 20 ms without a packet: the stream has stopped */
#define RX_FADE 8                /* fade steps per frame (of 256): 32 frames, 0.7 ms, at a start, an underrun, a stop */
#define STEP_ONE 65536
#define STEP_MAX 655             /* the step stays within 1 % of 1:1 (the clocks differ by ~0.04 %) */
#define KP 2                     /* step units per frame of fill error: alone it settles in ~0.7 s */
#define KI_SHIFT 8               /* the integral (per half): with KP a damping of ~0.7, a period of ~6 s */

enum { ST_OFF, ST_IDLE, ST_STREAM, ST_SIM };              /* the stream's state, for the screen */
static uint8_t rx_midi_only;     /* HOME at power-on (ui.c): the audio device not presented, until the next power-on */

static uint32_t rx_ring[RX_N] __attribute__((section(".pool")));   /* 4 KB; zero at boot, as all of the pool */

static struct {
    volatile uint32_t w;         /* producer: frames written (wraps) */
    volatile uint32_t r;         /* consumer: frames read */
    volatile uint32_t pkts, overruns, bad, in_frames;   /* the producer's (in_frames: since the stream began) */
    /* the consumer's (audio ISR) */
    uint8_t streaming, primed, starved;   /* starved: the ring ran dry; an underrun if packets come back before the
                                           * stream reads stopped (a gap), not if they do not (the host stopped) */
    uint32_t seen_pkts, quiet;
    int32_t fade, out_l, out_r;  /* the fade (of 256) and the last frame played (an underrun fades it out) */
    int32_t a_l, a_r, b_l, b_r;  /* the two input frames the resampler is between */
    uint32_t frac;               /* the position between them, Q16 */
    int32_t integ;
    volatile int32_t step;       /* input frames per output frame, Q16 */
    volatile int32_t center;     /* the step the loop steers around: 1:1 for 44.1 kHz, ~1.088 for a 48 kHz microphone
                                  * (main loop: mic_frame) */
    volatile uint32_t underruns, fill_now, fill_min, fill_max, fill_avg_q4, elapsed;   /* elapsed: frames played */
    volatile uint8_t reset_req;  /* main loop -> ISR: the counters to zero (EDIT) */
    volatile uint8_t prod_mark;  /* consumer -> producer: in_frames from now (a new stream) */
} rx = {.step = STEP_ONE, .center = STEP_ONE};

/* ------------------------------------------------------------ producer --- */
/* one packet of interleaved 16-bit L R frames (little-endian, as USB carries them); a packet that does not fit is
 * dropped whole (an overrun) */
static void uac_out_packet(const int16_t *lr, uint32_t frames)
{
    uint32_t w = rx.w, i;
    if (rx.prod_mark) {
        rx.prod_mark = 0;
        rx.in_frames = w - rx.r;
    }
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
static __attribute__((noinline)) void rx_reset_counters(void)
{
    rx.underruns = 0;                            /* (overruns, bad: the producer's; the screen counts them from a
                                                  * baseline EDIT takes, ui.c drops) */
    rx.fill_min = 0xFFFFFFFFu;
    rx.fill_max = 0;
}

static __attribute__((noinline)) void rx_stream_edge(int start)
{
    if (start) {                                 /* the first packet after a quiet: prime again, a fresh uptime */
        rx.streaming = 1;
        rx.primed = 0;
        rx.starved = 0;
        rx.elapsed = 0;
        rx.prod_mark = 1;
        rx.fill_min = 0xFFFFFFFFu;
        rx.fill_max = 0;
    } else {                                     /* the host stopped: what is left is dropped (it fades out) */
        rx.streaming = 0;
        rx.primed = 0;
        rx.starved = 0;
        rx.r = rx.w;
    }
}

static inline int rx_pop(int32_t *l, int32_t *r)
{
    uint32_t f;
    if (rx.r == rx.w)
        return 0;
    f = rx_ring[rx.r & (RX_N - 1u)];
    rx.r = rx.r + 1u;
    *l = (int16_t)f;
    *r = (int16_t)(f >> 16);
    return 1;
}

static __attribute__((noinline)) void rx_prime(void)   /* the fill reached the target: start between two frames */
{
    rx.primed = 1;
    rx_pop(&rx.a_l, &rx.a_r);
    rx_pop(&rx.b_l, &rx.b_r);
    rx.frac = 0;
}

static __attribute__((noinline)) void rx_steer(uint32_t fill)   /* a half's start: the PI loop on the fill */
{
    int32_t err, s;
    rx.fill_avg_q4 = rx.fill_avg_q4 ? (uint32_t)((int32_t)rx.fill_avg_q4 +
                                                (((int32_t)(fill << 4) - (int32_t)rx.fill_avg_q4) >> 4))
                                    : fill << 4;
    err = (int32_t)(rx.fill_avg_q4 >> 4) - (int32_t)RX_TARGET;
    rx.integ += err;
    if (rx.integ > STEP_MAX << KI_SHIFT)
        rx.integ = STEP_MAX << KI_SHIFT;
    else if (rx.integ < -(STEP_MAX << KI_SHIFT))
        rx.integ = -(STEP_MAX << KI_SHIFT);
    s = KP * err + (rx.integ >> KI_SHIFT);
    s = s > STEP_MAX ? STEP_MAX : s < -STEP_MAX ? -STEP_MAX : s;
    rx.step = rx.center + s;
    rx.fill_min = fill < rx.fill_min ? fill : rx.fill_min;
    rx.fill_max = fill > rx.fill_max ? fill : rx.fill_max;
}

/* n frames of the host's audio into o[2i] L / o[2i + 1] R (Q15); half: this block starts a half buffer */
static void rx_block(int32_t *o, uint32_t n, int half)
{
    uint32_t i, fill;
    int32_t step;
    if (rx.reset_req) {
        rx.reset_req = 0;
        rx_reset_counters();
    }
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
    if (half && rx.streaming) {
        if (!rx.primed && fill >= RX_TARGET)
            rx_prime();
        if (rx.primed)
            rx_steer(rx.w - rx.r);
    }
    if (rx.streaming)
        rx.elapsed += n;
    step = rx.step;
    for (i = 0; i < n; i++) {
        int32_t l, r;
        if (rx.primed) {
            uint32_t q = rx.frac >> 2;           /* Q14: (b - a) x q stays in 31 bits */
            l = rx.a_l + ((rx.b_l - rx.a_l) * (int32_t)q >> 14);
            r = rx.a_r + ((rx.b_r - rx.a_r) * (int32_t)q >> 14);
            rx.frac += (uint32_t)step;
            while (rx.frac >= (uint32_t)STEP_ONE) {
                rx.frac -= STEP_ONE;
                rx.a_l = rx.b_l;
                rx.a_r = rx.b_r;
                if (!rx_pop(&rx.b_l, &rx.b_r)) {   /* ran dry: prime to RX_TARGET again; counted as an underrun
                                                    * if packets come back (above) */
                    rx.primed = 0;
                    rx.starved = 1;
                    break;
                }
            }
            rx.fade = rx.fade < 256 - RX_FADE ? rx.fade + RX_FADE : 256;
            rx.out_l = l;
            rx.out_r = r;
        } else {                                 /* nothing to play: the last frame fades to silence (no click) */
            rx.fade = rx.fade > RX_FADE ? rx.fade - RX_FADE : 0;
            if (!rx.fade)
                rx.out_l = rx.out_r = 0;
            l = rx.out_l;
            r = rx.out_r;
        }
        o[2u * i] = l * rx.fade >> 8;
        o[2u * i + 1u] = r * rx.fade >> 8;
    }
    rx.fill_now = rx.w - rx.r;
}

/* ------------------------------------------------------- the simulated host (host platform only) --- */
#if FM1_HOST
/* A computer streaming to the FM-1, for the host tests and the browser emulator: one packet per 1 ms of its own
 * clock (44 or 45 frames, the 44.1 pattern, its clock offset by ppm), carrying a test signal: a 220 Hz sine on the
 * left, a 110 Hz saw on the right, both rising and falling twice a second. */
static struct {
    uint8_t on, signal;
    int32_t ppm;
    uint32_t t_acc, f_acc, ph, am;
    int32_t c, s;                /* the sine by rotation (cos, sin), Q15 */
} sim = {1, 1, 0, 0, 0, 0, 0, 32767, 0};

static int mic_sim_quiet(void);                  /* (below: USB MIC with no microphone plugged in) */
static void sim_block(uint32_t n)                /* start of app_audio: the packets due in these n frames */
{
    int16_t pkt[2u * RX_MAXP];
    if (!sim.on || mic_sim_quiet())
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
        for (i = 0; i < frames; i++) {
            int32_t a = 0, l = 0, r = 0, c;
            if (sim.signal) {
                sim.am += 194783u;               /* 2 Hz */
                a = (int32_t)(sim.am >> 17) - 16384;
                a = a < 0 ? -a : a;              /* 0 .. 16384 .. 0 */
                c = sim.c - (sim.s * 1027 >> 15);   /* rotate by ~2 pi 220 / FS (1027 / 32768) */
                sim.s += c * 1027 >> 15;
                sim.c = c;
                l = sim.s * a >> 15;             /* ~ -6 dB at its loudest */
                sim.ph += 10727426u;             /* 110 Hz (2^32 x 110 / FS) */
                r = ((int32_t)(sim.ph >> 16) - 32768) * a >> 15;
            }
            pkt[2u * i] = (int16_t)l;
            pkt[2u * i + 1u] = (int16_t)r;
        }
        uac_out_packet(pkt, frames);
    }
}

#ifdef __EMSCRIPTEN__
/* the browser emulator's switch (web/emu/emu_test.mjs: off for its silence checks); the page starts with it on */
__attribute__((used, visibility("default"))) void web_sim(uint32_t on) { sim.on = (uint8_t)(on != 0); }
#endif
#endif

/* ------------------------------------------------------- the microphone (GLOBAL > USB: MIC) --- */
/* The port as the host of a USB microphone (usb.c / usb_host.c on the unit): its packets come into the same ring
 * as the computer's, mono on both sides. ui.c mic_frame (main loop) passes the setting on, follows the microphone's
 * rate (the resampler's center: 48 kHz is 48000 / 44100 of 1:1) and puts usb_host.c's news in the footer. */
#if !FELUCCA_UAC_HOST
/* the host platform's stand-in for usb_host.c's view: a microphone is there (mic_sim.present) or not; it streams
 * the simulated signal (sim, below) at mic_sim.rate */
enum { UH_MSG_NONE, UH_MSG_ON, UH_MSG_OFF, UH_MSG_MIC, UH_MSG_LOST, UH_MSG_NOLINE, UH_MSG_NOANSWER, UH_MSG_LOW,
       UH_MSG_HUB, UH_MSG_NOAUDIO, UH_MSG_FORMAT, UH_MSG_EMPTY };
enum { UH_ST_OFF, UH_ST_LOOKING, UH_ST_FAILED, UH_ST_STREAM };
static struct {
    uint8_t want, on, present, msg, why;   /* why: a stand-in failure (UH_ST_FAILED while set) */
    uint32_t rate;
    char name[24];
} mic_sim = {.present = 1, .rate = 44100, .name = "SENNHEISER XS LAV USB-C"};
static void usbh_want(uint32_t on)
{
    on = on != 0;
    if (on != mic_sim.want)
        mic_sim.msg = on ? (mic_sim.present ? UH_MSG_MIC : UH_MSG_ON) : UH_MSG_OFF;
    mic_sim.want = (uint8_t)on;
    mic_sim.on = (uint8_t)on;
}
static uint32_t usbh_state(void)
{
    return !mic_sim.on ? UH_ST_OFF : mic_sim.why ? UH_ST_FAILED : mic_sim.present ? UH_ST_STREAM : UH_ST_LOOKING;
}
static uint32_t usbh_why(void) { return mic_sim.why; }
static uint32_t usbh_msg_take(void)
{
    uint32_t m = mic_sim.msg;
    mic_sim.msg = UH_MSG_NONE;
    return m;
}
static int mic_sim_quiet(void) { return mic_sim.on && (!mic_sim.present || mic_sim.why); }
#define MIC_RATE() mic_sim.rate
#define MIC_NAME() mic_sim.name
#else
#define MIC_RATE() uh.rate
#define MIC_NAME() uh.name
#endif

static int mic_on(void) { return usbh_state() != UH_ST_OFF; }   /* the port is the microphone's (or looking for one) */

static uint32_t rx_state(void)
{
    if (rx_midi_only && !mic_on())
        return ST_OFF;
#if FM1_HOST
    if (sim.on && !mic_on())
        return rx.streaming ? ST_SIM : ST_IDLE;
    if (mic_on() && usbh_state() != UH_ST_STREAM)
        return ST_IDLE;                          /* (the simulated signal stands for the microphone's) */
#endif
    return rx.streaming ? ST_STREAM : ST_IDLE;
}

static int32_t rx_ppm(void)                      /* the step against 1:1, in ppm (15.26 ppm a unit) */
{
    return (rx.step - STEP_ONE) * 15259 / 1000;
}
