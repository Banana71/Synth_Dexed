/*

  PicoDemo.ino — Synth_Dexed on a Raspberry Pi Pico / Pico 2:
  I2S audio out + MIDI in.

  This mirrors the Python demo (python/synth_dexed/demo.py): the same
  sections run in the same order (init voice, FM piano, the three
  engines on a bank voice, filter sweep, compressor A/B, DX7 output
  stage A/B, full velocity walls, portamento, controllers, TX81Z
  waveforms, mono mode, unison stack - voices loaded through the
  SysEx dispatcher from the embedded RitCh1 bank like demo.py does).
  After the program the synth serves live MIDI on the DIN input;
  voice dumps received over SysEx are loaded by the engine itself
  and a captured 32 voice bank dump extends the program change
  mapping (like python/synth_dexed/midi_player.py).

  Structure: the whole program is one event list (time in ms +
  callback) processed in loop() on core 0 - the same scheme as
  render_program() in demo.py, just in real time. loop1() pumps the
  audio on core 1 (renders 128 sample chunks with Dexed::getSamples()
  and writes them to the PIO based I2S; the blocking write is the
  flow control). MIDI is served between the events.

  Works on the RP2040 (Pico) and RP2350 (Pico 2) - select the board
  in platformio.ini. Wiring / pin map: see README.md next to this
  sketch.

  Requires the arduino-pico core by Earle Philhower (PlatformIO:
  platform raspberrypi fork with board_build.core = earlephilhower),
  which provides the PIO based I2S class used here (I2S.h).

  GPL v3 (like the Dexed engine this example drives).
*/

#include <Arduino.h>
#include <I2S.h>
#include <functional>

#include <dexed.h>

// ---------------------------------------------------------------------
// Pin mapping (all free to change - I2S runs through PIO, so any GPIO
// works; README.md shows the wiring)
// ---------------------------------------------------------------------

// I2S out (GY-PCM5102A module)
#define I2S_BCLK_PIN 8   // BCK   - bit clock
#define I2S_LRCK_PIN 9   // LCK   - word select / frame clock
#define I2S_DOUT_PIN 7   // DIN   - audio data

// MIDI in (through a 6N138 optocoupler, 31250 baud on UART0)
#define MIDI_RX_PIN 1    // Serial1 RX - optocoupler output, active low pulses
#define MIDI_BAUD 31250

// onboard LED blinks on received MIDI bytes (GPIO 25 on Pico + Pico 2)
#define LED_PIN 25  // PIN_LED of both boards (LED_BUILTIN is not defined
                    // by the rpipico2 variant)

#define SAMPLE_RATE 44100
#define RENDER_CHUNK 128  // samples per audio chunk (~2.9 ms)
#define MAX_NOTES 16

// ---------------------------------------------------------------------
// The engine: Dexed is used directly (no Teensy audio library here).
// getSamples() is protected, so the sketch exposes it through a small
// subclass - the same trick the Python binding uses.
// ---------------------------------------------------------------------

class DexedPico : public Dexed {
 public:
  DexedPico(uint8_t maxnotes, uint32_t rate) : Dexed(maxnotes, rate) {}
  using Dexed::getSamples;  // the audio pump renders here
};

static DexedPico dexed(MAX_NOTES, SAMPLE_RATE);

// The engine already starts with the DX7 output stage (voice DAC
// quantization) and the Q24 compressor enabled. Engine choice:
// 0 = MSFA, 1 = MKI, 2 = OPL.
#define ENGINE_TYPE 0  // MSFA, like the Python demo

// ---------------------------------------------------------------------
// FM PIANO voice, 156 bytes - identical to python/synth_dexed/demo.py
// ---------------------------------------------------------------------

static uint8_t FM_PIANO[156] = {
    95, 29, 20, 50, 99, 95, 0, 0, 41, 0, 19, 0, 0, 3, 0, 6, 79, 0, 1, 0, 14,   // OP6
    95, 20, 20, 50, 99, 95, 0, 0, 0, 0, 0, 0, 0, 3, 0, 0, 99, 0, 1, 0, 0,     // OP5
    95, 29, 20, 50, 99, 95, 0, 0, 0, 0, 0, 0, 0, 3, 0, 6, 89, 0, 1, 0, 7,     // OP4
    95, 20, 20, 50, 99, 95, 0, 0, 0, 0, 0, 0, 0, 3, 0, 2, 99, 0, 1, 0, 7,     // OP3
    95, 50, 35, 78, 99, 75, 0, 0, 0, 0, 0, 0, 0, 3, 0, 7, 58, 0, 14, 0, 7,    // OP2
    96, 25, 25, 67, 99, 75, 0, 0, 0, 0, 0, 0, 0, 3, 0, 2, 99, 0, 1, 0, 10,    // OP1
    94, 67, 95, 60, 50, 50, 50, 50,  // pitch EG rates + levels
    4, 6, 0,                         // algorithm, feedback, osc sync
    34, 33, 0, 0, 0, 4,              // LFO speed, delay, depths, sync, wave
    3, 24,                           // pitch mod sensitivity, transpose
    70, 77, 45, 80, 73, 65, 78, 79, 0, 0,  // name ("FM-PIANO")
    0x3F,                            // operator enable mask
};

// ---------------------------------------------------------------------
// The patch bank: the 10 voices the Python demo uses, embedded from
// patches/RitCh1.syx (generated with tools/embed_voices.py). They are
// loaded through the central SysEx dispatcher exactly like demo.py's
// load_voice_sysex() does.
// ---------------------------------------------------------------------

