/*

   SynthDexedTest.h — the platform independent Synth_Dexed test suite.

   One test program runs on Teensy 4.x, ESP32 and Raspberry Pi Pico 1/2:
   it re-implements the pytest suite (python/tests/) as a self-checking
   firmware run. No MIDI DIN wiring and no DAC needed - everything goes
   through the engine API and the int16 audio the sketch renders itself
   (offline, far faster than real time). The results are printed over
   the serial console (115200 baud) as a PASS/FAIL list with a summary
   at the end.

   Groups (from the Python tests):
     midi        - note on/off, velocity 0, running status, split
                   buffers, realtime bytes, stray data, channel filter,
                   CC reach, CC remapping + conflicts, cutoff CC
     sysex       - voice bulk load + checksum reject, bank dump
                   validation, chunked streaming, foreign vendor,
                   oversized discard, open-SysEx abort, parameter
                   changes, dump request + round trip, DX7II rejections
     unison      - voice counts, default/custom detunes, clamping,
                   level ratios (2x coherent, beating)
     waveforms   - API round trip, custom tables, per engine smoke
                   (all 8 shapes + custom on MSFA/MKI/OPL), feedback
                   chains, ZCR doubling of the even shapes
     pitch       - transpose, master tune, pitch bend (range/direction/
                   step/clamp), mono/legato, mod wheel + aftertouch
                   targets (via ZCR/RMS on the INIT VOICE)
     portamento  - mode switching through CC 5/65, glide
     fx          - output stage + compressor defaults, limiter keeps
                   full velocity walls away from the ceiling

   Pitch measurements count the rising zero crossings of the INIT VOICE
   (a single sine operator with a flat sustain, LFO depth 0), which
   needs no FFT. All pitch assertions are relative to a measured
   baseline. The compressor is switched off for the linear engine
   assertions, exactly like the Python fixtures do.

   The sketches only call runSynthDexedTests() from setup() - see the
   Synth_Dexed_Test folders for the three platform wrappers.

   GPL v3 (like the Dexed engine this example drives).
*/

#ifndef SYNTH_DEXED_TEST_H
#define SYNTH_DEXED_TEST_H

#include <Arduino.h>
#include <math.h>
#include <string.h>

#include <dexed.h>

// ---------------------------------------------------------------------
// The engine under test, with getSamples() exposed like the Python
// binding does it (the tests render audio directly)
// ---------------------------------------------------------------------

class TestDexed : public Dexed {
 public:
  TestDexed(uint8_t maxnotes, uint32_t rate) : Dexed(maxnotes, rate) {}
  using Dexed::getSamples;
};

// the python binding defaults to the MSFA engine in its constructor -
// the tests (and their level expectations) are calibrated on it, while
// the raw Dexed constructor defaults to MKI
static const uint8_t TEST_ENGINE_TYPE = 0;  // MSFA

static TestDexed synth(16, 44100);
static const uint32_t SR = 44100;
static const uint16_t CHUNK = 128;

// ---------------------------------------------------------------------
// Test framework: tiny PASS/FAIL harness over the serial console
// ---------------------------------------------------------------------

static uint16_t testsRun = 0;
static uint16_t testsFailed = 0;
static const char *failedNames[48];
static uint16_t failedCount = 0;

static void testGroup(const char *name) {
  Serial.println();
  Serial.print("=== ");
  Serial.print(name);
  Serial.println(" ===");
}

static void expect(bool ok, const char *what) {
  testsRun++;
  if (ok) {
    Serial.print("  PASS  ");
    Serial.println(what);
  } else {
    testsFailed++;
    if (failedCount < sizeof(failedNames) / sizeof(failedNames[0]))
      failedNames[failedCount++] = what;
    Serial.print("  FAIL  ");
    Serial.println(what);
  }
}

static void expectEq(int32_t got, int32_t want, const char *what) {
  testsRun++;
  if (got == want) {
    Serial.print("  PASS  ");
    Serial.println(what);
  } else {
    testsFailed++;
    if (failedCount < sizeof(failedNames) / sizeof(failedNames[0]))
      failedNames[failedCount++] = what;
    Serial.print("  FAIL  ");
    Serial.print(what);
    Serial.print("  (got ");
    Serial.print(got);
    Serial.print(", want ");
    Serial.print(want);
    Serial.println(")");
  }
}

static void expectNear(float got, float want, float tol, const char *what) {
  testsRun++;
  if (fabsf(got - want) <= tol) {
    Serial.print("  PASS  ");
    Serial.println(what);
  } else {
    testsFailed++;
    if (failedCount < sizeof(failedNames) / sizeof(failedNames[0]))
      failedNames[failedCount++] = what;
    Serial.print("  FAIL  ");
    Serial.print(what);
    Serial.print("  (got ");
    Serial.print(got, 2);
    Serial.print(", want ");
    Serial.print(want, 2);
    Serial.print(" +/- ");
    Serial.print(tol, 2);
    Serial.println(")");
  }
}

// ---------------------------------------------------------------------
// Rendering / measurement helpers (Python test conventions: the float
// render is int16/32768, measurements are int16 units)
// ---------------------------------------------------------------------

static int16_t testSink[2048];

// one shared audio buffer: 0.5 s at 44100 Hz (the largest window any
// test needs). It lives on the heap and is allocated by
// runSynthDexedTests(): the sketch's static .dram segment is tight on
// the ESP32, while the runtime heap is large
static const uint32_t TEST_BUF_SAMPLES = SR / 2;
static int16_t *testBuf = nullptr;

static void renderSilently(float seconds) {
  // render audio and throw it away (state advancing between checks)
  uint32_t n = (uint32_t)(seconds * SR);
  uint32_t done = 0;
  while (done < n) {
    uint16_t c = (n - done > 1024) ? 1024 : (uint16_t)(n - done);
    synth.getSamples(testSink, c);
    done += c;
  }
}

static void renderSilent(uint16_t n) { synth.getSamples(testSink, n); }

// render 'seconds' of audio into testBuf, return the length in samples
static uint32_t renderInto(float seconds) {
  uint32_t n = (uint32_t)(seconds * SR);
  if (n > TEST_BUF_SAMPLES)
    n = TEST_BUF_SAMPLES;
  uint32_t done = 0;
  while (done < n) {
    uint16_t c = (n - done > CHUNK) ? CHUNK : (uint16_t)(n - done);
    synth.getSamples(testBuf + done, c);
    done += c;
  }
  return n;
}

static float rmsOf(const int16_t *audio, uint32_t len) {
  double sum = 0.0;
  for (uint32_t i = 0; i < len; i++)
    sum += (double)audio[i] * audio[i];
  return (float)sqrt(sum / len);
}

static float peakOf(const int16_t *audio, uint32_t len) {
  int32_t m = 0;
  for (uint32_t i = 0; i < len; i++) {
    int32_t a = audio[i] < 0 ? -audio[i] : audio[i];
    if (a > m)
      m = a;
  }
  return (float)m;
}

// measure the rms of 'seconds' of audio, rendering on the fly
static float rmsAfter(float seconds) {
  uint32_t n = (uint32_t)(seconds * SR);
  if (n > TEST_BUF_SAMPLES)
    n = TEST_BUF_SAMPLES;
  n = renderInto((float)n / SR);
  return rmsOf(testBuf, n);
}

// rising zero crossings per second of the rendered audio: with the
// INIT VOICE (a single sine carrier) this is the fundamental frequency
static float zcrOf(const int16_t *audio, uint32_t len) {
  uint32_t crossings = 0;
  for (uint32_t i = 1; i < len; i++)
    if (audio[i - 1] < 0 && audio[i] >= 0)
      crossings++;
  return (float)crossings * SR / (float)len;
}

// render 'seconds' and return the fundamental (rising ZCR per second)
static float freqAfter(float seconds) {
  uint32_t n = (uint32_t)(seconds * SR);
  if (n > TEST_BUF_SAMPLES)
    n = TEST_BUF_SAMPLES;
  n = renderInto((float)n / SR);
  return zcrOf(testBuf, n);
}

// cents between two frequencies (python: 1200*log2(f1/f0))
static float centsBetween(float f0, float f1) {
  return 1200.0f * log2f(f1 / f0);
}

// ---------------------------------------------------------------------
// MIDI byte builders (python/tests/test_midi.py)
// ---------------------------------------------------------------------

static int noteOn(uint8_t pitch, uint8_t vel, uint8_t ch = 0) {
  const uint8_t m[] = {(uint8_t)(0x90 | ch), pitch, vel};
  return synth.processMidi(m, 3);
}

static int noteOff(uint8_t pitch, uint8_t vel = 64, uint8_t ch = 0) {
  const uint8_t m[] = {(uint8_t)(0x80 | ch), pitch, vel};
  return synth.processMidi(m, 3);
}

static int cc(uint8_t num, uint8_t value, uint8_t ch = 0) {
  const uint8_t m[] = {(uint8_t)(0xB0 | ch), num, value};
  return synth.processMidi(m, 3);
}

static uint8_t syxChecksum(const uint8_t *data, uint16_t len) {
  int sum = 0;
  for (uint16_t i = 0; i < len; i++)
    sum -= data[i];
  return (uint8_t)(sum & 0x7f);
}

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

// build a 163-byte 1-voice bulk dump (VCED) from a packed bank voice
static uint16_t voiceDump(const uint8_t *packed, uint8_t *out /* 163 */) {
  static uint8_t voice[155];
  unpackVoice(packed, voice);
  out[0] = 0xf0;
  out[1] = 0x43;
  out[2] = 0x00;
  out[3] = 0x00;
  out[4] = 0x01;
  out[5] = 0x1b;
  memcpy(out + 6, voice, 155);
  out[161] = syxChecksum(voice, 155);
  out[162] = 0xf7;
  return 163;
}

