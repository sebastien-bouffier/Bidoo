#pragma once

// Synth voice filters: the families a modern synth's filter menu offers beyond the plain SVF and
// ladder types, written for Potion 0.59.0 and meant for any Bidoo synth. Each family is a mono
// kernel split three ways so a plugin can keep one set of coefficients for both channels and
// choose the kernel at compile time:
//   Coeffs                  set at control rate by design (coeffs, settings): the cutoff, resonance,
//                           a 0..1 character setting ("morph": spread, damping, gain, vowel...) and drive
//   State                   one channel's memory; reset() to silence
//   process (state, c, x)   one sample, inlined into the caller's loop
// Families with delay lines take their memory from the caller (memoryNeeded (fs) floats per channel,
// attach (state, memory, fs) once after allocating it), so a plugin can share one buffer between
// families it never runs at once. Nothing allocates and nothing throws. A NaN or an infinity puts the
// state back to silence by itself (settle(), below): no reset from outside is needed.
//
// Every resonant loop here is stable whatever the cutoff does (moved every sample, at audio rate):
// linear loops keep their gain under 1 at every frequency, nonlinear ones are limited by a bounded
// saturator. Resonance follows the SVF convention of the Bidoo synths, damping k = 2 - 1.98 res.
//
//   Slope<Low6 / High6 / Low18 / High18 / Peak24>  one-pole and 18 dB slopes; a sharper peak.
//   Dual<A, B>       two resonant 12 dB SVFs, the first below the cutoff and the second above it
//                    (morph = spread, up to two octaves each way); in parallel, or in series when
//                    one of them is a notch (so its notch stays deep).
//   Morph3<A, B, C, Two>  one SVF whose output morphs A -> B -> C (low / peak / high, low / notch /
//                    high, band / peak / notch); Two cascades a second Butterworth stage (24 dB).
//   FilteredComb<Loop, Negative>  a feedback comb tuned to the cutoff with a one-pole low-pass,
//                    high-pass or both inside the loop (morph moves them), the loop's phase taken off
//                    the delay so the comb stays in tune; positive or negative feedback.
//   Phaser<N, Negative>  N first-order all-passes spread around the cutoff (morph = spread, up to
//                    four octaves), feedback through a soft clip: N / 2 notches.
//   BandEq           a bell (Simper's SVF bell): morph = gain -24..+24 dB, res = narrowness.
//   RingMod          the input times a carrier at the cutoff; morph rounds the sine into a square
//                    (tanh), res feeds the output back.
//   ChordComb        four combs at the cutoff and at 4, 7 and 12 semitones above it, morph
//                    spreading them from unison to that chord.
//   SmallReverb      a four-line feedback delay network (Hadamard) sized by the cutoff (the lower,
//                    the larger, 5 to 28 ms), res = decay, morph = damping; dry plus the room.
//   AddBass          a 24 dB low-pass with a saturated bass band added back under it (morph, up to
//                    +12 dB): the resonance thins nothing.
//   Scream<Band>     a resonant SVF with a saturated positive feedback of its band-pass (morph, scaled
//                    by the resonance): from a plain low or band-pass to a screaming self-oscillation
//                    (full morph and resonance) the tanh holds.
//   Cmos12           an SVF whose integrators slow down with the level of their input (the secant of
//                    tanh, as in a CMOS-inverter filter): gritty and unstable-sounding with
//                    resonance; morph sweeps low -> band -> high.
//   DjFilter         a DJ mixer's one-knob filter: the cutoff's lower half closes a low-pass, its
//                    upper half opens a high-pass, the middle is flat (morph = width of the flat zone).
//   FormantBank      three band-passes at the formants of a vowel table (A, E, I, O, U), morph moving
//                    through the vowels and the cutoff shifting them (1 kHz leaves them in place).

#include "TptSvf.h"
#include "../core/IdleGate.h"
#include "../core/Inline.h"
#include "../oversampling/IirHalfBand.h"
#include "../shaping/AdaaMeanStep.h"
#include "../shaping/TanhPade.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <complex>
#include <cstddef>
#include <cstdint>

namespace bidoo::dsp::voicefilters
{
constexpr float kPi = 3.14159265f;
constexpr float kSqrt2 = 1.41421356f;

// What a family's design reads. cutoffHz is clamped to 10 Hz .. 0.45 fs inside.
struct Settings
{
    double fs = 48000.0;
    float cutoffHz = 1000.0f;
    float res = 0.0f;   // 0..1
    float morph = 0.0f; // 0..1, the family's character setting
    float drive = 0.0f; // 0..1, used inside the families that saturate (Scream, Cmos12)
};

// A NaN setting reads as the bottom of its range (std::clamp would pass it through: a NaN delay indexes a ring
// out of bounds, a NaN coefficient latches the state), the same values as std::clamp for every other input.
inline float clampHz (double fs, float hz) { return std::min (std::max (10.0f, hz), (float) (fs * 0.45)); }
inline float unit (float v) { return std::min (std::max (0.0f, v), 1.0f); }
// The bilinear transform's prewarped integrator gain, tan (pi fc / fs).
inline float prewarp (double fs, float hz) { return std::tan (kPi * clampHz (fs, hz) / (float) fs); }
inline float damping (float res) { return 2.0f - 1.98f * unit (res); }
// The secant of a saturator through the origin, u / v (in (0, 1]).
BIDOO_DSP_INLINE float secant (float u, float v) { return std::abs (v) > 1.0e-4f ? u / v : 1.0f; }

using SvfC = TptSvfCoeffs<float>;
using SvfS = TptSvfState<float>;
using SvfOut = TptSvfOut<float>;

// The responses an SVF gives from its three outputs; band is normalised (unity at the cutoff).
enum class Resp { Low, High, Band, Peak, Notch };
template <Resp R>
BIDOO_DSP_INLINE float pick (const SvfOut& o, float k)
{
    if constexpr (R == Resp::Low)
        return o.lp;
    else if constexpr (R == Resp::High)
        return o.hp;
    else if constexpr (R == Resp::Band)
        return o.bp * k;
    else if constexpr (R == Resp::Peak)
        return o.lp - o.hp;
    else
        return o.lp + o.hp;
}
// The response's gain at DC and at the top, for the level of a parallel pair.
constexpr float dcGain (Resp r) { return r == Resp::Low || r == Resp::Peak || r == Resp::Notch ? 1.0f : 0.0f; }
constexpr float topGain (Resp r) { return r == Resp::High || r == Resp::Notch ? 1.0f : (r == Resp::Peak ? -1.0f : 0.0f); }
constexpr float constAbs (float v) { return v < 0.0f ? -v : v; }

// A ring of floats in the caller's memory: read `delay` samples before the write position, then
// push. Hermite reads (4-point, 3rd order) as Potion's combs: a flat top and in-tune sweeps.
struct Ring
{
    float* d = nullptr;
    int n = 0, pos = 0;

