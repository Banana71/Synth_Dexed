/*

  Synth_Dexed_Demo.ino — the cross platform Synth_Dexed demo on an
  Electro-Smith Daisy Seed (STM32H750, Cortex-M7).

  The identical program also runs on Teensy, ESP32, Raspberry Pi Pico 1/2
  and Python: 13 sections, each demonstrating one engine feature - INIT
  VOICE, FM PIANO, the three engines, the Q24 filter, the Q24 compressor,
  the DX7 output stage, velocity 127 walls, portamento, controllers, a
  polyphony/CPU stack, TX81Z waveforms, mono mode and the unison stack.
  The program itself is a generated event table
  (examples/common/demo_program.h, made by tools/gen_demo_program.py)
  played by the platform independent player in
  examples/common/SynthDexedDemo.h - this sketch only wires the Daisy
  hardware around it:

    - loop() drives the player (non blocking),
    - the DaisyDuino audio callback renders getSamples() into the
      onboard codec (AK4556 on the Seed, WM8731 on the Seed 1.1 -
      detected automatically); the mono engine output goes to both
      channels, and the callback's render time is the CPU load the
      polyphony section stacks against,
    - the demo voices (RitCh1 bank) are embedded in
      examples/common/demo_voice_bank.h.

  No wiring needed: audio comes out of the Seed's headphone jack (or the
  AUDIO OUT pins), the section narration goes over USB serial.

  Note on the sample rate: the Seed's SAI/codec clocks are 8/16/32/48/96
  kHz (no 44.1 kHz), so the engine runs at 48 kHz here. All of the
  engine's lookup tables are constructed for the rate given to the Dexed
  constructor, so pitch and envelope times stay correct; only the audio
  stream itself is 48 kHz.

  GPL v3 (like the Dexed engine this example drives).
*/

// Include order matters here: Synth_Dexed's headers declare a global
// Compressor class, while DaisyDuino opens the daisysp namespace (which
// has its own Compressor) with a using directive - with DaisyDuino
// first, the unqualified Compressor references in dexed.h become
// ambiguous. Synth_Dexed first, DaisyDuino second compiles clean.
#include <dexed.h>
#include <DaisyDuino.h>

// The STM32H750 (Cortex-M7 @ 400 MHz, caches + hardware FPU) renders the
// full 16 voice engine with the whole signal chain (filter, compressor,
// output stage) far within the audio block budget - the polyphony
// section's cpu% log shows the real headroom. Should a future section
// still exceed the budget, unison and the adaptive polyphony stack cap
// themselves at getMaxNotes().
#define DEMO_MAX_NOTES 16

#include <SynthDexedDemo.h>

// ----------------------------------------------------------------------
// Audio: the Seed codec family only has the 48 kHz clock tree (see the
// note above) - the engine is constructed with that rate.
// ----------------------------------------------------------------------

#define SAMPLE_RATE 48000
#define RENDER_CHUNK 48  // samples per audio block (1 ms at 48 kHz)
#define BLOCK_TIME_US (1000000 / (SAMPLE_RATE / RENDER_CHUNK))

// ----------------------------------------------------------------------
// The engine: 16 voices, running at the codec's rate. getSamples() is
// protected, so the sketch exposes it through a small subclass - the
// same trick the Python binding uses.
// ----------------------------------------------------------------------

class DexedDaisy : public Dexed {
 public:
  DexedDaisy(uint8_t maxnotes, uint32_t rate) : Dexed(maxnotes, rate) {}
  using Dexed::getSamples;  // the audio callback renders here
};

static DexedDaisy dexed(DEMO_MAX_NOTES, SAMPLE_RATE);

static DaisyHardware hw;

// ----------------------------------------------------------------------
// Audio callback: render -> both channels of the onboard codec, and
// measure the render time per block - the demo's CPU load. The static
// buffer keeps the stack small (the callback runs on the SAI DMA
// interrupt); it is sized for a block of 48 with headroom, and the loop
// guards against any larger block instead of running off the stack.
// ----------------------------------------------------------------------

static int16_t mono[256];

static volatile uint32_t render_max_us = 0;

static void AudioCallback(float **in, float **out, size_t size) {
  if (size > sizeof(mono) / sizeof(mono[0]))
    size = sizeof(mono) / sizeof(mono[0]);  // never happens at block 48

  uint32_t t0 = micros();
  dexed.getSamples(mono, size);
  uint32_t dt = micros() - t0;
  if (dt > render_max_us)
    render_max_us = dt;

  // the codec interface takes floats - the only float conversion in the
  // whole signal path (the engine itself stays integer only)
  for (size_t i = 0; i < size; i++) {
    out[0][i] = (float)mono[i] * (1.0f / 32768.0f);
    out[1][i] = out[0][i];
  }
}

// ----------------------------------------------------------------------
// The demo host: console, clock, CPU load from the render time
// ----------------------------------------------------------------------

class DaisyHost : public DemoHost {
 public:
  void log(const char* line) override { Serial.println(line); }
  uint32_t now_ms(void) override { return millis(); }

  uint8_t cpu_percent(void) override {
    uint32_t percent = (uint32_t)render_max_us * 100 / BLOCK_TIME_US;
    return (percent > 255 ? 255 : (uint8_t)percent);
  }

  void cpu_reset(void) override { render_max_us = 0; }
};

static DaisyHost host;
static SynthDexedDemo demo;

// ----------------------------------------------------------------------

void setup() {
  Serial.begin(115200);
  // USB attach window: without it the console misses the boot messages
  for (int i = 0; i < 30; i++) {
    Serial.print(".");
    delay(100);
  }
  Serial.println();
  Serial.println("Synth_Dexed_Demo - Electro-Smith Daisy Seed");

  // the engine default is MKI; the program sets the engine per section,
  // but the audio callback starts rendering before the first event
  Serial.println("[1/2] engine (MSFA, 48 kHz) ...");
  dexed.setEngineType(0);  // MSFA

  // Seed audio: 48 kHz, 1 ms blocks (the Seed's codec is detected and
  // initialized by the library - AK4556 or WM8731, depending on the
  // board revision)
  hw = DAISY.init(DAISY_SEED, AUDIO_SR_48K);
  DAISY.SetAudioBlockSize(RENDER_CHUNK);
  DAISY.begin(AudioCallback);

  Serial.println("[2/2] starting the demo program ...");
  demo.begin(&dexed, &host);
}

void loop() {
  demo.update();
}
