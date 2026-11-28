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
bcdDevice 3.58:

| Interface | What | Endpoint |
| --- | --- | --- |
| 0 | audio control: input terminal 1 (line) → output terminal 2 (USB streaming); input terminal 3 (USB streaming) → output terminal 4 (speaker) | — |
| 1 | MIDI streaming (as the kit: notes in, the update path's SysEx) | 0x01 OUT, 0x81 IN, bulk |
| 2 | audio streaming **to the host** (the FM-1 as a microphone), alt 1 | 0x84 IN, isochronous asynchronous, 184 B |
| 3 | audio streaming **from the host** (the FM-1 as a speaker), alt 1 | 0x04 OUT, isochronous adaptive, 184 B |

- Both streams: 16-bit stereo PCM at 44.1 kHz only.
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
- **Then:** the vocoder: the author's DSP algorithm, the carrier polysynth, controls, presets: specified with the
  author against what v0.1 measured. Already asked for (2026-11-27):
  - **Output routing:** internal (the speaker, or the headphone jack when headphones are in: the FM-1 mutes its
    speaker in hardware then, confirmed on the unit), USB (the stream to the host), or both. The control and
    whether it is stored: to decide then.
  - Keep the USB product name "Blue Vocoder FM-1" (the installers need its "FM-1").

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
