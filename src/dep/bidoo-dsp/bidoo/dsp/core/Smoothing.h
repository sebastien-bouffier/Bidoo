#pragma once

// Parameter smoothing.
//  - LinearRamp / MultiplicativeRamp: drop-in replacements for SmoothedValue<T, Linear> and
//    <T, Multiplicative>. Same member names and the same arithmetic, sample for sample, so a
//    plugin switching over sounds identical.
//  - OnePoleSmoother: exponential approach (time constant in ms), for values that keep moving.
//  - BlockRamp: a linear ramp across one control block that ends on its accumulated value
//    (from Crame), with cur and step public for hand-unrolled loops.

#include "Inline.h"
#include "Math.h" // isFiniteFast
#include <cmath>
#include <cstdint>
#include <cstring>
#include <type_traits>
#include <bidoo/dsp/core/SampleRate.h>

namespace bidoo::dsp
{
namespace detail
{
template <typename T, bool multiplicative>
class Ramp
{
public:
    Ramp() noexcept = default;
    explicit Ramp (T initial) noexcept : current (initial), target (initial) {}

    // Ramp length in seconds at this sample rate; jumps to the target.
    void reset (double sampleRate, double rampLengthSeconds) noexcept
    {
        if (! isFiniteFast (rampLengthSeconds * sampleRate))
            return;
        reset ((int) std::floor (rampLengthSeconds * sampleRate));
    }

    // Ramp length in samples; jumps to the target.
    void reset (int numSteps) noexcept
    {
        stepsToTarget = numSteps;
        setCurrentAndTargetValue (target);
    }

    // A NaN or an infinite value is ignored everywhere here (it would stay in current, F-1096).
    void setCurrentAndTargetValue (T v) noexcept
    {
        if (! isFiniteFast (v))
            return;
        target = current = v;
        countdown = 0;
    }

    void setTargetValue (T v) noexcept
    {
        if (v == target || ! isFiniteFast (v))
            return;
        if (stepsToTarget <= 0)
        {
            setCurrentAndTargetValue (v);
            return;
        }
        target = v;
        countdown = stepsToTarget;
        setStepSize();
    }

    BIDOO_DSP_INLINE T getNextValue() noexcept
    {
        if (! isSmoothing())
            return target;
        --countdown;
        if (isSmoothing())
        {
            if constexpr (multiplicative)
                current *= step;
            else
                current += step;
        }
        else
            current = target;
        return current;
    }

    T skip (int numSamples) noexcept
    {
        if (numSamples >= countdown)
        {
            setCurrentAndTargetValue (target);
            return target;
        }
        if constexpr (multiplicative)
            current *= (T) std::pow (step, (T) numSamples);
        else
            current += step * (T) numSamples;
        countdown -= numSamples;
        return current;
    }

    // Multiplies `samples` by the ramp (as SmoothedValue::applyGain on one channel).
    void applyGain (T* samples, int numSamples) noexcept
    {
        if (isSmoothing())
            for (int i = 0; i < numSamples; ++i)
                samples[i] *= getNextValue();
        else
            for (int i = 0; i < numSamples; ++i)
                samples[i] *= target;
    }

    bool isSmoothing() const noexcept { return countdown > 0; }
    T getCurrentValue() const noexcept { return current; }
    T getTargetValue() const noexcept { return target; }

private:
    void setStepSize() noexcept
    {
        if constexpr (multiplicative)
            step = (T) std::exp ((std::log (std::abs (target)) - std::log (std::abs (current))) / (T) countdown);
        else
            step = (target - current) / (T) countdown;
    }

    T current {}, target {}, step {};
    int countdown = 0, stepsToTarget = 0;
};
} // namespace detail

template <typename T>
using LinearRamp = detail::Ramp<T, false>;

// For gains and frequencies: equal ratios per sample. Never ramp through or to 0.
template <typename T>
using MultiplicativeRamp = detail::Ramp<T, true>;

// One thread: the setters and next() run on the thread that plays it (the audio thread), as the kit's ParamSmooth
// and Bourriho do. A setter called from another thread could be lost to the still flag (F-1602) and the value stay
// short of its target.
template <typename T>
class OnePoleSmoother
{
public:
    // Time constant in ms (63 % of the way after that time).
    // A NaN or an infinite time, rate, target or value is ignored (the last one holds): it would stay
    // in the value for good (F-1096).
    void prepare (double sampleRate, double timeMs) noexcept
    {
        sampleRate = safeSampleRate (sampleRate); // a NaN, an infinite, a zero or a negative rate reads as 48 kHz (F-1096)
        if (! (isFiniteFast (timeMs) && isFiniteFast (sampleRate)))
            return;
        coeff = timeMs <= 0.0 ? (T) 0 : (T) std::exp (-1.0 / (0.001 * timeMs * sampleRate));
        moving = 1;
    }

