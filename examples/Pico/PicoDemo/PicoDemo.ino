/*

  PicoDemo.ino — Synth_Dexed on a Raspberry Pi Pico / Pico 2:
  the python demo program (demo.py) as a firmware, played to I2S.

  This is a direct C++ port of python/synth_dexed/demo.py: the same
  twelve sections in the same order, with the same voices, phrases,
  A/B passes and per-section state handling —

    1. init         INIT VOICE sine motif
    2. piano        FM piano, melody + closing chord
    3. engines      the same phrase on MSFA / MKI / OPL (FM-Rhodes)
    4. filter       Q24 cutoff sweep over an arpeggio (Leadharp)
    5. compressor   chords off -> on (STRINGS M2)
    6. output_stage DX7 voice DAC quantization, off/on/off/on (St Pad 4c)
    7. velocity     full velocity walls, output stage off / on / 16 voices
                    (FATSYNTH A)
    8. portamento   off / glide / glissando (Mini-Moog)
    9. controllers  bend, sustain, transpose, mod wheel, aftertouch
                    (JUPITER 8 / FM piano)
   10. waveforms    the eight TX81Z shapes + a custom square (Synclavier)
   11. mono         poly / legato / detached / fallback / glide (Mooger Low)
   12. unisono      1 / 2 / 4 / 8 detuned voices / wide spread (JUNO 106)

  The ten demo voices are embedded from patches/RitCh1.syx (generated
  with tools/embed_voices.py) and loaded through the central SysEx
  dispatcher exactly like demo.py's load_voice_sysex() does.

  Structure: every section appends its (time, callback) events to one
  list - the real-time version of demo.py's render_program() scheme -
  and loop() fires them while loop1() pumps the rendered audio to the
  PIO based I2S on core 1 (the blocking write is the flow control).
  The sections are separated by 1.2 s of silence (SECTION_GAP). This
  sketch plays only - no MIDI input, like the python demo which just
  renders a WAV.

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
// Pin mapping (I2S runs through PIO, so any GPIO works; README.md
// shows the wiring to the GY-PCM5102A)
// ---------------------------------------------------------------------

#define I2S_BCLK_PIN 8   // BCK   - bit clock
#define I2S_LRCK_PIN 9   // LCK   - word select / frame clock
#define I2S_DOUT_PIN 7   // DIN   - audio data
#define LED_PIN 25       // PIN_LED of both boards (LED_BUILTIN is not
                         // defined by the rpipico2 variant)

#define SAMPLE_RATE 44100
#define RENDER_CHUNK 128  // samples per audio chunk (~2.9 ms)
#define MAX_NOTES 16

// ---------------------------------------------------------------------
// The engine: Dexed is used directly, with getSamples() exposed like
// the python binding does it
// ---------------------------------------------------------------------

class DexedPico : public Dexed {
 public:
  DexedPico(uint8_t maxnotes, uint32_t rate) : Dexed(maxnotes, rate) {}
  using Dexed::getSamples;
};

static DexedPico dexed(MAX_NOTES, SAMPLE_RATE);

// The engine already starts with the DX7 output stage (voice DAC
// quantization) and the Q24 compressor enabled. 0 = MSFA (the python
// demo's engine), 1 = MKI, 2 = OPL.
#define ENGINE_TYPE 0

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
// patches/RitCh1.syx (generated with tools/embed_voices.py)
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
// the central dispatcher - demo.py load_voice_sysex(). No rendering
// here: the audio pump on core 1 owns the engine, its next chunk
// consumes the pending voice refresh.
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


// ---------------------------------------------------------------------
// Demo program: every section appends (time in ms, callback) events to
// one list; loop() fires them in real time (the render_program()
// scheme of demo.py). Times are SECTION-RELATIVE and converted to
// absolute program time when the section is appended.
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

static uint32_t secBase;  // absolute program time where the current
                          // section starts
static uint32_t progT;    // section-relative cursor while building
                          // (events hang at secBase + progT + t_rel)

static void addEvent(uint32_t t_rel_ms, std::function<void()> fn) {
  if (eventCount >= sizeof(events) / sizeof(events[0])) {
    Serial.println("program overflow: event list too small!");
    return;
  }
  events[eventCount].t_ms = secBase + progT + t_rel_ms;
  events[eventCount].fn = fn;
  eventCount++;
}

// demo.py's notes(dexed, events) helper: on(t, pitch, dur)
static void on(uint32_t t_rel, uint8_t pitch, uint32_t dur, uint8_t vel = 100) {
  addEvent(t_rel, [pitch, vel]() { dexed.keydown(pitch, vel); });
  addEvent(t_rel + dur, [pitch]() { dexed.keyup(pitch); });
}

// demo.py prepare_voice(): load a patch. The pending voice refresh is
// consumed by the audio pump's next chunk (within ~2.9 ms) - the first
// note of a section comes >= 300 ms later, so the attack is safe.
// NEVER call getSamples() here: the pump on core 1 is the only renderer.
static void prepareVoice(const uint8_t *packedBankVoice) {
  if (packedBankVoice == nullptr)
    dexed.loadInitVoice();
  else
    loadBankVoiceSysEx(packedBankVoice);
}

// demo.py ramp(): cosine eased parameter ramp as event steps
static void ramp(uint32_t t0, uint32_t t1, std::function<void(float)> fn,
                 float v0, float v1, int steps = 12) {
  for (int i = 0; i <= steps; i++) {
    const float x = 0.5f - 0.5f * cosf(PI * i / steps);
    const float v = v0 + (v1 - v0) * x;
    addEvent(t0 + (uint32_t)((t1 - t0) * i / steps), [fn, v]() { fn(v); });
  }
}

// ---------------------------------------------------------------------
// The sections (demo.py sec_*, in SECTION_ORDER)
// ---------------------------------------------------------------------

// runtime section log: prints when the section actually starts, with
// the elapsed program time - shows whether the event pacing is real
// time (compare against the planned durations)
static void logSection(const char *name) {
  addEvent(0, [name]() {
    Serial.print("[");
    Serial.print((millis() - programStart) / 1000.0f, 1);
    Serial.print(" s] ");
    Serial.println(name);
  });
}


static void sec_init(void) {
  logSection("  1. init voice (single operator sine)");
  dexed.setEngineType(0);  // MSFA
  dexed.setGain(1.0f);
  dexed.setCompressor(false);
  dexed.setFilterCutoff(1.0f);
  dexed.setFilterResonance(0.0f);
  prepareVoice(nullptr);  // INIT VOICE

  progT = 300;
  const uint8_t motif[] = {60, 64, 67, 72, 76, 72, 67, 64};
  const uint32_t step = 420;
  for (uint8_t i = 0; i < 8; i++)
    on(i * step, motif[i], (uint32_t)(step * 0.9f));
  secBase += 8 * step + 2000;
}

static void sec_piano(void) {
  logSection("  2. FM piano, melody + chord");
  prepareVoice(FM_PIANO);

  progT = 300;
  static const uint32_t melodyT[] = {0, 400, 800, 1200, 1600, 2400, 3200, 4000};
  static const uint8_t melodyP[] = {60, 64, 67, 72, 76, 74, 71, 67};
  for (uint8_t i = 0; i < 8; i++)
    on(melodyT[i], melodyP[i], 1200);
  const uint8_t chord[] = {48, 55, 60, 64};
  for (uint8_t i = 0; i < 4; i++)
    on(5600, chord[i], 2400);
  secBase += 10000;
}

static void sec_engine(const char *name, uint8_t engineId,
                       const uint8_t *packedVoice) {
  { static char title[48]; snprintf(title, sizeof(title), "  3. engine %s (voice 'FM-Rhodes')", name); logSection(title); }
  dexed.setEngineType(engineId);
  prepareVoice(packedVoice);

  progT = 300;
  const uint8_t phrase[] = {60, 64, 67, 72, 67, 64};
  const uint32_t step = 350;
  for (uint8_t i = 0; i < 6; i++)
    on(i * step, phrase[i], (uint32_t)(step * 1.8f));  // overlapping notes
  secBase += 6 * step + 2000;
}

static void sec_filter(void) {
  logSection("  4. filter sweep (resonance 0.65)");
  dexed.setEngineType(0);  // MSFA
  prepareVoice(ritch1_6);  // Leadharp
  dexed.setFilterResonance(0.65f);

  progT = 0;
  const uint8_t arp[] = {48, 55, 60, 63, 67, 63, 60, 55};
  const uint32_t astep = 210;
  for (uint8_t i = 0; i < 36; i++)
    on(i * astep, arp[i % 8], (uint32_t)(astep * 0.9f));

  // cutoff 1.0 (open) -> 0.05 (dark) -> 1.0, cosine eased
  ramp(0, 3800, [](float v) { dexed.setFilterCutoff(v); }, 1.0f, 0.05f);
  ramp(3800, 7400, [](float v) { dexed.setFilterCutoff(v); }, 0.05f, 1.0f);

  addEvent(7500, []() {
    dexed.setFilterCutoff(1.0f);
    dexed.setFilterResonance(0.0f);
  });
  secBase += 8200;
}

static void sec_compressor(void) {
  logSection("  5. compressor A/B (off -> on)");
  prepareVoice(ritch1_29);  // STRINGS M2

  progT = 300;
  const uint8_t chord[] = {53, 57, 60, 65};
  for (uint8_t hit = 0; hit < 10; hit++) {
    const uint32_t t = (uint32_t)hit * 620;
    for (uint8_t i = 0; i < 4; i++)
      on(t, chord[i], 280);
  }
  addEvent(3100, []() { dexed.setCompressor(true); });
  secBase += 7000;
}

static void sec_output_stage(void) {
  logSection("  6. DX7 output stage A/B (off on off on)");
  dexed.setCompressor(false);
  dexed.setOutputStage(false);
  prepareVoice(ritch1_27);  // St Pad 4c

  progT = 200;
  const uint8_t phrase[] = {60, 64, 67, 72, 67};
  const uint32_t step = 420, dur = 380, item = 5 * step + 1200;
  for (uint8_t pass = 0; pass < 4; pass++) {
    const bool state = (pass % 2) == 1;
    addEvent(350, [state]() { dexed.setOutputStage(state); });
    for (uint8_t i = 0; i < 5; i++)
      on(700 + i * step, phrase[i], dur, 50);
    secBase += item;
  }
  secBase += 1000;
}

static void sec_velocity(void) {
  logSection("  7. velocity 127 walls (output stage off / on / 16 voices)");
  dexed.setCompressor(false);
  dexed.setOutputStage(false);
  dexed.setPortamento(0, 0, 0);
  dexed.setGain(0.75f);
  prepareVoice(ritch1_10);  // FATSYNTH A

  progT = 200;
  const uint8_t low[] = {36, 43, 48, 55, 60, 64, 67, 72};
  const uint8_t high[] = {60, 64, 67, 72, 76, 79, 84, 88};
  for (uint8_t pass = 0; pass < 2; pass++) {
    const bool state = (pass == 1);
    addEvent(0, [state]() { dexed.setOutputStage(state); });
    for (uint8_t i = 0; i < 8; i++)
      on(600 + i * 0, low[i], 1600, 127);              // low wall at once
    for (uint8_t i = 0; i < 8; i++)
      on(600 + 1800 + i * 120, high[i], 1000, 127);    // rolling high wall
    secBase += 5200;  // phase + a full second of silence to separate them
  }

  // final: the maximum case - 16 voices at once, velocity 127
  addEvent(0, []() { dexed.setOutputStage(true); });
  const uint8_t chord16[] = {36, 40, 44, 48, 52, 56, 60, 64,
                             68, 72, 76, 80, 84, 88, 92, 96};
  for (uint8_t i = 0; i < 16; i++)
    on(i * 20, chord16[i], 2200, 127);
  secBase += 3200;
  addEvent(0, []() { dexed.setGain(1.0f); });  // reset for the next sections
  secBase += 800;
}

static void sec_portamento(void) {
  logSection("  8. portamento off / glide / glissando");
  dexed.setCompressor(false);
  dexed.setOutputStage(false);
  dexed.setPortamento(0, 0, 0);  // off
  prepareVoice(ritch1_20);       // Mini-Moog

  progT = 300;
  const uint8_t phrase[] = {48, 55, 60, 67};
  const uint32_t step = 1300;
  // NOTE: setPortamento enables the glide whenever portamento_time > 0,
  // even with mode 0 - the "off" pass must pass time = 0 as well
  const uint8_t passes[3][3] = {{0, 0, 0}, {1, 0, 90}, {1, 1, 90}};
  for (uint8_t pass = 0; pass < 3; pass++) {
    const uint8_t mode = passes[pass][0], gliss = passes[pass][1],
                  ptime = passes[pass][2];
    addEvent(0, [mode, gliss, ptime]() { dexed.setPortamento(mode, gliss, ptime); });
    secBase += 600;
    for (uint8_t i = 0; i < 4; i++)
      on(i * step, phrase[i], (uint32_t)(step * 0.85f), 90);
    secBase += 4 * step + 1000;
  }
}

static void sec_controllers(void) {
  logSection("  9. controllers: bend, pedal, transpose, modwheel, aftertouch");
  dexed.setCompressor(false);
  dexed.setOutputStage(false);
  dexed.setPortamento(0, 0, 0);  // the portamento section leaves it on
  prepareVoice(ritch1_12);       // JUPITER 8
  dexed.setPitchbendRange(2);

  progT = 0;

  // 1) held note with pitch bend: down two semitones and back up
  on(0, 60, 4200);
  ramp(600, 2000, [](float v) { dexed.setPitchbend((int16_t)v); }, 0, -8192);
  ramp(2000, 3400, [](float v) { dexed.setPitchbend((int16_t)v); }, -8192, 8191);
  ramp(3400, 4200, [](float v) { dexed.setPitchbend((int16_t)v); }, 8191, 0);
  secBase += 5000;

  // 2) sustain pedal: key up while pedal is down keeps the note
  addEvent(0, []() { dexed.setSustain(true); });
  on(200, 64, 800);
  on(2400, 67, 800);  // second note on top while the first still sustains
  addEvent(3400, []() { dexed.setSustain(false); });
  secBase += 4400;

  // 3) transpose: +12 semitones, motif, then back
  addEvent(0, []() { dexed.setTranspose(36); });  // +12
  {
    const uint8_t motif[] = {60, 64, 67, 72};
    for (uint8_t i = 0; i < 4; i++)
      on(200 + i * 400, motif[i], 360);
  }
  addEvent(2200, []() { dexed.setTranspose(24); });  // back to normal
  secBase += 3000;

  // 4) mod wheel and aftertouch on the FM piano: the mod wheel first
  //    tremolos the level (amp target), then bends it (pitch target,
  //    vibrato), then aftertouch takes over the amp. The piano decays,
  //    so every step gets a fresh strike and the modulation depth
  //    grows from strike to strike. Amp mod needs the carrier
  //    sensitivity enabled (data byte 119 = op1, 14 = op6).
  prepareVoice(FM_PIANO);
  addEvent(0, []() { dexed.setMWController(99, 2, 0); });  // amp
  addEvent(0, []() {
    dexed.setVoiceDataElement(119, 3);  // op1 amp mod sensitivity
    dexed.setVoiceDataElement(14, 3);   // op6 amp mod sensitivity
    dexed.doRefreshVoice();             // consumed by the audio pump
  });
  static const uint32_t strikes[] = {0, 1200, 2400, 3600};
  // amp: the depth grows over four fresh strikes
  for (uint8_t i = 0; i < 4; i++) {
    const uint8_t depth = (uint8_t)(i * 127 / 3);
    addEvent(strikes[i], [depth]() {
      dexed.setModWheel(depth);
      dexed.ControllersRefresh();  // value setters do not refresh
    });
    on(strikes[i] + 400, 60, 900, 100);
  }
  secBase += 5800;
  // pitch: the same strikes with a growing vibrato
  addEvent(0, []() { dexed.setMWController(99, 1, 0); });  // pitch
  for (uint8_t i = 0; i < 4; i++) {
    const uint8_t depth = (uint8_t)(i * 127 / 3);
    addEvent(strikes[i], [depth]() {
      dexed.setModWheel(depth);
      dexed.ControllersRefresh();
    });
    on(strikes[i] + 400, 60, 900, 100);
  }
  secBase += 5200;
  // aftertouch: amp again, growing over four strikes
  addEvent(0, []() { dexed.setATController(99, 2, 0); });  // amp
  for (uint8_t i = 0; i < 4; i++) {
    const uint8_t depth = (uint8_t)(i * 127 / 3);
    addEvent(strikes[i], [depth]() {
      dexed.setAftertouch(depth);
      dexed.ControllersRefresh();
    });
    on(strikes[i] + 400, 60, 900, 100);
  }
  secBase += 5000;
  addEvent(0, []() {
    dexed.setModWheel(0);
    dexed.ControllersRefresh();
  });
  secBase += 400;
}

static void sec_waveforms(void) {
  logSection("  10. TX81Z waveforms: sine / sin^2 / half / even / custom square");
  dexed.setCompressor(false);
  dexed.setOutputStage(false);
  dexed.setPortamento(0, 0, 0);
  dexed.setUnison(1);
  prepareVoice(ritch1_7);  // Synclavier

  progT = 0;
  const uint32_t dur = 1300, gap = 1000;
  for (uint8_t wf = 0; wf < 8; wf++) {
    addEvent(0, [wf]() {
      for (uint8_t op = 0; op < 6; op++)
        dexed.setWaveform(op, wf);
    });
    secBase += 400;
    on(0, 60, dur, 80);
    on(500, 64, dur - 500, 80);
    secBase += dur + gap;
  }
  // custom table (square) on all operators
  addEvent(0, []() {
    for (uint8_t op = 0; op < 6; op++)
      dexed.setCustomWave(op, kSquareQ30);
  });
  secBase += 400;
  on(0, 60, dur, 80);
  on(500, 64, dur - 500, 80);
  secBase += dur + gap;
  // back to plain sines for the sections that follow
  addEvent(0, []() {
    for (uint8_t op = 0; op < 6; op++)
      dexed.setWaveform(op, 0);
  });
  secBase += 400;
}

static void sec_mono(void) {
  logSection("  11. mono mode: poly / legato / detached / fallback / glide");
  dexed.setCompressor(false);
  dexed.setOutputStage(false);
  dexed.setPortamento(0, 0, 0);
  prepareVoice(ritch1_17);  // Mooger Low

  progT = 300;
  // 1) polyphonic baseline: overlapping notes, each with its own
  //    full attack (two voices briefly sounding together)
  on(0, 60, 1000);
  on(700, 64, 1000);
  on(1600, 67, 1000);
  secBase += 3200;

  // 2) monophonic legato: the same phrase - a new note overtakes the
  //    running voice and inherits its envelope level (no re-attack)
  addEvent(0, []() { dexed.setMonoMode(true); });
  secBase += 400;
  on(0, 60, 1000);
  on(700, 64, 1000);
  on(1600, 67, 1000);
  secBase += 2800;

  // 3) detached mono notes: previous key released before the next
  //    strike, so every note gets its full attack again
  on(0, 60, 800);
  on(1100, 64, 800);
  on(2200, 67, 800);
  secBase += 3400;

  // 4) keyup fallback: hold 60, add 64 (legato up), release 64 -
  //    the voice falls back to 60 without a re-attack
  on(0, 60, 2200);
  on(700, 64, 1200);
  secBase += 2800;

  // 5) mono lead with portamento: the glide follows the legato notes
  addEvent(0, []() { dexed.setPortamento(1, 0, 70); });
  secBase += 400;
  on(0, 48, 1200);
  on(800, 55, 1200);
  on(1600, 60, 1200);
  secBase += 2800;

  addEvent(0, []() { dexed.setMonoMode(false); });
  addEvent(0, []() { dexed.setPortamento(0, 0, 0); });
  secBase += 400;
}

static void sec_unison(void) {
  logSection("  12. unison stack: 1 / 2 / 4 / 8 voices / wide detune");
  dexed.setCompressor(false);
  dexed.setOutputStage(false);
  dexed.setPortamento(0, 0, 0);
  prepareVoice(ritch1_15);  // JUNO 106

  progT = 300;
  const int8_t wide[8] = {-25, -18, -11, -4, 4, 11, 18, 25};
  const uint8_t counts[4] = {1, 2, 4, 8};
  for (uint8_t pass = 0; pass < 4; pass++) {
    const uint8_t n = counts[pass];
    addEvent(0, [n]() { dexed.setUnison(n); });
    secBase += 400;
    on(0, 60, 1000, 110);
    on(1200, 67, 1000, 110);
    secBase += 3200;
  }
  // wide custom spread
  addEvent(0, [wide]() { dexed.setUnison(8, wide); });
  secBase += 400;
  on(0, 60, 1000, 110);
  on(1200, 67, 1000, 110);
  secBase += 3200;
  addEvent(0, []() { dexed.setUnison(1); });
  secBase += 1000;
}

static void buildProgram(void) {
  eventCount = 0;
  eventIdx = 0;
  progT = 0;

  sec_init();
  sec_piano();
  sec_engine("MSFA", 0, ritch1_0);
  sec_engine("MKI", 1, ritch1_0);
  sec_engine("OPL", 2, ritch1_0);
  sec_filter();
  sec_compressor();
  addEvent(0, []() { dexed.setCompressor(false); });
  secBase += 100;
  sec_output_stage();
  sec_velocity();
  sec_portamento();
  sec_controllers();
  sec_waveforms();
  sec_mono();
  sec_unison();

  // final silence so the last release tail fades before the sketch idles
  secBase += 1500;
}

// ---------------------------------------------------------------------
// Audio pump: renders into the I2S stream (interleaved stereo, the
// mono engine sample goes to L+R). Runs on core 1 via setup1(); the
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
// Setup / loop: fire the program events in real time
// ---------------------------------------------------------------------

void setup() {
  pinMode(LED_PIN, OUTPUT);
  digitalWrite(LED_PIN, HIGH);  // boot light: off again after setup

  Serial.begin(115200);
  // USB attach window: without it the console misses the boot messages
  for (int i = 0; i < 30; i++) {
    Serial.print(".");
    delay(100);
  }
  Serial.println();
  Serial.println("Synth_Dexed Pico demo - python demo.py as firmware");
#if defined(PICO_RP2350A)
  Serial.println("board: RP2350");
#else
  Serial.println("board: RP2040");
#endif

  Serial.println("[1/4] i2s (PIO, BCK 8 / LCK 9 / DIN 7) ...");
  initI2S();

  Serial.println("[2/4] engine (MSFA) ...");
  dexed.setEngineType(ENGINE_TYPE);

  Serial.println("[3/4] building the demo program ...");
  buildProgram();

  Serial.print("[4/4] starting: ");
  Serial.print(eventCount);
  Serial.println(" events, ~2.5 min program");
  digitalWrite(LED_PIN, LOW);

  programStart = millis() + 800;  // short silence before the program
}

void loop() {
  // demo program scheduler (non-blocking)
  if (!programDone && eventIdx < eventCount) {
    // signed difference: during the 800 ms lead-in programStart is in
    // the future and the unsigned subtraction would wrap around to a
    // huge value, firing the whole program at once
    const int32_t now = (int32_t)(millis() - programStart);
    if (now >= 0) {
      while (eventIdx < eventCount && events[eventIdx].t_ms <= (uint32_t)now) {
        events[eventIdx].fn();
        eventIdx++;
      }
      if (eventIdx >= eventCount) {
        programDone = true;
        Serial.print("program done after ");
        Serial.print((millis() - programStart) / 1000.0f, 1);
        Serial.println(" s - reset the board to play it again");
      }
    }
  }

  // heartbeat: one short blink per second
  static uint32_t lastBlink = 0;
  if (millis() - lastBlink >= 1000) {
    lastBlink = millis();
    digitalWrite(LED_PIN, HIGH);
    delay(40);
    digitalWrite(LED_PIN, LOW);
  }

  delay(1);
}