// ---------------------------------------------------------------------
// The test bank: tools/sysex/test.syx (32 voice DX7 bank bulk dump),
// 4104 bytes, embedded so the sketch is self contained
// ---------------------------------------------------------------------

#include "test_bank.h"

// ---------------------------------------------------------------------
// test voices
// ---------------------------------------------------------------------

// the DX7 "FM PIANO" patch (the velocity walls of the fx group)
static uint8_t testFmPiano[156] = {
    95, 29, 20, 50, 99, 95, 0, 0, 41, 0, 19, 0, 0, 3, 0, 6, 79, 0, 1, 0, 14,
    95, 20, 20, 50, 99, 95, 0, 0, 0, 0, 0, 0, 0, 3, 0, 0, 99, 0, 1, 0, 0,
    95, 29, 20, 50, 99, 95, 0, 0, 0, 0, 0, 0, 0, 3, 0, 6, 89, 0, 1, 0, 7,
    95, 20, 20, 50, 99, 95, 0, 0, 0, 0, 0, 0, 0, 3, 0, 2, 99, 0, 1, 0, 7,
    95, 50, 35, 78, 99, 75, 0, 0, 0, 0, 0, 0, 0, 3, 0, 7, 58, 0, 14, 0, 7,
    96, 25, 25, 67, 99, 75, 0, 0, 0, 0, 0, 0, 0, 3, 0, 2, 99, 0, 1, 0, 10,
    94, 67, 95, 60, 50, 50, 50, 50, 4, 6, 0, 34, 33, 0, 0, 0, 4, 3, 24,
    70, 77, 45, 80, 73, 65, 78, 79, 0, 0, 0x3f};

// "SYN LEAD": a sustained lead (the unison group needs voices that hold
// their level until notes_off()), same patch as python/tests
static uint8_t testSynLead[156] = {
    99, 99, 99, 99, 99, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1, 0, 0,
    99, 65, 60, 60, 99, 75, 75, 75, 0, 0, 0, 0, 0, 1, 0, 0, 80, 0, 2, 0, 7,
    99, 60, 55, 55, 99, 88, 88, 88, 0, 0, 0, 0, 0, 0, 0, 2, 99, 0, 1, 0, 7,
    99, 99, 99, 99, 99, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1, 0, 0,
    92, 70, 60, 60, 99, 80, 80, 80, 0, 0, 0, 0, 0, 1, 0, 1, 85, 0, 1, 0, 7,
    99, 60, 55, 55, 99, 90, 90, 90, 0, 0, 0, 0, 0, 0, 1, 2, 99, 0, 1, 0, 10,
    99, 99, 99, 99, 50, 50, 50, 50, 4, 0, 0, 45, 0, 4, 0, 0, 0, 3, 24,
    83, 89, 78, 32, 76, 69, 65, 68, 32, 32, 0x3F};

// custom waveform table: one square period, 256 points Q30 (the python
// tests upload [1.0]*128 + [-1.0]*128)
static int32_t testSquareQ30[256];

static void initSquareTable(void) {
  for (int i = 0; i < 256; i++)
    testSquareQ30[i] = (i < 128) ? (1 << 30) : -(1 << 30);
}

// ---------------------------------------------------------------------
// fresh state between checks (the python fixtures build a fresh Dexed
// per test - here the shared instance is reset instead). No MIDI bytes
// here: a CC would leave running status armed and the next check's
// "stray" data bytes would complete real messages.
// ---------------------------------------------------------------------

static void freshSynth(void) {
  synth.panic();
  synth.setCompressor(false);
  synth.setUnison(1);
  synth.setMonoMode(false);
  synth.setPortamento(0, 0, 0);
  synth.setSustain(false);
  synth.setPBController(2, 0);  // bend range 2, step 0 (the sysex group
                                // leaves a 12-semitone step behind)
  synth.setPitchbend((int16_t)0);
  synth.setModWheel(0);
  synth.setAftertouch(0);
  synth.setMasterTune(0);
  synth.setTranspose(24);
  // the TX81Z waveform is a global per-instance setting that survives
  // voice loads - reset all operators to the sine (and drop uploaded
  // custom tables) so every check starts from a defined timbre
  for (uint8_t op = 0; op < 6; op++) {
    synth.clearCustomWave(op);
    synth.setWaveform(op, 0);
  }
  // reset the MIDI parser state: a 0xf6 (tune request) is a system
  // common byte - it cancels the running status and any partial message
  // without dispatching anything (0xf1..0xf7 are unused otherwise). The
  // parser keeps its state between processMidi() calls, so without this
  // the "stray data bytes" of the next check would complete a real
  // message left over from the previous one.
  const uint8_t tuneRequest[] = {0xf6};
  synth.processMidi(tuneRequest, 1);
  static int16_t sink[CHUNK];
  synth.getSamples(sink, CHUNK);
}

// fresh state + INIT VOICE with a steady pitch (LFO depth 0): the
// fixture of the pitch measurements (python test_controllers.py). The
// INIT VOICE carries transpose 48 in its patch (two octaves up) - the
// python fixture also resets it to 24 AFTER the voice load, otherwise
// every pitch baseline would sit two octaves high.
static void freshPitchSynth(void) {
  freshSynth();
  synth.loadInitVoice();
  synth.getSamples(testSink, CHUNK);  // consume the pending refresh
  synth.setTranspose(24);             // neutral: note 60 plays C4
  synth.setLFOSpeed(0);
  synth.setLFOPitchModulationDepth(0);  // no vibrato: clean zero crossings
  synth.getSamples(testSink, CHUNK);
}

// ---------------------------------------------------------------------
// midi tests (test_midi.py)
// ---------------------------------------------------------------------

