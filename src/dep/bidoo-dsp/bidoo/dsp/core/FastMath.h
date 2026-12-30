#pragma once

// Polynomial stand-ins for per-sample maths, from Chourmo's src/dsp/FastMath.h (bit-identical; its
// fastExp2 and sinCycle are still to move, INVENTORY.md "Fast math").
//   fastTan: tan (w) for w in [0, 0.45 pi], sin / cos minimax polynomials, relative error < 1e-6
//            (float). Branch-free, so loops calling it vectorise. For filter coefficients that are
//            retuned per sample (a TPT g = tan (pi fc / fs)).

#include "Inline.h"

namespace bidoo::dsp
{
BIDOO_DSP_INLINE float fastTan (float w) noexcept
{
    const float z = w * w;
    const float s = w * (0.99999999890f + z * (-0.16666663667f + z * (0.0083332040472f + z * (-0.00019821962241f + z * 2.6386002623e-06f))));
    const float c = 0.99999999990f
                    + z * (-0.49999999692f + z * (0.041666650337f + z * (-0.0013888564429f + z * (2.4771914328e-05f + z * -2.6286857427e-07f))));
    return s / c;
}
} // namespace bidoo::dsp
