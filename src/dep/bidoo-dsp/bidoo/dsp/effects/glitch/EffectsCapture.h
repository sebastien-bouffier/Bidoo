#pragma once

// The capture effects: Reactor, Repeat, Reverser, Slicer, and Gate: class Effect's code for them. Effects.h declares the class and includes this header
// at its end; including this one alone brings Effects.h.

#include "Effects.h"

namespace bidoo::dsp::glitch
{
// ---- Reactor: a transient starts a loop of what follows it (from the history), played Repeats
// times (16: until the next transient); between loops the input passes ----
inline void Effect::reactor (const float* p, const History& h, const Clock& c, const float* inL, const float* inR, float* l, float* r, int n)
{
    const auto fx = Fx::Reactor;
    const float sense = p[0];
    const double len = jmax (64.0, lengthBeats (paramDef (fx, 1), p[1]) * c.samplesPerBeat);
    const int repeats = countValue (paramDef (fx, 2), p[2]);
    const float decay = p[3];
    const float ratio = 1.3f + (1.0f - sense) * 4.0f;           // how much the fast envelope must jump
    const float fastC = 1.0f - std::exp (-1.0f / (0.001f * (float) sr));
    const float slowC = 1.0f - std::exp (-1.0f / (0.08f * (float) sr));
    for (int i = 0; i < n; ++i)
    {
        const int64_t now = c.counter + i;
        const float x = jmax (std::abs (inL[i]), std::abs (inR[i]));
        reactorFast += fastC * (x - reactorFast);
        reactorSlow += slowC * (x - reactorSlow);
        if (reactorHoldoff > 0)
            --reactorHoldoff;
        else if (reactorFast > 0.02f && reactorFast > reactorSlow * ratio)
        {
            // a transient: its slice plays now, then repeats
            reactorLooping = true;
            loopStart = now;
            segStart = now;
            segLen = len;
            repeatIndex = 0;
            repeatGain = 1.0f;
            reactorHoldoff = (int) len;
            tap.jump ((double) now, 1.0, crossfadeFor (len));
        }
        if (reactorLooping && (double) (now - segStart) >= segLen)
        {
            ++repeatIndex;
            segStart = now;
            if (repeats < 16 && repeatIndex >= repeats)
            {
                reactorLooping = false; // done: the input again
                tap.jump ((double) now, 1.0, crossfadeFor (len));
            }
            else
            {
                repeatGain *= 1.0f - 0.5f * decay;
                tap.jump ((double) loopStart, 1.0, crossfadeFor (len));
            }
        }
        tap.read (h, now, l[i], r[i]);
        if (reactorLooping && repeatIndex > 0)
        {
            l[i] *= repeatGain;
            r[i] *= repeatGain;
        }
    }
}


// ---- Repeat (Glitch's Retrigger): slice, shrinking repeats, pitch, decay ----
inline void Effect::repeat (const float* p, const History& h, const Clock& c, float* l, float* r, int n)
{
    const auto fx = Fx::Repeat;
    const float shrink = p[1] * 0.5f; // each repeat up to half as long as the one before
    const double rate = semitonesToRatio (semitoneValue (paramDef (fx, 2), p[2]));
    const float decay = p[3];
    for (int i = 0; i < n; ++i)
    {
        const int64_t now = c.counter + i;
        if ((double) (now - segStart) >= segLen)
        {
            ++repeatIndex;
            segStart = now;
            segLen = jmax (32.0, sliceLen * std::pow (1.0 - (double) shrink, (double) repeatIndex));
            repeatGain *= 1.0f - 0.5f * decay;
            tap.jump ((double) trigCounter, rate, crossfadeFor (segLen));
        }
        tap.read (h, now, l[i], r[i]);
        l[i] *= repeatGain;
        r[i] *= repeatGain;
    }
}

// ---- Reverser: each slice plays the one before it backwards (Reverse), or the slice before the
// block back and forth (Ping-pong) ----
inline void Effect::reverser (const float* p, const History& h, const Clock& c, float* l, float* r, int n)
{
    const auto fx = Fx::Reverser;
    const double len = jmax (32.0, lengthBeats (paramDef (fx, 0), p[0]) * c.samplesPerBeat);
    const bool pingPong = stepValue (paramDef (fx, 1), p[1]) == 1;
    const double rate = semitonesToRatio (semitoneValue (paramDef (fx, 2), p[2]));
    const double source = len * rate; // source samples one segment covers
    for (int i = 0; i < n; ++i)
    {
        const int64_t now = c.counter + i;
        if ((double) (now - segStart) >= segLen)
        {
            ++chunk;
            segStart = now;
            segLen = len;
            if (! pingPong || chunk % 2 == 0)
            {
                // backwards from just before this segment (Reverse) or from the block's start (Ping-pong)
                const double from = pingPong ? (double) trigCounter - 1.0 : (double) now - 1.0;
                tap.jump (from, -rate, crossfadeFor (len));
            }
            else
            {
                tap.jump ((double) trigCounter - source, rate, crossfadeFor (len));
            }
        }
        tap.read (h, now, l[i], r[i]);
    }
}

// ---- Slicer (Glitch's Shuffler, chance mode) ----
inline void Effect::slicer (const float* p, int seed, int slot, const History& h, const Clock& c, float* l, float* r, int n)
{
    const auto fx = Fx::Slicer;
    const double beats = lengthBeats (paramDef (fx, 0), p[0]);
    const double len = beats * c.samplesPerBeat;
    const int range = countValue (paramDef (fx, 1), p[1]);
    float chance[3] = { p[2], p[3], p[4] }; // shuffle, repeat, reverse
    const float total = chance[0] + chance[1] + chance[2];
    if (total > 1.0f)
        for (auto& x : chance)
            x /= total;

    for (int i = 0; i < n; ++i)
    {
        const int64_t now = c.counter + i;
        const auto slice = (int64_t) std::floor (c.posAt (i) / beats + 1.0e-9);
        if (slice != lastSlice)
        {
            lastSlice = slice;
            float u, v;
            draw2 (seed, slot, slice, u, v);
            const int xf = crossfadeFor (len);
            if (u < chance[0])
            {
                const int back = 1 + jmin (range - 1, (int) (v * (float) range));
                tap.jump ((double) now - back * len, 1.0, xf);
                tapLive = false;
            }
            else if (u < chance[0] + chance[1])
            {
                tap.jump ((double) now - len, 1.0, xf);
                tapLive = false;
            }
            else if (u < chance[0] + chance[1] + chance[2])
            {
                tap.jump ((double) now - 1.0, -1.0, xf);
                tapLive = false;
            }
            else if (! tapLive)
            {
                tap.jump ((double) now, 1.0, xf);
                tapLive = true;
            }
        }
        tap.read (h, now, l[i], r[i]);
    }
}

// ---- Gate: a 16-step pattern, smoothed, with a depth ----
inline void Effect::gate (const float* p, const Clock& c, const float* inL, const float* inR, float* l, float* r, int n)
{
    const auto fx = Fx::Gate;
    const double beats = lengthBeats (paramDef (fx, 0), p[0]);
    const char* pattern = gatePatterns()[(size_t) (countValue (paramDef (fx, 1), p[1]) - 1)];
    const float smoothMs = 0.5f + p[2] * p[2] * 30.0f;
    const float coeff = 1.0f - std::exp (-1.0f / (float) (smoothMs * 0.001 * sr));
    const float floorGain = 1.0f - p[3];
    for (int i = 0; i < n; ++i)
    {
        const auto step = (int64_t) std::floor (c.posAt (i) / beats + 1.0e-9);
        const bool on = pattern[(size_t) (((step % 16) + 16) % 16)] == 'x';
        gateEnv += coeff * ((on ? 1.0f : floorGain) - gateEnv);
        l[i] = inL[i] * gateEnv;
        r[i] = inR[i] * gateEnv;
    }
}
} // namespace bidoo::dsp::glitch
