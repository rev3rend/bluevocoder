# Blue Vocoder

![Overview Page](./docs/images/overview.png)

A vocoder for the M-VAVE FM-1: your voice streams in from a computer over USB audio, or from a USB microphone plugged
straight into the FM-1, and the FM-1's own two-oscillator synthesizer sings it, through eight vocoders (R. Luke
DuBois's 16-band design, banks after the classic Roland, Korg, PAIA and EMS instruments and the Bark scale, and two
spectral ones) and six more ways to play the voice (ring modulation, combs, LPC, two harmonizers), with a freeze, attack / release, a spectral shift, stereo spread, an arpeggiator, MIDI sync and
screen-reader support.

Custom firmware for the **M-VAVE FM-1** pocket synthesizer, version 1.7
([release](https://github.com/rev3rend/bluevocoder/releases/tag/v1.7)). Built step by step, tested on the host and in
the browser emulator, and running on a real FM-1. The full description: [docs/SPEC.md](docs/SPEC.md).

**Try it in your browser:** [the Blue Vocoder emulator](https://rev3rend.github.io/bluevocoder/webapp/emu/): press
*Switch on*; a simulated computer streams a voice-like signal in, so hold some keys (or your computer keyboard:
<kbd>Z</kbd>–<kbd>/</kbd> and <kbd>Q</kbd>–<kbd>P</kbd>) to hear the vocoder; REC freezes the shape, SELECT turns the
pages.

**Install it on your FM-1:** [the web installer](https://rev3rend.github.io/bluevocoder/webapp/installer/) (Chrome or
Edge, over USB), or `python3 tools/fm1_install.py bluevocoder-1.7.fwsc` (needs `mido` and `python-rtmidi`). Read
[Safety](#safety) first. The way back to the official firmware is in both.

## What it does

- **USB audio both ways:** the FM-1 shows up as a class-compliant audio device, "Blue Vocoder FM-1", 16-bit stereo
  at 44.1 kHz. Channel 1 (left) is the voice (the modulator); what the FM-1 plays goes to its speaker and headphones
  and back to the computer, as you route it.
- **The screen over USB (new in 1.4):** GLOBAL > **SCREEN OUT** sends the FM-1's screen on USB input channels 3–4
  (the input now has 4 channels: the sound stays on 1–2), for [fm1screen](https://github.com/rev3rend/fm1screen)'s
  `fm1.screen~` in Max (docs/SCREEN_STREAM.md). Only with USB: COMPUTER; never send channels 3–4 to speakers.
- **Or a USB microphone, no computer (new in 1.1):** GLOBAL > **USB: MIC** turns the FM-1's USB-C port into the host
  of a class-compliant USB microphone (USB Audio 1, 16-bit, mono or stereo, 44.1 or 48 kHz), plugged in directly or
  through one hub. See [A USB microphone](#a-usb-microphone).
- **The vocoder:** 16 bands from 104.5 Hz to 4.6 kHz, from the author's Max gen~ patch: RESONANCE, GAIN, NOISE (noise
  that follows the carrier) and SPREAD (odd bands left, even right, level-compensated); FREEZE (REC) holds the vowel
  you are singing while you go on playing. The port matches the gen~ export to about −80 dB.
- **Eight vocoders on ALGORITHM (new in 1.2):** MOOG (the one above), ROLAND (10 bands, a 6 kHz high-pass on top),
  KORG (the VC-10's 20 channels, read from its service manual), PAIA (8 bands), EMS (14 bands between a 140 Hz
  low-pass and a 5.4 kHz high-pass), BARK (the 24 critical bands, 50 Hz to 13.5 kHz), and two spectral ones, FFT128 and
  FFT512 (the voice's spectrum imposed on the carrier's, Hamming-windowed, overlap 4). Every bank has one constant Q,
  3 to 50 on RES (32.5 by default); on the FFTs the knob is SMOOTH (the voice's spectrum blurred up to ~1.5 kHz wide).
  FREEZE holds all of them (the FFTs with a little movement left in); the bars show each one's bands, or the FFTs'
  bins (all 64; FFT512's first 240, a pixel each).
- **Carrier presets (new in 1.6):** PRESETS browses 16 factory sounds for the carrier synth (F1..F16: CLASSIC,
  STRINGS, CHOIR, ROBOT, BRASS, BUZZ, ...) and 32 of your own (U01..U32); the synth pages show which, with a `*` once
  you have changed it. A tap on SAVE opens the SAVE screen (slot, name); SAVE held stores every setting; HOME held
  reverts the preset. Program Change 0..47 picks them. The vocoder's settings are not part of a preset.
- **All at one level (1.6):** every algorithm matched to MOOG's on average over the keys, with the FM-1's own synth
  and a sung voice.
- **Six more on ALGORITHM (new in 1.3),** after FFT512, where the keys play the voice itself:
  - **RING**: the synth times the voice (ring modulation); **RINGSINE**: the same with sine waves for the synth, a far
    simpler spectrum (the envelope and the LFO still shape it).
  - **COMB**: no synth; each note a comb filter tuned to it on the voice, RES its feedback (0.84 at 0.50, up to 0.999 at 1.00:
    it rings early).
  - **LPC**: the voice analysed in real time (linear prediction, after Mark Cartwright's LPC-Toolkit and the author's
    lukelpc) and resynthesised from a band-limited pulse train through an all-pole filter, transposed by the keys
    (monophonic; C4 untransposed). VOCODER's knobs: ORDER, GAIN, UNVOICED, GLIDE.
  - **PSOLA**: each note a transposition of the voice by its pitch (pitch-synchronous grains), with a pitch GRID
    (auto-tune-like, of variable strength) and the GRAIN size.
  - **HARMONIZE**: each note a transposition by resampling, two crossfading taps on a short delay (the author's gen~
    harmonizer; no pitch tracking), with WINDOW, DELAY and FEEDBACK.
  - On LPC, PSOLA and HARMONIZE GAIN is squared (x4, +12 dB, at 0.50); no note, nothing. FREEZE holds every one of
    them. Their bars show the notes sounding, 88 from A0 to C8, each as loud as its voice.
- **Shaping (new in 1.2):** SHIFT moves the voice's spectrum up or down the bands or bins (inharmonic on purpose);
  VOCODER 2 sets the followers' ATTACK (0.5 ms .. 0.5 s) and RELEASE (5 ms .. 5 s; on the FFTs, how fast each bin's
  level moves), 2 ms / 20 ms by default as MOOG's, and SPREAD.
- **The carrier:** a 6-voice synthesizer, two oscillators a voice (each a crossfade from a saw / triangle to a pulse,
  one SHAPE knob for both), oscillator 2 detuned in coarse and fine steps; a low-pass / high-pass filter on one knob,
  with key tracking, envelope and LFO; an ADSR; an LFO (sine, saws, triangle, square, random) for vibrato, the filter
  and the amplifier, free or synced to the tempo. Or the carrier comes in on USB channel 2 (GLOBAL: CARRIER
  INPUT EXTERNAL).
- **Arpeggiator and hold:** up, down, up-down, random, as played; 1/4 to 1/32 with triplets; 1 to 4 octaves; SEQ
  holds the chord.
- **Mix and reverb:** the dry carrier, the vocoder and the dry voice, then a tight stereo reverb.
- **MIDI:** notes in with velocity and out from the keys, on a channel (or OMNI); a CC for every control, in and out;
  PLAY as the transport with MIDI clock out; an incoming clock followed (the arpeggiator and the synced LFO lock to
  it). FREEZE on CC 64, so a sustain pedal freezes; ALGORITHM 81, ATTACK 82, RELEASE 83, SHIFT 84; the 1.3 knobs 88 .. 95,
  118.
- **Accessible:** speaks through the [fm1-reader](https://github.com/charlesvestal/fm1-reader) screen reader: connect
  the FM-1 by USB, open <https://charlesvestal.github.io/fm1-reader/> in Chrome or Edge, and every page, value,
  message and the USB stream's state is spoken in full words. The FM-1 stays silent on USB until a reader asks. A
  MIDItoSpeech device file for [synthaccess](https://github.com/IDMNYU/synthaccess) speaks every control it sends, in
  the screen's words: [docs/synthaccess/](docs/synthaccess/) (how to use it).
- **Settings kept:** SAVE held stores every setting (and the carrier preset in use); they come back at power-on.

## Playing it

| Control | |
| --- | --- |
| Keys, OCT− / OCT+ | the synth (6 voices), three octaves either way |
| SELECT | the pages: VOCODER, VOCODER 2, OSC 1, OSC 2, FILTER, ENV, LFO, LFO 2, ARP, REVERB, MIX, GLOBAL (CARRIER INPUT, OUTPUT, USB, SCREEN OUT), MIDI |
| KNOB 1–4 | the page's four controls (VOCODER: RES / SMOOTH, GAIN, NOISE, SHIFT; on LPC: ORDER, GAIN, UNVOICED, GLIDE; PSOLA: GRID, GAIN, GRAIN; HARMONIZE: WINDOW, GAIN, DELAY, FEEDBACK; VOCODER 2: ATTACK, RELEASE, SPREAD) |
| ALGORITHM | MOOG, ROLAND, KORG, PAIA, EMS, BARK, FFT128, FFT512, RING, RINGSINE, COMB, LPC, PSOLA, HARMONIZE (VOCODER's top row shows it) |
| HOME | VOCODER; on it, VOCODER 2 (held in the first 3 s after power-on: USB MIDI only, a way to the update path; held later: the carrier preset reverted) |
| ENV, FX, LFO, GLO | jump to ENV, REVERB, LFO / LFO 2, MIX / GLOBAL / MIDI |
| REC | FREEZE the vocoder's shape |
| SEQ, ARP | hold; the arpeggiator (held: its page; with PRESETS: the tempo) |
| PLAY | the transport (MIDI Start, clock, Stop) |
| PRESETS | the carrier presets: F1..F16, U01..U32 (with ARP held: the tempo) |
| EDIT, SAVE | the dropout counters to zero; SAVE tapped: store a carrier preset (slot, name), held: store every setting |
| MASTER | the speaker and headphone level |

## A USB microphone

1. On the GLOBAL page (GLO twice), turn **KNOB 3, USB,** to **MIC**. The footer says `USB MIC: PLUG IN A MIC`.
2. Plug the microphone in through a **powered USB-C OTG adapter**: the FM-1 does not power its USB port, so the
   adapter needs a 5 V charger (or power bank) on its power input. An adapter with a hub inside is fine.
3. The footer shows the microphone's name (`MIC: SENNHEISER XS LAV USB-C`), VOCODER's MIC row `44.1K`; play.

- While on MIC there is no computer on the port (no USB audio, USB MIDI, screen reader or updates), and the speaker
  plays even with OUTPUT on USB. USB back to COMPUTER gives the port to a computer again, without a restart.
- **Not kept:** every power-on starts on COMPUTER, so the installer always finds the FM-1.
- Tried: the Sennheiser XS Lav USB-C through a powered OTG adapter with a hub inside. Not supported: a hub behind a
  hub, low-speed devices, 24-bit-only microphones; the footer and the MIC row say which. `NO MIC: POWERED ADAPTER?`:
  nothing on the port at all, usually no power.

On the computer: send the voice to the FM-1's **channel 1** (left). The status row shows the load (CPU, and VOC for
the vocoder's own share); VOCODER's top row shows the algorithm and the port (`HOST 44.1K`, `MIC NONE`), and counts
dropouts in red, if any.

The vocoder's design is the author's (a Max gen~ patch), reimplemented here; Max's export of it is not part of this
repository (its output is kept as test data). Built on the **FM-1 Firmware Kit**: the platform of
[Felucca](https://github.com/hugelton/Felucca) (Leo Kuroshita, Hügelton Instruments) as
[M-Vave-OP1](https://github.com/janschulten/m-vave-op1) runs it, with the arpeggiator, reverb and screen-reader link
of the author's [Solinaesque](https://github.com/rev3rend/solinaesque) and
[Percolator](https://github.com/rev3rend/percolator). The USB audio output of the host (the FM-1 as a speaker) is new
in this firmware, and so is the USB microphone host, whose connection code comes from
[ChoralRoot](https://github.com/Quixotic7/ChoralRootFM1)'s USB MIDI host (itself
[Melodee](https://github.com/keremimo/melodee)'s).

```
firmware/
  hal/        header-only HAL: every register access lives here          (platform, from Felucca)
  loader/     the update loader that writes a new app                     (platform, from Felucca; do not touch)
  src/        boot, main loop, audio ISR, USB-MIDI and USB audio, update  (platform; USB audio from the host added)
              entry, flash, display and drawing, panel map, record store
  app/        app.h: the contract; app.c and its files: this firmware
docs/         SPEC.md (what the firmware does), synthaccess/ (MIDItoSpeech), PROJECT.json (the setup)
tests/        host tests: the platform's update path, input, USB, store; the app and the vocoder on a simulated FM-1
web/          the web installer (with "Return to official V15") and the browser emulator
tools/        build, package, install, the font generators, the vocoder's reference, the MIDItoSpeech sidecar
.claude/      Claude Code skills: fm1-platform (rules, budgets, tests, safety), graphify (code graph)
```

## Screens

Simulated screenshots, drawn by the host tests from the firmware's own drawing code (`tests/run_tests.sh`, at 2x the display's 240 x 240).

![VOCODER: the bands while vocoding, FREEZE: the bands held, The FFT512 algorithm, BARK, OSC 1, GLOBAL: USB and SCREEN OUT](docs/images/overview.png)

<p>
<img src="docs/images/vocoder2.png" width="240" alt="VOCODER 2" title="VOCODER 2">
<img src="docs/images/harmonize.png" width="240" alt="HARMONIZE" title="HARMONIZE">
<img src="docs/images/korg.png" width="240" alt="KORG" title="KORG">
<img src="docs/images/roland.png" width="240" alt="ROLAND" title="ROLAND">
<img src="docs/images/lpc.png" width="240" alt="LPC" title="LPC">
<img src="docs/images/osc2.png" width="240" alt="OSC 2" title="OSC 2">
<img src="docs/images/filter.png" width="240" alt="FILTER" title="FILTER">
<img src="docs/images/env.png" width="240" alt="ENV" title="ENV">
<img src="docs/images/lfo.png" width="240" alt="LFO" title="LFO">
<img src="docs/images/lfo2.png" width="240" alt="LFO 2" title="LFO 2">
<img src="docs/images/arp.png" width="240" alt="ARP" title="ARP">
<img src="docs/images/reverb.png" width="240" alt="REVERB" title="REVERB">
<img src="docs/images/mix.png" width="240" alt="MIX" title="MIX">
<img src="docs/images/midi.png" width="240" alt="MIDI" title="MIDI">
<img src="docs/images/mic.png" width="240" alt="A USB microphone as the voice" title="A USB microphone as the voice">
<img src="docs/images/preset_save.png" width="240" alt="Saving a carrier preset" title="Saving a carrier preset">
</p>

## Build, test, try

```sh
sh .claude/skills/fm1-platform/scripts/setup_env.sh --emsdk   # once: toolchain, SDK files, Emscripten
./build.sh                                                     # build/firmware.fwsc (macOS: Docker running)
tests/run_tests.sh                                             # host tests (macOS: tests/run_tests_mac.sh)
sh web/emu/build.sh && python3 -m http.server -d build/emu 8000   # the emulator: http://localhost:8000/
```

Details: [BUILDING.md](BUILDING.md). With Claude Code, the `fm1-platform` skill holds the rules for every change.

## Saving, and other firmwares on the same FM-1

The FM-1 keeps saved data in a store of 36 flash slots that stays when another firmware is installed. This firmware keeps its settings in slot 0 and the 32 user presets in slot 1. Each of its records carries this firmware's own tag, so it never reads another firmware's data as its own (it starts from its defaults instead). But saving here **overwrites** whatever another firmware kept in the same slots: Solinaesque, Attractors, Blue Vocoder, Wavegrains and Percolator all use slot 0, and most of them slot 1. Other firmwares may use these slots too. Keep the presets of one firmware before saving in another.

## Safety

The FM-1 has **one firmware bank and no recovery button**. A firmware that does not start needs extra hardware to
recover. So the working order is always **host tests → browser emulator → careful install**, never the reverse.

- The platform keeps the ways back: the boot guard sends the unit to the chip's boot mode (`WL80UBOOT`) after two
  failed boots; OCT− and OCT+ held 5 s does the same on purpose; the update entry accepts a new package over USB
  while the firmware runs (HOME held at power-on presents the plain MIDI device, if a computer will not take the
  audio one). Do not remove or bypass them, and do not change `firmware/loader/`, the boot guard, the package
  identity (`FM-1_6465`) or the update path.
- Have the recovery hardware at hand for an install of a changed firmware:
  [FM-1-transporter](https://github.com/kurogedelic/FM-1-transporter) (a Seeed XIAO RP2040 on the FM-1's USB lines,
  which reads and writes the flash from the boot mode). Back up the flash first.
- Way back while a firmware still starts: `python3 tools/fm1_install.py --stock`, the web installer's "Return to
  official V15", or M-VAVE's own updater.

## Licence

GPL-3.0-only, as Felucca. Copyright (C) 2026 R. Luke DuBois; the platform: Leo Kuroshita (Hügelton Instruments) and
the M-Vave-OP1 contributors. Keep the licence headers, credit Felucca (and M-Vave-OP1) wherever you publish, and give
your users the source. Details and third-party parts: [LICENSING.md](LICENSING.md).

M-VAVE and FM-1 are trademarks of their respective owners. This firmware is not affiliated with or endorsed by them,
nor by Hügelton Instruments.
