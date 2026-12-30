/*
   MicroDexed

   MicroDexed is a port of the Dexed sound engine
   (https://github.com/asb2m10/dexed) for the Teensy-3.5/3.6/4.x with audio shield.
   Dexed ist heavily based on https://github.com/google/music-synthesizer-for-android

   (c)2018-2021 H. Wirtz <wirtz@parasitstudio.de>

   This program is free software; you can redistribute it and/or modify
   it under the terms of the GNU General Public License as published by
   the Free Software Foundation; either version 3 of the License, or
   (at your option) any later version.

   This program is distributed in the hope that it will be useful,
   but WITHOUT ANY WARRANTY; without even the implied warranty of
   MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
   GNU General Public License for more details.

   You should have received a copy of the GNU General Public License
   along with this program; if not, write to the Free Software Foundation,
   Inc., 51 Franklin Street, Fifth Floor, Boston, MA 02110-1301  USA

*/

//#define DISABLE_DEXED_COMPRESSOR 1

#ifndef DEXED_H_INCLUDED
#define DEXED_H_INCLUDED

#include <stdint.h>
#include <cstdlib>
// CMSIS-DSP only exists on the Teensy target (and the host stub build);
// nothing from it is used anymore, so other platforms (ESP32, RP2040,
// RP2350) skip it
#if defined(TEENSYDUINO) || !defined(ARDUINO)
#include <arm_math.h>
#endif
#if defined(TEENSYDUINO)
#include <Audio.h>
#endif
#include "fm_op_kernel.h"
#include "synth.h"
#include "env.h"
#include "aligned_buf.h"
#include "pitchenv.h"
#include "controllers.h"
#include "dx7note.h"
#include "lfo.h"
#include "PluginFx.h"
#include "compressor.h"
#include "output_stage.h"
#include "EngineMsfa.h"
#include "EngineMkI.h"
#include "EngineOpl.h"

#define NUM_VOICE_PARAMETERS 156

// Control numbers of processMidi()'s dispatch table, indexed by
// CC_MOD_WHEEL .. CC_ALL_NOTES_OFF (see setCCMapping()). The map
// can be remapped at runtime; 0 = unmapped.
enum DexedCCControls {
  CC_MOD_WHEEL = 0,
  CC_BREATH,
  CC_FOOT,
  CC_PORTAMENTO_TIME,
  CC_SUSTAIN,
  CC_PORTAMENTO_MODE,
  CC_SOSTENUTO,
  CC_COMPRESSOR,
  CC_OUTPUT_STAGE,
  CC_FILTER_CUTOFF,
  CC_FILTER_RESONANCE,
  CC_ALL_SOUND_OFF,
  CC_RESET_ALL_CONTROLLERS,
  CC_ALL_NOTES_OFF,
  MIDI_CC_MAP_SIZE
};

// Complete DX7 1-voice bulk dump message (VCED): F0 43 0n 00 01 1B
// <155 unpacked voice bytes> <checksum> F7. Buffer size needed for
// getVoiceSysex().
#define DEXED_MIDI_SYSEX_VOICE_DUMP 163

// Synth_Dexed private extension blocks (Yamaha header, format
// DEXED_SDEX_FORMAT - a real DX7 ignores unknown formats silently).
// Every SDEX block starts with a 14 bit byte count followed by a
// message type byte; a receiver that does not know the type rejects
// the block (-15) without touching its state, so new messages can be
// added any time. See docs/FORMATS.md for the full family.
#define DEXED_SDEX_FORMAT 0x7d

// SDEX message types (the byte after the byte count)
#define DEXED_SDEX_MSG_VOICE_EXT_V1   1  // operator enable (the original block)
#define DEXED_SDEX_MSG_VOICE_EXT_V2   2  // + the 6 TX81Z operator waveforms
#define DEXED_SDEX_MSG_CUSTOM_WAVE    3  // upload of a 256 point custom table
#define DEXED_SDEX_MSG_FUNCTION_STATE 4  // all SDEX function parameters

// the voice extension type this build emits (v2 carries the waveforms)
#define DEXED_SDEX_VERSION DEXED_SDEX_MSG_VOICE_EXT_V2

