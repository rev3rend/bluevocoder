/* SPDX-License-Identifier: GPL-3.0-only
 * Copyright (C) 2026 R. Luke DuBois
 * The SIE model follows ChoralRoot's tests/usb_host_test.c (Quixotic7/ChoralRootFM1, GPL-3.0; Melodee's, by Kerem
 * Kilic, Ellic Studio, with recursivefieldinstruments' fixture). */
/* USB microphone host (firmware/src/usb_host.c, FELUCCA_UAC_HOST): the production code against a model of the SIE
 * and of what hangs on the cable. The model answers EP0 requests as a USB microphone does (the Sennheiser XS Lav
 * USB-C's own configuration descriptor, read from the unit; a 48 kHz stereo one; a 24-bit one), and as a hub and a
 * mass-storage stick do; host EP4 answers each ReqPkt with an isochronous packet. So this tests the descriptor walk,
 * the enumeration order, the sampling frequency request, the packets' way to the app (mono to both sides), the
 * messages and the fault paths, and that switching back gives the port to the device driver. It does not test the
 * controller: the register sequences come from the AC79 SDK and the MUSB host's definitions and need a unit.
 *   cc -std=gnu11 -O1 -fsanitize=address,undefined -o build/host/usb_host_test tests/usb_host_test.c (run_tests.sh) */
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wint-to-pointer-cast"
#include "../firmware/hal/fm1_usb.h"
#pragma GCC diagnostic pop

static int fails;
static void check(const char *what, int ok)
{
    printf("%-74s %s\n", what, ok ? "ok" : "FAIL");
    if (!ok)
        fails++;
}

/* ------------------------------------------------------- the devices --- */
/* the Sennheiser XS Lav USB-C (1377:10fe), its configuration as macOS read it: audio control, audio streaming
 * (alt 1: PCM mono 16-bit, 8 / 16 / 24 / 32 / 44.1 / 48 kHz, EP 0x81 isochronous asynchronous, 96 bytes, a
 * sampling frequency control), a HID interface */
static const uint8_t XSLAV[] = {
    0x09, 0x02, 0x94, 0x00, 0x03, 0x01, 0x00, 0x80, 0x0f,
    0x09, 0x04, 0x00, 0x00, 0x00, 0x01, 0x01, 0x00, 0x00,
    0x09, 0x24, 0x01, 0x00, 0x01, 0x26, 0x00, 0x01, 0x01,
    0x0c, 0x24, 0x02, 0x01, 0x01, 0x02, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00,
    0x08, 0x24, 0x06, 0x02, 0x01, 0x01, 0x03, 0x00,
    0x09, 0x24, 0x03, 0x03, 0x01, 0x01, 0x00, 0x02, 0x00,
    0x09, 0x04, 0x01, 0x00, 0x00, 0x01, 0x02, 0x00, 0x00,
    0x09, 0x04, 0x01, 0x01, 0x01, 0x01, 0x02, 0x00, 0x00,
    0x07, 0x24, 0x01, 0x03, 0x01, 0x01, 0x00,
    0x1a, 0x24, 0x02, 0x01, 0x01, 0x02, 0x10, 0x06, 0x40, 0x1f, 0x00, 0x80, 0x3e, 0x00, 0xc0, 0x5d, 0x00, 0x00,
    0x7d, 0x00, 0x44, 0xac, 0x00, 0x80, 0xbb, 0x00,
    0x09, 0x05, 0x81, 0x05, 0x60, 0x00, 0x01, 0x00, 0x00,
    0x07, 0x25, 0x01, 0x01, 0x00, 0x00, 0x00,
    0x09, 0x04, 0x03, 0x00, 0x01, 0x03, 0x00, 0x00, 0x00,
    0x09, 0x21, 0x11, 0x01, 0x00, 0x01, 0x22, 0x35, 0x00,
    0x07, 0x05, 0x84, 0x03, 0x23, 0x00, 0x01,
};
/* a stereo 48 kHz-only interface with no sampling frequency control, endpoint 2, 196 bytes */
static const uint8_t STEREO48[] = {
    9, 2, 63, 0, 2, 1, 0, 0x80, 50,
    9, 4, 0, 0, 0, 1, 1, 0, 0,
    9, 4, 1, 0, 0, 1, 2, 0, 0,
    9, 4, 1, 1, 1, 1, 2, 0, 0,
    7, 0x24, 1, 1, 1, 1, 0,
    11, 0x24, 2, 1, 2, 2, 16, 1, 0x80, 0xbb, 0,
    9, 5, 0x82, 5, 196, 0, 1, 0, 0,
};
/* 24-bit only: an audio device this firmware cannot use */
static const uint8_t MIC24[] = {
    9, 2, 63, 0, 2, 1, 0, 0x80, 50,
    9, 4, 0, 0, 0, 1, 1, 0, 0,
    9, 4, 1, 0, 0, 1, 2, 0, 0,
    9, 4, 1, 1, 1, 1, 2, 0, 0,
    7, 0x24, 1, 1, 1, 1, 0,
    11, 0x24, 2, 1, 1, 3, 24, 1, 0x44, 0xac, 0,
    9, 5, 0x81, 5, 144, 0, 1, 0, 0,
};
static const uint8_t STICK[] = {9, 2, 32, 0, 1, 1, 0, 0x80, 50, 9, 4, 0, 0, 2, 8, 6, 0x50, 0,
                                7, 5, 0x81, 2, 64, 0, 0, 7, 5, 0x02, 2, 64, 0, 0};
