#pragma once

// A feed-forward compressor with four analogue "characters" (VCA, FET, Opto, Vari-Mu), from
// MultCompSat (Quichar), also used by FadaBox's MULTIBAND machine. One instance is one gain
// reduction: the caller supplies the detector level, so the detector topology (stereo link,
// sidechain, which signal is listened to) stays the plugin's.
//
//   VCA      Clean and precise. Peak detector, 6 dB soft knee, attack and release as set.
//   FET      Fast and aggressive. Near-hard knee (1.5 dB), attack 5x faster than set, and a
//            release that speeds up the harder the signal is being compressed.
//   Opto     Slow and gentle. RMS detector (10 ms), 14 dB knee, ratio softened to 75 %, attack
//            never faster than 8 ms, and a release that depends on how hard and how long the
//            "cell" has been driven (a 2 s memory): short bursts recover quickly, sustained
//            compression recovers slowly.
//   Vari-Mu  Progressive. The ratio rises smoothly from 1:1 (6 dB under the threshold) to the
//            set ratio 18 dB higher, so compression starts gently below the threshold.
//
// The gain is smoothed in dB (attack when the reduction grows, release when it shrinks). The
// level goes to dB and the gain back to linear with cheap polynomial log2 / exp2 (errors well
// below 0.01 dB), and the program-dependent releases are recomputed every sample with a short
// series instead of std::exp, so the four characters cost about the same as a plain compressor.
//
// Block entry (F-1277): processBlock() rests while the detector is exact zeros and the gain has returned to 1 (a
// fresh or reset compressor is there): it answers 1.0 for the whole block with no work. The gain computer's tail
// (hold and about 20 release times, the Opto cell's 2 s memory only slows its release and is moved on in closed
// form) is what the gate waits for; a threshold under -100 dB, which compresses silence, never rests.
//
// Typical use, per block then per sample:
//   comp.setType (type);                       // before setParams: the attack depends on it
//   comp.setParams (thresholdDb, ratio, attackMs, releaseMs);
//   const float g = comp.process (std::max (std::abs (l), std::abs (r)));   // linear gain <= 1

#include "../core/IdleGate.h"
#include "../core/Inline.h"
#include "../core/Math.h"
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#if defined(__SSE2__) || defined(_M_X64) || (defined(_M_IX86_FP) && _M_IX86_FP >= 2)
#include <emmintrin.h>
#define BIDOO_CC_SSE2 1
#endif

namespace bidoo::dsp
{
class CharacterCompressor
{
public:
    enum Type { Vca = 0, Fet = 1, Opto = 2, VariMu = 3 };
    static constexpr int kNumTypes = 4;

    // Auto makeup: the gain that brings a signal at this reference level (dBFS) back to where it
    // was, from staticGrDb(). -18 dBFS suits a band of a multiband split, which carries only part
    // of the full mix level.
    static constexpr float kAutoMakeupRefDb = -18.0f;

    // Sets the rate and clears the state (the type and parameters are kept; call setParams()
    // again after a rate change, the time constants depend on it).
    void prepare (double sampleRate)
    {
        sampleRate = safeSampleRate (sampleRate); // a NaN, an infinite, a zero or a negative rate reads as 48 kHz (F-1096)
        sr = sampleRate;
        reset();
        setHold (holdMs);
        powerCoeff = std::exp (-1.0f / static_cast<float> (sr * 0.010)); // 10 ms detector window (Opto)
        memCoeff = std::exp (-1.0f / static_cast<float> (sr * 2.0));     // 2 s "thermal" memory (Opto)
    }

    void reset()
    {
        grDb = 0.0f;
        memDb = 0.0f;
        power = 0.0f;
        holdLeft = 0;
        gate.reset();
    }

    // Hold (ms, 0 = off, the default and the old sound bit for bit): after the reduction last grew, the
    // gain stays where it is for this long before it releases. With fast attacks and releases the gain
    // otherwise follows the wave of a bass (the peak detector rises and falls twice a cycle) and
    // distorts it; a hold of half a period of the lowest note (10 to 20 ms) keeps it flat.
    void setHold (float ms)
    {
        holdMs = std::max (0.0f, ms);
        holdSamples = (int) std::min (holdMs * 0.001 * sr, 4.0e6);
        holdLeft = std::min (holdLeft, holdSamples);
    }
    float getHold() const { return holdMs; }

    void setType (int t) { type = std::clamp (t, 0, kNumTypes - 1); }
    int getType() const { return type; }