    void attach (float* memory, int length)
    {
        d = memory;
        n = length;
        pos = 0;
    }
    void clear()
    {
        if (d != nullptr)
            std::fill (d, d + n, 0.0f);
        pos = 0;
    }
    BIDOO_DSP_INLINE void push (float x)
    {
        d[pos] = x;
        pos = pos + 1 < n ? pos + 1 : 0;
    }
    // a whole number of samples back, 1 <= delay <= n - 1
    BIDOO_DSP_INLINE float at (int delay) const
    {
        const int i = pos - delay;
        return d[i < 0 ? i + n : i];
    }
    // 2 <= delay <= n - 3
    BIDOO_DSP_INLINE float hermite (float delay) const
    {
        float readPos = (float) pos - delay;
        if (readPos < 0.0f)
            readPos += (float) n;
        int i0 = (int) readPos;
        const float t = readPos - (float) i0;
        if (i0 >= n)
            i0 -= n;
        const int im1 = i0 > 0 ? i0 - 1 : n - 1;
        const int i1 = i0 + 1 < n ? i0 + 1 : i0 + 1 - n;
        const int i2 = i0 + 2 < n ? i0 + 2 : i0 + 2 - n;
        const float xm1 = d[im1], x0 = d[i0], x1 = d[i1], x2 = d[i2];
        const float c = 0.5f * (x1 - xm1);
        const float v = x0 - x1;
        const float w = c + v;
        const float a = w + v + 0.5f * (x2 - x0);
        const float b = w + a;
        return ((a * t - b) * t + c) * t + x0;
    }
};

// Every family's process() ends here: a NaN or an infinity (in the input, or grown in a loop) would
// stay in the state forever, so the state goes back to silence (its reset(), memory included) and the
// sample is 0; from the next sample on the family plays as a freshly reset one. Every state reaches
// the output on the sample it goes bad, so the output is all there is to check: one compare per
// sample, and finite audio is untouched.
template <typename State>
BIDOO_DSP_NOINLINE float resetToSilence (State& st)
{
    st.reset();
    return 0.0f;
}

template <typename State>
BIDOO_DSP_INLINE float settle (State& st, float y)
{
    // NaN or infinity: false for NaN, so the test is written the way round that NaN fails it (one
    // compare, cheaper than std::isfinite in MSVC's loops)
    if (! (std::fabs (y) <= 3.40282347e38f))
        return resetToSilence (st);
    return y;
}

// The longest comb any family here tunes: 20 Hz.
inline int combLength (double fs) { return (int) (fs / 20.0) + 4; }

// ---------------------------------------------------------------------------------------------
enum class SlopeKind { Low6, High6, Low18, High18, Peak24 };

template <SlopeKind K>
struct Slope
{
    struct Coeffs
    {
        SvfC svf;
        float G = 0.1f; // the one-pole's G = g / (1 + g)
    };
    struct State
    {
        SvfS s1, s2;
        TptOnePole<float> p;
        void reset()
        {
            s1.reset();
            s2.reset();
            p.reset();
        }
    };

    static void design (Coeffs& c, const Settings& s)
    {
        const float g = prewarp (s.fs, s.cutoffHz);
        c.G = g / (1.0f + g);
        const float k = damping (s.res);
        // Peak 24: two peak stages, each with the square root of the 12 dB peak's height (2 / k), so
        // the peak is as tall but narrower, and both ends stay at unity
        c.svf = SvfC::make (g, K == SlopeKind::Peak24 ? std::sqrt (2.0f * k) : k);
    }

    BIDOO_DSP_INLINE static float process (State& st, const Coeffs& c, float x)
    {
        if constexpr (K == SlopeKind::Low6)
            return settle (st, st.p.lowPass (x, c.G));
        else if constexpr (K == SlopeKind::High6)
            return settle (st, st.p.highPass (x, c.G));
        else if constexpr (K == SlopeKind::Low18)
            return settle (st, st.p.lowPass (st.s1.tick (x, c.svf).lp, c.G));
        else if constexpr (K == SlopeKind::High18)
            return settle (st, st.p.highPass (st.s1.tick (x, c.svf).hp, c.G));
        else
            return settle (st, pick<Resp::Peak> (st.s2.tick (pick<Resp::Peak> (st.s1.tick (x, c.svf), c.svf.k), c.svf), c.svf.k));
    }
};

// ---------------------------------------------------------------------------------------------
template <Resp A, Resp B>
struct Dual
{
    static constexpr bool kSeries = A == Resp::Notch || B == Resp::Notch;
    // a parallel pair's level: the sum held to unity at DC and at the top
    static constexpr float kGain = 1.0f
                                   / std::max (1.0f, std::max (constAbs (dcGain (A) + dcGain (B)), constAbs (topGain (A) + topGain (B))));

    struct Coeffs
    {
        SvfC a, b;
    };
    struct State
    {
        SvfS a, b;
        void reset()
        {
            a.reset();
            b.reset();
        }
    };

    static void design (Coeffs& c, const Settings& s)
    {
        const float spread = std::exp2 (2.0f * unit (s.morph)); // up to two octaves each way
        const float k = damping (s.res);
        c.a = SvfC::make (prewarp (s.fs, s.cutoffHz / spread), k);
        c.b = SvfC::make (prewarp (s.fs, s.cutoffHz * spread), k);
    }

    BIDOO_DSP_INLINE static float process (State& st, const Coeffs& c, float x)
    {
        if constexpr (kSeries)
            return settle (st, pick<B> (st.b.tick (pick<A> (st.a.tick (x, c.a), c.a.k), c.b), c.b.k));
        else
            return settle (st, (pick<A> (st.a.tick (x, c.a), c.a.k) + pick<B> (st.b.tick (x, c.b), c.b.k)) * kGain);
    }
};

// ---------------------------------------------------------------------------------------------
template <Resp A, Resp B, Resp C, bool Two>
struct Morph3
{
    struct Coeffs
    {
        SvfC first, second;
        float m = 0.0f; // 0..2
    };
    struct State
    {
        SvfS a, b;
        void reset()
        {
            a.reset();
            b.reset();
        }
    };