// SDEX voice extension v2: F0 43 0n 7D 00 08 <type=2> <op_enable>
// <wf OP6> <wf OP5> <wf OP4> <wf OP3> <wf OP2> <wf OP1> <cs> F7 -
// carries the operator enable byte that does not fit into the 155
// byte VCED plus the TX81Z waveform of every operator (global state
// that survives voice loads, so it travels with the bundle).
// Buffer size for getVoiceExtraSysex().
#define DEXED_MIDI_SYSEX_VOICE_EXTRA 16

// SDEX function state dump: F0 43 0n 7D 00 4E <type=4> <count=38>
// <38 x (param, value)> <cs> F7. The answer to a function state dump
// request (format 0x7d, status 501) and itself a receivable message
// (status 620). Buffer size for getFunctionStateSysex().
#define DEXED_MIDI_SYSEX_FUNCTION_STATE 86

// Complete DX7 32-voice bank bulk dump (VBD/VMEM): F0 43 0n 09 20 00
// <32 x 128 packed voices> <checksum> F7. Buffer sizes for
// getBankSysex() (send) and getBankDump() (receive).
#define DEXED_MIDI_SYSEX_BANK_DUMP 4104
#define DEXED_MIDI_SYSEX_BANK_PAYLOAD 4096

// Maximum size of a SysEx message buffered by processMidi(): a DX7
// bank bulk dump is 4104 bytes, a single voice bulk dump 163 bytes.
// Define before including this header (e.g. 163) to trade bank dump
// support for RAM.
#ifndef DEXED_MIDI_SYSEX_MAX
#define DEXED_MIDI_SYSEX_MAX 4104
#endif

struct ProcessorVoice {
  uint8_t midi_note;
  uint8_t velocity;
  int16_t porta;
  bool keydown;
  bool sustained;
  bool sostenuted;
  bool held;
  bool live;
  uint32_t key_pressed_timer;
  // strictly increasing keydown counter: the voice stealing tiebreak
  // (older keydown loses its voice first)
  uint32_t keydown_seq;
  Dx7Note *dx7_note;
};

enum DexedVoiceOPParameters {
  DEXED_OP_EG_R1,           // 0
  DEXED_OP_EG_R2,           // 1
  DEXED_OP_EG_R3,           // 2
  DEXED_OP_EG_R4,           // 3
  DEXED_OP_EG_L1,           // 4
  DEXED_OP_EG_L2,           // 5
  DEXED_OP_EG_L3,           // 6
  DEXED_OP_EG_L4,           // 7
  DEXED_OP_LEV_SCL_BRK_PT,  // 8
  DEXED_OP_SCL_LEFT_DEPTH,  // 9
  DEXED_OP_SCL_RGHT_DEPTH,  // 10
  DEXED_OP_SCL_LEFT_CURVE,  // 11
  DEXED_OP_SCL_RGHT_CURVE,  // 12
  DEXED_OP_OSC_RATE_SCALE,  // 13
  DEXED_OP_AMP_MOD_SENS,    // 14
  DEXED_OP_KEY_VEL_SENS,    // 15
  DEXED_OP_OUTPUT_LEV,      // 16
  DEXED_OP_OSC_MODE,        // 17
  DEXED_OP_FREQ_COARSE,     // 18
  DEXED_OP_FREQ_FINE,       // 19
  DEXED_OP_OSC_DETUNE       // 20
};

#define DEXED_VOICE_OFFSET 126
enum DexedVoiceParameters {
  DEXED_PITCH_EG_R1,        // 0
  DEXED_PITCH_EG_R2,        // 1
  DEXED_PITCH_EG_R3,        // 2
  DEXED_PITCH_EG_R4,        // 3
  DEXED_PITCH_EG_L1,        // 4
  DEXED_PITCH_EG_L2,        // 5
  DEXED_PITCH_EG_L3,        // 6
  DEXED_PITCH_EG_L4,        // 7
  DEXED_ALGORITHM,          // 8
  DEXED_FEEDBACK,           // 9
  DEXED_OSC_KEY_SYNC,       // 10
  DEXED_LFO_SPEED,          // 11
  DEXED_LFO_DELAY,          // 12
  DEXED_LFO_PITCH_MOD_DEP,  // 13
  DEXED_LFO_AMP_MOD_DEP,    // 14
  DEXED_LFO_SYNC,           // 15
  DEXED_LFO_WAVE,           // 16
  DEXED_LFO_PITCH_MOD_SENS, // 17
  DEXED_TRANSPOSE,          // 18
  DEXED_NAME                // 19
};

enum ADSR {
  ATTACK,
  DECAY,
  SUSTAIN,
  RELEASE
};