    void setCurrentAndTarget (T v) noexcept
    {
        if (isFiniteFast (v))
        {
            value = targetValue = v;
            moving = 1;
        }
    }
    BIDOO_DSP_INLINE void setTarget (T v) noexcept
    {
        if (bitsOf (v) != bitsOf (targetValue) && isFiniteFast (v))
        {
            targetValue = v;
            moving = 1;
        }
    }

    BIDOO_DSP_INLINE T next() noexcept
    {
        if (moving != 0)
            step();
        return value;
    }

    // Moves toward `target` and returns the new value.
    BIDOO_DSP_INLINE T next (T target) noexcept
    {
        // One test inline for the usual call, a still smoother given its own target again, and the
        // moving step out of line (F-1602: two tests, the snap's arithmetic on every call or the whole
        // step inline cost Bourriho 5-20 % more than the plain step of 7106547).
        if (((bitsOf (target) ^ bitsOf (targetValue)) | moving) != 0)
            moveTo (target);
        return value;
    }

    T getCurrentValue() const noexcept { return value; }
    T getTargetValue() const noexcept { return targetValue; }

    // The value alone (the target is left as it is), for peak followers that write their own state.
    void setCurrentValue (T v) noexcept
    {
        if (isFiniteFast (v))
        {
            value = v;
            moving = 1;
        }
    }
    // The pole: value moves to target + coefficient * (value - target) each step. 0 = no smoothing.
    T getCoefficient() const noexcept { return coeff; }
    void setCoefficient (T c) noexcept
    {
        if (bitsOf (c) != bitsOf (coeff) && isFiniteFast (c))
        {
            coeff = c;
            moving = 1;
        }
    }

private:
    static_assert (sizeof (T) == 4 || sizeof (T) == 8, "float or double");
    using Bits = std::conditional_t<sizeof (T) == 4, std::uint32_t, std::uint64_t>;

    // the bits (a numeric compare would take a -0 for a +0); a NaN differs from every finite value
    static BIDOO_DSP_INLINE Bits bitsOf (T x) noexcept
    {
        Bits b;
        std::memcpy (&b, &x, sizeof (T));
        return b;
    }

    BIDOO_DSP_NOINLINE void moveTo (T target) noexcept
    {
        if (isFiniteFast (target))
            targetValue = target;
        step();
    }

    BIDOO_DSP_INLINE void step() noexcept
    {
        T v = targetValue + coeff * (value - targetValue);
        // The exponential never arrives: within 1e-6 of the target (relative, 1e-9 absolute) it is there
        if (std::fabs (v - targetValue) <= (T) 1.0e-6 * std::fabs (targetValue) + (T) 1.0e-9)
            v = targetValue;
        // A step under half a unit in the last place rounds back to the value, short of the target (in float, 0.007 %
        // at 50 ms, 0.3 % at 2 s): from there it goes on one unit at a time until the line above takes it (F-1613).
        // A coefficient of 1 or more never moves it (1 holds).
        else if (v == value && coeff < (T) 1)
            v = std::nextafter (value, targetValue);
        // Still once a step gives back the bits it started from: the step depends on value, target
        // and coeff alone, so with the same target and coefficient every next step gives them again,
        // and next() skips it until one changes.
        moving = bitsOf (v) ^ bitsOf (value);
        value = v;
    }

    T coeff {}, value {}, targetValue {};
    Bits moving = 1; // 0: still, next() would give `value` again (see step())
};

// The other one-pole form, z += a (x - z) with a = 1 - exp (-1 / (tau fs)): the arithmetic of the
// plugins' inline smoothers and followers (Mangle Smooth, Mistral FX, Grotte, Calanque, Potion,
// Xpresso GainSmoother, Chourmo OutputStage Smoother...). OnePoleSmoother computes
// target + c (value - target) instead, which is the same filter but rounds differently, so those
// smoothers could not merge without a sound change; this one can, bit for bit.
//   T     the state and coefficient type (float or double).
//   ExpT  the type the coefficient is computed in (a float exp and a double exp round differently).
// snapEps > 0 lands exactly on the target once |x - z| < snapEps (Chourmo: "off" really is silent).
// A plugin that computes its coefficient another way passes it to setCoefficient.
template <typename T, typename ExpT = T>
class IncrementalSmoother
{
public:
    // a = 1 - exp (-1 / (tau fs)), tau in seconds, every step in ExpT. tau <= 0: no smoothing (a = 1).
    static T coefficientFor (double sampleRate, double tauSeconds) noexcept
    {
        if (! (tauSeconds > 0.0))
            return (T) 1;
        return (T) ((ExpT) 1 - std::exp ((ExpT) -1 / ((ExpT) tauSeconds * (ExpT) sampleRate)));
    }

