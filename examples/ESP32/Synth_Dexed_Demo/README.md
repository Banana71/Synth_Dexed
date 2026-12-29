# Synth_Dexed on ESP32 — the cross platform demo

This is the ESP32 build of **Synth_Dexed_Demo**, the demo program that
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
(`examples/common/SynthDexedDemo.h`). This sketch only wires the ESP32
hardware around it: an audio task on core 0 renders 128 sample chunks
and writes them to the I2S peripheral, `loop()` (core 1) drives the
player, and the task's render time is the CPU load the polyphony
section stacks against.

## Pin map

| Function | GPIO | Note |
|---|---|---|
| I2S BCK (bit clock) | 26 | GY-PCM5102A `BCK` |
| I2S LCK (word select) | 25 | GY-PCM5102A `LCK` |
| I2S DOUT (data) | 22 | GY-PCM5102A `DIN` |

All pins are `#define`s at the top of `Synth_Dexed_Demo.ino`.

## Audio out (GY-PCM5102A module, I2S)

16 bit stereo at 44100 Hz; the mono engine output is written to both
channels. The GY-PCM5102A board (the small module with the 3.5 mm
jack) is wired as:

| GY-PCM5102A | ESP32 | Comment |
|---|---|---|
| VIN | 3V3 | onboard LDO — 5V (VUSB) also works |
| GND | GND | |
| SCK | GND | system clock: tied low, the module generates it from BCK with its internal PLL |
| BCK | GPIO 26 | bit clock |
| LCK | GPIO 25 | word select / frame clock |
| DIN | GPIO 22 | audio data |

Audio out is the module's 3.5 mm jack (line level — feed an amp,
active speakers or a headphone amp).

Two things to know about this board:

- **Soft mute / jumpers:** if the module stays silent, check the solder
  jumpers on the back: **Jumper 3 auf H (XSMT), alle anderen auf L**
  (FLT low = normal latency, DEMP low = no de-emphasis, XSMT high =
  play). Some variants instead expose an `XMT`/`MT` pin — tie it to
  3V3 to unmute.
- **Format:** the chip's `FMT` pin is fixed low on this board = Philips
  I2S — exactly what the sketch configures. The solder jumpers don't
  touch it.

## Build & flash

```sh
cd examples/ESP32/Synth_Dexed_Demo
pio run -t upload          # first build pulls the espressif32 platform
pio device monitor         # 115200 baud — the section narration
```

The library is built in place from the repository (`lib_extra_dirs =
../../..`), so any engine change is picked up by the next build.
