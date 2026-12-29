# Synth_Dexed on Raspberry Pi Pico / Pico 2 — hardware test suite

This sketch mirrors a representative subset of the Python binding
tests (`python/tests/`) as a self-checking firmware run. It is the
hardware equivalent of `pytest`: no wiring needed — no MIDI DIN, no
DAC — the suite drives the engine API directly and renders its own
audio. Results print over USB serial as a PASS/FAIL list with a
summary line.

It complements the PicoDemo example (same project structure, same
two environments): the demo proves the sound path by ear, this suite
proves the engine behaviour on the real target.

## What is tested (source groups in `python/tests/`)

| Group | Coverage (from test_midi.py / test_controllers.py / test_fx.py) |
|-------|------------------------------------------------------------------|
| midi | note on/off, velocity 0 = note off, running status, split buffers, realtime bytes anywhere, stray data bytes, poly aftertouch/program change parsing, CC reach (mod wheel/breath/foot/aftertouch), portamento CCs, sustain hold + release, CC 123/120, MIDI channel filter, default CC map, CC remapping + conflict move + unmap, cutoff CC darkening |
| sysex | 1-voice bulk dump load (status 100) with name + 1:1 VCED data check, checksum rejection (-7), bank dump validation (status 200 / corrupt -10), chunked streaming (7-byte pieces), foreign vendor (-2), oversized discard (-12) with intact voice, channel-message abort of an open SysEx, voice parameter change (status 300+addr, clamping), function parameter changes (bend range/portamento time/step/master tune), unknown function param (-4), dump request (status 500) + `getVoiceSysex()` answer with checksum + round trip in a fresh state, bank/ACED/bulk request rejections (-14/-13/-11), ACED dump rejection |
| portamento | off is immediate, glide enable + time, glissando mode, mode switching |
| fx | compressor + output stage on by default, DEXED_COMP_* parameter values, 16 voice full-velocity wall lifted clearly above the raw mix without hammering the int16 ceiling (0 saturated samples) |

The embedded test bank is `tools/sysex/test.syx` (32 voice DX7 bank
bulk dump, 4104 bytes), generated into `test_bank.h` with
`tools/embed_syx.py`.

The linear engine assertions run with the compressor switched off —
the same convention as the Python fixtures.

## Build & flash

```
cd examples/Pico/PicoTest
pio run -e rpipico        # Raspberry Pi Pico (RP2040)
pio run -e rpipico2       # Raspberry Pi Pico 2 (RP2350)
pio run -e rpipico -t upload
pio device monitor        # 115200 baud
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

Flashing works like with PicoDemo: hold **BOOTSEL** while plugging the
USB cable in, release, then run the upload — or drag & drop the
generated `.uf2` (`.pio/build/<env>/firmware.uf2`) onto the RPI-RP2 /
RP2350 drive.

## Expected output

```
=== midi ===
  PASS  note on dispatches 1 message
  ...
=== sysex ===
  ...
=== fx ===
        wall peak with fx 21844, raw 19952, saturated 0
  PASS  wall lifted close to, not into, full scale
  ...
RESULT: 77 of 77 passed  - ALL OK
```

After the run the sketch idles (the LED pulses) — reset the board to
run the suite again. A failing line prints the expected value next to
the measured one, e. g. `FAIL  pitch bend step clamps to max (got 60,
want 12)`.