#include "bank_voices.h"

// unpack a 128 byte VMEM bank voice into the 155 byte VCED layout
// (mirror of the engine's decodeVoice(), see demo.py unpack_voice())
static void unpackVoice(const uint8_t *packed, uint8_t *voice /* 155 */) {
  memset(voice, 0, 155);
  for (int op = 0; op < 6; op++) {
    const uint8_t *p = packed + op * 17;
    uint8_t *v = voice + op * 21;
    memcpy(v, p, 11);                       // EG rates/levels, scaling
    v[11] = p[11] & 0x03;                   // left curve
    v[12] = (p[11] & 0x0c) >> 2;            // right curve
    v[13] = p[12] & 0x07;                   // rate scaling
    v[20] = (p[12] & 0x78) >> 3;            // detune
    v[14] = p[13] & 0x03;                   // amp mod sensitivity
    v[15] = (p[13] & 0x1c) >> 2;            // key velocity sensitivity
    v[16] = p[14];                          // output level
    v[17] = p[15] & 0x01;                   // osc mode
    v[18] = (p[15] & 0x3e) >> 1;            // freq coarse
    v[19] = p[16];                          // freq fine
  }
  memcpy(voice + 126, packed + 102, 8);     // pitch EG rates/levels
  voice[134] = packed[110] & 0x1f;          // algorithm
  voice[135] = packed[111] & 0x07;          // feedback
  voice[136] = (packed[111] & 0x08) >> 3;   // oscillator key sync
  memcpy(voice + 137, packed + 112, 4);     // LFO speed/delay/depths
  voice[141] = packed[116] & 0x01;          // LFO sync
  voice[142] = (packed[116] & 0x0e) >> 1;   // LFO waveform
  voice[143] = (packed[116] & 0x70) >> 4;   // LFO pitch mod sens
  voice[144] = packed[117];                 // transpose
  memcpy(voice + 145, packed + 118, 10);    // voice name
  // byte 155 (operator enable) is not part of the VCED block
}

// load one bank voice by feeding a 1-voice bulk dump (VCED) through
// the central dispatcher - demo.py load_voice_sysex()
static void loadBankVoiceSysEx(const uint8_t *packed) {
  static uint8_t dump[163];
  unpackVoice(packed, dump + 6);
  dump[0] = 0xf0;
  dump[1] = 0x43;
  dump[2] = 0x00;
  dump[3] = 0x00;
  dump[4] = 0x01;
  dump[5] = 0x1b;
  int sum = 0;
  for (int i = 0; i < 155; i++)
    sum -= dump[6 + i];
  dump[161] = (uint8_t)(sum & 0x7f);
  dump[162] = 0xf7;
  dexed.processMidi(dump, 163);
  // a pending voice refresh is consumed by the next audio chunk
}

// ---------------------------------------------------------------------
// Demo program: one event list for the whole program, processed in
// loop() (the render_program() scheme of demo.py, in real time)
// ---------------------------------------------------------------------

struct DemoEvent {
  uint32_t t_ms;
  std::function<void()> fn;
};

// the full program needs ~660 events; addEvent() reports an overflow
// on the console instead of silently dropping
static DemoEvent events[768];
static size_t eventCount = 0;
static size_t eventIdx = 0;
static uint32_t programStart = 0;
static bool programDone = false;

static void ev_keydown(uint8_t pitch, uint8_t vel) {
  dexed.keydown(pitch, vel);
}

static void ev_keyup(uint8_t pitch) {
  dexed.keyup(pitch);
}

static void ev_set_unison1(void) { dexed.setUnison(1); }
static void ev_set_unison2(void) { dexed.setUnison(2); }
static void ev_set_unison4(void) { dexed.setUnison(4); }
static void ev_set_unison8(void) { dexed.setUnison(8); }
static void ev_set_unison8wide(void) {
  const int8_t d[8] = {-25, -18, -11, -4, 4, 11, 18, 25};
  dexed.setUnison(8, d);
}
static void ev_mono_on(void) { dexed.setMonoMode(true); }
static void ev_mono_off(void) { dexed.setMonoMode(false); }
static void ev_porta_off(void) { dexed.setPortamento(0, 0, 0); }
static void ev_porta_glide(void) { dexed.setPortamento(1, 0, 90); }
static void ev_porta_gliss(void) { dexed.setPortamento(1, 1, 90); }
static void ev_porta_glide70(void) { dexed.setPortamento(1, 0, 70); }
static void ev_sustain_on(void) { dexed.setSustain(true); }
static void ev_sustain_off(void) { dexed.setSustain(false); }
static void ev_transpose_up(void) { dexed.setTranspose(36); }   // +12
static void ev_transpose_back(void) { dexed.setTranspose(24); } // neutral
static void ev_comp_on(void) { dexed.setCompressor(true); }
static void ev_comp_off(void) { dexed.setCompressor(false); }
static void ev_os_on(void) { dexed.setOutputStage(true); }
static void ev_os_off(void) { dexed.setOutputStage(false); }
static void ev_gain075(void) { dexed.setGain(0.75f); }
static void ev_gain100(void) { dexed.setGain(1.0f); }
static void ev_pb_range(void) { dexed.setPitchbendRange(2); }
static void ev_mw_amp(void) { dexed.setMWController(99, 2, 0); }
static void ev_mw_pitch(void) { dexed.setMWController(99, 1, 0); }
static void ev_at_amp(void) { dexed.setATController(99, 2, 0); }