static const uint8_t HUB[] = {9, 2, 25, 0, 1, 1, 0, 0xE0, 50, 9, 4, 0, 0, 1, 9, 0, 0, 0, 7, 5, 0x81, 3, 1, 0, 12};

typedef struct {
    const uint8_t *cfgd;
    uint16_t cfglen;
    uint8_t cls, mps0, ch;
    const char *name;            /* the product string, "" none */
    uint8_t addr, cfg, alt, iface;
    uint32_t rate;               /* the sampling frequency it runs at (SET_CUR sets it, GET_CUR reads it) */
    uint32_t set_cur, set_if, set_cfg, probes;
    uint8_t no_answer;           /* nothing answers its requests (still booting, or broken) */
} dev_t_;
static dev_t_ dv;                /* the microphone (or the stick, or the device under test) */
static dev_t_ hb;                /* a hub, when via_hub: dv on its port HUB_PORT */
static uint8_t present;          /* something is on the cable (its pull-up on D+) */
static uint8_t via_hub;          /* the port's device is the hub (hb), dv on its port */
static uint8_t hp_conn, hp_pow, hp_en, hp_chg;   /* the hub's port HUB_PORT: connected, powered, enabled, changes */
static uint8_t dv_default;       /* dv was just reset on the hub's port: it answers address 0 */
#define HUB_PORT 2u
#define HUB_NPORTS 4u

static void plug(const uint8_t *cfgd, uint16_t len, uint8_t ch, const char *name, uint32_t rate)
{
    memset(&dv, 0, sizeof dv);
    dv.cfgd = cfgd;
    dv.cfglen = len;
    dv.mps0 = 64;
    dv.ch = ch;
    dv.name = name;
    dv.rate = rate;
    dv.cls = cfgd == HUB ? 9u : 0u;
    present = 1;
    via_hub = 0;
}

/* the adapter: a hub on the port (4 ports), `cfgd` on its port 2 (0: nothing on it) */
static void plug_hub(const uint8_t *cfgd, uint16_t len, uint8_t ch, const char *name, uint32_t rate)
{
    if (cfgd)
        plug(cfgd, len, ch, name, rate);
    else
        memset(&dv, 0, sizeof dv);
    memset(&hb, 0, sizeof hb);
    hb.cfgd = HUB;
    hb.cfglen = sizeof HUB;
    hb.cls = 9;
    hb.mps0 = 64;
    hb.name = "";
    present = 1;
    via_hub = 1;
    hp_conn = cfgd != 0;
    hp_chg = hp_conn;
    hp_pow = hp_en = dv_default = 0;
}

