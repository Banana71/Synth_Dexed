/* From https://github.com/chipaudette/OpenAudio_ArduinoLibrary */

/*
   AudioEffectCompressor

   Created: Chip Audette, Dec 2016 - Jan 2017
   Purpose; Apply dynamic range compression to the audio stream.
            Assumes floating-point data.

   This processes a single stream fo audio data (ie, it is mono)

   Ported to integer only Q24 fixed point math (q24_math.h) so it runs
   on CPUs without an FPU: level detection, dB conversion and gain
   smoothing are all done with lookup tables and integer arithmetic.
   The public API keeps the float parameters of the original code.

   MIT License.  use at your own risk.
*/

#ifndef _COMPRESSOR_H
#define _COMPRESSOR_H

#include <inttypes.h>
#include <stdio.h>
#include "q24_math.h"

#define MAX_LEN 2048

// default parameter set of the compressor, applied by
// setDefaultValues() (i.e. on every Compressor construction).
// Override by defining them before including compressor.h/dexed.h.
//
// The pre-gain is anchored to the loudest engine state (a 16 voice
// wall at full velocity peaks at ~-8 dBFS with an ~11.5 dB crest): it
// lifts that state so its peaks land just under the int16 ceiling
// while the level detector (threshold below the wall's smoothed
// level) only grazes gain reduction there - normal playing passes
// uncompressed. Makeup gain 0 dB: the pre-gain already provides the
// loudness.
#ifndef DEXED_COMP_PRE_GAIN_DB
#define DEXED_COMP_PRE_GAIN_DB 10.5   // lift the engine level, wall peaks just under full scale
#endif
#ifndef DEXED_COMP_THRESH_DBFS
#define DEXED_COMP_THRESH_DBFS -20.0  // just below the wall's smoothed level: limiting only grazes
#endif
#ifndef DEXED_COMP_RATIO
#define DEXED_COMP_RATIO 8.0
#endif
#ifndef DEXED_COMP_ATTACK_SEC
#define DEXED_COMP_ATTACK_SEC 0.005
#endif
#ifndef DEXED_COMP_RELEASE_SEC
#define DEXED_COMP_RELEASE_SEC 0.2
#endif
#ifndef DEXED_COMP_MAKEUP_DB
#define DEXED_COMP_MAKEUP_DB 0.0
#endif

class Compressor
{
  //GUI: inputs:1, outputs:1  //this line used for automatic generation of GUI node
  public:
    //constructor
    Compressor(const float sample_rate_Hz) {
      setDefaultValues(sample_rate_Hz);
      resetStates();
    };

    void setDefaultValues(const float sample_rate_Hz) {
      setPreGain_dB(DEXED_COMP_PRE_GAIN_DB);  // lift the engine level into the detector range
      setThresh_dBFS(DEXED_COMP_THRESH_DBFS); //set the default value for the threshold for compression
      setCompressionRatio(DEXED_COMP_RATIO);  //set the default copression ratio
      setAttack_sec(DEXED_COMP_ATTACK_SEC, sample_rate_Hz);  //default to this value
      setRelease_sec(DEXED_COMP_RELEASE_SEC, sample_rate_Hz); //default to this value
      setMakeupGain_dB(DEXED_COMP_MAKEUP_DB);
      setHPFilterCoeff((uint32_t)sample_rate_Hz);
      enableHPFilter(true);  //enable the HP filter to remove any DC offset from the audio
    }

