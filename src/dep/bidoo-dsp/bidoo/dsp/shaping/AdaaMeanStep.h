#pragma once

// The first-order ADAA mean step shared by the oversampled drives' lanes (AdaaDriveLaneT in
// oversampling/IirAdaaDrive.h, AdaaZeroDelayLaneT in oversampling/AdaaZeroDelay.h): the curve's mean
// over the segment from the previous input to the new one, (F1 (v) - F1 (x)) / (v - x), with the
// difference quotient in T; where successive inputs are too close to divide by (relative threshold
// `tiny`) the curve at the midpoint instead. The lanes add their make-up FIR after it.
//
// T: the precision of the previous input, its antiderivative and their difference quotient: float
// (1e-3 threshold, error floor near -95 dB: FadaBox's 2x drives, bit for bit) or double (1e-5
// threshold, floor far below -120 dB: 4x / 8x drives, Potion's distortion).
// Unlike shaping/Adaa.h's adaa() (plain double state, its own threshold), this keeps each lane's
// historical arithmetic exactly; the lanes derive from it so their members x and F stay public.

#include <bidoo/dsp/core/Inline.h>

#include <cmath>

namespace bidoo::dsp
{
template <typename T = double>
struct AdaaMeanStepT
{
    static constexpr T tiny = sizeof (T) == sizeof (float) ? (T) 1.0e-3 : (T) 1.0e-5;
    T x = 0, F = 0; // the previous input and its antiderivative

    // The curve's mean from the previous input to v. shape: float -> float; anti may return double.
    template <typename Shape, typename Anti>
    BIDOO_DSP_INLINE float mean (float v, Shape&& shape, Anti&& anti) noexcept
    {
        const T fv = (T) anti (v);
        const T d = (T) v - x;
        float y;
        if (std::abs (d) > tiny * ((T) 1 + std::abs ((T) v) + std::abs (x)))
            y = (float) ((fv - F) / d);
        else
            y = (float) shape ((float) ((T) 0.5 * ((T) v + x))); // ill-conditioned: the midpoint
        x = (T) v;
        F = fv;
        return y;
    }

    // After the curve changed (another curve, or its parameters): the next difference compares like
    // with like (the new antiderivative at the last input) instead of clicking.
    template <typename Anti>
    void rebase (Anti&& anti) noexcept { F = (T) anti ((float) x); }
    void reset() noexcept { *this = AdaaMeanStepT {}; }
};
using AdaaMeanStep = AdaaMeanStepT<double>;
using AdaaMeanStepF = AdaaMeanStepT<float>;
} // namespace bidoo::dsp
