# Synth_Dexed on Daisy Seed — the cross platform demo

This is the Daisy Seed build of **Synth_Dexed_Demo**, the demo program
that runs identically on Teensy, ESP32, Raspberry Pi Pico 1/2 and
Python: 13 sections, each demonstrating one engine feature, narrated over
the USB serial console (1 = init voice, 2 = FM piano, 3 = engines, 4 =
filter, 5 = compressor, 6 = output stage, 7 = velocity 127, 8 =
portamento, 9 = controllers, 10 = polyphony/CPU stack, 11 = TX81Z
waveforms, 12 = mono, 13 = unison). The whole program takes about
3.5 minutes and repeats after a reset.

The program itself is a generated event table
(`examples/common/demo_program.h`, made by `tools/gen_demo_program.py`)
played by the platform independent player
(`examples/common/SynthDexedDemo.h`). This sketch only wires the Daisy
hardware around it: the DaisyDuino audio callback renders 48 sample
blocks into the onboard codec, `loop()` drives the player, and the
callback's render time is the CPU load the polyphony section stacks
against.

**No wiring needed**: audio comes out of the Seed's headphone jack (or
the `AUDIO OUT L/R` pins next to it), the narration goes over USB.

## Sample rate: 48 kHz

The Seed's codec/SAI clock tree offers 8/16/32/48/96 kHz — there is no
44.1 kHz — so this is the one platform where the demo runs at 48 kHz.
All engine lookup tables are constructed for the rate passed to the
`Dexed` constructor, so pitch and envelope times stay correct; only
the audio stream itself is 48 kHz.

## Build & flash

```sh
cd examples/Daisy/Synth_Dexed_Demo
pio run                    # first build pulls the ststm32 platform
pio run -t upload          # build + flash (see below)
pio device monitor         # 115200 baud — the section narration
```

The library is built in place from the repository (`lib_extra_dirs =
../../..`), so any engine change is picked up by the next build.

### Flashing (DFU)

The `upload_protocol = dfu` in `platformio.ini` uses dfu-util against
the STM32's ROM DFU bootloader:

1. Hold the **BOOT** button on the Seed, tap **RESET**, release BOOT —
   the board now enumerates as `0483:df11` (ST DFU).
2. Run `pio run -t upload` — dfu-util writes the image to the internal
   flash at `0x08000000` and starts it (`:leave`).
3. If it does not start by itself, tap RESET.

An ST-Link (or any SWD debugger) works as well:
`upload_protocol = stlink` (or `jlink`, `cmsis-dap`).

> **Note:** the internal flash of the STM32H750 is only 128 KB, and the
> demo uses ~94% of it. The UART driver is therefore disabled in
> `platformio.ini` (`PIO_FRAMEWORK_ARDUINO_SERIAL_DISABLED` — `Serial`
> is the USB CDC anyway). If you extend the sketch and run out of
> flash, that flag is the first thing to keep, and the next lever is
> slimming the demo program itself.

> **Note:** flashing this way **overwrites the Daisy bootloader** that
> ships on the Seed (the program then boots directly from the internal
> flash — audio, USB serial and everything else works without it). To
> go back to the Daisy bootloader / web programmer workflow, reflash
> the bootloader once (see the Daisy documentation on restoring the
> bootloader).

## Where things are

| What | Where |
|---|---|
| Audio out | Seed headphone jack / `AUDIO OUT L/R` pins |
| Console | USB (CDC), 115200 baud |
| Engine | 16 voices (the polyphony section logs the real CPU load) |