// engine switches (each section of the "engines" group uses one)
static void ev_engine_msfa(void) { dexed.setEngineType(0); }
static void ev_engine_mki(void) { dexed.setEngineType(1); }
static void ev_engine_opl(void) { dexed.setEngineType(2); }

// bank voice loaders (bank_voices.h)
static void ev_voice_rhodes(void) { loadBankVoiceSysEx(ritch1_0); }
static void ev_voice_leadharp(void) { loadBankVoiceSysEx(ritch1_6); }
static void ev_voice_strings(void) { loadBankVoiceSysEx(ritch1_29); }
static void ev_voice_pad(void) { loadBankVoiceSysEx(ritch1_27); }
static void ev_voice_fatsynth(void) { loadBankVoiceSysEx(ritch1_10); }
static void ev_voice_juno(void) { loadBankVoiceSysEx(ritch1_15); }
static void ev_voice_synclavier(void) { loadBankVoiceSysEx(ritch1_7); }
static void ev_voice_mooger(void) { loadBankVoiceSysEx(ritch1_17); }
static void ev_voice_minimoog(void) { loadBankVoiceSysEx(ritch1_20); }
static void ev_voice_jupiter(void) { loadBankVoiceSysEx(ritch1_12); }

// FM piano voice (the "piano"/"controllers" sections)
static void ev_voice_fmpiano(void) {
  dexed.loadVoiceParameters(FM_PIANO);
  // pending refresh consumed by the next audio chunk
}

static void ev_load_init_voice(void) {
  dexed.loadInitVoice();
  // pending refresh consumed by the next audio chunk
}

// amp mod sensitivity of op1/op6 for the mod wheel tremolo section
static void ev_enable_amp_mod(void) {
  dexed.setVoiceDataElement(119, 3);  // op1 amp mod sensitivity
  dexed.setVoiceDataElement(14, 3);   // op6 amp mod sensitivity
  dexed.doRefreshVoice();
  // pending refresh consumed by the next audio chunk
}

static void addEvent(uint32_t t_ms, std::function<void()> fn) {
  if (eventCount >= sizeof(events) / sizeof(events[0])) {
    Serial.println("program overflow: event list too small!");
    return;
  }
  events[eventCount].t_ms = t_ms;
  events[eventCount].fn = fn;
  eventCount++;
}

// ---------------------------------------------------------------------
// The program: demo.py's sections in SECTION_ORDER. Times are in ms.
// ---------------------------------------------------------------------

static const uint32_t SECTION_GAP = 1200;  // silence between sections

// a melody as on(t, pitch, dur) helper over the event list
static uint32_t progT;  // cursor while building

static void on(uint32_t t, uint8_t pitch, uint32_t dur, uint8_t vel = 100) {
  addEvent(t, [pitch, vel]() { ev_keydown(pitch, vel); });
  addEvent(t + dur, [pitch]() { ev_keyup(pitch); });
}

// ---------------------------------------------------------------------
// custom square table for the waveform section (256 points, Q30):
// the python demo uploads [1.0]*128 + [-1.0]*128
// ---------------------------------------------------------------------

