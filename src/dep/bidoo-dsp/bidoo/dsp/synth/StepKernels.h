#pragma once

// Band-limited kernels for a read head that moves up to two source samples per output sample, on
// audio that has no mip chain of its own (a live history: delay/HistoryTap.h's readFast). From
// Mangle 0.12.25 (bit-identical).
//
// Up to one sample per sample the read is Resampler.h's Good kernel (32 taps, 512 phases, Kaiser
// 90 dB). Faster, the kernel's interpolation images are not the only problem: whatever lies above
// sr / (2 step) folds back below the output's Nyquist. So above 1x the read uses the same design
// with 64 taps (a transition half as wide, 0.09 of the rate) and its sinc narrowed so that its
// stopband starts at 0.5 / step: what would fold is 90 dB down first. One kernel per semitone of
// step from 1 to 2 (12, each designed for the top of its semitone, so the stopband is never above
// 0.5 / step), plus one whose stopband starts at levelStop(): for reads from a decimated copy (the
// MipChain's Good half-band, which is clean only up to 0.41 of its rate), whatever the step.
//
// Past a step of 2 the next decimated copy (half the rate) gives the same bandwidth for a quarter
// of the work, so kTop is the largest step a kernel serves. All 14 tables share one build
// (StepKernels::shared(), about 1.8 MB, built once off the audio thread).
//
// Every set has one more table, pitchDown(): the same design with its stop band at 0.5 of the source
// rate, for reads slower than kDownBelow (SampleResampler's pitched-down notes, HistoryTap's slow
// heads), where the plain kernel's transition (centred on 0.5) lets the images of the top of the
// source's band through (F-1978).
//
// step_kernels_detail::blendDot2 and dot2ch are the stereo dot products of the 64-tap reads and of
// the half-band decimators that write the copies (SSE2 on x86, NEON on ARM: the same products and sums in the
// same order, no fused multiply-add, so both give the same output).

#include "Resampler.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <vector>

