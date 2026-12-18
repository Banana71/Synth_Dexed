/**

   Copyright (c) 2013-2014 Pascal Gauthier.
   Copyright (c) 2013-2014 Filatov Vadim.

   Filter taken from the Obxd project :
     https://github.com/2DaT/Obxd

   Ported to integer only Q24 fixed point math (q24_math.h) so it runs
   on CPUs without an FPU. tan/atan are evaluated with lookup tables,
   the float parameters are converted on the bit level.

   This program is free software; you can redistribute it and/or modify
   it under the terms of the GNU General Public License as published by
   the Free Software Foundation; either version 3 of the License, or
   (at your option) any later version.

   This program is distributed in the hope that it will be useful,
   but WITHOUT ANY WARRANTY; without even the implied warranty of
   MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
   GNU General Public License for more details.

   You should have received a copy of the GNU General Public License
   along with this program; if not, write to the Free Software Foundation,
   Inc., 51 Franklin Street, Fifth Floor, Boston, MA 02110-1301  USA

*/

#include "PluginFx.h"
#include "q24_math.h"

PluginFx::PluginFx() {
  Cutoff = 1.0;
  Reso = 0.0;
  Gain = 1.0;
  aGain = 1.0;
  aGainQ = Q24_ONE;
}

void PluginFx::init(FRAC_NUM sr) {
  mm = 0;
  s1 = s2 = s3 = s4 = c = d = 0;
  R24 = 0;

  q24_t mm3 = q24_mul(mm, Q24_3);
  mmch = mm3 >> Q24_FRAC_BITS;
  mmt = mm3 - (q24_t)mmch * Q24_ONE;

  int64_t fs = (int64_t)sr; // sample rate in Hz
  if (fs < 1)
    fs = 44100;

  // rcor24 = (970/44000) * sqrt(44000/fs) = 970 / sqrt(44000*fs)
  rcor24 = q24_sqrt(q24_div_i64(940900LL, 44000LL * fs));
  rcor24Inv = q24_div(Q24_ONE, rcor24);

  // bright = tanf((fs*0.5 - 10) * pi / fs): the exact value (~1400 at
  // 44.1 kHz) is beyond the Q24 range, q24_tan() clamps it to tan(1.5)
  // ~= 14.1. The corner of this "transparency" one-pole moves from
  // 0.4997*fs to 0.4877*fs, which is inaudible.
  q24_t bright_x = Q24_PI_2 - q24_mul(q24_div_i64(10, fs), Q24_PI);
  q24_t bright = q24_tan(bright_x);
  bright_lpc = q24_div(bright, Q24_ONE + bright);

  // 15 Hz one-pole of the DC remover
  q24_t dc_c = q24_mul(q24_div_i64(15, fs), Q24_PI);
  dc_lpc = q24_div(dc_c, Q24_ONE + dc_c);

  // cutoff mapping: x = pi * (60 + g*18940) / fs with g = (20^p-1)/19
  fx_min_x = q24_mul(q24_div_i64(60, fs), Q24_PI);
  fx_range_x = q24_mul(q24_div_i64(18940, fs), Q24_PI);

  pCutoff = Q24_MIN_VAL; // force coefficient update
  pReso = Q24_MIN_VAL;

  dc_r = Q24_ONE - q24_div_i64(126, fs);
  dc_id = 0;
  dc_od = 0;

  ramp_dt = q24_div_i64(10, fs); // 100 ms
}

inline q24_t PluginFx::NR24(q24_t sample) {
  // S = (lpc*(lpc*(lpc*s1 + s2) + s3) + s4) * ml, G = lpc^4
  q24_t S = q24_mul(k1, s1) + q24_mul(k2, s2) + q24_mul(k3, s3) + q24_mul(k4, s4);
  // y = (sample - R24 * S) / (1 + R24 * G)
  return q24_mul(sample - q24_mul(R24, S), nr_fb_inv);
}