    static void design (Coeffs& c, const Settings& s)
    {
        const float g = prewarp (s.fs, s.cutoffHz);
        c.first = SvfC::make (g, damping (s.res));
        c.second = SvfC::make (g, kSqrt2);
        c.m = 2.0f * unit (s.morph);
    }

    BIDOO_DSP_INLINE static float blend (const SvfOut& o, float k, float m)
    {
        const float a = pick<A> (o, k), b = pick<B> (o, k), cc = pick<C> (o, k);
        return m < 1.0f ? a + m * (b - a) : b + (m - 1.0f) * (cc - b);
    }

    BIDOO_DSP_INLINE static float process (State& st, const Coeffs& c, float x)
    {
        const float y = blend (st.a.tick (x, c.first), c.first.k, c.m);
        if constexpr (! Two)
            return settle (st, y);
        else
            return settle (st, blend (st.b.tick (y, c.second), c.second.k, c.m));
    }
};

// ---------------------------------------------------------------------------------------------
enum class CombLoop { Low, High, Band };

template <CombLoop L, bool Negative>
struct FilteredComb
{
    struct Coeffs
    {
        float delay = 100.0f, fb = 0.0f, gLow = 0.9f, gHigh = 0.0f, out = 1.0f;
    };
    struct State
    {
        Ring ring;
        TptOnePole<float> low, high;
        void reset()
        {
            ring.clear();
            low.reset();
            high.reset();
        }
    };

    static int memoryNeeded (double fs) { return combLength (fs); }
    static void attach (State& st, float* memory, double fs) { st.ring.attach (memory, memoryNeeded (fs)); }

    static void design (Coeffs& c, const Settings& s)
    {
        const float fc = clampHz (s.fs, s.cutoffHz);
        const float m = unit (s.morph);
        const float top = (float) (s.fs * 0.45);
        // Low (Damp): the loop's low-pass from 0.45 fs down to 1.5 x the cutoff; High (Thin): its
        // high-pass from four octaves under the cutoff up to 1.5 x; Band (Focus): both closing in on it
        float fl = top, fh = 0.0f;
        if constexpr (L == CombLoop::Low)
            fl = top * std::pow (std::min (1.5f * fc, top) / top, m);
        else if constexpr (L == CombLoop::High)
            fh = fc * std::exp2 (-4.0f + 4.585f * m);
        else
        {
            fl = top * std::pow (std::min (2.0f * fc, top) / top, m);
            fh = fc * std::exp2 (-4.0f + 3.4f * m);
        }
        const float gl = std::tan (kPi * std::min (fl, top) / (float) s.fs);
        const float gh = std::tan (kPi * std::min (fh, top) / (float) s.fs);
        c.gLow = gl / (1.0f + gl);
        c.gHigh = gh / (1.0f + gh);
        // the loop filters' phase delay comes off the delay, measured at whichever of the first four
        // peaks the loop passes loudest (the fundamental with the low-pass, upper ones with the
        // high-pass, whose phase turns fast near its corner): that peak stays exactly in tune
        auto loopAt = [&] (float ww)
        {
            const std::complex<float> z1 = std::polar (1.0f, -ww);
            auto onePoleLow = [&] (float gg) { return gg * (1.0f + z1) / ((1.0f + gg) - (1.0f - gg) * z1); };
            std::complex<float> loop = 1.0f;
            if constexpr (L != CombLoop::High)
                loop *= onePoleLow (gl);
            if constexpr (L != CombLoop::Low)
                loop *= 1.0f - onePoleLow (gh);
            return loop;
        };
        const float w1 = (Negative ? kPi : 2.0f * kPi) * fc / (float) s.fs; // the first peak
        float w = w1;
        float most = -1.0f;
        for (int n = 1; n <= 4; ++n)
        {
            const float wn = w1 * (float) (Negative ? 2 * n - 1 : n); // a negative comb peaks on odd multiples
            if (wn >= kPi)
                break;
            const float a = std::abs (loopAt (wn));
            if (a > most + 1.0e-3f)
                most = a, w = wn;
        }
        const float lag = -std::arg (loopAt (w)) / w;
        c.delay = std::clamp ((float) s.fs / fc - lag, 2.0f, (float) combLength (s.fs) - 3.0f);
        // the loop filters' gain is at most 1 everywhere, so |fb| < 1 keeps it stable
        const float fb = 0.985f * unit (s.res);
        c.fb = Negative ? -fb : fb;
        c.out = 1.0f - 0.5f * fb;
    }

    BIDOO_DSP_INLINE static float process (State& st, const Coeffs& c, float x)
    {
        float d = st.ring.hermite (c.delay);
        if constexpr (L != CombLoop::High)
            d = st.low.lowPass (d, c.gLow);
        if constexpr (L != CombLoop::Low)
            d = st.high.highPass (d, c.gHigh);
        // a soft limit at +-2 (linear to about +-1): the interpolated read's gain can pass 1 a little
        // when the delay moves every sample, and this keeps the loop bounded whatever the sweep
        const float y = x + c.fb * 2.0f * tanhPade (0.5f * d);
        st.ring.push (y);
        return settle (st, y * c.out);
    }
};

// ---------------------------------------------------------------------------------------------
template <int N, bool Negative>
struct Phaser
{
    static_assert (N >= 2 && N <= 32);
    struct Coeffs
    {
        float G[N] {};
        float fb = 0.0f;
    };
    struct State
    {
        TptOnePole<float> ap[N];
        float last = 0.0f;
        void reset()
        {
            for (auto& a : ap)
                a.reset();
            last = 0.0f;
        }
    };

    static void design (Coeffs& c, const Settings& s)
    {
        const float m = unit (s.morph);
        for (int i = 0; i < N; ++i)
        {
            const float g = prewarp (s.fs, s.cutoffHz * std::exp2 (m * 4.0f * ((float) i / (float) (N - 1) - 0.5f)));
            c.G[i] = g / (1.0f + g);
        }
        const float fb = 0.9f * unit (s.res);
        c.fb = Negative ? -fb : fb;
    }