enum OPERATORS {
  OP1,
  OP2,
  OP3,
  OP4,
  OP5,
  OP6
};

enum CONTROLLER_ASSIGN {
  NONE,
  PITCH,
  AMP,
  PITCH_AMP,
  EG,
  PITCH_EG,
  AMP_EG,
  PITCH_AMP_EG
};

enum PORTAMENTO_MODE {
  RETAIN,
  FOLLOW
};

enum ON_OFF {
  OFF,
  ON
};

enum VELOCITY_SCALES {
  MIDI_VELOCITY_SCALING_OFF,
  MIDI_VELOCITY_SCALING_DX7,
  MIDI_VELOCITY_SCALING_DX7II
};

// mono mode note priority: which held note keeps the voice (and which
// silent note receives it on a keyup handover)
enum DEXED_MONO_PRIORITY {
  MONO_PRIORITY_LOW = 0,   // lowest held note
  MONO_PRIORITY_HIGH = 1,  // highest held note (the historical behaviour)
  MONO_PRIORITY_LAST = 2   // most recently pressed note
};

enum ENGINES {
  MSFA,
  MKI,
  OPL
};

// GLOBALS

//==============================================================================

// SDEX function parameters: the "group 3" parameter changes
// (F0 43 1n gg pp vv F7) and the function state dump address the same
// table - see docs/FORMATS.md for ranges and scales.
enum DexedSdexFunctionParams {
  SDEX_FUNC_ENGINE_TYPE = 0,      // 0=MSFA, 1=MKI, 2=OPL
  SDEX_FUNC_OUTPUT_STAGE = 1,    // 0/1
  SDEX_FUNC_COMPRESSOR = 2,      // 0/1
  SDEX_FUNC_COMP_PRE_GAIN = 3,   // 0-84 -> 0..21 dB in 0.25 dB
  SDEX_FUNC_COMP_THRESHOLD = 4, // 0-60 -> 0..-60 dBFS
  SDEX_FUNC_COMP_RATIO = 5,     // 10-160 -> 1.0..16.0 (value x10)
  SDEX_FUNC_COMP_ATTACK = 6,    // 0-99 -> 1..100 ms
  SDEX_FUNC_COMP_RELEASE = 7,   // 0-127 -> 10..1280 ms in 10 ms
  SDEX_FUNC_COMP_MAKEUP = 8,    // 0-84 -> 0..21 dB in 0.25 dB
  SDEX_FUNC_WAVEFORM_OP = 10,   // + data op 0..5 (OP6..OP1): 0-7, 8=custom
  SDEX_FUNC_MONO = 16,          // 0/1
  SDEX_FUNC_UNISON_VOICES = 17, // 1-16 (clamped to max notes)
  SDEX_FUNC_UNISON_DETUNE = 18, // + slot 0..15: 0-126 -> -63..+63 cents
  SDEX_FUNC_VELOCITY_SCALE = 34,// 0/1/2 (off/DX7/DX7II)
  SDEX_FUNC_GAIN = 35,          // 0-127 -> 0.00..1.27
  SDEX_FUNC_PB_RANGE_UP = 36,   // 0-12 semitones (pitch bend up)
  SDEX_FUNC_PB_RANGE_DN = 37,   // 0-12 semitones (pitch bend down)
  SDEX_FUNC_MONO_PRIORITY = 38  // 0 low, 1 high, 2 last (DexedMonoPriority)
};

class Dexed
{
  public:
    Dexed(uint8_t maxnotes, uint32_t rate);
    ~Dexed();