/* --------------------------------------------------- the SIE and bus --- */
static uint8_t regs[5][32], common[16], index_reg, rsp[512];
static uint32_t rsp_len, rsp_pos;
static void *ep0_adr, *ep4_radr;
static uint32_t ep0_cnt;
static uint8_t ls;               /* the device is low speed */
static uint8_t pend_out;         /* a SET_CUR's data stage is next (its bytes are the rate) */
static uint8_t pend_addr;
static dev_t_ *pend_dev;         /* SET_ADDRESS: taken after the status stage, as a device does */
static uint32_t off_count, host_attaches, attaches, root_resets, setups, port_resets;
static uint32_t iso_reqs, iso_sent, iso_frac;
static int16_t smp;              /* the microphone's next sample (a ramp) */

/* who answers address a */
static dev_t_ *by_addr(uint8_t a)
{
    if (!present)
        return 0;
    if (!via_hub)
        return !dv.no_answer && dv.addr == a ? &dv : 0;
    if (a == 0 && dv_default && hp_conn && hp_en)
        return &dv;
    if (hb.addr == a && !(a == 0 && dv_default))
        return &hb;
    return hp_conn && hp_en && !dv_default && !dv.no_answer && dv.addr == a && a ? &dv : 0;
}

static int answer(dev_t_ *d, const uint8_t *s)
{
    uint8_t rt = s[0], rq = s[1];
    uint16_t val = (uint16_t)(s[2] | s[3] << 8), idx = (uint16_t)(s[4] | s[5] << 8), len = (uint16_t)(s[6] | s[7] << 8);
    uint32_t n = 0, i;
    rsp_len = rsp_pos = 0;
    if (rt == 0x80 && rq == 6 && (val >> 8) == 1) {     /* device */
        uint8_t dd[18] = {18, 1, 0x00, 0x02, d->cls, 0, 0, d->mps0, 0x77, 0x13, 0xfe, 0x10, 2, 0, 1, 2, 0, 1};
        dd[15] = d->name && d->name[0] ? 2 : 0;
        d->probes++;
        memcpy(rsp, dd, 18);
        n = 18;
    } else if (rt == 0x80 && rq == 6 && (val >> 8) == 2) {
        memcpy(rsp, d->cfgd, d->cfglen);
        n = d->cfglen;
    } else if (rt == 0x80 && rq == 6 && val == 0x0302 && idx == 0x0409 && d->name && d->name[0]) {
        n = 2u + 2u * strlen(d->name);
        rsp[0] = (uint8_t)n;
        rsp[1] = 3;
        for (i = 0; d->name[i]; i++)
            rsp[2 + 2 * i] = (uint8_t)d->name[i], rsp[3 + 2 * i] = 0;
    } else if (rt == 0x00 && rq == 5) {
        pend_dev = d, pend_addr = (uint8_t)val;
    } else if (rt == 0x00 && rq == 9) {
        d->cfg = (uint8_t)val;
        d->set_cfg++;
    } else if (rt == 0x01 && rq == 11 && d == &dv) {
        d->alt = (uint8_t)val;
        d->iface = (uint8_t)idx;
        d->set_if++;
    } else if (rt == 0x22 && rq == 0x01 && val == 0x0100 && len == 3 && d == &dv) {   /* SET_CUR sampling frequency */
        if (idx != 0x81 && idx != 0x82)
            return 0;
        pend_out = 1;
        d->set_cur++;
    } else if (rt == 0xA2 && rq == 0x81 && val == 0x0100 && d == &dv) {   /* GET_CUR sampling frequency */
        rsp[0] = (uint8_t)d->rate;
        rsp[1] = (uint8_t)(d->rate >> 8);
        rsp[2] = (uint8_t)(d->rate >> 16);
        n = 3;
    } else if (d == &hb && rt == 0xA0 && rq == 6 && val == 0x2900) {   /* hub descriptor */
        uint8_t hd[9] = {9, 0x29, HUB_NPORTS, 0, 0, 10, 0, 0, 0xFF};
        memcpy(rsp, hd, 9);
        n = 9;
    } else if (d == &hb && rt == 0x23 && rq == 3 && idx >= 1 && idx <= HUB_NPORTS) {   /* SET_FEATURE(port) */
        if (idx == HUB_PORT && val == 8)
            hp_pow = 1;
        if (idx == HUB_PORT && val == 4 && hp_pow && hp_conn) {
            port_resets++;
            hp_en = 1;
            hp_chg |= 0x10;
            dv.addr = dv.cfg = dv.alt = 0;
            dv_default = 1;
        }
    } else if (d == &hb && rt == 0x23 && rq == 1 && idx >= 1 && idx <= HUB_NPORTS) {   /* CLEAR_FEATURE(port) */
        if (idx == HUB_PORT && val == 16)
            hp_chg &= (uint8_t)~1u;
        if (idx == HUB_PORT && val == 20)
            hp_chg &= (uint8_t)~0x10u;
    } else if (d == &hb && rt == 0xA3 && rq == 0 && idx >= 1 && idx <= HUB_NPORTS) {   /* GET_STATUS(port) */
        uint32_t st = idx == HUB_PORT ? (hp_conn && hp_pow ? 1u : 0u) | (hp_en ? 2u : 0u) | 0x100u : 0x100u;
        rsp[0] = (uint8_t)st;
        rsp[1] = (uint8_t)(st >> 8);
        rsp[2] = idx == HUB_PORT && hp_pow ? hp_chg : 0;
        rsp[3] = 0;
        n = 4;
    } else {
        return 0;
    }
    rsp_len = n < len ? n : len;
    return 1;
}