    //here's the method that does all the work. It runs as a single fused
    //per-sample loop in Q24, so no temporary blocks have to be buffered.
    //The buffer is in the integer "PCM" domain: samples scaled by 2^15
    //(int16 range) in 32 bit containers, see q24_math.h.
    void doCompression(int32_t *audio_block, uint16_t len) {
      if (!audio_block) {
        printf("No audio_block available for Compressor!\n");
        return;
      }

      if (len > MAX_LEN) {
        printf("Compressor::doCompression() parameter len = %d is larger than predefined %d\n", len, MAX_LEN);
        return;
      }

      const bool hp = use_HP_prefilter;
      const bool pre = (pre_gain > 0 && pre_gain != Q24_ONE);
      const bool has_makeup_gain = (makeup_gain != Q24_ONE);

      const q24_t c1 = level_lp_const;
      const q24_t c2 = Q24_ONE - level_lp_const;
      const q24_t oma = Q24_ONE - attack_const;
      const q24_t omr = Q24_ONE - release_const;

      for (uint16_t i = 0; i < len; i++) {
        q24_t x = q24_from_pcm(audio_block[i]);

        //apply a high-pass filter to get rid of the DC offset
        if (hp) {
          // direct form 1 biquad
          q24_t y = q24_mul(hp_coeff[0], x)
                  + q24_mul(hp_coeff[1], hp_state[0])
                  + q24_mul(hp_coeff[2], hp_state[1])
                  + q24_mul(hp_coeff[3], hp_state[2])
                  + q24_mul(hp_coeff[4], hp_state[3]);
          hp_state[1] = hp_state[0];
          hp_state[0] = x;
          hp_state[3] = hp_state[2];
          hp_state[2] = y;
          x = y;
        }

        //apply the pre-gain...a negative or unity gain value will disable
        if (pre)
          x = q24_mul(x, pre_gain);

        //calculate the level of the audio (ie, calculate a smoothed
        //version of the signal power)
        q24_t wav_pow = q24_mul(x, x);
        q24_t level_pow = q24_mul(c1, prev_level_lp_pow) + q24_mul(c2, wav_pow);

        //save the state of the first-order low-pass filter. Q24 has no
        //denormals, so the "1e-13" floor of the original code is covered
        //by the log2 floor below.
        prev_level_lp_pow = level_pow;

        //convert the signal power to dB: 10*log10(pow)
        q24_t level_dB = q24_mul(q24_log2(level_pow), Q24_10LOG10_2);

        //how much are we above the compression threshold?
        q24_t above_thresh_dB = q24_sat((int64_t)level_dB - thresh_dBFS);

        //compute the instantaneous gain: level * (1/ratio - 1), which
        //is the difference between the target level and the original
        //level
        q24_t gain_dB = q24_mul(above_thresh_dB, inv_cr_m1);

        //limit the target gain to attenuation only (this part of the
        //compressor should not make things louder!)
        if (gain_dB > 0)
          gain_dB = 0;

        //smooth the gain using the attack or release constants
        q24_t smoothed_dB = (gain_dB < prev_gain_dB) ?
          q24_mul(attack_const, prev_gain_dB) + q24_mul(oma, gain_dB) :
          q24_mul(release_const, prev_gain_dB) + q24_mul(omr, gain_dB);
        prev_gain_dB = smoothed_dB;

        //convert from dB to linear gain: gain = 10^(gain_dB/20)
        q24_t gain = q24_exp2(q24_mul(smoothed_dB, Q24_LOG2_10_OVER_20));
        if (has_makeup_gain)
          gain = q24_mul(gain, makeup_gain);

        audio_block[i] = q24_to_pcm(q24_mul(x, gain));
      }
    }

    //methods to set parameters of this module
    void resetStates(void) {
      prev_level_lp_pow = Q24_ONE;
      prev_gain_dB = 0;

      //reset the HP filter states
      hp_state[0] = hp_state[1] = hp_state[2] = hp_state[3] = 0;
    }

    void setPreGain(float g) {  pre_gain = q24_from_float(g);  }
    void setPreGain_dB(float gain_dB) { pre_gain = q24_exp2(q24_mul(q24_from_float(gain_dB), Q24_LOG2_10_OVER_20)); }
    void setMakeupGain(float g) { makeup_gain = q24_from_float(g); }
    void setMakeupGain_dB(float gain_dB) { makeup_gain = q24_exp2(q24_mul(q24_from_float(gain_dB), Q24_LOG2_10_OVER_20)); }

    void setCompressionRatio(float cr) {
      comp_ratio = q24_max(Q24_0_001, q24_from_float(cr)); //limit to positive values
      inv_cr_m1 = q24_div(Q24_ONE, comp_ratio) - Q24_ONE;
      updateThresholdAndCompRatioConstants();
    }

    void setAttack_sec(float a, float fs_Hz) {
      attack_sec = q24_from_float(a);
      attack_const = exp_neg_inv(attack_sec, fs_Hz);

      //also update the time constant for the envelope extraction
      updateLevelTimeConst(fs_Hz);  //make the level time-constant one-fifth the gain time constants
    }