#define Q30V(v) v
static const int32_t kSquareQ30[256] = {
    Q30V(1073741824), Q30V(1073741824), Q30V(1073741824), Q30V(1073741824),
    Q30V(1073741824), Q30V(1073741824), Q30V(1073741824), Q30V(1073741824),
    Q30V(1073741824), Q30V(1073741824), Q30V(1073741824), Q30V(1073741824),
    Q30V(1073741824), Q30V(1073741824), Q30V(1073741824), Q30V(1073741824),
    Q30V(1073741824), Q30V(1073741824), Q30V(1073741824), Q30V(1073741824),
    Q30V(1073741824), Q30V(1073741824), Q30V(1073741824), Q30V(1073741824),
    Q30V(1073741824), Q30V(1073741824), Q30V(1073741824), Q30V(1073741824),
    Q30V(1073741824), Q30V(1073741824), Q30V(1073741824), Q30V(1073741824),
    Q30V(1073741824), Q30V(1073741824), Q30V(1073741824), Q30V(1073741824),
    Q30V(1073741824), Q30V(1073741824), Q30V(1073741824), Q30V(1073741824),
    Q30V(1073741824), Q30V(1073741824), Q30V(1073741824), Q30V(1073741824),
    Q30V(1073741824), Q30V(1073741824), Q30V(1073741824), Q30V(1073741824),
    Q30V(1073741824), Q30V(1073741824), Q30V(1073741824), Q30V(1073741824),
    Q30V(1073741824), Q30V(1073741824), Q30V(1073741824), Q30V(1073741824),
    Q30V(1073741824), Q30V(1073741824), Q30V(1073741824), Q30V(1073741824),
    Q30V(1073741824), Q30V(1073741824), Q30V(1073741824), Q30V(1073741824),
    Q30V(1073741824), Q30V(1073741824), Q30V(1073741824), Q30V(1073741824),
    Q30V(1073741824), Q30V(1073741824), Q30V(1073741824), Q30V(1073741824),
    Q30V(1073741824), Q30V(1073741824), Q30V(1073741824), Q30V(1073741824),
    Q30V(1073741824), Q30V(1073741824), Q30V(1073741824), Q30V(1073741824),
    Q30V(1073741824), Q30V(1073741824), Q30V(1073741824), Q30V(1073741824),
    Q30V(1073741824), Q30V(1073741824), Q30V(1073741824), Q30V(1073741824),
    Q30V(1073741824), Q30V(1073741824), Q30V(1073741824), Q30V(1073741824),
    Q30V(1073741824), Q30V(1073741824), Q30V(1073741824), Q30V(1073741824),
    Q30V(1073741824), Q30V(1073741824), Q30V(1073741824), Q30V(1073741824),
    Q30V(1073741824), Q30V(1073741824), Q30V(1073741824), Q30V(1073741824),
    Q30V(1073741824), Q30V(1073741824), Q30V(1073741824), Q30V(1073741824),
    Q30V(1073741824), Q30V(1073741824), Q30V(1073741824), Q30V(1073741824),
    Q30V(1073741824), Q30V(1073741824), Q30V(1073741824), Q30V(1073741824),
    Q30V(1073741824), Q30V(1073741824), Q30V(1073741824), Q30V(1073741824),
    Q30V(1073741824), Q30V(1073741824), Q30V(1073741824), Q30V(1073741824),
    Q30V(1073741824), Q30V(1073741824), Q30V(1073741824), Q30V(1073741824),
    Q30V(-1073741824), Q30V(-1073741824), Q30V(-1073741824), Q30V(-1073741824),
    Q30V(-1073741824), Q30V(-1073741824), Q30V(-1073741824), Q30V(-1073741824),
    Q30V(-1073741824), Q30V(-1073741824), Q30V(-1073741824), Q30V(-1073741824),
    Q30V(-1073741824), Q30V(-1073741824), Q30V(-1073741824), Q30V(-1073741824),
    Q30V(-1073741824), Q30V(-1073741824), Q30V(-1073741824), Q30V(-1073741824),
    Q30V(-1073741824), Q30V(-1073741824), Q30V(-1073741824), Q30V(-1073741824),
    Q30V(-1073741824), Q30V(-1073741824), Q30V(-1073741824), Q30V(-1073741824),
    Q30V(-1073741824), Q30V(-1073741824), Q30V(-1073741824), Q30V(-1073741824),
    Q30V(-1073741824), Q30V(-1073741824), Q30V(-1073741824), Q30V(-1073741824),
    Q30V(-1073741824), Q30V(-1073741824), Q30V(-1073741824), Q30V(-1073741824),
    Q30V(-1073741824), Q30V(-1073741824), Q30V(-1073741824), Q30V(-1073741824),
    Q30V(-1073741824), Q30V(-1073741824), Q30V(-1073741824), Q30V(-1073741824),
    Q30V(-1073741824), Q30V(-1073741824), Q30V(-1073741824), Q30V(-1073741824),
    Q30V(-1073741824), Q30V(-1073741824), Q30V(-1073741824), Q30V(-1073741824),
    Q30V(-1073741824), Q30V(-1073741824), Q30V(-1073741824), Q30V(-1073741824),
    Q30V(-1073741824), Q30V(-1073741824), Q30V(-1073741824), Q30V(-1073741824),
    Q30V(-1073741824), Q30V(-1073741824), Q30V(-1073741824), Q30V(-1073741824),
    Q30V(-1073741824), Q30V(-1073741824), Q30V(-1073741824), Q30V(-1073741824),
    Q30V(-1073741824), Q30V(-1073741824), Q30V(-1073741824), Q30V(-1073741824),
    Q30V(-1073741824), Q30V(-1073741824), Q30V(-1073741824), Q30V(-1073741824),
    Q30V(-1073741824), Q30V(-1073741824), Q30V(-1073741824), Q30V(-1073741824),
    Q30V(-1073741824), Q30V(-1073741824), Q30V(-1073741824), Q30V(-1073741824),
    Q30V(-1073741824), Q30V(-1073741824), Q30V(-1073741824), Q30V(-1073741824),
    Q30V(-1073741824), Q30V(-1073741824), Q30V(-1073741824), Q30V(-1073741824),
    Q30V(-1073741824), Q30V(-1073741824), Q30V(-1073741824), Q30V(-1073741824),
    Q30V(-1073741824), Q30V(-1073741824), Q30V(-1073741824), Q30V(-1073741824),
    Q30V(-1073741824), Q30V(-1073741824), Q30V(-1073741824), Q30V(-1073741824),
    Q30V(-1073741824), Q30V(-1073741824), Q30V(-1073741824), Q30V(-1073741824),
    Q30V(-1073741824), Q30V(-1073741824), Q30V(-1073741824), Q30V(-1073741824),
    Q30V(-1073741824), Q30V(-1073741824), Q30V(-1073741824), Q30V(-1073741824),
    Q30V(-1073741824), Q30V(-1073741824), Q30V(-1073741824), Q30V(-1073741824),
    Q30V(-1073741824), Q30V(-1073741824), Q30V(-1073741824), Q30V(-1073741824),
};
#undef Q30V

