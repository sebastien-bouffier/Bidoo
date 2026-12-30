#pragma once

// A delay line read faster than it is written (a pitch shifter shifting up: its taps sweep the line r
// times faster than real time), band-limited on the WRITE side. Reading at r maps a frequency f to
// r f, so everything above fs / 2r would fold back below Nyquist; a line with one reader at one known
// speed can simply low-pass what it writes. From Chourmo 0.1.39's Pitch Shift (bit-identical).
//
//  - UpShiftLowPass: an 8th-order elliptic low pass (filters/EqElliptic.h's prototype: 0.1 dB ripple,
//    70 dB stop band) as four TPT state-variable sections (the zeros as a high-pass mix), bilinear,
//    pre-warped at the passband edge, whose stop band starts at 0.52 fs / r (what folds lands above
//    0.48 fs, in the top 4 % of the band). processAt (x, r) primes it from the input the first time
//    (no step when it switches in) and retunes it whenever r changes (one fastTan per change).
//    blend (r) fades it in over the first semitone up (0 at r = 1, 1 from one semitone): mix the
//    written sample and the read (a Hermite read below, the kernel read above) with it, so a pitch
//    moving through unison does not click.
//  - kernelReadBehind: the matching read, Resampler.h's kernel (synth/KernelRead.h) `delay` samples
//    behind the newest sample of a ring that may not be full yet (a voice that has just started):
//    taps past the newest sample hold it, taps older than what was written are silent. In place
//    (kernelReadRing) when every tap is valid.
//
// Write-side filtering costs one filter per written sample whatever the speed, but it only works
// for one reader at one speed, reading audio written after that speed was known. Many readers at
// different speeds, or reads of audio written earlier (a history, a freeze): delay/HistoryTap.h's
// decimated copies and readFast.

#include "../core/FastMath.h"
#include "../core/Math.h"
#include "../filters/EqElliptic.h"
#include "../synth/KernelRead.h"
#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>

namespace bidoo::dsp
{
// The four sections of the elliptic prototype, in float, and its selectivity (passband edge / stop
// band edge, from EqElliptic.h's degree equation).
struct UpShiftDesign
{
    static constexpr int kSections = 4;
    float wp[kSections], k[kSections], mh[kSections];
    float selectivity;

    static UpShiftDesign make()
    {
        namespace el = eq::elliptic;
        constexpr int order = 2 * kSections;
        constexpr double rippleDb = 0.1, stopDb = 70.0;
        const el::Prototype pr = el::design (order, rippleDb, stopDb);
        const double ep = std::sqrt (std::pow (10.0, rippleDb / 10.0) - 1.0);
        const double es = std::sqrt (std::pow (10.0, stopDb / 10.0) - 1.0);
        const double k1 = ep / es, kc1 = std::sqrt (1.0 - k1 * k1);
        double prod = 1.0;
        for (int i = 1; i <= order / 2; ++i)
            prod *= el::sne ((2.0 * i - 1.0) / order, kc1).real();
        const double kp = std::pow (kc1, (double) order) * std::pow (prod, 4.0);
        UpShiftDesign d {};
        d.selectivity = (float) std::sqrt (1.0 - kp * kp);
        for (int i = 0; i < kSections; ++i)
        {
            d.wp[i] = (float) pr.pole[i];
            d.k[i] = (float) (1.0 / pr.q[i]);
            d.mh[i] = (float) ((pr.pole[i] / pr.zero[i]) * (pr.pole[i] / pr.zero[i]));
        }
        return d;
    }
};

// Designed once, at program start (not on the audio thread).
inline const UpShiftDesign kUpShiftDesign = UpShiftDesign::make();

class UpShiftLowPass
{
public:
    static constexpr int N = UpShiftDesign::kSections;
    // 1 / (the speed one semitone up - 1): the span of blend().
    static constexpr double kBlendSpan = 16.817153745105756;

    // The share of the filtered path at read speed r: 0 at unison, 1 from a semitone up.
    static float blend (float r) noexcept { return (float) std::min (1.0, ((double) r - 1.0) * kBlendSpan); }