    void setRelease_sec(float r, float fs_Hz) {
      release_sec = q24_from_float(r);
      release_const = exp_neg_inv(release_sec, fs_Hz);

      //also update the time constant for the envelope extraction
      updateLevelTimeConst(fs_Hz);  //make the level time-constant one-fifth the gain time constants
    }

    void setLevelTimeConst_sec(float t_sec, float fs_Hz) {
      const q24_t min_t_sec = Q24_0_002;  //this is the minimum allowed value
      level_lp_sec = q24_max(min_t_sec, q24_from_float(t_sec));
      level_lp_const = exp_neg_inv(level_lp_sec, fs_Hz);
    }

    void setThresh_dBFS(float val) {
      thresh_dBFS = q24_from_float(val);
      setThreshPow(q24_exp2(q24_mul(thresh_dBFS, Q24_LOG2_10_OVER_10)));
    }
    void enableHPFilter(bool flag) { use_HP_prefilter = flag; };

    //methods to return information about this module
    float getPreGain_dB(void) { return q24_to_float(q24_mul(q24_log2(pre_gain), Q24_20LOG10_2));  }
    float getMakeupGain_dB(void) { return q24_to_float(q24_mul(q24_log2(makeup_gain), Q24_20LOG10_2)); }
    float getAttack_sec(void) {  return q24_to_float(attack_sec); }
    float getRelease_sec(void) { return q24_to_float(release_sec); }
    float getLevelTimeConst_sec(void) { return q24_to_float(level_lp_sec); }
    float getThresh_dBFS(void) { return q24_to_float(thresh_dBFS); }
    float getCompressionRatio(void) { return q24_to_float(comp_ratio); }
    float getCurrentLevel_dBFS(void) { return q24_to_float(q24_mul(q24_log2(prev_level_lp_pow), Q24_10LOG10_2)); }
    float getCurrentGain_dB(void) { return q24_to_float(prev_gain_dB); }

    void setHPFilterCoeff_N2IIR_Matlab(float b0, float b1, float b2, float a1, float a2){
      //https://www.keil.com/pack/doc/CMSIS/DSP/html/group__BiquadCascadeDF1.html#ga8e73b69a788e681a61bccc8959d823c5
      //Use matlab to compute the coeff for HP at 20Hz: [b,a]=butter(2,20/(44100/2),'high'); %assumes fs_Hz = 44100
      hp_coeff[0] = q24_from_float(b0);   hp_coeff[1] = q24_from_float(b1);  hp_coeff[2] = q24_from_float(b2); //here are the matlab "b" coefficients
      hp_coeff[3] = q24_from_float(-a1);   hp_coeff[4] = q24_from_float(-a2); //the DSP needs the "a" terms to have opposite sign vs Matlab
    }

  private:
    //state-related variables
    q24_t prev_level_lp_pow = Q24_ONE;
    q24_t prev_gain_dB = 0; //last gain^2 used

