# Synth_Dexed hardware test suite (Daisy Seed)

A self-checking firmware run that mirrors the Python test suite
(`python/tests/`): the suite drives the engine API directly, renders
its own audio (offline, no codec and no wiring needed) and prints a
PASS/FAIL list over USB serial (115200 baud) with a summary at the end.
Reset the board to run it again.

Same suite, other boards: `examples/Pico/Synth_Dexed_Test/` (Pico 1/2),
`examples/ESP32/Synth_Dexed_Test/` and `examples/Teensy/
Synth_Dexed_Test/` — the test logic lives in
`examples/common/SynthDexedTest.h`, this sketch only wires the board
(USB serial). The engine is constructed inside the suite at 44100 Hz
(like the Python suite its expectations are calibrated on), so the
results are comparable across platforms despite the Seed's 48 kHz
codec.

## Build & flash

```sh
cd examples/Daisy/Synth_Dexed_Test
pio run
pio run -t upload          # hold BOOT, tap RESET first — see the demo README
pio device monitor         # 115200 baud — the PASS/FAIL list
```
