# Blue Vocoder: specification

## What it is

Blue Vocoder is a vocoder for the M-VAVE FM-1. Its **modulator** streams in from a computer or phone over USB audio:
the FM-1 presents itself as a class-compliant USB audio device (UAC1) and plays as a speaker. Its **carrier** is
a polysynth inside the unit, played on the keys or over MIDI. The FM-1 has no analog audio input, and this firmware
never turns on the Bluetooth radio, so USB is the only way audio gets in.

The first version, **v0.1, is an I/O test and not yet a vocoder.** It shows that audio can be received over USB
reliably and played out of the speaker and headphone jack with low latency, next to a simple test synth that
stands in for the carrier. It measures the round-trip latency on the unit itself. The vocoder gets specified once
v0.1 has run on hardware (milestone M5). Its DSP algorithm is the author's own and will be given then: nothing in
v0.1 assumes a particular vocoder design (filter bank, FFT or otherwise).

**This is platform work as well as app work.** The kit's USB stack (`firmware/src/usb.c`) can only *send* audio:
with `FELUCCA_UAC=1` the FM-1 acts as a USB microphone (isochronous IN on EP4). Receiving audio means a new
isochronous OUT endpoint, a receive ring, and a clock correction for the drift between the FM-1's I2S clock
(about 44,117.6 Hz) and the host's 44,100 Hz. All of this sits in the same file as the SysEx firmware-update path,
which must keep working (see "Risks").

## Controls (v0.1)

| Control | What it does |
| --- | --- |
| 27 keys | Play the test synth (4 voices, saw with a one-pole low-pass and an AR envelope, fixed velocity). The key LED lights while its note sounds. |
| OCT− / OCT+ | Octave down / up for the keys (−2..+2, shown on screen). |
| OCT− + OCT+ held 5 s | Recovery (the platform's; not used by the app). |
| SELECT (encoder) | Page: METERS → LINK → LATENCY (wraps). |
| HOME | Go to the METERS page. |
| PLAY | Send one latency ping (LATENCY page opens if not shown). |
| PLAY held 1 s | Continuous pings, one every 500 ms, until PLAY is pressed again. |
| EDIT | Reset the counters (dropouts, min/max fill, latency statistics). |
| SAVE | Store the settings (one record). The screen confirms "SAVED". |
| KNOB 1 | USB input gain, −∞ / −40..+12 dB in 1 dB steps (default 0 dB). |
| KNOB 2 | Test synth level, −∞ / −40..0 dB (default −6 dB). |
| KNOB 3 | Test synth filter cutoff, 0..127 (default 90). |
| KNOB 4 | Test synth release, 0..127 (≈5 ms..2 s, default 30). |
| ALGORITHM (encoder) | Input mode: STEREO / MONO (L+R)/2 / LEFT / RIGHT. Mono modes play the result on both sides. |
| PRESETS (encoder) | "SOON" (vocoder presets). |
| FX, SCL, ENV, LFO, GLO, ARP, SEQ, REC | "SOON" on screen (vocoder pages, later milestones). |
| MASTER pot | Output volume (read by the app, as in Percolator: the kit's platform does not use it). |

Output goes to the speaker and the headphone jack the way the platform already handles them.

## Screens (240 × 240, dark)

Palette: the kit's ICE palette (dark blue background, light text, blue for meters and values, its warm accent for
warnings and "SOON"), red for dropouts, clips and errors. The top bar on every page shows the name, the page name and
a USB state dot (dim: OFF, no USB audio in this build; mid grey: idle; blue: streaming; the accent: the simulated
host of the host tests and the emulator). The footer shows the page's hints, or for 1.5 s what a control just did.

The pages are drawn lazily by rows: each row (a meter, a counter) has its own signature and is sent to the panel
only when it changes.

### METERS

- Peak meters with a hold for USB IN L and R (after gain), the test synth, and the output L and R; dB scale −60..0,
  red over −1 dBFS.
- Three lines of text: the input mode and gain, and the octave; the synth level, and the clip counter (output
  samples at full scale since the last reset, red when not 0); the synth's cutoff (Hz) and release (ms).

### LINK

- Stream: "OFF: SOON (M1)" (until the audio OUT endpoint exists) / "IDLE" / "44.1K 16-BIT STEREO" /
  "SIMULATED 44.1K".
- Receive ring: a bar with the current fill and min/max marks, the target band drawn, the value in frames and ms.
- Counters: underruns (the ring ran dry and packets came back within 20 ms: a gap; a host that stops is not an
  underrun), overruns (packet dropped, ring full), packets per second, bad packets (empty or over 64 frames).
- Clock: host-to-FM-1 drift in ppm (measured from 1 s into the stream, shown after 5 s) and the correction
  currently applied (the feedback value, or the resampling ratio; "SOON (M3)" until then).
- Uptime of the current stream (mm:ss), so a long run without dropouts can be read off.

### LATENCY

- Last, min, max and mean round trip in ms (and samples), the number of pings, the number of timeouts.
- The FM-1's own share, which is known exactly (the receive ring's mean wait plus the output buffering), shown
  separately; the host's share is the rest.
