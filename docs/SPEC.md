# Blue Vocoder: specification

## What it is

Blue Vocoder will be a vocoder for the M-VAVE FM-1: its **modulator** streams in from a computer over USB audio, its
**carrier** is a polysynth inside the unit. The FM-1 has no analog audio input and this firmware never turns on
the Bluetooth radio, so USB is the only way audio gets in.

**v0.1 is the USB audio test, nothing else:** the FM-1 is a class-compliant USB audio device in both directions.
What the computer sends to it comes out of the speaker and the headphone jack **and goes straight back to the
computer over USB**, so the round trip can be measured on the computer (the author's Max/MSP patch). No synth, no
test signals, no settings. The vocoder (its DSP algorithm is the author's own, given at that stage: nothing here
assumes a design) comes after v0.1 has run on hardware.

## USB

One device named **"Blue Vocoder FM-1"** (the USB product string: what macOS calls the audio and MIDI devices; it
keeps "FM-1" because the installers only probe MIDI ports whose name matches `fm-1|felucca|...`), VID 1209 PID 0001,
bcdDevice 3.D8 (3.58 until 1.4: + 0.80 for the 4-channel input, so a host does not reuse a cached layout):

| Interface | What | Endpoint |
| --- | --- | --- |
| 0 | audio control: input terminal 1 (line) → output terminal 2 (USB streaming); input terminal 3 (USB streaming) → output terminal 4 (speaker) | — |
| 1 | MIDI streaming (as the kit: notes in, the update path's SysEx) | 0x01 OUT, 0x81 IN, bulk |
| 2 | audio streaming **to the host** (the FM-1 as a microphone), alt 1 | 0x84 IN, isochronous asynchronous, 368 B (184 until 1.4) |
| 3 | audio streaming **from the host** (the FM-1 as a speaker), alt 1 | 0x04 OUT, isochronous adaptive, 184 B |

- Both streams: 16-bit PCM at 44.1 kHz only. To the host 4 channels (1.4; stereo before): 1–2 the sound, 3–4 the
  screen (SCREEN OUT, below); from the host stereo.
- To the host: Felucca's proven path (`FELUCCA_UAC`, 48 kHz off). Async: each 1 ms packet carries 44 or 45 frames,
  ±1 when its ring drifts, so the host follows the FM-1's clock.
- From the host: new in this firmware (`FELUCCA_UAC_OUT`, `firmware/src/usb.c`), on EP4's receive side
  (`fm1_usb_ep4_rxbuf`). Adaptive: the host sends 44.1 kHz by its own clock. The FM-1's I2S runs at ~44,117.6 Hz
  (~400 ppm faster), so the app resamples (below). Polled every 0.5 ms in the TIMER5 ISR (the platform's USB poll).
- **USB MIDI only (safe mode):** HOME held for 0.5 s within the first 3 s after power-on re-enumerates the FM-1 as
  the plain MIDI device (exactly the kit's MIDI-only descriptors), until the next power-on. The way to the update
  path if a computer does not take the audio device.
- The AC collection lists the streaming interfaces before MIDI (Felucca's #67: macOS ≤ 15's AppleUSBAudio parser).

## Audio path

- **From the host:** each packet goes into a 1024-frame ring (in the TIMER5 ISR). The audio ISR reads it through a
  linear-interpolation resampler whose rate a PI loop steers on the ring's fill at the start of each half buffer
  (target **256 frames**). The rate settles at the clocks' ratio; near 1:1 the interpolation is close to
  transparent but **not bit-exact**.
- A new stream primes to the target before it plays (fading in over 32 frames). If the ring runs dry, the last
  frame fades out and the ring primes again. That counts as an **underrun** only if packets come back within 20 ms;
  20 ms without packets means the host stopped (not counted). A packet that does not fit is dropped (an
  **overrun**); empty or oversized packets count as bad.
- **To the speaker and headphones:** the stream × the MASTER pot (read by the app, as in Percolator), saturated.
- **Back to the host:** the same stream at **unity, before MASTER** (`uac_tap`), so the computer gets back what it
  sent (resampled to the FM-1's clock and back by the host).
- **Latency inside the FM-1** (expected, not yet measured on hardware):
  - the ring: about 3 to 6 ms (the target 256 frames at a half's start, 128 taken at once);
  - the output: up to one more 2.9 ms half buffer;
  - the path back to the host: about 3 to 6 ms in its ring.
  
  Tunable: `RX_TARGET` in `firmware/app/usbin.c`. 192 ran clean in the simulation with 22 frames to spare.
- MIDI in is read and dropped. The keys light their LEDs only.

## Screen (240 × 240, the ICE palette: dark blue)

One page, drawn lazily by rows:

| Row | Shows |
| --- | --- |
| Top bar | name, version, a state dot (dim: USB MIDI only; grey: idle; blue: streaming; warm: simulated) |
| FROM HOST | OFF: USB MIDI ONLY / IDLE / 44.1K 16-BIT STEREO / SIMULATED 44.1K |
| IN L, IN R | the stream's peak meters (−60..0 dBFS, a 1 s hold, red at −1 dBFS) |
| BUFFER | the ring's fill (frames, ms), a bar with the target and the half-start fill's range |
| DROPS | underruns, overruns (+ bad packets), at most "99999+" |
| CLOCK · UP | the resampler's rate against 1:1 in ppm, the stream's uptime |
| TO HOST | IDLE / OPEN / RECORDING (the host reads), its glitches (Felucca's counters) |
| SPK L, SPK R | the speaker's peak meters (after MASTER) |
| Footer | hints, or for 2 s what just happened |

## Controls

| Control | v0.1 |
| --- | --- |
| EDIT | reset the counters (drops, clips, the stream back's glitches) |
| HOME held 0.5 s in the first 3 s after power-on | USB MIDI only until power-off (above) |
| MASTER pot | speaker / headphone level (not the stream back to the host) |
| keys, other buttons | their LEDs light while held; nothing else |
| encoders | nothing |
| OCT− + OCT+ held 5 s | recovery (the platform's) |

## Stored

Nothing in v0.1.

## Tests (host, emulator)

- `tests/usb_desc_test.c`, this build's layout (`-DT_OUT=1`): the descriptors as a host parses them:
  - the interfaces, the endpoints, the terminals, the format, the AC header's length;
  - macOS ≤ 15's parser model;
  - the update path's SysEx on EP1;
  - the MIDI-only mode giving the kit's MIDI device byte for byte.
- `tests/app_test.c`, through `uac_out_packet` (what usb.c calls per packet) and a simulated host (a 220 Hz sine
  left, a 110 Hz saw right):
  - the echo to the speaker and back at unity, MASTER;
  - priming, gaps, stops, overruns, bad packets;
  - a host 400 ppm slow and 500 ppm fast for 30 s without a dropout, the rate's mean within 20 ppm;
  - the screen and its layout, HOME, `app_audio_stop`.
- Not testable off the unit:
  - EP4's receive side (no code has received isochronous data on this chip through this stack before);
  - the real packet timing;
  - what macOS / Windows / Linux make of the device;
  - the latencies.

## Milestones

- **v0.1 (this):** USB audio in and out, echoed. **Installed and working (2026-11-27):** macOS lists the device's
  audio input and output; no dropouts; the CLOCK reads a few hundred ppm negative (the FM-1's clock faster than
  the Mac's, as expected). The Max patch measures a round trip of 800..1200 samples with a 32-sample I/O vector
  (~700..1100 samples, 16..25 ms, beyond the Mac's own two vectors). Then: renamed "Blue Vocoder FM-1" (installed: macOS shows the new name).
- **v0.2: the vocoder, first sound** (specified 2026-11-27, below: "v0.2").
- **Later** (asked for 2026-11-27):
  - **Output routing:** internal (the speaker, or the headphone jack when headphones are in: the FM-1 mutes its
    speaker in hardware then, confirmed on the unit), USB (the stream to the host), or both. The control and
    whether it is stored: to decide then.
  - Keep the USB product name "Blue Vocoder FM-1" (the installers need its "FM-1").
  - A menu option: the modulator from the left channel only, and a sidecar carrier ("program") on the right that
    bypasses the synth.
  - `gain` into an overdrive-type stage for more push; the noise perhaps moved into the synth.

## v0.2: the vocoder, first sound

The author's vocoder, from their Max gen~ patch (`../sources/lukevocoder`: `Vocoder.cpp` exported by gen~,
`vocoderchannel.gendsp`, `genreson.gendsp`, `lukevocoder.maxpat`), reimplemented for the FM-1 (not the exported code):

- **Carrier** (gen's in 1): the internal synth. **Modulator** (in 2): the USB input's channel 1 (left; L + R summed until 2026-11-28).
- **16 bands**, constant Q, centers 104.5, 179.5, 226, 284.5, 358.5, 452, 569.5, 717.5, 904, 1139, 1435, 1808,
  2260, 2852, 3616, 4556 Hz. Per band: the modulator through a two-pole resonator (gen's `reson`:
  y = (1 − r)(x − r·x[n−2]) + 2r·cos ω·y[n−1] − r²·y[n−2], r = exp(−2π·(Fc / Q) / sr)), its absolute value through an
  envelope follower (`slide`: up 2 ms, down 20 ms), a latch (the freeze), times the carrier through the same
  resonator, DC-blocked. The 16 summed; mono out to both sides.
- **Q** from `res`, smoothed by three one-pole filters (gen: coefficient sin(188.5 / sr), ~30 Hz).
- **Carrier stage:** carrier × `gain`, plus white noise × `noise` × an envelope follower on the gained carrier (up
  10 samples, down 400).
- **Controls:** KNOB 1 `res` (Q 15..50, default 15), KNOB 2 `gain` (1..50, default 5), KNOB 3 `noise` (0..1, default
  0), each a 0..1 knob mapped linearly onto gen's range (to be tuned by ear). **REC** toggles the **freeze** (gen's
  `sw1`: the envelopes held: speak a vowel, hold its shape, play through it), REC's LED lit while frozen. MASTER:
  the internal output's level.
- **KNOB 4 `spread`** (0..1, added 2026-11-27): 0 mono; towards 1 the odd bands (band 1 = 104.5 Hz) fade out of the
  right side and the even ones out of the left (1: odd left, even right). The near side at unity, the far side at
  1 − spread, both × √(2 / (1 + (1 − spread)²)) so the two sides together keep the mono level (+3 dB a side at 1;
  each side's own level then follows the voice's spectrum).
- **The synth (test carrier):** a sawtooth, **16 voices**, played by the keys (OCT− / OCT+ shift octaves) and by
  MIDI notes in (any channel); the keys also send their notes out over USB-MIDI. No envelope, no filter: notes on
  and off, with only a band-limited saw (PolyBLEP) and a 2 ms ramp at note-on and -off against clicks. The oldest
  voice is taken when all 16 sound.
- **Output:** the vocoder to the internal output (MASTER) and to USB (unity), for recording in Max; the
  internal / USB / both choice to follow.
- **Implementation:** single-precision float on the FPU (`FM1_FPU`). The band coefficients are recomputed per
  32-frame block from the smoothed Q, not per sample as the export does (its exp and cos per band per sample). The
  same signals through the author's export (compiled on the computer, outside the repo) and through the FM-1's
  code are compared in the host tests, against stored reference output.
- **Screen:** the stream from the host (state, dropouts), the voice's meter (PROGRAM, VOICE before 1.6), the 16 bands' envelopes as bars (held
  and in the accent colour while frozen), `res` / `gain` / `noise` (0..1; turning one shows gen's value: "RES 0.25 ·
  Q 23.8", "GAIN 0.08 · X4.9"), FREEZE, the voices sounding, the octave, **CPU** (the whole audio ISR) and **VOC**
  (the vocoder's filter bank alone, timed with TIMER4 around it), both a share of a half buffer averaged over
  ~93 ms, red over 80 %; the output meter.
- **Output level:** the vocoder's output × 2 (`MAKEUP`, `firmware/app/sound.c`), then a soft clip above −6 dBFS; the
  synth's voices peak at −12 dBFS each. To be tuned by ear.
- **Built and installed (2026-11-27):** the port matches the gen~ export to about −80 dB (`tests/vocoder_test.c`).
  On the unit it sounds right (the author); the load peaks at **CPU 41 %** (the whole audio ISR), of which **VOC
  31 %** is the 16-band filter bank, so the synth, the USB streams and the rest take ~10 %: ~59 % left.
- **Install from the shell:** `python3 tools/fm1_install.py build/firmware.fwsc` with Miniconda's `python3` (it has
  `mido` and `python-rtmidi`), as in the author's other FM-1 projects.

## v0.3: the carrier synth, pages, reverb (specified 2026-11-27)

The test saw becomes a Jupiter-style synth; the vocoder (v0.2) is unchanged and its noise stays in the vocoder (so
a user-supplied carrier later gets it too); a tight stereo reverb after the vocoder.

**Voices:** 6 (8 at first: with the vocoder above 80 % CPU and audible, 2026-11-28), each two oscillators → a 2-pole non-resonant low-pass → an amplifier. Played by the keys (OCT− / OCT+)
and MIDI notes in; the oldest voice is taken when all 8 sound. Float on the FPU.

**Oscillators** (both alike): WAVE crossfades the saw side into the pulse side; SHAPE is the saw's symmetry (0 a
rising saw, 0.5 a triangle, 1 a falling saw) and the pulse's width (0.5 square; kept within 3..97 %). Both sides
come from one band-limited pulse (PolyBLEP): the pulse itself, and its integral (a leaky, level-normalised
integrator: the variable-symmetry saw / triangle), so every shape is alias-free. Oscillator 2: COARSE −24..+24
semitones, FINE −50..+50 cents from oscillator 1. MIX: 0 oscillator 1 only, 0.5 both, 1 oscillator 2 only.

**Filter** (per voice; changed 2026-11-27 to Percolator's one-knob form): FILTER 0..0.5 a low-pass from 199 Hz up to
18 kHz, 0.5 off (bypassed), 0.5..1 a high-pass from 20 Hz up to 5.1 kHz; 2-pole, non-resonant (Q 0.707), a TPT
state-variable filter (high-pass = x − k·band − low). KEY TRACK 0..100 % of oscillator 1's pitch (the cutoff follows
the note from C4); ENV the ADSR, 0..+6 octaves; LFO 0..±3 octaves: in either mode they move the cutoff up (the
envelope opens a low-pass and thins a high-pass); at OFF nothing. Coefficients per voice per 32-frame block. The
page's bar grows from the middle (LP left, HP right). A v0.3 settings record's CUTOFF loads as the nearest
low-pass (fully open: OFF; record version 2).

**ADSR** (one setting, a running envelope per voice): ATTACK 1 ms..5 s, DECAY 1 ms..5 s, SUSTAIN 0..1, RELEASE
1 ms..8 s (exponential curves); the amplifier's envelope and, by ENV, the cutoff's.

**LFO** (one, shared, free-running): RATE 0.05..20 Hz (exponential); SHAPE sine, rising saw, falling saw, triangle,
square, random (sample and hold, a new value each cycle), a detent each on KNOB 2. VIBRATO 0..±1 semitone on both
oscillators; the filter's amount is FILTER's LFO; VCA 0..1 crossfades the amplifier from the ADSR (0) to the LFO
(1: the level follows the LFO, 0..1, while a key is held, with the ADSR's release after). Later: MIDI clock sync
and routes to the vocoder's parameters.

**Arpeggiator and hold** (Solinaesque's, without chord memory): ARP tap on / off, ARP held 0.5 s its page; modes
up, down, up-down, random, as played; rate 1/4, 1/8, 1/8T, 1/16, 1/16T, 1/32; octaves 1..4; gate 10..100 %; the
internal tempo 40..240 BPM (ARP held + PRESETS); MIDI clock in followed while it comes (start / stop / continue).
SEQ toggles hold (the released keys keep sounding; a new chord after all keys are up replaces the held one). The
keys' notes, or the arp's, go out over USB-MIDI. Later: PLAY as the transport, MIDI clock out.

**Reverb** (stereo, after the vocoder and spread): Solinaesque's four-line feedback delay network behind two
allpass diffusers, with shorter lines (~23..35 ms) for a tight room; MIX 0..1, SIZE 0..1 (the decay), DAMP 0..1
(the high end's loss). Lines 1 + 3 left, 2 + 4 right. Tails end in exact silence.

**Pages** (KNOB 1..4 each):

| Page | KNOB 1 | KNOB 2 | KNOB 3 | KNOB 4 |
| --- | --- | --- | --- | --- |
| VOCODER (home) | RES | GAIN | NOISE | SPREAD |
| OSC 1 | WAVE | SHAPE | MIX | — |
| OSC 2 | WAVE | SHAPE | COARSE | FINE |
| FILTER | FILTER (LP / OFF / HP) | KEY TRACK | ENV | LFO |
| ENV | ATTACK | DECAY | SUSTAIN | RELEASE |
| LFO | RATE | SHAPE | VIBRATO | VCA |
| ARP | MODE | RATE | OCTAVES | GATE |
| REVERB | MIX | SIZE | DAMP | — |
| MIX | CARRIER (the dry synth) | VOCODER | PROGRAM (the dry modulator) | — |
| GLOBAL | CARRIER INPUT (INPUT before 1.6): INTERNAL / EXTERNAL | OUTPUT: INTERNAL / USB / BOTH | USB: COMPUTER / MIC | SCREEN OUT: OFF / ON (1.4) |

SELECT turns through them; HOME goes back to VOCODER; ENV, LFO, FX (REVERB) jump to theirs, GLO to MIX and on a
second press to GLOBAL, ARP held to ARP.

**MIX** (added 2026-11-27; renamed 2026-11-28): CARRIER (the dry synth), VOCODER, PROGRAM (the dry modulator: the
USB input's channel 1, left), 0..100 %; defaults 0 %, 100 %, 0 %.

**CPU** (2026-11-28): with six notes the render overran its half buffer (>300 DROPS in 10 s, glitches). The
disassembly showed the synth's per-sample helpers (`osc_tick`, `sy_blep`) left as calls by `-Os` (two oscillator
calls and four PolyBLEP calls per voice per sample, ~250 instructions a voice-sample); now forced inline
(`SY_HOT`): the voice loop ~120 instructions, no calls (estimated 2.5..3x cheaper a voice). To be measured on the unit.

**USB audio under load** (found 2026-11-28: the dry PROGRAM garbled, breaking up): the platform's USB poll (2 kHz,
TIMER5) waited for the render to end; at v0.3's load a render takes ~1.2 ms of each 2.9 ms half, longer than the host's
1 ms between packets, so a packet was overwritten before it was read (a jump in the audio; the vocoder's slow
envelopes hid it). Now the two isochronous endpoints are served from TIMER5 nested in the render too
(`usb_audio_nested`, as Felucca served its audio input), and the HOST row's DROPS counts packets lost at the
endpoint as well (EDIT: from a baseline, the USB side's counters are its own). Summed before the reverb (all three go through it),
then the soft clip. The vocoder's ×2 make-up is inside its level; the dry synth and voice are at unity at 100 %.
Stored with the settings (appended to the record: an older record leaves them at their defaults). REC: the freeze (as v0.2); SEQ: hold; ARP: the arp; OCT− / OCT+: the octave; EDIT: the counters; SAVE: store
every setting (one record, loaded at power-on; SAVED / SAVE FAILED shown); HOME at power-on: USB MIDI only (as
v0.1). The vocoder's page keeps the bands, the meters and the status; the others show their four values with bars.

**Output routing** (GLOBAL): INTERNAL (the speaker / headphones only), USB (the stream to the host only), BOTH.

**Input** (GLOBAL, added 2026-11-28, above OUTPUT): the modulator (and PROGRAM) is always USB input channel 1 (left).
INTERNAL (default): the carrier is the synth. EXTERNAL: the carrier is USB input channel 2 (right); the synth is off (its notes end, it costs nothing, the keys do nothing; the status row shows
EXT); MIX's CARRIER is then the dry external carrier, and the vocoder's noise follows it. Stored with the settings.

**CPU:** 8 voices of two oscillators and a filter is about the vocoder's work again: a full chord may peak at
~70..80 % with the vocoder, USB and the reverb; voices cost only while sounding. Measured in the emulator first,
then CPU / VOC on the unit; if too heavy: 6 voices, or a cheaper filter.

**Built (2026-11-27), as the code has it:**
- Oscillators start from silence in the middle of their longer straight segment (the saw side's integral is 0
  there): no DC step at a note's start (at phase 0 the band-limiting of a narrow segment shifts the integral: a
  −0.16 offset draining over 0.2 s, a thump through the filter; now within 2 %).
- ATTACK is the time to the peak (the curve aims at 1.2 and stops at 1); DECAY and RELEASE reach −35 dB in their
  time. The LFO's VCA: the amplifier = the envelope × (1 − VCA + VCA × the LFO's 0..1), so at 1 a sustained note
  follows the LFO and the release still ends it.
- The vocoder's defaults (2026-11-27): RES 0.5, GAIN 0.5, NOISE 0.2, SPREAD 0.5.
- The defaults: oscillator 2 at +6 cents (a slight Jupiter-style beat), MIX 0.5, the filter off, ADSR 1 ms /
  70 ms / 1 / 90 ms, LFO 1 Hz sine at 0, arp up 1/16 1 octave 50 % at 120 BPM, reverb 0.2 / 0.4 / 0.5, output BOTH.
- Reverb lines 1031, 1153, 1301, 1489 samples (23..34 ms), allpasses 241 and 83; 20 KB of pool.
- The settings record: a version byte, then every parameter (33 bytes).

## MIDI (added 2026-11-28)

- **Notes:** the keys send note-on / off (velocity 100) on the MIDI page's CHANNEL (OMNI: channel 1), or the
  arpeggiator's notes with the arp on; MIDI notes in (USB and TRS) on the channel (OMNI: any) play the synth with
  their velocity (a voice's level × velocity / 100; the keys play at 100). Notes received are not echoed.
- **CCs, in and out:** every parameter on the pages has a CC (0..127 onto its range): RES 71, GAIN 26, NOISE 27,
  SPREAD 28; OSC 1 WAVE 12, SHAPE 13, MIX 14; OSC 2 WAVE 15, SHAPE 16, COARSE 17, FINE 18; FILTER 74, KEY TRACK 19,
  ENV 20, LFO 21; ATTACK 73, DECAY 75, SUSTAIN 70, RELEASE 72; LFO RATE 76, SHAPE 22, VIBRATO 77, VCA 78, SYNC 79;
  ARP MODE 102, RATE 103, OCTAVES 104, GATE 105, TEMPO 106; REVERB MIX 91, SIZE 116, DAMP 117; CARRIER 85, VOCODER 86,
  PROGRAM 87; 1.2: ALGORITHM 81 (0..127 over the eight), VOCODER 2 ATTACK 82, RELEASE 83, SHIFT 84 (64 none, the ends
  the algorithm's reach); 1.3: LPC ORDER 88, UNVOICED 89, GLIDE 90; PSOLA GRID 92, GRAIN 93; HARMONIZE WINDOW 94,
  DELAY 95, FEEDBACK 118 (ALGORITHM's 0..127 over the fourteen). Switches (≥ 64 on): FREEZE 64 (a sustain pedal; 80 before 1.2), ARP 107, HOLD 108. CC 120 /
  123: every note off. A knob turned (and
  FREEZE, ARP, HOLD, the tempo) sends its CC (MIDI OUT on); a CC received sets the value and is not sent back. The
  GLOBAL and MIDI settings have none.
- **Clock and transport:** PLAY starts and stops the transport: MIDI Start, clock at 24 a quarter of the internal
  tempo (CLOCK OUT on), Stop; the arp steps on its ticks; PLAY's LED lit while it runs. CLOCK: INTERNAL (an incoming
  clock ignored), EXTERNAL (only an incoming clock: the arp waits for one), AUTO (default: an incoming clock followed
  while it comes, the internal one 0.5 s after it stops; PLAY then stops / continues the arp, nothing is sent, PLAY's
  LED blinks). A start (PLAY or MIDI Start) restarts a synced LFO's cycle.
- **LFO 2 page** (LFO pressed again): SYNC: FREE (RATE in Hz) or a cycle of 4 BARS, 2 BARS, 1 BAR, 1/2, 1/4, 1/8,
  1/16, 1/4., 1/8., 1/4T, 1/8T, 1/16T of the tempo now (the incoming clock's while following one).
- **MIDI page** (GLO a third time): CHANNEL (OMNI, 1..16), CLOCK (INTERNAL / EXTERNAL / AUTO), CLOCK OUT (on), MIDI OUT
  (on: notes and CCs). Stored with the settings.

## Accessibility (added 2026-11-28)

- **FM-1 Screen Reader** ([fm1-reader](https://charlesvestal.github.io/fm1-reader/), Charles Vestal's protocol,
  version 1): `firmware/app/sr.c` (Percolator's, unchanged but for the name) answers its HELLO over USB-MIDI SysEx
  and sends nothing until one comes (a DAW on the port sees no bytes). `speak.c` says what changed, in full words:
  a page (its name and values: "filter page. filter off, key track 0 percent, envelope 0.00, L F O 0.00"), the
  footer's messages once they settle (a knob: "oscillator 2 coarse plus 7 semitones"; a button: "freeze on, the
  shape held"; a failure or USB MIDI only as a warning, said whole), the USB audio stream starting and stopping, and
  on HELLO or WHERE the whole screen (the page, then freeze, hold, arpeggiator, voices, octave, the stream, the CPU),
  in parts of at most 160 characters. Platform hooks as Percolator's: `app_sysex` (app.h, main.c before the update
  entry), the SysEx stand-ins in `tests/host_platform.h`.
- **MIDItoSpeech** (IDM NYU [synthaccess](https://github.com/IDMNYU/synthaccess)): `docs/synthaccess/BlueVocoder.json`
  and its README; every CC the FM-1 sends, each value in the screen's words (generated by `tools/gen_synthaccess.c`
  from the firmware's tables; `tests/synthaccess_check.py` keeps it current).

## v1.0 (2026-11-28)

Everything above, released: `rev3rend/bluevocoder` v1.0 (`bluevocoder-1.0.fwsc`), the web installer on GitHub Pages,
the emulator at https://claude.ai/artifact/Evphbj66eK57joRE7cz4N7.

## More algorithms (1.3, specified 2026-12-14)

After FFT512, in the author's words: RING ("multiplying (time domain) the CARRIER and the PROGRAM signal"), RINGSINE
(the same, "the CARRIER signal is sine waves ... ENVELOPE and LFO still attach"), COMB ("the CARRIER synthesizer is
disengaged, and the keyboard / seq / arpeggiator / etc. instead activate polyphonic comb filters on the output of the
PROGRAM signal ... RES is the feedback coefficient"), LPC (real-time analysis and BLIT / all-pole resynthesis of the
PROGRAM, as the LPC-Toolkit; ORDER, GLIDE, UNVOICED; the keys transpose it monophonically, middle C untransposed) and
HARMONY (the keys trigger real-time transpositions of the PROGRAM, PSOLA, with a pitch grid of variable strength on
KNOB 1 and the grain size on KNOB 3; no note, nothing; renamed **PSOLA**, 2026-12-15, when the author added
**HARMONIZE**: "no fundamental estimation or pitch shifting, merely sampling of the PROGRAM signal using a fixed grain
interval with transposition by resampling (similar to a harmonizer effect) ... a polyphonic application of a short
delay with two taps and a crossfading window function", after their gen~ Harmonizer). Built in two stages, both tried on the unit as they came.

- **RING / RINGSINE**: the synth (RINGSINE: each voice one sine at oscillator 1's pitch, through its filter,
  envelope and VCA) times the voice, sample by sample, mono, trimmed to MOOG's level. RING follows CARRIER INPUT (EXTERNAL:
  USB channel 2 times the voice); RINGSINE and COMB always use the synth.
- **COMB**: a voice per note is a feedback comb on the voice (y = x + g y[n − D], D the note's period with its
  vibrato, linear interpolation; 2048-sample lines, down to ~22 Hz), RES the feedback, 0.999 x RES's fourth root (1.6;
  the author: "logarithmic scaling so that it resonates faster. so if the knob reads 0.5, it should probably be 0.84";
  0.25 -> 0.71, 0.5 -> 0.84, 1.00 -> 0.999: "RES should only go up to 0.999 ... otherwise it'll blow up"; 1.3 had it
  linear and the knob named FEEDBACK, 1.6 calls it RES again), normalised by √(1 − g²) (its
  power gain on a broadband voice undone: the level kept at any feedback; the first build's 1 − g kept the peaks at 1
  and made high feedback ~40 dB quieter: "very very quiet" on the unit), then the voice's filter, envelope and VCA: no
  note, nothing. Its level: levelled with the others (below, 1.6). NOISE goes into the combs,
  following the voice's level. Tested: A3 at feedback 0.95 rings at 220 Hz's harmonics 19 dB over the gaps.
- **FREEZE** in these three holds the voice: its last 2048 samples (46 ms) looped, the seam crossfaded (256).
- No bars on these (no bands); ATTACK, RELEASE, SHIFT, SPREAD do nothing here.
- **The levels (1.6;** the author: "level all of them"): every algorithm's average over six notes (C3 F3 C4 G4 C5 G5)
  matched to MOOG's, through the whole chain: the FM-1's synth at its power-on defaults as the carrier, sung vowels
  ("ah", "ee": a 150 Hz pulse train through three formants, ~−16 dBFS), RES and GAIN 0.5, the reverb off
  (tests/app_test.c `levels()`, within 1 dB). The trims inside each algorithm had matched gen's test signals (three saws,
  three sines), not the synth and a voice, and left them up to 9 dB apart on the unit; one level a vocoder (sound.c
  `SND_LEVEL`, in the vocoder's mix gain: no cost a sample) and the resynthesis trims (resyn.c) put that right. From note
  to note they still differ, up to ~8 dB at the ends of the keys: each bank's bands catch the synth's harmonics
  differently (MOOG itself is ~6 dB louder at C4 than at the notes around it), so the average is what is matched.
- **GAIN on LPC, PSOLA, HARMONIZE** is the output's level, squared: x1 at 0.25, x4 (+12 dB) at the default 0.50, x16
  at 1.00 (the author, 2026-12-15: they were "notably quieter than the other algorithms"). 1.6 (the author, 2026-12-21:
  "still ... too quiet"): their trims had matched MOOG on gen's test carrier, far quieter than the FM-1's synth; measured
  through the whole chain with the synth at its defaults, the simulated voice and a C4 held, they sat 8.6, 5.7 and 7.9 dB
  under MOOG, so the trims went up by that (x2.7, x1.9, x2.5): now level with MOOG at GAIN 0.5 (tests/app_test.c). HARMONIZE's FEEDBACK takes GAIN out, so it holds at any GAIN.
- **The bars, with no bands or bins** (RING, RINGSINE, COMB, PSOLA, HARMONIZE; resyn.c `vc_pub_keys`): 88, A0 .. C8,
  a pixel wide, 2 apart (as FFT512's), each note's height its loudest voice's envelope x velocity / 127 x the LFO's
  VCA, labelled A0 and C8 (the author: "88 bars ... representing the MIDI range of the notes sounding on the
  keyboard"). LPC keeps its reflection coefficients.
- **HARMONIZE** (`resyn.c`): the author's gen~ Harmonizer (sources/fxbank, Harmonizer.cpp; reimplemented, not its
  exported code), polyphonic. The voice into one delay line (16384 samples); each held note reads it with two taps
  half a cycle apart, swept by a phasor at (1 − ratio) / WINDOW (the ratio from C4, x vibrato) across WINDOW on top of
  DELAY, each under clamp(1.1 sin(π phase) − 0.1, 0, 1) and its DC block: transposition by resampling, no pitch
  estimate. A note starts its phasor at 0 (C4: one tap, the voice as it is, as the patch's reset at unison). FEEDBACK
  sends the notes' sum back into the line (to 0.95). FREEZE stops the line. Knobs: **WINDOW** (10 .. 200 ms, 80; the
  patch's fixed 240), GAIN, **DELAY** (0 .. 150 ms), **FEEDBACK**; CCs 94, 95, 118. No note, nothing. Tested: a fifth
  over 200 Hz at 299.7, unison one tap, two notes, feedback bounded, freeze; its level within 1 dB of MOOG's.
- **LPC and PSOLA** (`firmware/app/resyn.c`): the synth's voices sound nothing (their envelopes, velocity, vibrato
  and VCA still run) and play the voice resynthesised; no note, nothing. VOCODER's knobs follow the algorithm: LPC
  **ORDER** (4 .. 32, 16), GAIN (the output's level, x1 at 0.5), **UNVOICED** (the voicing threshold, 0.30), **GLIDE**
  (0 .. 500 ms, 50); PSOLA **GRID** (0 .. 100 %), GAIN, **GRAIN** (1 .. 4 periods, 2); CCs 88 89 90, 92 93.
  - The pitch: YIN (the author's lukelpc, pitch.c) on an eighth-rate copy, 60 .. 800 Hz, its dip's depth the
    aperiodicity (voiced under UNVOICED's threshold, 0.05 .. 0.65).
  - **CPU**: the first build ran the autocorrelation and YIN (~34k multiply-adds each) in two blocks: on the unit
    the audio missed its deadline, dropped buffers, silence. Now the analysis is spread over a frame's 16 blocks
    (`resyn_step`: the frame, the autocorrelation a sixth of the lags at a time, Levinson-Durbin, YIN an eighth of the
    lags at a time), at most ~3k multiply-adds a block; the frame 512 samples, YIN at an eighth of the rate.
  - **LPC**: a 512-sample frame every 512 (11.6 ms), pre-emphasised (0.9), Hann; autocorrelation and Levinson-Durbin (the
    author's lpcmath.c) to ORDER reflection coefficients, interpolated between frames (stable) and stepped up to the
    all-pole each block; the source a band-limited impulse train (a PolyBLEP saw's derivative) at the tracked pitch
    x the newest note's ratio from C4 x vibrato, gliding; noise when unvoiced; the residual's level; de-emphasised;
    monophonic (the newest note). The bars: the reflection coefficients. FREEZE holds the filter, level and pitch.
    The design after the LPC-Toolkit (Mark Cartwright, CCRMA 2007), not its code. Tested: 150 Hz at C4, 300 at C5, a
    700 Hz resonance kept an octave up (19 dB), the frozen vowel at its pitch.
  - **PSOLA** (HARMONY before): pitch marks a period apart at the largest |x|; each note plays Hann grains GRAIN periods long,
    centred on the newest mark, a target period apart (the tracked pitch x the note's ratio from C4, pulled to the
    nearest semitone of A 440 by GRID); unvoiced: a 10 ms period, no grid; 4 grains a note; their overlap normalised.
    FREEZE holds the mark. Tested: a fifth over 200 Hz at 299.8, two notes at once, GRID 100 % taking 205 Hz to 207.6.
  - Levels: both trimmed to MOOG's, a C4 held.

## Screen out (1.4, 2026-12-17)

GLOBAL KNOB 4, **SCREEN OUT** (off by default, kept by SAVE): a copy of the screen on USB input channels 3–4
(`firmware/src/scrout.c`, [docs/SCREEN_STREAM.md](SCREEN_STREAM.md)), in the 1-bit form (2026-12-17,
`FELUCCA_SCROUT_BITS 1`): ~24 frames a second, each one instant (the bars arrive whole), in the theme's background and
light blue; a pixel is lit when it is a fifth of the way from the background to white,
as in Solinaesque, Looching 2026, Percolator and Wavegrains. In Max, [fm1screen](https://github.com/rev3rend/fm1screen)'s
`fm1.screen~` (0.2.0 or later) shows it. Never to a speaker: it is full-scale data. Off: zeros.

- **Only with USB: COMPUTER.** Turning USB to MIC turns SCREEN OUT off (there is no computer on the port); KNOB 4
  stays OFF while on MIC and says `SCREEN OUT: USB COMPUTER ONLY`. Back on COMPUTER it stays off until turned on.
- Channels 1–2 are what they were (the output to the host, OUTPUT INTERNAL: silence). The descriptors change only
  in the channel counts, EP 0x84's size (368 B) and bcdDevice; the output stream and the safe mode as before.
- Tested (`tests/app_test.c` screen_out, `tests/usb_desc_test.c` at 4 and 2 channels, `tools/scrout_decode.py`): the
  stream's channels 1–2 against the codec frame for frame, the screen decoded exactly from a capture, the MIC rule,
  SAVE and an older record.

## v1.6 (2026-12-22)

1.5 and: carrier presets (below: 16 factory sounds, 32 user slots, the SAVE screen, Program Change), every algorithm
levelled to MOOG's on the FM-1's own synth and a sung voice, COMB's RES back (its feedback the fourth root: rings
early), GLOBAL's INPUT now CARRIER INPUT, VOCODER's voice meter PROGRAM, the load row CPU/VOC with the preset:
`rev3rend/bluevocoder` v1.6 (`bluevocoder-1.6.fwsc`).

## Carrier presets (1.6, specified 2026-12-21)

The author: "add presets just for the carrier synth (the vocoder algorithms and settings are independent) ...
something similar in scope to solinaesque". Their choices: a tap on SAVE opens the preset SAVE screen and SAVE held
stores every setting; 16 factory sounds drafted here, to be tuned on the unit; the preset is the synth alone (no
arpeggiator); its name on the synth pages. `firmware/app/presets.c`, after Solinaesque's data.c.

- **A preset**: the 20 parameters of OSC 1, OSC 2, FILTER, ENV, LFO and LFO 2 (WAVE, SHAPE, MIX; WAVE, SHAPE,
  COARSE, FINE; FILTER, KEY TRACK, ENV, LFO; ATTACK, DECAY, SUSTAIN, RELEASE; RATE, SHAPE, VIBRATO, VCA; SYNC) and a
  name of up to 10 characters. Loading one changes nothing else: the vocoder (ALGORITHM and its pages), MIX, the
  reverb, the arpeggiator, GLOBAL and MIDI stay.
- **F1..F16** (factory, in the firmware): CLASSIC (the power-on sound: two saws 6 cents apart), STRINGS, CHOIR, ROBOT,
  BRASS, PULSE PAD, OCTAVES, FIFTHS, DARK, BUZZ, SUB BASS, TREMOLO, WOBBLE, SWELL, THIN, PLUCK: bright and sustained
  first, for vocoding; designed from the engine (the values and their units are in presets.c), to be tuned by ear.
- **U01..U32** (user): the store's slot 1 (1156 bytes: a version, the parameter count, 32 x (a 12-byte name, 24 bytes
  of parameters: room for 4 more)). An empty slot holds INIT (one saw, the filter off). Every value checked on load.
- **PRESETS** browses F1..F16 then U01..U32, loading as it turns (no wrap; from a NEW sound it starts at F1 or U32);
  ARP held + PRESETS is still the tempo. The footer says "F3 CHOIR".
- **The synth pages** (OSC 1, OSC 2, FILTER, ENV, LFO, LFO 2) show the preset under the top bar ("F3  CHOIR", "*" once
  a knob or a CC has changed it, "NEW  SOUND" for a sound from no preset); their four rows are 34 px (37 on the other
  pages) to make room. The footer's hint: "PRESETS: SOUNDS · SAVE: STORE ONE".
- **The load row** (every page, 1.6; the author: "CPU/VOC 19%/13% to save a little space and the PRESET name is in
  the center of that row, with the output meter shortened a little"): "CPU/VOC 19%/13%" on the left (red over 80 %),
  the preset ("F3 CHOIR *") centred between it and the output's meter (40 px, from 76), cut with "..." only when it
  cannot fit (ten wide letters at 99 %/99 %). VOCODER's voice meter is PROGRAM (VOICE before), as MIX calls it.
- **SAVE tapped**: the SAVE screen. PRESETS picks the slot (it opens on the slot the sound came from, else U01),
  ALGORITHM what to store (the current sound, F1..F16, or INIT: clear the slot), KNOB 1 the name's cursor, KNOB 2 its
  letter (space, A..Z, 0..9, - .), KNOB 3 a word (STRINGS, CHOIR, PAD, BRASS, ROBOT, BUZZ, BASS, LEAD, PLUCK, SWELL,
  DRONE, VOICE, MY SOUND), KNOB 4 clears it. SAVE stores (at once, in the store: a power cycle keeps it); the current
  sound then comes from that slot ("SAVED U03 CHOIR B"); a factory sound or INIT goes into the slot and the sound
  playing stays ("U05 = DARK", "U05 CLEARED"). Any other button cancels, and does nothing else.
- **SAVE held** (1 s): every setting, as SAVE did before (data.c, slot 0), and with them prm[P_PRESET], the preset the
  sound came from (a code: factory f, user 64 + u, 255 none), and the sound as edited: power-on brings both back. A
  settings record from before 1.6 (no P_PRESET): F1 if its sound is F1's, else NEW.
- **HOME held** (0.7 s, after the power-on window): the preset reverted (as stored), the page left as it was.
- **MIDI**: Program Change 0..47 in (on the MIDI channel) picks F1..F16, U01..U32 (not echoed); a preset picked with
  PRESETS sends its Program Change (MIDI OUT on), after the notes, as the CCs.
- **Screen reader**: a synth page says its preset after its name ("oscillator 2 page. user 3, choir b, edited. ...");
  F3 / U07 are said "factory 3" / "user 7"; the SAVE screen is said whole when it opens (and on WHERE), then what
  changes: the slot ("save to user 4, now holding init"), the source, the name, the cursor ("position 2, h").
- **Not in it** (Solinaesque has them): a SysEx backup of the user slots.
- Tested (tests/app_test.c presets()): the factory values in range, PRESETS, the "*", revert, the SAVE screen (store,
  a word and a letter, cancel, a factory sound in, INIT), a power cycle, SAVE held, Program Change in and out, a
  record from before 1.6, the screen reader.

## v1.3 (2026-12-15)

1.2 and: six more algorithms after FFT512 (RING, RINGSINE, COMB, LPC, PSOLA, HARMONIZE; "More algorithms" below), the
88 note bars for the ones with no bands or bins, the squared GAIN on LPC, PSOLA and HARMONIZE, their words in the
screen reader and the MIDItoSpeech file (CCs 88 .. 95, 118): `rev3rend/bluevocoder` v1.3 (`bluevocoder-1.3.fwsc`).

## v1.2 (2026-12-13)

1.1 and: eight vocoder algorithms on ALGORITHM, SMOOTH on the FFTs, VOCODER 2 (ATTACK, RELEASE, SPREAD), SHIFT on
VOCODER KNOB 4, every bank's Q 3 .. 50, FREEZE on CC 64 (a sustain pedal), CCs 81 .. 84, the FFTs' bins on the bars, the
banks' CPU work (below): `rev3rend/bluevocoder` v1.2 (`bluevocoder-1.2.fwsc`).

## Vocoder algorithms (added 2026-12-11, for 1.2)

ALGORITHM (the encoder; CC 81, 0..127 over the eight; kept by SAVE) picks the vocoder. VOCODER's top row: the
algorithm on the left, the port on the right (`HOST 44.1K`, `MIC NONE`; dropouts as `DROPS 12` in red). The bars show
the algorithm's bands (FFT128: all 64 bins, 345 Hz .. 22 kHz, ~3 px each; FFT512: its first 240 bins, 86 Hz ..
20.7 kHz, a pixel each across the whole width: the author, 2026-12-12), with the lowest and highest frequency under
them; the FFTs' bars show the shifted spectrum, their dB from the float's exponent (no loop: 240 bars a frame).
The author's specification, 2026-12-11:

| Algorithm | Bands (Hz) |
| --- | --- |
| MOOG | 16 bandpass, the gen~ patch's (104.5 .. 4556): as 1.0, bit for bit |
| ROLAND | 200 280 400 600 900 1300 2000 2800 4000 bandpass, 6000 high-pass |
| KORG | the VC-10's 20 channels (KLM-134: two staggered MFB bandpass stages a channel, 100 k / 1 k / 200 k and 100 k / 1.21 k / 243 k, one capacitor value a channel, 0.047 .. 0.0012 µF; the circuit's Q ~7.1): 219 264 311 381 467 571 685 856 1028 1253 1511 1835 2187 2635 3114 3806 4671 5709 6851 8564; one resonator a band at the pair's centre |
| PAIA | 200 400 600 950 1300 2200 3000 4900 bandpass |
| EMS | 140 low-pass; 185 270 367 444 539 653 791 958 1161 1406 1703 2064 2700 4000 bandpass; 5388 high-pass |
| BARK | the critical bands' centres: 50 150 250 350 450 570 700 840 1000 1170 1370 1600 1850 2150 2500 2900 3400 4000 4800 5800 7000 8500 10500 13500 |
| FFT128, FFT512 | cross-synthesis, below |

- **The banks** use MOOG's channel (gen's resonator on the voice and on the carrier, the follower, the latch, the DC
  block, odd / even bands to the sides) and **one Q, constant from band to band, 3 .. 50 on RES, MOOG included**
  (3 .. 32.5 over RES 0 .. 0.5, 32.5 .. 50 over 0.5 .. 1: the default 32.5 as before; the author, 2026-12-12: "make
  them all constant Q from band to band and match the MOOG ranges", then "a Q of 3 to 50 with a default 32.5"; 1.2's
  first builds gave each band a natural Q from its spacing, and MOOG 15 .. 50 as gen's). MOOG is its gen~ patch bit for
  bit at and above RES 0.5 (below, the wider Q needs the general exp). At that Q the sparser banks leave gaps between their bands (PAIA's 8
  most). The edges (EMS's low-pass, ROLAND's and EMS's high-pass) are fixed 2-pole Butterworths (Q 0.707). Each bank
  is trimmed to MOOG's level at RES 0.5 on the author's test signals (±1.5 dB); RES moves the level as it moves
  MOOG's. Tables: `firmware/app/voc_banks.h`, generated by `tools/gen_voc_banks.py`.
- **FFT128 / FFT512**: an N-point FFT (64 / 256 usable bins, 345 / 86 Hz wide) of the carrier and of the voice
  together (one complex FFT: carrier real, voice imaginary). The carrier's bins times the voice's magnitudes (x GAIN
  as the banks; NOISE into the carrier before), each magnitude x (1 ± 5 %) at random each frame (the author: "a tiny
  amount of dither ... so when you FREEZE there isn't a completely static spectrum"); FREEZE holds the magnitudes.
  SPREAD sends odd bins one way and even bins the other. Back by an inverse FFT (left and right in one), **the window
  again on the way out** (the spectrum's change spreads over the whole frame; its edges must be tapered), and
  overlap-add, **overlap 4**, normalised at each position by the summed squared windows, so
  every window gives the carrier back exactly when the magnitudes are 1 (tested to −138 dB). 1.2's first build
  windowed only the way in, at overlap 2 (the author's spec): it buzzed at the hop (the author: "i don't think they're
  windowing properly"). A 110 Hz saw under a steady three-formant voice measures it: the energy between the saw's
  harmonics was 11 dB under them, now 26 (FFT128) and 30 (FFT512).
- **Hamming window, SMOOTH**: the FFTs use a Hamming window throughout (the author's choice, 2026-12-12: 1.2's
  first builds let RES pick among five windows, but with the window on both sides they differed by only 17 .. 25 dB
  on a voice, inaudible). On the FFTs RES is shown and said as **SMOOTH**: the voice's magnitudes smoothed across the
  bins (a one-pole forward and back: zero phase, unity sum) before the multiply, frozen ones too; its width
  1500 Hz x SMOOTH^3 (0: as they are; 0.5: ~190 Hz; 1: ~1.5 kHz; the message shows it, "SMOOTH 0.80 · 768 HZ"), the same
  in Hz for both sizes. Levels trimmed to MOOG's at SMOOTH 0.5. Overlap 4 for both (FFT128 at 8 overloaded the CPU on
  the unit). Latency: N samples (2.9 / 11.6 ms). No divides, no trig in the ISR (a 512-entry cosine table; the window
  a table made once per size).
- **Slew: VOCODER 2** (HOME on VOCODER; HOME again back), KNOB 1 **ATTACK**, KNOB 2 **RELEASE**, KNOB 3 SPREAD (the author, 2026-12-12:
  "a slew control across all algorithms ... both attack and release times ... defaults to what we have with the MOOG
  code"). ATTACK 0.5 ms .. 500 ms, RELEASE 5 ms .. 5 s, exponential each side of their defaults (0.20: 2 ms and 20 ms,
  MOOG's; at the defaults the same constants, so MOOG stays bit for bit). The banks: every band's follower slides at
  them. The FFTs: each bin's magnitude rises at ATTACK and falls at RELEASE frame to frame (a frame's coefficient
  1 − e^(−hop / T)), before SMOOTH and FREEZE. CC 82 / 83, kept by SAVE. Tested: ATTACK 500 ms rises 3 .. 6x slower
  than 2 ms; RELEASE 5 s still holds the sound 0.2 s after the voice stops, 20 ms has let go (KORG, FFT512, MOOG).
- **SHIFT** (VOCODER KNOB 4, where SPREAD was: the author swapped them, SPREAD now KNOB 3 on VOCODER 2 beside ATTACK and
  RELEASE; the main page shows "+3", the footer "SHIFT +3 BANDS"; the author, 2026-12-12: "a frequency shift control ... for all the program spectra
  ... it will be inharmonic and weird and that's okay"): the voice's band k drives the carrier's band k + SHIFT (the
  banks: its envelope; the FFTs: its bin's magnitude), so the voice's energy moves up or down the filters; past either
  end, silence. Its reach follows the algorithm: a bank's bands − 1 (MOOG / EMS ±15, ROLAND ±9, KORG ±19, PAIA ±7,
  BARK ±23), FFT128 ±63 bins, FFT512 ±127 (~±11 kHz; the setting is a byte, so not its full ±255). Shown as "+3 BANDS",
  "−12 BINS"; stored as 128 + shift and clamped to the algorithm in force (the value is kept: back to an FFT, a larger
  shift returns). CC 84: 64 none, 0 .. 127 over the reach. At 0 the banks run their fused loop (MOOG bit for bit); a
  shift runs the voice's followers first, keeping each band's envelope over the block (3 KB), then the carrier's
  bands under the shifted envelopes. Frozen envelopes shift too. (Next release: an arbitrary remap of bands / bins.)
- **Switching** starts the new algorithm from silence (a moment's gap).
- **CPU** (the author measured BARK at 70 % with no notes, 2026-12-12): the bands sum into two (even, odd) before one
  DC block each and the spread (gen's DC block per band is linear: the same after the sum; 2 multiplies and a load /
  store less per band per sample), and while the carrier is silent a band whose carrier filter is at rest runs only
  its voice follower (a note then finds the envelopes current: tested within −124 dB of never skipping). MOOG against
  gen's export: unchanged, −79 .. −80 dB (float rounding: no longer bit for bit).

## v1.1 (2026-12-03)

1.0 and the USB microphone (below): `rev3rend/bluevocoder` v1.1 (`bluevocoder-1.1.fwsc`).

## USB microphone (added 2026-12-03, for 1.1)

GLOBAL KNOB 3, **USB**: COMPUTER (the FM-1 as a USB device, as before) or **MIC**: the USB-C port as the *host* of a
class compliant USB microphone, so the vocoder hears a voice with no computer. Asked for by the author: "sometimes I
want to hook the device up to a laptop ... other times I want to attach a USB microphone to the FM-1 and use it
without any computer".

- **Not kept**: SAVE stores it, power-on loads COMPUTER (data.c), so every boot is a USB device and the update path
  (installer, `fm1_install.py`) always finds the FM-1. A port wedged in MIC mode is undone by switching off and on.
- **Power**: the FM-1 does not power its port (ChoralRoot's finding). The microphone needs a powered USB-C OTG
  adapter (a 5 V input that feeds the data port). With nothing on the line for 3 s: `NO MIC: POWERED ADAPTER?`.
- **What works**: UAC1, full speed, 16-bit PCM, mono or stereo, 44.1 kHz (asked for with SET_CUR when the
  microphone offers it) or 48 kHz (the resampler steers around 48000 / 44100). Mono goes to both channels, so the
  modulator (channel 1), PROGRAM and CARRIER INPUT EXTERNAL all hear it. Plugged straight in or through **one hub**: many
  powered OTG adapters are a hub inside (the author's is: the first install said `A HUB: PLUG THE MIC IN DIRECTLY`,
  so 1.1 takes the first microphone on a hub's ports, and reads the ports twice a second while there is none, so the
  microphone can be replugged at the adapter). Not: a hub behind a hub, low-speed devices, 24-bit-only microphones
  (each said in the footer). The author's microphone: Sennheiser XS Lav USB-C
  (1377:10fe: mono, 16-bit, 8 .. 48 kHz, EP 0x81 isochronous asynchronous, 96 bytes, 30 mA).
- **While on MIC**: no computer on the port (no USB audio, USB MIDI, screen reader or updates); OUTPUT USB plays on
  the speaker (no computer to hear it). VOCODER's HOST row reads MIC: `PLUG IN A MIC`, `STARTING`, `44.1K` / `48K`,
  or why a device is not used, for as long as it is there (`NOT ANSWERING`, `NOT A MIC`, `WRONG FORMAT`,
  `HUB ON A HUB`, `LOW SPEED`); the footer: `MIC: <ITS NAME>`, `MIC GONE`, `MIC NOT ANSWERING`, `NOT A USB MIC`,
  `MIC FORMAT NOT SUPPORTED`, `NO MIC ON THE ADAPTER`, `A HUB ON A HUB: NOT SUPPORTED`,
  `LOW-SPEED USB: NOT SUPPORTED`. COMPUTER again: the
  port leaves the bus for a second, then the device attaches (a computer on the cable finds it).
- **How** (`firmware/src/usb_host.c`, `FELUCCA_UAC_HOST`): the control side (enumeration, the port's host setup and
  its undoing, the hub) is ChoralRoot's USB MIDI host (from Melodee), cut down to one hub; new: the audio descriptor walk, SET_CUR /
  GET_CUR, the product string, the isochronous IN on host EP4, one packet a frame to the app's receive ring
  (`uac_out_packet`) from TIMER5 at 2 kHz and nested in the render. Enumeration blocks the main loop (the screen) for
  up to ~2 s; the sound goes on. Host EP4's isochronous IN follows the MUSB host's register definitions: it had never
  run on an FM-1 before this. **On the unit (2026-12-03)**: the XS Lav through the author's powered OTG adapter (a hub
  inside) found, named, streaming at 44.1 kHz, vocoding, with no computer. Tests: `tests/usb_host_test.c` (the SIE modelled, the XS Lav's real descriptor, six
  mutations each caught), `app_test.c` "USB: MIC".

## Before the first install

v0.1 has never run on an FM-1, and it changes the USB code the update path lives in.

- Way back while it runs: `python3 tools/fm1_install.py --stock` (or the web installer's "Return to official V15").
- If a computer will not take the audio device: HOME at power-on (USB MIDI only), then update over MIDI.
- If it does not start: the boot guard sends the unit to the chip's boot mode after two failed boots, or
  OCT− + OCT+ held 5 s while it runs; from there the FM-1-transporter (a XIAO RP2040 on the USB lines) writes the
  flash.

## References

Earlier FM-1 firmwares by the same author: `../solinaesque`, `../looching2026`, `../percolator`. Felucca (the
platform, its USB audio input) by Leo Kuroshita, Hügelton Instruments; M-Vave-OP1.
