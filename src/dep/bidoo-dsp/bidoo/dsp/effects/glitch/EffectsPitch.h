#pragma once

// Pitch and Grain: class Effect's code for them. Effects.h declares the class and includes this header
// at its end; including this one alone brings Effects.h.

#include "Effects.h"

namespace bidoo::dsp::glitch
{
// ---- Pitch: GranularPitchShifter, both channels on the grains of their mid ----
inline float Effect::pitchSemitones (const float* p)
{
    return (float) semitoneValue (paramDef (Fx::Pitch, 0), p[0]) + 0.01f * std::round (rangeValue (paramDef (Fx::Pitch, 1), p[1]));
}

inline void Effect::pitch (const float* p, const float* inL, const float* inR, float* l, float* r, int n)
{
    useTail (kPitchTail);
    pitchGuide.setSemitones (pitchSemitones (p));
    for (int i = 0; i < n; ++i)
    {
        const float a = inL[i], b = inR[i];
        pitchGuide.track (0.5f * (a + b));
        l[i] = pitchL.follow (pitchGuide, a);
        r[i] = pitchR.follow (pitchGuide, b);
    }
}

// ---- Grain: two overlapping grains, read from the history ----
inline void Effect::grain (const float* p, int seed, int slot, const History& h, const Clock& c, float* l, float* r, int n)
{
    const auto fx = Fx::Grain;
    const int size = jmax (32, (int) (rangeValue (paramDef (fx, 0), p[0]) * 0.001f * (float) sr));
    const double pitch = semitonesToRatio (semitoneValue (paramDef (fx, 1), p[1]));
    const int mode = stepValue (paramDef (fx, 3), p[3]);
    for (int i = 0; i < n; ++i)
    {
        const int64_t now = c.counter + i;
        l[i] = r[i] = 0.0f;
        for (int v = 0; v < 2; ++v)
        {
            // the second grain starts half a grain after the first
            if (grainWait[v] < 0)
                grainWait[v] = size / 2;
            if (grainWait[v] > 0)
            {
                --grainWait[v];
                continue;
            }
            if (grainLeft[v] <= 0)
            {
                // a new grain: where it reads, how fast, with its own (seeded) jitter and spray
                float u, w;
                draw2 (seed, 32 + slot, (int64_t) grainIndex++, u, w);
                const double back = (double) p[2] * u * sr * 0.25;
                const double rate = pitch * std::pow (2.0, (double) (w * 2.0f - 1.0f) * p[4]);
                const double anchor = mode == 0 ? (double) trigCounter - size * rate * 2.0 : (double) now - size * rate * 2.0;
                grainPos[v] = anchor - back + (mode == 2 ? size * rate : 0.0);
                grainRate[v] = mode == 2 ? -rate : rate;
                grainLen[v] = grainLeft[v] = size;
            }
            const float ph = 1.0f - (float) grainLeft[v] / (float) grainLen[v];
            const float win = std::sin (ph * Pi<float>::pi);
            float a, b;
            readHistory (h, grainPos[v], grainRate[v], grainRate[v], now, a, b);
            l[i] += a * win * win;
            r[i] += b * win * win;
            grainPos[v] += grainRate[v];
            --grainLeft[v];
        }
    }
}
} // namespace bidoo::dsp::glitch