/* the microphone is pulled from the hub's port (and plugged in again) */
static void hub_unplug(void) { hp_conn = 0, hp_en = 0, hp_chg |= 1u, dv.addr = dv.cfg = dv.alt = 0, dv_default = 0; }
static void hub_replug(void) { hp_conn = 1, hp_chg |= 1u; }

/* host EP4 asked for a packet: the microphone's frame's worth (the rate's 1 ms, 44 or 45 frames at 44.1 kHz) */
static void iso_in(void)
{
    uint32_t frames, i, k;
    int16_t *d = ep4_radr;
    iso_reqs++;
    if (by_addr(common[0]) != &dv || !dv.cfg || dv.alt != 1u || (regs[4][26] >> 4) != 1u) {
        regs[4][20] = 0x08;                             /* nothing came: DataError */
        return;
    }
    iso_frac += dv.rate;
    frames = iso_frac / 1000u;
    iso_frac %= 1000u;
    for (i = 0; i < frames; i++)
        for (k = 0; k < dv.ch; k++)
            d[i * dv.ch + k] = (int16_t)(smp + 1000 * (int)k), smp = k + 1u == dv.ch ? (int16_t)(smp + 1) : smp;
    regs[4][22] = (uint8_t)(frames * dv.ch * 2u);
    regs[4][23] = (uint8_t)((frames * dv.ch * 2u) >> 8);
    regs[4][20] = 0x01;                                 /* RxPktRdy */
    iso_sent++;
}

