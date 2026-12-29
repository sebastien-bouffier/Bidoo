#pragma once

// Tape & Vinyl, Stretch, Varispeed: the read head that changes speed: class Effect's code for them. Effects.h declares the class and includes this header
// at its end; including this one alone brings Effects.h.

#include "Effects.h"

namespace bidoo::dsp::glitch
{
// ---- Tape & Vinyl: the read head slows down, speeds up or scratches ----
inline void Effect::tape (const float* p, const History& h, const Clock& c, float* l, float* r, int n)
{
    const auto fx = Fx::Tape;
    const int mode = stepValue (paramDef (fx, 0), p[0]);
    const double time = jmax (64.0, lengthBeats (paramDef (fx, 1), p[1]) * c.samplesPerBeat);
    const double scratch = jmax (64.0, lengthBeats (paramDef (fx, 3), p[3]) * c.samplesPerBeat);
    const float depth = p[4];
    for (int i = 0; i < n; ++i)
    {
        const int64_t now = c.counter + i;
        const double t = (double) (now - trigCounter);
        float rate = 1.0f;
        switch (mode)
        {
            case 0: rate = 1.0f - curved ((float) (t / time), p[2]); break;                     // stop
            case 1: rate = curved ((float) (t / time), p[2]); break;                            // start
            case 2: rate = t < time ? 1.0f - curved ((float) (t / time), p[2])                  // stop, then start
                                    : curved ((float) ((t - time) / time), p[2]); break;
            default: rate = (1.0f - depth) + depth * 2.5f * (float) std::sin (Pi<double>::twoPi * t / scratch); break;
        }
        // caught up with the input, the head moves one sample per sample whatever the rate
        const double step = rate > 1.0f ? jmin ((double) rate, (double) now + 1.0 - tapePos) : (double) rate;
        float a, b;
        readHistory (h, tapePos, rate, step, now, a, b);
        const float g = jmin (1.0f, std::abs (rate) * 4.0f); // no stuck sample when the tape stands still
        l[i] = a * g;
        r[i] = b * g;
        tapePos = jmin ((double) now + 1.0, tapePos + rate);
    }
}

// ---- Stretch: overlapping grains whose source moves Amount times slower than the output ----
// Each new grain starts where the signal best continues the one before it (a short correlation
// search around the nominal place, as WSOLA does), so periodic material keeps its phase. With
// Amount 1 and no Pitch the two grains read the same samples: the input comes out as it is.
inline void Effect::stretch (const float* p, const History& h, const Clock& c, float* l, float* r, int n)
{
    const auto fx = Fx::Stretch;
    const double amount = jmax (1.0, (double) rangeValue (paramDef (fx, 0), p[0]));
    const int half = jmax (16, (int) (rangeValue (paramDef (fx, 1), p[1]) * 0.0005f * (float) sr));
    const double rate = semitonesToRatio (semitoneValue (paramDef (fx, 2), p[2]));
    const double loop = jmax (64.0, lengthBeats (paramDef (fx, 3), p[3]) * c.samplesPerBeat);
    for (int i = 0; i < n; ++i)
    {
        const int64_t now = c.counter + i;
        if (headFresh)
        {
            headFresh = false;
            headStart = now;
            cur = 0;
            stretchWait = 0;
            stretchGrain[0] = stretchGrain[1] = { (double) now, 0, 0, 0 };
        }
        if (stretchWait <= 0)
        {
            const bool first = stretchGrain[cur].len == 0;
            const bool again = (double) (now - headStart) >= loop;
            if (again)
                headStart = now;
            // it rises while the grain before falls (as long as that was to last, whatever Grain says now)
            const int rise = first ? half : stretchGrain[cur].len - stretchGrain[cur].age;
            // where a grain may start without its end passing the input
            const double latest = (double) now - jmax (0.0, rate - 1.0) * (rise + half);
            double pos = jmin (latest, (double) headStart + (double) (now - headStart) / amount);
            if (first) // the grain before it, at full level, on the same samples
                stretchGrain[cur] = { pos, 0, half, 0 };
            else if (! again)
                pos = lineUp (h, now, stretchGrain[cur].pos, pos, latest, half);
            cur = 1 - cur;
            stretchGrain[cur] = { pos, 0, rise + half, rise };
            stretchWait = rise;
        }
        l[i] = r[i] = 0.0f;
        for (auto& g : stretchGrain)
        {
            if (g.age >= g.len)
                continue;
            const float at = g.age < g.rise ? (float) g.age / (float) g.rise
                                            : (float) (g.len - g.age) / (float) (g.len - g.rise);
            const float win = std::sin (at * 0.5f * Pi<float>::pi);
            float a, b;
            readHistory (h, g.pos, rate, rate, now, a, b);
            l[i] += a * win * win;
            r[i] += b * win * win;
            g.pos += rate;
            ++g.age;
        }
        --stretchWait;
    }
}

// The start near `nominal` (8 ms either side, never past `latest`) whose samples best match those
// at `natural`, where the grain before would go on: a coarse search on a 6 kHz grid of lags and
// samples, then every lag around the best one.
inline double Effect::lineUp (const History& h, int64_t now, double natural, double nominal, double latest, int half) const
{
    if (std::abs (nominal - natural) < 1.0)
        return natural;
    const int search = (int) (0.008 * sr);
    const int step = jmax (1, (int) (sr / 6000.0));
    const double from = std::floor (natural), centre = std::floor (nominal);
    // only samples that already exist are compared (a read past now holds the newest one)
    const int count = jmin (jmin (kLineUp, half / step), (int) (((double) now - from) / step) + 1);
    if (count < 8)
        return nominal;
    const double limit = jmin (latest, (double) now - (count - 1) * step);
    float ref[kLineUp];
    const auto mono = [&h, now] (double pos) {
        float a, b;
        h.read (pos, now, a, b);
        return a + b;
    };
    for (int k = 0; k < count; ++k)
        ref[k] = mono (from + k * step);
    const auto score = [&] (int lag) {
        float corr = 0.0f, energy = 1.0e-9f;
        for (int k = 0; k < count; ++k)
        {
            const float v = mono (centre + lag + k * step);
            corr += v * ref[k];
            energy += v * v;
        }
        return corr / std::sqrt (energy);
    };
    int best = 0;
    float bestScore = centre <= limit ? score (0) : -1.0e30f;
    const auto attempt = [&] (int lag) {
        if (centre + lag > limit)
            return;
        const float s = score (lag);
        if (s > bestScore)
        {
            bestScore = s;
            best = lag;
        }
    };
    for (int lag = step; lag <= search; lag += step)
    {
        attempt (-lag);
        attempt (lag);
    }
    const int coarse = best;
    for (int d = 1; d < step; ++d)
    {
        attempt (coarse - d);
        attempt (coarse + d);
    }
    return jmin (latest, centre + best + (natural - from));
}

// ---- Varispeed: the read head ramps to Speed, and starts again from now every Loop ----
inline void Effect::varispeed (const float* p, const History& h, const Clock& c, float* l, float* r, int n)
{
    const auto fx = Fx::Varispeed;
    const double speed = (double) rangeValue (paramDef (fx, 0), p[0]) * 0.01;
    const double ramp = jmax (64.0, lengthBeats (paramDef (fx, 1), p[1]) * c.samplesPerBeat);
    const double loop = jmax (64.0, lengthBeats (paramDef (fx, 3), p[3]) * c.samplesPerBeat);
    // faster than the input: the head starts far enough back to stay behind it for one loop
    const double back = jmax (0.0, speed - 1.0) * loop;
    for (int i = 0; i < n; ++i)
    {
        const int64_t now = c.counter + i;
        if (headFresh)
        {
            headFresh = false;
            headStart = now;
            varPos = (double) now - back;
            varFade = 0;
        }
        else if ((double) (now - headStart) >= loop)
        {
            headStart = now;
            oldPos = varPos; // the head so far fades out at the speed it had
            oldRate = varRate;
            varFade = varFadeLen = crossfadeFor (loop);
            varPos = (double) now - back;
        }
        varRate = 1.0 + (speed - 1.0) * curved ((float) ((double) (now - headStart) / ramp), p[2]);
        float a, b;
        readHead (h, varPos, varRate, now, a, b);
        if (varFade > 0)
        {
            float oa, ob;
            readHead (h, oldPos, oldRate, now, oa, ob);
            const float x = (float) varFade / (float) varFadeLen;
            const float g = x * x * (3.0f - 2.0f * x);
            a += g * (oa - a);
            b += g * (ob - b);
            --varFade;
        }
        l[i] = a;
        r[i] = b;
    }
}

// One sample from a head that then moves on; caught up with the input it moves one sample per sample
inline void Effect::readHead (const History& h, double& pos, double rate, int64_t now, float& a, float& b)
{
    const double step = rate > 1.0 ? jmin (rate, (double) now + 1.0 - pos) : rate;
    readHistory (h, pos, rate, step, now, a, b);
    pos = jmin ((double) now + 1.0, pos + rate);
}
} // namespace bidoo::dsp::glitch