namespace bidoo::dsp
{
namespace step_kernels_detail
{
#if ! (defined(__SSE2__) || defined(_M_X64) || (defined(_M_IX86_FP) && _M_IX86_FP >= 2)) \
    && (defined(__ARM_NEON) || defined(__aarch64__) || defined(_M_ARM64))
// (t0 + t2) + (t1 + t3) and the same of u: the SSE path's horizontal sums.
BIDOO_DSP_INLINE void hsum2 (float32x4_t t, float32x4_t u, float& st, float& su) noexcept
{
    const float32x2_t ht = vadd_f32 (vget_low_f32 (t), vget_high_f32 (t)), hu = vadd_f32 (vget_low_f32 (u), vget_high_f32 (u));
    const float32x2_t s = vpadd_f32 (ht, hu);
    st = vget_lane_f32 (s, 0);
    su = vget_lane_f32 (s, 1);
}
#endif

// a . x and a . y over n floats (n a multiple of 8): one filter on two channels, with four
// independent sums (one long chain of adds was the cost).
BIDOO_DSP_INLINE void dot2ch (const float* a, const float* x, const float* y, int n, float& sx, float& sy) noexcept
{
#if defined(__SSE2__) || defined(_M_X64) || (defined(_M_IX86_FP) && _M_IX86_FP >= 2)
    __m128 x0 = _mm_setzero_ps(), x1 = _mm_setzero_ps(), y0 = _mm_setzero_ps(), y1 = _mm_setzero_ps();
    for (int k = 0; k < n; k += 8)
    {
        const __m128 a0 = _mm_loadu_ps (a + k), a1 = _mm_loadu_ps (a + k + 4);
        x0 = _mm_add_ps (x0, _mm_mul_ps (a0, _mm_loadu_ps (x + k)));
        x1 = _mm_add_ps (x1, _mm_mul_ps (a1, _mm_loadu_ps (x + k + 4)));
        y0 = _mm_add_ps (y0, _mm_mul_ps (a0, _mm_loadu_ps (y + k)));
        y1 = _mm_add_ps (y1, _mm_mul_ps (a1, _mm_loadu_ps (y + k + 4)));
    }
    const __m128 t = _mm_add_ps (x0, x1), u = _mm_add_ps (y0, y1);
    __m128 sum = _mm_add_ps (_mm_unpacklo_ps (t, u), _mm_unpackhi_ps (t, u)); // t0+t2 u0+u2 t1+t3 u1+u3
    sum = _mm_add_ps (sum, _mm_movehl_ps (sum, sum));
    sx = _mm_cvtss_f32 (sum);
    sy = _mm_cvtss_f32 (_mm_shuffle_ps (sum, sum, 1));
#elif defined(__ARM_NEON) || defined(__aarch64__) || defined(_M_ARM64)
    float32x4_t x0 = vdupq_n_f32 (0.0f), x1 = x0, y0 = x0, y1 = x0;
    for (int k = 0; k < n; k += 8)
    {
        const float32x4_t a0 = vld1q_f32 (a + k), a1 = vld1q_f32 (a + k + 4);
        x0 = vaddq_f32 (x0, vmulq_f32 (a0, vld1q_f32 (x + k)));
        x1 = vaddq_f32 (x1, vmulq_f32 (a1, vld1q_f32 (x + k + 4)));
        y0 = vaddq_f32 (y0, vmulq_f32 (a0, vld1q_f32 (y + k)));
        y1 = vaddq_f32 (y1, vmulq_f32 (a1, vld1q_f32 (y + k + 4)));
    }
    hsum2 (vaddq_f32 (x0, x1), vaddq_f32 (y0, y1), sx, sy);
#else
    float px[8] {}, py[8] {};
    for (int k = 0; k < n; k += 8)
        for (int l = 0; l < 8; ++l)
        {
            px[l] += a[k + l] * x[k + l];
            py[l] += a[k + l] * y[k + l];
        }
    sx = ((px[0] + px[4]) + (px[1] + px[5])) + ((px[2] + px[6]) + (px[3] + px[7]));
    sy = ((py[0] + py[4]) + (py[1] + py[5])) + ((py[2] + py[6]) + (py[3] + py[7]));
#endif
}

// The two channels at one kernel position: the kernel's two neighbouring phases a and b blended
// by frac once, then one dot product per channel (n a multiple of 8, at most 64). Cheaper than
// resampler_detail::dot2 per channel for long kernels (it rounds differently).
BIDOO_DSP_INLINE void blendDot2 (const float* a, const float* b, float frac, const float* x, const float* y, int n, float& sx,
                                 float& sy) noexcept
{
#if defined(__SSE2__) || defined(_M_X64) || (defined(_M_IX86_FP) && _M_IX86_FP >= 2)
    const __m128 f = _mm_set1_ps (frac);
    __m128 x0 = _mm_setzero_ps(), x1 = _mm_setzero_ps(), y0 = _mm_setzero_ps(), y1 = _mm_setzero_ps();
    for (int k = 0; k < n; k += 8)
    {
        const __m128 a0 = _mm_loadu_ps (a + k), a1 = _mm_loadu_ps (a + k + 4);
        const __m128 c0 = _mm_add_ps (a0, _mm_mul_ps (_mm_sub_ps (_mm_loadu_ps (b + k), a0), f));
        const __m128 c1 = _mm_add_ps (a1, _mm_mul_ps (_mm_sub_ps (_mm_loadu_ps (b + k + 4), a1), f));
        x0 = _mm_add_ps (x0, _mm_mul_ps (c0, _mm_loadu_ps (x + k)));
        x1 = _mm_add_ps (x1, _mm_mul_ps (c1, _mm_loadu_ps (x + k + 4)));
        y0 = _mm_add_ps (y0, _mm_mul_ps (c0, _mm_loadu_ps (y + k)));
        y1 = _mm_add_ps (y1, _mm_mul_ps (c1, _mm_loadu_ps (y + k + 4)));
    }
    const __m128 t = _mm_add_ps (x0, x1), u = _mm_add_ps (y0, y1);
    __m128 sum = _mm_add_ps (_mm_unpacklo_ps (t, u), _mm_unpackhi_ps (t, u));
    sum = _mm_add_ps (sum, _mm_movehl_ps (sum, sum));
    sx = _mm_cvtss_f32 (sum);
    sy = _mm_cvtss_f32 (_mm_shuffle_ps (sum, sum, 1));
#elif defined(__ARM_NEON) || defined(__aarch64__) || defined(_M_ARM64)
    const float32x4_t f = vdupq_n_f32 (frac);
    float32x4_t x0 = vdupq_n_f32 (0.0f), x1 = x0, y0 = x0, y1 = x0;
    for (int k = 0; k < n; k += 8)
    {
        const float32x4_t a0 = vld1q_f32 (a + k), a1 = vld1q_f32 (a + k + 4);
        const float32x4_t c0 = vaddq_f32 (a0, vmulq_f32 (vsubq_f32 (vld1q_f32 (b + k), a0), f));
        const float32x4_t c1 = vaddq_f32 (a1, vmulq_f32 (vsubq_f32 (vld1q_f32 (b + k + 4), a1), f));
        x0 = vaddq_f32 (x0, vmulq_f32 (c0, vld1q_f32 (x + k)));
        x1 = vaddq_f32 (x1, vmulq_f32 (c1, vld1q_f32 (x + k + 4)));
        y0 = vaddq_f32 (y0, vmulq_f32 (c0, vld1q_f32 (y + k)));
        y1 = vaddq_f32 (y1, vmulq_f32 (c1, vld1q_f32 (y + k + 4)));
    }
    hsum2 (vaddq_f32 (x0, x1), vaddq_f32 (y0, y1), sx, sy);
#else
    float c[64];
    for (int k = 0; k < n; ++k)
        c[k] = a[k] + (b[k] - a[k]) * frac;
    dot2ch (c, x, y, n, sx, sy);
#endif
}
} // namespace step_kernels_detail

class StepKernels
{
public:
    static constexpr int kPhases = 512, kWideTaps = 64, kBands = 12;
    // past this step the next decimated copy is as wide
    static constexpr double kTop = 2.0;
    // below this step a read takes pitchDown(); from it to 1 the plain kernel's images land at 0.45 of
    // the output rate and above, and step 1 stays the samples, bit for bit
    static constexpr double kDownBelow = 0.9;