static void mock_write(uint32_t r, uint32_t v)
{
    if (r == 14) {
        index_reg = (uint8_t)(v & 7u);
    } else if (r == 1) {
        if (v & 8u) {                                   /* POWER: bus reset */
            root_resets++;
            dv.addr = dv.cfg = dv.alt = 0;
            hb.addr = hb.cfg = 0;
            hp_pow = hp_en = dv_default = 0;
            pend_dev = 0;
            pend_out = 0;
        }
        common[r] = (uint8_t)v;
    } else if (r < 16) {
        common[r] = (uint8_t)v;
    } else if (index_reg == 0 && r == 17) {             /* EP0 CSR, host */
        dev_t_ *d = by_addr(common[0]);
        if (v == 0x0A) {
            setups++;
            regs[0][17] = d && answer(d, ep0_adr) ? 0 : 0x10;
        } else if (v == 0x20) {                         /* IN data */
            uint32_t n = rsp_len - rsp_pos;
            if (d && n > d->mps0)
                n = d->mps0;
            memcpy(ep0_adr, rsp + rsp_pos, n);
            rsp_pos += n;
            regs[0][22] = (uint8_t)n;
            regs[0][17] = d ? 1 : 0x10;
        } else if (v == 0x02) {                         /* OUT data (SET_CUR's three bytes) */
            const uint8_t *b = ep0_adr;
            if (d == &dv && pend_out && ep0_cnt == 3) {
                dv.rate = (uint32_t)(b[0] | b[1] << 8 | b[2] << 16);
                pend_out = 0;
                regs[0][17] = 0;
            } else {
                regs[0][17] = 0x04;                     /* stall */
            }
        } else if (v == 0x60) {                         /* status IN */
            regs[0][22] = 0;
            regs[0][17] = d ? 1 : 0x10;
            if (d && pend_dev == d) {
                d->addr = pend_addr;
                if (d == &dv)
                    dv_default = 0;
                pend_dev = 0;
            }
        } else if (v == 0x42) {
            regs[0][17] = d ? 0 : 0x10;
        } else {
            regs[0][17] = (uint8_t)v;
        }
    } else if (index_reg == 4 && r == 20) {             /* host EP4 RXCSR1 */
        if (v == 0x20)
            iso_in();
        else if (v == 0x10)
            regs[4][20] &= (uint8_t)~1u;
        else if (v == 0x90)
            regs[4][20] = 0;
        else
            regs[4][20] = (uint8_t)v;
    } else {
        regs[index_reg][r] = (uint8_t)v;
    }
}
static uint8_t last_read;
static void mock_rd(uint32_t r) { last_read = (uint8_t)r; }
static uint32_t mock_dt(void)
{
    uint32_t r = last_read;
    if (r == 15)
        return ls ? 0x20u : 0x40u;
    return r < 16 ? common[r] : regs[index_reg][r];
}
static void mock_enable(uint32_t eps) { (void)eps; }
static void mock_buf(uint32_t ep, void *p) { (void)ep; (void)p; }
static void mock_send(uint32_t ep, void *p, uint32_t n) { (void)ep; (void)p; (void)n; }
static void mock_ep0_send(void *p, uint32_t n) { ep0_adr = p; ep0_cnt = n; }
static void mock_ep0_buf(void *p) { ep0_adr = p; }
static void mock_ep4_rxbuf(void *p) { ep4_radr = p; }
static void mock_ep4_buf(void *p) { (void)p; }
static void mock_ep4_send(void *p, uint32_t n) { (void)p; (void)n; }
static void mock_nop(void) {}
static void mock_off(void) { off_count++; }
static void mock_attach(void *p) { attaches++; ep0_adr = p; }
static void mock_host_attach(void *p) { host_attaches++; ep0_adr = p; }
static uint32_t mock_one(void) { return 1; }
static uint32_t mock_zero(void) { return 0; }
static uint32_t mock_line(void) { return present ? 2u : 0u; }
static void fm1_delay_ms(uint32_t ms) { (void)ms; }

#define fm1_usb_ep_enable mock_enable
#define fm1_usb_ep_txbuf mock_buf
#define fm1_usb_ep_rxbuf mock_buf
#define fm1_usb_ep_send mock_send
#define fm1_usb_ep0_send mock_ep0_send
#define fm1_usb_ep0_buf mock_ep0_buf
#define fm1_usb_ep4_rxbuf mock_ep4_rxbuf
#define fm1_usb_ep4_txbuf mock_ep4_buf
#define fm1_usb_ep4_send mock_ep4_send
#define fm1_usb_rx_sync mock_nop
#define fm1_usb_sie_on mock_one
#define fm1_usb_sie_done mock_one
#define fm1_usb_sie_wr_start mock_write
#define fm1_usb_sie_rd_start mock_rd
#define fm1_usb_sie_data mock_dt
#define fm1_usb_reset mock_nop
#define fm1_usb_off mock_off
#define fm1_usb_attach mock_attach
#define fm1_usb_host_attach mock_host_attach
#define fm1_usb_line mock_line
#define fm1_usb_sof_take mock_zero
#define fm1_wdt_feed() (fm1_ms++)                       /* the host code's waits run on this clock */
#define RING_PUBLISH() ((void)0)
#define HALF_FRAMES 128
#define FELUCCA_OTA 0
#define FELUCCA_CDC 0
#define FELUCCA_UAC 1
#define FELUCCA_UAC_48K 0
#define FELUCCA_UAC_OUT 1
#define FELUCCA_UAC_HOST 1
#include "../firmware/src/usb.c"

