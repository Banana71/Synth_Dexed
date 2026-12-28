# Synth_Dexed on ESP32 — I2S audio out + MIDI in

This example runs the Synth_Dexed engine on a plain ESP32 (no Teensy
audio library): the FM PIANO patch plays the same melody + chord as the
Python demo (`python/synth_dexed/demo.py`), then the sketch serves live
MIDI from a 5 pin DIN input. Voice dumps received over SysEx are loaded
by the engine directly; a 32 voice bank dump is captured so program
changes select one of its voices (like `python/synth_dexed/midi_player.py`).

The audio runs in a FreeRTOS task on core 0: it renders 128 sample
chunks with `Dexed::getSamples()` and writes them to the I2S
peripheral. MIDI and the tune scheduler run in `loop()` and feed the
central `processMidi()` dispatcher.

## Pin map

| Function | GPIO | Note |
|---------------|------|----------------------------------------------|
| I2S BCK (bit clock) | 26 | PCM5102A `BCK` |
| I2S LCK (word select) | 25 | PCM5102A `LCK` / `LRCK` / `WS` |
| I2S DOUT (data) | 22 | PCM5102A `DIN` |
| MIDI IN | 16 | 6N138 optocoupler output, 31250 baud, RX only |
| LED (MIDI activity) | 2 | onboard LED of most devkits |

All pins are `#define`s at the top of `ESP32Demo.ino`. GPIO 16/17 are
not available on WROVER based boards (PSRAM) — move MIDI IN there to
e. g. GPIO 34 (input only, then the pull-up must be external).

## Audio out (PCM5102A module, I2S)

16 bit stereo at 44100 Hz; the mono engine output is written to both
channels. The DAC is I2S master-slave style wired as:

| PCM5102A | ESP32 | Comment |
|-------|-------|---------------------------------------------|
| VCC | 3V3 | |
| GND | GND | |
| BCK | GPIO 26 | bit clock |
| LCK | GPIO 25 | word select / frame clock |
| DIN | GPIO 22 | audio data |
| SCK | GND | module takes the clock from BCK (internal PLL) |
| XMT | 3V3 | unmute (some modules call it `MT`) |

The module's solder jumpers stay in their default positions (I2S
format, no de-emphasis). Other I2S DACs (ES9023, UDA1334, MAX98357A
amp, ...) work the same way with their own pin names.

## MIDI in (5 pin DIN, 31250 baud)

Classic current-loop input with an optocoupler — do **not** connect the
MIDI line directly to the ESP32:

```
 MIDI DIN-5 (front view)          ESP32
                          220 Ω
   pin 4  ──────────[R1]──────┤1  6N138
   pin 5  ────────────────────┤2  (anode/cathode)
        |1N4148 anti-parallel |
        |across pins 2-3      |
   pin 2  ────────────────────┤ GND reference (shield, optional)
                              │
                        10 kΩ pull-up (R2) to 3V3
                              │
                              └──── GPIO 16 (MIDI_RX_PIN)
   optocoupler Vcc (pin 8) ─── 3V3, GND (pin 5) ─── GND
```

| Part | Value | Purpose |
|--------|-----------|------------------------------------|
| R1 | 220 Ω | MIDI loop current limit |
| D1 | 1N4148 | protection against reversed polarity |
| U1 | 6N138 | optocoupler (fast, low current) |
| R2 | 10 kΩ | pull-up GPIO 16 → 3V3 |

The sketch enables the internal pull-up as well; if you use an
input-only pin (GPIO 34–39) keep R2. The frame carrying the optocoupler
side is wired to the MIDI cable's shield/screen, not to the ESP32 GND
(ground loop protection — the whole point of the optocoupler).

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

The engine renders into the sketch's task (integer only, 24 bit engine
→ Q24 FX). The library defaults are active: the DX7 output stage
(voice DAC quantization grain) and the Q24 compressor (pre-gain 10.5 dB,
limiter at -20 dBFS 8:1 — full scale is only reached by the loudest
walls, see `src/compressor.h`). Toggle with `setCompressor()` /
`setOutputStage()`.

## Build & flash

```
cd examples/ESP32/ESP32Demo
pio run -t upload          # first build downloads the espressif32 platform
pio device monitor         # status output at 115200 baud
```

Board: any ESP32 devkit (`esp32dev` default; ESP32-WROVER comment in
`platformio.ini`). The example needs arduino-esp32 2.x (the
`espressif32` PlatformIO platform ≥ 6), which provides the legacy I2S
driver used by the sketch.

Play the demo tune, then connect a MIDI keyboard: notes, pedal,
pitch bend, mod wheel, sustain — and send a SysEx voice dump from
e. g. Dexed or a DX7 to hear it switch patches.
