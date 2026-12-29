/*

  Synth_Dexed_Demo.ino — the cross platform Synth_Dexed demo on a
  Raspberry Pi Pico (RP2040) / Pico 2 (RP2350) with a GY-PCM5102A I2S
  DAC.

  The identical program also runs on Teensy, ESP32 and Python: 13
  sections, each demonstrating one engine feature - INIT VOICE, FM
  PIANO, the three engines, the Q24 filter, the Q24 compressor, the
  DX7 output stage, velocity 127 walls, portamento, controllers, a
  polyphony/CPU stack, TX81Z waveforms, mono mode and the unison
  stack. The program itself is a generated event table
  (examples/common/demo_program.h, made by tools/gen_demo_program.py)
  played by the platform independent player in
  examples/common/SynthDexedDemo.h - this sketch only wires the Pico
  hardware around it:

    - loop() (core 0) drives the player (non blocking),
    - loop1() pumps the rendered audio to the PIO based I2S on core 1;
      the blocking write is the flow control, and its render time is
      the CPU load the polyphony section stacks against,
    - the demo voices (RitCh1 bank) are embedded in
      examples/common/demo_voice_bank.h.

  Works on the RP2040 (Pico) and RP2350 (Pico 2) - select the board in
  platformio.ini. Wiring / pin map: see README.md next to this sketch.

  Requires the arduino-pico core by Earle Philhower (PlatformIO:
  platform raspberrypi fork with board_build.core = earlephilhower),
  which provides the PIO based I2S class used here (I2S.h).

  GPL v3 (like the Dexed engine this example drives).
*/

#include <Arduino.h>
#include <I2S.h>

#include <dexed.h>

// The RP2350 (Cortex-M33 @ 250 MHz here) renders about 8 voices of the
// engine in one 2.9 ms audio block, the RP2040 (M0+ @ 200 MHz) only
// about 4. The engine is constructed with that voice count, so the
// densest walls, the unison stack and the polyphony section stay real
// time: unison and the adaptive polyphony stack cap themselves at
// getMaxNotes() (the stack then stops with "max notes reached" instead
// of running into xruns).
#if defined(PICO_RP2350A)
#define DEMO_MAX_NOTES 8
#else
#define DEMO_MAX_NOTES 4
#endif

#include <SynthDexedDemo.h>

// ----------------------------------------------------------------------
// Pin mapping (I2S runs through PIO, so any GPIO works; README.md shows
// the wiring to the GY-PCM5102A)
// ----------------------------------------------------------------------

#define I2S_BCLK_PIN 8   // BCK   - bit clock
#define I2S_LRCK_PIN 9   // LCK   - word select (= BCLK + 1)
#define I2S_DOUT_PIN 7   // DIN   - audio data
#define LED_PIN 25       // PIN_LED of both boards (LED_BUILTIN is not
                         // defined by the rpipico2 variant)

#define SAMPLE_RATE 44100
#define RENDER_CHUNK 128  // samples per audio chunk (~2.9 ms)
#define BLOCK_TIME_US (1000000 / (44100 / RENDER_CHUNK))

// ----------------------------------------------------------------------
// The engine: 16 voices, so the densest walls play everywhere.
// getSamples() is protected, so the sketch exposes it through a small
// subclass - the same trick the Python binding uses.
// ----------------------------------------------------------------------

class DexedPico : public Dexed {
 public:
  DexedPico(uint8_t maxnotes, uint32_t rate) : Dexed(maxnotes, rate) {}
  using Dexed::getSamples;  // the core 1 pump renders here
};

static DexedPico dexed(DEMO_MAX_NOTES, SAMPLE_RATE);

// ----------------------------------------------------------------------
// Audio pump (core 1, loop1): render -> PIO I2S (stereo, the mono
// sample goes to L+R), and measure the render time per chunk - the
// demo's CPU load
// ----------------------------------------------------------------------

static I2S i2s(OUTPUT);

static volatile bool audioRunning = false;
static volatile uint32_t render_max_us = 0;

static void pumpAudio(void) {
  int16_t mono[RENDER_CHUNK];

  uint32_t t0 = micros();
  dexed.getSamples(mono, RENDER_CHUNK);
  uint32_t dt = micros() - t0;
  if (dt > render_max_us)
    render_max_us = dt;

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

void loop1() {
  // unused: everything runs from setup1()'s endless loop above
}

// ----------------------------------------------------------------------
// The demo host: console, clock, CPU load from the render time
// ----------------------------------------------------------------------

class PicoHost : public DemoHost {
 public:
  void log(const char* line) override { Serial.println(line); }
  uint32_t now_ms(void) override { return millis(); }

  uint8_t cpu_percent(void) override {
    uint32_t percent = (uint32_t)render_max_us * 100 / BLOCK_TIME_US;
    return (percent > 255 ? 255 : (uint8_t)percent);
  }

  void cpu_reset(void) override { render_max_us = 0; }
};

static PicoHost host;
static SynthDexedDemo demo;

// ----------------------------------------------------------------------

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
  audioRunning = true;
}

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
  Serial.println("Synth_Dexed_Demo - Raspberry Pi Pico");
#if defined(PICO_RP2350A)
  Serial.println("board: RP2350");
#else
  Serial.println("board: RP2040");
#endif

  Serial.println("[1/2] i2s (PIO, BCK 8 / LCK 9 / DIN 7) ...");
  initI2S();

  Serial.println("[2/2] starting the demo program ...");

  // the engine default is MKI; the program sets the engine per section,
  // but the pump starts rendering before the first event
  dexed.setEngineType(0);  // MSFA

  demo.begin(&dexed, &host);
  digitalWrite(LED_PIN, LOW);
}

void loop() {
  demo.update();
}
