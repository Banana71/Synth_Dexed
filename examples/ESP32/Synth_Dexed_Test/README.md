# Synth_Dexed hardware test suite (ESP32)

A self-checking firmware run that mirrors the Python test suite
(`python/tests/`): the suite drives the engine API directly, renders
its own audio (offline, no DAC and no wiring needed) and prints a
PASS/FAIL list over USB serial (115200 baud) with a summary at the end.
Reset the board to run it again.

Same suite, other boards: `examples/Pico/Synth_Dexed_Test/` (Pico 1/2)
and `examples/Teensy/Synth_Dexed_Test/` — the test logic lives in
`examples/common/SynthDexedTest.h`, this sketch only wires the board
(serial).

## Build & flash

```sh
cd examples/ESP32/Synth_Dexed_Test
pio run -t upload
pio device monitor             # 115200 baud — the PASS/FAIL list
```