static void testMidi(void) {
  testGroup("midi");

  freshSynth();
  expectEq(noteOn(60, 100), 1, "note on dispatches 1 message");
  float held = rmsAfter(0.3f);
  expect(held > 100.0f, "note on sounds");
  noteOff(60);
  float tail = rmsAfter(0.6f);
  expect(tail < held * 0.2f, "note off releases below 20% of held rms");

  freshSynth();
  noteOn(60, 100);
  renderSilently(0.05f);
  expectEq(synth.getNumNotesPlaying(), 1, "note on keeps one voice");
  const uint8_t vel0[] = {0x90, 60, 0};
  synth.processMidi(vel0, 3);
  renderSilently(0.5f);
  expectEq(synth.getNumNotesPlaying(), 0, "velocity 0 is note off");

  freshSynth();
  const uint8_t status[] = {0x90};
  expectEq(synth.processMidi(status, 1), 0, "status alone dispatches 0");
  const uint8_t data1[] = {60};
  expectEq(synth.processMidi(data1, 1), 0, "first data byte alone: 0");
  const uint8_t data2[] = {100};
  expectEq(synth.processMidi(data2, 1), 1, "split note on completes");
  expectEq(synth.getNumNotesPlaying(), 1, "split note on plays");
  const uint8_t running[] = {64, 100, 67, 100};
  expectEq(synth.processMidi(running, 4), 2, "running status note ons");
  expectEq(synth.getNumNotesPlaying(), 3, "running status added 2 voices");

  freshSynth();
  const uint8_t rt[] = {0x90, 0xf8, 60, 0xfe, 100, 0xf8, 64, 0xff, 100};
  expectEq(synth.processMidi(rt, 9), 2, "realtime bytes ignored anywhere");
  expectEq(synth.getNumNotesPlaying(), 2, "realtime did not disturb notes");

  freshSynth();
  const uint8_t stray[] = {0x43, 0x24, 0x90, 60, 100};
  expectEq(synth.processMidi(stray, 5), 1, "stray data bytes dropped");
  expectEq(synth.getNumNotesPlaying(), 1, "stray data did not disturb");

  freshSynth();
  const uint8_t pat[] = {0xa0, 60, 100};
  expectEq(synth.processMidi(pat, 3), 1, "poly aftertouch parsed");
  const uint8_t pchg[] = {0xc0, 5};
  expectEq(synth.processMidi(pchg, 2), 1, "program change parsed");
  expectEq(synth.getNumNotesPlaying(), 0, "unimplemented messages silent");

  freshSynth();
  cc(1, 88);
  expectEq(synth.getModWheel(), 88, "CC 1 reaches the mod wheel");
  cc(2, 44);
  expectEq(synth.getBreathController(), 44, "CC 2 reaches the breath");
  cc(4, 22);
  expectEq(synth.getFootController(), 22, "CC 4 reaches the foot");
  const uint8_t at[] = {0xd0, 77};
  synth.processMidi(at, 2);
  expectEq(synth.getAftertouch(), 77, "channel aftertouch reaches engine");

  freshSynth();
  cc(5, 40);
  expectEq(synth.getPortamentoTime(), 40, "CC 5 sets portamento time");
  expectEq(synth.getPortamentoMode(), 1, "non-zero time enables portamento");
  cc(65, 0);
  expectEq(synth.getPortamentoMode(), 0, "CC 65 switches portamento off");

  freshSynth();
  cc(64, 127);
  noteOn(60, 100);
  renderSilently(0.05f);
  noteOff(60);
  float heldPedal = rmsAfter(0.2f);
  expectEq(synth.getNumNotesPlaying(), 1, "sustain holds the note");
  expect(heldPedal > 100.0f, "sustained note sounds");
  cc(64, 0);
  float tailPedal = rmsAfter(0.6f);
  expect(tailPedal < heldPedal * 0.05f, "pedal up releases below 5% rms");

  freshSynth();
  noteOn(60, 100);
  noteOn(64, 100);
  renderSilently(0.05f);
  expectEq(synth.getNumNotesPlaying(), 2, "two notes play");
  cc(123, 0);
  renderSilently(0.05f);
  expectEq(synth.getNumNotesPlaying(), 0, "all notes off (CC 123)");
  noteOn(60, 100);
  noteOn(64, 100);
  renderSilently(0.05f);
  cc(120, 0);
  renderSilently(0.05f);
  expectEq(synth.getNumNotesPlaying(), 0, "all sound off (CC 120)");
  expect(rmsAfter(0.05f) < 5.0f, "all sound off is silent");

  freshSynth();
  expectEq(synth.getMidiChannel(), 0, "default channel is omni");
  synth.setMidiChannel(5);
  expectEq(synth.getMidiChannel(), 5, "channel filter set to 5");
  noteOn(60, 100, 0);
  renderSilently(0.05f);
  expectEq(synth.getNumNotesPlaying(), 0, "channel 1 filtered out");
  noteOn(60, 100, 4);
  renderSilently(0.05f);
  expectEq(synth.getNumNotesPlaying(), 1, "channel 5 passes");
  synth.setMidiChannel(0);

  freshSynth();
  static const int8_t defaultCC[14][2] = {
      {CC_MOD_WHEEL, 1},      {CC_BREATH, 2},
      {CC_FOOT, 4},           {CC_PORTAMENTO_TIME, 5},
      {CC_SUSTAIN, 64},       {CC_PORTAMENTO_MODE, 65},
      {CC_SOSTENUTO, 66},     {CC_COMPRESSOR, 12},
      {CC_OUTPUT_STAGE, 13},  {CC_FILTER_CUTOFF, 74},
      {CC_FILTER_RESONANCE, 71}, {CC_ALL_SOUND_OFF, 120},
      {CC_RESET_ALL_CONTROLLERS, 121}, {CC_ALL_NOTES_OFF, 123}};
  bool ccOk = true;
  for (int i = 0; i < 14; i++)
    if (synth.getCCMapping((uint8_t)defaultCC[i][0]) != defaultCC[i][1])
      ccOk = false;
  expect(ccOk, "default CC map intact");

  freshSynth();
  synth.setCCMapping(CC_SUSTAIN, 21);
  expectEq(synth.getCCMapping(CC_SUSTAIN), 21, "sustain remapped to CC 21");
  cc(21, 127);
  noteOn(60, 100);
  renderSilently(0.05f);
  noteOff(60);
  renderSilently(0.2f);
  expectEq(synth.getNumNotesPlaying(), 1, "CC 21 now holds the note");
  cc(21, 0);
  for (int i = 0; i < 8; i++)
    renderSilent(CHUNK);
  expectEq(synth.getNumNotesPlaying(), 0, "CC 21 pedal up releases");
  cc(64, 127);
  noteOn(60, 100);
  renderSilently(0.05f);
  noteOff(60);
  for (int i = 0; i < 8; i++)
    renderSilent(CHUNK);
  expectEq(synth.getNumNotesPlaying(), 0, "old CC 64 unmapped, does nothing");
  synth.setCCMapping(CC_SUSTAIN, 64);  // restore

  freshSynth();
  synth.setCCMapping(CC_SUSTAIN, 21);
  synth.setCCMapping(CC_SOSTENUTO, 21);
  expectEq(synth.getCCMapping(CC_SOSTENUTO), 21, "conflict: last mapping wins");
  expectEq(synth.getCCMapping(CC_SUSTAIN), 0, "conflict frees the old control");
  synth.setCCMapping(CC_SOSTENUTO, 66);
  synth.setCCMapping(CC_SUSTAIN, 64);  // restore

  freshSynth();
  synth.setCCMapping(CC_ALL_NOTES_OFF, 0);
  noteOn(60, 100);
  renderSilently(0.05f);
  cc(123, 0);
  expectEq(synth.getNumNotesPlaying(), 1, "unmapped CC 123 ignored");
  uint8_t panic2[] = {0xb0, 120, 0};
  synth.processMidi(panic2, 3);
  synth.setCCMapping(CC_ALL_NOTES_OFF, 123);  // restore

  freshSynth();
  noteOn(60, 100);
  float bright = rmsAfter(0.4f);
  cc(74, 0);
  float dark = rmsAfter(0.4f);
  cc(74, 127);
  float open = rmsAfter(0.4f);
  noteOff(60);
  expect(dark < bright * 0.5f, "cutoff CC darkens the tone");
  expect(open > dark, "cutoff CC opens again");

  // CC 12/13 switch the compressor and the output stage (>= 64 = on,
  // like every switch CC)
  freshSynth();
  synth.setCompressor(true);
  synth.setOutputStage(true);
  cc(12, 0);
  expectEq(synth.getCompressor(), 0, "CC 12 switches the compressor off");
  cc(12, 64);
  expectEq(synth.getCompressor(), 1, "CC 12 >= 64 switches it on");
  cc(13, 0);
  expectEq(synth.getOutputStage(), 0, "CC 13 switches the output stage off");
  cc(13, 100);
  expectEq(synth.getOutputStage(), 1, "CC 13 >= 64 switches it on");
  // remapped like every control: CC_COMPRESSOR -> 30
  synth.setCCMapping(CC_COMPRESSOR, 30);
  cc(12, 0);
  expectEq(synth.getCompressor(), 1, "unmapped CC 12 does nothing");
  cc(30, 0);
  expectEq(synth.getCompressor(), 0, "remapped CC 30 switches the compressor");
  synth.setCCMapping(CC_COMPRESSOR, 12);  // restore
}

// ---------------------------------------------------------------------
// sysex tests (test_midi.py)
// ---------------------------------------------------------------------