static void buildProgram(void) {
  eventCount = 0;
  eventIdx = 0;

  // === 1) init voice: single operator sine motif (sec_init) ===
  addEvent(0, ev_engine_msfa);
  addEvent(0, ev_gain100);
  addEvent(0, ev_comp_off);
  addEvent(0, ev_load_init_voice);
  progT = 300;
  {
    const uint8_t motif[] = {60, 64, 67, 72, 76, 72, 67, 64};
    const uint32_t step = 420;
    for (uint8_t i = 0; i < 8; i++)
      on(progT + i * step, motif[i], step * 0.9);
    progT += 8 * step + 2000;
  }

  // === 2) FM piano: melody + closing chord (sec_piano) ===
  addEvent(progT, ev_voice_fmpiano);
  progT += SECTION_GAP + 300;
  {
    static const uint32_t melodyT[] = {0, 400, 800, 1200, 1600, 2400, 3200, 4000};
    static const uint8_t melodyP[] = {60, 64, 67, 72, 76, 74, 71, 67};
    for (uint8_t i = 0; i < 8; i++)
      on(progT + melodyT[i], melodyP[i], 1200);
    const uint8_t chord[] = {48, 55, 60, 64};
    for (uint8_t i = 0; i < 4; i++)
      on(progT + 5600, chord[i], 2400);
    progT += 10000;
  }

  // === 3) engines: the same phrase on MSFA / MKI / OPL (sec_engine) ===
  // FM-Rhodes, overlapping notes
  static const uint8_t phrase[] = {60, 64, 67, 72, 67, 64};
  const uint32_t step = 350;
  for (uint8_t e = 0; e < 3; e++) {
    addEvent(progT, e == 0 ? ev_engine_msfa : (e == 1 ? ev_engine_mki : ev_engine_opl));
    addEvent(progT + 100, ev_voice_rhodes);
    progT += SECTION_GAP + 300;
    for (uint8_t i = 0; i < 6; i++)
      on(progT + i * step, phrase[i], step * 1.8);
    progT += 6 * step + 2000;
  }

  // === 4) filter sweep (sec_filter): Leadharp, cutoff open->dark->open ===
  addEvent(progT, ev_engine_msfa);
  addEvent(progT + 100, ev_voice_leadharp);
  progT += SECTION_GAP + 300;
  {
    const uint8_t arp[] = {48, 55, 60, 63, 67, 63, 60, 55};
    const uint32_t astep = 210;
    for (uint8_t i = 0; i < 36; i++)
      on(progT + i * astep, arp[i % 8], astep * 0.9);
    // cutoff ramp: implemented as steps (the engine interpolates only
    // per event - 24 steps sound like a sweep on this parameter)
    for (uint8_t i = 0; i <= 12; i++) {
      const float v = 1.0f + (0.05f - 1.0f) * (0.5f - 0.5f * cosf(PI * i / 12));
      addEvent(progT + i * 158, [v]() { dexed.setFilterCutoff(v); });
    }
    for (uint8_t i = 0; i <= 12; i++) {
      const float v = 0.05f + (1.0f - 0.05f) * (0.5f - 0.5f * cosf(PI * i / 12));
      addEvent(progT + 3800 + i * 300, [v]() { dexed.setFilterCutoff(v); });
    }
    addEvent(progT + 7500, []() {
      dexed.setFilterCutoff(1.0f);
      dexed.setFilterResonance(0.0f);
    });
    addEvent(progT + 100, []() { dexed.setFilterResonance(0.65f); });
    progT += 8200;
  }

  // === 5) compressor A/B (sec_compressor): STRINGS M2 chords off->on ===
  addEvent(progT, ev_voice_strings);
  progT += SECTION_GAP + 300;
  {
    const uint8_t chord[] = {53, 57, 60, 65};
    for (uint8_t hit = 0; hit < 10; hit++) {
      const uint32_t t = progT + hit * 620;
      for (uint8_t i = 0; i < 4; i++)
        on(t, chord[i], 280);
    }
    addEvent(progT + 3100, ev_comp_on);
    progT += 7000;
  }
  addEvent(progT, ev_comp_off);
  progT += 100;

  // === 6) DX7 output stage A/B (sec_output_stage): St Pad 4c, quiet ===
  addEvent(progT, ev_os_off);
  addEvent(progT + 100, ev_voice_pad);
  progT += SECTION_GAP + 300;
  {
    const uint8_t phrase[] = {60, 64, 67, 72, 67};
    const uint32_t step = 420, dur = 380, item = 5 * step + 1200;
    uint32_t t = progT + 200;
    for (uint8_t pass = 0; pass < 4; pass++) {
      addEvent(t + 350, pass % 2 == 0 ? ev_os_off : ev_os_on);
      for (uint8_t i = 0; i < 5; i++)
        on(t + 700 + i * step, phrase[i], dur, 50);
      t += item;
    }
    progT = t + 1000;
  }

  // === 7) velocity 127 walls (sec_velocity): FATSYNTH A, os off/on/16 ===
  addEvent(progT, ev_comp_off);
  addEvent(progT, ev_os_off);
  addEvent(progT, ev_porta_off);
  addEvent(progT, ev_gain075);
  addEvent(progT + 100, ev_voice_fatsynth);
  progT += SECTION_GAP + 600;
  {
    const uint8_t low[] = {36, 43, 48, 55, 60, 64, 67, 72};
    const uint8_t high[] = {60, 64, 67, 72, 76, 79, 84, 88};
    uint32_t t = progT + 200;
    for (uint8_t pass = 0; pass < 2; pass++) {
      addEvent(t - 300, pass == 0 ? ev_os_off : ev_os_on);
      for (uint8_t i = 0; i < 8; i++)
        on(t, low[i], 1600, 127);
      for (uint8_t i = 0; i < 8; i++)
        on(t + 1800 + i * 120, high[i], 1000, 127);
      t += 5200;
    }
    addEvent(t - 300, ev_os_on);
    const uint8_t chord16[] = {36, 40, 44, 48, 52, 56, 60, 64,
                               68, 72, 76, 80, 84, 88, 92, 96};
    for (uint8_t i = 0; i < 16; i++)
      on(t + i * 20, chord16[i], 2200, 127);
    t += 3200;
    addEvent(t, ev_gain100);
    progT = t + 800;
  }

  // === 8) portamento (sec_portamento): Mini-Moog, off / glide / gliss ===
  addEvent(progT, ev_comp_off);
  addEvent(progT, ev_os_off);
  addEvent(progT, ev_porta_off);
  addEvent(progT + 100, ev_voice_minimoog);
  progT += SECTION_GAP + 300;
  {
    const uint8_t phraseP[] = {48, 55, 60, 67};
    const uint32_t step = 1300;
    const uint8_t modes[3][3] = {{0, 0, 0}, {1, 0, 90}, {1, 1, 90}};
    static void (*const portaEv[3])() = {ev_porta_off, ev_porta_glide, ev_porta_gliss};
    for (uint8_t pass = 0; pass < 3; pass++) {
      addEvent(progT, portaEv[pass]);
      progT += 600;
      for (uint8_t i = 0; i < 4; i++)
        on(progT + i * step, phraseP[i], step * 0.85, 90);
      progT += 4 * step + 1000;
    }
  }

  // === 9) controllers (sec_controllers): JUPITER 8, bend/pedal/transpose/
  //        mod wheel tremolo+vibrato/aftertouch ===
  addEvent(progT, ev_comp_off);
  addEvent(progT, ev_os_off);
  addEvent(progT, ev_porta_off);
  addEvent(progT + 100, ev_voice_jupiter);
  addEvent(progT + 150, ev_pb_range);
  progT += SECTION_GAP + 300;
  {
    // 1) held note with a pitch bend ramp down/up (bend value in
    //    14 bit steps, +/-2 semitones with range 2)
    on(progT, 60, 4200);
    for (uint8_t i = 0; i <= 8; i++) {
      const int32_t v = -(int32_t)(8192.0f * (0.5f - 0.5f * cosf(PI * i / 8)));
      addEvent(progT + 600 + i * 175, [v]() { dexed.setPitchbend((int16_t)v); });
    }
    for (uint8_t i = 0; i <= 8; i++) {
      const int32_t v = -8192 + (int32_t)(16383.0f * (0.5f - 0.5f * cosf(PI * i / 8)));
      addEvent(progT + 2000 + i * 175, [v]() { dexed.setPitchbend((int16_t)v); });
    }
    for (uint8_t i = 0; i <= 4; i++) {
      const int32_t v = 8191 - (int32_t)(8191.0f * (0.5f - 0.5f * cosf(PI * i / 4)));
      addEvent(progT + 3400 + i * 200, [v]() { dexed.setPitchbend((int16_t)v); });
    }
    progT += 5000;

    // 2) sustain pedal
    addEvent(progT, ev_sustain_on);
    on(progT + 200, 64, 800);
    on(progT + 2400, 67, 800);
    addEvent(progT + 3400, ev_sustain_off);
    progT += 4400;

    // 3) transpose +12, motif, back
    addEvent(progT, ev_transpose_up);
    {
      const uint8_t motif[] = {60, 64, 67, 72};
      for (uint8_t i = 0; i < 4; i++)
        on(progT + 200 + i * 400, motif[i], 360);
    }
    addEvent(progT + 2200, ev_transpose_back);
    progT += 3000;

    // 4) mod wheel amp tremolo (growing strikes), then pitch vibrato,
    //    then aftertouch amp - fresh piano strikes each step
    addEvent(progT, ev_voice_fmpiano);
    addEvent(progT + 200, ev_mw_amp);
    addEvent(progT + 250, ev_enable_amp_mod);
    static const uint32_t strikes[] = {0, 1200, 2400, 3600};
    for (uint8_t i = 0; i < 4; i++) {
      const uint8_t depth = (uint8_t)(i * 127 / 3);
      addEvent(progT + 400 + strikes[i],
               [depth]() { dexed.setModWheel(depth); dexed.ControllersRefresh(); });
      on(progT + 400 + strikes[i] + 400, 60, 900, 100);
    }
    addEvent(progT + 5800, ev_mw_pitch);
    for (uint8_t i = 0; i < 4; i++) {
      const uint8_t depth = (uint8_t)(i * 127 / 3);
      addEvent(progT + 5800 + strikes[i],
               [depth]() { dexed.setModWheel(depth); dexed.ControllersRefresh(); });
      on(progT + 5800 + strikes[i] + 400, 60, 900, 100);
    }
    addEvent(progT + 11000, ev_at_amp);
    for (uint8_t i = 0; i < 4; i++) {
      const uint8_t depth = (uint8_t)(i * 127 / 3);
      addEvent(progT + 11000 + strikes[i],
               [depth]() { dexed.setAftertouch(depth); dexed.ControllersRefresh(); });
      on(progT + 11000 + strikes[i] + 400, 60, 900, 100);
    }
    addEvent(progT + 16000, []() { dexed.setModWheel(0); dexed.ControllersRefresh(); });
    progT += 16400;
  }

  // === 10) TX81Z waveforms (sec_waveforms): Synclavier, one tone per
  //         shape + custom square ===
  addEvent(progT, ev_comp_off);
  addEvent(progT, ev_os_off);
  addEvent(progT, ev_porta_off);
  addEvent(progT, ev_set_unison1);
  addEvent(progT + 100, ev_voice_synclavier);
  progT += SECTION_GAP + 300;
  {
    const uint32_t dur = 1300, gap = 1000;
    static void (*const waveSet[9])() = {
        []() { for (uint8_t op = 0; op < 6; op++) dexed.setWaveform(op, 0); },
        []() { for (uint8_t op = 0; op < 6; op++) dexed.setWaveform(op, 1); },
        []() { for (uint8_t op = 0; op < 6; op++) dexed.setWaveform(op, 2); },
        []() { for (uint8_t op = 0; op < 6; op++) dexed.setWaveform(op, 3); },
        []() { for (uint8_t op = 0; op < 6; op++) dexed.setWaveform(op, 4); },
        []() { for (uint8_t op = 0; op < 6; op++) dexed.setWaveform(op, 5); },
        []() { for (uint8_t op = 0; op < 6; op++) dexed.setWaveform(op, 6); },
        []() { for (uint8_t op = 0; op < 6; op++) dexed.setWaveform(op, 7); },
        []() { for (uint8_t op = 0; op < 6; op++) dexed.setCustomWave(op, kSquareQ30); },
    };
    for (uint8_t wf = 0; wf < 9; wf++) {
      addEvent(progT, waveSet[wf]);
      progT += 400;
      on(progT, 60, dur, 80);
      on(progT + 500, 64, dur - 500, 80);
      progT += dur + gap;
    }
    addEvent(progT, waveSet[0]);  // back to plain sines
    progT += 500;
  }

  // === 11) mono mode (sec_mono): Mooger Low, poly/legato/detached/
  //         fallback/glide ===
  addEvent(progT, ev_comp_off);
  addEvent(progT, ev_os_off);
  addEvent(progT, ev_porta_off);
  addEvent(progT + 100, ev_voice_mooger);
  progT += SECTION_GAP + 300;
  {
    // 1) polyphonic baseline
    on(progT, 60, 1000);
    on(progT + 700, 64, 1000);
    on(progT + 1600, 67, 1000);
    progT += 3200;
    // 2) monophonic legato
    addEvent(progT, ev_mono_on);
    on(progT + 400, 60, 1000);
    on(progT + 1100, 64, 1000);
    on(progT + 2000, 67, 1000);
    progT += 3600;
    // 3) detached mono notes
    on(progT, 60, 800);
    on(progT + 1100, 64, 800);
    on(progT + 2200, 67, 800);
    progT += 3400;
    // 4) keyup fallback to the highest held note
    on(progT, 60, 2200);
    on(progT + 700, 64, 1200);
    progT += 2800;
    // 5) mono lead with portamento
    addEvent(progT, ev_porta_glide70);
    on(progT + 400, 48, 1200);
    on(progT + 1200, 55, 1200);
    on(progT + 2000, 60, 1200);
    progT += 3200;
    addEvent(progT, ev_mono_off);
    addEvent(progT, ev_porta_off);
  }

  // === 12) unison stack (sec_unison): JUNO 106, 1/2/4/8/wide ===
  addEvent(progT, ev_comp_off);
  addEvent(progT, ev_os_off);
  addEvent(progT, ev_porta_off);
  addEvent(progT + 100, ev_voice_juno);
  progT += SECTION_GAP + 300;
  {
    static void (*const uniEv[5])() = {ev_set_unison1, ev_set_unison2,
                                       ev_set_unison4, ev_set_unison8,
                                       ev_set_unison8wide};
    for (uint8_t pass = 0; pass < 5; pass++) {
      addEvent(progT, uniEv[pass]);
      progT += 400;
      on(progT, 60, 1000, 110);
      on(progT + 1200, 67, 1000, 110);
      progT += 3200;
    }
    addEvent(progT, ev_set_unison1);
    progT += 1000;
  }
}




