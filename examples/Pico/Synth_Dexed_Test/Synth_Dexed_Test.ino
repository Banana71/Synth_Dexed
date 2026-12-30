/*

  Synth_Dexed_Test.ino — the Synth_Dexed hardware test suite on a
  Raspberry Pi Pico (RP2040) / Pico 2 (RP2350).

  A thin wrapper around the platform independent test suite
  (examples/common/SynthDexedTest.h, a mirror of python/tests/): no
  wiring needed, the suite renders its own audio and prints a
  PASS/FAIL list over USB serial (115200 baud). Reset the board to run
  it again.

  Works on the RP2040 (Pico) and RP2350 (Pico 2) - select the board in
  platformio.ini.

  GPL v3 (like the Dexed engine this example drives).
*/

#include <Arduino.h>

#define TEST_LED_PIN 25  // PIN_LED of both boards (LED_BUILTIN is not
                         // defined by the rpipico2 variant)

#include <dexed.h>

#include <SynthDexedTest.h>

void setup() {
  Serial.begin(115200);
  // USB attach window: without it the console misses the boot messages
  pinMode(TEST_LED_PIN, OUTPUT);
  digitalWrite(TEST_LED_PIN, HIGH);
  for (int i = 0; i < 30; i++) {
    Serial.print(".");
    delay(100);
  }
  Serial.println();

  runSynthDexedTests();
  digitalWrite(TEST_LED_PIN, LOW);
}

void loop() {
  // nothing to do: the suite runs once in setup()
  digitalWrite(TEST_LED_PIN, HIGH);
  delay(250);
  digitalWrite(TEST_LED_PIN, LOW);
  delay(2000);
}
