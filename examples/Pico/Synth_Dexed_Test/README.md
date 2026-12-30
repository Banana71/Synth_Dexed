# Synth_Dexed hardware test suite (Raspberry Pi Pico / Pico 2)

A self-checking firmware run that mirrors the Python test suite
(`python/tests/`): the suite drives the engine API directly, renders
its own audio (offline, no DAC and no wiring needed) and prints a
PASS/FAIL list over USB serial (115200 baud) with a summary at the end.
Reset the board to run it again.

Same suite, other boards: `examples/Teensy/Synth_Dexed_Test/` and
`examples/ESP32/Synth_Dexed_Test/` — the test logic lives in
`examples/common/SynthDexedTest.h`, this sketch only wires the board
(LED, serial).

Groups: midi (note on/off, running status, split buffers, realtime
bytes, channel filter, CC reach/remap/conflicts, cutoff CC), sysex
(voice/bank bulk dumps, checksums, chunked streaming, dump request
round trip, DX7II rejections), unison (voice counts, detunes, level
ratios), waveforms (API, custom tables, per engine smoke, feedback
chains), pitch (transpose, master tune, bend, mono/legato, mod wheel
and aftertouch targets via zero crossings of the INIT VOICE),
portamento, fx (defaults, limiter).

## Build & flash

```sh
cd examples/Pico/Synth_Dexed_Test
pio run -e rpipico2            # or -e rpipico for the RP2040
pio run -e rpipico2 -t upload  # hold BOOTSEL while plugging in
pio device monitor             # 115200 baud — the PASS/FAIL list
```

## Adding checks

Edit `examples/common/SynthDexedTest.h` — the suite is shared between
the platforms, so one change runs everywhere. The expected results are
calibrated against the Python suite; when a check needs a measurement
the Python tests solve with an FFT, this port uses zero crossing rates
or level ratios instead (noted in the check name).
