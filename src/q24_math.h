/*

   q24_math - integer-only Q24 fixed point helpers and lookup tables.

   Q24 is a 32 bit signed fixed point format with 24 fractional bits
   (s7.24): range [-128.0, 127.99999994], resolution ~5.96e-8.

   All arithmetic below (including the float conversions at the API
   boundaries) is plain integer code so it runs on CPUs without an FPU.
   Transcendental functions are backed by the lookup tables generated
   into q24_tables.inc (see tools/gen_q24_lut.py).

   This file is part of Synth_Dexed and licensed under the Apache
   License, Version 2.0 (see LICENSE-APACHE2.txt).

*/

#ifndef Q24_MATH_H_INCLUDED
#define Q24_MATH_H_INCLUDED

#include <stdint.h>
#include <string.h> // memcpy for the IEEE-754 bit level conversions

// numeric constants (pi, log conversions, ...), generated together
// with the lookup tables
#include "q24_consts.h"

typedef int32_t q24_t;

#define Q24_FRAC_BITS 24
#define Q24_ONE       (1L << 24)          // 1.0
#define Q24_TWO       (2L << 24)          // 2.0
#define Q24_MAX_VAL   ((q24_t)0x7FFFFFFF) // 127.99999994
#define Q24_MIN_VAL   ((q24_t)0x80000000) // -128.0

static inline q24_t q24_sat(int64_t v) {
  if (v > (int64_t)Q24_MAX_VAL)
    return Q24_MAX_VAL;
  if (v < (int64_t)Q24_MIN_VAL)
    return Q24_MIN_VAL;
  return (q24_t)v;
}

// saturating multiply with round-to-nearest
static inline q24_t q24_mul(q24_t a, q24_t b) {
  return q24_sat((((int64_t)a * (int64_t)b) + (1LL << 23)) >> 24);
}

// a / b, b must not be 0
static inline q24_t q24_div(q24_t a, q24_t b) {
  return q24_sat(((int64_t)a << 24) / b);
}

// num / den for plain (non Q24) integers, result in Q24
static inline q24_t q24_div_i64(int64_t num, int64_t den) {
  return q24_sat((num << 24) / den);
}

static inline q24_t q24_from_int(int32_t v) {
  return q24_sat((int64_t)v * (int64_t)Q24_ONE);
}

// "PCM" domain: an audio sample scaled by 2^19, carried in a 32 bit
// container. This is the domain Dexed::getSamples() sums the voices
// into (engine >> 9: the full 24 bit engine range, the polyphony
// headroom is applied at the output stage, not here) and the buffer
// domain of the integer APIs of PluginFx and Compressor. The int16
// output is pcm >> 4.
static inline q24_t q24_from_pcm(int32_t pcm) {
  return q24_sat((int64_t)pcm << 5);
}

static inline int32_t q24_to_pcm(q24_t x) {
  return (int32_t)(((int64_t)x + (1 << 4)) >> 5);
}

static inline q24_t q24_min(q24_t a, q24_t b) { return a < b ? a : b; }
static inline q24_t q24_max(q24_t a, q24_t b) { return a > b ? a : b; }
static inline q24_t q24_clamp(q24_t x, q24_t lo, q24_t hi) {
  return x < lo ? lo : (x > hi ? hi : x);
}
static inline q24_t q24_abs(q24_t x) { return x < 0 ? q24_sat(-(int64_t)x) : x; }

// ---------------------------------------------------------------------
// IEEE-754 float <-> Q24 conversion done on the bit level (no FPU
// required, no arithmetic on float). Assumes 32 bit floats, which is
// true for all supported targets (ARM, x86, AVR).
// ---------------------------------------------------------------------

static inline q24_t q24_from_float(float f) {
  uint32_t bits;
  memcpy(&bits, &f, 4);

  uint32_t sign = bits >> 31;
  uint32_t expo = (bits >> 23) & 0xFF;
  uint32_t mant = (bits & 0x7FFFFFU) | 0x800000U; // [2^23, 2^24)

  if (expo == 0)    // zero or denormal: below Q24 resolution
    return 0;
  if (expo >= 255)   // inf / NaN: saturate
    return sign ? Q24_MIN_VAL : Q24_MAX_VAL;

  // value = mant * 2^(expo-150), Q24 raw = mant * 2^(expo-126)
  int32_t shift = (int32_t)expo - 126;

  uint32_t raw;
  if (shift >= 8)
    raw = 0x7FFFFFFFU; // |value| >= 256: saturate
  else if (shift >= 0)
    raw = mant << shift;
  else if (shift >= -24) {
    uint32_t half = 1U << (-shift - 1);
    raw = (mant + half) >> (-shift);
  } else
    raw = 0;

  q24_t r = (q24_t)raw;
  return sign ? -r : r;
}

static inline float q24_to_float(q24_t x) {
  if (x == 0)
    return 0.0f;

  uint32_t sign = 0;
  uint32_t a;
  if (x < 0) {
    sign = 0x80000000U;
    a = (uint32_t)(-(int64_t)x);
  } else
    a = (uint32_t)x;

  // position of the most significant bit
#if defined(__GNUC__) || defined(__clang__)
  int p = 31 - __builtin_clz(a);
#else
  int p = 0;
  while ((a >> p) > 1)
    p++;
#endif

  // normalize mantissa into [2^23, 2^24), rounding to nearest
  uint32_t m23;
  if (p >= 24)
    m23 = (a + (1U << (p - 24))) >> (p - 23);
  else if (p == 23)
    m23 = a;
  else
    m23 = a << (23 - p);

  // rounding could carry into a new exponent
  uint32_t expo;
  if (m23 >= (1U << 24)) {
    m23 >>= 1;
    expo = (uint32_t)(p + 104);
  } else
    expo = (uint32_t)(p + 103);

  // unbiased exponent of a * 2^-24 is (p - 24)
  uint32_t bits = sign | (expo << 23) | (m23 & 0x7FFFFFU);

  float f;
  memcpy(&f, &bits, 4);
  return f;
}

// ---------------------------------------------------------------------
// LUT backed transcendentals (implemented in q24_math.cpp)
// ---------------------------------------------------------------------

// tan(x) for x in [0, 1.5) rad, input clamped. The filter cutoffs and
// the "bright" coefficient stay inside this domain. Output saturates at
// tan(1.5) ~= 14.10.
q24_t q24_tan(q24_t x);

// atan(x) for the full range, |result| <= pi/2
q24_t q24_atan(q24_t x);

// (20^p - 1) / 19 for p in [0, 1] (the logsc() curve used by PluginFx)
q24_t q24_exp01(q24_t p);

// 2^y, saturates to [0, 128]
q24_t q24_exp2(q24_t y);

// log2(x) for x > 0 in Q24; x <= 0 returns Q24_LOG2_FLOOR (~ -130 dB)
q24_t q24_log2(q24_t x);

// sqrt(x) for x >= 0
q24_t q24_sqrt(q24_t x);

#endif // Q24_MATH_H_INCLUDED