// ---------------------------------------------------------------------
// Audio pump: renders into the I2S stream (interleaved stereo, the
// mono engine sample goes to L+R). Runs on core 1 via loop1(); the
// blocking write paces it at exactly the sample rate.
// ---------------------------------------------------------------------

static I2S i2s(OUTPUT);

static volatile bool audioRunning = false;

static void pumpAudio(void) {
  int16_t mono[RENDER_CHUNK];

  dexed.getSamples(mono, RENDER_CHUNK);

  for (int i = 0; i < RENDER_CHUNK; i++) {
    // write16(l, r) packs the stereo frame and blocks until the DMA
    // ring has room - this busy wait IS the sample rate pacing
    i2s.write16(mono[i], mono[i]);
  }
}

void setup1() {
  // core 1: pure audio pump, started after setup() has finished
  while (!audioRunning) {
    delay(1);
  }
  for (;;)
    pumpAudio();
}

static void initI2S(void) {
  // GY-PCM5102A on the pins below, Philips I2S, 16 bit stereo;
  // the PIO I2S has no MCLK - the module's SCK stays tied to GND
  i2s.setBCLK(I2S_BCLK_PIN);
  i2s.setDATA(I2S_DOUT_PIN);
  i2s.setBitsPerSample(16);

  if (!i2s.begin(SAMPLE_RATE)) {
    Serial.println("i2s begin FAILED - no audio");
    return;
  }
  Serial.println("      i2s running");
  audioRunning = true;
}

