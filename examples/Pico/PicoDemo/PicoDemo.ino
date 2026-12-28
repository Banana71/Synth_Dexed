/*

  PicoDemo.ino — Synth_Dexed on a Raspberry Pi Pico / Pico 2:
  I2S audio out + MIDI in.

  This mirrors the Python demo (python/synth_dexed/demo.py): the FM
  PIANO patch is loaded, the same melody + closing chord is played
  once, and afterwards the synth serves live MIDI on the DIN input.
  Voice dumps (VCED) received over SysEx are loaded by the engine
  itself; a 32 voice bank dump is captured so program changes can
  pick one of its voices (like python/synth_dexed/midi_player.py).

  The two cores split the work like the ESP32 example does with its
  audio task: loop1() pumps the audio on core 1 (renders 128 sample
  chunks with Dexed::getSamples() and writes them to the PIO based
  I2S; the blocking write is the flow control), loop() on core 0
  serves MIDI and the tune scheduler, feeding the central
  processMidi() dispatcher (never from an interrupt context).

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
#define LED_PIN LED_BUILTIN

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
    Serial.println("i2s begin failed");
    return;
  }
  audioRunning = true;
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
    loadBankVoice(b & 0x7f);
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
  Serial.begin(115200);
  pinMode(LED_PIN, OUTPUT);
  digitalWrite(LED_PIN, LOW);

  // MIDI DIN in: 31250 baud, RX only
  Serial1.setRX(MIDI_RX_PIN);
  Serial1.begin(MIDI_BAUD);
  pinMode(MIDI_RX_PIN, INPUT_PULLUP);  // 6N138 open collector output

  dexed.setEngineType(ENGINE_TYPE);
  dexed.loadVoiceParameters(FM_PIANO);

  initI2S();

  // the audio pump consumes the pending voice refresh with its first
  // chunks, so the first keydown below keeps its full attack
  Serial.println();
  Serial.println("Synth_Dexed Pico demo");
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

  delay(1);  // yield; MIDI needs <= 2 ms latency here
}