    // The same with tau already in samples (tau fs taken by the caller, in double), as Mangle's
    // 1 - exp (-1.0f / (float) (0.015 * sr)): the product rounded once in double, then the rest in
    // ExpT, which is not what coefficientFor gives with a float ExpT. samples <= 0: a = 1.
    static T coefficientForSamples (double tauSamples) noexcept
    {
        if (! (tauSamples > 0.0))
            return (T) 1;
        return (T) ((ExpT) 1 - std::exp ((ExpT) -1 / (ExpT) tauSamples));
    }

    // Time constant in ms, as OnePoleSmoother::prepare (63 % of the way after that time).
    void prepare (double sampleRate, double timeMs, T snap = (T) 0) noexcept
    {
        sampleRate = safeSampleRate (sampleRate); // a NaN, an infinite, a zero or a negative rate reads as 48 kHz (F-1096)
        a = coefficientFor (sampleRate, 0.001 * timeMs);
        snapEps = snap;
    }

    // A NaN or an infinite coefficient, value or input is ignored (the last one holds): it would stay in
    // z for good (F-1096).
    void setCoefficient (T c) noexcept
    {
        if (isFiniteFast (c))
            a = c;
    }
    T getCoefficient() const noexcept { return a; }
    void setSnap (T eps) noexcept { snapEps = eps; }

    void setCurrentValue (T v) noexcept
    {
        if (isFiniteFast (v))
            z = v;
    }
    T getCurrentValue() const noexcept { return z; }

    BIDOO_DSP_INLINE T next (T x) noexcept
    {
        if (! isFiniteFast (x))
            return z;
        z += a * (x - z);
        if (snapEps > (T) 0 && std::abs (x - z) < snapEps)
            z = x;
        return z;
    }

private:
    T a = (T) 1, z {}, snapEps {};
};

// A linear ramp from the last target to a new one across one control block (from Crame's Ramp).
// Unlike LinearRamp, it does not snap to the target on the block's last sample: it ends on the
// accumulated sum cur + n * step, and the target is only taken up at the next setTarget, so
// moving a plugin's per-block ramp here keeps its renders bit for bit. cur and step are public
// so oversampled stages can walk the ramp in their own unrolled loops (and write cur = target
// when they skip a block).
struct BlockRamp
{
    float cur = 0.0f, step = 0.0f, target = 0.0f;

    void reset (float v) noexcept
    {
        cur = target = v;
        step = 0.0f;
    }

    // Starts the next block at the previous target and spreads the move over n samples.
    // A NaN or an infinite target is ignored: the ramp holds on the last one.
    void setTarget (float t, int n) noexcept
    {
        if (! isFiniteFast (t))
            t = target;
        cur = target;
        target = t;
        step = (t - cur) / (float) (n > 1 ? n : 1);
    }

    BIDOO_DSP_INLINE float next() noexcept { return cur += step; }
};

// A host value glided by time at control rate (from Crame's tone / level glide): each control
// step of len samples moves the value by 1 - exp (-len / (tau fs)) of the way to the host's
// value, so the path does not depend on how the host cuts its blocks, and a value the host
// moves once per block no longer steps at the block rate (zipper). It lands on the target
// exactly, within snap of it or as soon as a step no longer moves the float (large values stall
// short of the snap otherwise: 19 kHz -> 20 kHz stopped 0.03 Hz short for ever), so a still sound
// is unchanged and the caller reaches its rest path. A host value that is not finite is ignored.
// Feed the result to a BlockRamp over the same len for the per-sample part.
// Meant for a control grid (len of 8 samples or more): the landing step is about 6e-8 * |value| / k,
// k = 1 - exp (-len / tau in samples); per sample with a tau over 0.1 s it becomes a step that can be
// heard (tau 1 s at 192 kHz: -42 dB on a gain), so smooth per sample with another block there.
struct ControlGlide
{
    float value = 0.0f;

    void prepare (double sampleRate, double tauSeconds, float snapEps = 1.0e-3f) noexcept
    {
        sampleRate = safeSampleRate (sampleRate); // a NaN, an infinite, a zero or a negative rate reads as 48 kHz (F-1096)
        tauSamples = (float) tauSeconds * (float) sampleRate;
        snap = snapEps;
    }

    void reset (float v) noexcept { value = v; }

    float advance (float host, int len) noexcept
    {
        if (! isFiniteFast (host))
            return value;
        if (! (tauSamples > 0.0f))
            return value = host;
        const float next = value + (1.0f - std::exp (-(float) len / tauSamples)) * (host - value);
        value = next == value || std::abs (host - next) < snap ? host : next;
        return value;
    }

private:
    float tauSamples = 0.0f, snap = 1.0e-3f;
};
} // namespace bidoo::dsp