    // Global methods
    void activate(void);
    void deactivate(void);
    bool getMonoMode(void);
    void setMonoMode(bool mode);
    void setMonoPriority(uint8_t priority);
    uint8_t getMonoPriority(void);
    void setUnison(uint8_t voices, const int8_t *detunes = nullptr);
    uint8_t getUnison(void);
    int8_t getUnisonDetune(uint8_t voice);
    void setUnisonDetune(uint8_t voice, int8_t cents);
    void setNoteRefreshMode(bool mode);
    uint8_t getMaxNotes(void);
    void doRefreshVoice(void);
    void setOPAll(uint8_t ops);
    bool decodeVoice(uint8_t* data, uint8_t* encoded_data);
    bool encodeVoice(uint8_t* encoded_data);
    bool getVoiceData(uint8_t* data_copy);
    void setVoiceDataElement(uint8_t address, uint8_t value);
    uint8_t getVoiceDataElement(uint8_t address);
    void loadInitVoice(void);
    void loadVoiceParameters(uint8_t* data);
    uint8_t getNumNotesPlaying(void);
    uint32_t getXRun(void);
    uint16_t getRenderTimeMax(void);
    void resetRenderTimeMax(void);
    void ControllersRefresh(void);
    void setVelocityScale(uint8_t offset, uint8_t max);
    void getVelocityScale(uint8_t* offset, uint8_t* max);
    void setVelocityScale(uint8_t setup);
    void setMaxNotes(uint8_t n);
    void setEngineType(uint8_t engine);
    uint8_t getEngineType(void);
    FmCore* getEngineAddress(void);
    void setOutputStage(bool on);
    bool getOutputStage(void);
    /// deprecated alias: the old "normalizer" name predates the
    /// discovery that this stage never touches the level
    inline void setNormalizer(bool on) { setOutputStage(on); }
    inline bool getNormalizer(void) { return getOutputStage(); }
    void setCompressor(bool comp);
    bool getCompressor(void);
    void setCompressorPreGain_dB(float pre_gain);
    void setCompressorMakeupGain_dB(float makeup_gain);
    void setCompressorAttack_sec(float attack_sec);
    void setCompressorRelease_sec(float release_sec);
    void setCompressorThresh_dBFS(float thresh_dBFS);
    void setCompressionRatio(float comp_ratio);
    float getCompressorPreGain_dB(void);
    float getCompressorMakeupGain_dB(void);
    float getCompressorAttack_sec(void);
    float getCompressorRelease_sec(void);
    float getCompressorThresh_dBFS(void);
    float getCompressionRatio(void);
    int16_t checkSystemExclusive(const uint8_t* sysex, const uint16_t len);

    // MIDI input: feed raw MIDI bytes (serial stream or usbMIDI/serial
    // buffer); Note On/Off, CC, pitch bend, aftertouch and Yamaha SysEx
    // are parsed and dispatched to the synth (see processMidi in dexed.cpp)
    uint16_t processMidi(const uint8_t* buffer, uint16_t len);
    void setMidiChannel(uint8_t channel);
    uint8_t getMidiChannel(void);
    int16_t getLastSysexStatus(void);

    // Build a complete DX7 1-voice bulk dump message (VCED, 163 bytes:
    // F0 43 0n 00 01 1B <155 unpacked voice bytes> <checksum> F7) of
    // the current voice into buffer. This is the answer to a dump
    // request (F0 43 2n 00 F7, getLastSysexStatus() == 500): send the
    // returned bytes back over MIDI. The device number n echoes the
    // last received dump request (0 if none). Returns the message
    // length (DEXED_MIDI_SYSEX_VOICE_DUMP) or -1 if the buffer is
    // smaller than that.
    int16_t getVoiceSysex(uint8_t* buffer, uint16_t size);

    // Apply/read one SDEX function parameter (value in the SysEx scale,
    // clamped to the documented range - see DexedSdexFunctionParams and
    // docs/FORMATS.md). Returns false for an unknown parameter (nothing
    // is touched). Used by the group 3 parameter changes and the
    // function state dump.
    bool setSdexFunctionParam(uint16_t param, uint8_t value);
    bool getSdexFunctionParam(uint16_t param, uint8_t* value);

    // Build the complete SDEX function state dump (message type 4,
    // 35 parameters as (param, value) pairs): the answer to a function
    // state dump request (F0 43 2n 7D F7, status 501) and itself a
    // receivable message (status 620). Same buffer and device echo
    // conventions as getVoiceSysex() (buffer size
    // DEXED_MIDI_SYSEX_FUNCTION_STATE).
    int16_t getFunctionStateSysex(uint8_t* buffer, uint16_t size);

    // Build the SDEX voice extension block (11 bytes, format 0x7d) of
    // the current voice: it carries the operator enable byte
    // (data[155], 6 bit) that is not part of the 155 byte VCED layout.
    // Send it right after getVoiceSysex() when the receiver is a
    // Synth_Dexed; a real DX7 ignores it. Same device echo and return
    // conventions as getVoiceSysex() (length DEXED_MIDI_SYSEX_VOICE_EXTRA).
    int16_t getVoiceExtraSysex(uint8_t* buffer, uint16_t size);