- Status: "PRESS PLAY", "WAITING", "OK", "TIMEOUT: IS THE HOST LOOPING USB IN TO OUT?".
- One line of instructions: loop the FM-1's USB input back to its USB output on the computer.

The pages draw lazily (a signature per page, redrawn only when a shown value changes); meters update at the frame
rate.

## Sound

- **Input path:** USB OUT packets (16-bit stereo, 44.1 kHz) go into a receive ring (a few hundred frames), and the
  audio ISR takes one frame per output frame. Then come the input mode, the gain, the mix and the output. With no
  stream, the input is silence. When a stream starts, the ring is primed to its target fill before the output reads
  it; an underrun plays silence and is counted, with no clicks from stale data (a short fade in and out on start and
  stop of the stream).
- **Clock:** an asynchronous OUT endpoint with an explicit feedback endpoint (UAC1, 10.14 format), so the host
  sends 44 or 45 frames per 1 ms packet as the FM-1's clock asks. The fallback, if a host ignores feedback, is a
  slow adaptive resampling steered by the ring's fill. Which is used is shown on LINK.
- **Output to the host (for the latency test):** the kit's existing UAC IN (USB microphone) path is enabled
  (`FELUCCA_UAC=1`, 44.1 kHz only, `FELUCCA_UAC_48K=0`). It carries the test synth plus the latency ping, **never
  the received input**: a host that loops its input back to its output would otherwise feed the input round for
  ever. (The kit's UAC IN taps the master output; M4 gives it this stream instead.)
- **Test synth:** 4 voices, each a band-limited saw (PolyBLEP) with a one-pole low-pass (100 Hz..18 kHz) and an
  AR envelope (attack ~5 ms, release 5 ms..2 s to −60 dB), a voice peaking at about −9 dBFS, mixed at the synth
  level. The keys' octave applies at the press (a key's note-off matches the note it started). Note-off on key release, on MIDI note-off / note-on with velocity 0, on all-notes-off (CC 123), and
  in `app_audio_stop`. Voice stealing: oldest.
- **Effects:** none in v0.1.
- **Budget:** the ring and the counters are a few KB of RAM; the ISR cost is the 4 voices plus a copy per frame, a
  light load. Both are measured with `budget_report.sh`. The vocoder's algorithm gets planned against what is
  left.

## Latency measurement

1. On PLAY, the FM-1 writes a ping (four samples of ±30000, alternating: a burst at Nyquist that music does not
   make) into the stream it *sends* to the host (UAC IN), and notes the frame counter.
2. On the host, the FM-1's input is looped straight to its output (a helper script, `tools/usb_loopback.py`, using
   the system's audio API, or a DAW with input monitoring).
3. The FM-1 watches the received stream (before gain, left channel) for three steps over 20000 in a row with
   alternating sign, and computes the round trip in frames, then in ms. No return after 1 s counts as a timeout.
   The host must loop at unity gain (a host volume more than ~3 dB down hides the ping).

The ping goes only to the host, not to the speaker. The round trip includes both directions of USB and the host's
buffers; the FM-1's own share is shown apart (see LATENCY). The target for a playable vocoder is under 20 ms round
trip on a computer; the FM-1's own share should be under 6 ms.

## Timing and sequencing

None in v0.1 (no sequencer, no arpeggiator, no tempo). MIDI clock in is ignored.

## What is stored

