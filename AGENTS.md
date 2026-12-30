# Synth_Dexed — Agent Notes

Full API reference: **`docs/API.md`** (English, C++ + Python).
Data format reference: **`docs/FORMATS.md`** (VCED/VMEM/SDEX/`.syx`, byte layouts, checksum rules).

## What this is
Arduino/Teensy library: a port of the Dexed FM synthesizer sound engine for Teensy 3.5/3.6/4.x with audio shield. No standard build system — compiled via Arduino IDE or PlatformIO.

A Python package with bindings (`python/Synth_Dexed_Demo/`) provides native x86_64/Linux support for development, testing, and audio rendering (WAV export, real-time playback via sounddevice).

## Key commands & workflow
- **Teensy build: PlatformIO or Arduino IDE.** The repository root is a PlatformIO project (`platformio.ini`) that builds `examples/Teensy/SimplePlay` (change `src_dir` for the other example) against the in-tree library. Commands: `pio run`, `pio run -e teensy36`, `pio run -e teensy41 -t upload`, `pio device monitor`. Envs: teensy35/36/40/41, default teensy41. The library is found via `lib_extra_dirs = ..` (PlatformIO scans the repo's parent and picks up this repo as an Arduino library), so the sources are built in place. The first build needs network access (teensy platform + toolchain download).
- **Cross platform demo (`Synth_Dexed_Demo`):** identical program (13 feature sections, ~3.5 min, narrated over the debug console, 1 s gaps) on Teensy, ESP32, Pico 1/2, Daisy Seed and Python. The program is defined ONCE in `tools/gen_demo_program.py` (section builders + checks) and generated into `examples/common/demo_program.h` (const event/section/string tables), `examples/common/demo_voice_bank.h` (the 32 RitCh1 voices) and `python/Synth_Dexed_Demo/demo_program.py`. After changing the program: `python3 tools/gen_demo_program.py` (outputs are committed). The C++ platforms share the player `examples/common/SynthDexedDemo.h` (header-only event player incl. the adaptive polyphony stack); the sketches only wire the hardware: `cd examples/{Teensy,ESP32,Pico,Daisy}/Synth_Dexed_Demo && pio run` (Teensy envs teensy35..41; ESP32 needs arduino-esp32 3.x `ESP_I2S.h`; Pico envs rpipico/rpipico2). The engine must be constructed with the platform's real-time voice budget and `setEngineType(0)` called before the audio pump starts (the C++ ctor default is MKI; engines are allocated in the ctor): Teensy and ESP32 build the demo with 6 voices (ESP32) / 16 voices (Teensy) — a slower board caps `DEMO_MAX_NOTES` before including `SynthDexedDemo.h` (see the Pico sketch: RP2350 = 8 @ 250 MHz, RP2040 = 4), unison and the adaptive polyphony stack cap themselves at `getMaxNotes()`. ESP32 pitfall: the audio task must stay BELOW the system tasks (priority 2) and the render load under 100% — never call `disableCore0WDT()` (the framework's IDLE0 hook then spams "task not found" from `esp_task_wdt_reset`), with load < 100% IDLE0 feeds the watchdog itself. `render()`/`getSamples()` chunks: the render-time measurement (CPU %) per block is the polyphony section's stack limit.
- **Daisy Seed build:** `cd examples/Daisy/Synth_Dexed_Demo && pio run` (first build pulls the ststm32 platform). Board `electrosmith_daisy` (PlatformIO's boards_remap maps it to the official stm32duino `DAISY_SEED` variant: pin map + 400 MHz clock config + `DAISY_SEED.ld` for the 128 KB internal flash), framework arduino + the DaisyDuino library via `lib_deps`. The Seed's SAI/codec clocks only offer 8/16/32/48/96 kHz — no 44.1 kHz — so this is the one platform where the engine runs at 48 kHz (all rate-parameterized LUTs are constructed for it; pitch/envelope times stay correct). Flash budget: the H750 has only 128 KB internal flash (~94% used by the demo), so the UART driver is disabled (`PIO_FRAMEWORK_ARDUINO_SERIAL_DISABLED`; `Serial` is USB CDC via `PIO_FRAMEWORK_ARDUINO_ENABLE_CDC`). DaisyDuino's `hal_conf_extra.h` (SDRAM/MDMA/QSPI/SD HAL modules) only reaches the HAL sources inside the Arduino IDE — under PlatformIO the needed ones are set via `build_flags` (`-DHAL_SDRAM_MODULE_ENABLED` …). Include order pitfall: Synth_Dexed's headers must come BEFORE `<DaisyDuino.h>` — DaisyDuino opens the daisysp namespace (its own `Compressor` collides with the engine's global one). Flashing: `upload_protocol = dfu` (dfu-util against the STM32 ROM DFU bootloader 0483:df11 — hold BOOT, tap RESET), which overwrites the Daisy bootloader; an ST-Link works too.
- **ESP32 build:** the examples carry their own PlatformIO projects — `cd examples/ESP32/Synth_Dexed_Demo && pio run -t upload` (first build pulls the espressif32 platform). Library changes that affect other platforms: `arm_math.h` is only included on ARM/Teensy/host-stub builds, and `synth.h` provides `float32_t`/`constrain`/`millis` for platforms without CMSIS-DSP (ESP32 uses Arduino.h, non-Arduino hosts a monotonic clock fallback).
- **Pico build:** `cd examples/Pico/Synth_Dexed_Demo && pio run -e rpipico` (or `-e rpipico2` for the RP2350; first build pulls the community raspberrypi platform fork + arduino-pico core). `examples/{Teensy,ESP32,Pico,Daisy}/Synth_Dexed_Test/` are hardware test suites in the same self contained project structure: they re-implement the python/tests/ pytest suite as a self-checking firmware run (MIDI parser, SysEx handling, CC mapping, unison, waveforms, pitch controllers, FX defaults — no wiring needed, results over USB serial; the shared suite is `examples/common/SynthDexedTest.h`).
- **Host check of the demo player:** `.piotest/build_demo_host_test.sh` builds `demo_host_test.cpp` (fake host: virtual clock, scripted CPU) and runs the whole program — all 13 sections, all three polyphony-stack end paths, no xruns. Not committed, artifacts only.
- **No CI.** No test suite for the Teensy target; verification is done by flashing example sketches to hardware.
- **No lint/typecheck.** C++ codebase targeting embedded Teensy platform.

### Python development
- Install dev dependencies: `cd python && pip install -e .[dev]` (tests import `Synth_Dexed_Demo`; `python/conftest.py` puts `python/` on sys.path, so pytest works from any directory).
- Run the demo: `python -m Synth_Dexed_Demo.demo` — default plays the program via PyAudio, narrated like the firmware: the section name is printed first, then the section is heard (hints timed to the playback, 1 s gaps). Needs the PortAudio system library (`portaudio19-dev`; without it the run stops with an install hint). Options: `--wav out.wav` (render offline to this 16 bit mono WAV instead of playing), `--section filter`, `--bank other.syx`. Every section is normalized to PEAK_TARGET individually (keeps the A/B dynamics inside a section, equalizes between sections). It plays the cross platform demo program (~200 s, 13 sections — see below): the piano section uses the FM PIANO patch, every other section plays a voice from `patches/RitCh1.syx` — a TX81Z all dump whose last message is a 32 voice DX7 bank. The bank is read through the MIDI dispatcher: the raw bank bulk message goes into `process_midi()` for validation (status 200), each voice is loaded by feeding a constructed 1-voice bulk dump (VCED, unpacked via `unpack_voice()`) through `process_midi()` (status 100); helpers in `Synth_Dexed_Demo/demo.py` (`get_bank()`, `load_voice_sysex()`, `unpack_voice()`, `pack_voice_dump()`, `pack_bank_dump()`).
- Programmatic use: `render_demo(section=None, dexed=None, bank=None, log=print)` (in `Synth_Dexed_Demo/demo.py`) returns the rendered, normalized float32 program directly (numpy array, no file, no playback). `build_program(dexed, only, log)` returns lazy section renderers (callables returning `(title, audio)`) so the sections render in program order on one engine instance.
- Live MIDI (Linux): `python -m Synth_Dexed_Demo.play_midi_from_keyboard [--bank patches/RitCh1.syx]` — opens a virtual ALSA port "Synth_Dexed" (`--port NAME` attaches to an existing one; needs `pip install mido python-rtmidi`). Maps note on/off, CC 1/5/64/65/120/123, pitch bend, channel aftertouch, program change (bank voice via the SysEx path) and forwards Yamaha SysEx voice dumps through `process_midi()`; audio via the Dexed wrapper's sounddevice stream.
- Build wheel: `cd python && pip wheel . --no-deps -w dist/`
- **Engine quirk:** after `load_voice()` / `load_init_voice()` / `refresh_voice()`, let the synth `render()` once before the first `keydown()` — the pending voice refresh resets running voices to EG segment 2 and would kill the attack phase. The demo program leaves >= 150 ms between a voice load and the first note (enforced by the generator's checks); `prepare_voice()` in the demo history shows the manual pattern. (On hardware the audio pump provides this gap naturally.)
- Note: the raw `DexedSynth` binding and the high-level `Dexed` wrapper (`python/Synth_Dexed_Demo/__init__.py`) are separate layers; the wrapper adds `save_wav`, streams, list/bytes handling for `load_voice` and delegates the rest via `__getattr__`.

## Architecture

### Directory structure
- `src/` — Core library. Entry point is `synth_dexed.h` which defines `AudioSynthDexed` (inherits from `Dexed` + `AudioStream`).
- `src/output_stage.h` — DX7 voice output stage emulation ("4 bit compression", formerly "normalizer"): every voice sample is quantized through the original's floating point DAC format (12-bit signed mantissa + scale exponent from the leading zeros, two of them deliberately kept; see the Shirriff analysis referenced in the header) before the voices are summed, like the time-multiplexed hardware. Level-preserving and stateless - no gain automation, no pumping; only the per-voice precision is limited. Pure integer (shifts + leading-zero scan). On by default (together with the compressor), see `setOutputStage()` / `getOutputStage()` (`setNormalizer()` / `getNormalizer()` remain as deprecated aliases).
- `src/q24_math.h` / `src/q24_math.cpp` / `src/q24_consts.h` / `src/q24_tables.inc` — Integer-only Q24 fixed point math (s7.24, range ±128) for `PluginFx` and `Compressor` so the audio path needs no FPU. `q24_exp2`/`q24_exp01` reuse the msfa `Exp2` table (`exp2.cpp`); `q24_tan`, `q24_atan`, `q24_log2` have their own LUTs (generated by `tools/gen_q24_lut.py`), `q24_sqrt` is a bitwise integer algorithm.
- `examples/` — Arduino `.ino` sketches. `Teensy/SimplePlay/` is the minimal example (the root `platformio.ini` builds it, `src_dir` selects the example). `examples/common/` holds the cross platform demo: `SynthDexedDemo.h` (header-only event player) plus the generated `demo_program.h` / `demo_voice_bank.h` (see `tools/gen_demo_program.py`), and the cross platform test suite `SynthDexedTest.h` (+ `test_bank.h`). The demo sketches live in `Teensy/Synth_Dexed_Demo/` (SGTL5000 audio shield), `ESP32/Synth_Dexed_Demo/` (I2S out via `ESP_I2S.h`, render task on core 0 via a `Dexed` subclass exposing `getSamples()`), `Pico/Synth_Dexed_Demo/` (PIO based I2S, arduino-pico/Philhower core, community platform fork, `loop1()` audio pump on core 1, envs rpipico/rpipico2) and `Daisy/Synth_Dexed_Demo/` (DaisyDuino: SAI audio into the onboard codec via the library's callback, 48 kHz, no wiring) — each a self contained PlatformIO project with wiring/pin map in its `README.md`. `examples/{Teensy,ESP32,Pico,Daisy}/Synth_Dexed_Test/` are hardware test suites in the same project structure.
- `tools/sysex2c.py` — Python 3 script to convert DX7 SYSEX bank files into C header arrays.
- `tools/gen_demo_program.py` — the single source of truth for the cross platform demo program; regenerates `examples/common/demo_program.h`, `examples/common/demo_voice_bank.h` and `python/Synth_Dexed_Demo/demo_program.py` (run after every demo change; outputs are committed).
- `tools/embed_voices.py` — embeds single bank voices as C header arrays.
- `tools/embed_syx.py` — embeds a .syx file as a C header array (the test suite's `test_bank.h`).
- `tools/gen_includes.sh` — Legacy build script (concatenates sources). Not used in current workflow.
- `tools/includes.txt` — List of source files for the legacy script.
- `library.properties` — Arduino library metadata (name, version, architectures: teensy,avr,esp32).
- `keywords.txt` — Arduino IDE syntax coloring map.
- `name.c` — USB MIDI product name string for Teensy.
- `platformio.ini` — PlatformIO project at the repo root; builds `examples/Teensy/SimplePlay` for teensy35/36/40/41 (default: teensy41).

### Demo program (`Synth_Dexed_Demo`, all platforms)
13 sections, each announced on the console before it plays, 1 s gap between sections: 1 init (INIT VOICE) · 2 piano (FM PIANO) · 3 engines (MSFA/MKI/OPL) · 4 filter (cutoff sweep) · 5 compressor (A/B) · 6 output_stage (A/B) · 7 velocity (walls @127) · 8 portamento (off/glide/glissando, ends off) · 9 controllers (bend/sustain/transpose/modwheel/aftertouch) · 10 polyphony (adaptive: +1 chord tone / 0.5 s until max notes or CPU > 100%, `DemoHost::cpu_percent()` = render time / block time) · 11 waveforms (TX81Z + custom square) · 12 mono (poly/legato/detached/fallback/glide) · 13 unison (1/2/4/8 + wide). Events are `(t_ms, action, a, b)`; section-relative times; per-section state resets (`reset()` in the generator) make the sections order-independent. Bank voices are embedded (`demo_voice_bank.h`) and loaded via `decodeVoice()` + `loadVoiceParameters()` on C++ (which panics) and via the VCED SysEx path on Python — same voice data.

### Python package (`python/`)
- `Synth_Dexed_Demo/` — Python package (high-level `Dexed` wrapper, the demo renderer `demo.py`, generated `demo_program.py`, `play_midi_from_keyboard.py`) with the pybind11 extension built inside (`_synth_dexed.*.so` via `CMakeLists.txt`).
- `CMakeLists.txt` — Build configuration (uses stub headers to replace ARM CMSIS-DSP).
- `example.py` — Example demonstrating MIDI note playback, WAV export, real-time audio.
- `pyproject.toml` — Package metadata (requires numpy, sounddevice, soundfile).

## Engine types
Three FM synthesis engines are supported:
| Engine | Description | License |
|--------|-------------|---------|
| `MSFA` | Music Synthesizer for Android (Google) | Apache 2.0 |
| `MKI` | Yamaha FM synth engine (Pascal Gauthier/Dexed) | GPL v3 |
| `OPL` | Yamaha OPL3 (PPPlay) | Apache 2.0 |

Set via `dexed.setEngineType(engine)` where `engine` is `MSFA`, `MKI`, or `OPL`.

## Important conventions
- **The audio signal path is floatless:** every per-sample stage runs on integer math only (24 bit engine, Q24 fixed point FX/compressor, LUT lookups). Floats appear only at initialization (LUT construction in the constructors/`init()` calls, `osc_freq()` at voice setup) and in the control path (MIDI handling, `keydown()`, parameter setters). The two msfa float leftovers in `Dx7Note::compute()` (pitch bend scaling, amp mod `expf`) were replaced by integer math (`float_audit` in .piotest verified: no float arithmetic in any per-sample function). Note: the msfa NEON kernel (`fm_op_kernel.cpp`, under `#ifdef __ARM_NEON`) uses NEON floats, but `__ARM_NEON` is not defined for the Teensy (cortex-m7/m4, fpv5/fpv4) or host builds, so the integer fallback compiles.
- Voice/patch data is **156 bytes** per voice (DX7 format).
- Sample rate is tied to `AUDIO_SAMPLE_RATE` (44100 Hz) via `DEXED_SAMPLE_RATE` macro.
- `#if defined(TEENSYDUINO)` guards wrap Teensy Audio Library integration in `synth_dexed.h`.
- **Voice stealing is score based (like the original Dexed):** poly keydown scores every voice — +4 not playing (`Dx7Note::isPlaying()` = any carrier envelope active, `Env::isActive()`), +2 key up, +1 same pitch; ties go to the oldest `keydown_seq`. A still ringing stolen slot keeps its oscillator phase (no `oscSync()`), and without OSC key sync a same-pitch playing voice hands its phase over (`transferPhase()`).
- **Mono mode shares the scored allocation:** every held key owns a voice slot, only the note with the mono priority sounds (`findMonoPriorityVoice()`, `setMonoPriority()`): 0 low / 1 high (default, the historical behaviour) / 2 last. A lower-priority keydown is initialized but stays silent; a keyup hands the live voice over to the remaining held note with the priority (transferState, legato). SDEX function parameter 38 sets the priority.
- **The LFO delay retriggers only when no voice is keydown** (the old code always retriggered, the commented-out TODO).
- **Portamento rates match the original Dexed:** base 2100 semitones/s (was 350) and a separate slower glissando table (base 1300, `Porta::rates_glissando`).
- **PCM domain is 2^19-scaled:** `Dexed::getSamples()` sums the voices as `engine >> 11`, placing a full envelope voice at ~1/16 of the 2^19 pcm window — the same frame headroom the DX7 has between its voice envelope and the 15 bit voice frame, because the window is the mixing domain (on the DX7: the analog low pass the 16 time multiplexed voices sum in). A full 16 voice wall fits without clipping. `PluginFx::process()` and `Compressor::doCompression()` take this integer buffer and convert to/from Q24 internally (`q24_from_pcm` = `<< 5`, `q24_to_pcm` = `>> 5`). The int16 output is `(pcm + 8) >> 4` (fixed, the "DAC"); the optional DX7 output stage quantizes each voice through the original DAC format before the sum (level-preserving, see `src/output_stage.h`).
- Dual license: **GPL v3** for Dexed/MicroDexed parts, **Apache 2.0** for msfa components.
- Voice data structure:
  - Bytes 0–125: 6 operators × 21 bytes each (EG rates/levels, scaling, detune, etc.)
  - Bytes 126–134: Pitch EG rates/levels, algorithm, feedback, oscillator sync
  - Bytes 135–143: LFO speed/delay/depth/waveform/sensitivity
  - Bytes 144–155: Transpose, name (10 chars), operator on/off (1 bit each)

### Compressor

The compressor is **available on all platforms** (Teensy included) and
**enabled by default** together with the output stage
(`setCompressor(bool)` / `getCompressor()` to toggle):

- Parameters: pre-gain, attack/release times, threshold, compression
  ratio, makeup gain. Implemented in `compressor.h` entirely in Q24
  fixed point (per-sample fused loop, Q24 direct-form-1 biquad HP
  filter, no arm_math/CMSIS dependency).
- Defaults come from the `DEXED_COMP_*` macros in `compressor.h`
  (override by defining them before the include): pre-gain 10.5 dB,
  threshold -20 dBFS, ratio 8:1, attack 5 ms, release 200 ms, makeup
  0 dB. The pre-gain is anchored to the loudest engine state (a 16
  voice wall at full velocity peaks at ~-8 dBFS with an ~11.5 dB
  crest): its peaks land just under the int16 ceiling while the
  threshold sits just below that state's smoothed level, so limiting
  only barely engages there and normal playing passes uncompressed.
  The detector is power based (smoothed RMS). A negative pre-gain
  value disables the pre-gain (the getter then reports the -128 dB
  log2 floor for that disabled marker).
- The output stage (`src/output_stage.h`, `setOutputStage()` /
  `getOutputStage()`) is likewise **on by default** and only limits
  per-voice precision (level preserving, no pumping).

## Tool usage
- Convert SYSEX banks to C headers: `python3 tools/sysex2c.py <file1.syx> [file2.syx ...]`
- With `--decode` flag: expands 128-byte packed patches to 156-byte format.
- The script validates SYSEX header (240, 67=Yamaha), 32-voice count, and checksum.
- Regenerate Q24 lookup tables after changing interval counts: `python3 tools/gen_q24_lut.py` (writes `src/q24_consts.h` and `src/q24_tables.inc`).

## Synth API overview

### Global methods
- `activate()` / `deactivate()` — Enable/disable audio processing
- `setMonoMode(bool)` / `getMonoMode()` — Mono/poly mode
- `setMaxNotes(n)` / `getMaxNotes()` — Max concurrent notes (default 4)
- `loadInitVoice()` — Load default "INIT VOICE" patch
- `loadVoiceParameters(uint8_t* data)` — Load 156-byte voice patch
- `getNumNotesPlaying()` — Get active voice count
- `getXRun()` — Buffer underrun counter
- `getRenderTimeMax()` / `resetRenderTimeMax()` — CPU usage metrics
- `setEngineType(uint8_t)` / `getEngineType()` — Select MSFA/MKI/OPL
- `processMidi(buffer, len)` — Central MIDI dispatcher (see "MIDI input" below)
- `setMidiChannel(ch)` / `getMidiChannel()` — MIDI channel filter for processMidi (0 = omni)
- `getLastSysexStatus()` — Status code of the last SysEx handled by processMidi
- `getVoiceSysex(buffer, size)` — Build a complete 1-voice bulk dump message (VCED, 163 bytes) of the current voice; the answer to a dump request

### Sound methods
- `keydown(pitch, velocity)` / `keyup(pitch)` — Note on/off
- `setSustain(bool)` / `getSustain()` — Sustain pedal
- `setPitchbend(int16_t)` / `setModWheel(uint8_t)` — MIDI controllers
- `setAftertouch(uint8_t)` / `setBreathController(uint8_t)` / `setFootController(uint8_t)`
- `setMasterTune(int8_t)` — ±50 cents global tuning

### MIDI input
`Dexed::processMidi(const uint8_t* buffer, uint16_t len)` (`src/dexed.cpp`) is the central MIDI dispatcher: feed it raw MIDI bytes (serial stream or usbMIDI/serial buffer) and it parses Note On/Off (velocity 0 = Note Off), CC, channel aftertouch, pitch bend and Yamaha DX7 SysEx. The parser keeps its state between calls, so buffers may split messages, contain running status, and stream SysEx in chunks; system real-time bytes (0xf8-0xff) are ignored anywhere in the stream (per MIDI spec). Returns the number of complete messages dispatched.
- CC map (remappable): default 1 mod wheel, 2 breath, 4 foot, 5 portamento time, 12 compressor (>= 64 = on), 13 output stage (>= 64 = on), 64 sustain, 65 portamento on/off, 66 sostenuto, 74 filter cutoff, 71 filter resonance, 120 all sound off (panic), 121 reset all controllers, 123 all notes off. `setCCMapping(control, cc)` / `getCCMapping(control)` route one entry to another CC (control = `CC_*` enum from dexed.h, e.g. `CC_SUSTAIN`; 0 = unmapped; a cc already used by another control is taken away from it). Controller value setters are followed by `ControllersRefresh()` (the setters alone do not refresh); the filter CCs map 0..127 to `setFilterCutoff()`/`setFilterResonance()`.
- Channel filter: `setMidiChannel(0)` = omni (default), 1..16 = fixed channel; `getMidiChannel()`. Applies to channel voice messages only; SysEx device numbers are not filtered (any device is accepted).
- SysEx (original DX7 only, no DX7II): complete messages run through `checkSystemExclusive()`.
  - **1-voice bulk dump / VCED (163 bytes)**: `F0 43 0n 00 01 1B <155 unpacked voice bytes> <cs> F7`. Checksum-validated and loaded immediately (`loadVoiceParameters(sysex + 6)`); the operator enable byte (`data[155]`) is not part of VCED and survives voice loads. Status 100.
  - **32-voice bank dump (4104 bytes)**: `F0 43 0n 09 20 00 <4096> <cs> F7` — checksum-validated (status 200); there is no bank memory, but the validated payload is available for the sketch via `hasBankDump()` / `getBankDump(buf, size)` (copies the 4096 packed voice bytes, e.g. to write them to SD or EEPROM; the flag clears on read or when the next SysEx starts). `getBankSysex(voices, count, buf, size)` builds such a message from 1..32 unpacked 156-byte voices (`DEXED_MIDI_SYSEX_BANK_DUMP` buffer size); Python has `get_bank_sysex()` / `get_bank_dump()` and the demo helper `pack_bank_dump(packed_voices)` for 128-byte packed voices. A single voice can be picked from a bank dump without loading it: `getBankVoice(dump, size, index, packed_voice)` (static, no synth state; the 4104-byte message form is header- and checksum-validated, returns 128 or -1/-2; Python: `get_bank_voice(dump, index)`).
  - **Parameter change (7 bytes)**: `F0 43 1n gg pp vv F7` (no checksum). Group byte `gg`: bits 6-2 = group (0 = voice, 2 = function, 3 = SDEX function), bits 1-0 = high bits of the parameter number. Voice parameters 0-155 are written into the VCED-layout voice data (status 300+param); function parameters 64-77 are applied to the controllers (status = param number): 64 master tune (50 = center), 65/66 PB range/step, 67-69 portamento mode/glissando/time, 70/71 mod wheel range/assign, 72/73 foot, 74/75 breath, 76/77 aftertouch (assign bits: 1 pitch, 2 amp, 4 EG bias). Group 3 = the SDEX function parameters (see below).
  - **Dump request (5 bytes)**: `F0 43 2n 00 F7` asks for the 1-voice (VCED) dump (status 500); `F0 43 2n 7D F7` asks for the SDEX function state dump (status 501). The requester's device number is remembered. The engine has no MIDI out: answer from the sketch with `getVoiceSysex(buf, sizeof(buf))` (returns 163, the complete message `F0 43 0n 00 01 1B <155 bytes> <cs> F7`, device n echoes the request) plus `getVoiceExtraSysex()` right after it, or with `getFunctionStateSysex()` (86 bytes). Requests for other formats are rejected (-14).
  - **SDEX message family** (private format `0x7d`, a real DX7 ignores unknown formats silently): every block is `F0 43 0n 7D <byte count 14 bit> <type> <payload> <cs> F7`, dispatched by the message type — unknown types are rejected with -15, checksum errors with -16:
    - **type 1, voice extension v1 (11 bytes)**: `<op_enable> <rsvd>` — the operator enable byte that does not fit into the 155 byte VCED layout; survives later VCED loads (status 600).
    - **type 2, voice extension v2 (16 bytes)**: `<op_enable> <wf OP6..OP1>` — additionally the TX81Z waveform of every operator (global state, so it travels with the bundle; wf 8 without a table falls back to 0). Built by `getVoiceExtraSysex()` (buffer `DEXED_MIDI_SYSEX_VOICE_EXTRA`), send right after `getVoiceSysex()` (status 600).
    - **type 3, custom wave upload (1290 bytes)**: `<operator 0-5 (OP6..OP1)> <256 points x 5 bytes little endian 7-bit groups of the int32 Q30 sample>` — the data path for waveform 8; applied like `setCustomWave()` and selects waveform 8 (status 610).
    - **type 4, function state dump (86 bytes)**: `<count=38> <38 x (param, value)>` — all SDEX function parameters at once; built by `getFunctionStateSysex()` (buffer `DEXED_MIDI_SYSEX_FUNCTION_STATE`); receivable too (status 620; one unknown parameter rejects the whole block with -17). The round trip is byte-stable.
  - **SDEX function parameters ("group 3" parameter changes)**: the Synth_Dexed engine settings that are not part of a voice — 0 engine type (0/1/2), 1 output stage, 2 compressor, 3-8 compressor pre-gain (0-84 → 0..21 dB in 0.25 dB)/threshold (0-60 → 0..-60 dBFS)/ratio (10-160 → 1..16, ×10)/attack (0-99 → 1..100 ms)/release (0-127 → 10..1280 ms in 10 ms)/makeup, 10-15 TX81Z waveform per operator (data op 0..5 = OP6..OP1; 0-7, 8 = custom), 16 mono, 17 unison voices (1-16, clamped to max notes), 18-33 unison detune slots (0-126 → -63..+63 cents), 34 velocity scale (0/1/2), 35 gain (0-127 → 0..1.27), 36/37 pitch bend range up/down (0-12 semitones each; the DX7 function param 65 sets both directions at once), 38 mono priority (0 low/1 high/2 last). Values are clamped (never rejected; scales chosen so the factory defaults round trip exactly), unknown parameters → -17, success → status 700+param. Python: `SDEX_FUNC_*` constants; full table in docs/FORMATS.md.
  - **DX7II-only formats** (ACED 0x05, AMEM 0x06, performance 0x19, PMEM 0x7E) are rejected with status -13.
  - Status via `getLastSysexStatus()`: the checkSystemExclusive codes, plus -12 = message longer than `DEXED_MIDI_SYSEX_MAX` (discarded). The buffer size is `DEXED_MIDI_SYSEX_MAX` (default 4104; define before including dexed.h, e.g. 163, to trade bank dumps for RAM). `DEXED_MIDI_SYSEX_VOICE_DUMP` (163) is the buffer size needed by `getVoiceSysex()`.
- Program change and poly aftertouch are parsed but ignored (no bank storage).
- Python: `process_midi(bytes_or_array)`, `set_midi_channel()`, `get_midi_channel()`, `get_last_sysex_status()`, `get_voice_sysex()`; tests in `python/tests/test_midi.py` (feed everything through the parser, including the bank dump from `tools/sysex/test.syx`, the dump request round trip and the DX7II rejections).
- Usage pattern (Teensy): collect `Serial1.readBytes()` (or usbMIDI bytes) into a buffer each loop() iteration and hand it to `dexed.processMidi(buf, n)`; call it from loop(), not from the audio ISR, like the other note/control methods. For a dump request, check `getLastSysexStatus() == 500` right after and send `getVoiceSysex()` back over the same interface.

### Voice config (operator-level)
Each operator has:
- EG rates (R1–R4), levels (L1–L4)
- Keyboard scaling (break point, left/right depth/curve, rate scale)
- Output level, detune, frequency coarse/fine
- Mode (normal/fM), amp mod sensitivity, velocity sensitivity
- TX81Z waveform (see below)

### Operator waveforms (TX81Z)
`src/waveforms.h` implements the 8 YM2414/OPZ operator waveforms (per ymfm):
`0` sine · `1` sin² (sign preserved) · `2` half sine (2nd half 0) · `3` sin² half ·
`4–7` even variants (base shape at double phase, original phase gates the 2nd half).
`8` = custom table. API: `setWaveform(op, wf 0..7)` / `getWaveform(op)`,
`setCustomWave(op, const int32_t* 256 Q30 samples)` (sets wf 8) / `clearCustomWave(op)`.
Not part of the 156-byte patch — a global per-instance setting that survives voice loads.
Key facts:
- One operator period = 2^24 phase units in **all three engines** (the sine lookups
  index within the lower 24 bits). The second-half mask is bit 23, and the doubled
  shapes 4–7 evaluate the sine at `phase << 1` while the mask keeps the original
  (modulated) phase. Phases/freqs are never stored doubled; the doubling happens at
  lookup time (`fm_op_kernel.cpp`, `mkiSinW()`, `oplSinW()`).
- MKI/OPL square the sin in the log domain (attenuation ×2); the msfa path squares
  linearly in the sine table scale (Q24, `waveformSquareQ24`).
- Custom tables: 256 points, one period, Q30, linear interpolation
  (`idx = (p >> 16) & 255`); the envelope is applied linearly through `Exp2::lookup`
  (MKI env 1024/octave, OPL env 32/octave) so the custom wave tracks the operator EG.
- Python: `set_waveform(op, wf)` / `get_waveform(op)` / `set_custom_wave(op, 256
  samples −1..1)` / `clear_custom_wave(op)`; demo section `waveforms`.

### Global voice settings
- Algorithm (0–31), Feedback (0–7), Oscillator Sync
- LFO speed/delay/depth/waveform, Pitch mod sensitivity
- Transpose (–48 to +48)

### Audio output (Teensy)
- `AudioSynthDexed` inherits from `AudioStream`
- Output pins: `AudioOutputI2S` (SGTL5000 codec)
- Optional USB audio: `AudioOutputUSB`

## License
- **Dexed/MicroDexed engine (MKI)**: GPL v3 — see `LICENSE-GPL3.txt`
- **msfa (MSFA) and OPL engines**: Apache 2.0 — see `LICENSE-APACHE2.txt`

## Credits & thanks
- Dexed engine by Pascal Gauthier (asb2m10)
- DX Synth engine (msfa): Raph Levien and Google team
- OPL engine: PPPlay implementation
- MicroDexed: Thies Pottier, Lars Pelz, Mark (@positionhigh)
