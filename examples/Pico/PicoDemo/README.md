# Synth_Dexed on Raspberry Pi Pico / Pico 2 — I2S audio out + MIDI in

This example runs the Synth_Dexed engine on a Raspberry Pi Pico
(RP2040) **and** Pico 2 (RP2350) — the same sketch, selected via the
two PlatformIO environments. It is a firmware port of the Python demo
(`python/synth_dexed/demo.py`): the whole demo program plays once —

1. init voice — plain single-operator sine motif
2. FM piano — the melody + closing chord
3. engines — the same phrase on MSFA / MKI / OPL (FM-Rhodes)
4. filter — Q24 cutoff sweep over an arpeggio (Leadharp)
5. compressor — chords off → on (STRINGS M2)
6. output stage — the DX7 voice DAC quantization, off/on/off/on (St Pad 4c)
7. velocity — full velocity walls, output stage off / on / 16 voices (FATSYNTH A)
8. portamento — off / glide / glissando (Mini-Moog)
9. controllers — bend, sustain, transpose, mod wheel, aftertouch (JUPITER 8)
10. waveforms — the eight TX81Z shapes + a custom square (Synclavier)
11. mono — poly / legato / detached / fallback / glide (Mooger Low)
12. unison — 1 / 2 / 4 / 8 detuned voices / wide spread (JUNO 106)

— and afterwards the sketch serves live MIDI from a 5 pin DIN input.
The ten demo voices are embedded from `patches/RitCh1.syx` (generated
with `tools/embed_voices.py`) and loaded through the central SysEx
dispatcher exactly like `demo.py`'s `load_voice_sysex()` does. Voice
dumps received over MIDI are loaded by the engine directly; a captured
32 voice bank dump extends the program change mapping (like
`python/synth_dexed/midi_player.py`).

The two cores split the work like the ESP32 example does with its
audio task: `loop1()` pumps the audio on core 1 (renders 128 sample
chunks with `Dexed::getSamples()` and writes them to the PIO based
I2S), `loop()` on core 0 serves the event program and MIDI. The
program itself is one event list (time in ms + callback) — the
real-time version of demo.py's `render_program()` scheme.

## Pin map

| Function | GPIO | Note |
|---------------|------|----------------------------------------------|
| I2S BCK (bit clock) | 8 | GY-PCM5102A `BCK` |
| I2S LCK (word select) | 9 | GY-PCM5102A `LCK` |
| I2S DOUT (data) | 7 | GY-PCM5102A `DIN` |
| MIDI IN | 1 | `Serial1` RX, 6N138 optocoupler output, 31250 baud |
| LED (MIDI activity) | 25 | onboard LED of the Pico / Pico 2 |

The I2S pins are free choices — on the RP2040/RP2350 the I2S runs
through a **PIO** state machine (arduino-pico core, `I2S.h` class), so
any GPIO works. All pins are `#define`s at the top of `PicoDemo.ino`.

## Audio out (GY-PCM5102A module, I2S)

16 bit stereo at 44100 Hz; the mono engine output is written to both
channels. The GY-PCM5102A board (the small red module with the 3.5 mm
jack) is wired as:

| GY-PCM5102A | Pico | Comment |
|-------|-------|---------------------------------------------|
| VIN | 3V3 (pin 36) | onboard LDO |
| GND | GND (any GND pin) | |
| SCK | GND | system clock: tied low, the module generates it from BCK with its internal PLL |
| BCK | GPIO 8 | bit clock |
| LCK | GPIO 9 | word select / frame clock |
| DIN | GPIO 7 | audio data |

Audio out is the module's 3.5 mm jack (line level — feed an amp,
active speakers or a headphone amp).

Two things to know about this board:

- **XMT / soft mute:** some GY variants expose an `XMT` (or `MT`) pin —
  tie it to 3V3 to unmute. Most boards instead carry three solder
  jumpers on the back (`H1L` = FLT, `H2L` = DEMP, `H3L` = XSMT).
  If the module stays silent, bridge `H3L` (XSMT high = play); for a
  factory-default configuration bridge all three.
- **Format:** the chip's `FMT` pin is fixed low on this board = Philips
  I2S — exactly what the sketch configures. The PIO I2S has no MCLK
  output, which the module does not need (SCK tied low).

## MIDI in (5 pin DIN, 31250 baud)

Classic current-loop input with an optocoupler — do **not** connect the
MIDI line directly to the Pico:

