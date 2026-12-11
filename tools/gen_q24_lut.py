#!/usr/bin/env python3
"""Generate Q24 fixed point support files for Synth_Dexed.

Creates:
  src/q24_consts.h   - numeric constants (pi, log conversions, ...)
  src/q24_tables.inc - lookup tables (only included by q24_math.cpp)

The tables back q24_tan(), q24_atan() and q24_log2(). 2^x and the
logsc() curve reuse the msfa Exp2 table (exp2.cpp), so no duplicate
tables are shipped. Regenerate after changing any interval count
below:

    python3 tools/gen_q24_lut.py
"""

import math
import os

Q = 24
ONE = 1 << Q

# Interval counts (steps are powers of two, so index calculation is a shift)
TAN_INTERVALS = 768    # step 2^-9 over [0.0, 1.5] rad
ATAN_INTERVALS = 512   # step 2^-9 over [0.0, 1.0]
LOG2_INTERVALS = 256   # step 2^-8 over [0.0, 1.0]

consts = [
    ("Q24_PI", math.pi, "pi"),
    ("Q24_PI_2", math.pi / 2.0, "pi/2"),
    ("Q24_TAN_MAX_X", 1.5, "q24_tan() domain limit [rad]"),
    ("Q24_0_45", 0.45, "brightness mix"),
    ("Q24_0_991", 0.991, "max resonance"),
    ("Q24_3_5", 3.5, "R24 scale"),
    ("Q24_3", 3.0, "multimode"),
    ("Q24_0_002", 0.002, "min level time constant [s]"),
    ("Q24_0_001", 0.001, "min compression ratio"),
    ("Q24_LOG2_20", math.log2(20.0), "log2(20), exp01 base"),
    ("Q24_10LOG10_2", 10.0 * math.log10(2.0), "10*log10(2)"),
    ("Q24_20LOG10_2", 20.0 * math.log10(2.0), "20*log10(2)"),
    ("Q24_LOG2E", 1.0 / math.log(2.0), "log2(e)"),
    ("Q24_LOG2_10_OVER_20", math.log2(10.0) / 20.0, "log2(10)/20"),
    ("Q24_LOG2_10_OVER_10", math.log2(10.0) / 10.0, "log2(10)/10"),
    ("Q24_LOG2_FLOOR", -13.0 * math.log2(10.0), "log2 floor (~ -130 dB power)"),
]


def q(x):
    v = round(x * ONE)
    assert -(1 << 31) <= v < (1 << 31), x
    return v


def carray(name, vals, per_line=8):
    out = ["static const q24_t %s[%d] = {" % (name, len(vals))]
    for i in range(0, len(vals), per_line):
        out.append("  " + ", ".join(str(v) for v in vals[i:i + per_line]) + ",")
    out.append("};")
    return "\n".join(out)


# tan(x) for x = k * 2^-9, k = 0..768  (covers the filter cutoff range;
# tan(1.5) = 14.10 still fits into Q24)
tan_lut = [q(math.tan(k * 2.0 ** -9)) for k in range(TAN_INTERVALS + 1)]

# atan(x) for x = k * 2^-9, k = 0..512; |x| > 1 handled via atan(x) = pi/2 - atan(1/x)
atan_lut = [q(math.atan(k * 2.0 ** -9)) for k in range(ATAN_INTERVALS + 1)]

# log2(1+u) for u = k/256, k = 0..256 (fractional part of the mantissa)
log2_lut = [q(math.log2(1.0 + k / 256.0)) for k in range(LOG2_INTERVALS + 1)]

base = os.path.dirname(__file__)

# ---------------------------------------------------------------------
# src/q24_consts.h : numeric constants used by the fixed point code
# ---------------------------------------------------------------------
consts_out = [
    "//",
    "// File generated with tools/gen_q24_lut.py - DO NOT EDIT.",
    "//",
    "// Q24 (24 fractional bits) constants for FPU-less fixed point math.",
    "//",
    "",
]
for name, val, desc in consts:
    consts_out.append("#define %-22s %12d  // %s" % (name, q(val), desc))
consts_out.append("")

consts_path = os.path.join(base, "..", "src", "q24_consts.h")
with open(consts_path, "w") as f:
    f.write("\n".join(consts_out))
print("wrote %s (%d bytes)" % (os.path.normpath(consts_path), os.path.getsize(consts_path)))

# ---------------------------------------------------------------------
# src/q24_tables.inc : lookup tables (only included by q24_math.cpp)
# ---------------------------------------------------------------------
out = [
    "//",
    "// File generated with tools/gen_q24_lut.py - DO NOT EDIT.",
    "//",
    "// Q24 (24 fractional bits) lookup tables for FPU-less fixed point",
    "// math, used by PluginFx and Compressor. 2^x and the logsc() curve",
    "// reuse the msfa Exp2 table (exp2.cpp) and have no entry here.",
    "//",
    "",
    "#define Q24_TAN_INTERVALS   %d" % TAN_INTERVALS,
    "#define Q24_ATAN_INTERVALS  %d" % ATAN_INTERVALS,
    "#define Q24_LOG2_INTERVALS %d" % LOG2_INTERVALS,
    "",
    carray("q24_tan_lut", tan_lut),
    "",
    carray("q24_atan_lut", atan_lut),
    "",
    carray("q24_log2_lut", log2_lut),
    "",
]

out_path = os.path.join(base, "..", "src", "q24_tables.inc")
with open(out_path, "w") as f:
    f.write("\n".join(out))
print("wrote %s (%d bytes)" % (os.path.normpath(out_path), os.path.getsize(out_path)))
