#pragma once
// Stub for arm_neon.h — not needed on x86_64 builds.
// The Dexed engine uses NEON intrinsics only in fm_op_kernel.cpp
// for ARM targets; on x86_64 we fall back to scalar code paths.