    BIDOO_DSP_INLINE static float process (State& st, const Coeffs& c, float x)
    {
        float u = x + c.fb * st.last;
        for (int i = 0; i < N; ++i)
            u = st.ap[i].allPass (u, c.G[i]);
        st.last = tanhPade (u); // the feedback soft-limited
        return settle (st, 0.5f * (x + u));
    }
};

// ---------------------------------------------------------------------------------------------
struct BandEq
{
    struct Coeffs
    {
        SvfC svf;
        float m1 = 0.0f;
    };
    struct State
    {
        SvfS s;
        void reset() { s.reset(); }
    };

    static void design (Coeffs& c, const Settings& s)
    {
        const float A = std::pow (10.0f, (unit (s.morph) - 0.5f) * 48.0f / 40.0f); // -24..+24 dB
        const float q = 0.5f + 11.5f * unit (s.res) * unit (s.res);
        const float k = 1.0f / (q * A);
        c.svf = SvfC::make (prewarp (s.fs, s.cutoffHz), k);
        c.m1 = k * (A * A - 1.0f);
    }

    BIDOO_DSP_INLINE static float process (State& st, const Coeffs& c, float x) { return settle (st, x + c.m1 * st.s.tick (x, c.svf).bp); }
};

// ---------------------------------------------------------------------------------------------
struct RingMod
{
    // The carrier is tanh (beta sin) of a sine turned by a rotation (cos / sin of the step, no sine per sample).
    // Its harmonics fall off as e^(-n a), a = asinh (pi / (2 beta)): beta is held down as the cutoff rises so that the
    // last harmonic under the host's Nyquist (n = fs / f) is under -60 dB (at fs / 3 and up
    // the carrier is a plain sine).
    //
    // The core runs at twice the rate, between a half-band (<8, 40>) and NyquistStop2x (70 dB from the host's Nyquist,
    // then one sample in two): the input times the carrier's harmonics, and each pass of the feedback that moves them
    // up by one more carrier step, went past Nyquist and folded at 1 x (+13 dB against the input's level on tones of 4
    // to 12 kHz, F-1089). At 2 x the products have 24 kHz more to fall in before they fold, and the elliptic, not a
    // half-band, removes what lies just past the host's Nyquist (a half-band lets half of it fold to 22..24 kHz). About
    // three samples of delay (at the host's rate) more.
    //
    // The feedback passes a 2-pole low pass (Butterworth at 0.4 of the host's rate, at 2 x) before its saturator: at
    // full resonance a carrier near 10 kHz moved the products up by one carrier step on each pass, and the saturator's
    // harmonics of them, until they came past 3 / 2 of the host's rate and folded under its Nyquist (-35 to -45 dB re
    // the input at 9 to 12 kHz, F-1089; -67 dB or under since). The loop keeps what lies under the host's Nyquist.
    using Half = IirHalfBandCoefs<8, 40>;
    struct Coeffs
    {
        double cs = 1.0, sn = 0.0;
        float beta = 0.05f, norm = 1.0f, fb = 0.0f;
        float b0 = 1.0f, b1 = 0.0f, a1 = 0.0f, a2 = 0.0f; // the feedback's low pass (b2 = b0)
    };
    struct State
    {
        double s = 0.0, c = 1.0; // sin and cos of the carrier's phase
        float last = 0.0f;
        float z1 = 0.0f, z2 = 0.0f; // the feedback low pass (transposed direct form II)
        IirHalfBand<8> up;
        NyquistStop2x down;
        void reset()
        {
            s = 0.0;
            c = 1.0;
            last = 0.0f;
            z1 = z2 = 0.0f;
            up = {};
            down.reset();
        }
    };

    static void design (Coeffs& c, const Settings& s)
    {
        const float inc = clampHz (s.fs, s.cutoffHz) / (float) (2.0 * s.fs);
        const double w = 6.283185307179586 * (double) inc;
        c.cs = std::cos (w);
        c.sn = std::sin (w);
        // a >= ln (1000) / n with n = fs / f at the host's rate (the carrier as it was at 1 x: what lies past the
        // host's Nyquist is the band limit's to remove, and a richer carrier would only put more there)
        const float limit = kPi / (2.0f * std::sinh (13.8f * 2.0f * inc));
        c.beta = std::min (0.05f + 5.0f * unit (s.morph), std::max (0.05f, limit));
        c.norm = 1.0f / tanhPade (c.beta);
        c.fb = 0.9f * unit (s.res);
        // Butterworth low pass at 0.4 fs, run at 2 fs (bilinear, prewarped)
        const double k = std::tan (3.141592653589793 * 0.2), k2 = k * k, q = 1.4142135623730951 * k;
        const double n = 1.0 / (1.0 + q + k2);
        c.b0 = (float) (k2 * n);
        c.b1 = (float) (2.0 * k2 * n);
        c.a1 = (float) (2.0 * (k2 - 1.0) * n);
        c.a2 = (float) ((1.0 - q + k2) * n);
    }

    BIDOO_DSP_INLINE static float process (State& st, const Coeffs& c, float x)
    {
        // the half-band reads a NaN or an infinity as 0 and the output stays finite, so settle() alone would
        // never see it: a bad input takes the same way back to silence as a bad output
        if (! (std::fabs (x) <= 3.40282347e38f))
            return resetToSilence (st);
        float a, b;
        st.up.up (Half::c, x, a, b);
        st.down.process (core (st, c, a));
        return settle (st, st.down.process (core (st, c, b)));
    }

private:
    BIDOO_DSP_INLINE static float core (State& st, const Coeffs& c, float x)
    {
        const double ns = st.s * c.cs + st.c * c.sn, nc = st.c * c.cs - st.s * c.sn;
        const double g = 1.5 - 0.5 * (ns * ns + nc * nc); // keeps the rotation's radius at 1
        st.s = ns * g;
        st.c = nc * g;
        const float carrier = tanhPade (c.beta * (float) st.s) * c.norm;
        const float v = st.last;
        const float lp = c.b0 * v + st.z1;
        st.z1 = c.b1 * v - c.a1 * lp + st.z2;
        st.z2 = c.b0 * v - c.a2 * lp;
        const float y = (x + c.fb * tanhPade (lp)) * carrier;
        st.last = y;
        return y;
    }
};

// ---------------------------------------------------------------------------------------------
struct ChordComb
{
    static constexpr int kCombs = 4;
    // the four combs' intervals at full morph, in semitones: root, major third, fifth, octave
    static constexpr float kSemis[kCombs] { 0.0f, 4.0f, 7.0f, 12.0f };

