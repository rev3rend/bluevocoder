# Licensing

This kit, and every firmware made from it, is free software under the GNU General Public License, version 3 only
(`GPL-3.0-only`, full text in `LICENSE`). Its platform code comes from **Felucca** by Leo Kuroshita (@kurogedelic),
Hügelton Instruments (<https://github.com/hugelton/Felucca>), through **M-Vave-OP1**
(<https://github.com/janschulten/m-vave-op1>). A firmware built from the kit is a derived work of Felucca: it stays
GPL-3.0-only, keeps every licence header, and credits Felucca wherever it is published.

Copyright (C) 2026 Leo Kuroshita (@kurogedelic), Hügelton Instruments
Copyright (C) 2026 M-Vave-OP1 contributors
Copyright (C) 2026 R. Luke DuBois

## What is GPL-3.0-only

Every file that carries an `SPDX-License-Identifier: GPL-3.0-only` header:

- the firmware: `firmware/` (the platform in `src/`, the HAL, the update loader, the app in `app/`)
- the build script and tools: `build.sh`, `tools/`
- the web pages (installer, browser emulator) and their tests: `web/`
- the host tests: `tests/`
- the Claude Code skills `fm1-platform` and `fm1-new-project`: `.claude/skills/`

If you distribute a firmware made from this kit, you must also give your recipients its complete corresponding
source under the same licence. That includes devices that ship with it inside.

When you add code ported from elsewhere, keep its licence header and add a row below (and its licence text to
`LICENSES/`). MIT, BSD and Apache-2.0 code can be combined with GPL-3.0; GPL-2.0-only cannot.

## Third-party material

| What | Licence | Where |
| --- | --- | --- |
| Inter Tight font by The Inter Project Authors: the UI text, rasterised into the firmware at build time (`tools/gen_aa_font.py`; the generated tables are not offered as a font, and the font declares no Reserved Font Name) | SIL OFL 1.1 | `assets/fonts/InterTight[wght].ttf`, `LICENSES/OFL-InterTight.txt` (also `assets/fonts/OFL.txt`) |
| The vocoder's design by R. Luke DuBois (the Max gen~ patch `lukevocoder`: its 16 bands, followers, freeze, noise): reimplemented in `firmware/app/vocoder.c`, no exported code copied. Max's export of the patch (Cycling '74, dual-licensed: its own licence or GPL-3.0) is not in this repository; `tools/vocoder_ref.cpp` runs it on the computer and `tests/vocoder_ref.h` keeps its output (data) for the tests | the author's own | `firmware/app/vocoder.c`, `tests/vocoder_*`, `tools/vocoder_ref.cpp` |
| ChoralRoot by Quixotic7 (<https://github.com/Quixotic7/ChoralRootFM1>), its USB MIDI host, itself Melodee's (<https://github.com/keremimo/melodee>, Kerem Kilic, Ellic Studio, with recursivefieldinstruments' enumeration): the host control side of `usb_host.c` (waits, control transfers, bus reset, the port's host setup and undoing), `fm1_usb_host_attach` / `fm1_usb_line` in `fm1_usb.h`, the SIE model's shape in `tests/usb_host_test.c`; the files carry their copyright lines | GPL-3.0-only | `firmware/src/usb_host.c`, `firmware/hal/fm1_usb.h`, `tests/usb_host_test.c` |
| The LPC-Toolkit by Mark Cartwright (CCRMA, 2007; <https://github.com/mbcartwright/LPC-Toolkit>, its LICENSE GPL-2.0; its author agreed to GPL-2.0-or-later for this use, relayed by R. Luke DuBois, 2026-12-14): the design of LPC (`resyn.c`: analysis, the impulse-train and noise source, the all-pole, pitch), no code copied | GPL-2.0-or-later | `firmware/app/resyn.c` |
| The author's gen~ Harmonizer (sources/fxbank, Harmonizer.cpp: Max's export of the author's own patch, outside this repository): reimplemented as HARMONIZE in `resyn.c`, no exported code copied | the author's own | `firmware/app/resyn.c` |
| lukelpc by R. Luke DuBois (the author's own command-line LPC tools): Levinson-Durbin and the YIN pitch tracker, followed in `resyn.c` | the author's own | `firmware/app/resyn.c` |
| The fm1-reader screen-reader protocol by charlesvestal (<https://github.com/charlesvestal/fm1-reader>, version 1): `firmware/app/sr.c` implements it, written from its PROTOCOL.md (no code copied; the reference `announce.c` is MPL-2.0); `sr.c` comes from Percolator (the same author's FM-1 firmware) | protocol: MIT repository | `firmware/app/sr.c`, `speak.c` |
| Solinaesque and Percolator (<https://github.com/rev3rend/solinaesque>, <https://github.com/rev3rend/percolator>), the same author's FM-1 firmware: the arpeggiator, hold and transport (`seq.c`), the reverb (`fx.c`), the screen-reader link (`sr.c`), the one-knob filter, the MIDItoSpeech sidecar's form | GPL-3.0-only | `firmware/app/` |
| X0X by charlesvestal (<https://github.com/charlesvestal/fm1-x0x>), a Felucca fork: the design of the browser emulator (the worklet, the device clock driven by its audio); its files credit it in their headers | GPL-3.0 | `web/emu/` |
| graphify by Safi Shamsi and the Graphify contributors (<https://github.com/Graphify-Labs/graphify>): its Claude Code skill (a development aid for Claude's code graph: CLAUDE.md; nothing of it is in the firmware or the web pages) | Apache-2.0 (parts also MIT) | `.claude/skills/graphify/` (with its `LICENSE`, `LICENSE-MIT` and `NOTICE`) |
| JieLi AC79 SDK by JieLi Technology: three of its files go into every `.fwsc` package (below); none are in this tree | Apache-2.0 | `LICENSES/Apache-2.0.txt` |
| M-VAVE's official FM-1 firmware V15, unmodified, for the installers' return to the stock firmware; never part of a package | Apache-2.0 | `vendor/m-vave/` (its `README.md`), `LICENSES/Apache-2.0.txt` |

## JieLi SDK files in the packages (Apache-2.0)

A `.fwsc` package made by `tools/build.py` (with `tools/fm1pkg_make.py`) holds three unmodified files from the JieLi
AC79 SDK (<https://gitee.com/Jieli-Tech/fw-AC79_AIoT_SDK>, `cpu/wl82/tools/`). They are read from your SDK checkout
at build time (see BUILDING.md); no SDK files are in this tree.

| File in the package | What it is |
| --- | --- |
| `uboot.boot` | the first-stage boot loader (SPL) |
| `cfg_tool.bin` | the chip configuration block |
| `eq_cfg_hw.bin` | the default hardware EQ table |

They are licensed under the Apache License, Version 2.0 (`LICENSES/Apache-2.0.txt`), not under the GPL, and their
copyright stays with JieLi Technology. Apache-2.0 files may be distributed together with GPL-3.0 code; the firmware
itself stays GPL-3.0-only. Every distribution of a package carries the licence texts with it: the release folder
(`tools/build.py --release`) and the site (`web/make_site.py`, next to the package in `firmware/` and linked from the
installer page).

## No vendor material in the firmware

No M-VAVE material is part of the firmware. It links no vendor code (in particular not M-VAVE's binary FM1 SDK) and
contains no vendor data, and the packages hold only the firmware and the three SDK files above.

## Trademarks

"Felucca" and "Hügelton Instruments" are names of Hügelton Instruments. "M-VAVE" and "FM-1" are trademarks of their
respective owners. Firmware made from this kit is independent firmware that runs on FM-1 hardware. It is not
affiliated with, endorsed by or supported by those owners, nor by Hügelton Instruments.

## Radio

The platform never enables the Bluetooth / Wi-Fi radio of the hardware.