    struct Kernel
    {
        const float* table; // kPhases + 1 phases of `taps` (ResampleKernel's layout)
        int taps;
    };

    // Built once, off the audio thread (HistoryBuffer::prepare calls it).
    static const StepKernels& shared()
    {
        static const StepKernels k;
        return k;
    }

    // The kernel for a step of at most kTop, on the source itself or on a decimated copy, whose
    // content is clean up to `levelStop` of its rate only.
    Kernel forStep (double step, bool decimated, double levelStop) const noexcept
    {
        if (step <= 1.0 && ! decimated)
            return { good, 32 };
        int j = 0;
        while (j + 1 < kBands && step > bandTop[j])
            ++j;
        return bandKernel (j, decimated, levelStop);
    }

    // No step where forStep changes table (F-2158): over the half semitone above each band's top (to
    // bandTop * kFadeTo) the band's table fades out into the next band's, so an exact semitone reads its own
    // table alone, as forStep does (a table used a little over its top folds only the end of its transition
    // band under the output's Nyquist, far down); before kTop (from kTop * kFadeFrom) the last table blends
    // into the next decimated copy's first kernel, read at half the step (`nextLevel`), when the caller has
    // that copy for the position (`canDescend`; else the last table alone, as above kTop). A mix within kSnap
    // of either end reads that end alone (one read where a step falls a rounding error off a band top). From
    // 1 to 1 + kUpBlend the caller blends its own kernel at 1 into `a` (forStep's at 1 is not a table). For
    // steps above 1, or on a decimated copy.
    static constexpr double kUpBlend = 0.02;
    static constexpr double kFadeTo = 1.0293022366434921;   // 2^(1/24): half a semitone over
    static constexpr double kFadeFrom = 0.9715319411536059; // 2^(-1/24): half a semitone under
    static constexpr float kSnap = 1.0e-4f;
    struct Fade
    {
        Kernel a, b;    // b weighs `mix`, a the rest
        float mix;      // 0: a alone, 1: b alone
        bool nextLevel; // b reads the next decimated copy, at half the step
    };
    Fade fadeFor (double step, bool decimated, double levelStop, bool canDescend) const noexcept
    {
        int j = 0;
        while (j + 1 < kBands && step > bandTop[j])
            ++j;
        const Kernel own = bandKernel (j, decimated, levelStop);
        if (j > 0 && step < bandTop[j - 1] * kFadeTo)
        {
            const Kernel below = bandKernel (j - 1, decimated, levelStop);
            const float mix = (float) ((step - bandTop[j - 1]) / (bandTop[j - 1] * (kFadeTo - 1.0)));
            if (below.table == own.table || mix >= 1.0f - kSnap)
                return { own, own, 0.0f, false };
            if (mix <= kSnap)
                return { below, below, 0.0f, false };
            return { below, own, mix, false };
        }
        const double lo = bandTop[j] * kFadeFrom;
        if (j + 1 < kBands || ! canDescend || step <= lo)
            return { own, own, 0.0f, false };
        const float mix = (float) std::min (1.0, (step - lo) / (bandTop[j] - lo));
        if (mix <= kSnap)
            return { own, own, 0.0f, false };
        return { own, bandKernel (0, true, levelStop), mix >= 1.0f - kSnap ? 1.0f : mix, true };
    }

