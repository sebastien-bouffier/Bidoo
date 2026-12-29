#pragma once

// Reverb and the spectral kit (Freeze, Smear, Scatter, Spread, Twist, Cascade, Corrupt): class Effect's code for them. Effects.h declares the class and includes this header
// at its end; including this one alone brings Effects.h.

#include "Effects.h"

namespace bidoo::dsp::glitch
{
// ---- Reverb (bidoo-dsp's FdnEcoReverb, the economy Grotte-style network), with the dry kept and a freeze ----
// (It replaced Reverb, a Freeverb: Size keeps the same reverb times through
// rt60FromCombRoom, Damp the same share of dark; the wet is at the classic level. The dry stays at the
// input's level, as Delay's does: the classic doubled dry made a slot 6 dB louder at full mix.)
// LoFi: the reverb's wet only (the dry stays clean) goes through a one-pole low pass at 5 kHz, is held
// at a quarter of the 44.1 kHz rate (about 11 kHz, kept in time at any rate) and quantised on a
// square-root (companded) scale to 6 bits: the tail grows gritty as it fades and cuts out near -72 dB
// as a sampler's does. No random numbers: the render is repeatable.
inline void Effect::reverbLofi (float* wl, float* wr, int m)
{
    const float a = 1.0f - std::exp (-6.2831853f * 5000.0f / (float) sr);
    const float step = jmin (1.0f, 11025.0f / (float) sr);
    constexpr float levels = 32.0f; // 6 bits, signed
    auto crushOne = [&] (float x)
    {
        const float c = std::copysign (std::sqrt (std::abs (x)), x);
        const float q = std::round (c * levels) / levels;
        return q * std::abs (q);
    };
    for (int k = 0; k < m; ++k)
    {
        reverbLoLp[0] += a * (wl[k] - reverbLoLp[0]);
        reverbLoLp[1] += a * (wr[k] - reverbLoLp[1]);
        reverbLoPhase += step;
        if (reverbLoPhase >= 1.0f)
        {
            reverbLoPhase -= 1.0f;
            reverbLoHold[0] = crushOne (reverbLoLp[0]);
            reverbLoHold[1] = crushOne (reverbLoLp[1]);
        }
        wl[k] = reverbLoHold[0];
        wr[k] = reverbLoHold[1];
    }
}

inline void Effect::reverbFx (const float* p, const float* inL, const float* inR, float* l, float* r, int n)
{
    const auto fx = Fx::Reverb;
    const float room = 0.3f + 0.69f * p[0];
    bidoo::dsp::reverb::FdnReverbParams rp;
    rp.rt60 = bidoo::dsp::reverb::rt60FromCombRoom (room);
    rp.brightness = 1.0 - 0.7 * p[1];
    rp.size = 0.3 + 0.4 * room;
    rp.width = p[2];
    rp.freeze = stepValue (paramDef (fx, 3), p[3]) == 1;
    const bool lofi = stepValue (paramDef (fx, 4), p[4]) == 1;
    useTail (kReverbTail);
    for (int i = 0; i < n; i += 256)
    {
        const int m = std::min (256, n - i);
        float wl[256], wr[256];
        reverb.process (inL + i, inR + i, wl, wr, m, rp);
        if (lofi)
            reverbLofi (wl, wr, m);
        for (int k = 0; k < m; ++k)
        {
            l[i + k] = inL[i + k] + wl[k] * 0.9f;
            r[i + k] = inR[i + k] + wr[k] * 0.9f;
        }
    }
}

// ---- Freeze, Smear, Scatter, Spread, Twist, Cascade, Corrupt: the knobs in the units SpectralFx takes ----
inline void Effect::spectralKitFx (Fx fx, const float* p, int seed, int slot, const Clock& c, const float* inL, const float* inR, float* l, float* r, int n)
{
    const auto samples = [&] (int i) { return (float) (lengthBeats (paramDef (fx, i), p[i]) * c.samplesPerBeat); };
    const auto value = [&] (int i) { return rangeValue (paramDef (fx, i), p[i]); };
    SpectralFx::Params s;
    auto kind = SpectralFx::Kind::Freeze;
    switch (fx)
    {
        case Fx::Freeze:  s = { samples (0), p[1], p[2], 0.0f }; break;
        case Fx::Smear:   kind = SpectralFx::Kind::Smear; s = { value (0), p[1], p[2], 0.0f }; break;
        case Fx::Scatter: kind = SpectralFx::Kind::Scatter; s = { samples (0), samples (1), p[2], p[3] }; break;
        case Fx::Spread:
            kind = SpectralFx::Kind::Spread;
            s = { p[0], (float) countValue (paramDef (fx, 1), p[1]), value (2), p[3] };
            break;
        case Fx::Twist:   kind = SpectralFx::Kind::Twist; s = { value (0), value (1), 0.0f, 0.0f }; break;
        case Fx::Cascade:
            kind = SpectralFx::Kind::Cascade;
            s = { samples (0), std::pow (2.0f, (float) semitoneValue (paramDef (fx, 1), p[1]) / 12.0f), p[2], p[3] };
            break;
        default:          kind = SpectralFx::Kind::Corrupt; s = { p[0], p[1], p[2], samples (3) }; break;
    }
    spectralKit.process (kind, s, (int) ((uint32_t) seed * 31u + (uint32_t) slot), inL, inR, l, r, n);
}
} // namespace bidoo::dsp::glitch
