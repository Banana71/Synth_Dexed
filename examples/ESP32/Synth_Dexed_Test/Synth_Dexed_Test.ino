/*

  Synth_Dexed_Test.ino — the Synth_Dexed hardware test suite on an
  ESP32.

  A thin wrapper around the platform independent test suite
  (examples/common/SynthDexedTest.h, a mirror of python/tests/): no
  wiring needed, the suite renders its own audio and prints a
  PASS/FAIL list over USB serial. Reset the board (or type reset into
  the monitor) to run it again.

  No FreeRTOS task and no I2S here: the tests render offline - the
  suite runs synchronously in setup() and loop() idles.

  GPL v3 (like the Dexed engine this example drives).
*/

#include <Arduino.h>

#include <dexed.h>

#include <SynthDexedTest.h>

void setup() {
  Serial.begin(115200);
  delay(300);  // USB-serial attach window

  runSynthDexedTests();
}

void loop() {
  // nothing to do: the suite runs once in setup()
  delay(1000);
}