    // One sample at read speed r > 1: primed from x if it was not running, retuned if r moved.
    // (a NaN or inf at x reads as 0, a non-finite r keeps the last tuning: neither stays in the state)
    float processAt (float x, float r) noexcept
    {
        x = finiteOrZero (x);
        if (! running)
        {
            prime (x);
            running = true;
        }
        if (r != tunedFor)
            tune (r);
        return process (x);
    }

    // Off (the read speed went back to 1 or below): primed again when it next runs.
    void reset() noexcept { running = false; }
    bool isRunning() const noexcept { return running; }

    // For a read speed r > 1 (bilinear, pre-warped at the passband edge): stop band from 0.52 fs / r,
    // at most 0.49 fs.
    void tune (float r) noexcept
    {
        if (! isFiniteFast (r))
            return;
        tunedFor = r;
        const float stop = std::min (0.52f / r, 0.49f);
        const float t = kUpShiftDesign.selectivity * fastTan ((float) kPi * stop);
        for (int i = 0; i < N; ++i)
        {
            const float g = kUpShiftDesign.wp[i] * t;
            a1[i] = 1.0f / (1.0f + g * (g + kUpShiftDesign.k[i]));
            a2[i] = g * a1[i];
            a3[i] = g * a2[i];
        }
    }
    // Starts from the steady state of a constant input x (each section is unity at DC), so
    // switching it in does not step.
    void prime (float x) noexcept
    {
        for (int i = 0; i < N; ++i)
        {
            ic1[i] = 0.0f;
            ic2[i] = x;
        }
    }
    float process (float x) noexcept
    {
        for (int i = 0; i < N; ++i)
        {
            const float v3 = x - ic2[i];
            const float v1 = a1[i] * ic1[i] + a2[i] * v3;
            const float v2 = ic2[i] + a2[i] * ic1[i] + a3[i] * v3;
            ic1[i] = 2.0f * v1 - ic1[i];
            ic2[i] = 2.0f * v2 - ic2[i];
            x = kUpShiftDesign.mh[i] * (x - kUpShiftDesign.k[i] * v1 - v2) + v2;
        }
        return x;
    }
    // Once per block: a state that blew up (NaN, inf, beyond 1e12) is primed again on the next sample.
    void sanitize() noexcept
    {
        for (int i = 0; i < N; ++i)
            if (! isFiniteFast (ic1[i]) || ! isFiniteFast (ic2[i]) || std::fabs (ic1[i]) > 1e12f || std::fabs (ic2[i]) > 1e12f)
                running = false;
    }

private:
    float ic1[N] {}, ic2[N] {};
    float a1[N] {}, a2[N] {}, a3[N] {};
    float tunedFor = 0.0f;
    bool running = false;
};

// A ring of mask + 1 samples (a power of two) whose newest sample is at `newestIndex` and which holds
// `filled` written samples (at most mask + 1), read `delay` samples behind the newest (delay >= 0,
// clamped by the caller to what the ring holds) with a ResampleKernel: taps past the newest sample
// read it, taps older than what was written read 0.
BIDOO_DSP_INLINE float kernelReadBehind (const ResampleKernel& kernel, const float* ring, size_t mask, size_t newestIndex, size_t filled,
                                         double delay) noexcept
{
    const double half = (double) (kernel.taps() / 2);
    const int64_t newest = (int64_t) (newestIndex + mask + 1);
    const int64_t valid = (int64_t) filled;
    const double position = (double) newest - delay;
    if (delay >= half && delay + half + 1.0 < (double) valid)
        return kernelReadRing (kernel, ring, (int64_t) mask, position);
    return kernelReadAt (kernel, position, [&] (int64_t i) -> float {
        const int64_t back = newest - i;
        if (back < 0)
            return ring[newestIndex];
        if (back >= valid)
            return 0.0f;
        return ring[(size_t) i & mask];
    });
}
} // namespace bidoo::dsp