    // Call after setType(). Cheap enough to call once per block.
    // A NaN or an infinite threshold is ignored (it would stay in the gain reduction for good, F-1096);
    // so are non-finite times (an infinite one would freeze the gain); a NaN ratio reads as 1.
    void setParams (float thresholdDb, float ratioIn, float attackMs, float releaseMs)
    {
        if (std::isfinite (thresholdDb))
            threshold = thresholdDb;
        ratio = std::max (1.0f, ratioIn);
        if (! (std::isfinite (attackMs) && std::isfinite (releaseMs)))
            return;

        float atk;
        switch (type)
        {
            case Fet: atk = std::max (0.02f, attackMs * 0.2f); break;
            case Opto: atk = std::max (8.0f, attackMs); break;
            case VariMu: atk = std::max (0.3f, attackMs); break;
            default: atk = std::max (0.02f, attackMs); break;
        }

        baseReleaseMs = std::max (1.0f, releaseMs);
        attackCoeff = std::exp (-1.0f / static_cast<float> (sr * atk * 0.001));
        releaseCoeff = std::exp (-1.0f / static_cast<float> (sr * baseReleaseMs * 0.001));
    }

    // Both at once.
    void set (int t, float thresholdDb, float ratioIn, float attackMs, float releaseMs)
    {
        setType (t);
        setParams (thresholdDb, ratioIn, attackMs, releaseMs);
    }

    // detectorLin: the linear peak level the compressor listens to (>= 0).
    // Returns the linear gain (<= 1) to apply to the signal.
    BIDOO_DSP_INLINE float process (float detectorLin)
    {
        // a NaN or inf detector reads as silence (F-1096): the Opto cell's power is recursive, and log2Approx reads
        // NaN as about +770 dB (a full gain reduction released for seconds)
        float det = std::isfinite (detectorLin) ? detectorLin : 0.0f;
        if (type == Opto)
        {
            power = powerCoeff * power + (1.0f - powerCoeff) * det * det;
            det = std::sqrt (power);
        }

        const float xDb = 6.02059991f * log2Approx (std::max (det, 1.0e-5f)); // 20 log10 (det), floored at -100 dB
        const float targetGr = curveGrDb (type, xDb, threshold, ratio);       // <= 0 dB

        float coeff;
        if (targetGr < grDb)
        {
            coeff = attackCoeff;
            holdLeft = holdSamples;
        }
        else if (holdLeft > 0)
        {
            --holdLeft;
            coeff = 1.0f; // held: the gain stays
        }
        else
            coeff = currentReleaseCoeff();
        grDb = coeff * grDb + (1.0f - coeff) * targetGr;

        if (type == Opto) // slow memory of how hard the cell has been driven
            memDb = memCoeff * memDb + (1.0f - memCoeff) * (-grDb);

        return pow2Approx (grDb * 0.16609640f); // 10^(grDb / 20)
    }

    // process() over a block: det[i] -> gain[i], bit for bit the same values and the same final state as calling
    // process (det[i]) in turn. The memoryless stages (level to dB, the static curve, dB to gain) run four samples at
    // a time (SSE2, the same operations in the same order); only the smoothing of the gain keeps its sample-by-sample
    // loop. Opto and Vari-Mu take the plain loop. det and gain may be the same array.
    void processBlock (const float* det, float* gain, int n)
    {
        // a state the gate did not leave (process() ran, or a level above the floor reached it): awake
        const bool rest = std::fabs (grDb) < 1.0e-5f && power == 0.0f && holdLeft == 0;
        if (gate.asleep() && ! rest)
            gate.wake();
        if (restsOnSilence() && gate.skip (det, nullptr, n, idleTail()))
        {
            // what process() answers there: grDb under 1e-5 dB from 0, which pow2Approx does not map to 1 exactly
            // (a residue of either sign gives the same 0.99991 or 1, as the reference keeps)
            std::fill (gain, gain + n, pow2Approx (grDb * 0.16609640f));
            // the cell's memory runs down as process() would run it (the same multiplications: a closed form rounds
            // differently over a few hundred thousand of them, and the release speed after the wake follows it)
            for (int i = 0; i < n && memDb != 0.0f; ++i)
            {
                memDb *= memCoeff;
                if (memDb < 1.0e-20f) // far under any release speed's notice, and short of the denormals
                    memDb = 0.0f;
            }
            return;
        }
        if (! restsOnSilence())
            gate.wake(); // counted from the first block that can rest
        processBlockAwake (det, gain, n);
        if (gate.fellAsleep())
        {
            power = 0.0f; // (grDb stays: under 1e-5 dB from 0, and the gain it gives is the one the reference gives)
            holdLeft = 0;
        }
    }

private:
    // The gain computer's answer to a silent detector is a gain of 1 (no reduction at the -100 dB floor).
    bool restsOnSilence() const
    {
        return curveGrDb (type, 6.02059991f * log2Approx (1.0e-5f), threshold, ratio) == 0.0f;
    }

