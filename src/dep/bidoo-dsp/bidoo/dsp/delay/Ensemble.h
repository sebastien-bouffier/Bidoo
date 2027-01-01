#pragma once

// Ensemble: a string machine's chorus in the manner of the Roland VP-330's (F-1943), written for the vocoder
// bank's output (VocoderBank::setEnsemble) and usable on any stereo pair.
//
// Each channel reads its own line at three taps. The taps' delays turn round a centre with one slow and one fast
// sine, the three taps a third of a turn apart, the right channel's taps half a turn from the left's: a mono input
// comes out wide, and the three detuned copies give the ensemble's thickness. Scaled by 1 / sqrt 3, three taps keep
// the level where they are uncorrelated, but where their delays' differences are short against the period they add
// in phase or in part: averaged over the LFOs the sum has 1 + 2 J0 (sqrt 3 w a) J0 (sqrt 3 w a') times one tap's power
// (a, a' the slow and fast depths, a' = 0.08 a in both shapes), +4.8 dB at DC, -6.7 dB where the first J0 is lowest
// (233 Hz in I, 174 Hz in II), then +2.6 dB and ripples to about 1 kHz. Three state variable sections on the sum, each
// x + alpha BP (x) + beta LP (x), take that back (F-1999 the lows, F-2030 the low mids): fitted on that curve, their
// corners scaled from the slow depth alone, so they fit I, II and every shape between; the dry level within 0.3 dB to
// 100 Hz, 1.2 dB to 2 kHz, 0.15 above. The sum then goes through a bucket-brigade line's bandwidth: two one-poles tuned
// from the centre delay, as AnalogDelay's Bbd style tunes them, for a 512-stage line (about 14 to 16 kHz). No clock
// noise and no saturation, so the output is zero once the input has been zero for tailSamples().
//
// The taps are read through a 16-tap windowed sinc (SincDelayLine, SSE2, four and two reads at once; F-2000): a
// 4-point Hermite read's error, swept by the moving fraction, put lines 50 dB under a 12 to 20 kHz tone outside the
// vibrato's band. The sinc is the Ensemble's own (F-2029): the shared kernel (0.94 of Nyquist) left the image of
// 20 kHz at 48 kHz, at 28 kHz in its transition band and swung wider than the tone by the taps' Doppler, at -84 dB;
// this one (0.89 of Nyquist, Kaiser beta 7.5, the same 16 taps and CPU) keeps every line under -98 dB for 12 to
// 20 kHz at 44.1 to 96 kHz. It takes 0.6 dB at 16 kHz at 44.1 kHz (the Hermite read: 2 dB) and 3 dB at 20 kHz at
// 48 kHz; at 44.1 kHz a 20 kHz tone sits on the kernel's slope (-7 dB), so the taps' Doppler moves its level by a
// few dB, inside the vibrato's band.
//
// Mode I is the gentle shape (6 ms, 0.62 Hz and 6.1 Hz, about 18 cents at most), II the deeper one (7.5 ms,
// 0.78 Hz and 6.8 Hz, about 29 cents). Amount mixes dry and wet at equal power; at 100 % only the taps sound, as on
// the string machines. Every change glides: I to II in 300 ms (smoothstep, the pitch moving by 13 cents at most),
// switching on or off in 30 ms (smoothstep), the amount at 0 to 100 % in 50 ms; the work runs at a control rate of
// 32 samples with per-sample linear ramps in between, so nothing steps, and each glide goes through a 5 ms one-pole,
// so none turns a corner (a corner in the delay is a jump in pitch, one in a gain a burst of highs).
//
// Off (or at 0 %) and settled, process() returns at once and leaves the audio as it was, bit for bit, at no cost.
// The lines are cleared when the wet part has faded out, so switching on again plays no old audio; the fade in then
// waits 12 ms for them to fill (empty lines would bring the wet part in with a step). reset() and
// clear() make the next process() start like a fresh instance's (its glides taken at once).
//
// On, it rests too (F-1999): once the input has stayed under -120 dBFS for kTailMs (the longest read and the sections'
// decay to -140 dB) and every glide has settled, the lines and filters are cleared and process() leaves the audio as
// it was (as quiet as that), with two compares per sample to spot the input coming back. It plays on from that very
// sample, its LFOs moved on by the time it rested: as if it had played the silence (no click, no phase jump).
//
// Real-time safe: prepare() allocates, process() does not. process() works in place on two distinct buffers.
// C++17 (the VCV copy).

