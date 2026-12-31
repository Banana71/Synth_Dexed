/*

  Synth_Dexed_Demo.ino — the cross platform Synth_Dexed demo on a
  Teensy 3.5/3.6/4.0/4.1 with the audio shield (SGTL5000).

  The identical program also runs on ESP32, Raspberry Pi Pico 1/2 and
  Python: 13 sections, each demonstrating one engine feature - INIT
  VOICE, FM PIANO, the three engines, the Q24 filter, the Q24
  compressor, the DX7 output stage, velocity 127 walls, portamento,
  controllers, a polyphony/CPU stack, TX81Z waveforms, mono mode and
  the unison stack. The program itself is a generated event table
  (examples/common/demo_program.h, made by tools/gen_demo_program.py)
  played by the platform independent player in
  examples/common/SynthDexedDemo.h - this sketch only wires the Teensy
  audio library around it:

    - loop() drives the player (non blocking),
    - the audio library renders in its update() - that is the audio
      pump of the demo, and getRenderTimeMax() is the CPU load the
      polyphony section stacks against,
    - the demo voices (RitCh1 bank) are embedded in
      examples/common/demo_voice_bank.h.

  Wiring / audio shield: see README.md next to this sketch.

  GPL v3 (like the Dexed engine this example drives).
*/

#include <Audio.h>
#include <synth_dexed.h>

#include <SynthDexedDemo.h>

// ----------------------------------------------------------------------
// The engine: 16 voices, so the densest walls (velocity 127, unison 8,
// polyphony stack) play everywhere. The audio library is the pump.
// ----------------------------------------------------------------------

AudioSynthDexed dexed(DEMO_MAX_NOTES, DEXED_SAMPLE_RATE);

AudioOutputI2S i2s1;
AudioControlSGTL5000 sgtl5000_1;
AudioConnection cord1(dexed, 0, i2s1, 0);
AudioConnection cord2(dexed, 0, i2s1, 1);

// one audio block: AUDIO_BLOCK_SAMPLES at 44100 Hz (~2.9 ms)
#define BLOCK_TIME_US (1000000 / (44100 / AUDIO_BLOCK_SAMPLES))

// ----------------------------------------------------------------------
// The demo host: console, clock, CPU load from the render time
// ----------------------------------------------------------------------

class TeensyHost : public DemoHost {
  public:

    void log(const char* line) override
    {
      Serial.println(line);
    }

    uint32_t now_ms(void) override
    {
      return (millis());
    }

    uint8_t cpu_percent(void) override
    {
      uint32_t percent = (uint32_t)dexed.getRenderTimeMax() * 100
                         / BLOCK_TIME_US;
      return (percent > 255 ? 255 : (uint8_t)percent);
    }

    void cpu_reset(void) override
    {
      dexed.resetRenderTimeMax();
    }
};

static TeensyHost host;
static SynthDexedDemo demo;

void setup()
{
  Serial.begin(115200);

  // wait for the console to attach (like the other platform demos):
  // 'pio run -t upload && pio device monitor' resets the board before
  // the monitor has opened the port. Bounded, so the demo also runs
  // without a terminal
  uint32_t t0 = millis();
  while (!Serial && millis() - t0 < 5000)
    delay(10);

  AudioMemory(40);

  sgtl5000_1.enable();
  sgtl5000_1.lineOutLevel(29);
  sgtl5000_1.dacVolumeRamp();
  sgtl5000_1.dacVolume(1.0);
  sgtl5000_1.unmuteHeadphone();
  sgtl5000_1.unmuteLineout();
  sgtl5000_1.volume(0.8, 0.8);

  // the engine default is MKI; the program sets the engine per section,
  // but the audio library starts rendering before the first event
  dexed.setEngineType(0);   // MSFA

  demo.begin(&dexed, &host);
}

void loop()
{
  demo.update();
}