    // Build a complete DX7 32-voice bank bulk dump (VBD/VMEM, 4104
    // bytes) from count unpacked 156-byte voices (count 1..32, voices
    // beyond count are zero filled like an uninitialized bank). Buffer
    // size DEXED_MIDI_SYSEX_BANK_DUMP, return conventions as above.
    int16_t getBankSysex(const uint8_t* voices, uint16_t count,
                         uint8_t* buffer, uint16_t size);

    // Extract one 128-byte packed voice (VMEM format) from a DX7 bank
    // bulk dump. dump is either the complete 4104-byte message (then it
    // is header- and checksum-validated first) or the bare 4096-byte
    // payload (as returned by getBankDump(), no checksum available
    // there). index is 0..31. Returns 128 on success, -1 on invalid
    // arguments (size, index) or -2 when the full message fails the
    // header/checksum validation. No synth state is used or changed.
    static int16_t getBankVoice(const uint8_t* dump, uint16_t size,
                                uint8_t index, uint8_t* packed_voice);

    // A received bank bulk dump (status 200): hasBankDump() tells
    // whether the last completed SysEx was one, getBankDump() copies
    // the 4096 packed voice bytes out (e.g. to write them to SD or
    // EEPROM) and clears the flag. Returns the number of copied bytes
    // (DEXED_MIDI_SYSEX_BANK_PAYLOAD) or -1 (none pending / buffer too
    // small). The flag is also cleared when the next SysEx starts.
    bool hasBankDump(void);
    int16_t getBankDump(uint8_t* buffer, uint16_t size);

    // Sound methods
    void keyup(uint8_t pitch);
    void keydown(uint8_t pitch, uint8_t velo);
    void setSustain(bool sustain);
    bool getSustain(void);
    void setSostenuto(bool sostenuto);
    bool getSostenuto(void);
    void setHold(bool hold);
    bool getHold(void);
    void panic(void);
    void notesOff(void);
    void resetControllers(void);
    void resetFxState(void);
    void setMasterTune(int8_t mastertune);
    int8_t getMasterTune(void);
    void setPortamento(uint8_t portamento_mode, uint8_t portamento_glissando, uint8_t portamento_time);
    void setPortamentoMode(uint8_t portamento_mode);
    uint8_t getPortamentoMode(void);
    void setPortamentoGlissando(uint8_t portamento_glissando);
    uint8_t getPortamentoGlissando(void);
    void setPortamentoTime(uint8_t portamento_time);
    uint8_t getPortamentoTime(void);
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
    void setPitchbend(uint8_t value1, uint8_t value2);
    void setPitchbend(int16_t value);
    void setPitchbend(uint16_t value);
    int16_t getPitchbend(void);
    void setPitchbendRange(uint8_t range);
    // asymmetric pitch bend range: separate semitone range for both
    // bend directions (0-12 each)
    void setPitchbendRange(uint8_t range_up, uint8_t range_dn);
    uint8_t getPitchbendRange(void);
    uint8_t getPitchbendRangeUp(void);
    uint8_t getPitchbendRangeDn(void);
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
    void setWaveform(uint8_t op, uint8_t waveform);
    uint8_t getWaveform(uint8_t op);
    void setCustomWave(uint8_t op, const int32_t *samples);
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
    void setName(char name[11]);
    void getName(char buffer[11]);

    // MIDI control change numbers used by processMidi(): remap them to
    // free the standard numbers (e.g. for a DAW-style controller bank)
    // or to route the Q24 lowpass filter to CCs. The filter cutoff
    // follows the standard "sound controller" numbers (74/71); all
    // other defaults are the numbers the engine has always used.
    // 0 = unmapped (the control is ignored in processMidi).
    void setCCMapping(uint8_t control, uint8_t cc);
    uint8_t getCCMapping(uint8_t control);

    ProcessorVoice* voices;