```
 MIDI DIN-5 (front view)          Pico
                          220 Ω
   pin 4  ──────────[R1]──────┤1  6N138
   pin 5  ────────────────────┤2  (anode/cathode)
        |1N4148 anti-parallel |
        |across pins 2-3      |
   pin 2  ────────────────────┤ GND reference (shield, optional)
                              │
                        10 kΩ pull-up (R2) to 3V3
                              │
                              └──── GPIO 1 (MIDI_RX_PIN, Serial1 RX)
   optocoupler Vcc (pin 8) ─── 3V3, GND (pin 5) ─── GND
```

| Part | Value | Purpose |
|--------|-----------|------------------------------------|
| R1 | 220 Ω | MIDI loop current limit |
| D1 | 1N4148 | protection against reversed polarity |
| U1 | 6N138 | optocoupler (fast, low current) |
| R2 | 10 kΩ | pull-up GPIO 1 → 3V3 |

The sketch enables the internal pull-up as well; if you use another
pin keep R2. The frame carrying the optocoupler side is wired to the
MIDI cable's shield/screen, not to the Pico GND (ground loop
protection — the whole point of the optocoupler).

## MIDI mapping in the engine (`processMidi()`)

The dispatcher in `src/dexed.cpp` parses the raw byte stream (state is
kept between calls, so chunks, running status and streamed SysEx are
fine):

| Message | Effect |
|--------------------|------------------------------------------------------|
| Note On / Off | velocity 0 = Note Off |
| Pitch Bend | ±2 semitones (range adjustable) |
| Channel Aftertouch | aftertouch modulation |
| Control Change | see table below |
| SysEx VCED voice dump (163 B) | loaded immediately as the current voice |
| SysEx 32 voice bank dump (4104 B) | captured, program change picks a voice |
| Program Change | ignored by the engine; the sketch maps it to the captured bank |
| SysEx dump request | status 500; the engine has no MIDI out — answer with `getVoiceSysex()` yourself |

Control changes (remappable with `setCCMapping()`):

| CC | Function |
|-----|------------------------------------------------|
| 1 | mod wheel (depth per voice mod-wheel sensitivity) |
| 2 | breath controller |
| 4 | foot controller |
| 5 | portamento time |
| 64 | sustain pedal |
| 65 | portamento on/off |
| 66 | sostenuto |
| 71 | filter resonance |
| 74 | filter cutoff |
| 120 | all sound off (panic) |
| 121 | reset all controllers |
| 123 | all notes off |

Channel filter: `setMidiChannel(0)` (default) = omni.

## Audio path

The engine renders into the sketch's audio pump (integer only, 24 bit
engine → Q24 FX). The demo program controls the FX per section like
demo.py does (most sections run with the compressor and the output
stage off, the compressor/output-stage sections A/B them, the
velocity walls show the limiter at work) — the library defaults are
the DX7 output stage plus the Q24 compressor (pre-gain 10.5 dB,
limiter at -20 dBFS 8:1, see `src/compressor.h`).

## Build & flash

```
cd examples/Pico/PicoDemo
pio run -e rpipico        # Raspberry Pi Pico (RP2040)
pio run -e rpipico2       # Raspberry Pi Pico 2 (RP2350)
pio run -e rpipico -t upload
pio device monitor        # section titles + status at 115200 baud
```

**Board and environment must match.** The `.uf2` carries a family ID
(`rp2040` vs `rp2350`), and a Pico 2 refuses an RP2040 image with
`Family ID 'rp2040' cannot be downloaded anywhere / ERROR: This file
cannot be loaded onto a device with no partition table`. Check which
board you are holding via the BOOTSEL bootloader's USB ID:

```
lsusb | grep 2e8a
# 2e8a:0003  RP2040 Boot (Pico)     -> pio run -e rpipico -t upload
# 2e8a:000f  RP2350 Boot (Pico 2)   -> pio run -e rpipico2 -t upload
```

Flashing works via BOOTSEL drag & drop (copy the generated `.uf2` from
`.pio/build/<env>/firmware.uf2` onto the RPI-RP2 / RP2350 drive) or
directly through PlatformIO (`tool-picotool-rp2040-earlephilhower`).

Play the demo program (~2.5 min, the sections separated by 1.2 s of
silence, section titles on the serial console), then connect a MIDI
keyboard: notes, pedal, pitch bend, mod wheel, sustain — and send a
SysEx voice dump from e. g. Dexed or a DX7 to hear it switch patches.

Framework note: this project uses the **arduino-pico core by Earle
Philhower** (`board_build.core = earlephilhower` on the community
fork of the raspberrypi platform). The official `platformio/raspberrypi`
platform only carries the mbed core — no `I2S` library and no RP2350 —
so the Philhower core is the maintained path for Arduino on Pico and
Pico 2. The clock is set to 200 MHz (`board_build.f_cpu`) for
headroom on 16 voice walls; reduce it if you prefer the stock clock.
