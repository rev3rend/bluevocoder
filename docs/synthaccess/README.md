# Blue Vocoder for MIDItoSpeech

`BlueVocoder.json` is a device file for **MIDItoSpeech**, part of [synthaccess](https://github.com/IDMNYU/synthaccess)
(IDM NYU): software on a computer that speaks what a synthesizer sends over MIDI. With it, MIDItoSpeech says what
you change on the FM-1, in the same words as the FM-1's screen, e.g. "resonance 0.75", "filter low pass 1.2
kilohertz", "oscillator 2 coarse plus 7 semitones", "freeze on".

## Using it

1. Connect the FM-1 by USB. On the MIDI page (press GLO three times), keep **MIDI OUT** on: that is what sends your
   changes.
2. Copy `BlueVocoder.json` into MIDItoSpeech's `devices` folder.
   - Web version: also add the file name to `WebMIDI/devlist.txt` (or run `makedevlist.sh`), or load it with the
     page's file control.
   - Max version: open it from the patch.
3. Choose the FM-1's MIDI port, "Blue Vocoder FM-1", as MIDItoSpeech's input (macOS may keep showing a name it saw
   before for the same USB device). Choose the FM-1's MIDI channel (MIDI page, CHANNEL); OMNI, the default, sends on
   **channel 1**.

## What it covers

Every control the FM-1 sends as a CC when you change it (the full table: [docs/SPEC.md](../SPEC.md), "MIDI"):

| Page | Controls (CC) |
| --- | --- |
| VOCODER | algorithm 81, resonance 71, gain 26, noise 27, shift 84; freeze 64, the sustain pedal (on / off) |
| VOCODER on LPC, PSOLA, HARMONIZE (1.3) | L P C order 88, unvoiced 89, glide 90; P S O L A grid 92, grain 93; harmonize window 94, delay 95, feedback 118 |
| VOCODER 2 | attack 82, release 83, spread 28 |
| OSC 1, OSC 2 | wave 12 / 15, shape 13 / 16, mix 14, coarse 17, fine 18 |
| FILTER | filter (low pass, off, high pass) 74, key track 19, envelope 20, L F O 21 |
| ENV | attack 73, decay 75, sustain 70, release 72 |
| LFO, LFO 2 | rate 76, shape 22, vibrato 77, V C A 78, sync 79 |
| ARP | mode 102, rate 103, octaves 104, gate 105, tempo 106; arpeggiator 107, hold 108 (on / off) |
| REVERB | mix 91, size 116, damp 117 |
| MIX | carrier 85, vocoder 86, program 87 |

- Each value is spoken as the screen shows it: MIDItoSpeech reads the CC's value through the same table the FM-1
  uses (0..127 onto the control's range), so "0.50", "592 hertz", "quarter notes" are what you would read.
- A CC that came in over MIDI is not sent back, so changes made from a DAW are not spoken twice.
- Two depend on the algorithm, and the file speaks them as MOOG has them: on the FFTs CC 71 is SMOOTH (its value is the
  same 0 .. 1), and SHIFT's reach is the algorithm's (the file says MOOG's ±15 bands; the
  1.3 algorithms have none). The algorithms are spoken in words ("ring sine", "L P C", "P S O L A"), and LPC's,
  PSOLA's and HARMONIZE's own knobs with the algorithm's name first ("L P C order 16", "P S O L A grain 1.9 periods").
- The FM-1's screen reader says the 1.3 algorithms the same way, and its status line starts with the algorithm
  ("algorithm harmonize, freeze off, ...").
- Not spoken: the carrier presets' Program Changes (the FM-1's screen reader says the preset), the notes (the keys
  and the arpeggiator) and the MIDI clock. The FM-1's screen reader
  ([fm1-reader](https://charlesvestal.github.io/fm1-reader/)) says the rest: pages, the stream from the computer,
  messages, the whole screen on request, in full words.

## Keeping it current

The file is generated from the firmware's own tables and the screen reader's wording, so it matches the FM-1's
screen and what its screen reader says:

```sh
cc -O1 -Ibuild/gen -Ifirmware/src -Ifirmware/app -Itests -o build/host/gen_synthaccess tools/gen_synthaccess.c -lm
build/host/gen_synthaccess > docs/synthaccess/BlueVocoder.json
```

`tests/run_tests.sh` fails if the committed file is not what the firmware generates now, and checks that every CC the
firmware sends is in it, with its words (`tests/synthaccess_check.py`).