/* the app's receive ring (usbin.c uac_out_packet), as a record of what arrived */
static int16_t got[8192][2];
static uint32_t got_n, got_pkts;
static void uac_out_packet(const int16_t *lr, uint32_t frames)
{
    uint32_t i;
    got_pkts++;
    for (i = 0; i < frames && got_n < 8192u; i++, got_n++)
        got[got_n][0] = lr[2 * i], got[got_n][1] = lr[2 * i + 1];
}

/* ---------------------------------------------------------- helpers --- */
static void reset_all(void)
{
    memset(&uh, 0, sizeof uh);
    memset(regs, 0, sizeof regs);
    memset(common, 0, sizeof common);
    memset(&usb, 0, sizeof usb);
    usb.up = 1;                                         /* the device was running */
    usb.config = 1;
    present = 0;
    via_hub = hp_conn = hp_pow = hp_en = hp_chg = dv_default = 0;
    memset(&hb, 0, sizeof hb);
    port_resets = 0;
    ls = 0;
    got_n = got_pkts = 0;
    off_count = host_attaches = attaches = root_resets = setups = 0;
    iso_reqs = iso_sent = iso_frac = 0;
    smp = 0;
}

static void main_loop(uint32_t ms)                      /* the main loop, a frame each 20 ms */
{
    uint32_t end = fm1_ms + ms;
    while ((int32_t)(fm1_ms - end) < 0) {
        fm1_ms += 20;
        usb_retry(fm1_ms);
    }
}

static void polls(uint32_t n)                           /* TIMER5's usb_poll, 2 kHz */
{
    while (n--)
        usb_poll();
}

static uint32_t take(void) { return usbh_msg_take(); }

/* ------------------------------------------------------------ tests --- */
static void test_walk(void)
{
    uh_mic_t m;
    check("XS Lav: its mono 16-bit input found (interface 1, alt 1, EP 1, 96 bytes)",
          uh_parse_mic(XSLAV, sizeof XSLAV, &m) && m.cfg == 1 && m.iface == 1 && m.alt == 1 && m.ep == 1 &&
              m.ch == 1 && m.mps == 96 && m.interval == 1);
    check("XS Lav: 44.1 kHz chosen from its six rates, with its rate control", m.rate == 44100 && m.sr_ctrl == 1);
    check("stereo 48 kHz only: found, at 48 kHz, no rate control",
          uh_parse_mic(STEREO48, sizeof STEREO48, &m) && m.ch == 2 && m.rate == 48000 && m.ep == 2 && !m.sr_ctrl);
    check("24-bit only: an audio device, not usable", !uh_parse_mic(MIC24, sizeof MIC24, &m) && m.audio && m.fmt_bad);
    check("a mass-storage stick: no audio", !uh_parse_mic(STICK, sizeof STICK, &m) && !m.audio);
    {
        uint8_t cut[sizeof XSLAV];
        memcpy(cut, XSLAV, sizeof XSLAV);
        cut[87] = 0;                                    /* a zero-length descriptor inside the format: the walk stops */
        check("a zero-length descriptor ends the walk safely (nothing half-read is used)",
              !uh_parse_mic(cut, sizeof cut, &m));
    }
}