// ---------------------------------------------------------------------
// MIDI in (live playing after the program)
// ---------------------------------------------------------------------

// A received 32 voice bank dump, kept for the program change loader
// (engine memory has no bank storage - like the Python midi_player).
static uint8_t bankDump[DEXED_MIDI_SYSEX_BANK_DUMP];
static bool bankLoaded = false;

static void loadBankVoiceFromDump(uint8_t program) {
  if (!bankLoaded)
    return;

  static uint8_t packed[128];    // packed bank voice (Dexed bank format)
  static uint8_t unpacked[156];  // expanded voice parameters

  int16_t n = Dexed::getBankVoice(bankDump, sizeof(bankDump), program, packed);
  if (n == 128 && dexed.decodeVoice(unpacked, packed)) {
    dexed.loadVoiceParameters(unpacked);
    // the pending voice refresh is consumed by the next audio chunk
    // (the audio pump renders continuously, so no extra render() is
    // needed here - but a note played within the same millisecond
    // would lose its attack, exactly like on the original)
  }
}

// The engine parses (and ignores) program changes itself, so this small
// scanner watches the same byte stream for 0xCn to select a bank voice.
// It understands running status and skips SysEx/system messages.
static uint8_t scanStatus = 0;
static int scanDataLeft = 0;
static bool scanInSysex = false;

