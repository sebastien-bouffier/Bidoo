#pragma once

// A light real-time pitch follower for a monophonic signal (a voice, a bass line, a lead): YIN
// (de Cheveigne and Kawahara, 2002) on the signal decimated to about 8 kHz. The difference function
// is kept up to date one decimated sample at a time (two terms per lag), and an estimate is made
// every 5 ms: the first dip of the cumulative mean normalised difference under 0.15 (else its
// lowest, if under 0.35), refined by a parabola on the difference itself, then the median of the
// last three estimates (a lone octave slip never shows). Under -50 dBFS (RMS over the window), with
// no periodicity, or with a pitch above maxHz (never read as the same note an octave or two down),
// the follower holds the last pitch and says it is unvoiced.
//
// For following the played note live (a filter tracking the note without MIDI). The offline
// tracker, for whole recordings, is analysePitch (PitchTracker.h).
// Cost: two 4th-order Butterworth sections at the host rate (decimation filter), then about
// 2 x (rate / minHz) multiply-adds per decimated sample: about 3.2 M a second at 40 Hz.
// Latency: the window (1 / minHz, 25 ms at 40 Hz) plus the 5 ms hop and the median (10 ms).
// prepare() allocates; reset(), push() and process() are real-time safe.

#include "../core/Inline.h"
#include "../core/Math.h"
#include "../filters/Filters.h"
#include <algorithm>
#include <cmath>
#include <vector>

namespace bidoo::dsp
{
class PitchFollower
{
public:
    // minHz..maxHz: the fundamentals followed (40 Hz .. 1.6 kHz by default; maxHz is held to a fifth
    // of the decimated rate, so the parabola has at least 5 samples a period).
    void prepare (double sampleRate, double minHz = 40.0, double maxHz = 1600.0)
    {
        const double sr = safeSampleRate (sampleRate);
        decim = std::max (1, (int) std::floor (sr / 8000.0));
        rate = sr / decim;
        minHz = std::clamp (minHz, 20.0, 500.0);
        maxHz = std::clamp (maxHz, minHz * 2.0, rate * 0.2);
        tauMin = std::max (2, (int) std::floor (rate / maxHz));
        tauMax = (int) std::ceil (rate / minHz) + 1;
        window = tauMax;
        hop = std::max (1, (int) std::lround (rate * 0.005));
        size = nextPowerOfTwo (window + tauMax + 2);
        buf.assign ((size_t) size * 2, 0.0f);
        diff.assign ((size_t) tauMax + 2, 0.0);
        dprime.assign ((size_t) tauMax + 2, 0.0);
        // the decimation filter: 4th-order Butterworth at a quarter of the decimated rate (2 kHz at
        // 8 kHz), above maxHz: what folds back under maxHz is 40 dB down or more
        for (int s = 0; s < 2; ++s)
        {
            const auto c = design::lowPass (rate * 0.25, design::butterworthQ (4, s), sr);
            aa[s] = { (float) c.b0, (float) c.b1, (float) c.b2, (float) c.a1, (float) c.a2 };
        }
        dcR = (float) std::exp (-kTwoPi * 20.0 / rate);
        gateEnergy = 1.0e-5 * window; // -50 dBFS RMS over the window
        reset();
    }

    void reset() noexcept
    {
        std::fill (buf.begin(), buf.end(), 0.0f);
        std::fill (diff.begin(), diff.end(), 0.0);
        energy = 0.0;
        for (auto& s : aaState)
            s.reset();
        dc.reset();
        pos = phase = hopCount = 0;
        historyCount = 0;
        voicedNow = false;
        heldHz = 0.0f;
        heldNote = 60.0f;
    }

    // One sample at the host rate (finite or not: a NaN or an infinity reads as 0, a sample past +-8 as
    // +-8, so the decimation filter never overflows). Before prepare() it is ignored.
    BIDOO_DSP_INLINE void push (float x) noexcept
    {
        if (buf.empty())
            return;
        x = std::clamp (finiteOrZero (x), -8.0f, 8.0f);
        if (decim > 1)
        {
            x = aaState[1].processFinite (aaState[0].processFinite (x, aa[0]), aa[1]);
            if (++phase < decim)
                return;
            phase = 0;
        }
        step (x);
    }

    void process (const float* x, int n) noexcept
    {
        for (int i = 0; i < n; ++i)
            push (x[i]);
    }

    // Whether the last estimates found a pitch (false in silence, noise, or before the first note).
    bool voiced() const noexcept { return voicedNow; }
    // The last pitch found, in Hz (0 before the first) and as a MIDI note number (60 before the first).
    float hz() const noexcept { return heldHz; }
    float note() const noexcept { return heldNote; }

private:
    struct Coeffs
    {
        float b0 = 1.0f, b1 = 0.0f, b2 = 0.0f, a1 = 0.0f, a2 = 0.0f;
    };