  protected:
    uint8_t init_voice[NUM_VOICE_PARAMETERS] = {
      99, 99, 99, 99, 99, 99, 99, 00, 33, 00, 00, 00, 00, 00, 00, 00, 00, 00, 01, 00, 00, // OP6 eg_rate_1-4, level_1-4, kbd_lev_scl_brk_pt, kbd_lev_scl_lft_depth, kbd_lev_scl_rht_depth, kbd_lev_scl_lft_curve, kbd_lev_scl_rht_curve, kbd_rate_scaling, amp_mod_sensitivity, key_vel_sensitivity, operator_output_level, osc_mode, osc_freq_coarse, osc_freq_fine, osc_detune
      99, 99, 99, 99, 99, 99, 99, 00, 33, 00, 00, 00, 00, 00, 00, 00, 00, 00, 01, 00, 00, // OP5
      99, 99, 99, 99, 99, 99, 99, 00, 33, 00, 00, 00, 00, 00, 00, 00, 00, 00, 01, 00, 00, // OP4
      99, 99, 99, 99, 99, 99, 99, 00, 33, 00, 00, 00, 00, 00, 00, 00, 00, 00, 01, 00, 00, // OP4
      99, 99, 99, 99, 99, 99, 99, 00, 33, 00, 00, 00, 00, 00, 00, 00, 00, 00, 01, 00, 00, // OP4
      99, 99, 99, 99, 99, 99, 99, 00, 33, 00, 00, 00, 00, 00, 00, 00, 99, 00, 01, 00, 00, // OP4
      99, 99, 99, 99, 50, 50, 50, 50,                                                     // 4 * pitch EG rates, 4 * pitch EG level
      01, 00, 01,                                                                         // algorithm, feedback, osc sync
      35, 00, 00, 00, 01, 00,                                                             // lfo speed, lfo delay, lfo pitch_mod_depth, lfo_amp_mod_depth, lfo_sync, lfo_waveform
      03, 48,                                                                             // pitch_mod_sensitivity, transpose
      73, 78, 73, 84, 32, 86, 79, 73, 67, 69                                              // 10 * char for name ("INIT VOICE")
    };
    FRAC_NUM samplerate;
    uint8_t data[NUM_VOICE_PARAMETERS];
    int8_t masterTuneCents;        // last setMasterTune() value (cents, 0 = center)
    uint8_t max_notes;
    uint8_t used_notes;
    PluginFx fx;
    Controllers controllers;
    int32_t lastKeyDown;
    // strictly increasing keydown counter for the voice stealing tiebreak
    uint32_t next_keydown_seq;
    uint32_t xrun;
    uint16_t render_time_max;
    int16_t currentNote;
    bool sustain;
    bool sostenuto;
    bool hold;
    bool monoMode;
    uint8_t mono_priority;
    uint8_t unison_voices;
    int8_t unison_detune[16];
    uint8_t op_waveform_[6];      // TX81Z operator waveforms 0..7, 8 = custom
    int32_t op_custom_wave_[6][256]; // custom tables, one period in Q30
    bool op_custom_used_[6];
    bool noteRefreshMode;
    bool refreshVoice;
    uint8_t engineType;
    VoiceStatus voiceStatus;
    Lfo lfo;
    EngineMsfa* engineMsfa;
    EngineMkI* engineMkI;
    EngineOpl* engineOpl;
    // MIDI input parser state (processMidi), survives between calls so
    // the caller can feed arbitrary byte chunks
    uint8_t midi_channel;          // 0 = omni (all channels), 1..16 = channel
    uint8_t cc_map[MIDI_CC_MAP_SIZE]; // control -> CC number, 0 = unmapped
    uint8_t sysex_dump_device;     // device number of the last dump request
    uint8_t midi_running_status;   // running status, 0 = none
    uint8_t midi_data[2];          // data bytes of the current message
    uint8_t midi_data_len;         // data bytes collected so far
    uint8_t midi_data_expected;    // data bytes needed for the status
    uint8_t midi_sysex[DEXED_MIDI_SYSEX_MAX];
    uint16_t midi_sysex_len;
    bool midi_sysex_active;
    bool midi_sysex_overflow;
    bool midi_bank_dump;           // last completed SysEx was a bank dump
    int16_t midi_sysex_status;     // result of the last completed SysEx
    bool processMidiByte(uint8_t byte);
    void processMidiMessage(uint8_t status, uint8_t data1, uint8_t data2);
    void processMidiControlChange(uint8_t cc, uint8_t value);
    void processMidiSysexEnd(void);
    void getSamples(int16_t* buffer, uint16_t n_samples);
    void unisonKeydown(uint8_t pitch, uint8_t velo, int32_t srcnote, int32_t porta);
    // the held voice that owns the mono mode sound (mono priority), -1 if no key is down
    int16_t findMonoPriorityVoice(void) const;
    bool use_compressor;
    bool use_output_stage;
    OutputStage output_stage;
    uint8_t velocity_offset;
    uint8_t velocity_max;
    float velocity_diff;
    Compressor* compressor;
};

#endif
