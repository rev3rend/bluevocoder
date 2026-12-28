# The screen stream (FM-1 screen over USB audio)

Blue Vocoder sends a copy of its 240 × 240 screen on **channels 3 and 4** of its USB audio input (4 channels, 16-bit,
44.1 kHz; channels 1–2 are the sound). A computer that records those two channels can redraw the screen. The firmware
side is `firmware/src/scrout.c`; a reference decoder is `tools/scrout_decode.py`. In Max: `fm1.screen~` from
[fm1screen](https://github.com/rev3rend/fm1screen) outputs the screen as a Jitter matrix.

Blue Vocoder sends the **1-bit** form (version 2, below): ~24 frames a second, each one instant (tear-free), in
its background and theme colours. `fm1.screen~` 0.2.0 or later reads it (0.1.0 reads only version 1).

> **Never send channels 3–4 to a speaker or headphones.** They are data: close to white noise at full scale.

## What the computer must preserve

Each 16-bit sample is a 16-bit word of data and must arrive bit for bit:

- the device's own rate (44.1 kHz), with no sample-rate conversion;
- no gain, fader, pan, dither or processing on channels 3–4;
- in a float environment (Max/MSP, Core Audio): the sample is `int16 / 32768.0`, which is exact. Recover the word with
  `w = (int)lrint(f * 32768.0) & 0xFFFF` (a negative sample is a word with its top bit set).

## The block

Each channel repeats a block of **7350 samples** (44 100 / 6: six frames a second). Channel 3 carries the top half of
the screen (rows 0–119), channel 4 the bottom half (rows 120–239). The two halves of a frame start on the same sample
and carry the same frame number. Words are given as unsigned 16-bit values.

| Words | Content |
| --- | --- |
| 0–3 | sync: `0x464D 0x3120 0x5343 0x524E` ("FM1 SCRN" in ASCII) |
| 4 | `version << 8 \| half`: version 1; half 0 (channel 3) or 1 (channel 4) |
| 5 | frame number, 0..65535, +1 a frame |
| 6 | first row of this half: 0 or 120 |
| 7 | rows in this half: 120 |
| 8–23 | the palette: 16 colours, RGB565 (`r = w >> 11`, 5 bits; `g = (w >> 5) & 63`, 6 bits; `b = w & 31`, 5 bits) |
| 24–7223 | the pixels: 120 rows × 60 words; each word holds 4 pixels, the leftmost in the top nibble (`(w >> 12) & 15`, then `>> 8`, `>> 4`, `>> 0`); a pixel is an index into the palette |
| 7224 | Fletcher-32 sum1 over words 4–7223 |
| 7225 | Fletcher-32 sum2 over words 4–7223 |
| 7226–7349 | 0 |

The checksum: `s1 = s2 = 0`; for each word `w` of 4..7223: `s1 = (s1 + w) % 65535; s2 = (s2 + s1) % 65535`. Word 7224
is `s1`, word 7225 is `s2`.

## The 1-bit block (version 2)

A firmware whose screen moves a lot (Wavegrains, Blue Vocoder) sends one bit a pixel instead: a quarter of the words,
so **1838 samples** a block, ~24 frames a second. Same sync, same halves, same checksum; word 4's version is 2.

| Words | Content |
| --- | --- |
| 0–3 | sync, as above |
| 4 | `2 << 8 \| half` |
| 5, 6, 7 | frame number, first row, rows (120), as above |
| 8, 9 | the colours of 0 and 1, RGB565 (0: the background; 1: the firmware's theme colour) |
| 10–1809 | the pixels: 120 rows × 15 words; each word holds 16 pixels, the leftmost in the top bit |
| 1810, 1811 | Fletcher-32 sum1, sum2 over words 4–1809 |
| 1812–1837 | 0 |

A pixel is 1 when its colour is brighter than the background by more than a fifth of the way to white (tracks, lines
and panels stay 0; text, values, bars and meters are 1). A decoder tells the two kinds apart by word 4 and draws each
with its own colours: a recording can hold both (a firmware changed while recording).

## The 2-bit block (version 3)

A firmware drawn in a few colours (Looching 2026: the NeXT's four greys) sends two bits a pixel: half the 4-bit
words, so **3675 samples** a block (44 100 / 12), 12 frames a second. Same sync, same halves, same checksum; word 4's
version is 3.

| Words | Content |
| --- | --- |
| 0–3 | sync, as above |
| 4 | `3 << 8 \| half` |
| 5, 6, 7 | frame number, first row, rows (120), as above |
| 8–11 | the colours of 0, 1, 2 and 3, RGB565 |
| 12–3611 | the pixels: 120 rows × 30 words; each word holds 8 pixels, the leftmost in the top two bits (`(w >> 14) & 3`, then `>> 12`, … `>> 0`) |
| 3612, 3613 | Fletcher-32 sum1, sum2 over words 4–3611 |
| 3614–3674 | 0 |

Each pixel is the nearest of the four colours. Looching sends black, dark grey (85), light grey (170) and white: its
own colours arrive exactly, and only the blends of anti-aliased text are rounded to one of the four.

## Decoding

1. Read each channel's words in a ring of at least 2 × 7350 samples (2 × 1838 for 1-bit, 2 × 3675 for 2-bit).
2. Look for the sync (words 0–3). A match can happen by chance in pixel data, so check words 4, 6 and 7 and the
   checksum before taking the block.
3. Once a block checks out, the next one starts exactly 7350 samples later (1-bit: 1838; 2-bit: 3675): a decoder that has locked on can check
   there first.
4. Draw the half: for row `r` (0..119) and word `k` (0..59), the four pixels `x = 4k .. 4k + 3` of screen row
   `first_row + r`, each `palette[index]`. 1-bit: word `k` (0..14), the 16 pixels `x = 16k .. 16k + 15`, each the
   colour of its bit. 2-bit: word `k` (0..29), the 8 pixels `x = 8k .. 8k + 7`, each the colour of its two bits.
5. A block that fails the checksum is dropped (the last good half stays on screen).

## The palette

The 16 colours are the firmware's theme tokens, in this order: background, surface, text, theme, accent, mid, dim,
line, selection, tint, ink, record, raise, key, lane, grid. Some may be the same colour. Pixels the screen draws in
other colours (the blends of anti-aliased text and rounded corners) are sent as the nearest token.

## Turning it on

GLOBAL → KNOB 4, **SCREEN OUT ON** (SAVE keeps it). Only with GLOBAL's USB on COMPUTER: MIC turns it off. It is off by default; off, channels 3–4 carry zeros.

## Saves interrupt it

Writing to flash (SAVE) stalls the FM-1 for a moment, USB included. The
computer's recording gets a gap that its audio software may fill by repeating or skipping audio; the blocks around it
fail the checksum and are dropped, and the stream is whole again from the next block.

## Timing and tearing

4-bit (version 1): the firmware reads its copy of the screen as it sends, so a frame drawn while it is sent can mix
old and new rows (something moving leans). The checksum covers what was sent, so such a frame still checks out.

1-bit and 2-bit (versions 2 and 3): the firmware sends a snapshot of its copy taken as each block starts, so every frame shows one
instant. If the screen is being written at that moment, the last snapshot goes again (the same picture twice, never
a torn one).