static void testSysex(void) {
  testGroup("sysex");

  static uint8_t voice[156];
  static uint8_t expectVoice[156];

  freshSynth();
  const uint8_t *packed = bankData + 6;  // voice 0 of the test bank
  uint8_t dump[163];
  voiceDump(packed, dump);
  expectEq(synth.processMidi(dump, 163), 1, "voice bulk dump dispatched");
  expectEq(synth.getLastSysexStatus(), 100, "voice dump status 100");
  synth.getVoiceData(voice);
  expect(memcmp(voice + 145, packed + 118, 10) == 0,
         "patch name carried over");
  unpackVoice(packed, expectVoice);
  expect(memcmp(voice, expectVoice, 155) == 0,
         "VCED block arrived 1:1 in the voice data");

  freshSynth();
  uint8_t corrupt[163];
  memcpy(corrupt, dump, 163);
  corrupt[161] ^= 0x01;  // checksum error
  synth.processMidi(corrupt, 163);
  expectEq(synth.getLastSysexStatus(), -7, "bad checksum rejected (-7)");

  freshSynth();
  expectEq(synth.processMidi(bankData, sizeof(bankData)), 1,
           "bank bulk dump dispatched");
  expectEq(synth.getLastSysexStatus(), 200, "bank dump status 200");
  static uint8_t corruptBank[sizeof(bankData)];
  memcpy(corruptBank, bankData, sizeof(bankData));
  corruptBank[200] ^= 0x01;
  synth.processMidi(corruptBank, sizeof(corruptBank));
  expectEq(synth.getLastSysexStatus(), -10, "corrupt bank rejected (-10)");

  freshSynth();
  int messages = 0;
  for (uint16_t i = 0; i < 163; i += 7) {
    uint16_t len = (163 - i > 7) ? 7 : (163 - i);
    messages += synth.processMidi(dump + i, len);
  }
  expectEq(messages, 1, "chunked voice dump completes");
  expectEq(synth.getLastSysexStatus(), 100, "chunked voice dump status 100");

  freshSynth();
  const uint8_t foreign[] = {0xf0, 0x7e, 0x00, 0x09, 0x01, 0xf7};
  synth.processMidi(foreign, 6);
  expectEq(synth.getLastSysexStatus(), -2, "foreign vendor ignored (-2)");

  freshSynth();
  synth.getVoiceData(voice);
  static uint8_t before[156];
  memcpy(before, voice, 156);
  static uint8_t junk[2 + 5000 + 1];
  junk[0] = 0xf0;
  junk[1] = 0x43;
  memset(junk + 2, 0, 5000);
  junk[5002] = 0xf7;
  expectEq(synth.processMidi(junk, 5003), 1, "oversized sysex completes");
  expectEq(synth.getLastSysexStatus(), -12, "oversized sysex discarded (-12)");
  synth.getVoiceData(voice);
  expect(memcmp(voice, before, 156) == 0, "oversized sysex touched nothing");
  expectEq(noteOn(60, 100), 1, "parser works after the discard");
  renderSilently(0.05f);
  expectEq(synth.getNumNotesPlaying(), 1, "notes work after the discard");

  freshSynth();
  // the engine never resets the sysex status (it is only written at
  // sysex end), so on this long-lived instance the assertion is that
  // the abort leaves the status untouched - a fresh instance would
  // read 0 here (python fixture semantics)
  int16_t statusBefore = synth.getLastSysexStatus();
  const uint8_t openSyx[] = {0xf0, 0x43};
  expectEq(synth.processMidi(openSyx, 2), 0, "open sysex alone: 0 messages");
  expectEq(noteOn(60, 100), 1, "channel message aborts open sysex");
  renderSilently(0.05f);
  expectEq(synth.getNumNotesPlaying(), 1, "note on after abort plays");
  expectEq(synth.getLastSysexStatus(), statusBefore,
           "aborted sysex sets no status");

  freshSynth();
  const uint8_t paramChange[] = {0xf0, 0x43, 0x10, 0x01, 0x06, 12, 0xf7};
  synth.processMidi(paramChange, 7);
  expectEq(synth.getLastSysexStatus(), 300 + 134, "voice param change status");
  synth.getVoiceData(voice);
  expectEq(voice[134], 12, "voice parameter 134 (algorithm) set");

  freshSynth();
  const uint8_t badParam[] = {0xf0, 0x43, 0x00, 0x01, 0x06, 12, 0xf7};
  synth.processMidi(badParam, 7);
  expectEq(synth.getLastSysexStatus(), -3, "bulk sub-status rejected (-3)");

  freshSynth();
  const uint8_t paramClamp[] = {0xf0, 0x43, 0x10, 0x01, 0x7f, 99, 0xf7};
  synth.processMidi(paramClamp, 7);
  expectEq(synth.getLastSysexStatus(), 300 + 255, "param address clamps");
  synth.getVoiceData(voice);
  expectEq(voice[155], 99, "clamped write stays in the voice data");

  freshSynth();
  const uint8_t funcPb[] = {0xf0, 0x43, 0x10, 0x08, 0x41, 5, 0xf7};
  synth.processMidi(funcPb, 7);
  expectEq(synth.getLastSysexStatus(), 65, "function param 65 status");
  expectEq(synth.getPitchbendRange(), 5, "pitch bend range set by sysex");
  const uint8_t funcPorta[] = {0xf0, 0x43, 0x10, 0x08, 0x45, 42, 0xf7};
  synth.processMidi(funcPorta, 7);
  expectEq(synth.getLastSysexStatus(), 69, "function param 69 status");
  expectEq(synth.getPortamentoTime(), 42, "portamento time set by sysex");
  const uint8_t funcStep[] = {0xf0, 0x43, 0x10, 0x08, 0x42, 60, 0xf7};
  synth.processMidi(funcStep, 7);
  expectEq(synth.getPitchbendStep(), 12, "pitch bend step clamps to max");
  const uint8_t funcTune[] = {0xf0, 0x43, 0x10, 0x08, 0x40, 30, 0xf7};
  synth.processMidi(funcTune, 7);
  expectEq(synth.getMasterTune(), -20, "master tune 50 = center");

  freshSynth();
  const uint8_t funcUnknown[] = {0xf0, 0x43, 0x10, 0x08, 0x00, 99, 0xf7};
  synth.processMidi(funcUnknown, 7);
  expectEq(synth.getLastSysexStatus(), -4, "unknown function param (-4)");

  freshSynth();
  // load voice 7, then request it back the way an editor would
  const uint8_t *packed7 = bankData + 6 + 7 * 128;
  uint8_t dump7[163];
  voiceDump(packed7, dump7);
  synth.processMidi(dump7, 163);
  expectEq(synth.getLastSysexStatus(), 100, "voice 7 loaded for the request");
  synth.getVoiceData(voice);
  static uint8_t loaded7[156];
  memcpy(loaded7, voice, 156);
  const uint8_t request[] = {0xf0, 0x43, 0x2d, 0x00, 0xf7};
  expectEq(synth.processMidi(request, 5), 1, "dump request dispatched");
  expectEq(synth.getLastSysexStatus(), 500, "dump request status 500");
  static uint8_t answer[DEXED_MIDI_SYSEX_VOICE_DUMP];
  uint16_t answerLen = synth.getVoiceSysex(answer, sizeof(answer));
  expectEq(answerLen, 163, "answer is a complete VCED dump");
  expect(answer[0] == 0xf0 && answer[1] == 0x43 && answer[2] == 0x0d &&
             answer[3] == 0x00 && answer[4] == 0x01 && answer[5] == 0x1b &&
             answer[162] == 0xf7,
         "answer header matches the request");
  expect(answer[161] == syxChecksum(answer + 6, 155), "answer checksum ok");
  // round trip: the answer loads the same voice in a fresh state
  freshSynth();
  synth.processMidi(answer, 163);
  expectEq(synth.getLastSysexStatus(), 100, "answer round trips (status 100)");
  synth.getVoiceData(voice);
  expect(memcmp(voice, loaded7, 156) == 0, "round trip voice identical");

  freshSynth();
  const uint8_t reqBank[] = {0xf0, 0x43, 0x20, 0x09, 0xf7};
  synth.processMidi(reqBank, 5);
  expectEq(synth.getLastSysexStatus(), -14, "bank request rejected (-14)");
  const uint8_t reqAced[] = {0xf0, 0x43, 0x20, 0x05, 0xf7};
  synth.processMidi(reqAced, 5);
  expectEq(synth.getLastSysexStatus(), -13, "ACED request rejected (-13)");
  const uint8_t reqBulk[] = {0xf0, 0x43, 0x00, 0x00, 0xf7};
  synth.processMidi(reqBulk, 5);
  expectEq(synth.getLastSysexStatus(), -11, "bulk sub-request rejected (-11)");

  freshSynth();
  const uint8_t aced[] = {0xf0, 0x43, 0x00, 0x05, 0x20, 0x00, 0xf7};
  synth.processMidi(aced, 7);
  expectEq(synth.getLastSysexStatus(), -13, "ACED dump rejected (-13)");
}

// ---------------------------------------------------------------------
// unison tests (test_unison.py)
// ---------------------------------------------------------------------

// strike and return the peak level (int16 units)
static float strikePeak(float seconds, uint8_t pitch = 60, uint8_t vel = 100) {
  synth.keydown(pitch, vel);
  uint32_t n = renderInto(seconds);
  synth.keyup(pitch);
  return peakOf(testBuf, n);
}

static void testUnison(void) {
  testGroup("unison");

  freshSynth();
  synth.loadVoiceParameters(testSynLead);
  synth.getSamples(testSink, CHUNK);  // consume the pending refresh

  freshSynth();
  synth.setUnison(4);
  synth.keydown(60, 100);
  renderSilently(0.1f);
  expectEq(synth.getNumNotesPlaying(), 4, "unison 4 sounds as 4 voices");
  // SYN LEAD releases to its sustain level (never to zero), so the
  // voices are silenced explicitly for the count
  synth.notesOff();
  renderSilently(0.05f);
  expectEq(synth.getNumNotesPlaying(), 0, "notes off silences the stack");

  freshSynth();
  synth.setUnison(1);
  synth.keydown(60, 100);
  renderSilently(0.1f);
  expectEq(synth.getNumNotesPlaying(), 1, "unison 1 is one voice");
  synth.notesOff();
  renderSilently(0.05f);

  freshSynth();
  synth.setUnison(4);
  bool spreadOk = synth.getUnisonDetune(0) == -12 &&
                  synth.getUnisonDetune(1) == -4 &&
                  synth.getUnisonDetune(2) == 4 &&
                  synth.getUnisonDetune(3) == 12;
  expect(spreadOk, "unison 4 default spread -12/-4/+4/+12");
  synth.setUnison(2);
  spreadOk = synth.getUnisonDetune(0) == -8 && synth.getUnisonDetune(1) == 8;
  expect(spreadOk, "unison 2 default spread -8/+8");
  bool centered = true;
  for (uint8_t n = 2; n <= 16; n += n == 8 ? 8 : 2) {  // 2,4,6,8,16
    synth.setUnison(n);
    int8_t sum = 0;
    for (uint8_t i = 0; i < n; i++)
      sum += synth.getUnisonDetune(i);
    if (sum != 0)
      centered = false;
  }
  expect(centered, "default spreads are centered (sum of offsets 0)");

  freshSynth();
  synth.setUnison(3, (const int8_t[]){-10, 0, 10});
  expectEq(synth.getUnison(), 3, "custom detunes set");
  bool customOk = synth.getUnisonDetune(0) == -10 &&
                  synth.getUnisonDetune(1) == 0 &&
                  synth.getUnisonDetune(2) == 10;
  expect(customOk, "custom detunes carried over");
  synth.setUnisonDetune(0, 100);
  expectEq(synth.getUnisonDetune(0), 99, "detune clamps to +/-99");

  freshSynth();
  synth.setUnison(99);
  expectEq(synth.getUnison(), 16, "unison clamps to max notes");
  synth.keydown(60, 100);
  renderSilently(0.1f);
  expectEq(synth.getNumNotesPlaying(), 16, "clamped stack plays 16 voices");
  synth.notesOff();
  renderSilently(0.05f);

  freshSynth();
  synth.setUnison(1);
  float single = strikePeak(0.5f);
  renderSilently(0.3f);
  synth.setUnison(2);
  float two = strikePeak(0.5f);
  renderSilently(0.3f);
  Serial.print("        peak single ");
  Serial.print(single, 0);
  Serial.print(", unison 2 ");
  Serial.println(two, 0);
  expect(two > single * 1.25f, "unison 2 is clearly louder than one voice");
  expect(two <= single * 2.2f, "detuned voices beat, so not exactly 2x");

  freshSynth();
  synth.setUnison(1);
  single = strikePeak(0.4f);
  renderSilently(0.3f);
  synth.setUnison(2, (const int8_t[]){0, 0});
  float coherent = strikePeak(0.4f);
  renderSilently(0.3f);
  Serial.print("        peak single ");
  Serial.print(single, 0);
  Serial.print(", coherent double ");
  Serial.println(coherent, 0);
  expect(fabsf(coherent / single - 2.0f) < 0.5f,
         "coherent unison (detune 0) doubles the level");
}

