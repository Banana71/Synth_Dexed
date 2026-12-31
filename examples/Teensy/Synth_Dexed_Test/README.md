# Synth_Dexed hardware test suite (Teensy 4.0/4.1)

A self-checking firmware run that mirrors the Python test suite
(`python/tests/`): the suite drives the engine API directly, renders
its own audio (offline, no audio shield needed) and prints a PASS/FAIL
list over USB serial with a summary at the end. Reset the board to run
it again.

Same suite, other boards: `examples/Pico/Synth_Dexed_Test/` (Pico 1/2)
and `examples/ESP32/Synth_Dexed_Test/` — the test logic lives in
`examples/common/SynthDexedTest.h`, this sketch only wires the board
(LED, serial).

Note: the offline render buffers of the suite need ~60 KB of RAM — the
Teensy 3.5/3.6 are too tight, this suite targets the Teensy 4.x.

## Build & flash

```sh
cd examples/Teensy/Synth_Dexed_Test
pio run -e teensy41            # or teensy40
pio run -e teensy41 -t upload
sleep 1 && pio device monitor             # the PASS/FAIL list
```
