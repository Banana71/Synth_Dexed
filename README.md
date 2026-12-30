# Synth_Dexed

Synth_Dexed is a port of the Dexed sound engine
(https://github.com/asb2m10/dexed) as library for the Teensy-3.5/3.6/4.x with
an audio shield. Dexed is heavily based on
https://github.com/google/music-synthesizer-for-android .
Synth_Dexed is SYSEX compatible with a famous 6-OP FM synth and is used in MicroDexed (https://codeberg.org/dcoredump/MicroDexed).

The central MIDI dispatcher `processMidi()` (feed raw MIDI bytes) understands
Note On/Off, Control Change, Channel Aftertouch, Pitch Bend and the original
DX7 SysEx formats: 1-voice bulk dump (VCED, 163 bytes, loaded immediately),
32-voice bank dump (4104 bytes, checksum-validated), parameter change
(F0 43 1n gg pp vv F7, voice parameters 0-155 and function parameters 64-77)
and the dump requests (F0 43 2n 00/7D F7, answered with `getVoiceSysex()` /
`getFunctionStateSysex()`, see `getLastSysexStatus()`). DX7II-only formats
(ACED/AMEM/PMEM) are rejected. The private SDEX extension (format 0x7d)
carries the rest: the operator enable + TX81Z waveforms per voice, the
upload of custom waveform tables and the "group 3" function parameters
(engine type, output stage, compressor, waveforms, mono, unison, velocity
scale, gain) — see [docs/FORMATS.md](docs/FORMATS.md#sdex).

## License
MicroDexed is licensed on the GPL v3. The msfa component (acronym for music synthesizer for android, see https://github.com/google/music-synthesizer-for-android) stays on the Apache 2.0 license to able to collaborate between projects.

## Credits & thanks

* Dexed engine by Pascal Gauthier (asb2m10)
* DX Synth engine (as part of Dexed): Raph Levien and the msfa team
* PPPlay : Great OPL3 implementation, with documented code :D
* Thierry Pottier: for extreme testing, discussing about different options, images and many good suggestions for UI handling
* Lars Pelz: Testing and documentation
* Mark (@positionhigh) for testing and working on MicroDexedTouch (MDT, see https://codeberg.org/positionhigh/MicroDexed-touch)

## Usage

- Teensy 3.5/3.6/4.x with an audio shield (SGTL5000)
- MiniDexed (Raspberry Pi bare metal based on Circle)
- MicroDexed-Touch
- Comming soon (?): ESP32, DAISY DSP

### Arduino IDE

Install [Teensyduino](https://www.pjrc.com/teensy/teensyduino.html), add this
library and open an example under `examples/`.

### PlatformIO

The repository root is a [PlatformIO](https://platformio.org/) project that
builds the `SimplePlay` example directly from the library sources:

    pio run                        # build the default env (teensy41)
    pio run -e teensy36            # build for another board (35/36/40/41)
    pio run -e teensy41 -t upload   # build and flash
    pio device monitor             # serial monitor

To build another example, set
`src_dir = examples/Teensy/Banks` in `platformio.ini`.

## The demo program (Synth_Dexed_Demo)

`Synth_Dexed_Demo` is a guided tour through the engine: 13 sections, each
demonstrating one feature, narrated over the debug console - the name of a
section is printed first, then the section is heard (1 s of silence in
between; the whole program takes about 3.5 minutes and repeats after a
reset):

| # | Section | Shows |
|---|---------|-------|
| 1 | init | the plain single-operator INIT VOICE |
| 2 | piano | the DX7 "FM PIANO" patch: arpeggios and chords |
| 3 | engines | the same phrase on MSFA, MKI and OPL |
| 4 | filter | cutoff sweep (integer Q24 fixed point PluginFx) |
| 5 | compressor | the Q24 compressor, same chords off and on |
| 6 | output_stage | the DX7 voice DAC quantization (the same phrase twice: with and without) |
| 7 | velocity | dense chord walls at velocity 127, output stage and compressor A/B'd |
| 8 | portamento | glide off / continuous / glissando (quantized) |
| 9 | controllers | pitch bend, sustain, transpose, modwheel, aftertouch |
| 10 | polyphony | stacking voices until max notes or CPU > 100% |
| 11 | waveforms | the eight TX81Z shapes plus an uploaded square table |
| 12 | mono | legato vs. poly attacks, keyup fallback, mono glide |
| 13 | unison | 1 / 2 / 4 / 8 detuned voices per note |

The program itself is defined once in `tools/gen_demo_program.py` and
generated into `examples/common/demo_program.h` (C++ player:
`examples/common/SynthDexedDemo.h`) and `python/Synth_Dexed_Demo/demo_program.py`
(python renderer: `python/Synth_Dexed_Demo/demo.py`), so every platform plays
and prints the identical program. After changing the program run
`python3 tools/gen_demo_program.py` and commit the generated files.

### Teensy 3.5/3.6/4.0/4.1 (audio shield, SGTL5000)

    cd examples/Teensy/Synth_Dexed_Demo
    pio run -e teensy41 -t upload   # or teensy35 / teensy36 / teensy40
    pio device monitor              # 115200 baud - the section narration

### ESP32 (GY-PCM5102A I2S DAC)

    cd examples/ESP32/Synth_Dexed_Demo
    pio run -t upload               # wiring: see the README next to the sketch
    pio device monitor              # 115200 baud

The ESP32 demo builds the engine with 6 voices (the LX6 @ 240 MHz renders
that in real time with the full signal chain, leaving the IDLE task —
and with it the task watchdog — enough room); the audio task runs on
core 0 at priority 2 and yields the CPU to IDLE0 in every block via the
blocking I2S write.

### Raspberry Pi Pico / Pico 2 (GY-PCM5102A I2S DAC)

    cd examples/Pico/Synth_Dexed_Demo
    pio run -e rpipico2 -t upload   # or -e rpipico for the RP2040; hold
                                    # BOOTSEL while plugging in
    pio device monitor              # 115200 baud

### Daisy Seed (onboard codec)

    cd examples/Daisy/Synth_Dexed_Demo
    pio run -t upload               # hold BOOT, tap RESET first (DFU flash,
                                    # see the README next to the sketch)
    pio device monitor              # 115200 baud

No wiring at all: audio comes out of the Seed's headphone jack (or the
`AUDIO OUT L/R` pins) via the onboard codec, the narration goes over
USB. The Seed's codec/SAI clocks have no 44.1 kHz — this is the one
platform where the engine runs at 48 kHz (all lookup tables are
constructed for that rate, so pitch and envelope times stay correct).
The STM32H750's internal flash is only 128 KB (~94% used by the demo).

### Python (plays via PyAudio, or renders a WAV)

    cd python
    pip install -e .[dev]
    python -m Synth_Dexed_Demo.demo                     # plays via PyAudio
    python -m Synth_Dexed_Demo.demo --section piano     # one section only
    python -m Synth_Dexed_Demo.demo --wav out.wav       # render to a WAV
                                                        # instead of playing

The bank voices come from `patches/RitCh1.syx`. On the firmware side they are
embedded (`examples/common/demo_voice_bank.h`); the python demo reads the
file and loads every voice through the central MIDI dispatcher.

## The hardware test suite (Synth_Dexed_Test)

`examples/common/SynthDexedTest.h` mirrors the Python test suite
(`python/tests/`) as a self-checking firmware run: no wiring needed, the
suite drives the engine API directly, renders its own audio and prints a
PASS/FAIL list over the serial console (reset the board to run it again).

    cd examples/{Teensy,ESP32,Pico,Daisy}/Synth_Dexed_Test
    pio run -t upload              # Teensy: -e teensy41; Pico: -e rpipico2;
                                    # Daisy: hold BOOT, tap RESET first
    pio device monitor             # 115200 baud — the PASS/FAIL list

The Teensy 3.5/3.6 are too tight on RAM for the offline render buffers
(~60 KB); the suite targets the Teensy 4.x, ESP32, Pico 1/2 and the
Daisy Seed. The engine under test always runs at 44100 Hz (like the
Python suite its expectations are calibrated on), independent of the
board's codec rate.

## Python bindings

A pybind11-based Python package lives in `python/`. It runs the same
engine natively on Linux/x86_64 with WAV export and optional real-time
playback:

    cd python
    pip install -e .[dev]
    python -m Synth_Dexed_Demo.demo            # plays the demo program

See `python/Synth_Dexed_Demo/demo.py` for a tour of the API and
[docs/API.md](docs/API.md) for the full API reference (C++ and
Python). [docs/FORMATS.md](docs/FORMATS.md) explains the data formats
(VCED, VMEM/VBD, SDEX, `.syx` files).

## MIDI control changes

`processMidi()` routes incoming control changes through a remappable
dispatch table. Defaults (the numbers the engine has always used, plus
the MIDI standard "sound controller" numbers for the filter):

| CC | Control (`CC_*` enum) | Function |
|----|-----------------------|----------|
| 1 | `CC_MOD_WHEEL` | mod wheel |
| 2 | `CC_BREATH` | breath controller |
| 4 | `CC_FOOT` | foot controller |
| 5 | `CC_PORTAMENTO_TIME` | portamento time (0 = off) |
| 12 | `CC_COMPRESSOR` | Q24 compressor (>= 64 = on) |
| 13 | `CC_OUTPUT_STAGE` | DX7 voice DAC quantization (>= 64 = on) |
| 64 | `CC_SUSTAIN` | sustain pedal (>= 64 = on) |
| 65 | `CC_PORTAMENTO_MODE` | portamento on/off |
| 66 | `CC_SOSTENUTO` | sostenuto pedal |
| 74 | `CC_FILTER_CUTOFF` | lowpass cutoff (0 = closed .. 127 = open) |
| 71 | `CC_FILTER_RESONANCE` | lowpass resonance |
| 120 | `CC_ALL_SOUND_OFF` | all sound off (panic) |
| 121 | `CC_RESET_ALL_CONTROLLERS` | reset all controllers |
| 123 | `CC_ALL_NOTES_OFF` | all notes off |

The table is remappable at runtime, e.g. in Arduino:

    dexed.setCCMapping(CC_SUSTAIN, 21);   // sustain now on CC 21
    dexed.getCCMapping(CC_SUSTAIN);       // -> 21

`cc = 0` unmaps a control; a CC number already used by another control
is taken away from it, so every CC routes to at most one control. In
Python the same API exists as `set_cc_mapping()` / `get_cc_mapping()`
(with the `CC_*` constants exported from the `synth_dexed` package).

## Beyond the original DX7

Synth_Dexed is DX7 SysEx compatible, but adds a few features the
original hardware does not have (the SysEx work itself was
*conformance*: a dump request, e.g. from a librarian, is answered with
the VCED of the current voice, exactly like the original):

- **Remappable CC table** (`setCCMapping()` / `getCCMapping()` with the
  `CC_*` enum): on the DX7 the controller numbers are hard wired.
- **Filter cutoff and resonance via CC 74 / 71**: the DX7 has no
  filter at all; here the integer Q24 lowpass (`PluginFx`) can be
  swept from a controller.
- **SDEX extension blocks** (private format 0x7d): versioned, so
  Synth_Dexed-specific data (currently the operator enable byte) can
  ride along VCED dumps — a real DX7 ignores them, and future
  parameters just bump the version.
- **Bank dumps both ways**: validated bank payloads are exposed to the
  sketch (`getBankDump()`, e.g. for SD/EEPROM storage) and banks can
  be generated from voices (`getBankSysex()`).
- **Three switchable FM engines** (MSFA / MKI / OPL) instead of one.
- **TX81Z operator waveforms** (the eight OPZ shapes plus user
  uploaded custom tables): the DX7 operator is sine only.
- **Q24 compressor** (all platforms, off by default) and the usual
  host-side extras: polyphony settings, unison stack, Python bindings
  with WAV rendering and a test suite.

## API

    AudioSynthDexed(uint8_t max_notes, uint16_t sample_rate);

    // Global methods
    void activate(void);
    void deactivate(void);
    void setMonoMode(bool mode);
    bool getMonoMode(void);
    void setUnison(uint8_t voices, int8_t* detunes = nullptr);
    uint8_t getUnison(void);
    int8_t getUnisonDetune(uint8_t voice);
    void setUnisonDetune(uint8_t voice, int8_t cents);
    void setRefreshMode(bool mode);
    bool getRefreshMode(void);
    void setMaxNotes(uint8_t n);
    uint8_t getMaxNotes(void);
    void doRefreshVoice(void);
    bool decodeVoice(uint8_t* data, uint8_t* encoded_data);
    bool encodeVoice(uint8_t* encoded_data);
    bool getVoiceData(uint8_t* data_copy);
    void setVoiceDataElement(uint8_t address, uint8_t value);
    uint8_t getVoiceDataElement(uint8_t address);
    void loadInitVoice(void);
    void loadVoiceParameters(uint8_t* data);
    int16_t getVoiceSysex(uint8_t* buffer, uint16_t size);  // 163-byte VCED dump of the current voice
    int16_t getVoiceExtraSysex(uint8_t* buffer, uint16_t size);  // 11-byte SDEX block (op enable)
    int16_t getBankSysex(const uint8_t* voices, uint16_t count, uint8_t* buffer, uint16_t size);  // 4104-byte bank dump
    bool hasBankDump(void);
    int16_t getBankDump(uint8_t* buffer, uint16_t size);  // 4096 packed bytes of a received bank
    static int16_t getBankVoice(const uint8_t* dump, uint16_t size, uint8_t index, uint8_t* packed_voice);  // one 128-byte voice out of a bank dump
    void setCCMapping(uint8_t control, uint8_t cc);  // remap processMidi() CCs (CC_* enum, 0 = unmapped)
    uint8_t getCCMapping(uint8_t control);
    uint8_t getNumNotesPlaying(void);
    uint32_t getXRun(void);
    uint16_t getRenderTimeMax(void);
    void resetRenderTimeMax(void);
    void ControllersRefresh(void);
    void setCompressor(bool comp);
    bool getCompressor(void);
    void setCompressorPreGain_dB(float32_t pre_gain);
    void setCompressorAttack_sec(float32_t attack_sec);
    void setCompressorRelease_sec(float32_t release_sec);
    void setCompressorThresh_dBFS(float32_t thresh_dBFS);
    void setCompressionRatio(float32_t comp_ratio);
    float32_t getCompressorPreGain_dB(void);
    float32_t getCompressorAttack_sec(void);
    float32_t getCompressorRelease_sec(void);
    float32_t getCompressorThresh_dBFS(void);
    float32_t getCompressionRatio(void);

    // Sound methods
    void keyup(int16_t pitch);
    void keydown(int16_t pitch, uint8_t velo);
    void setSustain(bool sustain);
    bool getSustain(void);
    void setSostenuto(bool sostenuto);
    bool getSostenuto(void);
    void panic(void);
    void notesOff(void);
    void resetControllers(void);
    void setMasterTune(int8_t mastertune);
    int8_t getMasterTune(void);
    void setPortamentoMode(uint8_t portamento_mode, uint8_t portamento_glissando, uint8_t portamento_time);
    void setPBController(uint8_t pb_range, uint8_t pb_step);
    void setMWController(uint8_t mw_range, uint8_t mw_assign, uint8_t mw_mode);
    void setFCController(uint8_t fc_range, uint8_t fc_assign, uint8_t fc_mode);
    void setBCController(uint8_t bc_range, uint8_t bc_assign, uint8_t bc_mode);
    void setATController(uint8_t at_range, uint8_t at_assign, uint8_t at_mode);
    void setModWheel(uint8_t value);
    uint8_t getModWheel(void);
    void setBreathController(uint8_t value);
    uint8_t getBreathController(void);
    void setFootController(uint8_t value);
    uint8_t getFootController(void);
    void setAftertouch(uint8_t value);
    uint8_t getAftertouch(void);
    void setPitchbend(int16_t value);
    int16_t getPitchbend(void);
    void setPitchbendRange(uint8_t range);
    uint8_t getPitchbendRange(void);
    void setPitchbendStep(uint8_t step);
    uint8_t getPitchbendStep(void);
    void setModWheelRange(uint8_t range);
    uint8_t getModWheelRange(void);
    void setModWheelTarget(uint8_t target);
    uint8_t getModWheelTarget(void);
    void setFootControllerRange(uint8_t range);
    uint8_t getFootControllerRange(void);
    void setFootControllerTarget(uint8_t target);
    uint8_t getFootControllerTarget(void);
    void setBreathControllerRange(uint8_t range);
    uint8_t getBreathControllerRange(void);
    void setBreathControllerTarget(uint8_t target);
    uint8_t getBreathControllerTarget(void);
    void setAftertouchRange(uint8_t range);
    uint8_t getAftertouchRange(void);
    void setAftertouchTarget(uint8_t target);
    uint8_t getAftertouchTarget(void);
    void setFilterCutoff(float cutoff);
    float getFilterCutoff(void);
    void setFilterResonance(float resonance);
    float getFilterResonance(void);
    void setGain(float gain);
    float getGain(void);

    // Voice configuration methods
    void setOPAll(uint8_t ops);
    void setOP(uint8_t op, bool state);
    bool getOP(uint8_t op);
    void setOPRateAll(uint8_t rate);
    void setOPLevelAll(uint8_t level);
    void setOPRateAllCarrier(uint8_t step, uint8_t rate);
    void setOPLevelAllCarrier(uint8_t step, uint8_t level);
    void setOPRateAllModulator(uint8_t step, uint8_t rate);
    void setOPLevelAllModulator(uint8_t step, uint8_t level);
    void setOPRate(uint8_t op, uint8_t step, uint8_t rate);
    uint8_t getOPRate(uint8_t op, uint8_t step);
    void setOPLevel(uint8_t op, uint8_t step, uint8_t level);
    uint8_t getOPLevel(uint8_t op, uint8_t step);
    void setOPKeyboardLevelScalingBreakPoint(uint8_t op, uint8_t level);
    uint8_t getOPKeyboardLevelScalingBreakPoint(uint8_t op);
    void setOPKeyboardLevelScalingDepthLeft(uint8_t op, uint8_t depth);
    uint8_t getOPKeyboardLevelScalingDepthLeft(uint8_t op);
    void setOPKeyboardLevelScalingDepthRight(uint8_t op, uint8_t depth);
    uint8_t getOPKeyboardLevelScalingDepthRight(uint8_t op);
    void setOPKeyboardLevelScalingCurveLeft(uint8_t op, uint8_t curve);
    uint8_t getOPKeyboardLevelScalingCurveLeft(uint8_t op);
    void setOPKeyboardLevelScalingCurveRight(uint8_t op, uint8_t curve);
    uint8_t getOPKeyboardLevelScalingCurveRight(uint8_t op);
    void setOPKeyboardRateScale(uint8_t op, uint8_t scale);
    uint8_t getOPKeyboardRateScale(uint8_t op);
    void setOPAmpModulationSensity(uint8_t op, uint8_t sensitivity);
    uint8_t getOPAmpModulationSensity(uint8_t op);
    void setOPKeyboardVelocitySensity(uint8_t op, uint8_t sensitivity);
    uint8_t getOPKeyboardVelocitySensity(uint8_t op);
    void setOPOutputLevel(uint8_t op, uint8_t level);
    uint8_t getOPOutputLevel(uint8_t op);
    void setOPMode(uint8_t op, uint8_t mode);
    uint8_t getOPMode(uint8_t op);
    void setOPFrequencyCoarse(uint8_t op, uint8_t frq_coarse);
    uint8_t getOPFrequencyCoarse(uint8_t op);
    void setOPFrequencyFine(uint8_t op, uint8_t frq_fine);
    uint8_t getOPFrequencyFine(uint8_t op);
    void setOPDetune(uint8_t op, uint8_t detune);
    uint8_t getOPDetune(uint8_t op);
    void setPitchRate(uint8_t step, uint8_t rate);
    uint8_t getPitchRate(uint8_t step);
    void setPitchLevel(uint8_t step, uint8_t level);
    uint8_t getPitchLevel(uint8_t step);
    void setAlgorithm(uint8_t algorithm);
    uint8_t getAlgorithm(void);
    void setFeedback(uint8_t feedback);
    uint8_t getFeedback(void);
    void setOscillatorSync(bool sync);
    bool getOscillatorSync(void);

    // TX81Z operator waveforms (global setting, survives voice loads)
    void setWaveform(uint8_t op, uint8_t waveform);  // 0..7, 8 = custom
    uint8_t getWaveform(uint8_t op);
    void setCustomWave(uint8_t op, const int32_t* samples);  // 256 Q30
    void clearCustomWave(uint8_t op);
    void setLFOSpeed(uint8_t speed);
    uint8_t getLFOSpeed(void);
    void setLFODelay(uint8_t delay);
    uint8_t getLFODelay(void);
    void setLFOPitchModulationDepth(uint8_t depth);
    uint8_t getLFOPitchModulationDepth(void);
    void setLFOAmpModulationDepth(uint8_t delay);
    uint8_t getLFOAmpModulationDepth(void);
    void setLFOSync(bool sync);
    bool getLFOSync(void);
    void setLFOWaveform(uint8_t waveform);
    uint8_t getLFOWaveform(void);
    void setLFOPitchModulationSensitivity(uint8_t sensitivity);
    uint8_t getLFOPitchModulationSensitivity(void);
    void setTranspose(uint8_t transpose);
    uint8_t getTranspose(void);
    void setName(char* name);
    void getName(char* buffer);
