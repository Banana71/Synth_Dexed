/*

  Synth_Dexed_Test.ino — the Synth_Dexed hardware test suite on a
  Teensy 4.0/4.1.

  A thin wrapper around the platform independent test suite
  (examples/common/SynthDexedTest.h, a mirror of python/tests/): no
  wiring needed, the suite renders its own audio and prints a
  PASS/FAIL list over USB serial. Reset the board to run it again.

  Note: the offline render buffers of the suite need ~60 KB of RAM -
  the Teensy 3.5/3.6 (64/256 KB with the 16 voice engine) are too
  tight, this suite targets the Teensy 4.x.

  GPL v3 (like the Dexed engine this example drives).
*/

#include <Arduino.h>

#include <dexed.h>

#include <SynthDexedTest.h>

void setup() {
  Serial.begin(115200);
  delay(1500);  // let the USB CDC console attach

  runSynthDexedTests();
}

void loop() {
  // nothing to do: the suite runs once in setup()
  digitalWrite(LED_BUILTIN, HIGH);
  delay(250);
  digitalWrite(LED_BUILTIN, LOW);
  delay(2000);
}
