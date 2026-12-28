/*

  ESP32Demo.ino — Synth_Dexed on an ESP32: I2S audio out + MIDI in.

  This mirrors the Python demo (python/synth_dexed/demo.py): the FM
  PIANO patch is loaded, the same melody + closing chord is played
  once, and afterwards the synth serves live MIDI on the DIN input.
  Voice dumps (VCED) received over SysEx are loaded by the engine
  itself; a 32 voice bank dump is captured so program changes can
  pick one of its voices (like python/synth_dexed/midi_player.py).

  The audio runs in a FreeRTOS task pinned to core 0: it renders
  128 sample chunks (about 2.9 ms at 44100 Hz) with Dexed::getSamples()
  and writes them to the I2S peripheral. The blocking i2s_write() is
  the flow control - the task never renders faster than the DAC
  consumes. MIDI and the demo tune scheduler run in loop() on core 1,
  feeding the central processMidi() dispatcher (never from an ISR).

  Wiring / pin map: see README.md next to this sketch.

  Requires arduino-esp32 3.x (PlatformIO: platform espressif32 >= 8),
  which provides the new I2S API used here (ESP_I2S.h).

  GPL v3 (like the Dexed engine this example drives).
*/

#include <Arduino.h>
#include <ESP_I2S.h>

#include <dexed.h>

// ---------------------------------------------------------------------
// Pin mapping (all free to change, README.md shows the wiring)
// ---------------------------------------------------------------------

// I2S out (GY-PCM5102A module: BCK/LCK/DIN, SCK -> GND, see README.md)
#define I2S_BCLK_PIN 26  // BCK   - bit clock
#define I2S_LRCK_PIN 25  // LCK   - word select / frame clock
#define I2S_DOUT_PIN 22  // DIN   - audio data

// MIDI in (through a 6N138 optocoupler, 31250 baud)
#define MIDI_RX_PIN 16   // optocoupler output, active low pulses
#define MIDI_BAUD 31250

// onboard LED blinks on received MIDI bytes (GPIO 2 on most devkits)
#define LED_PIN 2

#define SAMPLE_RATE 44100
#define RENDER_CHUNK 128  // samples per audio chunk (~2.9 ms)
#define MAX_NOTES 16

// ---------------------------------------------------------------------
// The engine: Dexed is used directly (no Teensy audio library here).
// getSamples() is protected, so the sketch exposes it through a small
// subclass - the same trick the Python binding uses.
// ---------------------------------------------------------------------

class DexedEsp32 : public Dexed {
 public:
  DexedEsp32(uint8_t maxnotes, uint32_t rate) : Dexed(maxnotes, rate) {}
  using Dexed::getSamples;  // the audio task renders here
};

static DexedEsp32 dexed(MAX_NOTES, SAMPLE_RATE);

// The engine already starts with the DX7 output stage (voice DAC
// quantization) and the Q24 compressor enabled - defaults see
// src/compressor.h. Engine choice: 0 = MSFA, 1 = MKI, 2 = OPL.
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
// Demo tune: the "piano" section of the Python demo (melody + chord),
// as a non-blocking event table. After it has played, loop() only
// serves MIDI.
// ---------------------------------------------------------------------

struct TuneEvent {
  uint32_t t_ms;
  bool on;      // true = keydown, false = keyup
  uint8_t pitch;
  uint8_t velocity;
};

static const TuneEvent TUNE[] = {
    {0, true, 60, 100},    {400, true, 64, 100},  {800, true, 67, 100},
    {1200, true, 72, 100}, {1200, false, 60, 0},  {1600, true, 76, 100},
    {1600, false, 64, 0},  {2000, false, 67, 0},  {2400, true, 74, 100},
    {2400, false, 72, 0},  {2800, false, 76, 0},  {3200, true, 71, 100},
    {3600, false, 74, 0},  {4000, true, 67, 100}, {4400, false, 71, 0},
    {5200, false, 67, 0},  {5600, true, 48, 100}, {5600, true, 55, 100},
    {5600, true, 60, 100}, {5600, true, 64, 100}, {8000, false, 48, 0},
    {8000, false, 55, 0},  {8000, false, 60, 0},  {8000, false, 64, 0},
};
static const size_t TUNE_LEN = sizeof(TUNE) / sizeof(TUNE[0]);

static size_t tuneIdx = 0;
static uint32_t tuneStart = 0;
static bool tuneDone = false;

// ---------------------------------------------------------------------
// Audio task: render -> I2S (stereo, the mono sample goes to L+R)
// ---------------------------------------------------------------------

