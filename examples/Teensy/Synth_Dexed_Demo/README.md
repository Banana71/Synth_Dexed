# Synth_Dexed on Teensy — the cross platform demo

This is the Teensy build of **Synth_Dexed_Demo**, the demo program that
runs identically on Teensy, ESP32, Raspberry Pi Pico 1/2 and Python:
13 sections, each demonstrating one engine feature, narrated over the
USB serial console (1 = init voice, 2 = FM piano, 3 = engines, 4 =
filter, 5 = compressor, 6 = output stage, 7 = velocity 127, 8 =
portamento, 9 = controllers, 10 = polyphony/CPU stack, 11 = TX81Z
waveforms, 12 = mono, 13 = unison). The whole program takes about
3.5 minutes and repeats after a reset.

The program itself is a generated event table
(`examples/common/demo_program.h`, made by `tools/gen_demo_program.py`)
played by the platform independent player
(`examples/common/SynthDexedDemo.h`). This sketch only wires the Teensy
audio library around it: `loop()` drives the player, the audio library
renders (that is the demo's audio pump), and `getRenderTimeMax()` is
the CPU load the polyphony section stacks against.

## Hardware

- Teensy 3.5/3.6/4.0/4.1
- Teensy Audio Shield (SGTL5000) — headphone out on the shield, or line
  out to an amp/active speakers

| Audio shield | Teensy | Comment |
|---|---|---|
| GND | GND | |
| VIN | 3.3V | |
| SDA | 18 | control (I2C) |
| SCL | 19 | control (I2C) |
| MCLK | 3 | not on every pinout — see the PJRC audio shield page |
| BCLK | 21 | I2S bit clock |
| LRCLK | 20 | I2S word select |
| DOUT | 7 | I2S data out |
| DIN | — | unused (no audio in) |
| SD | — | unused |

(The audio shield plugs directly onto the Teensy 3.2/3.5/3.6 and the
4.0/4.1 via its backside pads — no wires needed there.)

## Build & flash

```sh
cd examples/Teensy/Synth_Dexed_Demo
pio run -e teensy41              # or teensy35 / teensy36 / teensy40
pio run -e teensy41 -t upload
pio device monitor               # 115200 baud — the section narration
```

The library is built in place from the repository (`lib_extra_dirs =
../../..`), so any engine change is picked up by the next build.

Notes:

- Teensy 4.x has plenty of headroom for the densest walls; on a Teensy
  3.5/3.6 the polyphony section will report CPU > 100% and stop adding
  voices — that is exactly what it is there to show.
- The demo constructs the engine with 16 voices (DEMO_MAX_NOTES).
