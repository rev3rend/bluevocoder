/* SPDX-License-Identifier: GPL-3.0-only
 * Copyright (C) 2026 R. Luke DuBois */
/* The screen as audio (FELUCCA_SCROUT): a 4-bit copy of the panel, kept by lcd_fill / lcd_blit (main loop), streamed
 * on the USB audio input's channels 3 and 4 (FELUCCA_UAC_CH 4) by the audio ISR, so a computer can draw the FM-1's
 * screen from the recording (docs/SCREEN_STREAM.md: the format, and a decoder's steps).
 *
 * The copy: one nibble a pixel, the index of the panel colour in a palette of 16; a colour that is none of them (the
 * blends of anti-aliased text and corners) takes the nearest. The palette (FELUCCA_SCROUT_PAL, firmware.c):
 *   SO_PAL_UX     the theme's 16 tokens (gfx.c ux: bg, surf, text, theme, accent, mid, dim, line, sel, tint, ink, rec,
 *                 raise, key, lane, grid), for a firmware that draws with them
 *   SO_PAL_GREYS  16 even greys, black to white (0x00, 0x11 .. 0xFF a channel), for one that draws in greys of its own
 *                 (Looching's NeXT greys 0, 85, 170, 255 are four of them)
 * 240 x 240 / 2 = 28 800 bytes in the pool (or in RAM, FELUCCA_SCROUT_RAM: a firmware whose pool is full), rows of
 * 120 bytes, the left pixel in the high nibble.
 *
 * The stream, per channel, blocks of SO_BLOCK = 7350 samples (44 100 / 6: 6 frames a second at the codec's ~44 117.6
 * Hz), channel 3 the top half (rows 0..119), channel 4 the bottom (120..239); words as 16-bit sample bit patterns:
 *   0..3        sync 0x464D 0x3120 0x5343 0x524E ("FM1 SCRN")
 *   4           version 1 << 8 | half (0, 1)
 *   5           frame number (both halves of a frame the same)
 *   6, 7        first row (0, 120), rows (120)
 *   8..23       the palette: 16 colours, RGB565
 *   24..7223    the pixels: 120 rows x 60 words, 4 pixels a word, the leftmost in the top nibble
 *   7224, 7225  Fletcher-32 over words 4..7223: sum1, sum2 (mod 65535)
 *   7226..7349  0
 * The pixels are read live: a frame drawn while it is sent may mix old and new rows (the checksum is of what was sent). */

#define SO_BLOCK 7350u           /* samples a frame a channel: 44 100 / 6 */
#define SO_PAL 8u                /* the palette's first word */
#define SO_PIX 24u               /* the pixels' first word */
#define SO_NPIX 7200u            /* 120 rows x 60 words */
#define SO_SUM (SO_PIX + SO_NPIX)   /* the checksum's two words */
#define SO_ROW_B 120u            /* bytes a row in the copy */
#define SO_HALF_B (120u * SO_ROW_B)

#if FELUCCA_SCROUT_RAM
static uint8_t so_fb[240u * SO_ROW_B];                                      /* (.bss) zero: every pixel index 0 */
#else
static uint8_t so_fb[240u * SO_ROW_B] __attribute__((section(".pool")));   /* zero: every pixel index 0 */
#endif
static volatile uint8_t so_on;   /* the copy kept and the stream sent (the app's setting, off at power-on until it is
                                  * read; so_set_on(1) redraws everything into the copy) */
static struct {
    uint32_t pos;                /* the word of the block sent next */
    uint32_t frame;              /* frame number */
    uint32_t s1[2], s2[2];       /* Fletcher sums, per half (folded below 2^17 each block) */
    uint16_t last_c;             /* the colour the cache holds, and its token */
    uint8_t last_i, cache_ok;
    uint32_t gen;                /* SO_PAL_GEN the cache is for */
} so;