#include "SincDelayLine.h"
#include "../core/Inline.h"
#include "../core/Math.h"
#include <algorithm>
#include <cmath>

namespace bidoo::dsp
{
enum class EnsembleMode
{
    Off,
    I,
    II
};

class Ensemble
{
public:
    static constexpr int kControl = 32;          // samples per control step
    static constexpr double kMaxReadMs = 12.0;   // longest read the shapes make (9.7 ms) with a margin
    static constexpr double kMorphSeconds = 0.3; // I <-> II
    static constexpr double kFadeSeconds = 0.03; // switching on or off
    static constexpr double kAmountSeconds = 0.05; // the amount, 0 to 1
    static constexpr double kSmoothSeconds = 0.005; // the one-pole after each linear glide: no corner in a glide
    // the dry and wet gains' one-pole per sample after their ramps: the ramps meet at corners every control step, and
    // switching on or off (30 ms) put the corners' highs at -86 dB under the output (F-2001)
    static constexpr double kGainSmoothSeconds = 0.0005;
    static constexpr double kTailMs = 60.0;      // quiet input before resting: the 9.7 ms read and the sections' decay
    static constexpr float kQuietLevel = 1e-6f;  // -120 dBFS

    void prepare (double sampleRate)
    {
        rate = sampleRate > 0.0 && std::isfinite (sampleRate) ? sampleRate : 48000.0;
        const int maxDelay = (int) std::ceil (kMaxReadMs * 1e-3 * rate) + 8;
        lineL.prepare (maxDelay + SincTable::kTaps + 4); // the sinc reaches 8 samples past the longest read
        lineR.prepare (maxDelay + SincTable::kTaps + 4);
        kernel = &readKernel();
        morphStep = kControl / (kMorphSeconds * rate);
        fadeStep = kControl / (kFadeSeconds * rate);
        amountStep = kControl / (kAmountSeconds * rate);
        fillSamples = maxDelay;
        smoothA = 1.0 - std::exp (-kControl / (kSmoothSeconds * rate));
        gainA = (float) (1.0 - std::exp (-1.0 / (kGainSmoothSeconds * rate)));
        quietNeed = (int) std::ceil (kTailMs * 1e-3 * rate);
        reset();
    }

    void reset() noexcept { clear(); }

    // Forgets the audio and the glides: the next process() starts like a fresh instance's.
    void clear() noexcept
    {
        lineL.reset();
        lineR.reset();
        clearFilters();
        cosS = cosF = 1.0;
        sinS = sinF = 0.0;
        ctlLeft = 0;
        filling = 0;
        started = false;
        resting = false;
        quiet = 0;
        restN = 0;
    }

    void setMode (EnsembleMode m) noexcept
    {
        mode_ = m;
        if (m != EnsembleMode::Off)
            shapeMode = m; // fading out keeps the shape it had
    }
    void setAmount (double amount) noexcept { amount_ = std::clamp (finiteOrZero (amount), 0.0, 1.0); }
    EnsembleMode mode() const noexcept { return mode_; }
    double amount() const noexcept { return amount_; }

    // True while process() changes the audio (on, or still fading out; not while it rests on a silent input).
    bool active() const noexcept { return on() && ! resting; }

    // Samples the output keeps sounding after the input went silent, while on: until it rests (kTailMs, rounded up
    // to control steps).
    int tailSamples() const noexcept { return on() ? quietNeed + 2 * kControl : 0; }