// ---------------------------------------------------------------------
// waveform tests (test_waveforms.py)
// ---------------------------------------------------------------------

static const uint8_t TEST_CARRIER_OP = 5;  // OP1: the only audible
                                           // operator of the INIT VOICE

// strike and return the rendered length (audio in testBuf)
static uint32_t strikeWave(float seconds, uint8_t pitch = 60,
                           uint8_t vel = 100) {
  synth.keydown(pitch, vel);
  uint32_t n = renderInto(seconds);
  synth.keyup(pitch);
  return n;
}

static void testWaveforms(void) {
  testGroup("waveforms");

  // ---- API: round trip, clamping, custom tables ----
  freshSynth();
  synth.setWaveform(TEST_CARRIER_OP, 3);
  expectEq(synth.getWaveform(TEST_CARRIER_OP), 3, "waveform set/get");
  synth.setWaveform(TEST_CARRIER_OP, 99);
  expectEq(synth.getWaveform(TEST_CARRIER_OP), 0, "waveform 99 clamps to 0");
  synth.setWaveform(TEST_CARRIER_OP, 8);  // no table uploaded yet
  expectEq(synth.getWaveform(TEST_CARRIER_OP), 0,
           "custom shape 8 without a table falls back to 0");
  expectEq(synth.getWaveform(0), 0, "other operators stay untouched");

  freshSynth();
  synth.setCustomWave(TEST_CARRIER_OP, testSquareQ30);
  expectEq(synth.getWaveform(TEST_CARRIER_OP), 8, "table upload selects 8");
  synth.setWaveform(TEST_CARRIER_OP, 0);
  expectEq(synth.getWaveform(TEST_CARRIER_OP), 0, "waveform 0 selectable");
  synth.setWaveform(TEST_CARRIER_OP, 8);
  expectEq(synth.getWaveform(TEST_CARRIER_OP), 8, "8 selectable after upload");
  synth.clearCustomWave(TEST_CARRIER_OP);
  expectEq(synth.getWaveform(TEST_CARRIER_OP), 0, "clear removes the table");
  synth.setWaveform(TEST_CARRIER_OP, 8);
  expectEq(synth.getWaveform(TEST_CARRIER_OP), 0, "8 unselectable again");

  freshSynth();
  synth.setWaveform(TEST_CARRIER_OP, 6);
  synth.loadInitVoice();
  synth.getSamples(testSink, CHUNK);  // consume the pending refresh
  expectEq(synth.getWaveform(TEST_CARRIER_OP), 6,
           "waveform survives a voice load (global setting)");
  synth.setWaveform(TEST_CARRIER_OP, 0);

  // ---- audio identity: shapes 1..7 differ from the sine reference ----
  // (the reference buffer lives on the heap: on the ESP32 the static
  // .dram of the sketch is tight, while the runtime heap is large)
  freshSynth();
  uint32_t refLen = strikeWave(0.4f);
  int16_t *sineRef = new int16_t[TEST_BUF_SAMPLES];
  memcpy(sineRef, testBuf, refLen * sizeof(int16_t));
  bool allDiffer = true;
  for (uint8_t wf = 1; wf <= 7; wf++) {
    freshSynth();
    synth.setWaveform(TEST_CARRIER_OP, wf);
    uint32_t n = strikeWave(0.4f);
    if (n == refLen && memcmp(testBuf, sineRef, n * sizeof(int16_t)) == 0)
      allDiffer = false;
  }
  expect(allDiffer, "shapes 1..7 all render differently from sine");
  delete[] sineRef;

  // ---- shape 0 is bit-identical to the default sine path: two FRESH
  // engine instances (the same phase start), one without and one with
  // an explicit setWaveform(0) - like the python test, which builds a
  // fresh Dexed for both sides (the shared instance could not: its
  // operator phases carry the history of the previous checks)
  {
    TestDexed *d1 = new TestDexed(8, SR);
    TestDexed *d2 = new TestDexed(8, SR);
    d1->setEngineType(TEST_ENGINE_TYPE);
    d2->setEngineType(TEST_ENGINE_TYPE);
    static int16_t sink[CHUNK];
    d1->getSamples(sink, CHUNK);  // consume the init voice refresh
    d2->getSamples(sink, CHUNK);
    d2->setWaveform(TEST_CARRIER_OP, 0);
    // 69 full chunks (0.2 s) per instance, both into one heap buffer -
    // the render lengths are exact chunk multiples, so the two regions
    // do not overlap
    const uint32_t blocks = 69;
    int16_t *refAudio = new int16_t[2 * blocks * CHUNK];
    d1->keydown(60, 100);
    d2->keydown(60, 100);
    for (uint32_t i = 0; i < blocks; i++) {
      d1->getSamples(refAudio + i * CHUNK, CHUNK);
      d2->getSamples(refAudio + (blocks + i) * CHUNK, CHUNK);
    }
    d1->keyup(60);
    d2->keyup(60);
    expect(memcmp(refAudio, refAudio + blocks * CHUNK,
                  blocks * CHUNK * sizeof(int16_t)) == 0,
           "shape 0 is bit-identical to the default sine path");
    delete[] refAudio;
    delete d1;
    delete d2;
  }

  // ---- the even shape gates the second half of the period: its zero
  // crossing rate is half the sine's (one rising crossing per doubled
  // period) and its energy is 1/sqrt(2) of the sine's (the sine burst
  // sounds half the time at full amplitude). Both are deterministic,
  // unlike the perceived pitch (the FFT harmonic check lives in the
  // python suite)
  freshPitchSynth();
  synth.keydown(60, 100);
  float sineRms = rmsAfter(0.5f);
  synth.setWaveform(TEST_CARRIER_OP, 4);
  float evenRms = rmsAfter(0.5f);
  synth.keyup(60);
  expectNear(evenRms / sineRms, 0.707f, 0.1f,
             "even shape 4 renders at 1/sqrt(2) of the sine energy (gate)");

  // ---- engine smoke: every shape on every engine renders sane audio ----
  initSquareTable();
  const char *engineNames[3] = {"MSFA", "MKI", "OPL"};
  for (uint8_t engine = 0; engine < 3; engine++) {
    freshSynth();
    synth.setEngineType(engine);
    bool sane = true;
    char worst[48] = "";
    float worstPeak = 0.0f;
    for (uint8_t wf = 0; wf <= 8; wf++) {
      freshSynth();
      if (wf == 8)
        synth.setCustomWave(TEST_CARRIER_OP, testSquareQ30);
      else
        synth.setWaveform(TEST_CARRIER_OP, wf);
      uint32_t n = strikeWave(0.3f);
      float p = peakOf(testBuf, n);
      if (!(p > 10.0f && p < 32700.0f)) {
        sane = false;
        worstPeak = p;
        snprintf(worst, sizeof(worst), "shape %u", (unsigned)wf);
      }
    }
    if (sane) {
      char line[64];
      snprintf(line, sizeof(line), "all 9 shapes render sane on %s",
               engineNames[engine]);
      expect(true, line);
    } else {
      char line[96];
      snprintf(line, sizeof(line), "%s: shape %u peak %.0f out of range",
               engineNames[engine], (unsigned)0, worstPeak);
      (void)worst;
      expect(false, line);
    }
  }
  synth.setEngineType(TEST_ENGINE_TYPE);

  // ---- waveforms inside feedback chains stay finite and sane ----
  const uint8_t fbAlgorithms[2] = {3, 5};  // algo 4 (fb on OP6) / 6 (OP5)
  for (uint8_t a = 0; a < 2; a++) {
    freshSynth();
    synth.setAlgorithm(fbAlgorithms[a]);
    synth.setFeedback(3);
    for (uint8_t op = 0; op < 6; op++) {
      synth.setOPOutputLevel(op, 70);
      synth.setWaveform(op, 4);  // even shape everywhere
    }
    synth.doRefreshVoice();
    synth.getSamples(testSink, CHUNK);
    uint32_t n = strikeWave(0.4f);
    float p = peakOf(testBuf, n);
    bool sane = p > 10.0f && p < 32700.0f;
    // and the custom path through the same feedback chains
    for (uint8_t op = 0; op < 6; op++)
      synth.setCustomWave(op, testSquareQ30);
    n = strikeWave(0.4f);
    float pCustom = peakOf(testBuf, n);
    sane = sane && pCustom > 10.0f && pCustom < 32700.0f;
    char line[64];
    snprintf(line, sizeof(line), "feedback chain (algo %u) with waveforms sane",
             (unsigned)(fbAlgorithms[a] + 1));
    expect(sane, line);
  }
}

// ---------------------------------------------------------------------
// pitch / controller tests (test_controllers.py) - measured via the
// zero crossings of the INIT VOICE (single sine, flat sustain)
// ---------------------------------------------------------------------

