#pragma once

// Crush, Drive and Ring: class Effect's code for them. Effects.h declares the class and includes this header
// at its end; including this one alone brings Effects.h.

#include "Effects.h"

namespace bidoo::dsp::glitch
{
// ---- Crush: bits and sample rate ----
inline void Effect::crush (const float* p, const float* inL, const float* inR, float* l, float* r, int n)
{
    const auto fx = Fx::Crush;
    const float levels = std::pow (2.0f, (float) countValue (paramDef (fx, 0), p[0]) - 1.0f);
    const float step = jmin (1.0f, rangeValue (paramDef (fx, 1), p[1]) / (float) sr);
    const bool unsignedMode = stepValue (paramDef (fx, 2), p[2]) == 1;
    auto quantise = [&] (float x) { return (unsignedMode ? std::floor (x * levels) : std::round (x * levels)) / levels; };
    for (int i = 0; i < n; ++i)
    {
        crushPhase += step;
        if (crushPhase >= 1.0f)
        {
            crushPhase -= 1.0f;
            holdL = quantise (inL[i]);
            holdR = quantise (inR[i]);
        }
        l[i] = holdL;
        r[i] = holdR;
    }
}

// ---- Drive: Razor (hard clip), Shape (tanh), Fold, Shift (asymmetric), then a tone ----
// Each curve runs through first-order ADAA (bidoo-dsp's shaping/Adaa.h: what would fold back
// above Nyquist is taken down, for half a sample of delay); Fold, whose partials reach far
// higher, also runs at twice the rate. tanh's antiderivative (log cosh) is read from bidoo-dsp's
// table (shaping/AdaaTanhTable.h, 128 segments per unit on [0, 10]: no exp or log per sample).
inline void Effect::clearDegrade()
{
    for (int ch = 0; ch < 2; ++ch)
    {
        degradeBlep[ch].reset();
        degradePrev[ch] = degradeHeld[ch] = 0.0f;
    }
    degradePhase = 1.0;
}

// The Degrade curve: a soft clip, then a sample-rate hold (40 kHz down to 2 kHz) and fewer
// bits (16 down to 6). The hold's and the quantiser's steps are band-limited (KaiserBlep), so
// what folds is only what sampling below the input's band folds, the effect's sound.
inline void Effect::degrade (float amount, float gain, float tone, float dcCoeff, const float* inL, const float* inR,
                             float* l, float* r, int n)
{
    using namespace bidoo::dsp;
    const double a = (double) jlimit (0.0f, 1.0f, amount);
    const double inc = std::min (1.0, 40000.0 * std::pow (0.05, a) / sr);
    const float levels = std::exp2 (15.0f - 10.0f * (float) a), step = 1.0f / levels;
    float* outs[2] = { l, r };
    const float* ins[2] = { inL, inR };
    float* tones[2] = { &toneL, &toneR };
    const AdaaTanhTable<128> shape;
    double phase = degradePhase;
    for (int ch = 0; ch < 2; ++ch)
    {
        auto& state = driveAdaa[ch];
        auto& blep = degradeBlep[ch];
        phase = degradePhase;
        for (int i = 0; i < n; ++i)
        {
            const float x = (float) adaa<1> (state, (double) (ins[ch][i] * gain), shape);
            blep.advance();
            phase += inc;
            if (phase >= 1.0)
            {
                phase -= 1.0;
                const float d = (float) jlimit (0.0, 1.0, phase / inc); // samples since the instant
                const float v = x + (degradePrev[ch] - x) * d;
                const float q = std::round (v * levels) * step;
                blep.step (q - degradeHeld[ch], std::min (d, 0.999999f));
                degradeHeld[ch] = q;
            }
            degradePrev[ch] = x;
            blep.push (degradeHeld[ch]);
            const float y = blep.pull() * 0.8f;
            const float dc = y - dcIn[ch] + dcCoeff * dcOut[ch];
            dcIn[ch] = y;
            dcOut[ch] = dc;
            *tones[ch] += tone * (dc - *tones[ch]);
            outs[ch][i] = *tones[ch];
        }
    }
    degradePhase = phase;
}

inline void Effect::drive (const float* p, const float* inL, const float* inR, float* l, float* r, int n)
{
    using namespace bidoo::dsp;
    const auto fx = Fx::Drive;
    const int curve = stepValue (paramDef (fx, 0), p[0]);
    const float gain = decibelsToGain (rangeValue (paramDef (fx, 1), p[1]));
    const float tone = 1.0f - std::exp (-Pi<float>::twoPi * rangeValue (paramDef (fx, 2), p[2]) / (float) sr);
    const float dcCoeff = 1.0f - 2.0f * Pi<float>::pi * 10.0f / (float) sr;
    if (curve != driveCurve)
    {
        // another curve (or another rate for Fold): the antiderivative kept for the last input is the old curve's
        for (auto& s : driveAdaa)
            s.primed = 0.0;
        if (isFoldCurve (curve) != isFoldCurve (driveCurve))
            for (auto& o : driveOs)
                o.reset();
        if (curve == kDriveDegrade)
            clearDegrade();
        driveCurve = curve;
    }
    float* outs[2] = { l, r };
    const float* ins[2] = { inL, inR };
    float* tones[2] = { &toneL, &toneR };
    auto run = [&] (const auto& shape, int factor)
    {
        for (int ch = 0; ch < 2; ++ch)
        {
            auto& state = driveAdaa[ch];
            for (int i = 0; i < n; ++i)
            {
                const float x = ins[ch][i] * gain;
                const float y = (factor == 1 ? (float) adaa<1> (state, (double) x, shape)
                                             : driveOs[ch].process (x, factor, [&] (float v) { return (float) adaa<1> (state, (double) v, shape); }))
                                * 0.8f;
                // the DC the asymmetric curve leaves goes
                const float dc = y - dcIn[ch] + dcCoeff * dcOut[ch];
                dcIn[ch] = y;
                dcOut[ch] = dc;
                *tones[ch] += tone * (dc - *tones[ch]);
                outs[ch][i] = *tones[ch];
            }
        }
    };
    switch (curve)
    {
        case 0:  run (AdaaHardClip {}, 1); break;
        case 4:  run (AdaaRationalSigmoidTable {}, 1); break; // x / (1 + |x|)
        case 5:  // two tanh of different heights: a tube's lopsided knee
        {
            using Half = AdaaScaled<AdaaTanhTable<128>>;
            run (AdaaAsymmetric<Half, Half> (Half (0.7, 1.0 / 0.7), Half (1.3, 1.0 / 1.3)), 1);
            break;
        }
        case 6:  run (AdaaTriFold {}, kDriveFoldFactor); break;
        case kDriveDegrade: degrade (p[3], gain, tone, dcCoeff, inL, inR, l, r, n); break;
        case 2:  run (AdaaScaled<AdaaSine> (1.0, Pi<double>::halfPi), kDriveFoldFactor); break;
        case 3:  run (AdaaBiased<AdaaTanhTable<128>> (0.5), 1); break; // tanh (x + 0.5) - tanh (0.5)
        default: run (AdaaTanhTable<128> {}, 1); break;
    }
}

// ---- Ring: the input times an oscillator ----
inline void Effect::ring (const float* p, const float* inL, const float* inR, float* l, float* r, int n)
{
    const auto fx = Fx::Ring;
    const double f = rangeValue (paramDef (fx, 0), p[0]);
    const int wave = stepValue (paramDef (fx, 1), p[1]);
    const double inc[2] = { f / sr, f * (1.0 + 0.1 * p[2]) / sr };
    // the triangle's corners and the square's and saw's edges band-limited (bidoo-dsp's 24-tap
    // Kaiser BLEP / BLAMP, looking ahead: no delay); the carrier reaches 5 kHz
    const auto& tables = bidoo::dsp::KaiserBlepTables::get();
    auto osc = [wave, &tables] (double ph, double dt) {
        const float x = (float) ph;
        const double d0 = ph < 0.5 ? ph : ph - 1.0, dHalf = ph - 0.5; // from the wrap and from the middle
        switch (wave)
        {
            case 1:  return 1.0f - 4.0f * std::abs (x - 0.5f)
                            + (float) (8.0 * dt * (bidoo::dsp::kaiserBlamp (tables, d0, dt) - bidoo::dsp::kaiserBlamp (tables, dHalf, dt)));
            case 2:  return (ph < 0.5 ? 1.0f : -1.0f)
                            + (float) (2.0 * (bidoo::dsp::kaiserBlep (tables, d0, dt) - bidoo::dsp::kaiserBlep (tables, dHalf, dt)));
            case 3:  return 2.0f * x - 1.0f - (float) (2.0 * bidoo::dsp::kaiserBlep (tables, d0, dt));
            default: return std::sin (x * Pi<float>::twoPi);
        }
    };
    for (int i = 0; i < n; ++i)
    {
        l[i] = inL[i] * osc (ringPhase[0], inc[0]);
        r[i] = inR[i] * osc (ringPhase[1], inc[1]);
        for (int ch = 0; ch < 2; ++ch)
        {
            ringPhase[ch] += inc[ch];
            ringPhase[ch] -= std::floor (ringPhase[ch]);
        }
    }
}
} // namespace bidoo::dsp::glitch
