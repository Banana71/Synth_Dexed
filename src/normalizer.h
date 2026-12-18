/*

   Normalizer - "4 bit compression" output stage for Dexed.

   dronus on the DX7 output stage: "The original DX7 has an additional
   discrete 4 bit DAC for volume adjustments [...] So it may turn out
   that Dexed's mangled 16bit output give a worse SNR than the original
   '12-bit' DX7 system (that is in fact a 16-times 12 bit mantissa 4 bit
   exponent floating point DAC)."

   This stage is the integer equivalent of that DAC: the voice sum
   leaves the engine with the full 24 bit resolution (the polyphony
   headroom is NOT shifted out in the voice path), and every block is
   scaled by a power of two exponent so the block peak lands in the
   upper half of the 16 bit output range:

       out16 = sat16((pcm << exponent) >> 4)

   The exponent is pure feed-forward from the block peak, so the stage
   cannot clip: a louder peak immediately reduces the exponent (attack),
   after the signal quiets down the exponent rises by one step (6 dB)
   every RELEASE_HOLD blocks (release). Like on the DX7 the gain steps
   are powers of two - but while the DX7 time-multiplexes 16 voices
   through one 12 bit DAC, all voices share one bus here, so the
   exponent range is wider than 4 bits.

   Pure integer math: one per-block bit-width scan, per sample only a
   shift (no multiply, no divide, no table, no float).

   Input domain: the summed voices, pcm = engine >> 9 (the full 24 bit
   engine range on a 2^19 scale, see Dexed::getSamples()).

   MIT License.  use at your own risk.
*/

#ifndef _NORMALIZER_H
#define _NORMALIZER_H

#include <stdint.h>

// the block peak is scaled into [2^18, 2^19) pcm units, i.e. the upper
// half of the int16 range after the final >> 4
#define NORMALIZER_EXP_MIN   (-16)
#define NORMALIZER_EXP_MAX   19
// release: one exponent step (6 dB) per RELEASE_HOLD blocks (~23 ms)
#define NORMALIZER_RELEASE_HOLD 16

class Normalizer
{
  public:
    Normalizer() { reset(); };

    void reset(void)
    {
      exponent = 0; // unity: pcm passes 1:1 (the >> 4 at the output)
      hold = 0;
    };

    // scales pcm[] in place by 2^exponent (block floating point)
    void process(int32_t *pcm, uint16_t len)
    {
      int32_t peak = 0;
      for (uint16_t i = 0; i < len; i++)
      {
        int32_t v = pcm[i] >= 0 ? pcm[i] : -pcm[i];
        if (v > peak)
          peak = v;
      }

      if (peak > 0)
      {
        // hb = floor(log2(peak))
        int hb = 0;
        int32_t p = peak;
        while (p > 1)
        {
          p >>= 1;
          hb++;
        }

        // peak * 2^target in [2^18, 2^19): the upper half of int16
        int32_t target = 18 - hb;
        if (target < NORMALIZER_EXP_MIN)
          target = NORMALIZER_EXP_MIN;
        if (target > NORMALIZER_EXP_MAX)
          target = NORMALIZER_EXP_MAX;

        if (target < exponent)
        {
          exponent = target; // attack: immediate, feed-forward, clip-free
          hold = 0;
        }
        else if (target > exponent)
        {
          if (++hold >= NORMALIZER_RELEASE_HOLD)
          {
            exponent++;
            hold = 0;
          }
        }
        else
          hold = 0;
      }
      // silence (peak == 0): hold the exponent, output stays silent

      for (uint16_t i = 0; i < len; i++)
      {
        int32_t s = pcm[i];
        int32_t o;
        if (exponent >= 0)
          o = s << exponent; // safe: peak << exponent < 2^19 (feed-forward)
        else
        {
          uint8_t k = -exponent;
          o = (s >= 0) ? ((s + (1 << (k - 1))) >> k) : -((-s + (1 << (k - 1))) >> k);
        }
        if (o > 524287)      // 2^19 - 1: the pcm window top (the final
          o = 524287;        // >> 4 in Dexed::getSamples() makes int16)
        else if (o < -524288)
          o = -524288;
        pcm[i] = o;
      }
    };

    int8_t getExponent(void) { return exponent; };

  private:
    int8_t exponent;
    uint16_t hold;
};

#endif // _NORMALIZER_H
