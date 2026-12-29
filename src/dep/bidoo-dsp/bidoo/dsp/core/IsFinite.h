// isFiniteFast, the finite test of the per-sample guards (F-1602, F-1614). Kept apart from Math.h (which includes it)
// so a header that needs only this brings no kPi or other names into a plugin that has its own.
#pragma once

#include "Inline.h"
#include <cmath>
#include <limits>

namespace bidoo::dsp
{
// True for every finite value, false for NaN and +-inf: std::isfinite for the per-sample path.
// MSVC compiles std::isfinite to integer work on the bits (a move out of the float register, a mask,
// a compare); |x| <= the largest finite value stays in the float unit, a mask and one compare that a
// NaN fails (F-1602: the guards of F-1088 / F-1096 cost about x1.2 of a plugin's CPU). Exact for every
// value, without -ffast-math / -ffinite-math-only (never set here: section 3b of the skill).
template <typename T>
BIDOO_DSP_INLINE bool isFiniteFast (T x) noexcept { return std::fabs (x) <= std::numeric_limits<T>::max(); }
} // namespace bidoo::dsp