// in-place Q24 processing (1.0 == 1<<24): the DSP core used by both
// the float and the integer API
void PluginFx::process_q24(q24_t *work, uint16_t sampleSize) {
  const q24_t cutoff_q = q24_from_float(Cutoff);
  const q24_t reso_q = q24_from_float(Reso);
  const q24_t gain_q = q24_from_float(Gain);

  // don't apply the LPF if the cutoff is to maximum
  const bool filter_on = (cutoff_q != Q24_ONE);

  if (filter_on && (cutoff_q != pCutoff || reso_q != pReso)) {
    // rReso = 0.991 - logsc(1 - Reso, 0, 0.991)
    q24_t rReso = Q24_0_991 - q24_mul(q24_exp01(Q24_ONE - reso_q), Q24_0_991);
    R24 = q24_mul(Q24_3_5, rReso);

    // rCutoff = tan(pi * logsc(Cutoff, 60, 19000) / fs)
    rCutoff = q24_tan(fx_min_x + q24_mul(q24_exp01(cutoff_q), fx_range_x));

    pCutoff = cutoff_q;
    pReso = reso_q;

    q24_t g = rCutoff;
    lpc = q24_div(g, Q24_ONE + g);
    q24_t lpc2 = q24_mul(lpc, lpc);
    q24_t lpc3 = q24_mul(lpc2, lpc);
    q24_t lpc4 = q24_mul(lpc2, lpc2);
    q24_t ml = q24_div(Q24_ONE, Q24_ONE + g);
    k1 = q24_mul(lpc3, ml);
    k2 = q24_mul(lpc2, ml);
    k3 = q24_mul(lpc, ml);
    k4 = ml;
    nr_fb_inv = q24_div(Q24_ONE, Q24_ONE + q24_mul(R24, lpc4));
    out_comp = Q24_ONE + q24_mul(R24, Q24_0_45);
  }

  for (uint16_t i = 0; i < sampleSize; i++) {
    q24_t x = work[i];

    // very basic DC filter: y = x - dc_id + dc_r * y_prev
    q24_t y = x - dc_id + q24_mul(dc_r, dc_od);
    dc_id = x;
    dc_od = y;
    x = y;

    // gain (with ramping)
    if (aGainQ != gain_q) {
      if (gain_q > aGainQ)
        aGainQ = q24_min(gain_q, aGainQ + ramp_dt);
      else
        aGainQ = q24_max(gain_q, aGainQ - ramp_dt);
      x = q24_mul(x, aGainQ);
    } else if (aGainQ == 0) {
      x = 0;
    } else if (aGainQ != Q24_ONE) {
      x = q24_mul(x, aGainQ);
    }

    if (filter_on) {
      // THIS IS MY FAVORITE 4POLE OBXd FILTER

      q24_t s = x;

      // s = s - 0.45 * tptlpupw(c, s, 15, sampleRateInv)
      q24_t v = q24_mul(s - c, dc_lpc);
      q24_t lp = v + c;
      c = lp + v;
      s = s - q24_mul(Q24_0_45, lp);

      // s = tptpc(d, s, bright)
      v = q24_mul(s - d, bright_lpc);
      q24_t sb = v + d;
      d = sb + v;
      s = sb;

      q24_t y0 = NR24(s);

      // first low pass in cascade
      v = q24_mul(y0 - s1, lpc);
      q24_t res = v + s1;
      s1 = res + v;

      // damping
      s1 = q24_mul(q24_atan(q24_mul(s1, rcor24)), rcor24Inv);

      q24_t y1 = res;
      v = q24_mul(y1 - s2, lpc); // y2 = tptpc(s2, y1, g)
      q24_t y2 = v + s2;
      s2 = y2 + v;

      v = q24_mul(y2 - s3, lpc); // y3 = tptpc(s3, y2, g)
      q24_t y3 = v + s3;
      s3 = y3 + v;

      v = q24_mul(y3 - s4, lpc); // y4 = tptpc(s4, y3, g)
      q24_t y4 = v + s4;
      s4 = y4 + v;

      q24_t mc;
      switch (mmch) {
        case 0:
          mc = q24_mul(Q24_ONE - mmt, y4) + q24_mul(mmt, y3);
          break;
        case 1:
          mc = q24_mul(Q24_ONE - mmt, y3) + q24_mul(mmt, y2);
          break;
        case 2:
          mc = q24_mul(Q24_ONE - mmt, y2) + q24_mul(mmt, y1);
          break;
        default:
          mc = y1;
          break;
      }

      // half volume comp
      x = q24_mul(mc, out_comp);
    }

    work[i] = x;
  }

  aGain = q24_to_float(aGainQ);
}

// integer API: samples scaled by 2^15 (int16 range) in 32 bit
// containers, exactly the buffer domain of Dexed::getSamples()
void PluginFx::process_i15(int32_t *work, uint16_t sampleSize) {
  q24_t buf[_N_];
  for (uint16_t i = 0; i < sampleSize;) {
    uint16_t c = sampleSize - i;
    if (c > _N_)
      c = _N_;
    for (uint8_t j = 0; j < c; ++j)
      buf[j] = q24_from_pcm(work[i + j]);
    process_q24(buf, c);
    for (uint8_t j = 0; j < c; ++j)
      work[i + j] = q24_to_pcm(buf[j]);
    i += c;
  }
}

/*

  // THIS IS THE 2POLE FILTER (kept for reference, was using float math)

  for(int i=0; i < sampleSize; i++ ) {
  float s = work[i];
  s = s - 0.45*tptlpupw(c,s,15,sampleRateInv);
  s = tptpc(d,s,bright);

  //float v = ((sample- R * s1*2 - g2*s1 - s2)/(1+ R*g1*2 + g1*g2));
  float v = NR(s,g);
  float y1 = v*g + s1;
  //damping
  s1 = atanf(s1 * rcor) * rcorInv;

  float y2 = y1*g + s2;
  s2 = y2 + y1*g;

  float mc;
  if(!bandPassSw)
  mc = (1-mm)*y2 + (mm)*v;
  else
  {

  mc =2 * ( mm < 0.5 ?
  ((0.5 - mm) * y2 + (mm) * y1):
  ((1-mm) * y1 + (mm-0.5) * v)
  );
  }

  work[i] = mc;
  }

*/

float PluginFx::getGain(void)
{
  return (Gain);
}

void PluginFx::resetState()
{
  dc_id = dc_od = 0;
  s1 = s2 = s3 = s4 = c = d = 0;
}