static void testPitch(void) {
  testGroup("pitch");

  // ---- transpose: shifts new notes, not running ones ----
  freshPitchSynth();
  synth.keydown(60, 100);
  float base = freqAfter(0.5f);
  synth.keyup(60);
  renderSilently(0.05f);
  synth.setTranspose(36);  // +12 semitones
  synth.keydown(60, 100);
  float up = freqAfter(0.5f);
  synth.keyup(60);
  renderSilently(0.05f);
  synth.setTranspose(12);  // -12 semitones
  synth.keydown(60, 100);
  float down = freqAfter(0.5f);
  synth.keyup(60);
  renderSilently(0.05f);
  expectNear(centsBetween(base, up), 1200.0f, 40.0f,
             "transpose +12 shifts new notes one octave up");
  expectNear(centsBetween(base, down), -1200.0f, 40.0f,
             "transpose -12 shifts new notes one octave down");

  freshPitchSynth();
  synth.keydown(60, 100);
  base = freqAfter(0.4f);
  synth.setTranspose(36);
  float running = freqAfter(0.5f);
  expect(fabsf(centsBetween(base, running)) < 25.0f,
         "transpose does not shift a running note");
  synth.keyup(60);
  renderSilently(0.05f);

  // ---- master tune (applies to the running note) ----
  freshPitchSynth();
  synth.keydown(60, 100);
  base = freqAfter(0.4f);
  synth.setMasterTune(50);  // the engine maps +50 to one semitone
  float tuneUp = freqAfter(0.5f);
  expectNear(centsBetween(base, tuneUp), 100.0f, 25.0f,
             "master tune +50 shifts up one semitone");
  synth.setMasterTune(-50);
  float tuneDown = freqAfter(0.5f);
  expectNear(centsBetween(base, tuneDown), -100.0f, 25.0f,
             "master tune -50 shifts down one semitone");
  synth.setMasterTune(0);
  float tuneBack = freqAfter(0.5f);
  expect(fabsf(centsBetween(base, tuneBack)) < 25.0f,
         "master tune 0 is neutral");
  synth.keyup(60);
  renderSilently(0.05f);

  // ---- pitch bend: range and direction (applies live) ----
  freshPitchSynth();
  synth.setPitchbendRange(2);
  synth.keydown(60, 100);
  base = freqAfter(0.4f);
  synth.setPitchbend((int16_t)8191);
  float bendUp = freqAfter(0.5f);
  expectNear(centsBetween(base, bendUp), 200.0f, 25.0f,
             "bend +8191 (range 2) is +200 cents");
  synth.setPitchbend((int16_t)-8192);
  float bendDown = freqAfter(0.5f);
  expectNear(centsBetween(base, bendDown), -200.0f, 25.0f,
             "bend -8192 (range 2) is -200 cents");
  synth.setPitchbend((int16_t)0);
  float bendMid = freqAfter(0.5f);
  expect(fabsf(centsBetween(base, bendMid)) < 25.0f,
         "bend 0 is the center");

  // range 12: full up is one octave
  synth.setPitchbendRange(12);
  base = freqAfter(0.4f);
  synth.setPitchbend((int16_t)8191);
  float bendOct = freqAfter(0.5f);
  expectNear(centsBetween(base, bendOct), 1200.0f, 40.0f,
             "bend range 12: full up is one octave");

  // bend step: the pitch jumps in semitones instead of gliding
  synth.setPitchbendStep(12);
  synth.setPitchbend((int16_t)4095);  // half range: truncates to 0 semitones
  float stepped = freqAfter(0.5f);
  expect(fabsf(centsBetween(base, stepped)) < 25.0f,
         "bend step 12 truncates the half range bend");
  synth.setPitchbend((int16_t)8191);
  float full = freqAfter(0.5f);
  expectNear(centsBetween(base, full), 1200.0f, 40.0f,
             "bend step 12: full range is one octave");
  synth.setPitchbendStep(0);
  synth.setPitchbend((int16_t)4095);
  float cont = freqAfter(0.5f);
  expectNear(centsBetween(base, cont), 600.0f, 40.0f,
             "continuous again: the same bend lands at ~+6 st");
  synth.keyup(60);
  renderSilently(0.05f);

  // ---- pitch bend round trip / clamping (state only) ----
  freshPitchSynth();
  synth.setPitchbendRange(7);
  expectEq(synth.getPitchbendRange(), 7, "bend range round trip");
  synth.setPitchbendStep(3);
  expectEq(synth.getPitchbendStep(), 3, "bend step round trip");
  synth.setPitchbend((int16_t)6000);
  expectEq(synth.getPitchbend(), 6000, "bend round trip +6000");
  synth.setPitchbend((int16_t)-6000);
  expectEq(synth.getPitchbend(), -6000, "bend round trip -6000");
  synth.setPitchbend((int16_t)0);
  expectEq(synth.getPitchbend(), 0, "bend round trip center");
  synth.setPitchbend((int16_t)20000);
  expectEq(synth.getPitchbend(), 8191, "bend clamps to +8191");
  synth.setPitchbend((int16_t)-20000);
  expectEq(synth.getPitchbend(), -8192, "bend clamps to -8192");
  synth.setPitchbend((int16_t)0);

  // ---- mono mode: legato instead of polyphony ----
  freshSynth();
  synth.setMonoMode(true);
  noteOn(60, 100);
  renderSilently(0.1f);
  noteOn(64, 100);
  renderSilently(0.1f);
  expectEq(synth.getNumNotesPlaying(), 1,
           "mono mode: two keydowns keep one voice (legato)");
  noteOff(64);
  renderSilently(0.05f);
  expectEq(synth.getNumNotesPlaying(), 1,
           "mono keyup falls back to the held note");
  noteOff(60);
  renderSilently(0.05f);
  expectEq(synth.getNumNotesPlaying(), 0, "last keyup silences mono");
  synth.setMonoMode(false);
  noteOn(60, 100);
  noteOn(64, 100);
  renderSilently(0.1f);
  expectEq(synth.getNumNotesPlaying(), 2, "poly mode again: two voices");
  synth.panic();

  // ---- mod wheel -> pitch target: vibrato ----
  freshPitchSynth();
  synth.setMWController(99, 1, 0);  // mod wheel -> pitch
  synth.setModWheel(0);
  synth.ControllersRefresh();
  synth.keydown(60, 100);
  float stable[5];
  for (int i = 0; i < 5; i++)
    stable[i] = freqAfter(0.2f);
  float stableMin = stable[0], stableMax = stable[0];
  for (int i = 1; i < 5; i++) {
    if (stable[i] < stableMin) stableMin = stable[i];
    if (stable[i] > stableMax) stableMax = stable[i];
  }
  float stableSpread = stableMax > 0 ? centsBetween(stableMin, stableMax) : 0.0f;

  synth.setModWheel(127);
  synth.ControllersRefresh();
  float wob[6];
  float wobMin = 1e9f, wobMax = 0.0f;
  for (int i = 0; i < 6; i++) {
    wob[i] = freqAfter(0.2f);
    if (wob[i] < wobMin) wobMin = wob[i];
    if (wob[i] > wobMax) wobMax = wob[i];
  }
  float wobSpread = centsBetween(wobMin, wobMax);
  synth.keyup(60);
  Serial.print("        pitch spread: wheel 0 ");
  Serial.print(stableSpread, 0);
  Serial.print(" cents, wheel 127 ");
  Serial.print(wobSpread, 0);
  Serial.println(" cents");
  expect(wobSpread > stableSpread * 3.0f && wobSpread > 30.0f,
         "mod wheel -> pitch: vibrato wobbles the pitch");

  // ---- mod wheel -> amp target: tremolo (with carrier AMS enabled) ----
  freshPitchSynth();
  synth.setMWController(99, 2, 0);  // mod wheel -> amp
  synth.setVoiceDataElement(119, 3);  // op1 amp mod sensitivity
  synth.setVoiceDataElement(14, 3);   // op6 amp mod sensitivity
  synth.doRefreshVoice();
  synth.getSamples(testSink, CHUNK);
  synth.keydown(60, 100);
  synth.setModWheel(0);
  synth.ControllersRefresh();
  float flat = rmsAfter(1.0f);
  synth.setModWheel(127);
  synth.ControllersRefresh();
  float trem = rmsAfter(1.0f);
  synth.keyup(60);
  // the tremolo oscillates the level: its rms is below the flat level
  // (sinusoidal amplitude modulation reduces the rms) and clearly
  // audible, while the wheel 0 level is the reference
  expect(trem < flat * 0.95f,
         "mod wheel -> amp: tremolo lowers the average level");
  expect(trem > 10.0f, "tremolo still sounds");

  // ---- aftertouch -> amp target ----
  freshPitchSynth();
  synth.setATController(99, 2, 0);  // aftertouch -> amp
  synth.setVoiceDataElement(119, 3);
  synth.setVoiceDataElement(14, 3);
  synth.doRefreshVoice();
  synth.getSamples(testSink, CHUNK);
  synth.keydown(60, 100);
  synth.setAftertouch(0);
  synth.ControllersRefresh();
  float atFlat = rmsAfter(1.0f);
  synth.setAftertouch(127);
  synth.ControllersRefresh();
  float atTrem = rmsAfter(1.0f);
  synth.keyup(60);
  expect(atTrem < atFlat * 0.95f,
         "aftertouch -> amp: depth lowers the average level");
}

// ---------------------------------------------------------------------
// SDEX function parameters: group 3 parameter changes, the function
// state dump and the custom wave upload (python/tests/test_midi.py,
// see docs/FORMATS.md)
// ---------------------------------------------------------------------

// F0 43 1n gg pp vv F7 with group 3 in the group byte
static uint16_t sdexParamMessage(uint16_t param, uint8_t value,
                                 uint8_t* msg) {
  msg[0] = 0xf0;
  msg[1] = 0x43;
  msg[2] = 0x10;
  msg[3] = (uint8_t)((3 << 2) | (param >> 7));
  msg[4] = param & 0x7f;
  msg[5] = value;
  msg[6] = 0xf7;
  return 7;
}