static const uint16_t SO_SYNC[4] = {0x464Du, 0x3120u, 0x5343u, 0x524Eu};

#define SO_PAL_UX 0
#define SO_PAL_GREYS 1
#ifndef FELUCCA_SCROUT_PAL
#define FELUCCA_SCROUT_PAL SO_PAL_UX
#endif

#if FELUCCA_SCROUT_PAL == SO_PAL_UX
static uint16_t so_token(uint32_t i)            /* the palette: gfx.c's ux, in its field order */
{
    const uint16_t *t = &ux.bg;                 /* bg, surf, text, theme, accent, mid, dim, line, sel, tint, ink, rec,
                                                 * raise, key, lane, grid: 16 uint16_t in a row */
    return t[i & 15u];
}
typedef char so_ux_tokens_ok[__builtin_offsetof(__typeof__(ux), grid) - __builtin_offsetof(__typeof__(ux), bg) ==
                                     15u * sizeof(uint16_t) ? 1 : -1];
#define SO_PAL_GEN ux.gen                       /* (a theme change: the cache is stale) */
#elif FELUCCA_SCROUT_PAL == SO_PAL_GREYS
static uint16_t so_token(uint32_t i)            /* grey i x 17 (0..255) as RGB565 */
{
    uint32_t v = (i & 15u) * 17u;
    return (uint16_t)((v >> 3) << 11 | (v >> 2) << 5 | v >> 3);
}
#define SO_PAL_GEN 0u
#else
#error "FELUCCA_SCROUT_PAL: SO_PAL_UX or SO_PAL_GREYS"
#endif

static uint32_t so_index(uint16_t c)            /* main loop: a panel colour -> its token (exact, else the nearest) */
{
    uint32_t i, best = 0, bd = 0xFFFFFFFFu;
    if (so.cache_ok && so.gen == SO_PAL_GEN && c == so.last_c)
        return so.last_i;
    for (i = 0; i < 16u; i++) {
        uint16_t t = so_token(i);
        int32_t dr, dg, db;
        uint32_t d;
        if (t == c) {
            best = i;
            break;
        }
        dr = (int32_t)(c >> 11) - (int32_t)(t >> 11);
        dg = (int32_t)((c >> 5) & 63u) - (int32_t)((t >> 5) & 63u);
        db = (int32_t)(c & 31u) - (int32_t)(t & 31u);
        d = (uint32_t)(4 * dr * dr + dg * dg + 4 * db * db);   /* (5-6-5 bits: red and blue x 2 to the green's scale) */
        if (d < bd) {
            bd = d;
            best = i;
        }
    }
    so.last_c = c;
    so.last_i = (uint8_t)best;
    so.gen = SO_PAL_GEN;
    so.cache_ok = 1;
    return best;
}

static inline void so_put(uint32_t x, uint32_t y, uint32_t v)
{
    uint8_t *b = &so_fb[y * SO_ROW_B + (x >> 1)];
    *b = (uint8_t)(x & 1u ? (*b & 0xF0u) | v : (*b & 0x0Fu) | v << 4);
}

static void so_fill(uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint16_t c)   /* (lcd_fill: clipped there) */
{
    uint32_t i, j, v;
    if (!so_on)
        return;
    v = so_index(c);
    for (j = y; j < y + h && j < 240u; j++)
        for (i = x; i < x + w && i < 240u; i++)
            so_put(i, j, v);
}

static void so_blit(uint32_t x, uint32_t y, uint32_t w, uint32_t h, const uint16_t *px)   /* px byte-swapped */
{
    uint32_t i, j;
    if (!so_on)
        return;
    for (j = 0; j < h && y + j < 240u; j++)
        for (i = 0; i < w && x + i < 240u; i++) {
            uint16_t p = px[j * w + i];
            so_put(x + i, y + j, so_index((uint16_t)(p >> 8 | p << 8)));
        }
}

