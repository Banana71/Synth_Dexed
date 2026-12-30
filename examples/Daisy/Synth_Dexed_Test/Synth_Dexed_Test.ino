/*

  Synth_Dexed_Test.ino — the Synth_Dexed hardware test suite on an
  Electro-Smith Daisy Seed (STM32H750, Cortex-M7).

  A thin wrapper around the platform independent test suite
  (examples/common/SynthDexedTest.h, a mirror of python/tests/): no
  wiring needed, the suite renders its own audio and prints a
  PASS/FAIL list over USB serial. Reset the board (or type reset into
  the monitor) to run it again.

  No DaisyDuino audio here: the tests render offline - the suite runs
  synchronously in setup() and loop() idles. The engine is constructed
  inside the suite at 44100 Hz (like the Python suite its expectations
  are calibrated on), independent of the Seed's 48 kHz codec.

  GPL v3 (like the Dexed engine this example drives).
*/

#include <Arduino.h>

#include <dexed.h>

#include <SynthDexedTest.h>

void setup() {
  Serial.begin(115200);
  // USB attach window: without it the console misses the boot messages
  for (int i = 0; i < 30; i++) {
    Serial.print(".");
    delay(100);
  }
  Serial.println();

  runSynthDexedTests();
}

void loop() {
  // nothing to do: the suite runs once in setup()
  delay(1000);
}