static I2SClass i2s(I2S_NUM_0);

static void audioTask(void * /*unused*/) {
  int16_t mono[RENDER_CHUNK];
  int16_t stereo[RENDER_CHUNK * 2];

  for (;;) {
    dexed.getSamples(mono, RENDER_CHUNK);

    for (int i = 0; i < RENDER_CHUNK; i++) {
      stereo[2 * i] = mono[i];
      stereo[2 * i + 1] = mono[i];
    }

    // blocking: waits until the DMA buffers have room, so this task
    // runs at exactly the sample rate
    i2s.write(stereo, sizeof(stereo));
  }
}

static void initI2S(void) {
  // PCM5102A on the pins below, Philips I2S format, 16 bit stereo
  i2s.setPins(I2S_BCLK_PIN, I2S_LRCK_PIN, I2S_DOUT_PIN);
  if (!i2s.begin(I2S_MODE_STD, SAMPLE_RATE, I2S_DATA_BIT_WIDTH_16BIT,
                 I2S_SLOT_MODE_STEREO, -1, I2S_ROLE_MASTER)) {
    Serial.println("i2s begin failed");
    return;
  }
}

// ---------------------------------------------------------------------
// MIDI in
// ---------------------------------------------------------------------

// A received 32 voice bank dump, kept for the program change loader
// (engine memory has no bank storage - like the Python midi_player).
static uint8_t bankDump[DEXED_MIDI_SYSEX_BANK_DUMP];
static bool bankLoaded = false;

static void loadBankVoice(uint8_t program) {
  if (!bankLoaded)
    return;

  static uint8_t packed[128];    // packed bank voice (Dexed bank format)
  static uint8_t unpacked[156];  // expanded voice parameters

  int16_t n = Dexed::getBankVoice(bankDump, sizeof(bankDump), program, packed);
  if (n == 128 && dexed.decodeVoice(unpacked, packed)) {
    dexed.loadVoiceParameters(unpacked);
    // the pending voice refresh is consumed by the next audio chunk
    // (the audio task renders continuously, so no extra render() is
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
    loadBankVoice(b & 0x7f);
}

static uint32_t ledOffAt = 0;

static void serveMidi(void) {
  uint8_t buf[64];
  int n = 0;

  // collect whatever arrived and hand the chunk to the central
  // dispatcher: it keeps its parser state between calls, so messages
  // may split across chunks, contain running status or stream SysEx
  while (Serial2.available() && n < (int)sizeof(buf))
    buf[n++] = (uint8_t)Serial2.read();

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
  Serial.begin(115200);
  pinMode(LED_PIN, OUTPUT);
  digitalWrite(LED_PIN, LOW);

  // MIDI DIN in: 31250 baud, RX only
  Serial2.begin(MIDI_BAUD, SERIAL_8N1, MIDI_RX_PIN, -1);
  pinMode(MIDI_RX_PIN, INPUT_PULLUP);  // 6N138 open collector output

  dexed.setEngineType(ENGINE_TYPE);
  dexed.loadVoiceParameters(FM_PIANO);

  initI2S();

  // the audio task consumes the pending voice refresh with its first
  // chunks, so the first keydown below keeps its full attack
  xTaskCreatePinnedToCore(audioTask, "i2s-audio", 8192, nullptr, 10, nullptr, 0);

  Serial.println();
  Serial.println("Synth_Dexed ESP32 demo");
  Serial.printf("engine %d, %d Hz, %d voices, output stage + compressor on\n",
                ENGINE_TYPE, SAMPLE_RATE, MAX_NOTES);
  Serial.println("playing the demo tune, then live MIDI ...");

  tuneStart = millis() + 800;  // short silence before the tune
}

void loop() {
  serveMidi();

  // demo tune scheduler (non-blocking)
  if (!tuneDone && tuneIdx < TUNE_LEN) {
    uint32_t now = millis() - tuneStart;
    while (tuneIdx < TUNE_LEN && TUNE[tuneIdx].t_ms <= now) {
      const TuneEvent &e = TUNE[tuneIdx++];
      if (e.on)
        dexed.keydown(e.pitch, e.velocity);
      else
        dexed.keyup(e.pitch);
    }
    if (tuneIdx >= TUNE_LEN) {
      tuneDone = true;
      Serial.println("tune done - live MIDI on the DIN input");
    }
  }

  if (ledOffAt && millis() > ledOffAt) {
    digitalWrite(LED_PIN, LOW);
    ledOffAt = 0;
  }

  delay(1);  // yield to the idle task; MIDI needs <= 2 ms latency here
}
