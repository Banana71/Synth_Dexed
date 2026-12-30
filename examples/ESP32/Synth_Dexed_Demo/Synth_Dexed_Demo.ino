/*

  Synth_Dexed_Demo.ino — the cross platform Synth_Dexed demo on an
  ESP32 with a GY-PCM5102A I2S DAC.

  The identical program also runs on Teensy, Raspberry Pi Pico 1/2 and
  Python: 13 sections, each demonstrating one engine feature - INIT
  VOICE, FM PIANO, the three engines, the Q24 filter, the Q24
  compressor, the DX7 output stage, velocity 127 walls, portamento,
  controllers, a polyphony/CPU stack, TX81Z waveforms, mono mode and
  the unison stack. The program itself is a generated event table
  (examples/common/demo_program.h, made by tools/gen_demo_program.py)
  played by the platform independent player in
  examples/common/SynthDexedDemo.h - this sketch only wires the ESP32
  hardware around it:

    - loop() (core 1) drives the player (non blocking),
    - an audio task on core 0 renders 128 sample chunks with
      Dexed::getSamples() and writes them to the I2S peripheral; the
      blocking i2s.write() is the flow control, and its render time is
      the CPU load the polyphony section stacks against,
    - the demo voices (RitCh1 bank) are embedded in
      examples/common/demo_voice_bank.h.

  Wiring / pin map: see README.md next to this sketch.

  Requires arduino-esp32 3.x (PlatformIO: platform espressif32 >= 8),
  which provides the new I2S API used here (ESP_I2S.h).

  GPL v3 (like the Dexed engine this example drives).
*/

#include <Arduino.h>
#include <ESP_I2S.h>

#include <dexed.h>

// The ESP32 (Xtensa LX6 @ 240 MHz) renders about 7 voices of the engine
// in one 2.9 ms audio block with the full signal chain - 8 or more
// overlapping voices run into sustained xruns = distortion, and keep
// the IDLE task of the audio core from running (task watchdog!). The
// engine is constructed with that voice count, so the unison stack and
// the adaptive polyphony section cap themselves at getMaxNotes() as
// well. The polyphony section's cpu% log shows the real headroom.
#define DEMO_MAX_NOTES 7

#include <SynthDexedDemo.h>

// ----------------------------------------------------------------------
// Pin mapping (all free to change, README.md shows the wiring)
// ----------------------------------------------------------------------

// I2S out (GY-PCM5102A module: BCK/LCK/DIN, SCK -> GND, see README.md)
#define I2S_BCLK_PIN 26  // BCK   - bit clock
#define I2S_LRCK_PIN 25  // LCK   - word select / frame clock
#define I2S_DOUT_PIN 22  // DIN   - audio data

#define SAMPLE_RATE 44100
#define RENDER_CHUNK 128  // samples per audio chunk (~2.9 ms)
#define BLOCK_TIME_US (1000000 / (44100 / RENDER_CHUNK))

// ----------------------------------------------------------------------
// The engine: the voice count above is what this board renders in real
// time with the full signal chain.
// ----------------------------------------------------------------------

class DexedEsp32 : public Dexed {
 public:
  DexedEsp32(uint8_t maxnotes, uint32_t rate) : Dexed(maxnotes, rate) {}
  using Dexed::getSamples;  // the audio task renders here
};

static DexedEsp32 dexed(DEMO_MAX_NOTES, SAMPLE_RATE);

// ----------------------------------------------------------------------
// Audio task (core 0): render -> I2S (stereo, the mono sample goes to
// L+R), and measure the render time per chunk - the demo's CPU load.
//
// Priority 2 keeps the task above the ESP32 IDLE task (0) but BELOW
// the system tasks (esp_timer & co): the blocking i2s.write() waits
// for the DMA buffer on every block and thereby yields the CPU, so
// IDLE0 always runs and feeds its task watchdog - as long as the render
// load stays under 100%, which the voice cap below guarantees.
// ----------------------------------------------------------------------

#define AUDIO_TASK_PRIORITY 2
#define AUDIO_TASK_CORE 0

static I2SClass i2s(I2S_NUM_0);

static volatile uint32_t render_max_us = 0;

static void audioTask(void* /*unused*/) {
  int16_t mono[RENDER_CHUNK];
  int16_t stereo[RENDER_CHUNK * 2];

  for (;;) {
    uint32_t t0 = micros();
    dexed.getSamples(mono, RENDER_CHUNK);
    uint32_t dt = micros() - t0;
    if (dt > render_max_us)
      render_max_us = dt;

    for (int i = 0; i < RENDER_CHUNK; i++) {
      stereo[2 * i] = mono[i];
      stereo[2 * i + 1] = mono[i];
    }

    // blocking: waits until the DMA buffers have room, so this task
    // runs at exactly the sample rate (and yields the CPU while
    // waiting - IDLE0 is fed, the watchdog stays quiet)
    i2s.write(stereo, sizeof(stereo));
  }
}

// ----------------------------------------------------------------------
// The demo host: console, clock, CPU load from the render time
// ----------------------------------------------------------------------

class Esp32Host : public DemoHost {
 public:
  void log(const char* line) override { Serial.println(line); }
  uint32_t now_ms(void) override { return millis(); }

  uint8_t cpu_percent(void) override {
    uint32_t percent = (uint32_t)render_max_us * 100 / BLOCK_TIME_US;
    return (percent > 255 ? 255 : (uint8_t)percent);
  }

  void cpu_reset(void) override { render_max_us = 0; }
};

static Esp32Host host;
static SynthDexedDemo demo;

// ----------------------------------------------------------------------

static void initI2S(void) {
  // GY-PCM5102A on the pins below, Philips I2S format, 16 bit stereo;
  // the module's SCK stays tied to GND (internal PLL from BCK)
  i2s.setPins(I2S_BCLK_PIN, I2S_LRCK_PIN, I2S_DOUT_PIN);
  if (!i2s.begin(I2S_MODE_STD, SAMPLE_RATE, I2S_DATA_BIT_WIDTH_16BIT,
                 I2S_SLOT_MODE_STEREO, -1, I2S_ROLE_MASTER)) {
    Serial.println("i2s begin failed - no audio!");
    return;
  }
}

void setup() {
  Serial.begin(115200);
  delay(300);  // USB-serial attach window for the intro line

  Serial.println();
  Serial.println("starting the audio task ...");

  // NOTE: do not disable the core 0 task watchdog here. The IDLE task
  // is subscribed to it by the framework, and after disableCore0WDT()
  // its idle hook still calls esp_task_wdt_reset() - flooding the
  // console with "task not found". With the voice cap above, the render
  // load stays well under 100%, so IDLE0 always runs and feeds the
  // watchdog itself.

  // the engine default is MKI; the program sets the engine per section,
  // but the audio task starts rendering before the first event
  dexed.setEngineType(0);  // MSFA

  initI2S();

  xTaskCreatePinnedToCore(audioTask, "i2s-audio", 8192, nullptr,
                          AUDIO_TASK_PRIORITY, nullptr, AUDIO_TASK_CORE);

  demo.begin(&dexed, &host);
}

void loop() { demo.update(); }