static void scanProgramChange(uint8_t b) {
  if (b >= 0xf8)  // system real time: legal anywhere, no state change
    return;
  if (b == 0xf0) {
    scanInSysex = true;
    return;
  }
  if (scanInSysex) {
    if (b == 0xf7)
      scanInSysex = false;
    return;
  }
  if (b & 0x80) {  // status byte
    scanStatus = b;
    uint8_t type = b & 0xf0;
    if (type >= 0xf0) {  // system common: reset (simplification)
      scanStatus = 0;
      scanDataLeft = 0;
      return;
    }
    scanDataLeft = (type == 0xc0 || type == 0xd0) ? 1 : 2;
    return;
  }
  // data byte (also completes a running status message)
  if (scanStatus == 0 || scanDataLeft == 0)
    return;
  if (--scanDataLeft == 0 && (scanStatus & 0xf0) == 0xc0)
    loadBankVoiceFromDump(b & 0x7f);
}

static uint32_t ledOffAt = 0;

static void serveMidi(void) {
  uint8_t buf[64];
  int n = 0;

  // collect whatever arrived and hand the chunk to the central
  // dispatcher: it keeps its parser state between calls, so messages
  // may split across chunks, contain running status or stream SysEx
  while (Serial1.available() && n < (int)sizeof(buf))
    buf[n++] = (uint8_t)Serial1.read();

  if (n == 0)
    return;

  dexed.processMidi(buf, n);
  for (int i = 0; i < n; i++)
    scanProgramChange(buf[i]);

  digitalWrite(LED_PIN, HIGH);
  ledOffAt = millis() + 20;

  // bank dump completed? (status 200 - see dexed.cpp checkSystemExclusive)
  if (dexed.hasBankDump()) {
    if (dexed.getBankDump(bankDump, sizeof(bankDump)) > 0) {
      bankLoaded = true;
      Serial.println("MIDI: received 32 voice bank dump");
    }
  }
}

// ---------------------------------------------------------------------
// Setup / loop
// ---------------------------------------------------------------------

void setup() {
  pinMode(LED_PIN, OUTPUT);
  digitalWrite(LED_PIN, HIGH);  // boot light: off again after setup

  Serial.begin(115200);
  // USB attach window: without it the console misses the boot messages
  // (the pio monitor may need a moment to (re)attach after the reset)
  for (int i = 0; i < 30; i++) {
    Serial.print(".");
    delay(100);
  }
  Serial.println();
  Serial.println("Synth_Dexed Pico demo (python demo program)");
#if defined(PICO_RP2350A)
  Serial.println("board: RP2350");
#else
  Serial.println("board: RP2040");
#endif

  Serial.println("[1/5] serial1 (MIDI in, 31250 baud on GPIO 1) ...");
  Serial1.setRX(MIDI_RX_PIN);
  Serial1.begin(MIDI_BAUD);
  pinMode(MIDI_RX_PIN, INPUT_PULLUP);  // 6N138 open collector output

  Serial.println("[2/5] engine (MSFA) ...");
  dexed.setEngineType(ENGINE_TYPE);

  Serial.println("[3/5] i2s (PIO, BCK 8 / LCK 9 / DIN 7) ...");
  initI2S();

  Serial.println("[4/5] demo program events ...");
  buildProgram();

  Serial.print("[5/5] starting: ");
  Serial.print(eventCount);
  Serial.println(" events");
  digitalWrite(LED_PIN, LOW);

  programStart = millis() + 800;  // short silence before the program
}

void loop() {
  serveMidi();

  // demo program scheduler (non-blocking)
  if (!programDone && eventIdx < eventCount) {
    uint32_t now = millis() - programStart;
    while (eventIdx < eventCount && events[eventIdx].t_ms <= now) {
      events[eventIdx].fn();
      eventIdx++;
    }
    if (eventIdx >= eventCount) {
      programDone = true;
      Serial.println("program done - live MIDI on the DIN input");
    }
  } else if (eventIdx >= eventCount && !programDone) {
    programDone = true;
  }

  // heartbeat: one short blink per second (during AND after the
  // program) - if this stops, the sketch is dead
  static uint32_t lastBlink = 0;
  if (millis() - lastBlink >= 1000) {
    lastBlink = millis();
    digitalWrite(LED_PIN, HIGH);
    if (!ledOffAt)
      ledOffAt = millis() + 40;
  }

  if (ledOffAt && millis() > ledOffAt) {
    digitalWrite(LED_PIN, LOW);
    ledOffAt = 0;
  }

  delay(1);  // yield; MIDI needs <= 2 ms latency here
}
