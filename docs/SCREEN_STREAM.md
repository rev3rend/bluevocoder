# The screen stream (FM-1 screen over USB audio)

Blue Vocoder sends a copy of its 240 × 240 screen on **channels 3 and 4** of its USB audio input (4 channels, 16-bit,
44.1 kHz; channels 1–2 are the sound). A computer that records those two channels can redraw the screen. The firmware
side is `firmware/src/scrout.c`; a reference decoder is `tools/scrout_decode.py`. In Max: `fm1.screen~` from
[fm1screen](https://github.com/rev3rend/fm1screen) outputs the screen as a Jitter matrix.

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

## Decoding

1. Read each channel's words in a ring of at least 2 × 7350 samples.
2. Look for the sync (words 0–3). A match can happen by chance in pixel data, so check words 4, 6 and 7 and the
   checksum before taking the block.
3. Once a block checks out, the next one starts exactly 7350 samples later: a decoder that has locked on can check
   there first.
4. Draw the half: for row `r` (0..119) and word `k` (0..59), the four pixels `x = 4k .. 4k + 3` of screen row
   `first_row + r`, each `palette[index]`.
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

The firmware reads its copy of the screen as it sends: a frame drawn while it is sent can mix old and new rows. The
checksum covers what was sent, so such a frame still checks out; the next frame is whole.