    struct Coeffs
    {
        float delay[kCombs] { 100.0f, 100.0f, 100.0f, 100.0f };
        float fb = 0.0f, out = 0.25f;
    };
    struct State
    {
        Ring ring[kCombs];
        AdaaMeanStep adaa[kCombs]; // each comb's feedback saturator, anti-aliased (half a sample late)
        void reset()
        {
            for (auto& r : ring)
                r.clear();
            for (auto& a : adaa)
                a.reset();
        }
    };

    // The feedback's soft clip, u - 4 u^3 / 27 up to |u| = 1.5 (slope 1 at 0, 0 at the knee) then +-1: a
    // polynomial antiderivative, so its first-order ADAA (shaping/AdaaMeanStep.h, the curve's mean from the
    // last input to this one) costs no table or libm call. A bare tanh there folded the third harmonic of
    // a tone near 12 kHz back to -53 dB re it, over the -60 dB contract (F-1089); the mean takes it to
    // -80. It is half a sample late: the comb reads half a sample sooner, so the tuning is the same
    // (delays 2.5 samples and up, 19 kHz at 48 kHz). The mean is also the two-point average of a plucked
    // string's loop: the high partials ring shorter (3 dB per pass at fs / 4), a change of sound.
    BIDOO_DSP_INLINE static float clip (float u)
    {
        return u >= 1.5f ? 1.0f : u <= -1.5f ? -1.0f : u - (4.0f / 27.0f) * u * u * u;
    }
    BIDOO_DSP_INLINE static double clipF1 (float u)
    {
        const double a = std::abs ((double) u);
        const double a2 = a * a;
        return a >= 1.5 ? a - 0.5625 : 0.5 * a2 - a2 * a2 / 27.0;
    }

    // each comb tunes down to 40 Hz
    static int ringLength (double fs) { return (int) (fs / 40.0) + 4; }
    static int memoryNeeded (double fs) { return kCombs * ringLength (fs); }
    static void attach (State& st, float* memory, double fs)
    {
        for (int i = 0; i < kCombs; ++i)
            st.ring[i].attach (memory + i * ringLength (fs), ringLength (fs));
    }

    static void design (Coeffs& c, const Settings& s)
    {
        const float m = unit (s.morph);
        const float fc = clampHz (s.fs, s.cutoffHz);
        for (int i = 0; i < kCombs; ++i)
            c.delay[i] = std::clamp ((float) s.fs / (fc * std::exp2 (m * kSemis[i] / 12.0f)), 2.5f, (float) ringLength (s.fs) - 3.0f) - 0.5f;
        c.fb = 0.97f * unit (s.res);
        c.out = (1.0f - 0.5f * c.fb) / (float) kCombs;
    }

    BIDOO_DSP_INLINE static float process (State& st, const Coeffs& c, float x)
    {
        float sum = 0.0f;
        for (int i = 0; i < kCombs; ++i)
        {
            const float u = 0.5f * st.ring[i].hermite (c.delay[i]); // delay: half a sample short, for the ADAA's
            const float y = x + c.fb * 2.0f * st.adaa[i].mean (u, clip, clipF1); // bounded as FilteredComb's
            st.ring[i].push (y);
            sum += y;
        }
        return settle (st, sum * c.out);
    }
};

// ---------------------------------------------------------------------------------------------
struct SmallReverb
{
    static constexpr int kLines = 4;
    static constexpr float kMaxSeconds = 0.028f;
    // the lines' lengths as fractions of the room's time (mutually prime-ish, a little different on
    // the right so the two channels decorrelate); the channel picks a set with `right` in attach
    static constexpr float kWeights[2][kLines] { { 0.731f, 0.829f, 0.917f, 1.0f }, { 0.703f, 0.851f, 0.893f, 0.983f } };

    struct Coeffs
    {
        float time = 0.01f; // seconds
        float fb = 0.5f, gDamp = 0.9f, in = 0.5f, glide = 0.01f; // glide: the lines' length follows the time at this rate per sample
        double fs = 48000.0;
    };
    struct State
    {
        Ring ring[kLines];
        TptOnePole<float> damp[kLines];
        float len[kLines] { -1.0f, -1.0f, -1.0f, -1.0f }; // each line's length in samples, gliding to its target (-1: not set yet)
        int side = 0;
        void reset()
        {
            for (int i = 0; i < kLines; ++i)
            {
                ring[i].clear();
                damp[i].reset();
                len[i] = -1.0f;
            }
        }
    };

    static int lineLength (double fs) { return (int) (fs * kMaxSeconds) + 4; }
    static int memoryNeeded (double fs) { return kLines * lineLength (fs); }
    // right: the channel takes the second set of line lengths
    static void attach (State& st, float* memory, double fs, bool right = false)
    {
        st.side = right ? 1 : 0;
        for (int i = 0; i < kLines; ++i)
            st.ring[i].attach (memory + i * lineLength (fs), lineLength (fs));
    }

    static void design (Coeffs& c, const Settings& s)
    {
        // the lower the cutoff, the larger the room: 28 ms at 20 Hz, 10.5 ms at 1 kHz, 5 ms at 20 kHz
        c.time = kMaxSeconds * std::pow (20.0f / std::max (20.0f, clampHz (s.fs, s.cutoffHz)), 0.25f);
        c.fb = 0.35f + 0.63f * unit (s.res);
        // the input scaled by sqrt (1 - fb^2), so the room's level stays about the same whatever the decay
        c.in = std::sqrt (1.0f - c.fb * c.fb);
        const float top = (float) (s.fs * 0.45);
        const float fd = top * std::pow (1500.0f / top, unit (s.morph));
        const float g = std::tan (kPi * std::min (fd, top) / (float) s.fs);
        c.gDamp = g / (1.0f + g);
        c.fs = s.fs;
        c.glide = 1.0f - std::exp (-1.0f / (0.003f * (float) s.fs)); // 3 ms
    }