static void test_mic(void)
{
    uint32_t i, ok, st0;
    reset_all();
    plug(XSLAV, sizeof XSLAV, 1, "Sennheiser XS LAV USB-C", 48000);
    usbh_want(1);
    main_loop(20);
    check("USB MIC on: the device leaves the bus, the port becomes a host",
          uh.on && !usb.up && !usb.config && off_count == 1 && host_attaches == 1 && take() == UH_MSG_ON);
    main_loop(2000);
    check("the microphone enumerated: configuration 1, interface 1 alt 1", uh.run && dv.cfg == 1 && dv.iface == 1 &&
                                                                            dv.alt == 1 && dv.set_if == 1);
    check("SET_CUR 44.1 kHz sent to EP 0x81 and read back", dv.set_cur == 1 && dv.rate == 44100 && uh.rate == 44100);
    check("its name, in capitals: SENNHEISER XS LAV USB-C", !strcmp(uh.name, "SENNHEISER XS LAV USB-C"));
    check("the app told: a microphone (and the state is streaming)",
          take() == UH_MSG_MIC && usbh_state() == UH_ST_STREAM);
    check("host EP4 set up: isochronous from endpoint 1, every frame", regs[4][26] == 0x11 && regs[4][27] == 1);
    st0 = iso_sent;
    polls(100);
    ok = got_n > 4000 && got_pkts == iso_sent - st0;     /* (the last packet asked for waits in EP4) */
    for (i = 0; i < got_n; i++)
        ok &= got[i][0] == got[i][1] && (i == 0 || got[i][0] == (int16_t)(got[i - 1][0] + 1));
    check("packets to the app: every sample, in order, mono on both sides", ok && got_pkts > 0);
    check("44 or 45 frames a packet at 44.1 kHz", got_n >= 44u * got_pkts && got_n <= 45u * got_pkts);

    present = 0;                                        /* unplugged */
    polls(20);
    check("unplugged: TIMER5 lets go (8 ms of an idle line)", !uh.run && uh.fault);
    main_loop(20);
    check("the main loop: the bus looked at again, the app told MIC GONE",
          take() == UH_MSG_LOST && usbh_state() == UH_ST_LOOKING && host_attaches == 2);
    plug(XSLAV, sizeof XSLAV, 1, "Sennheiser XS LAV USB-C", 48000);
    main_loop(2000);
    check("plugged in again: found again", uh.run && take() == UH_MSG_MIC);

    dv.alt = 0;                                         /* the microphone stops streaming (but stays on the line) */
    polls(UH_QUIET_POLLS + 5u);
    check("a microphone that sends nothing for 200 ms is let go", !uh.run && uh.fault);
    main_loop(2000);
    check("... and found again (the app told: the microphone)", uh.run && take() == UH_MSG_MIC);

    usbh_want(0);
    main_loop(20);
    check("USB COMPUTER: the host lets go, the app told", !uh.on && !uh.run && take() == UH_MSG_OFF &&
                                                           regs[4][26] == 0 && common[15] == 0);
    check("... the device stays off the bus for a second (a clean attach for a computer)", !usb.up && attaches == 0);
    main_loop(1100);
    check("... then the device driver attaches again", attaches == 1 && usb.up);
}

