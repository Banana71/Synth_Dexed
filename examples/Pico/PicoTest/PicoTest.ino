/*

  PicoTest.ino — Synth_Dexed on a Raspberry Pi Pico / Pico 2:
  hardware test suite, mirroring the Python binding tests.

  This sketch re-implements a representative subset of the pytest
  suite (python/tests/) as a self-checking firmware run. No MIDI DIN
  wiring and no DAC needed - everything goes through the engine API
  and the int16 audio the sketch renders itself. The results are
  printed over USB serial (115200 baud) as a PASS/FAIL list with a
  summary line at the end.

  Groups (from the Python tests):
    midi       - note on/off, velocity 0, running status, split
                 buffers, realtime bytes, stray data, channel filter,
                 CC reach, CC remapping + conflicts, cutoff CC
    sysex      - voice bulk load + checksum reject, bank dump
                 validation, chunked streaming, foreign vendor,
                 oversized discard, open-SysEx abort, parameter
                 changes, dump request + round trip, DX7II rejections
    portamento - mode switching through CC 5/65
    fx         - output stage + compressor defaults, limiter keeps
                 full velocity walls away from the ceiling

  Audio measurements (rms/peak in int16 units) use the same
  conventions as the Python tests (int16 rendered audio, thresholds
  on the int16 scale). The compressor is switched off for the linear
  engine assertions, exactly like the Python fixtures do.

  Works on the RP2040 (Pico) and RP2350 (Pico 2) - select the board
  in platformio.ini. Flashing: see README.md.

  GPL v3 (like the Dexed engine this example drives).
*/

#include <Arduino.h>
#include <dexed.h>

// ---------------------------------------------------------------------
// The engine under test, with getSamples() exposed like the Python
// binding does it (the tests render audio directly)
// ---------------------------------------------------------------------

class DexedPico : public Dexed {
 public:
  DexedPico(uint8_t maxnotes, uint32_t rate) : Dexed(maxnotes, rate) {}
  using Dexed::getSamples;
};

static DexedPico synth(16, 44100);
static const uint32_t SR = 44100;
static const uint16_t CHUNK = 128;

// the python binding defaults to the MSFA engine in its constructor -
// the tests (and their level expectations) are calibrated on it, while
// the raw Dexed constructor defaults to MKI
#define ENGINE_TYPE 0  // MSFA

// ---------------------------------------------------------------------
// Test framework: tiny PASS/FAIL harness over the serial console
// ---------------------------------------------------------------------

static uint16_t testsRun = 0;
static uint16_t testsFailed = 0;
static const char *failedNames[48];
static uint16_t failedCount = 0;

