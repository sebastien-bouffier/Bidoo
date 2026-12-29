#pragma once

// DuckGate: a reverb's wet gain from its dry input, Grotte's ducking and auto gate (fab plugins/Grotte/GrotteDsp.h,
// the same arithmetic, written once for the Bidoo VCV REI on 2026-11-26).
// Ducking: the wet dips while the input plays, by up to duckDb from -50 dB of input to -10 dB (5 ms attack, 250 ms
// release, glided over 20 ms). Auto gate: the wet stays open while the input is above a threshold that follows its
// recent peak (-26 dB under it, -60 dB floor), then for holdMs, then closes (2 ms open, 80 ms close).
// Per sample, no allocation; the levels are +-1 full scale.

#include <algorithm>
#include <cmath>
#include <bidoo/dsp/core/SampleRate.h>
#include <bidoo/dsp/core/IsFinite.h>

namespace bidoo::dsp::reverb
{
class DuckGate
{
public:
    void prepare (float sampleRate)
    {
        sampleRate = (float) safeSampleRate (sampleRate); // a NaN, an infinite, a zero or a negative rate reads as 48 kHz (F-1096)
        sr = sampleRate;
        auto pole = [this] (float seconds) { return std::exp (-1.0f / (seconds * sr)); };
        gGlide = 1.0f - pole (0.02f);
        duckA = pole (0.005f);
        duckR = pole (0.25f);
        gateA = pole (0.002f);
        gateR = pole (0.08f);
        envR = pole (0.03f);
        peakR = pole (2.0f);
        reset();
    }

    void reset()
    {
        duckEnv = gateEnv = gatePeak = 0.0f;
        duckGain = gateGain = 1.0f;
        gateHold = 0;
    }

    // duckDb 0..30; gate on or off; holdMs the gate's hold (from 5 ms)
    void set (float duckDbIn, bool gateIn, float holdMs)
    {
        duckDb = std::clamp (duckDbIn, 0.0f, 30.0f);
        duckFull = std::pow (10.0f, -duckDb / 20.0f);
        duckExp = -duckDb / 40.0f;
        duckScale = std::pow (10.0f, -duckDb * 1.25f / 20.0f);
        gateOn = gateIn;
        // (a NaN hold reads as 5 ms: (int) NaN is undefined; an inf one as 60 s)
        holdSamples = (int) (std::clamp (isFiniteFast (holdMs) ? holdMs : 5.0f, 5.0f, 60000.0f) * 0.001f * sr);
    }

    // the wet gain for this sample, from the dry input's two channels
    float process (float inL, float inR)
    {
        float lev = std::max (std::abs (inL), std::abs (inR));
        // a NaN or inf at the input reads as silence (the envelopes would keep it)
        if (! (lev <= 3.4e38f))
            lev = 0.0f;
        duckEnv = lev > duckEnv ? lev + duckA * (duckEnv - lev) : lev + duckR * (duckEnv - lev);
        gateEnv = lev > gateEnv ? lev : lev + envR * (gateEnv - lev);
        gatePeak = lev > gatePeak ? lev : lev * (1.0f - peakR) + peakR * gatePeak;

        float duckT = 1.0f;
        // (under -50 dB no dip and from -10 dB the full one: no log or power there)
        if (duckDb > 0.05f && duckEnv > 0.0031623f)
        {
            if (duckEnv > 0.31623f)
                duckT = duckFull;
            else
            {
                // 10^(-duckDb/20 * (20 log10 env + 50) / 40) = env^(-duckDb/40) * 10^(-1.25 duckDb/20): one power
                // (the thresholds above are -50 and -10 dB, where the amount is 0 and 1)
                duckT = duckScale * std::pow (duckEnv, duckExp);
            }
        }
        duckGain += gGlide * (duckT - duckGain);

        float gateT = 1.0f;
        if (gateOn)
        {
            const float thr = std::max (0.001f, gatePeak * 0.05f);
            if (gateEnv > thr)
                gateHold = holdSamples;
            else if (gateHold > 0)
                --gateHold;
            gateT = gateHold > 0 ? 1.0f : 0.0f;
        }
        gateGain = gateT > gateGain ? gateT + gateA * (gateGain - gateT) : gateT + gateR * (gateGain - gateT);
        return duckGain * gateGain;
    }

    // open (for a light): the gate's gain above one half
    bool gateOpen() const { return gateGain > 0.5f; }

private:
    float sr = 48000.0f;
    float gGlide = 0, duckA = 0, duckR = 0, gateA = 0, gateR = 0, envR = 0, peakR = 0;
    float duckDb = 0, duckFull = 1, duckExp = 0, duckScale = 1, duckEnv = 0, duckGain = 1;
    bool gateOn = false;
    int holdSamples = 0, gateHold = 0;
    float gateEnv = 0, gatePeak = 0, gateGain = 1;
};
} // namespace bidoo::dsp::reverb
