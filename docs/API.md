# Synth_Dexed API Reference

Complete API documentation for Synth_Dexed, a port of the Dexed FM
synthesizer engine for Teensy 3.5/3.6/4.x, ESP32, Raspberry Pi Pico 1/2
and Daisy Seed (Arduino/PlatformIO) with a native Python binding for
development, testing and audio rendering.

For the byte-level data formats behind the dump APIs (VCED, VMEM/VBD,
SDEX, ...) see [FORMATS.md](FORMATS.md).

There are two API layers:

| Layer | Header / module | Purpose |
|-------|-----------------|---------|
| C++ / Arduino | `src/synth_dexed.h`, `src/dexed.h` | AudioSynthDexed (Teensy Audio Library output) or plain `Dexed` engine |
| Python | `Synth_Dexed_Demo` package (`python/`) | `Dexed` wrapper with numpy rendering, WAV export, real-time streaming |

All method names match 1:1 between layers (C++ `camelCase`, Python
`snake_case`) unless noted otherwise.

---

## Table of contents

1. [Getting started](#getting-started)
2. [Global methods](#global-methods)
3. [Sound methods (notes, pedals, controllers)](#sound-methods)
4. [MIDI input (`processMidi`)](#midi-input)
5. [MIDI control changes (CC mapping)](#midi-control-changes)
6. [SysEx: dumps, dump requests and extension blocks](#sysex)
7. [Voice configuration (operators and common parameters)](#voice-configuration)
8. [TX81Z operator waveforms](#tx81z-operator-waveforms)
9. [Output stage and compressor](#output-stage-and-compressor)
10. [Engine types](#engine-types)
11. [Python-only API](#python-only-api)
12. [Constants](#constants)
13. [Status and error codes](#status-and-error-codes)
14. [Engine quirk: pending voice refresh](#engine-quirk)

---

## Getting started

### Arduino / Teensy (C++)

```cpp
#include <synth_dexed.h>

AudioSynthDexed dexed(4, AUDIO_SAMPLE_RATE);   // 4 voices, 44100 Hz
AudioOutputI2S          audioOutput;
AudioConnection         patchCord(dexed, 0, audioOutput, 0);
AudioControlSGTL5000    sgtl5000_1;

void setup() {
  AudioMemory(32);
  sgtl5000_1.enable();
  sgtl5000_1.volume(0.6);
  dexed.setEngineType(MKI);          // MKI, MSFA or OPL
  dexed.setGain(0.7f);
  dexed.activate();
  dexed.keydown(60, 100);            // MIDI note 60, velocity 100
}

void loop() {
  // feed raw MIDI bytes (Serial1, usbMIDI, ...) into the dispatcher:
  // dexed.processMidi(buffer, len);
}
```

`AudioSynthDexed` inherits everything from `Dexed` (below) and adds the
Teensy Audio Library `update()` output. On non-Teensy platforms the
plain `Dexed` class renders into int16 buffers via
`getSamples(buffer, n)`.

### Python

```python
from Synth_Dexed_Demo import Dexed

d = Dexed(max_notes=8, sample_rate=44100)
d.render(128)                     # consume the pending voice refresh
d.keydown(60, 100)
audio = d.render(44100)           # one second of audio (float32 numpy)
d.keyup(60)
d.save_wav(audio, "out.wav")
```

> **Important:** after `load_voice()` / `load_init_voice()` /
> `refresh_voice()`, render one buffer *before* the first `keydown()` —
> see [Engine quirk](#engine-quirk).

---

## Global methods

### Constructor

| C++ | Python |
|-----|--------|
| `Dexed(uint8_t maxnotes, uint32_t rate)` | `Dexed(max_notes=8, sample_rate=44100)` |
| `AudioSynthDexed(uint8_t max_notes, uint16_t sample_rate)` | — |

Creates the engine with `maxnotes` voice slots (1..16) at `rate` Hz
(sample rate is tied to `AUDIO_SAMPLE_RATE` = 44100 via
`DEXED_SAMPLE_RATE`). The constructor loads the INIT VOICE and enables
all six operators.

### Lifecycle and voices

| Method | Description |
|--------|-------------|
| `activate()` | Enable audio processing: panic + controller refresh. |
| `deactivate()` | Disable audio processing (panic). |
| `setMaxNotes(n)` / `getMaxNotes()` | Set/get the polyphony (1..16, default 4 on Teensy). Releases all notes when changed. |
| `setMonoMode(bool)` / `getMonoMode()` | Monophonic mode: every held key owns a voice slot, only the note with the mono priority sounds; on keyup the voice hands over to the remaining held note with the priority (legato state transfer). Notes off on change. |
| `setMonoPriority(p)` / `getMonoPriority()` | Mono note priority: 0 = lowest held note, 1 = highest held note (default, the historical behaviour), 2 = last pressed note. |
| `setUnison(voices, detunes = nullptr)` / `getUnison()` | Unison stack: up to `max_notes` voices per note, each detuned. `detunes` is an optional array of `voices` cent offsets (defaults grow symmetrically with the voice count). |
| `setUnisonDetune(voice, cents)` / `getUnisonDetune(voice)` | Detune (cents) of one unison voice slot. |
| `setNoteRefreshMode(bool)` | Note refresh mode: retrigger a re-struck note (`true`) or keep its envelope running (default). |
| `panic()` | Stop all notes immediately (all sound off). |
| `notesOff()` | Release all notes (envelopes run out; unlike `panic()` the sound decays naturally). |
| `getXRun()` | Buffer underrun counter (audio blocks that missed their deadline). |
| `getRenderTimeMax()` / `resetRenderTimeMax()` | Worst-case render time of one audio block (µs) — CPU load metric. |

### Voice data (DX7 patch memory)

The internal voice is a 156-byte DX7 patch: 155 bytes in the unpacked
VCED layout (see `DEXED_VOICE_OFFSET`, `DEXED_OP_*` enums in
`dexed.h`) plus the **operator enable byte at index 155** (6 bit, one
bit per operator — not part of the MIDI VCED format).

| Method | Description |
|--------|-------------|
| `loadInitVoice()` | Load the default "INIT VOICE" patch. |
| `loadVoiceParameters(data)` | Copy the first **155 bytes** of `data` into the voice (unpacked VCED layout). The operator enable byte survives. Arms a voice refresh — see [Engine quirk](#engine-quirk). |
| `getVoiceData(data_copy)` | Copy the full 156-byte voice out (`Python: get_voice_data()` returns a numpy array). |
| `setVoiceDataElement(address, value)` / `getVoiceDataElement(address)` | Write/read one byte of the voice data (addresses 0..155). Arms a voice refresh. |
| `decodeVoice(data, encoded_data)` | Unpack a 128-byte VMEM bank voice into `data` (156 bytes). |
| `encodeVoice(encoded_data)` | Pack the current voice into the 128-byte VMEM bank format. |
| `setOPAll(ops)` | Operator enable mask (bit 0..5 = OP1..OP6), same as `data[155]`. |

---

## Sound methods

### Notes

| Method | Description |
|--------|-------------|
| `keydown(pitch, velo)` | Press a note (pitch 0..127, velocity 1..127). Honors mono mode and the unison stack. |
| `keyup(pitch)` | Release a note. |
| `getNumNotesPlaying()` | Number of voices that currently produce audio (a released voice counts until its envelope is silent). |
| `setVelocityScale(setup)` | Velocity scaling mode: 0 = off, 1 = DX7 curve, 2 = DX7II curve (`MIDI_VELOCITY_SCALING_*`). The two-argument variant `setVelocityScale(offset, max)` defines a custom linear velocity window instead. |

### Pedals

| Method | Description |
|--------|-------------|
| `setSustain(bool)` / `getSustain()` | Sustain pedal: released notes keep sounding until the pedal goes up. |
| `setSostenuto(bool)` / `getSostenuto()` | Sostenuto pedal: only the notes *held while engaging* are caught. |
| `setHold(bool)` / `getHold()` | Hold (key hold) pedal. |

### Master tuning and pitch

| Method | Description |
|--------|-------------|
| `setMasterTune(cents)` / `getMasterTune()` | Global tuning in cents, clamped to -99..+99 (0 = center). |
| `setPitchbend(value)` / `getPitchbend()` | Pitch bend as signed 14-bit value, -8192..+8191 (0 = center). The two-byte MIDI variant `setPitchbend(lsb, msb)` is available in C++. |
| `setPitchbendRange(range)` / `getPitchbendRange()` | Pitch bend range in semitones (0..12), set symmetrically for both directions. `getPitchbendRange()` reads the symmetric mirror: 0 means the two directions differ. |
| `setPitchbendRange(range_up, range_dn)` | Asymmetric pitch bend range (C++ overload, Python `set_pitchbend_range2`): separate semitone range for bend up and bend down (0..12 each). |
| `getPitchbendRangeUp()` / `getPitchbendRangeDn()` | The per-direction pitch bend ranges. |
| `setPitchbendStep(step)` / `getPitchbendStep()` | Pitch bend step quantization in semitones (0 = continuous). |
| `setTranspose(t)` / `getTranspose()` | Voice transpose (DX7 setting, 0..48, 24 = no shift, applied at keydown). |

### Portamento

| Method | Description |
|--------|-------------|
| `setPortamento(mode, glissando, time)` | All three at once: mode (0/1), glissando (0/1), time (0..99). |
| `setPortamentoMode(m)` / `getPortamentoMode()` | Portamento on/off (0/1). **Note:** any `setPortamentoTime() > 0` enables the glide, too. |
| `setPortamentoGlissando(g)` / `getPortamentoGlissando()` | Quantize the glide to semitones (0/1); glissando glides on its own, slower rate table. |
| `setPortamentoTime(t)` / `getPortamentoTime()` | Glide time 0..99 (0 = off). |

### Controllers

The four DX7 controllers (mod wheel, breath, foot, aftertouch) each
have a value, a range and a target bitmask (bit 0 = pitch, bit 1 =
amplitude, bit 2 = EG bias):

| Method | Description |
|--------|-------------|
| `setModWheel(v)` / `getModWheel()` | Mod wheel value 0..127. Value setters **do not refresh** the controllers — call `ControllersRefresh()` afterwards (a MIDI CC does that automatically). |
| `setBreathController(v)` / `getBreathController()` | Breath controller value. |
| `setFootController(v)` / `getFootController()` | Foot controller value. |
| `setAftertouch(v)` / `getAftertouch()` | Aftertouch value. |
| `setMWController(range, assign, mode)` | Mod wheel range (0..99), target bits, mode (0 = linear, 1 = reverse). |
| `setFCController(range, assign, mode)` | Foot controller range/assign/mode. |
| `setBCController(range, assign, mode)` | Breath controller range/assign/mode. |
| `setATController(range, assign, mode)` | Aftertouch range/assign/mode. |
| `setModWheelRange(r)` / `getModWheelRange()` | Range of one controller (0..12). Same pattern: `set{Foot,Breath,Aftertouch}Range`. |
| `setModWheelTarget(bits)` / `getModWheelTarget()` | Target bitmask of one controller (1 = pitch, 2 = amp, 4 = EG bias). Same pattern: `set{Foot,Breath,Aftertouch}Target`. |
| `ControllersRefresh()` | Re-evaluate all controller values (call after direct value setters). |
| `resetControllers()` | Reset all controller values, ranges and targets to their defaults. |

### Filter and gain (not available on the original DX7)

| Method | Description |
|--------|-------------|
| `setFilterCutoff(cutoff)` / `getFilterCutoff()` | Q24 lowpass cutoff, 0.0 (closed) .. 1.0 (open). Routed from CC 74 by default (see [CC mapping](#midi-control-changes)). |
| `setFilterResonance(res)` / `getFilterResonance()` | Q24 lowpass resonance, 0.0 .. 1.0. Routed from CC 71. |
| `setGain(g)` / `getGain()` | Output gain of the `PluginFx` stage. |

---

## MIDI input

### `processMidi(buffer, len)` — the central dispatcher

```cpp
uint8_t buffer[64];
uint16_t n = Serial1.readBytes(buffer, sizeof(buffer));
dexed.processMidi(buffer, n);
```

Feeds raw MIDI bytes into the synth and dispatches:

- Note On / Note Off (Note On with velocity 0 = Note Off)
- Control Change (through the [CC mapping](#midi-control-changes))
- Channel Aftertouch, Pitch Bend
- Yamaha DX7 SysEx ([dumps](#sysex), parameter changes, dump requests)

**Streaming parser:** the parser keeps its state between calls, so
buffers may end in the middle of a message, contain running status, or
hold a SysEx that a later call completes with `0xf7`. System real-time
bytes (`0xf8`..`0xff`) are ignored anywhere in the stream (per MIDI
spec). Returns the number of complete messages dispatched.

Call it from `loop()`, never from the audio ISR. The status of the
last completed SysEx is available via `getLastSysexStatus()` (see
[Status codes](#status-and-error-codes)).

### Channel filter

| Method | Description |
|--------|-------------|
| `setMidiChannel(ch)` / `getMidiChannel()` | 0 = omni (default, all channels), 1..16 = fixed MIDI channel. Applies to channel voice messages only; SysEx device numbers are not filtered. |

---

## MIDI control changes

Incoming CCs are routed through a **remappable dispatch table**. The
table entry is identified by a `CC_*` control constant (C++ enum in
`dexed.h`, exported as module constants in Python); the value is the
MIDI CC number it is bound to.

Default mapping:

| CC | Control constant | Function |
|----|------------------|----------|
| 1 | `CC_MOD_WHEEL` | mod wheel |
| 2 | `CC_BREATH` | breath controller |
| 4 | `CC_FOOT` | foot controller |
| 5 | `CC_PORTAMENTO_TIME` | portamento time (0 = off) |
| 64 | `CC_SUSTAIN` | sustain pedal (>= 64 = on) |
| 65 | `CC_PORTAMENTO_MODE` | portamento on/off (>= 64 = on) |
| 66 | `CC_SOSTENUTO` | sostenuto pedal (>= 64 = on) |
| 74 | `CC_FILTER_CUTOFF` | Q24 lowpass cutoff (0 = closed .. 127 = open) |
| 71 | `CC_FILTER_RESONANCE` | Q24 lowpass resonance |
| 120 | `CC_ALL_SOUND_OFF` | all sound off → `panic()` |
| 121 | `CC_RESET_ALL_CONTROLLERS` | reset all controllers |
| 123 | `CC_ALL_NOTES_OFF` | all notes off |

```cpp
dexed.setCCMapping(CC_SUSTAIN, 21);   // sustain now on CC 21
uint8_t cc = dexed.getCCMapping(CC_SUSTAIN);   // -> 21
dexed.setCCMapping(CC_MOD_WHEEL, 0);  // unmap: CC ignored
```

Rules:

- `cc = 0` unmaps a control (it is then ignored by `processMidi`).
- A CC number is unique in the table: mapping it to a second control
  removes it from the first one.
- The CC table only affects `processMidi()`; direct setter calls are
  unaffected.
- The DX7 hardware has these numbers hard wired — remapping is a
  Synth_Dexed extension.

---

## SysEx

The dispatcher accepts complete Yamaha DX7 SysEx messages (the parser
also assembles them from chunks). Messages the original DX7 knows are
handled DX7-conformantly; DX7II-only formats are rejected explicitly.

### Received messages

| Message | Layout | Status |
|---------|--------|--------|
| 1-voice bulk dump (VCED) | `F0 43 0n 00 01 1B <155 unpacked> <cs> F7` (163) | **100** — loaded immediately (`loadVoiceParameters(sysex+6)`) |
| 32-voice bank dump (VBD/VMEM) | `F0 43 0n 09 20 00 <4096> <cs> F7` (4104) | **200** — validated; payload available via `getBankDump()` |
| Parameter change (voice) | `F0 43 1n gg pp vv F7` (7) | **300+param** (0..455) — written into the voice data |
| Parameter change (function) | `F0 43 1n 08 pp vv F7` (7, pp = 64..77) | **64..77** — applied to the controllers |
| Parameter change (SDEX function) | `F0 43 1n 0c pp vv F7` (7, group 3) | **700+param** — applied to the engine settings |
| Dump request (VCED) | `F0 43 2n 00 F7` (5) | **500** — answer with `getVoiceSysex()` |
| Dump request (function state) | `F0 43 2n 7D F7` (5) | **501** — answer with `getFunctionStateSysex()` |
| SDEX voice extension v1/v2 | `F0 43 0n 7D 00 03/08 <type> <payload> <cs> F7` (11/16) | **600** — operator enable (v2: + TX81Z waveforms) applied |
| SDEX custom wave upload | `F0 43 0n 7D 0A 02 03 <op> <1280> <cs> F7` (1290) | **610** — table uploaded, waveform 8 selected |
| SDEX function state | `F0 43 0n 7D 00 48 04 <count> <pairs> <cs> F7` (80) | **620** — all function parameters applied |
| DX7II formats (ACED 0x05, AMEM 0x06, performance 0x19, PMEM 0x7E) | — | **-13** — not supported |

Function parameter numbers (SysEx group 2): 64 master tune (50 =
center, -50..+49 cents), 65/66 pitch bend range/step, 67/68/69
portamento mode/glissando/time, 70/71 mod wheel range/assign, 72/73
foot, 74/75 breath, 76/77 aftertouch (assign bits: 1 = pitch, 2 = amp,
4 = EG bias). The SDEX function parameters (group 3) are listed in
[FORMATS.md](FORMATS.md#sdex-function-parameters).

Error codes: see [Status and error codes](#status-and-error-codes).

### Sending dumps

The engine has **no MIDI output** — it builds messages, the sketch
sends them. All builders return the message length or -1 (buffer too
small); the device number echoes the last received dump request
(0 if none):

| Method | Builds | Buffer size |
|--------|--------|-------------|
| `getVoiceSysex(buf, size)` | VCED dump of the current voice (163 bytes) | `DEXED_MIDI_SYSEX_VOICE_DUMP` |
| `getVoiceExtraSysex(buf, size)` | SDEX voice extension v2 (16 bytes, format 0x7d): operator enable byte + the 6 TX81Z waveforms | `DEXED_MIDI_SYSEX_VOICE_EXTRA` |
| `getFunctionStateSysex(buf, size)` | SDEX function state dump (80 bytes): all 35 group 3 parameters as (param, value) pairs | `DEXED_MIDI_SYSEX_FUNCTION_STATE` |
| `getBankSysex(voices, count, buf, size)` | 32-voice bank dump (4104 bytes) from 1..32 unpacked 156-byte voices; missing slots are zero filled | `DEXED_MIDI_SYSEX_BANK_DUMP` |
| `setSdexFunctionParam(param, value)` / `getSdexFunctionParam(param, &value)` | apply/read one SDEX function parameter in the SysEx scale (the group 3 changes and the state dump use the same table) | — |

The typical dump-request answer:

```cpp
if (dexed.getLastSysexStatus() == 500) {
  uint8_t buf[DEXED_MIDI_SYSEX_VOICE_DUMP];
  uint16_t len = dexed.getVoiceSysex(buf, sizeof(buf));
  if (len > 0) Serial1.write(buf, len);   // optionally followed by:
  // uint8_t xbuf[DEXED_MIDI_SYSEX_VOICE_EXTRA];
  // len = dexed.getVoiceExtraSysex(xbuf, sizeof(xbuf));
  // if (len > 0) Serial1.write(xbuf, len);
}
```

### SDEX extension blocks (Synth_Dexed private, format 0x7d)

The SDEX family carries data that does not fit into the
DX7-compatible VCED layout. Every block shares the envelope
`F0 43 0n 7D <byte count 14 bit> <type> <payload> <cs> F7` and is
dispatched by its message type (a receiver that does not know the
type rejects the block with status -15 without touching its state):

| Type | Carries | Status |
|------|---------|--------|
| 1 | voice extension v1: the operator enable byte (`data[155]`) | 600 |
| 2 | voice extension v2: operator enable + the 6 TX81Z operator waveforms (global state, so it travels with the bundle) | 600 |
| 3 | custom wave upload: one 256-point Q30 table (selects waveform 8) | 610 |
| 4 | function state: all group 3 parameters as (param, value) pairs | 620 |

- Send the voice extension **right after** `getVoiceSysex()` when the
  receiver is a Synth_Dexed. A real DX7 ignores unknown formats
  silently.
- On reception it is applied immediately (status 600) and survives
  later VCED loads (which only copy 155 bytes), so the block may
  arrive before or after its VCED.
- The **SDEX function parameters** (the "group 3" parameter changes
  and the function state dump) address the Synth_Dexed engine
  settings that are not part of a voice: engine type, output stage,
  compressor, TX81Z waveforms, mono, unison, velocity scale, gain —
  see [FORMATS.md](FORMATS.md#sdex-function-parameters) for the
  complete table with ranges and scales.
- **Adding parameters later:** new message types and new group 3
  parameter numbers. The 14-bit byte count allows payloads up to
  16383 bytes; older receivers reject unknown types (status -15) and
  unknown parameters (status -17) without touching their state.

### Bank dumps: send and receive

```cpp
// Receive: a validated bank (status 200) can be stored externally:
if (dexed.getLastSysexStatus() == 200 && dexed.hasBankDump()) {
  uint8_t bank[DEXED_MIDI_SYSEX_BANK_PAYLOAD];      // 4096 packed bytes
  dexed.getBankDump(bank, sizeof(bank));            // clears the flag
  // ... write bank to SD / EEPROM / flash ...
}

// Send: build a 4104-byte bank dump from 32 unpacked voices:
uint8_t voices[32][156];
// ... fill voices ...
uint8_t buf[DEXED_MIDI_SYSEX_BANK_DUMP];
uint16_t len = dexed.getBankSysex(&voices[0][0], 32, buf, sizeof(buf));
if (len > 0) Serial1.write(buf, len);
```

A received bank dump is only validated (there is no bank memory in the
engine); `hasBankDump()`/`getBankDump()` hand the payload to the
application. The flag also clears when the next SysEx starts.

To pick a single voice out of a bank dump without loading anything,
`getBankVoice(dump, size, index, packed_voice)` extracts the 128-byte
packed voice at `index` (0..31). `dump` is either the complete 4104-byte
message (then header and checksum are validated first, returning -2 on
mismatch) or the bare 4096-byte payload as returned by `getBankDump()`
(not verifiable). Returns 128 on success, -1 on invalid arguments. The
function is static and uses no synth state; the returned voice loads
via a constructed VCED dump (`pack_voice_dump()` in Python) or is
written to storage as-is.

### External storage

`.syx` files are the canonical format — the file content is exactly
the MIDI byte stream:

- `voice.syx` — a VCED dump (optionally followed by its SDEX extension
  block in the same file)
- `bank.syx` — a 4104-byte bank dump
- multi-message `.syx` chains are standard (the TX81Z "ALL" dump is
  one, too)

Every DX7 librarian can store/load Synth_Dexed dumps, and a real DX7
loads the DX7-compatible parts (ignoring SDEX blocks).

---

## Voice configuration

All parameters write into the internal voice and arm a voice refresh
([Engine quirk](#engine-quirk)). `op` is 0..5 (OP1..OP6), `step`
1..4 for EG rates/levels.

### Operator parameters

| Method | Range |
|--------|-------|
| `setOPRate(op, step, rate)` / `getOPRate` | EG rate 1..4 per operator, 0..99 |
| `setOPLevel(op, step, level)` / `getOPLevel` | EG level 1..4 per operator, 0..99 |
| `setOPKeyboardLevelScalingBreakPoint(op, v)` | keyboard level scaling break point, 0..99 |
| `setOPKeyboardLevelScalingDepthLeft/Right(op, v)` | level scaling depth left/right, 0..99 |
| `setOPKeyboardLevelScalingCurveLeft/Right(op, v)` | level scaling curve, 0..3 |
| `setOPKeyboardRateScale(op, v)` | rate scaling, 0..7 |
| `setOPAmpModulationSensity(op, v)` | amp mod sensitivity, 0..3 |
| `setOPKeyboardVelocitySensity(op, v)` | key velocity sensitivity, 0..7 |
| `setOPOutputLevel(op, v)` | operator output level, 0..99 |
| `setOPMode(op, mode)` | oscillator mode: 0 = ratio, 1 = fixed |
| `setOPFrequencyCoarse(op, v)` | frequency coarse, 0..31 |
| `setOPFrequencyFine(op, v)` | frequency fine, 0..99 |
| `setOPDetune(op, v)` | detune, 0..14 (7 = center) |

Bulk helpers: `setOPRateAll(rate)`, `setOPLevelAll(level)`,
`setOPRateAllCarrier(step, rate)`, `setOPLevelAllCarrier(step, level)`,
`setOPRateAllModulator(step, rate)`, `setOPLevelAllModulator(step,
level)` — apply to all operators or all carriers/modulators of the
current algorithm.

### Pitch EG and common parameters

| Method | Range |
|--------|-------|
| `setPitchRate(step, rate)` / `getPitchRate` | pitch EG rate 1..4, 0..99 |
| `setPitchLevel(step, level)` / `getPitchLevel` | pitch EG level 1..4, 0..99 |
| `setAlgorithm(a)` / `getAlgorithm` | algorithm 0..31 |
| `setFeedback(f)` / `getFeedback` | feedback 0..7 |
| `setOscillatorSync(b)` / `getOscillatorSync` | oscillator key sync on/off |
| `setLFOSpeed(v)` / `getLFOSpeed` | LFO speed 0..99 |
| `setLFODelay(v)` / `getLFODelay` | LFO delay 0..99 |
| `setLFOPitchModulationDepth(v)` / `getLFOPitchModulationDepth` | LFO pitch mod depth 0..99 |
| `setLFOAmpModulationDepth(v)` / `getLFOAmpModulationDepth` | LFO amp mod depth 0..99 |
| `setLFOSync(b)` / `getLFOSync` | LFO key sync on/off |
| `setLFOWaveform(w)` / `getLFOWaveform` | LFO waveform 0..5 (triangle, saw down, saw up, square, sine, sample & hold) |
| `setLFOPitchModulationSensitivity(v)` / `getLFOPitchModulationSensitivity` | LFO pitch mod sensitivity 0..7 |
| `setName(name[11])` / `getName(buf[11])` | 10-character patch name |

---

## TX81Z operator waveforms

Beyond the DX7 sine operator, Synth_Dexed implements the eight YM2414
(OPZ) waveforms of the TX81Z plus user tables:

| Waveform | Shape |
|----------|-------|
| 0 | sine (DX7 default) |
| 1 | sin² (sign preserved) |
| 2 | half sine (second half 0) |
| 3 | sin² half |
| 4–7 | even variants: base shape at double phase, original phase gates the second half |
| 8 | custom table (requires `setCustomWave`) |

| Method | Description |
|--------|-------------|
| `setWaveform(op, wf)` / `getWaveform(op)` | Select the waveform of one operator (0..7; 8 only after a table was uploaded). Invalid values fall back to 0. |
| `setCustomWave(op, samples)` / `clearCustomWave(op)` | Upload a custom waveform: exactly 256 samples of one period as Q30 int32 (-2^30..2^30-1); selects waveform 8. `clearCustomWave` removes it (back to sine). |

Key facts:

- One operator period is 2^24 phase units in **all three engines**;
  the doubled shapes 4–7 evaluate the sine at `phase << 1` while the
  phase mask keeps the original (modulated) phase.
- Waveforms are a **global per-instance setting** — they are *not*
  part of the 156-byte patch and survive voice loads (they are not in
  the DX7 data model at all).
- Python: `set_waveform(op, wf)`, `set_custom_wave(op, 256 samples in
  -1.0..1.0)` (converted to Q30 internally), `clear_custom_wave(op)`.

---

## Output stage and compressor

### Output stage (DX7 DAC emulation)

```cpp
dexed.setOutputStage(true);   // on by default
```

Emulates the DX7's floating point DAC: every voice sample is quantized
through the original 12-bit mantissa + scale exponent format (with two
deliberately kept leading zeros) *before* the voices are summed — like
the time-multiplexed hardware. Level preserving and stateless; only
the per-voice precision is limited. Pure integer implementation
(`src/output_stage.h`). **On by default** (together with the
compressor); disable with `setOutputStage(false)`.

`setNormalizer()` / `getNormalizer()` remain as deprecated aliases.

### Compressor

Available on **all platforms** (Teensy included), **enabled by default**
with the `DEXED_COMP_*` defaults from `src/compressor.h`
(pre-gain 10.5 dB, threshold -20 dBFS, ratio 8:1, attack 5 ms,
release 200 ms, makeup 0 dB — the pre-gain is anchored to the loudest
engine state so full scale is only just reached there and normal
playing passes uncompressed; override the macros by defining them
before the include):

| Method | Description |
|--------|-------------|
| `setCompressor(bool)` / `getCompressor()` | Enable/disable the compressor (default **on**). |
| `setCompressorPreGain_dB(v)` | Pre-gain before the level detection (the DX7 output is ~-30 dBFS; the default 18 dB lifts it into the detector range). A negative value disables the pre-gain (the getter then reports the -128 dB log2 floor). |
| `setCompressorMakeupGain_dB(v)` | Makeup gain after the gain stage (0 dB = none). |
| `setCompressorAttack_sec(v)` / `setCompressorRelease_sec(v)` | Attack/release times in seconds. |
| `setCompressorThresh_dBFS(v)` | Threshold in dBFS. |
| `setCompressionRatio(r)` | Compression ratio (attenuation only above the threshold). |

Implemented entirely in Q24 fixed point (per-sample fused loop, Q24
direct-form-1 biquad highpass, no CMSIS dependency) —
`src/compressor.h`.

---

## Engine types

Three interchangeable FM engines:

| Constant | Engine | License |
|----------|--------|---------|
| `MSFA` (0) | Music Synthesizer for Android (Google) | Apache 2.0 |
| `MKI` (1) | Yamaha FM synth engine (Dexed) | GPL v3 |
| `OPL` (2) | Yamaha OPL3 (PPPlay) | Apache 2.0 |

```cpp
dexed.setEngineType(MKI);
uint8_t engine = dexed.getEngineType();
```

The engine switch panics the voices and refreshes the controllers.
**Not part of the DX7** — the original has exactly one engine.

---

## Python-only API

The `Dexed` wrapper (`python/synth_dexed/__init__.py`) wraps the raw
`DexedSynth` binding; every engine method above is available in
`snake_case` via delegation. On top it adds:

### Audio rendering

| Method | Description |
|--------|-------------|
| `render(n_samples)` | Render *n_samples* as float32 numpy array (mono, -1.0..1.0). |
| `render_seconds(duration)` | Render for *duration* seconds. |
| `play_note(pitch, duration, velocity=100)` | Convenience: keydown, render, keyup. |
| `save_wav(audio, path)` | Write float32 audio as 16-bit mono WAV (uses soundfile when available, stdlib `wave` otherwise). |
| `render_and_save(duration, path)` | Render + save in one call. |

### Real-time streaming

| Method | Description |
|--------|-------------|
| `start_stream(block_size=512)` | Open a real-time output stream (sounddevice/PortAudio, mono). Raises with an install hint when PortAudio is missing. |
| `stop_stream()` | Stop the stream and panic. |

### Dump helpers

| Method | Description |
|--------|-------------|
| `get_voice_sysex()` → bytes | VCED dump of the current voice (163 bytes). |
| `get_voice_extra_sysex()` → bytes | SDEX voice extension v2 block (16 bytes): operator enable + the 6 TX81Z waveforms. |
| `get_function_state_sysex()` → bytes | SDEX function state dump (80 bytes): all group 3 parameters as (param, value) pairs — the answer to a function state dump request and itself receivable. |
| `get_bank_sysex(voices)` → bytes | Bank dump from an `(n, 156)` uint8 array (1..32 voices). |
| `has_bank_dump()` → bool | Was the last completed SysEx a bank dump? |
| `get_bank_dump()` → bytes | The 4096 packed bytes of a received bank dump; clears the flag. |
| `get_bank_voice(dump, index)` → bytes | One 128-byte packed voice (index 0..31) out of a bank dump — the full 4104-byte message (validated) or the bare payload. |

### Demo helpers (`Synth_Dexed_Demo.demo`)

The demo program is defined once (`tools/gen_demo_program.py`) and
generated into `python/Synth_Dexed_Demo/demo_program.py` (and
`examples/common/demo_program.h` for the C++ player), so the python
build renders exactly what the firmware sketches play.

| Helper | Description |
|--------|-------------|
| `render_demo(section=None, dexed=None, bank=None, log=print)` | Render the demo program (or one section) directly to a float32 array, every section normalized to PEAK_TARGET. |
| `play_demo(section=None, dexed=None, bank=None, log=print)` | Play the program via PyAudio narrated like the firmware: the section name is printed first, then the section is heard (hints timed to the playback, 1 s gaps). |
| `render_section(dexed, section, log=print, timeline=None)` | Render one section of the generated program; the adaptive polyphony stack included. With `timeline` the console lines are recorded as `(t_ms, text)` instead of printed (used by `play_demo`). |
| `get_bank(dexed, path=None)` | Read and validate a 32-voice bank through the MIDI dispatcher; returns 32 packed voices. |
| `unpack_voice(packed)` / `pack_voice_dump(packed)` | VMEM↔VCED conversion and 1-voice bulk dump construction. |
| `pack_bank_dump(packed_voices)` | Build a 4104-byte bank dump from up to 32 packed 128-byte voices. |
| `load_voice_sysex(dexed, packed)` | Load a voice through the MIDI dispatcher (the caller consumes the pending refresh with a short render). |
| `voice_name(packed)` | 10-character patch name of a packed voice. |

```bash
python -m Synth_Dexed_Demo.demo                     # plays via PyAudio
python -m Synth_Dexed_Demo.demo --section piano     # one section only
python -m Synth_Dexed_Demo.demo --wav out.wav       # render to a WAV
```

### Live MIDI player

```bash
pip install mido python-rtmidi
python -m Synth_Dexed_Demo.play_midi_from_keyboard [--bank patches/RitCh1.syx]
```

Opens a virtual ALSA port `Synth_Dexed` (`--port NAME` attaches to an
existing one) and maps note on/off, CC 1/5/64/65/120/123, pitch bend,
channel aftertouch, program change (bank voices) and forwards Yamaha
SysEx voice dumps into `process_midi()`.

---

## Constants

### C++ (`dexed.h`)

| Define / enum | Value | Meaning |
|---------------|-------|---------|
| `NUM_VOICE_PARAMETERS` | 156 | internal voice size (155 VCED + op enable) |
| `DEXED_MIDI_SYSEX_MAX` | 4104 (overridable) | SysEx receive buffer size; define before including `dexed.h` (e.g. 163 to trade bank dumps for RAM) |
| `DEXED_MIDI_SYSEX_VOICE_DUMP` | 163 | VCED message size (`getVoiceSysex` buffer) |
| `DEXED_MIDI_SYSEX_VOICE_EXTRA` | 11 | SDEX voice extension message size |
| `DEXED_MIDI_SYSEX_BANK_DUMP` | 4104 | bank dump message size (`getBankSysex` buffer) |
| `DEXED_MIDI_SYSEX_BANK_PAYLOAD` | 4096 | packed voice payload (`getBankDump` buffer) |
| `DEXED_SDEX_FORMAT` | 0x7d | private extension format ID |
| `DEXED_SDEX_MSG_VOICE_EXT_V1` / `_V2` / `DEXED_SDEX_MSG_CUSTOM_WAVE` / `DEXED_SDEX_MSG_FUNCTION_STATE` | 1/2/3/4 | SDEX message types |
| `DEXED_SDEX_VERSION` | 2 | the voice extension type this build emits |
| `DEXED_MIDI_SYSEX_FUNCTION_STATE` | 80 | SDEX function state dump size (`getFunctionStateSysex` buffer) |
| `SDEX_FUNC_*` enum | 0..35 | SDEX function parameter numbers (group 3; see [FORMATS.md](FORMATS.md#sdex-function-parameters)) |
| `CC_*` enum | 0..13 | CC dispatch table controls (`CC_MOD_WHEEL` .. `CC_ALL_NOTES_OFF`, incl. `CC_COMPRESSOR`/`CC_OUTPUT_STAGE` on CC 12/13) |
| `MSFA` / `MKI` / `OPL` | 0/1/2 | engine types |
| `MIDI_VELOCITY_SCALING_OFF/DX7/DX7II` | 0/1/2 | velocity scaling modes (`setVelocityScale`) |
| `DEXED_VOICE_OFFSET`, `DEXED_OP_*`, `DEXED_*` | — | voice data offsets/enums (155-byte VCED layout) |

### Python (`Synth_Dexed_Demo` package)

| Constant | Meaning |
|----------|---------|
| `ENGINE_MSFA` / `ENGINE_MKI` / `ENGINE_OPL` | engine types (0/1/2) |
| `VOICE_SIZE` | 156 |
| `CC_MOD_WHEEL` .. `CC_ALL_NOTES_OFF` | CC dispatch table controls (same values as the C++ enum) |
| `SDEX_FUNC_ENGINE_TYPE` .. `SDEX_FUNC_GAIN` | SDEX function parameter numbers of the "group 3" parameter changes and the function state dump (same values as the C++ enum) |

---

## Status and error codes

`getLastSysexStatus()` (Python: `get_last_sysex_status()`) returns the
result of the last completed SysEx:

| Code | Meaning |
|------|---------|
| 64..77 | function parameter changed |
| 100 | voice bulk dump loaded |
| 200 | bank bulk dump validated (`hasBankDump()` for the payload) |
| 300..455 | voice parameter 0..155 changed |
| 500 | dump request received — answer with `getVoiceSysex()` |
| 501 | function state dump request received — answer with `getFunctionStateSysex()` |
| 600 | SDEX voice extension received (operator enable, v2 also the waveforms) |
| 610 | SDEX custom wave table uploaded |
| 620 | SDEX function state applied |
| 700..735 | SDEX function parameter 0..35 changed (group 3) |
| -1 | SysEx end byte (0xf7) not detected |
| -2 | vendor is not Yamaha (0x43) |
| -3 | not a SysEx parameter change |
| -4 | unknown SysEx voice or function parameter |
| -5 | not a voice bulk upload (sub-status or format) |
| -6 | wrong voice bulk length (byte count != 155) |
| -7 | checksum error in a voice bulk dump |
| -8 | not a bank bulk upload (sub-status or format) |
| -9 | wrong bank bulk length (byte count != 4096) |
| -10 | checksum error in a bank bulk dump |
| -11 | unknown SysEx message |
| -12 | message longer than `DEXED_MIDI_SYSEX_MAX` (discarded, `processMidi` only) |
| -13 | DX7II-only format (ACED/AMEM/PMEM/performance) — not supported |
| -14 | dump request for an unsupported format (VCED and the SDEX function state are dumped) |
| -15 | unknown SDEX message (type, length or operator) |
| -16 | checksum error in an SDEX message |
| -17 | unknown SDEX function parameter (group 3 / function state dump) |

---

## Engine quirk

The engine applies pending voice refreshes
(`loadVoiceParameters`, `loadInitVoice`, `setVoiceDataElement`,
`refreshVoice`) **lazily inside the next `render()` call**, and that
application resets running voices to EG segment 2 — a note started
immediately after a voice load would lose its attack phase.

```python
d.load_voice(patch)
d.render(128)      # consume the pending refresh while no key is held
d.keydown(60, 100) # now the attack plays correctly
```

On hardware the audio pump consumes the refresh naturally in the gap
between the voice load and the next note; in host applications render
one short buffer between the load and the first `keydown()` (the demo
program leaves >= 150 ms between a voice load and the first note, see
`render_section()` in `python/Synth_Dexed_Demo/demo.py`).

---

*Dual license: GPL v3 (Dexed/MicroDexed engine, MKI) and Apache 2.0
(msfa and OPL engines). See `LICENSE-GPL3.txt` and
`LICENSE-APACHE2.txt`.*
