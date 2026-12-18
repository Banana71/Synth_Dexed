/**

   Copyright (c) 2013 Pascal Gauthier.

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

#pragma once

#include "stdint.h"
#include "synth.h"
#include "q24_math.h"

// The filter is processed entirely in Q24 fixed point (see q24_math.h)
// so no floating point unit is required. The public interface keeps the
// float parameters of the original API; they are converted on the bit
// level once per block. Audio headroom is +/-128, which is more than
// 30x the normal signal range of the engine.

class PluginFx {
    // filter states
    q24_t s1, s2, s3, s4;
    q24_t c, d;

    // 24 db multimode
    q24_t mm;
    q24_t mmt;
    int32_t mmch;

    inline q24_t NR24(q24_t sample);

    // preprocessed resonance value
    q24_t R24;
    q24_t rcor24, rcor24Inv;

    // coefficients derived from Cutoff/Reso, updated only when they change
    q24_t rCutoff;   // tan(...) = g
    q24_t lpc;       // g/(1+g)
    q24_t k1, k2, k3, k4;  // lpc^3*ml, lpc^2*ml, lpc*ml, ml
    q24_t nr_fb_inv; // 1/(1 + R24*lpc^4)
    q24_t out_comp;  // 1 + R24*0.45

    // init time constants
    q24_t bright_lpc;         // "bright" one-pole coefficient
    q24_t dc_lpc;             // 15 Hz one-pole coefficient (DC remover)
    q24_t fx_min_x, fx_range_x;  // cutoff mapping: pi*60/fs, pi*18940/fs

    q24_t dc_r;
    q24_t dc_id;
    q24_t dc_od;

    q24_t ramp_dt;
    q24_t aGainQ;             // ramped gain (Q24 mirror of the public aGain)

    // thread values; if these are different from the UI,
    // it needs to be recalculated.
    q24_t pReso;
    q24_t pCutoff;

  public:
    PluginFx();

    // this is set directly by the ui / parameter
    float Cutoff;
    float Reso;
    float Gain;

    float aGain;

    void init(FRAC_NUM sampleRate);
    // integer API: samples scaled by 2^15 (int16 range) in 32 bit
    // containers - the buffer domain of Dexed::getSamples(). All DSP
    // runs in the same Q24 core as the float API.
    void process_i15(int32_t *work, uint16_t sampleSize);
    float getGain(void);
    void resetState();

  private:
    // in-place Q24 processing (1.0 == 1<<24), used by both APIs
    void process_q24(q24_t *work, uint16_t sampleSize);
};