    BIDOO_DSP_INLINE void process (float* left, float* right, int n) noexcept
    {
        if (! started)
            start();
        if (idle)
        {
            if (target() <= 0.0)
                return;
            idle = false;
            ctlLeft = 0;
            quiet = 0;
            filling = fillSamples; // the lines were cleared: the wet part waits until they hold audio
        }
        int i = 0;
        if (resting)
        {
            // still resting up to the first sample that is not quiet (or the whole block if the settings moved)
            i = target() == restTarget && morphTarget() == restMorph ? firstLoud (left, right, n) : 0;
            restN += i;
            if (i == n)
                return;
            wake();
        }
        while (i < n)
        {
            if (ctlLeft == 0 && ! control())
            {
                if (! resting)
                    return; // faded out: the rest stays as it came
                // resting from here, up to the first sample that is not quiet: a sound back in this block wakes it
                const int q = firstLoud (left + i, right + i, n - i);
                restN += q;
                i += q;
                if (i == n)
                    return;
                wake();
                continue;
            }
            const int m = std::min (n - i, ctlLeft);
            // the quiet input is counted per whole control step, whatever the calls it spans (F-2037): a step
            // split across two calls counted its second part alone, and the rest came a step earlier
            const float peak = run (left + i, right + i, m);
            if (! (peak < kQuietLevel))
                stepLoud = true;
            i += m;
            ctlLeft -= m;
            if (ctlLeft == 0)
                quiet = stepLoud ? 0 : std::min (quiet + kControl, quietNeed);
        }
    }

private:
    struct Shape
    {
        double centreMs, slowHz, slowMs, fastHz, fastMs;
    };
    static constexpr Shape kI { 6.0, 0.62, 1.5, 6.1, 0.12 };
    static constexpr Shape kII { 7.5, 0.78, 2.0, 6.8, 0.16 };
    static constexpr float kTapGain = 0.57735027f; // 1 / sqrt (3): three uncorrelated taps keep the level
    static constexpr float kHalfSqrt3 = 0.8660254f;
    // The sum's sections (u, k, alpha, beta): x + alpha BP (x) + beta LP (x), a state variable filter with damping k at
    // u / (sqrt 3 a) rad/s, a the slow depth; fitted to the inverse of 1 + 2 J0 (x) J0 (0.08 x) for x = sqrt 3 w a from
    // 0.3 to 65 (the largest error 1.1 dB, 0.3 dB under x = 1.7), the last beta making the lows' gain 1 / sqrt 3.
    struct Section
    {
        double u, k, alpha, beta;
    };
    static constexpr int kSections = 3;
    static constexpr Section kSum[kSections] = {
        { 10.086699, 0.897476, -0.315039, 0.150768 },
        { 9.296581, 0.398551, -0.699652, -0.376136 },
        { 4.030470, 0.542588, 1.150962, 0.57735026918962576 / ((1.0 + 0.150768) * (1.0 - 0.376136)) - 1.0 },
    };

    double target() const noexcept { return mode_ == EnsembleMode::Off ? 0.0 : amount_; }
    bool on() const noexcept { return ! started ? target() > 0.0 : ! idle; }

    void clearFilters() noexcept
    {
        toneL1 = toneL2 = toneR1 = toneR2 = 0.0f;
        for (int i = 0; i < kSections; ++i)
            sumL[i][0] = sumL[i][1] = sumR[i][0] = sumR[i][1] = 0.0f;
    }

    // The first sample at or over kQuietLevel (a NaN or an infinity counts), n if none.
    static int firstLoud (const float* left, const float* right, int n) noexcept
    {
        for (int k = 0; k < n; ++k)
            if (! (std::abs (left[k]) < kQuietLevel) || ! (std::abs (right[k]) < kQuietLevel))
                return k;
        return n;
    }

    // Back from a rest: the LFOs where they would be had they turned all along, the control step anew.
    void wake() noexcept
    {
        resting = false;
        quiet = 0;
        ctlLeft = 0;
        filling = 0;
        const auto turn = [this] (double hz, double& c, double& s) {
            const double turns = hz * (double) restN / rate;
            const double a = kTwoPi * (turns - std::floor (turns));
            const double ca = std::cos (a), sa = std::sin (a), c0 = c;
            c = c0 * ca - s * sa;
            s = s * ca + c0 * sa;
        };
        turn (slowHz, cosS, sinS);
        turn (fastHz, cosF, sinF);
        restN = 0;
    }
    double morphTarget() const noexcept { return shapeMode == EnsembleMode::II ? 1.0 : 0.0; }

