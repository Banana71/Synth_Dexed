# Synth_Dexed on Raspberry Pi Pico — the cross platform demo

This is the Raspberry Pi Pico build of **Synth_Dexed_Demo**, the demo
program that runs identically on Teensy, ESP32, Raspberry Pi Pico 1/2
and Python: 13 sections, each demonstrating one engine feature,
narrated over the USB serial console (1 = init voice, 2 = FM piano,
3 = engines, 4 = filter, 5 = compressor, 6 = output stage, 7 =
velocity 127, 8 = portamento, 9 = controllers, 10 = polyphony/CPU
stack, 11 = TX81Z waveforms, 12 = mono, 13 = unison). The whole
program takes about 3.5 minutes and repeats after a reset.

The program itself is a generated event table
(`examples/common/demo_program.h`, made by `tools/gen_demo_program.py`)
played by the platform independent player
(`examples/common/SynthDexedDemo.h`). This sketch only wires the Pico
hardware around it: `loop1()` pumps the rendered audio through the PIO
based I2S on core 1, `loop()` (core 0) drives the player, and the
pump's render time is the CPU load the polyphony section stacks
against.

Works on the RP2040 (Pico) and RP2350 (Pico 2) — select the board in
`platformio.ini` (`rpipico` / `rpipico2`).

## Pin map

| Function | GPIO | Note |
|---|---|---|
| I2S BCK (bit clock) | 8 | GY-PCM5102A `BCK` |
| I2S LCK (word select) | 9 | GY-PCM5102A `LCK` (PIO: BCLK + 1) |
| I2S DOUT (data) | 7 | GY-PCM5102A `DIN` |
| LED | 25 | onboard LED (boot light) |

I2S runs through PIO, so any GPIO works — the pins are `#define`s at
the top of `Synth_Dexed_Demo.ino`.

## Audio out (GY-PCM5102A module, I2S)

16 bit stereo at 44100 Hz; the mono engine output is written to both
channels. The GY-PCM5102A board (the small module with the 3.5 mm
jack) is wired as:

| GY-PCM5102A | Pico | Comment |
|---|---|---|
| VIN | 3V3 (or VBUS/5V) | onboard LDO |
| GND | GND | |
| SCK | GND | system clock: tied low, the module generates it from BCK with its internal PLL (the PIO I2S has no MCLK) |
| BCK | GPIO 8 | bit clock |
| LCK | GPIO 9 | word select / frame clock |
| DIN | GPIO 7 | audio data |

Audio out is the module's 3.5 mm jack (line level — feed an amp,
active speakers or a headphone amp).

If the module stays silent, check the solder jumpers on the back:
**Jumper 3 auf H (XSMT), alle anderen auf L** (FLT low = normal
latency, DEMP low = no de-emphasis, XSMT high = play).

## Build & flash

```sh
cd examples/Pico/Synth_Dexed_Demo
pio run -e rpipico2            # or -e rpipico for the RP2040
pio run -e rpipico2 -t upload  # hold BOOTSEL while plugging in
pio device monitor             # 115200 baud — the section narration
```

The library is built in place from the repository (`lib_extra_dirs =
../../..`), so any engine change is picked up by the next build.

Notes:

- The Pico 2 (RP2350) runs at 250 MHz and the engine is constructed with
  a maximum of **8 voices** (RP2040: 4) - that is what the M0+/M33
  render in one 2.9 ms audio block with the full signal chain. The
  unison stack and the adaptive polyphony section cap themselves at
  that count ("max notes reached"), so the densest walls stay real
  time. The other platforms build the demo with 16 voices.
- Flash: hold BOOTSEL while plugging in (the UF2 family must match the
  board: `rp2040` vs `rp2350`).
