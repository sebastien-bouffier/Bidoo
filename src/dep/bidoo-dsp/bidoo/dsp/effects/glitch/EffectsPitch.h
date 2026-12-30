#pragma once

// Pitch, Grain and Crystal: class Effect's code for them. Effects.h declares the class and includes this header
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

// Crystal: two grains read the slot's delay line Delay behind, Splice long, reversed (by the Reverse
// share of grains) or forward, at the Pitch's speed; what they read goes back into the line with the
// Feedback, so each pass is transposed again (a shimmer climbing or falling by the interval).
// Ages in the line (0 = the newest sample): a reversed grain starts at `back` and moves away by 1 + r a
// sample (it reads backwards at r); a forward one starts size * (r - 1) further when r > 1 and comes
// back by r - 1 (it reads forward at r), so neither reads ahead of what is written. Above unison the
// written signal is band-limited for the read speed (UpShiftLowPass), so the passes do not alias; the
// loop's high pass keeps the falling ones from piling up below 30 Hz. The output is the input and the
// grains: the slot's mix is the send.
inline void Effect::crystal (const float* p, int seed, int slot, const Clock& c, const float* inL, const float* inR,
                             float* l, float* r, int n)
{
    const auto fx = Fx::Crystal;
    useTail (kDelayTail);
    crystalLp[0].sanitize();
    crystalLp[1].sanitize();
    const double ratio = semitonesToRatio (semitoneValue (paramDef (fx, 0), p[0]));
    const float speed = (float) ratio;
    const int size = jmax (32, (int) (rangeValue (paramDef (fx, 1), p[1]) * 0.001f * (float) sr));
    const double maxAge = (double) jmin (delayMax, delayLine[0].maxDelay()) - 8.0;
    const double span = (double) size * (1.0 + ratio);
    const double back = jlimit (0.0, jmax (0.0, maxAge - span), lengthBeats (paramDef (fx, 2), p[2]) * c.samplesPerBeat);
    const double step = 1.0 / (double) size;
    const float feedback = p[3] * 0.9f;
    const float reverse = p[4];
    const float up = ratio > 1.0 ? bidoo::dsp::UpShiftLowPass::blend (speed) : 0.0f;
    const float hp = 1.0f - std::exp (-Pi<float>::twoPi * 30.0f / (float) sr);
    const auto start = [&] (int v)
    {
        float u, w;
        draw2 (seed, 32 + slot, (int64_t) grainIndex++, u, w);
        const bool backwards = u < reverse;
        grainRate[v] = backwards ? 1.0 + ratio : 1.0 - ratio;
        grainPos[v] = back + (backwards ? 0.0 : (double) size * jmax (0.0, ratio - 1.0));
        crystalOn[v] = true;
    };
    for (int i = 0; i < n; ++i)
    {
        if (crystalPhase >= 1.0)
        {
            crystalPhase -= 1.0;
            crystalHalf = false;
            start (0);
        }
        else if (! crystalHalf && crystalPhase >= 0.5)
        {
            crystalHalf = true;
            start (1);
        }
        const float s = std::sin ((float) crystalPhase * Pi<float>::pi);
        const float win[2] = { s * s, 1.0f - s * s };
        float yl = 0.0f, yr = 0.0f;
        for (int v = 0; v < 2; ++v)
        {
            if (! crystalOn[v])
                continue;
            // a Splice or Delay move during a grain: its read stays inside the line
            const FixedRead at (jlimit (0.0, maxAge, grainPos[v]));
            yl += at.read (delayLine[0], delayFresh) * win[v];
            yr += at.read (delayLine[1], delayFresh) * win[v];
            grainPos[v] += grainRate[v];
        }
        crystalPhase += step;
        float wl = yl * feedback, wr = yr * feedback;
        crystalHp[0] += hp * (wl - crystalHp[0]);
        crystalHp[1] += hp * (wr - crystalHp[1]);
        wl = inL[i] + (wl - crystalHp[0]);
        wr = inR[i] + (wr - crystalHp[1]);
        if (up > 0.0f)
        {
            wl += up * (crystalLp[0].processAt (wl, speed) - wl);
            wr += up * (crystalLp[1].processAt (wr, speed) - wr);
        }
        delayLine[0].push (wl);
        delayLine[1].push (wr);
        delayPushed();
        l[i] = inL[i] + yl;
        r[i] = inR[i] + yr;
    }
    if (up <= 0.0f)
    {
        crystalLp[0].reset();
        crystalLp[1].reset();
    }
}
} // namespace bidoo::dsp::glitch
