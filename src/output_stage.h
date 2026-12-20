/*

   OutputStage - DX7 voice output stage ("4 bit compression") for Dexed.

   dronus on the original (Dexed issue #511, "Emulate DX7 floating
   point DAC in Mark I engine"): "The original Yamaha DX7 uses a
   digital analog converter made of several parts that provides about
   12 bit of linear and 4 bits of exponential resolution. It also
   outputs each voice individually and let them mix up in the low pass
   filter."

   What the hardware actually does (Ken Shirriff's reverse engineering
   of the YM21280 output circuitry,
   https://www.righto.com/2022/02/yamaha-dx7-chip-reverse-engineering.html,
   and https://electronics.stackexchange.com/questions/512992):

   - every voice is output individually, time multiplexed at 786 kHz;
     the voices are mixed by the ANALOG low pass filter, not digitally
   - each voice sample leaves the chip as a 12 bit 2's complement
     mantissa for the BA9221 DAC plus a scale factor; an external
     resistor scaler divides the DAC output by 1, 2, 4 or 8
   - the operator circuitry generates 15 bits, so three bits must be
     discarded; the shifter discards LEADING ZERO bits instead of low
     order bits (0 to 3 positions, two leading zeros are deliberately
     kept so large signals do not switch scale levels), the external
     scaler compensates the shift
   - the result is a floating point like format with a sign, an
     11 bit mantissa and a 2 bit exponent - and because mantissa times
     scaler always decodes to the same value, the stage preserves the
     level of every sample exactly. It limits PRECISION, not loudness.

   That last point is the whole difference to a loudness normalizer
   (an earlier implementation of this stage was exactly that and it
   pumped): the original never changes the gain. Any AGC would pump
   and is therefore not what this stage is about.

   This class is the integer equivalent: every voice sample is
   quantized through the DX7 voice DAC format BEFORE the voices are
   summed (like the time multiplexed hardware). It is stateless - no
   attack, no release, no target, no pumping possible by design.

   The frame is anchored to the pcm window (frame full scale = 2^19
   pcm), so the loudest voices sit at the two leading zeros design
   point of the hardware shifter: relative quantization error ~2^-9
   for loud voices, exact reproduction below 1/16 of the frame (the
   shifter caps at 3 positions). The frame mapping itself rounds to
   the nearest frame step (<= 16 pcm, 1 int16 LSB).

   Pure integer math: per sample only shifts and one leading zero scan.

   Input: one voice sample, pcm = engine >> 9 (the 2^19 scale, see
   Dexed::getSamples()).

   MIT License.  use at your own risk.
*/

#ifndef _OUTPUT_STAGE_H
#define _OUTPUT_STAGE_H

#include <stdint.h>

// the DX7 voice sample frame: 15 bit signed (sign + 14 magnitude
// bits), anchored so the frame full scale is the pcm window (2^19)
#define OUTPUT_STAGE_FRAME_SHIFT 5
// the DAC: 12 bit signed mantissa, the shifter discards up to three
// leading zero bits and keeps two of them (see header comment)
#define OUTPUT_STAGE_MANTISSA_BITS 12
#define OUTPUT_STAGE_MAX_SHIFT     3
#define OUTPUT_STAGE_KEPT_ZEROS    2

class OutputStage
{
  public:
    OutputStage() { reset(); };

    void reset(void){}; // the DX7 output stage is stateless

    // quantizes one voice sample like the DX7 voice DAC would:
    // level preserving, only the precision is limited
    int32_t process(int32_t v)
    {
      // into the 15 bit voice sample frame (round to nearest step)
      int32_t s = (v + (1 << (OUTPUT_STAGE_FRAME_SHIFT - 1))) >> OUTPUT_STAGE_FRAME_SHIFT;

      int32_t a = s >= 0 ? s : -s;
      if (a == 0)
        return 0;

      // leading zeros after the sign bit; the shifter discards up to
      // three of them and keeps two
      int lz = 0;
      int32_t p = a;
      while (p < (1 << 13))
      {
        p <<= 1;
        lz++;
      }
      int k = lz - OUTPUT_STAGE_KEPT_ZEROS;
      if (k < 0)
        k = 0;
      else if (k > OUTPUT_STAGE_MAX_SHIFT)
        k = OUTPUT_STAGE_MAX_SHIFT;

      // the 12 bit mantissa is the top of the shifted frame: the low
      // (3 - k) bits are dropped, that is the only error. The
      // represented value stays the same - in hardware the external
      // scaler divides the DAC output back by 2^k
      int d = 3 - k;
      int32_t q = (s >> d) << d;

      // mantissa saturation like the 12 bit 2's complement DAC
      if (q > (2047 << 3)) // frame full scale: 2047 * 8
        q = 2047 << 3;
      else if (q < -16384) // -2048 << 3
        q = -16384;

      return q << OUTPUT_STAGE_FRAME_SHIFT;
    };
};

#endif // _OUTPUT_STAGE_H