    static double towards (double x, double to, double step) noexcept
    {
        return x < to ? std::min (to, x + step) : std::max (to, x - step);
    }
    static double smooth (double x) noexcept { return x * x * (3.0 - 2.0 * x); }
    double follow (double y, double x) const noexcept
    {
        y += smoothA * (x - y);
        return std::abs (x - y) < 1e-7 ? x : y;
    }

    // The glides at their targets, the ramps' ends at their values: a fresh instance.
    void start() noexcept
    {
        started = true;
        presence = mode_ != EnsembleMode::Off ? 1.0 : 0.0;
        amountS = amount_;
        morph = morphTarget();
        presenceY = presence;
        amountY = amountS;
        morphY = morph;
        endValues();
        dry = dryS = dryEnd;
        wet = wetS = wetEnd;
        centre = centreEnd;
        depthS = depthSEnd;
        depthF = depthFEnd;
        idle = wNow <= 0.0;
    }

    // The values at the end of the coming control step, from the glides' state.
    void endValues() noexcept
    {
        const double k = smooth (morphY);
        const double centreMs = kI.centreMs + k * (kII.centreMs - kI.centreMs);
        const double samplesPerMs = 1e-3 * rate;
        centreEnd = (float) (centreMs * samplesPerMs);
        depthSEnd = (float) ((kI.slowMs + k * (kII.slowMs - kI.slowMs)) * samplesPerMs);
        depthFEnd = (float) ((kI.fastMs + k * (kII.fastMs - kI.fastMs)) * samplesPerMs);
        slowHz = kI.slowHz + k * (kII.slowHz - kI.slowHz);
        fastHz = kI.fastHz + k * (kII.fastHz - kI.fastHz);
        wNow = amountY * smooth (presenceY);
        dryEnd = (float) std::cos (wNow * kHalfPi);
        wetEnd = (float) std::sin (wNow * kHalfPi) * kTapGain;
        // the bandwidth of a 512-stage line at the centre delay (AnalogDelay's Bbd tuning)
        const double hz = std::clamp (512.0 / (2.0 * centreMs * 1e-3) / 2.5, 1500.0, std::min (16000.0, 0.45 * rate));
        toneA = (float) (1.0 - std::exp (-kTwoPi * hz / rate));
        if (depthSEnd != sumDepth)
        {
            // the sum's sections (TPT state variables) at u / (sqrt 3 a) rad/s, a the slow depth in samples
            sumDepth = depthSEnd;
            const double a = 1.7320508075688772 * std::max ((double) depthSEnd, 1.0);
            for (int i = 0; i < kSections; ++i)
            {
                const double g = std::tan (std::min (0.45 * kPi, 0.5 * kSum[i].u / a));
                const double a1 = 1.0 / (1.0 + g * (g + kSum[i].k));
                sumA1[i] = (float) a1;
                sumA2[i] = (float) (g * a1);
                sumA3[i] = (float) (g * g * a1);
                sumAlpha[i] = (float) kSum[i].alpha;
                sumBeta[i] = (float) kSum[i].beta;
            }
        }
    }

    // One control step: the glides move, the ramps aim at their new ends. False when the wet part has faded out.
    bool control() noexcept
    {
        dry = dryEnd; // the last step's ends exactly, not the float sums of their increments
        wet = wetEnd;
        if (std::abs (dryS - dry) < 1e-7f) // the smoothed gains land: no subnormal tail
            dryS = dry;
        if (std::abs (wetS - wet) < 1e-7f)
            wetS = wet;
        centre = centreEnd;
        depthS = depthSEnd;
        depthF = depthFEnd;
        if (wNow < 1e-6 && target() <= 0.0) // the wet part at -120 dB: the rest is dry
        {
            idle = true;
            lineL.reset();
            lineR.reset();
            clearFilters();
            return false;
        }
        if (quiet >= quietNeed && filling <= 0 && settled()) // the input silent, the tail out: rest
        {
            resting = true;
            restTarget = target();
            restMorph = morphTarget();
            restN = 0;
            lineL.reset();
            lineR.reset();
            clearFilters();
            return false;
        }
        if (filling > 0)
            filling -= kControl; // presence and amount stay where the wet part is silent
        else
        {
            presence = towards (presence, mode_ != EnsembleMode::Off ? 1.0 : 0.0, fadeStep);
            amountS = towards (amountS, amount_, amountStep);
        }
        morph = towards (morph, morphTarget(), morphStep);
        presenceY = follow (presenceY, presence);
        amountY = follow (amountY, amountS);
        morphY = follow (morphY, morph);
        endValues();
        const float inv = 1.0f / (float) kControl;
        dryInc = (dryEnd - dry) * inv;
        wetInc = (wetEnd - wet) * inv;
        centreInc = (centreEnd - centre) * inv;
        depthSInc = (depthSEnd - depthS) * inv;
        depthFInc = (depthFEnd - depthF) * inv;
        rotCS = std::cos (kTwoPi * slowHz / rate);
        rotSS = std::sin (kTwoPi * slowHz / rate);
        rotCF = std::cos (kTwoPi * fastHz / rate);
        rotSF = std::sin (kTwoPi * fastHz / rate);
        const double gs = 1.0 / std::sqrt (cosS * cosS + sinS * sinS), gf = 1.0 / std::sqrt (cosF * cosF + sinF * sinF);
        cosS *= gs;
        sinS *= gs;
        cosF *= gf;
        sinF *= gf;
        ctlLeft = kControl;
        stepLoud = false;
        return true;
    }