One record (the store, the app's own `APP_ID`), loaded in `app_init`, written on SAVE:

| Field | Range | Default |
| --- | --- | --- |
| input gain | −41 (= −∞)..+12 dB | 0 |
| input mode | STEREO / MONO / LEFT / RIGHT | STEREO |
| synth level | −41 (= −∞)..0 dB | −6 |
| synth cutoff | 0..127 | 90 |
| synth release | 0..127 | 30 |
| octave | −2..+2 | 0 |
| last page | METERS / LINK / LATENCY | METERS |
| last latency result | min / mean / max in frames, count | 0 (none) |

Damaged or out-of-range values fall back to their defaults, field by field. A record from another app is ignored.

## MIDI

- **In:** USB-MIDI and TRS MIDI (TRS on by default). Note on/off plays the test synth (channel omni); CC 123 / 120
  stop all notes; other messages are ignored in v0.1.
- **Out:** USB-MIDI: the keys as note on/off (channel 1).
- The USB device becomes composite: MIDI (as now) + audio out to the host (the microphone, existing) + audio in from
  the host (the speaker, new). The USB product name and the SysEx update path stay unchanged.

## Risks

- **The update path shares the USB stack.** New descriptors or endpoints that break enumeration can make the unit
  unreachable for a normal update over USB-MIDI. Mitigations: the descriptor change is covered by the host tests
  (descriptor dumps, as `tests/usb_desc_v10.h` does for Felucca's layouts); the first image on hardware is checked
  for "still updatable" before anything else; the boot guard, `fm1_install.py --stock` and the FM-1-transporter are
  the way back.
- **EP4 receive is unproven.** The register for EP4's receive DMA address exists (`fm1_usb.h`), but no code has
  received isochronous data on this chip through this stack yet. If EP4 OUT does not work, another endpoint
  number is tried. M1 settles this.
- **USB is polled at 2 kHz** (TIMER5 ISR), not interrupt driven: two polls per 1 ms frame. Enough for one packet per
  frame each way, but the margins get measured (packets missed show up as short or bad packets on LINK).
- **The emulator has no USB.** In the browser emulator and in the host tests, the input is simulated (a generated
  signal, or a WebAudio source in the emulator) and fed into the receive ring through the same function the USB
  path uses; the real USB behaviour is only seen on hardware.

## Open questions

- Feedback endpoint or adaptive resampling as the default: decided by what macOS, Windows, Linux, iOS and Android
  do with the feedback endpoint on the unit (M3).
- Whether a phone (iOS / Android over USB-C) streams to the FM-1 as reliably as a computer.
- The vocoder itself: the DSP algorithm (the author's, to be given at M5), the carrier synth, what the knobs
  shape, presets, how many to store. Specified at M5 with the author, against the measured budgets.

## Out of scope for v1

- Bluetooth audio (the radio stays off; closed stack; A2DP latency of about 150-250 ms).
- USB host mode (plugging a USB microphone or interface into the FM-1).
- 48 kHz or 24-bit input; resampling of the input.
- The vocoder, effects, presets, sequencer and arpeggiator (later milestones, not v0.1).

## Milestones

- **M0, skeleton:** the three pages, every control wired (or "SOON"), the test synth from the keys and MIDI, the
  settings record, the input path fed by a simulated source in the host tests and the emulator (meters, ring,
  counters, a simulated latency loop). Host tests, emulator screenshots. **Done (2026-11-27):** the USB device is
  unchanged (MIDI only), so on the unit the stream reads OFF; in the host tests the simulated host (a 110 Hz buzz,
  a 256-frame loopback) measures a round trip of 370 frames (8.4 ms), the FM-1's ring holding ~104 frames (the
  target 96), and a host clock 500 ppm fast reads +556 ppm after 7 s. The browser emulator starts with the
  simulated host on (`web_sim(0)` turns it off).
- **M1, enumeration:** the composite descriptors (MIDI + UAC IN + UAC OUT, 44.1 kHz 16-bit stereo), the alternate
  settings, and the endpoint set up for OUT. Host tests on the descriptors. On the unit: the computer shows the
  FM-1 as an audio output and input; the firmware update over USB-MIDI still works.
- **M2, receive and play:** OUT packets into the ring, mixed into the output; meters, underrun/overrun counters on
  LINK. On the unit: music from the computer plays through the speaker and headphones.
- **M3, clock:** the feedback endpoint (and the adaptive fallback), drift on LINK. On the unit: a 30-minute stream
  with no underruns or overruns on macOS, then other hosts.
- **M4, latency:** the ping, the detection, the LATENCY page with real numbers; `tools/usb_loopback.py`. On the
  unit: measured round trips written into this spec.
- **M5, decision:** from the M2-M4 results and the budgets, specify the vocoder with the author (their DSP
  algorithm, the carrier polysynth, controls, presets) in this file, then build it in its own milestones.

## References

Three earlier FM-1 firmwares by the same author sit next to this repository and serve as references for patterns
(screens, sound, the store, MIDI, the screen reader, releases): `../solinaesque`, `../looching2026`,
`../percolator`.