    // One decimated sample: the difference function and the energy move on by one sample.
    void step (float x) noexcept
    {
        x = std::clamp (dc.process (x, dcR), -4.0f, 4.0f); // bounded terms: the running sums stay exact to 1e-12
        buf[(size_t) pos] = buf[(size_t) (pos + size)] = x;
        const float* now = buf.data() + pos + size; // now[-k] is the sample k decimated samples ago
        const float xOld = now[-window];
        for (int tau = 1; tau <= tauMax; ++tau)
        {
            const double a = (double) x - (double) now[-tau];
            const double b = (double) xOld - (double) now[-window - tau];
            diff[(size_t) tau] += a * a - b * b;
        }
        energy += (double) x * x - (double) xOld * xOld;
        pos = (pos + 1) & (size - 1);
        if (++hopCount >= hop)
        {
            hopCount = 0;
            estimate();
        }
    }

    void estimate() noexcept
    {
        if (energy < gateEnergy)
        {
            unvoiced();
            return;
        }
        // most of the energy at the top of the band (d(1) / energy is 2 (1 - cos w) for a sine at w: here
        // a mean frequency above 0.24 of the decimated rate, 1.9 kHz at 8 kHz): above any note followed
        if (diff[1] > 1.87 * energy)
        {
            unvoiced();
            return;
        }
        // the cumulative mean normalised difference d'(tau) = d(tau) tau / sum d(1..tau)
        double sum = 0.0;
        for (int tau = 1; tau <= tauMax; ++tau)
        {
            const double d = std::max (0.0, diff[(size_t) tau]);
            sum += d;
            dprime[(size_t) tau] = sum > 0.0 ? d * tau / sum : 1.0;
        }
        // a period shorter than tauMin (a pitch above maxHz): its dip sits under tauMin, and the first dip
        // past tauMin would be the same note an octave or more down
        for (int tau = 2; tau < tauMin; ++tau)
            if (dprime[(size_t) tau] < 0.3 && dprime[(size_t) tau] <= dprime[(size_t) tau - 1] && dprime[(size_t) tau] < dprime[(size_t) tau + 1])
            {
                unvoiced();
                return;
            }
        int best = -1;
        for (int tau = tauMin; tau < tauMax; ++tau)
            if (dprime[(size_t) tau] < 0.15)
            {
                while (tau + 1 < tauMax && dprime[(size_t) tau + 1] < dprime[(size_t) tau])
                    ++tau;
                best = tau;
                break;
            }
        if (best < 0)
        {
            best = tauMin;
            for (int tau = tauMin + 1; tau < tauMax; ++tau)
                if (dprime[(size_t) tau] < dprime[(size_t) best])
                    best = tau;
            if (dprime[(size_t) best] > 0.35)
            {
                unvoiced();
                return;
            }
        }
        // the parabola through the difference around its dip
        const double s0 = std::max (0.0, diff[(size_t) best - 1]), s1 = std::max (0.0, diff[(size_t) best]),
                     s2 = std::max (0.0, diff[(size_t) best + 1]);
        const double den = s0 - 2.0 * s1 + s2;
        const double shift = den > 0.0 ? std::clamp (0.5 * (s0 - s2) / den, -1.0, 1.0) : 0.0;
        const double note = 69.0 + 12.0 * std::log2 (rate / ((double) best + shift) / 440.0);
        history[2] = history[1];
        history[1] = history[0];
        history[0] = (float) note;
        if (historyCount < 3)
            ++historyCount;
        if (historyCount < 3)
            return; // a fresh note shows once three estimates agree on it
        const float a = history[0], b = history[1], c = history[2];
        const float median = std::max (std::min (a, b), std::min (std::max (a, b), c));
        heldNote = median;
        heldHz = (float) (440.0 * std::exp2 ((median - 69.0) / 12.0));
        voicedNow = true;
    }

    void unvoiced() noexcept
    {
        historyCount = 0;
        voicedNow = false;
    }

    std::vector<float> buf;     // the decimated signal, written twice (pos and pos + size): reads never wrap
    std::vector<double> diff;   // the difference function d(tau) over the last `window` samples
    std::vector<double> dprime; // its normalised form, at each estimate
    double rate = 8000.0, energy = 0.0, gateEnergy = 0.0;
    Coeffs aa[2];
    BiquadState<float> aaState[2];
    DcBlocker dc;
    float dcR = 0.98f;
    int decim = 1, tauMin = 2, tauMax = 2, window = 2, hop = 1, size = 8;
    int pos = 0, phase = 0, hopCount = 0, historyCount = 0;
    float history[3] {};
    bool voicedNow = false;
    float heldHz = 0.0f, heldNote = 60.0f;
};
} // namespace bidoo::dsp