    BIDOO_DSP_INLINE static float process (State& st, const Coeffs& c, float x)
    {
        float d[kLines];
        for (int i = 0; i < kLines; ++i)
        {
            // a line's whole-sample length is the target; a sweep of the cutoff moves it by a sample at a time, and a jump of a whole
            // sample in a loop fed back at 0.98 crackles: the length glides to it (read by Hermite while it moves, exactly while it rests)
            const float target = (float) std::clamp ((int) ((float) c.fs * c.time * kWeights[st.side][i]), 2, st.ring[i].n - 3);
            float& len = st.len[i];
            if (len < 0.0f)
                len = target;
            else if (len != target)
            {
                const float next = len + (target - len) * c.glide;
                // a float this long has a coarse ulp: the step can round to nothing short of the target, so it lands within 0.02
                len = (std::abs (target - next) < 0.02f || next == len) ? target : next;
            }
            const float line = len == target ? st.ring[i].at ((int) target) : st.ring[i].hermite (len);
            d[i] = st.damp[i].lowPass (line, c.gDamp);
        }
        // the Hadamard matrix (orthogonal, so with fb < 1 and the dampers under unity the loop decays)
        const float a = d[0] + d[1], b = d[0] - d[1], e = d[2] + d[3], f = d[2] - d[3];
        const float h[kLines] { 0.5f * (a + e), 0.5f * (b + f), 0.5f * (a - e), 0.5f * (b - f) };
        for (int i = 0; i < kLines; ++i)
            st.ring[i].push (c.in * x + c.fb * h[i]);
        return settle (st, x + 0.6f * (d[0] - d[1] + d[2] - d[3]) * 0.5f);
    }
};

// ---------------------------------------------------------------------------------------------
struct AddBass
{
    struct Coeffs
    {
        SvfC first, second;
        float gBass = 0.1f, bass = 0.0f;
    };
    struct State
    {
        SvfS a, b;
        TptOnePole<float> low;
        void reset()
        {
            a.reset();
            b.reset();
            low.reset();
        }
    };

    static void design (Coeffs& c, const Settings& s)
    {
        const float g = prewarp (s.fs, s.cutoffHz);
        c.first = SvfC::make (g, damping (s.res));
        c.second = SvfC::make (g, kSqrt2);
        const float gb = prewarp (s.fs, std::min (0.5f * s.cutoffHz, 250.0f)); // the bass band: under the cutoff, at most 250 Hz
        c.gBass = gb / (1.0f + gb);
        c.bass = std::pow (10.0f, 12.0f * unit (s.morph) / 20.0f) - 1.0f;
    }

    BIDOO_DSP_INLINE static float process (State& st, const Coeffs& c, float x)
    {
        const float low = st.b.tick (st.a.tick (x, c.first).lp, c.second).lp;
        const float bass = st.low.lowPass (x, c.gBass);
        return settle (st, low + c.bass * 0.5f * tanhPade (2.0f * bass)); // the bass rounded as it grows
    }
};

// ---------------------------------------------------------------------------------------------
template <bool Band>
struct Scream
{
    struct Coeffs
    {
        SvfC svf;
        float fb = 0.0f, beta = 1.0f;
    };
    struct State
    {
        SvfS s;
        float u = 0.0f; // the last input to the filter: where the next solve starts
        void reset()
        {
            s.reset();
            u = 0.0f;
        }
    };

    static void design (Coeffs& c, const Settings& s)
    {
        c.svf = SvfC::make (prewarp (s.fs, s.cutoffHz), 2.0f - 1.6f * unit (s.res));
        // past 1 the loop sings, held by the tanh: at full Morph from about 60 % resonance up
        c.fb = 1.25f * unit (s.morph) * (0.5f + 0.5f * unit (s.res));
        c.beta = 1.5f + 4.0f * unit (s.drive);
    }

    BIDOO_DSP_INLINE static float process (State& st, const Coeffs& c, float x)
    {
        // The loop is solved without a sample of delay (a delay put the singing off the cutoff, more so the higher the cutoff
        // and the lower the rate, and let the tanh's harmonics fold): the filter's band-pass is linear in its input,
        // bp = a2 u + gamma, so u = x + (fb / beta) tanh (beta k bp) takes two Newton steps from the last u. The slope of the
        // loop, fb k a2 sech^2, stays well under 1 (k a2 < 1/2), so the root is unique and two steps contract on it (error ratio under 0.6 each).
        const float k = c.svf.k, gamma = c.svf.a1 * st.s.ic1 - c.svf.a2 * st.s.ic2, fbb = c.fb / c.beta, slope = c.fb * k * c.svf.a2;
        float u = c.fb != 0.0f ? st.u : x;
        for (int it = 0; it < (c.fb != 0.0f ? 2 : 0); ++it)
        {
            const float t = tanhPade (c.beta * k * (c.svf.a2 * u + gamma));
            u -= (u - x - fbb * t) / (1.0f - slope * (1.0f - t * t));
        }
        st.u = u;
        const auto o = st.s.tick (u, c.svf);
        if constexpr (Band)
            return settle (st, o.bp * k);
        else
            return settle (st, o.lp);
    }
};

// ---------------------------------------------------------------------------------------------
struct Cmos12
{
    struct Coeffs
    {
        float g = 0.1f, k = 2.0f, a = 1.0f, m = 0.0f;
        float kd = 0.1f; // the detector's one-pole coefficient
    };
    struct State
    {
        SvfS s;
        float t = 1.0f;          // the last sample's secant
        float d1 = 0.0f, d2 = 0.0f; // the detector's two one-poles
        void reset()
        {
            s.reset();
            t = 1.0f;
            d1 = d2 = 0.0f;
        }
    };

    static void design (Coeffs& c, const Settings& s)
    {
        c.g = prewarp (s.fs, s.cutoffHz);
        c.k = damping (s.res);
        c.a = 0.8f + 3.0f * unit (s.drive);
        c.m = 2.0f * unit (s.morph);
        const float fd = std::min (clampHz (s.fs, s.cutoffHz), (float) (s.fs / 24.0));
        c.kd = 1.0f - std::exp (-2.0f * kPi * fd / (float) s.fs);
    }