static void group(const char *name) {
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

// ---------------------------------------------------------------------
// Rendering / measurement helpers (Python test conventions: the float
// render is int16/32768, measurements are int16 units)
// ---------------------------------------------------------------------

static int16_t sink[2048];

static void renderSilently(float seconds) {
  // render audio and throw it away (state advancing between checks)
  uint32_t n = (uint32_t)(seconds * SR);
  uint32_t done = 0;
  while (done < n) {
    uint16_t c = (n - done > 1024) ? 1024 : (uint16_t)(n - done);
    synth.getSamples(sink, c);
    done += c;
  }
}

static void renderSilent(uint16_t n) {
  synth.getSamples(sink, n);
}

// render 'seconds' of audio into buf (int16, max 0.5 s), return length
static uint32_t renderInto(float seconds, int16_t *buf, uint32_t capSamples) {
  uint32_t n = (uint32_t)(seconds * SR);
  if (n > capSamples)
    n = capSamples;
  uint32_t done = 0;
  while (done < n) {
    uint16_t c = (n - done > CHUNK) ? CHUNK : (uint16_t)(n - done);
    synth.getSamples(buf + done, c);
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

static float rmsAfter(float seconds) {
  // measure the rms of 'seconds' of audio, rendering on the fly
  static int16_t buf[SR / 2 + CHUNK];
  uint32_t n = (uint32_t)(seconds * SR);
  if (n > SR / 2)
    n = SR / 2;
  n = renderInto((float)n / SR, buf, SR / 2);
  return rmsOf(buf, n);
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
// fresh state between checks: all sound off + compressor off (the
// linear engine assertions, like the python fixtures). No MIDI bytes
// here: a CC would leave running status armed and the next check's
// "stray" data bytes would complete real messages.
// ---------------------------------------------------------------------

static void freshSynth(void) {
  synth.panic();
  synth.setCompressor(false);
  static int16_t sink[CHUNK];
  synth.getSamples(sink, CHUNK);
}

// ---------------------------------------------------------------------
// midi tests (test_midi.py)
// ---------------------------------------------------------------------

static void testMidi(void) {
  group("midi");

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
  static const int8_t defaultCC[12][2] = {
      {CC_MOD_WHEEL, 1},      {CC_BREATH, 2},
      {CC_FOOT, 4},           {CC_PORTAMENTO_TIME, 5},
      {CC_SUSTAIN, 64},       {CC_PORTAMENTO_MODE, 65},
      {CC_SOSTENUTO, 66},     {CC_FILTER_CUTOFF, 74},
      {CC_FILTER_RESONANCE, 71}, {CC_ALL_SOUND_OFF, 120},
      {CC_RESET_ALL_CONTROLLERS, 121}, {CC_ALL_NOTES_OFF, 123}};
  bool ccOk = true;
  for (int i = 0; i < 12; i++)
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
}

// ---------------------------------------------------------------------
// sysex tests (test_midi.py)
// ---------------------------------------------------------------------

static void testSysex(void) {
  group("sysex");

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
// portamento glide tests (test_controllers.py, mono fixture)
// ---------------------------------------------------------------------

static void testPortamento(void) {
  group("portamento");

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
  group("fx");

  // a fresh engine instance, exactly like the python fixture (fresh
  // Dexed per test): the wall onset peak depends on the operator phase
  // history of the voices, and the main synth has played ~100 notes by
  // the time this group runs
  static DexedPico *fx = new DexedPico(16, SR);
  fx->setEngineType(ENGINE_TYPE);  // MSFA, like the python fixture

  static uint8_t fmpiano[156] = {
      95, 29, 20, 50, 99, 95, 0, 0, 41, 0, 19, 0, 0, 3, 0, 6, 79, 0, 1, 0, 14,
      95, 20, 20, 50, 99, 95, 0, 0, 0, 0, 0, 0, 0, 3, 0, 0, 99, 0, 1, 0, 0,
      95, 29, 20, 50, 99, 95, 0, 0, 0, 0, 0, 0, 0, 3, 0, 6, 89, 0, 1, 0, 7,
      95, 20, 20, 50, 99, 95, 0, 0, 0, 0, 0, 0, 0, 3, 0, 2, 99, 0, 1, 0, 7,
      95, 50, 35, 78, 99, 75, 0, 0, 0, 0, 0, 0, 0, 3, 0, 7, 58, 0, 14, 0, 7,
      96, 25, 25, 67, 99, 75, 0, 0, 0, 0, 0, 0, 0, 3, 0, 2, 99, 0, 1, 0, 10,
      94, 67, 95, 60, 50, 50, 50, 50, 4, 6, 0, 34, 33, 0, 0, 0, 4, 3, 24,
      70, 77, 45, 80, 73, 65, 78, 79, 0, 0, 0x3f};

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
  static int16_t audio[SR];  // 1 s
  fx->loadVoiceParameters(fmpiano);
  static int16_t refresh[CHUNK];
  fx->getSamples(refresh, CHUNK);  // consume the pending voice refresh

  for (uint8_t p = 36; p < 84; p++)
    fx->keydown(p, 127);
  uint32_t n = 0;
  while (n < SR) {
    uint16_t c = (SR - n > CHUNK) ? CHUNK : (uint16_t)(SR - n);
    fx->getSamples(audio + n, c);
    n += c;
  }
  float loudPeak = peakOf(audio, n);
  int sat = 0;
  for (uint32_t i = 0; i < n; i++)
    if (audio[i] >= 32767 || audio[i] <= -32768)
      sat++;
  for (uint8_t p = 36; p < 84; p++)
    fx->keyup(p);
  for (int i = 0; i < 103; i++)  // 0.3 s settle, like the python test
    fx->getSamples(refresh, CHUNK);

  fx->setCompressor(false);
  for (uint8_t p = 36; p < 84; p++)
    fx->keydown(p, 127);
  n = 0;
  while (n < SR) {
    uint16_t c = (SR - n > CHUNK) ? CHUNK : (uint16_t)(SR - n);
    fx->getSamples(audio + n, c);
    n += c;
  }
  float rawPeak = peakOf(audio, n);
  for (uint8_t p = 36; p < 84; p++)
    fx->keyup(p);

  Serial.print("        wall peak with fx ");
  Serial.print(loudPeak, 0);
  Serial.print(", raw ");
  Serial.print(rawPeak, 0);
  Serial.print(", saturated ");
  Serial.println(sat);

  expect(loudPeak > 18000.0f && loudPeak <= 32700.0f,
         "wall lifted close to, not into, full scale");
  expectEq(sat, 0, "ceiling never hammered");
  expect(loudPeak > 1.05f * rawPeak, "fx lift clearly above the raw mix");
}

// ---------------------------------------------------------------------
// setup / loop: run everything once, print the summary, idle
// ---------------------------------------------------------------------

void setup() {
  Serial.begin(115200);
  delay(1500);  // let the USB CDC console attach

  synth.setEngineType(ENGINE_TYPE);  // MSFA, like the python suite

  Serial.println();
  Serial.println("Synth_Dexed Pico hardware test suite");
  Serial.println("(mirror of python/tests/, see README.md)");

  testMidi();
  testSysex();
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
    Serial.println(" failed check(s):" );
    for (uint16_t i = 0; i < failedCount; i++) {
      Serial.print("  - ");
      Serial.println(failedNames[i]);
    }
  }
  Serial.println("(idle now - reset the board to run the suite again)");
}

void loop() {
  // nothing to do: the suite runs once in setup()
  digitalWrite(LED_BUILTIN, HIGH);
  delay(250);
  digitalWrite(LED_BUILTIN, LOW);
  delay(2000);
}