    // Another set of the same design, `taps` long (a multiple of 8) with `attenuationDb` of stop band (a
    // shorter or looser set costs less and starts its stop band the same: its flat band ends lower). Built
    // off the audio thread; SampleResampler's pitch-up reads take one (F-079).
    StepKernels (int taps, double attenuationDb, int phaseCount = kPhases) { build (taps, attenuationDb, phaseCount); }
    int taps() const noexcept { return wide; }
    // A read slower than the source (F-1978): stop band from 0.5 of the source rate, flat band to 0.5 minus the
    // set's transition.
    Kernel pitchDown() const noexcept { return { tables[(size_t) kBands + 1].data(), wide }; }
    int phases() const noexcept { return nPhases; }

    // The pitch-up sets SampleResampler takes when its build() is given none (F-1020: Potion, FadaBox and Chourmo
    // read pitched-up samples with Good and Fast and folded just under Nyquist between steps 1 and 1.22 / 1.34).
    // Good: 48 taps, 80 dB, 64 phases (Sounaire's, F-079); Fast: 24 taps, 60 dB, 64 phases (about the cost of
    // Fast's 16 taps + the phase blend). Best: 64 taps, 100 dB, 64 phases (F-1136). Built once, off the audio thread.
    static const StepKernels& defaultUp (ResampleQuality q)
    {
        static const StepKernels good (48, 80.0, 64), fast (24, 60.0, 64), best (64, 100.0, 64);
        return q == ResampleQuality::Fast ? fast : q == ResampleQuality::Best ? best : good;
    }

    // Where a decimated copy's half-band transition starts (0.41 of its rate): the stopband of the
    // reads from it starts there at the latest.
    static double levelStop()
    {
        const auto& g = ResampleKernel::shared (ResampleQuality::Good);
        return 1.0 - 2.0 * (0.25 + 0.5 * halfBandWidth (g));
    }
    // The half-band of Resampler.h's MipChain for the Good kernel: transition width (0.09).
    static double halfBandWidth (const ResampleKernel& g) { return std::max (0.01, 0.5 * (1.0 - 2.0 * g.passband())); }

private:
    StepKernels() { build (kWideTaps, ResampleKernel::shared (ResampleQuality::Good).stopbandDb(), kPhases); }

    // band j's table, or on a decimated copy the copy's own where band j reaches past its clean content
    Kernel bandKernel (int j, bool decimated, double levelStop) const noexcept
    {
        if (decimated && 0.5 / bandTop[j] > levelStop)
            return { tables[(size_t) kBands].data(), wide };
        return { tables[(size_t) j].data(), wide };
    }

    void build (int taps, double att, int phaseCount)
    {
        nPhases = phaseCount;
        const auto& g = ResampleKernel::shared (ResampleQuality::Good);
        good = g.phase (0);
        wide = taps;
        const double transition = (att - 7.95) / (14.36 * taps); // Kaiser's estimate, as ResampleKernel's
        const double beta = fir::kaiserBeta (att);
        const double i0Beta = fir::besselI0 (beta);
        for (int j = 0; j <= kBands + 1; ++j)
        {
            const double step = std::pow (2.0, (j + 1) / 12.0);
            if (j < kBands)
                bandTop[j] = step;
            // the -6 dB point: stopband from 0.5 / step (then from levelStop; pitchDown's from 0.5)
            const double cutoff = (j < kBands ? 0.5 / step : j == kBands ? levelStop() : 0.5) - 0.5 * transition;
            auto& table = tables[(size_t) j];
            table.assign ((size_t) (nPhases + 1) * (size_t) taps, 0.0f);
            std::vector<double> h ((size_t) taps);
            for (int p = 0; p <= nPhases; ++p)
            {
                const double frac = (double) p / nPhases;
                double sum = 0.0;
                for (int k = 0; k < taps; ++k)
                {
                    const double t = (double) (k - (taps / 2 - 1)) - frac;
                    const double u = 2.0 * cutoff * t;
                    const double s = std::abs (u) < 1.0e-12 ? 1.0 : std::sin (kPi * u) / (kPi * u);
                    const double r = t / (0.5 * taps);
                    const double w = std::abs (r) >= 1.0 ? 0.0 : fir::besselI0 (beta * std::sqrt (1.0 - r * r)) / i0Beta;
                    h[(size_t) k] = s * w;
                    sum += h[(size_t) k];
                }
                for (int k = 0; k < taps; ++k)
                    table[(size_t) p * (size_t) taps + (size_t) k] = (float) (h[(size_t) k] / sum); // unity at DC for every phase
            }
        }
    }

    const float* good = nullptr;
    int wide = kWideTaps, nPhases = kPhases;
    double bandTop[kBands] {};
    std::array<std::vector<float>, kBands + 2> tables;
};
} // namespace bidoo::dsp