    // Every glide at its target: the output's shape no longer moves.
    bool settled() const noexcept
    {
        return presence == (mode_ != EnsembleMode::Off ? 1.0 : 0.0) && amountS == amount_ && morph == morphTarget()
               && presenceY == presence && amountY == amountS && morphY == morph;
    }

    // One step of the sum's sections: x + alpha BP (x) + beta LP (x) each, state variables of the TPT form.
    BIDOO_DSP_INLINE float level (float s, float (*ic)[2]) const noexcept
    {
        for (int i = 0; i < kSections; ++i)
        {
            const float v3 = s - ic[i][1];
            const float v1 = sumA1[i] * ic[i][0] + sumA2[i] * v3;
            const float v2 = ic[i][1] + sumA2[i] * ic[i][0] + sumA3[i] * v3;
            ic[i][0] = 2.0f * v1 - ic[i][0];
            ic[i][1] = 2.0f * v2 - ic[i][1];
            s += sumAlpha[i] * v1 + sumBeta[i] * v2;
        }
        return s;
    }

    // Returns the block's input peak.
    BIDOO_DSP_INLINE float run (float* left, float* right, int m) noexcept
    {
        const SincTable& kt = *kernel; // (a local: the compiler keeps it in a register across the writes)
        float peak = 0.0f;
        for (int k = 0; k < m; ++k)
        {
            const float xl = finiteOrZero (left[k]), xr = finiteOrZero (right[k]);
            peak = std::max (peak, std::max (std::abs (xl), std::abs (xr)));
            lineL.write (xl);
            lineR.write (xr);
            const double s = sinS * rotCS + cosS * rotSS, f = sinF * rotCF + cosF * rotSF;
            cosS = cosS * rotCS - sinS * rotSS;
            sinS = s;
            cosF = cosF * rotCF - sinF * rotSF;
            sinF = f;
            // the three taps a third of a turn apart: sin (a + 120 k degrees) from sin a and cos a
            const float ss = (float) sinS, cs = (float) cosS, sf = (float) sinF, cf = (float) cosF;
            const float s1 = -0.5f * ss + kHalfSqrt3 * cs, s2 = -0.5f * ss - kHalfSqrt3 * cs;
            const float f1 = -0.5f * sf + kHalfSqrt3 * cf, f2 = -0.5f * sf - kHalfSqrt3 * cf;
            const float m0 = depthS * ss + depthF * sf, m1 = depthS * s1 + depthF * f1, m2 = depthS * s2 + depthF * f2;
            // a delay of d reads the sample written d ago (1 = the one just written): the taps' delays plus one
            SincDelayLine::Spot spot[6];
            lineL.locate (centre + 1.0f + m0, spot[0], kt);
            lineL.locate (centre + 1.0f + m1, spot[1], kt);
            lineL.locate (centre + 1.0f + m2, spot[2], kt);
            lineR.locate (centre + 1.0f - m0, spot[3], kt);
            lineR.locate (centre + 1.0f - m1, spot[4], kt);
            lineR.locate (centre + 1.0f - m2, spot[5], kt);
            const SincDelayLine::Spot* const four[4] = { &spot[0], &spot[1], &spot[2], &spot[3] };
            float t[6];
            SincDelayLine::interpolate4 (four, t);
            SincDelayLine::interpolate2 (spot[4], spot[5], t + 4);
            const float wl = t[0] + t[1] + t[2], wr = t[3] + t[4] + t[5];
            const float sl = level (wl, sumL), sr = level (wr, sumR);
            toneL1 += toneA * (sl - toneL1);
            toneL2 += toneA * (toneL1 - toneL2);
            toneR1 += toneA * (sr - toneR1);
            toneR2 += toneA * (toneR1 - toneR2);
            dryS += gainA * (dry - dryS);
            wetS += gainA * (wet - wetS);
            left[k] = dryS * xl + wetS * toneL2;
            right[k] = dryS * xr + wetS * toneR2;
            dry += dryInc;
            wet += wetInc;
            centre += centreInc;
            depthS += depthSInc;
            depthF += depthFInc;
        }
        return peak;
    }