    // Samples of silence after which the gain is within 1e-5 dB of 1 from the deepest reduction it can hold (about
    // 100 dB: 16 time constants), whatever the type's release (Opto's longest is twice the set one, FET's shorter).
    std::int64_t idleTail() const
    {
        const double releaseSamples = (double) baseReleaseMs * 0.002 * sr; // twice the release: Opto's slowest
        const double detector = 0.010 * sr; // Opto's power window
        return (std::int64_t) (holdSamples + 20.0 * std::max (releaseSamples, 0.05 * sr) + 20.0 * detector);
    }

public:
    // processBlock() without the rest (the plugins call processBlock()).
    void processBlockAwake (const float* det, float* gain, int n)
    {
#if BIDOO_CC_SSE2
        // a block with a NaN or inf takes the plain loop, whose process() reads them as silence (F-1096)
        if ((type == Vca || type == Fet) && blockSumFinite (det, n))
        {
            constexpr int kTile = 256;
            alignas (16) float tgt[kTile];
            const float knee = type == Fet ? 1.5f : 6.0f;
            for (int base = 0; base < n; base += kTile)
            {
                const int m = std::min (kTile, n - base);
                int i = 0;
                for (; i + 4 <= m; i += 4)
                    _mm_store_ps (tgt + i, kneeCurve4 (_mm_loadu_ps (det + base + i), knee));
                for (; i < m; ++i)
                    tgt[i] = curveGrDb (type, 6.02059991f * log2Approx (std::max (det[base + i], 1.0e-5f)), threshold, ratio);

                // the smoothing: the only part that depends on the sample before
                float g = grDb;
                for (int j = 0; j < m; ++j)
                {
                    const float t = tgt[j];
                    float coeff;
                    if (t < g)
                    {
                        coeff = attackCoeff;
                        holdLeft = holdSamples;
                    }
                    else if (holdLeft > 0)
                    {
                        --holdLeft;
                        coeff = 1.0f;
                    }
                    else
                        coeff = currentReleaseCoeff (g);
                    g = coeff * g + (1.0f - coeff) * t;
                    tgt[j] = g;
                }
                grDb = g;

                i = 0;
                for (; i + 4 <= m; i += 4)
                    _mm_storeu_ps (gain + base + i, pow2Approx4 (_mm_mul_ps (_mm_load_ps (tgt + i), _mm_set1_ps (0.16609640f))));
                for (; i < m; ++i)
                    gain[base + i] = pow2Approx (tgt[i] * 0.16609640f);
            }
            return;
        }
#endif
        for (int i = 0; i < n; ++i)
            gain[i] = process (det[i]);
    }

    float getGrDb() const { return grDb; }        // current gain change in dB, <= 0
    float reductionDb() const { return -grDb; }   // the same as a positive reduction, for meters

    // The static curve of a type: the gain change (dB, <= 0) for an input level in dB, without
    // the time constants (auto makeup, curve displays).
    static float staticGrDb (int t, float xDb, float thresholdDb, float ratioIn)
    {
        return curveGrDb (std::clamp (t, 0, kNumTypes - 1), xDb, thresholdDb, ratioIn);
    }

    // log2 (x) for x > 0: absolute error < 2e-5 (about 1e-4 dB once scaled to decibels). The
    // polynomial is exact at both ends of the octave, so there is no step between octaves.
    // The shared one in core/Math.h (the same coefficients, the same result bit for bit).
    static BIDOO_DSP_INLINE float log2Approx (float x) noexcept { return bidoo::dsp::log2Approx (x); }

    // 2^p: relative error < 2e-4 (under 0.002 dB). Below 2^-126 it returns 2^-126. Kept here rather
    // than core/Math.h's pow2Approx (end-exact last coefficient, 10x more precise): the
    // compressor's output stays bit for bit.
    static BIDOO_DSP_INLINE float pow2Approx (float p) noexcept
    {
        p = std::max (p, -126.0f);
        const float fl = std::floor (p);
        const float f = p - fl;
        const float m = 1.0f + f * (0.69314718f + f * (0.24022651f + f * (0.05550411f + f * (0.00961813f + f * 0.00133336f))));
        const std::uint32_t bits = static_cast<std::uint32_t> (static_cast<int> (fl) + 127) << 23;
        float scale;
        std::memcpy (&scale, &bits, sizeof scale);
        return m * scale;
    }

private:
    static float curveGrDb (int t, float xDb, float thresholdDb, float ratioIn)
    {
        const float r = std::max (1.0f, ratioIn);
        switch (t)
        {
            case Fet: return kneeCurveGr (xDb, thresholdDb, r, 1.5f);
            case Opto: return kneeCurveGr (xDb, thresholdDb, 1.0f + (r - 1.0f) * 0.75f, 14.0f);
            case VariMu: return variMuCurveGr (xDb, thresholdDb, r);
            default: return kneeCurveGr (xDb, thresholdDb, r, 6.0f);
        }
    }