    BIDOO_DSP_INLINE static float process (State& st, const Coeffs& c, float x)
    {
        // the integrators' gain bent by the secant of tanh at the last high-pass (their input): loud
        // or resonant signals slow the filter down, which is the grit; g t > 0, so it stays stable.
        // The secant reads the high-pass through two one-poles at the cutoff (at most fs / 24): taken
        // from the bare high-pass, it moved the gain at the rate of the signal's own top, and its products
        // with the signal folded back (-18 dB re the fundamental on a 16.7 kHz tone, F-1089); slowed so, the
        // gain follows the band the filter sits on, where the grit is heard, and the products stay low.
        const float g = c.g * st.t;
        const float a1 = 1.0f / (1.0f + g * (g + c.k));
        const auto o = st.s.tick (x, a1, g * a1, g * g * a1, c.k);
        st.d1 += c.kd * (c.a * o.hp - st.d1);
        st.d2 += c.kd * (st.d1 - st.d2);
        const float v = st.d2;
        st.t = secant (tanhPade (v), v);
        const float band = o.bp * c.k;
        return settle (st, c.m < 1.0f ? o.lp + c.m * (band - o.lp) : band + (c.m - 1.0f) * (o.hp - band));
    }
};

// ---------------------------------------------------------------------------------------------
struct DjFilter
{
    struct Coeffs
    {
        SvfC low, high;
    };
    struct State
    {
        SvfS a, b;
        void reset()
        {
            a.reset();
            b.reset();
        }
    };

    static void design (Coeffs& c, const Settings& s)
    {
        // the knob's place from 20 Hz (0) to 20 kHz (1); its middle third or so is flat
        const float p = std::clamp (std::log2 (std::max (20.0f, s.cutoffHz) / 20.0f) / std::log2 (1000.0f), 0.0f, 1.0f);
        const float w = 0.03f + 0.17f * unit (s.morph);
        const float edge = 0.5f - w;
        const float res = unit (s.res);
        // each side's resonance fades in over the first tenth of its travel, so the parked filter
        // (the low-pass at the top, the high-pass at the bottom) adds no bump
        const float lowTravel = std::clamp ((edge - p) / edge, 0.0f, 1.0f);
        const float highTravel = std::clamp ((p - 0.5f - w) / edge, 0.0f, 1.0f);
        const float lowHz = lowTravel > 0.0f ? 20000.0f * std::pow (1.0f / 1000.0f, lowTravel) : 20000.0f;
        const float highHz = highTravel > 0.0f ? 20.0f * std::pow (1000.0f, highTravel) : 10.0f;
        // Butterworth at res 0, a Q of about 9 at full resonance (a DJ filter's bump, never a whistle)
        c.low = SvfC::make (prewarp (s.fs, lowHz), kSqrt2 - 1.3f * res * std::min (1.0f, 10.0f * lowTravel));
        c.high = SvfC::make (prewarp (s.fs, highHz), kSqrt2 - 1.3f * res * std::min (1.0f, 10.0f * highTravel));
    }

    BIDOO_DSP_INLINE static float process (State& st, const Coeffs& c, float x) { return settle (st, st.b.tick (st.a.tick (x, c.low).lp, c.high).hp); }
};

// ---------------------------------------------------------------------------------------------
// A vowel: three formants, each a frequency (Hz) and a level (dB).
struct Vowel
{
    float f[3][2];
};
// A, E, I, O, U sung by a female voice (from the published averages of vowel formants)
inline constexpr Vowel kFemaleVowels[5] {
    { { { 850.0f, 0.0f }, { 1220.0f, -5.0f }, { 2810.0f, -28.0f } } },
    { { { 610.0f, 0.0f }, { 2330.0f, -14.0f }, { 2990.0f, -18.0f } } },
    { { { 310.0f, 0.0f }, { 2790.0f, -20.0f }, { 3310.0f, -24.0f } } },
    { { { 590.0f, 0.0f }, { 920.0f, -8.0f }, { 2710.0f, -30.0f } } },
    { { { 370.0f, 0.0f }, { 950.0f, -14.0f }, { 2670.0f, -36.0f } } },
};

template <const Vowel* Table>
struct FormantBank
{
    struct Coeffs
    {
        SvfC band[3];
        float gain[3] { 1.0f, 1.0f, 1.0f };
    };
    struct State
    {
        SvfS s[3];
        void reset()
        {
            for (auto& b : s)
                b.reset();
        }
    };

    static void design (Coeffs& c, const Settings& s)
    {
        const float pos = unit (s.morph) * 4.0f;
        const int v0 = std::min (3, (int) pos);
        const float t = pos - (float) v0;
        const float shift = std::min (std::max (0.25f, s.cutoffHz / 1000.0f), 4.0f);
        const float q = 4.0f + unit (s.res) * 16.0f;
        for (int b = 0; b < 3; ++b)
        {
            const float hz = std::exp (std::log (Table[v0].f[b][0]) * (1.0f - t) + std::log (Table[v0 + 1].f[b][0]) * t) * shift;
            const float db = Table[v0].f[b][1] * (1.0f - t) + Table[v0 + 1].f[b][1] * t;
            c.band[b] = SvfC::make (std::tan (kPi * std::min (std::max (30.0f, hz), (float) (s.fs * 0.45)) / (float) s.fs), 1.0f / q);
            c.gain[b] = std::pow (10.0f, db / 20.0f) * 2.0f;
        }
    }