static void testSdexFunctions(void) {
  testGroup("sdex function");

  // ---- group 3 parameter changes ----
  freshSynth();
  uint8_t msg[8];
  sdexParamMessage(SDEX_FUNC_ENGINE_TYPE, 1, msg);
  synth.processMidi(msg, 7);
  expectEq(synth.getLastSysexStatus(), 700, "engine type param status 700");
  expectEq(synth.getEngineType(), 1, "engine type param sets MKI");
  sdexParamMessage(SDEX_FUNC_OUTPUT_STAGE, 0, msg);
  synth.processMidi(msg, 7);
  expectEq(synth.getOutputStage(), 0, "output stage param");
  sdexParamMessage(SDEX_FUNC_COMPRESSOR, 0, msg);
  synth.processMidi(msg, 7);
  expectEq(synth.getCompressor(), 0, "compressor param");
  sdexParamMessage(SDEX_FUNC_COMP_PRE_GAIN, 84, msg);
  synth.processMidi(msg, 7);
  expect(synth.getCompressorPreGain_dB() > 20.9f,
         "pre-gain param 84 = 21 dB");
  sdexParamMessage(SDEX_FUNC_WAVEFORM_OP + 5, 4, msg);
  synth.processMidi(msg, 7);
  expectEq(synth.getWaveform(5), 4, "waveform param sets OP1");
  sdexParamMessage(SDEX_FUNC_UNISON_VOICES, 8, msg);
  synth.processMidi(msg, 7);
  expectEq(synth.getUnison(), 8, "unison voices param");
  sdexParamMessage(SDEX_FUNC_UNISON_DETUNE, 100, msg);
  synth.processMidi(msg, 7);
  expectEq(synth.getUnisonDetune(0), 37, "unison detune param (+37 cents)");
  sdexParamMessage(SDEX_FUNC_GAIN, 75, msg);
  synth.processMidi(msg, 7);
  expect(synth.getGain() > 0.74f && synth.getGain() < 0.76f,
         "gain param 75 = 0.75");

  // values are clamped, not rejected
  freshSynth();
  sdexParamMessage(SDEX_FUNC_ENGINE_TYPE, 7, msg);
  synth.processMidi(msg, 7);
  expectEq(synth.getEngineType(), 2, "engine type clamps to OPL");
  sdexParamMessage(SDEX_FUNC_UNISON_VOICES, 99, msg);
  synth.processMidi(msg, 7);
  expectEq(synth.getUnison(), 16, "unison clamps to max notes");

  // unknown parameters are rejected
  freshSynth();
  sdexParamMessage(9, 5, msg);
  synth.processMidi(msg, 7);
  expectEq(synth.getLastSysexStatus(), -17, "unknown function param (-17)");
  sdexParamMessage(39, 5, msg);
  synth.processMidi(msg, 7);
  expectEq(synth.getLastSysexStatus(), -17, "param beyond the table (-17)");

  // the pitch bend range and mono priority params added later
  freshSynth();
  sdexParamMessage(SDEX_FUNC_PB_RANGE_UP, 7, msg);
  synth.processMidi(msg, 7);
  expectEq(synth.getLastSysexStatus(), 700 + SDEX_FUNC_PB_RANGE_UP,
           "pitch bend range up param status 736");
  expectEq(synth.getPitchbendRangeUp(), 7, "pitch bend range up param set");
  sdexParamMessage(SDEX_FUNC_PB_RANGE_DN, 3, msg);
  synth.processMidi(msg, 7);
  expectEq(synth.getLastSysexStatus(), 700 + SDEX_FUNC_PB_RANGE_DN,
           "pitch bend range dn param status 737");
  expectEq(synth.getPitchbendRangeDn(), 3, "pitch bend range dn param set");
  sdexParamMessage(SDEX_FUNC_MONO_PRIORITY, 2, msg);
  synth.processMidi(msg, 7);
  expectEq(synth.getLastSysexStatus(), 700 + SDEX_FUNC_MONO_PRIORITY,
           "mono priority param status 738");
  expectEq(synth.getMonoPriority(), 2, "mono priority param set");

  // ---- function state dump: request, answer, round trip ----
  freshSynth();
  sdexParamMessage(SDEX_FUNC_ENGINE_TYPE, 2, msg);
  synth.processMidi(msg, 7);
  sdexParamMessage(SDEX_FUNC_WAVEFORM_OP + 5, 6, msg);
  synth.processMidi(msg, 7);
  sdexParamMessage(SDEX_FUNC_UNISON_VOICES, 4, msg);
  synth.processMidi(msg, 7);

  const uint8_t request[] = {0xf0, 0x43, 0x20, 0x7d, 0xf7};
  synth.processMidi(request, 5);
  expectEq(synth.getLastSysexStatus(), 501,
           "function state dump request status 501");

  static uint8_t state[DEXED_MIDI_SYSEX_FUNCTION_STATE];
  int16_t stateLen = synth.getFunctionStateSysex(state, sizeof(state));
  expectEq(stateLen, DEXED_MIDI_SYSEX_FUNCTION_STATE,
           "function state dump length 86");
  expect(state[6] == 4 && state[7] == 38,
         "function state dump: type 4, 38 parameters");

  // feed the dump into a fresh instance: the state mirrors
  freshSynth();
  expectEq(synth.processMidi(state, stateLen), 1,
           "function state dump dispatches as one message");
  expectEq(synth.getLastSysexStatus(), 620, "function state applied (620)");
  expectEq(synth.getEngineType(), 2, "state dump mirrors the engine type");
  expectEq(synth.getWaveform(5), 6, "state dump mirrors the waveform");
  expectEq(synth.getUnison(), 4, "state dump mirrors the unison count");
  // byte-stable round trip
  static uint8_t state2[DEXED_MIDI_SYSEX_FUNCTION_STATE];
  int16_t state2Len = synth.getFunctionStateSysex(state2, sizeof(state2));
  expect(state2Len == stateLen && memcmp(state, state2, stateLen) == 0,
         "function state round trip is byte-stable");

  // checksum error
  static uint8_t corrupt[DEXED_MIDI_SYSEX_FUNCTION_STATE];
  memcpy(corrupt, state, stateLen);
  corrupt[stateLen - 2] ^= 0x01;
  synth.processMidi(corrupt, stateLen);
  expectEq(synth.getLastSysexStatus(), -16, "function state checksum (-16)");

  // ---- custom wave upload: 256 Q30 points as 5 x 7-bit groups ----
  initSquareTable();
  {
    // F0 43 0n 7D <len> <type=3> <op> <1280 bytes> <cs> F7 = 1289 bytes
    static uint8_t upload[2 + 1280];
    upload[0] = 3;  // message type
    upload[1] = 5;  // operator 5 (OP1)
    for (uint16_t p = 0; p < 256; p++) {
      int32_t v = testSquareQ30[p];
      uint8_t* b = upload + 2 + p * 5;
      b[0] = v & 0x7f;
      b[1] = (v >> 7) & 0x7f;
      b[2] = (v >> 14) & 0x7f;
      b[3] = (v >> 21) & 0x7f;
      b[4] = (v >> 28) & 0x0f;
    }
    static uint8_t waveMsg[4 + 2 + sizeof(upload) + 2];
    uint16_t n = 0;
    waveMsg[n++] = 0xf0;
    waveMsg[n++] = 0x43;
    waveMsg[n++] = 0x00;
    waveMsg[n++] = DEXED_SDEX_FORMAT;
    waveMsg[n++] = (uint8_t)(sizeof(upload) >> 7);  // byte count 1282
    waveMsg[n++] = (uint8_t)(sizeof(upload) & 0x7f);
    memcpy(waveMsg + n, upload, sizeof(upload));
    n += sizeof(upload);
    uint8_t cs = 0;
    for (uint16_t i = 0; i < sizeof(upload); i++)
      cs -= upload[i];
    waveMsg[n++] = cs & 0x7f;
    waveMsg[n++] = 0xf7;

    freshSynth();
    expectEq(synth.processMidi(waveMsg, n), 1,
             "custom wave upload dispatches as one message");
    expectEq(synth.getLastSysexStatus(), 610,
             "custom wave upload status 610");
    expectEq(synth.getWaveform(5), 8,
             "custom wave upload selects waveform 8");
    // the uploaded square is clearly louder than the sine
    synth.keydown(60, 100);
    float squareRms = rmsAfter(0.3f);
    synth.keyup(60);
    renderSilently(0.2f);
    synth.setWaveform(5, 0);
    synth.keydown(60, 100);
    float sineRms = rmsAfter(0.3f);
    synth.keyup(60);
    expect(squareRms > sineRms * 1.3f,
           "uploaded square sounds louder than the sine");

    // a bad operator byte is rejected (mutate the operator byte inside
    // waveMsg and fix the checksum over the waveMsg payload)
    waveMsg[7] = 6;
    uint8_t cs2 = 0;
    for (uint16_t i = 0; i < sizeof(upload); i++)
      cs2 -= waveMsg[6 + i];
    waveMsg[6 + sizeof(upload)] = cs2 & 0x7f;
    synth.processMidi(waveMsg, n);
    expectEq(synth.getLastSysexStatus(), -15,
             "custom wave with a bad operator rejected (-15)");
  }

  // ---- SDEX voice extension v2: the waveforms travel with the voice ----
  freshSynth();
  for (uint8_t op = 0; op < 6; op++)
    synth.setWaveform(op, op + 1);  // different shape per operator
  synth.setVoiceDataElement(155, 0x15);
  static uint8_t ext[DEXED_MIDI_SYSEX_VOICE_EXTRA];
  int16_t extLen = synth.getVoiceExtraSysex(ext, sizeof(ext));
  expectEq(extLen, DEXED_MIDI_SYSEX_VOICE_EXTRA,
           "voice extension v2 length 16");
  expect(ext[6] == DEXED_SDEX_MSG_VOICE_EXT_V2,
         "voice extension v2 message type");

  freshSynth();
  synth.processMidi(ext, extLen);
  expectEq(synth.getLastSysexStatus(), 600, "voice extension v2 status 600");
  bool wfOk = true;
  for (uint8_t op = 0; op < 6; op++)
    if (synth.getWaveform(op) != op + 1)
      wfOk = false;
  expect(wfOk, "voice extension v2 applies the waveforms");
  expectEq(synth.getVoiceDataElement(155), 0x15,
           "voice extension v2 applies the operator enable");

  // the v1 block (operator enable only) is still accepted
  {
    const uint8_t payload[] = {0x01, 0x0A, 0x00};
    uint8_t v1[11];
    v1[0] = 0xf0;
    v1[1] = 0x43;
    v1[2] = 0x00;
    v1[3] = DEXED_SDEX_FORMAT;
    v1[4] = 0x00;
    v1[5] = 0x03;
    memcpy(v1 + 6, payload, 3);
    uint8_t cs = 0;
    for (int i = 0; i < 3; i++)
      cs -= payload[i];
    v1[9] = cs & 0x7f;
    v1[10] = 0xf7;
    synth.processMidi(v1, 11);
    expectEq(synth.getLastSysexStatus(), 600, "v1 block still status 600");
    expectEq(synth.getVoiceDataElement(155), 0x0A,
             "v1 block applies the operator enable");
    expectEq(synth.getWaveform(0), 1,
             "v1 block leaves the waveforms untouched");
  }
}