static void test_others(void)
{
    reset_all();
    plug(STEREO48, sizeof STEREO48, 2, "", 48000);
    usbh_want(1);
    main_loop(2000);
    check("a 48 kHz stereo device: streams at 48 kHz, no SET_CUR (no control)",
          uh.run && dv.set_cur == 0 && uh.rate == 48000 && uh.ch == 2 && !uh.name[0]);
    polls(20);
    check("... its two channels kept apart", got_n > 0 && got[1][1] == (int16_t)(got[1][0] + 1000));

    reset_all();
    plug(MIC24, sizeof MIC24, 1, "Studio Mic", 44100);
    usbh_want(1);
    main_loop(2000);
    check("a 24-bit microphone: not used, MIC FORMAT NOT SUPPORTED",
          !uh.run && usbh_state() == UH_ST_FAILED && take() == UH_MSG_FORMAT && dv.set_if == 0);
    main_loop(2000);
    check("... said once, then it waits for an unplug (one enumeration: two reads of its device descriptor)",
          take() == UH_MSG_NONE && dv.probes == 2);

    reset_all();
    plug(STICK, sizeof STICK, 0, "", 0);
    usbh_want(1);
    main_loop(40);
    take();
    main_loop(2000);
    check("a mass-storage stick: NOT A USB MIC", take() == UH_MSG_NOAUDIO && !uh.run);
    reset_all();
    plug_hub(0, 0, 0, "", 0);
    usbh_want(1);
    main_loop(40);
    take();
    main_loop(2000);
    check("an adapter (a hub) with nothing on it: NO MIC ON THE ADAPTER, still looking",
          take() == UH_MSG_EMPTY && !uh.run && uh.hub && hb.cfg == 1 && usbh_state() == UH_ST_LOOKING);
    reset_all();
    plug_hub(HUB, sizeof HUB, 0, "", 0);
    usbh_want(1);
    main_loop(40);
    take();
    main_loop(2000);
    check("a hub behind the adapter's hub: A HUB ON A HUB", take() == UH_MSG_HUB && !uh.run &&
                                                           usbh_state() == UH_ST_FAILED && usbh_why() == UH_MSG_HUB);
    reset_all();
    plug(XSLAV, sizeof XSLAV, 1, "", 44100);
    ls = 1;
    usbh_want(1);
    main_loop(40);
    take();
    main_loop(400);
    check("a low-speed device: said so, never reset", take() == UH_MSG_LOW && root_resets == 0);
    reset_all();
    plug(XSLAV, sizeof XSLAV, 1, "", 44100);
    dv.no_answer = 1;
    usbh_want(1);
    main_loop(40);
    take();
    main_loop(4000);
    check("a device that never answers: 4 resets, then MIC NOT ANSWERING",
          take() == UH_MSG_NOANSWER && root_resets == UH_ROOT_TRIES && !uh.run);
    reset_all();
    usbh_want(1);
    main_loop(40);
    take();
    main_loop(3100);
    check("nothing on the line for 3 s: NO MIC: POWERED ADAPTER?, once",
          take() == UH_MSG_NOLINE && (main_loop(3000), take()) == UH_MSG_NONE);
}

static void test_hub(void)
{
    uint32_t i, ok;
    reset_all();
    plug_hub(XSLAV, sizeof XSLAV, 1, "Sennheiser XS LAV USB-C", 48000);
    usbh_want(1);
    main_loop(2000);
    check("the mic on an adapter with a hub inside: the hub configured, its port powered and reset",
          uh.hub && hb.addr == 1 && hb.cfg == 1 && hp_pow && port_resets == 1);
    check("... the microphone found on it (address 2), streaming at 44.1 kHz, its name",
          uh.run && uh.dev == 2 && dv.addr == 2 && dv.alt == 1 && dv.rate == 44100 &&
              !strcmp(uh.name, "SENNHEISER XS LAV USB-C") && take() == UH_MSG_MIC);
    polls(50);
    ok = got_n > 2000;
    for (i = 1; i < got_n; i++)
        ok &= got[i][0] == got[i][1] && got[i][0] == (int16_t)(got[i - 1][0] + 1);
    check("... its packets reach the app, every sample", ok);
    hub_unplug();
    polls(UH_QUIET_POLLS + 5u);
    main_loop(1500);
    check("the mic pulled from the adapter: MIC GONE, looking again (the hub stays)",
          !uh.run && take() == UH_MSG_LOST && usbh_state() == UH_ST_LOOKING && uh.hub);
    hub_replug();
    main_loop(1200);
    check("plugged into the adapter again: found by reading the hub's ports", uh.run && take() == UH_MSG_MIC &&
                                                                              port_resets >= 2);
}

int main(void)
{
    test_walk();
    test_mic();
    test_hub();
    test_others();
    printf(fails ? "USB HOST TEST FAILED (%d)\n" : "USB host: all ok\n", fails);
    return fails != 0;
}