    //HP filter state-related variables
    q24_t hp_coeff[5] = {Q24_ONE, 0, 0, 0, 0}; //no filtering. actual filter coeff set later
    q24_t hp_state[4] = {0, 0, 0, 0}; //x[n-1], x[n-2], y[n-1], y[n-2]
    void setHPFilterCoeff(uint32_t fs_Hz) {
      //https://www.keil.com/pack/doc/CMSIS/DSP/html/group__BiquadCascadeDF1.html#ga8e73b69a788e681a61bccc8959d823c5
      //Use matlab or octave to compute the coeff for HP at 20Hz: [b,a]=butter(2,20/(44100/2),'high'); %assumes fs_Hz = 44100

      switch (fs_Hz)
      {
        case 22050:
          setHPFilterCoeff_N2IIR_Matlab(
            9.959782830249141e-01, -1.991956566049828e+00, 9.959782830249141e-01,
            -1.991940391776998e+00, 9.919727403226575e-01);
          break;
        case 24000:
          setHPFilterCoeff_N2IIR_Matlab(
            9.963044429693491e-01, -1.992608885938698e+00, 9.963044429693491e-01,
            -1.992595228750302e+00, 9.926225431270951e-01);
          break;
        case 44100:
          setHPFilterCoeff_N2IIR_Matlab(
            9.979871156751189e-01, -1.995974231350238e+00, 9.979871156751189e-01,
            -1.995970179642828e+00, 9.959782830576472e-01);
          break;
        case 48000:
          setHPFilterCoeff_N2IIR_Matlab(
            9.981505111904518e-01, -1.996301022380904e+00, 9.981505111904518e-01,
            -1.996297601769122e+00, 9.963044429926857e-01);
          break;
        case 88200:
          setHPFilterCoeff_N2IIR_Matlab(
            9.989930508651776e-01, -1.997986101730355e+00, 9.989930508651776e-01,
            -1.997985087783538e+00, 9.979871156771721e-01);
          break;
        case 96000:
          setHPFilterCoeff_N2IIR_Matlab(
            9.990748276239033e-01, -1.998149655247807e+00, 9.990748276239033e-01,
            -1.998148799303698e+00, 9.981505111919150e-01);
          break;
        case 192000:
          setHPFilterCoeff_N2IIR_Matlab(
            9.995373067694786e-01, -1.999074613538957e+00, 9.995373067694786e-01,
            -1.999074399453921e+00, 9.990748276239949e-01);
          break;
        case 384000:
          setHPFilterCoeff_N2IIR_Matlab(
            9.997686266179210e-01, -1.999537253235842e+00, 9.997686266179210e-01,
            -1.999537199702199e+00, 9.995373067694845e-01);
          break;
        default:
          printf("Synth_Dexed: compressor: unable to enable high-pass filter (samplerate %" PRIu32 " Hz is not supported)", fs_Hz);
      }

    }

    // exp(-1 / (t * fs)) in Q24 with t in Q24 and fs in Hz
    static q24_t exp_neg_inv(q24_t t_q24, float fs_Hz) {
      int64_t den = (int64_t)t_q24 * (int64_t)fs_Hz; // t*fs, scaled by 2^24
      if (den <= 0)
        return 0; // degenerate time constant: instant attack/release
      // z = -1/(t*fs)
      q24_t z = q24_div_i64(-(1LL << 24), den);
      return q24_exp2(q24_mul(z, Q24_LOG2E));
    }

    // level time constant: one-fifth of the smaller gain time constant
    void updateLevelTimeConst(float fs_Hz) {
      // dividing the raw Q24 value by 5 divides the represented value by 5
      q24_t t = q24_min(attack_sec, release_sec) / 5;
      level_lp_sec = q24_max(Q24_0_002, t);
      level_lp_const = exp_neg_inv(level_lp_sec, fs_Hz);
    }

    //private parameters related to gain calculation
    q24_t attack_const, release_const, level_lp_const; //used in doCompression().  set by setAttack_sec() and setRelease_sec();
    q24_t comp_ratio_const, thresh_pow_FS_wCR;  //used in calcGain();  set in updateThresholdAndCompRatioConstants()
    q24_t inv_cr_m1 = 0; // 1/ratio - 1, used for the instantaneous target gain
    void updateThresholdAndCompRatioConstants(void) {
      comp_ratio_const = Q24_ONE - q24_div(Q24_ONE, comp_ratio);
      thresh_pow_FS_wCR = q24_exp2(q24_mul(q24_log2(thresh_pow_FS), comp_ratio_const));
    }

    //settings
    q24_t attack_sec = 0, release_sec = 0, level_lp_sec = 0;
    q24_t thresh_dBFS = 0;  //threshold for compression, relative to digital full scale
    q24_t thresh_pow_FS = Q24_ONE;  //same as above, but not in dB
    void setThreshPow(q24_t t_pow) {
      thresh_pow_FS = t_pow;
      updateThresholdAndCompRatioConstants();
    }
    q24_t comp_ratio = Q24_ONE;  //compression ratio
    q24_t pre_gain = -Q24_ONE;  //gain to apply before the compression.  negative value disables
    q24_t makeup_gain = Q24_ONE; //gain to apply after the compression. 1.0f has no effect
    bool use_HP_prefilter;

};

#endif // _COMPRESSOR_H