// ---------------------------------------------------------------------
// portamento glide tests (test_controllers.py, mono fixture)
// ---------------------------------------------------------------------

static void testPortamento(void) {
  testGroup("portamento");

  freshSynth();
  synth.setMonoMode(true);
  synth.setPortamento(0, 0, 0);  // off
  noteOn(60, 100);
  renderSilently(0.3f);
  noteOn(64, 100);
  float immediate = rmsAfter(0.15f);
  expect(immediate > 100.0f, "portamento off: new note sounds");
  noteOff(64);
  noteOff(60);
  renderSilently(0.4f);

  // glide between far notes: with time scaling (40) the tone sweeps,
  // with off it does not - measurable as pitch energy at the target
  // vs. below. The python test verifies via f0; here the state plus
  // the audible sweep is checked through the portamento time getters.
  synth.setPortamento(1, 0, 40);
  expectEq(synth.getPortamentoTime(), 40, "glide time set");
  expectEq(synth.getPortamentoMode(), 1, "glide enabled");
  noteOn(60, 100);
  renderSilently(0.3f);
  noteOn(72, 100);
  float glide = rmsAfter(0.15f);
  expect(glide > 100.0f, "portamento glide sounds");
  noteOff(72);
  noteOff(60);
  renderSilently(0.4f);

  // glissando quantizes the glide to semitones (state only - the f0
  // grid check lives in the python suite, needs an FFT)
  synth.setPortamento(1, 1, 40);
  expectEq(synth.getPortamentoGlissando(), 1, "glissando enabled");
  synth.setPortamento(0, 0, 0);
  expectEq(synth.getPortamentoMode(), 0, "portamento off again");
  synth.setMonoMode(false);
}

// ---------------------------------------------------------------------
// fx default tests (test_fx.py)
// ---------------------------------------------------------------------

static void testFx(void) {
  testGroup("fx");

  // a fresh engine instance, exactly like the python fixture (fresh
  // Dexed per test): the wall onset peak depends on the operator phase
  // history of the voices, and the main synth has played ~100 notes by
  // the time this group runs
  static TestDexed *fx = new TestDexed(16, SR);
  fx->setEngineType(TEST_ENGINE_TYPE);  // MSFA, like the python fixture

  expectEq(fx->getCompressor(), 1, "compressor on by default");
  expectEq(fx->getOutputStage(), 1, "output stage on by default");
  expect(fx->getCompressorPreGain_dB() > 10.0f &&
             fx->getCompressorPreGain_dB() < 11.0f,
         "compressor pre-gain default 10.5 dB");
  expect(fx->getCompressorThresh_dBFS() > -21.0f &&
             fx->getCompressorThresh_dBFS() < -19.0f,
         "compressor threshold default -20 dBFS");
  expect(fx->getCompressionRatio() > 7.9f && fx->getCompressionRatio() < 8.1f,
         "compressor ratio default 8:1");

  // limiter loudness: the 16 voice wall is lifted clearly above the
  // raw engine mix but does not hammer the int16 ceiling
  fx->loadVoiceParameters(testFmPiano);
  static int16_t refresh[CHUNK];
  fx->getSamples(refresh, CHUNK);  // consume the pending voice refresh

  for (uint8_t p = 36; p < 84; p++)
    fx->keydown(p, 127);
  uint32_t n = 0;
  while (n < TEST_BUF_SAMPLES) {
    uint16_t c = (TEST_BUF_SAMPLES - n > CHUNK) ? CHUNK
                                                : (uint16_t)(TEST_BUF_SAMPLES - n);
    fx->getSamples(testBuf + n, c);
    n += c;
  }
  float loudPeak = peakOf(testBuf, n);
  int sat = 0;
  for (uint32_t i = 0; i < n; i++)
    if (testBuf[i] >= 32767 || testBuf[i] <= -32768)
      sat++;
  for (uint8_t p = 36; p < 84; p++)
    fx->keyup(p);
  for (int i = 0; i < 103; i++)  // 0.3 s settle, like the python test
    fx->getSamples(refresh, CHUNK);

  fx->setCompressor(false);
  for (uint8_t p = 36; p < 84; p++)
    fx->keydown(p, 127);
  n = 0;
  while (n < TEST_BUF_SAMPLES) {
    uint16_t c = (TEST_BUF_SAMPLES - n > CHUNK) ? CHUNK
                                                : (uint16_t)(TEST_BUF_SAMPLES - n);
    fx->getSamples(testBuf + n, c);
    n += c;
  }
  float rawPeak = peakOf(testBuf, n);
  for (uint8_t p = 36; p < 84; p++)
    fx->keyup(p);

  // the pre-gain lifts quiet playing far above its raw level - the
  // limiter only curbs loud material like the wall above (the phase
  // transfer of the scored voice stealing keeps the wall onset below
  // the raw phase-coherent peak, so the wall itself is not a lift
  // reference)
  fx->keydown(60, 40);
  n = 0;
  while (n < TEST_BUF_SAMPLES) {
    uint16_t c = (TEST_BUF_SAMPLES - n > CHUNK) ? CHUNK
                                                : (uint16_t)(TEST_BUF_SAMPLES - n);
    fx->getSamples(testBuf + n, c);
    n += c;
  }
  float quietFx = peakOf(testBuf, n);
  fx->keyup(60);
  for (int i = 0; i < 103; i++)  // 0.3 s settle
    fx->getSamples(refresh, CHUNK);
  fx->setCompressor(false);
  fx->keydown(60, 40);
  n = 0;
  while (n < TEST_BUF_SAMPLES) {
    uint16_t c = (TEST_BUF_SAMPLES - n > CHUNK) ? CHUNK
                                                : (uint16_t)(TEST_BUF_SAMPLES - n);
    fx->getSamples(testBuf + n, c);
    n += c;
  }
  float quietRaw = peakOf(testBuf, n);
  fx->keyup(60);

  Serial.print("        wall peak with fx ");
  Serial.print(loudPeak, 0);
  Serial.print(", raw ");
  Serial.print(rawPeak, 0);
  Serial.print(", saturated ");
  Serial.println(sat);
  Serial.print("        vel 40 note with fx ");
  Serial.print(quietFx, 0);
  Serial.print(", raw ");
  Serial.println(quietRaw, 0);

  expect(loudPeak > 16000.0f && loudPeak <= 32700.0f,
         "wall limited loud, below the ceiling");
  expectEq(sat, 0, "ceiling never hammered");
  expect(quietFx > 1.5f * quietRaw,
         "pre-gain lifts quiet playing above the raw level");
}

// ---------------------------------------------------------------------
// run everything once, print the summary
// ---------------------------------------------------------------------

static void runSynthDexedTests(void) {
  testBuf = new int16_t[TEST_BUF_SAMPLES];
  synth.setEngineType(TEST_ENGINE_TYPE);  // MSFA, like the python suite
  initSquareTable();

  Serial.println();
  Serial.println("Synth_Dexed hardware test suite");
  Serial.println("(mirror of python/tests/, see README.md)");

  testMidi();
  testSysex();
  testSdexFunctions();
  testUnison();
  testWaveforms();
  testPitch();
  testPortamento();
  testFx();

  Serial.println();
  Serial.print("RESULT: ");
  Serial.print(testsRun - testsFailed);
  Serial.print(" of ");
  Serial.print(testsRun);
  Serial.print(" passed");
  if (testsFailed == 0) {
    Serial.println("  - ALL OK");
  } else {
    Serial.println();
    Serial.println("  - FAILURES PRESENT");
    Serial.print(failedCount);
    Serial.println(" failed check(s):");
    for (uint16_t i = 0; i < failedCount; i++) {
      Serial.print("  - ");
      Serial.println(failedNames[i]);
    }
  }
  Serial.println("(idle now - reset the board to run the suite again)");
}

#endif  // SYNTH_DEXED_TEST_H
