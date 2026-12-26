// SlyCooperDefinitive — substituto portátil de sly1-decomp include/fpu.h.
#ifndef FPU_H
#define FPU_H

#include "common.h"

struct Fpu {
    // sqrt.s do EE: raiz do valor absoluto para negativos, nunca NaN (decomp: "a port that must
    // behave the same uses sqrt(fabs(x))").
    static f32 Sqrt(f32 x) { return __builtin_sqrtf(x < 0.0f ? -x : x); }
};

#endif