    // Soft-knee gain computer with a quadratic knee: the gain change in dB (<= 0). The same curve
    // as gainComputer() in Dynamics.h, written in the output-level form (one rounding apart).
    static float kneeCurveGr (float xDb, float thresholdDb, float r, float kneeDb)
    {
        const float over = xDb - thresholdDb;

        float yDb;
        if (2.0f * over < -kneeDb)
            yDb = xDb; // below the knee
        else if (2.0f * std::abs (over) <= kneeDb) // inside the knee
        {
            const float t = over + kneeDb * 0.5f;
            yDb = xDb + (1.0f / r - 1.0f) * t * t / (2.0f * kneeDb);
        }
        else
            yDb = thresholdDb + over / r; // above the knee

        return yDb - xDb;
    }

    // Progressive curve: the slope of the gain reduction grows linearly from 0 (6 dB below the
    // threshold) to its full value (1 - 1/ratio) 18 dB higher, so the ratio climbs smoothly from
    // 1:1 up to the set ratio and then stays there.
    static float variMuCurveGr (float xDb, float thresholdDb, float r)
    {
        constexpr float onsetDb = 6.0f, widthDb = 18.0f;

        const float o = xDb - (thresholdDb - onsetDb);
        if (o <= 0.0f)
            return 0.0f;

        const float k = 1.0f - 1.0f / r;
        const float gr = o < widthDb ? k * o * o / (2.0f * widthDb) : k * (widthDb * 0.5f + (o - widthDb));
        return -gr;
    }

#if BIDOO_CC_SSE2
    static BIDOO_DSP_INLINE __m128 sel4 (__m128 mask, __m128 a, __m128 b) noexcept
    {
        return _mm_or_ps (_mm_and_ps (mask, a), _mm_andnot_ps (mask, b));
    }

    // log2Approx on four lanes, x > 0 normal (the scalar's operations in the scalar's order).
    static BIDOO_DSP_INLINE __m128 log2Approx4 (__m128 x) noexcept
    {
        const __m128i i = _mm_castps_si128 (x);
        const __m128 e = _mm_cvtepi32_ps (_mm_sub_epi32 (_mm_srli_epi32 (i, 23), _mm_set1_epi32 (127)));
        const __m128 m = _mm_castsi128_ps (_mm_or_si128 (_mm_and_si128 (i, _mm_set1_epi32 (0x007FFFFF)), _mm_set1_epi32 (0x3F800000)));
        const __m128 t = _mm_sub_ps (m, _mm_set1_ps (1.0f));
        __m128 r = _mm_add_ps (_mm_set1_ps (-0.193573322f), _mm_mul_ps (t, _mm_set1_ps (0.0451481878f)));
        r = _mm_add_ps (_mm_set1_ps (0.415603761f), _mm_mul_ps (t, r));
        r = _mm_add_ps (_mm_set1_ps (-0.709095557f), _mm_mul_ps (t, r));
        r = _mm_add_ps (_mm_set1_ps (1.44191693f), _mm_mul_ps (t, r));
        return _mm_add_ps (e, _mm_mul_ps (t, r));
    }

    // pow2Approx (this class's own, plain Taylor) on four lanes.
    static BIDOO_DSP_INLINE __m128 pow2Approx4 (__m128 p) noexcept
    {
        const __m128 lo = _mm_set1_ps (-126.0f);
        p = sel4 (_mm_cmplt_ps (p, lo), lo, p); // std::max (p, -126)
        __m128i ti = _mm_cvttps_epi32 (p);
        __m128 fl = _mm_cvtepi32_ps (ti);
        const __m128 gt = _mm_cmpgt_ps (fl, p); // truncated above p: one too high (negative p)
        ti = _mm_add_epi32 (ti, _mm_castps_si128 (gt)); // -1 where gt
        fl = _mm_cvtepi32_ps (ti);
        const __m128 f = _mm_sub_ps (p, fl);
        __m128 r = _mm_add_ps (_mm_set1_ps (0.00961813f), _mm_mul_ps (f, _mm_set1_ps (0.00133336f)));
        r = _mm_add_ps (_mm_set1_ps (0.05550411f), _mm_mul_ps (f, r));
        r = _mm_add_ps (_mm_set1_ps (0.24022651f), _mm_mul_ps (f, r));
        r = _mm_add_ps (_mm_set1_ps (0.69314718f), _mm_mul_ps (f, r));
        const __m128 mant = _mm_add_ps (_mm_set1_ps (1.0f), _mm_mul_ps (f, r));
        const __m128 scale = _mm_castsi128_ps (_mm_slli_epi32 (_mm_add_epi32 (ti, _mm_set1_epi32 (127)), 23));
        return _mm_mul_ps (mant, scale);
    }

