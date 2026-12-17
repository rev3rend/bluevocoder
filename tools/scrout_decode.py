#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-only
# Copyright (C) 2026 R. Luke DuBois
"""The screen stream's reference decoder (docs/SCREEN_STREAM.md): a 16-bit WAV recorded from the FM-1's USB audio
input -> the screen frames found in channels 3-4, as PNG (Pillow) or PPM. A 4-channel file: its channels 3-4; a
2-channel file: taken as channels 3-4 recorded as a pair.

  tools/scrout_decode.py REC.wav [OUTDIR]       every complete frame -> OUTDIR/frame_NNNNN.png (default: build/screen)
Prints what it found: blocks per half, checksum failures, frame numbers."""
import os
import struct
import sys
import wave

SYNC = (0x464D, 0x3120, 0x5343, 0x524E)
# version: (block, first pixel word, pixel words, bits a pixel, colours)
FMT = {1: (7350, 24, 7200, 4, 16), 2: (1838, 10, 1800, 1, 2)}


def words(path):
    w = wave.open(path)
    c, n = w.getnchannels(), w.getnframes()
    if w.getsampwidth() != 2 or c not in (2, 4):
        sys.exit("need a 16-bit WAV with 4 channels, or channels 3-4 as 2 (got %d-bit, %d)" % (8 * w.getsampwidth(), c))
    d = struct.unpack("<%dh" % (n * c), w.readframes(n))
    a = 2 if c == 4 else 0
    return [x & 0xFFFF for x in d[a::c]], [x & 0xFFFF for x in d[a + 1::c]], w.getframerate()


def blocks(w, half):
    """yields (frame number, colours, pixel words, bits a pixel, where) for each block that checks out (version 1:
    4-bit, 16 colours; version 2: 1-bit, 2 colours); counts the failures"""
    p, bad = 0, 0
    while p + 8 <= len(w):
        v = w[p + 4] >> 8
        if (tuple(w[p:p + 4]) != SYNC or v not in FMT or w[p + 4] & 0xFF != half or w[p + 6] != 120 * half or
                w[p + 7] != 120 or p + FMT[v][0] > len(w)):
            p += 1
            continue
        block, pix, n, bits, ncol = FMT[v]
        s1 = s2 = 0
        for x in w[p + 4:p + pix + n]:
            s1 = (s1 + x) % 65535
            s2 = (s2 + s1) % 65535
        if (w[p + pix + n], w[p + pix + n + 1]) != (s1, s2):
            bad += 1
            p += 1
            continue
        yield w[p + 5], w[p + 8:p + 8 + ncol], w[p + pix:p + pix + n], bits, p
        p += block
    blocks.bad = bad


def rgb(c):
    return ((c >> 11) * 255 // 31, ((c >> 5) & 63) * 255 // 63, (c & 31) * 255 // 31)


def save(path, img):
    try:
        from PIL import Image
        im = Image.new("RGB", (240, 240))
        im.putdata(img)
        im.save(path + ".png")
    except ImportError:
        with open(path + ".ppm", "wb") as f:
            f.write(b"P6 240 240 255\n" + bytes(v for px in img for v in px))


def main():
    if len(sys.argv) < 2:
        sys.exit(__doc__)
    out = sys.argv[2] if len(sys.argv) > 2 else "build/screen"
    os.makedirs(out, exist_ok=True)
    w3, w4, rate = words(sys.argv[1])
    print("%d samples at %d Hz" % (len(w3), rate))
    halves = [{}, {}]
    for h, w in ((0, w3), (1, w4)):
        for f, pal, pix, bits, at in blocks(w, h):
            halves[h][f] = (pal, pix, at, bits)
        print("channel %d: %d blocks, %d failed the checksum" % (3 + h, len(halves[h]), blocks.bad))
    both = sorted(set(halves[0]) & set(halves[1]))
    for f in both:
        img = [(0, 0, 0)] * (240 * 240)
        for h in (0, 1):
            pal, pix, _, bits = halves[h][f]
            per = 16 // bits                       # pixels a word, the leftmost in the top bits
            wpr = 240 // per                        # words a row
            for i, x in enumerate(pix):
                for k in range(per):
                    c = (x >> (16 - bits * (k + 1))) & ((1 << bits) - 1)
                    img[(120 * h + i // wpr) * 240 + (i % wpr) * per + k] = rgb(pal[c])
        save(os.path.join(out, "frame_%05d" % f), img)
    print("%d whole frames -> %s%s" % (len(both), out, (": %d .. %d" % (both[0], both[-1])) if both else ""))
    if both and any(halves[0][f][2] != halves[1][f][2] for f in both):
        print("note: a frame's two halves were not on the same sample")


if __name__ == "__main__":
    main()