/* the app's switch (main loop): on, the copy is filled from the next full redraw (app_redraw); off, channels 3-4 send 0 */
static void so_set_on(uint32_t on)
{
    on = on != 0;
    if (on == so_on)
        return;
    so_on = (uint8_t)on;
    if (on)
        app_redraw = 1;
}

static inline uint32_t so_fold(uint32_t s) { s = (s & 0xFFFFu) + (s >> 16); return (s & 0xFFFFu) + (s >> 16); }

/* one word of half h at position pos (the header, the checksum, the padding: rare; the pixels go in so_block's loop) */
static __attribute__((noinline)) uint32_t so_word(uint32_t h, uint32_t pos)
{
    uint32_t s1, s2;
    if (pos < 4u)
        return SO_SYNC[pos];
    if (pos >= SO_PIX + SO_NPIX + 2u)
        return 0;
    if (pos >= SO_SUM) {                         /* sum1 then sum2, mod 65535 (0xFFFF reads as 0) */
        s1 = so_fold(so.s1[h]);
        s2 = so_fold(so.s2[h]);
        s1 = s1 == 0xFFFFu ? 0u : s1;
        s2 = s2 == 0xFFFFu ? 0u : s2;
        return pos == SO_SUM ? s1 : s2;
    }
    switch (pos) {
    case 4: return 1u << 8 | h;
    case 5: return so.frame & 0xFFFFu;
    case 6: return 120u * h;
    case 7: return 120u;
    default: return so_token(pos - SO_PAL);     /* 8..23 */
    }
}

/* audio ISR: n frames of channels 3 and 4 into dst (stride: the interleaved buffer's channels; dst[0] = channel 3) */
static __attribute__((noinline)) void so_block(int32_t *dst, uint32_t stride, uint32_t n)
{
    uint32_t i, pos = so.pos, h;
    if (!so_on) {
        for (i = 0; i < n; i++)
            dst[stride * i] = dst[stride * i + 1u] = 0;
        return;
    }
    for (i = 0; i < n;) {
        if (pos >= SO_PIX && pos < SO_PIX + SO_NPIX) {   /* the pixels: a run to the end of the block or the pixels */
            uint32_t k = pos - SO_PIX, run = SO_PIX + SO_NPIX - pos, j;
            const uint8_t *a = &so_fb[2u * k], *b = &so_fb[SO_HALF_B + 2u * k];
            uint32_t a1 = so.s1[0], a2 = so.s2[0], b1 = so.s1[1], b2 = so.s2[1];
            if (run > n - i)
                run = n - i;
            for (j = 0; j < run; j++, i++) {
                uint32_t wa = (uint32_t)a[2u * j] << 8 | a[2u * j + 1u], wb = (uint32_t)b[2u * j] << 8 | b[2u * j + 1u];
                a1 += wa;
                a2 += a1;
                b1 += wb;
                b2 += b1;
                dst[stride * i] = (int16_t)wa;
                dst[stride * i + 1u] = (int16_t)wb;
            }
            so.s1[0] = so_fold(a1);                 /* (a run is <= 32 words: no sum passes 2^32 before the fold) */
            so.s2[0] = so_fold(a2);
            so.s1[1] = so_fold(b1);
            so.s2[1] = so_fold(b2);
            pos += run;
            continue;
        }
        for (h = 0; h < 2u; h++) {
            uint32_t w = so_word(h, pos);
            if (pos >= 4u && pos < SO_PIX) {        /* the header's words 4..23 count in the checksum */
                so.s1[h] = so_fold(so.s1[h] + w);
                so.s2[h] = so_fold(so.s2[h] + so.s1[h]);
            }
            dst[stride * i + h] = (int16_t)w;
        }
        i++;
        if (++pos == SO_BLOCK) {                     /* the next frame */
            pos = 0;
            so.frame++;
            so.s1[0] = so.s2[0] = so.s1[1] = so.s2[1] = 0;
        }
    }
    so.pos = pos;
}