    // The taps' kernel: 16 taps as the shared one (same CPU), its sinc at 0.89 of Nyquist instead of 0.94 and a Kaiser
    // beta of 7.5 instead of 7, so its transition band ends lower and a tone near Nyquist leaves its image further down
    // (F-2029: 20 kHz at 48 kHz, -84 dB -> -101 dB); built at the first prepare, off the audio thread.
    static const SincTable& readKernel()
    {
        static const SincTable kernel (kReadCutoff, kReadBeta);
        return kernel;
    }
    static constexpr double kReadCutoff = 0.89, kReadBeta = 7.5;
    const SincTable* kernel = &sincTable; // readKernel() once prepared

    SincDelayLine lineL, lineR; // 16-tap sinc reads: a Hermite read of a moving tap puts lines round high tones (F-2000)
    double rate = 48000.0, morphStep = 0.0, fadeStep = 0.0, amountStep = 0.0, smoothA = 1.0;
    EnsembleMode mode_ = EnsembleMode::Off, shapeMode = EnsembleMode::I;
    double amount_ = 1.0;
    bool started = false, idle = true, resting = false;
    int ctlLeft = 0, filling = 0, fillSamples = 0, quiet = 0, quietNeed = 0;
    bool stepLoud = false; // a sample of this control step was not quiet (F-2037)
    long long restN = 0;                       // samples left untouched while resting
    double restTarget = 0.0, restMorph = 0.0;  // the targets it rested with: a change wakes it
    // glides
    double presence = 0.0, amountS = 0.0, morph = 0.0, wNow = 0.0, slowHz = 0.0, fastHz = 0.0;
    double presenceY = 0.0, amountY = 0.0, morphY = 0.0; // the glides through their one-poles
    // LFO phasors and their rotations per sample
    double cosS = 1.0, sinS = 0.0, cosF = 1.0, sinF = 0.0, rotCS = 1.0, rotSS = 0.0, rotCF = 1.0, rotSF = 0.0;
    // per-sample ramps over the control step
    float dry = 1.0f, wet = 0.0f, centre = 0.0f, depthS = 0.0f, depthF = 0.0f;
    float dryS = 1.0f, wetS = 0.0f, gainA = 1.0f; // the dry and wet gains through their one-pole, its coefficient
    float dryInc = 0.0f, wetInc = 0.0f, centreInc = 0.0f, depthSInc = 0.0f, depthFInc = 0.0f;
    float dryEnd = 1.0f, wetEnd = 0.0f, centreEnd = 0.0f, depthSEnd = 0.0f, depthFEnd = 0.0f;
    float toneA = 1.0f, toneL1 = 0.0f, toneL2 = 0.0f, toneR1 = 0.0f, toneR2 = 0.0f;
    // the sum's sections: their coefficients (for the slow depth they were made for) and states
    float sumA1[kSections] {}, sumA2[kSections] {}, sumA3[kSections] {}, sumAlpha[kSections] {}, sumBeta[kSections] {};
    float sumDepth = -1.0f;
    float sumL[kSections][2] {}, sumR[kSections][2] {};
};
} // namespace bidoo::dsp
