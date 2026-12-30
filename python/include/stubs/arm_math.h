#pragma once
#include <cstdint>
#include <cmath>
#include <algorithm>

typedef float float32_t;
typedef int16_t q15_t;
typedef int32_t q31_t;
typedef bool boolean;

// Arduino-style constrain that handles mixed integer types
template<typename T, typename L, typename H>
T constrain(T amt, L low, H high) {
    return (amt < low) ? static_cast<T>(low) : ((amt > high) ? static_cast<T>(high) : amt);
}

// NOTE: no millis() here - synth.h provides the monotonic-clock
// fallback for non-Arduino hosts itself; a second definition here
// would collide with it in the same translation unit

static inline void arm_fill_f32(float32_t value, float32_t *pDst, uint32_t blockSize) {
    for (uint32_t i = 0; i < blockSize; i++) {
        pDst[i] = value;
    }
}

static inline void arm_float_to_q15(const float32_t *pSrc, q15_t *pDst, uint32_t blockSize) {
    for (uint32_t i = 0; i < blockSize; i++) {
        float val = pSrc[i] * 32768.0f;
        if (val > 32767.0f) val = 32767.0f;
        if (val < -32768.0f) val = -32768.0f;
        pDst[i] = (q15_t)val;
    }
}

static inline void arm_scale_f32(const float32_t *pSrc, float32_t scale, float32_t *pDst, uint32_t blockSize) {
    for (uint32_t i = 0; i < blockSize; i++) {
        pDst[i] = pSrc[i] * scale;
    }
}

static inline void arm_mult_f32(const float32_t *pSrcA, const float32_t *pSrcB, float32_t *pDst, uint32_t blockSize) {
    for (uint32_t i = 0; i < blockSize; i++) {
        pDst[i] = pSrcA[i] * pSrcB[i];
    }
}

static inline void arm_add_f32(const float32_t *pSrcA, const float32_t *pSrcB, float32_t *pDst, uint32_t blockSize) {
    for (uint32_t i = 0; i < blockSize; i++) {
        pDst[i] = pSrcA[i] + pSrcB[i];
    }
}

static inline void arm_sub_f32(const float32_t *pSrcA, const float32_t *pSrcB, float32_t *pDst, uint32_t blockSize) {
    for (uint32_t i = 0; i < blockSize; i++) {
        pDst[i] = pSrcA[i] - pSrcB[i];
    }
}

static inline void arm_offset_f32(const float32_t *pSrc, float32_t offset, float32_t *pDst, uint32_t blockSize) {
    for (uint32_t i = 0; i < blockSize; i++) {
        pDst[i] = pSrc[i] + offset;
    }
}

// Stub biquad filter types and functions for non-ARM builds
typedef struct {
    float numStages;
    float *pState;
    float *pCoeffs;
} arm_biquad_casd_df1_inst_f32;

static inline void arm_biquad_cascade_df1_f32(arm_biquad_casd_df1_inst_f32 *S, const float32_t *pSrc, float32_t *pDst, uint32_t blockSize) {
    for (uint32_t i = 0; i < blockSize; i++) {
        pDst[i] = pSrc[i];
    }
}

static inline void arm_biquad_cascade_df1_init_f32(arm_biquad_casd_df1_inst_f32 *S, uint32_t numStages, const float32_t *pCoeffs, float32_t *pState) {
    S->numStages = (float)numStages;
    S->pCoeffs = (float*)pCoeffs;
    S->pState = pState;
}

static inline int32_t signed_saturate_rshift(int32_t val, int32_t bits, int32_t rshift) {
    int32_t out = val >> rshift;
    int32_t max = 1 << (bits - 1);
    if (out >= 0) {
        if (out > max - 1) out = max - 1;
    } else {
        if (out < -max) out = -max;
    }
    return out;
}