    // Level (linear) to the gain change in dB for the VCA / FET knee, four lanes.
    __m128 kneeCurve4 (__m128 detv, float kneeDb) const noexcept
    {
        const __m128 floorv = _mm_set1_ps (1.0e-5f);
        const __m128 d = sel4 (_mm_cmplt_ps (detv, floorv), floorv, detv); // std::max (det, 1e-5)
        const __m128 xDb = _mm_mul_ps (_mm_set1_ps (6.02059991f), log2Approx4 (d));
        const __m128 th = _mm_set1_ps (threshold), r = _mm_set1_ps (ratio), kn = _mm_set1_ps (kneeDb);
        const __m128 over = _mm_sub_ps (xDb, th);
        const __m128 two = _mm_set1_ps (2.0f);
        const __m128 below = _mm_cmplt_ps (_mm_mul_ps (two, over), _mm_sub_ps (_mm_setzero_ps (), kn)); // 2 over < -knee
        const __m128 absOver = _mm_andnot_ps (_mm_set1_ps (-0.0f), over);
        const __m128 inside = _mm_cmple_ps (_mm_mul_ps (two, absOver), kn);
        const __m128 t = _mm_add_ps (over, _mm_mul_ps (kn, _mm_set1_ps (0.5f)));
        const __m128 c = _mm_sub_ps (_mm_div_ps (_mm_set1_ps (1.0f), r), _mm_set1_ps (1.0f));
        const __m128 yIn = _mm_add_ps (xDb, _mm_div_ps (_mm_mul_ps (_mm_mul_ps (c, t), t), _mm_mul_ps (two, kn)));
        const __m128 yAbove = _mm_add_ps (th, _mm_div_ps (over, r));
        const __m128 y = sel4 (below, xDb, sel4 (inside, yIn, yAbove));
        return _mm_sub_ps (y, xDb);
    }
#endif

    BIDOO_DSP_INLINE float currentReleaseCoeff() const { return releaseCoeffFor (grDb); }
    BIDOO_DSP_INLINE float currentReleaseCoeff (float gr) const { return releaseCoeffFor (gr); }

    BIDOO_DSP_INLINE float releaseCoeffFor (float grDbNow) const
    {
        float ms;
        switch (type)
        {
            case Fet: // harder compression recovers faster
                ms = std::max (4.0f, baseReleaseMs / (1.0f + (-grDbNow) / 10.0f));
                break;
            case Opto: // short bursts recover fast, sustained compression recovers slowly
            {
                const float memNorm = std::clamp (memDb / 12.0f, 0.0f, 1.0f);
                ms = baseReleaseMs * (0.25f + 1.75f * memNorm);
                break;
            }
            default:
                return releaseCoeff;
        }
        // exp (-k) with k = 1 / (sr * ms), as a short Taylor series: k is small (about 0.02 for
        // 1 ms at 48 kHz, error of the series ~k^6 / 720) and the coefficient sits just below 1, so what matters is the accuracy
        // of (1 - c), not of c.
        const float k = 1.0f / static_cast<float> (sr * ms * 0.001);
        return 1.0f - k * (1.0f - 0.5f * k * (1.0f - (1.0f / 3.0f) * k * (1.0f - 0.25f * k * (1.0f - 0.2f * k))));
    }

    int type = Vca;
    double sr = 44100.0;
    float threshold = -18.0f, ratio = 3.0f, baseReleaseMs = 200.0f;
    float attackCoeff = 0.0f, releaseCoeff = 0.0f;
    float holdMs = 0.0f;
    int holdSamples = 0, holdLeft = 0;
    float powerCoeff = 0.0f, memCoeff = 0.0f;
    float grDb = 0.0f, memDb = 0.0f, power = 0.0f;
    IdleGate gate;
};
} // namespace bidoo::dsp