    BIDOO_DSP_INLINE static float process (State& st, const Coeffs& c, float x)
    {
        float y = 0.0f;
        for (int b = 0; b < 3; ++b)
            y += st.s[b].tick (x, c.band[b]).bp * c.band[b].k * c.gain[b];
        return settle (st, y);
    }
};
// ------------------------------------------------------------------------------------------------------ idle paths
// F-1277. The voice filters are per-sample kernels (`F::process (st, c, x)`, no branch in the sample path). A block
// caller (a plugin's loop, the contract tests) rests them with IdleBlock below: a block of exact zeros met asleep
// (fresh, reset, or after `tail` samples of silent input) is answered with zeros and no work, any other block is
// computed by the unchanged kernel (output bit for bit as before). Tails are worked from the coefficients: a loop of
// gain fb needs ln (1e-8) / ln (fb) passes of its delay; fb at 1 or more (a loop that sings and holds) never sleeps
// once it has sounded (kIdleNever: the gate counts no silence meanwhile, so the tail starts when the loop is let go).
constexpr std::int64_t kIdleNever = IdleGate::kNever;

inline double idlePasses (double fb)
{
    fb = std::fabs (fb);
    if (fb < 1.0e-3)
        return 1.0;
    if (fb >= 1.0)
        return 1.0e18;
    return std::ceil (std::log (1.0e-8) / std::log (fb));
}
inline std::int64_t idleSamples (double samples) { return samples >= 1.0e15 ? kIdleNever : (std::int64_t) samples; }

// Per voice filter: samples (coeffs, rate) -> its tail; a filter without one is not gated.
template <class F>
struct IdleTail
{
};

// Phaser: the feedback (fb <= 0.9, through a tanh of slope <= 1) goes round N all-passes whose delay is 1 / g samples at DC.
template <int N, bool Negative>
struct IdleTail<Phaser<N, Negative>>
{
    static std::int64_t samples (const typename Phaser<N, Negative>::Coeffs& c, double)
    {
        double sum = 0.0, longest = 0.0;
        for (int i = 0; i < N; ++i)
        {
            const double tau = (1.0 - (double) c.G[i]) / std::max ((double) c.G[i], 1.0e-6);
            sum += tau;
            longest = std::max (longest, tau);
        }
        return idleSamples ((idlePasses (c.fb) + 2.0) * sum * 1.5 + 18.0 * longest + 256.0);
    }
};

// RingMod: the feedback (fb <= 0.9, times a carrier of at most 1) goes round a 2-pole low pass at 2 x (a few core samples),
// then the half-bands. Its carrier runs on in silence: advance() puts it where it would be after `host` skipped samples.
template <>
struct IdleTail<RingMod>
{
    static std::int64_t samples (const RingMod::Coeffs& c, double) { return idleSamples (idlePasses (c.fb) * 2.0 + 512.0); }
    static void advance (RingMod::State& st, const RingMod::Coeffs& c, std::int64_t host)
    {
        const double a = std::atan2 (c.sn, c.cs) * 2.0 * (double) host; // two core steps per host sample
        const double ca = std::cos (a), sa = std::sin (a);
        const double s = st.s * ca + st.c * sa, cc = st.c * ca - st.s * sa;
        st.s = s;
        st.c = cc;
    }
};

// ChordComb: each comb's loop (fb <= 0.97, its soft clip of slope <= 1) is one delay of at most the longest comb.
template <>
struct IdleTail<ChordComb>
{
    static std::int64_t samples (const ChordComb::Coeffs& c, double)
    {
        double longest = 0.0;
        for (float d : c.delay)
            longest = std::max (longest, (double) d + 3.0);
        return idleSamples ((idlePasses (c.fb) + 1.0) * longest + 64.0);
    }
};

// SmallReverb: four lines of at most `time` x fs samples through an orthogonal matrix and a damper (gain under 1), fb <= 0.98.
template <>
struct IdleTail<SmallReverb>
{
    static std::int64_t samples (const SmallReverb::Coeffs& c, double)
    {
        const double line = c.fs * (double) c.time + 4.0;
        const double damp = (1.0 - (double) c.gDamp) / std::max ((double) c.gDamp, 1.0e-6); // the damper's delay at DC
        return idleSamples ((idlePasses (c.fb) + 1.0) * (line + damp) * 1.2 + 1024.0);
    }
};

// Scream: u = x + fb k bp, so the filter's damping falls from k to k (1 - fb): its poles decay at k (1 - fb) w / 2 per sample
// (w = 2 atan g). From fb 0.95 up (the loop sings at 1 and past, held by the tanh) it never sleeps once it has sounded.
template <bool Band>
struct IdleTail<Scream<Band>>
{
    static std::int64_t samples (const typename Scream<Band>::Coeffs& c, double)
    {
        if (c.fb >= 0.95f)
            return kIdleNever;
        const double g = (double) c.svf.a2 / std::max ((double) c.svf.a1, 1.0e-12);
        const double keff = std::max ((double) c.svf.k * (1.0 - (double) c.fb), 1.0e-3);
        const double tau = 2.0 / (keff * 2.0 * std::atan (g));
        return idleSamples (18.0 * tau + 512.0);
    }
};

// A voice filter's block entry with its idle path. One per channel (the gate sees one channel's input):
//     IdleBlock<F> idle;  idle.prepare (c, rate);  ...  idle.process (st, c, in, out, n);   // reset() with st.reset()
// A filter without a tail (IdleTail<F>::samples missing) is never gated: process() just loops the kernel.
// The tail follows the coefficients block by block (F-1794: worked out at prepare() alone, RES or MORPH raised after it
// still rested the filter that sang, after the tail of the setting it was prepared with, and it restarted with a click).
// While the silence runs, the longest tail since the last sound holds: RES lowered (or a cutoff raised) during a decay
// would otherwise find the silence already past its shorter tail and cut the ring at once.
template <class F>
struct IdleBlock
{
    void prepare (const typename F::Coeffs& c, double rate)
    {
        tailRate = rate;
        tail = 0;
        if constexpr (requires { IdleTail<F>::samples (c, rate); })
            tail = IdleTail<F>::samples (c, rate);
        reset();
    }
    void reset() noexcept
    {
        gate.reset();
        skipped = 0;
    }
    bool gated() const noexcept { return tail > 0; }
    void process (typename F::State& st, const typename F::Coeffs& c, const float* in, float* out, int n)
    {
        if constexpr (requires { IdleTail<F>::samples (c, tailRate); })
        {
            const std::int64_t now = IdleTail<F>::samples (c, tailRate); // the coefficients this block plays (one formula per block)
            tail = (gate.silentRun() == 0 || now >= IdleGate::kNever) ? now : std::max (tail, now);
        }
        if (tail > 0 && gate.skip (in, nullptr, n, tail))
        {
            std::fill (out, out + n, 0.0f);
            skipped += n;
            return;
        }
        if constexpr (requires { IdleTail<F>::advance (st, c, skipped); })
            if (skipped > 0)
            {
                IdleTail<F>::advance (st, c, skipped);
                skipped = 0;
            }
        for (int i = 0; i < n; ++i)
            out[i] = F::process (st, c, in[i]);
    }

    IdleGate gate;
    std::int64_t tail = 0;    // 0: not gated
    double tailRate = 48000.0; // the rate of prepare(), for the tail of each block's coefficients
    std::int64_t skipped = 0; // samples answered with zeros since the last computed block (a carrier's phase advances over them)
};
} // namespace bidoo::dsp::voicefilters
