#pragma once

// An attack (hit) detector for a stereo signal: the mono sum, optionally in one band, a fast peak
// envelope against a slow one. A hit is when the fast envelope is over a threshold and twice the slow
// one, the detector armed (the fast one fell back near the slow one since the last hit) and a dead time
// over. Each hit is logged with the sample it was detected on and the sample its attack started on (the
// first sample loud enough to take the fast envelope away from the slow one), so a caller can find an
// attack that began a little before a given moment: Mangle's Repeat and Slicer start a slice on it
// instead of cutting it (F-1545). Samples are counted by the caller (a history's count, without gaps), so
// the log is the same whatever the block size. The band filter runs on every sample; the envelopes and the
// test run once per group of 4 samples (aligned on the count: the fast one on the group's peak, the slow
// one on its mean), the hit detected on the group's last sample and its onset still found to the sample:
// a quarter of the work on the chain that bounds the loop. The envelopes take no branch (on noise a jump
// on "louder than the envelope" was mispredicted about half the time, most of the detector's cost), and
// set (), called every few samples, works out the gain and the dead time again only when they change.
// Real-time safe; C++17 (the VCV copy holds it).

#include "../core/Math.h"
#include "../filters/TptSvf.h"
#include <algorithm>
#include <cmath>
#include <cstdint>

namespace bidoo::dsp
{
class HitDetector
{
public:
    enum Band { Full = 0, Low = 1, Mid = 2, High = 3 };
    static constexpr int kLog = 32; // hits kept

    struct Hit
    {
        int64_t onset = 0, detected = 0;
    };

    void prepare (double sampleRate)
    {
        sr = sampleRate > 0.0 ? sampleRate : 44100.0;
        // per group of kGroup samples
        fastRel = (float) std::exp (-kGroup / (0.010 * sr));
        slowAtt = (float) std::exp (-kGroup / (0.040 * sr));
        slowRel = (float) std::exp (-kGroup / (0.200 * sr));
        maxBack = (int64_t) (0.020 * sr);
        bandSet = -1; // filters set again for this rate
        holdFor = 0.0f; // the dead time in samples again for this rate (holdMs is never 0)
        set (thresholdDb, band, holdMs);
        reset();
    }

    // threshold in dBFS (the band's level), band (Band), dead time in ms after a hit
    void set (float newThresholdDb, int newBand, float newHoldMs)
    {
        if (isFiniteFast (newThresholdDb))
            thresholdDb = std::clamp (newThresholdDb, -90.0f, 0.0f);
        if (isFiniteFast (newHoldMs))
            holdMs = std::clamp (newHoldMs, 1.0f, 2000.0f);
        if (thresholdDb != thresholdFor || holdMs != holdFor)
        {
            thresholdFor = thresholdDb;
            holdFor = holdMs;
            threshold = dbToGain (thresholdDb);
            hold = (int64_t) (holdMs * 0.001 * sr);
        }
        newBand = std::clamp (newBand, 0, 3);
        if (newBand != bandSet)
        {
            band = bandSet = newBand;
            // the band filter's delay on an attack, taken off the onset (a slice starts before it)
            lead = (int64_t) ((band == Low ? 0.0015 : band == Mid ? 0.0003 : 0.0) * sr);
            switch (band)
            {
                case Low:  svf.set (150.0, 0.707, sr); break;
                case Mid:  svf.set (1000.0, 0.5, sr); break;
                case High: svf.set (5000.0, 0.707, sr); break;
                default:   break;
            }
            svf.reset();
        }
    }

    // Everything forgotten: no hit logged, the envelopes at rest.
    void reset()
    {
        svf.reset();
        fast = slow = level = 0.0f;
        for (auto& g : group)
            g = 0.0f;
        armed = true;
        quietAt = 0;
        lastHit = INT64_MIN / 2;
        count = 0;
        for (auto& h : ring)
            h = {};
    }

    // n samples of l and r, the first one counted t0
    void process (const float* l, const float* r, int n, int64_t t0)
    {
        switch (band)
        {
            case Low:  run (l, r, n, t0, [] (TptSvf<float>& f, float x) { return f.lowPass (x); }); break;
            case Mid:  run (l, r, n, t0, [] (TptSvf<float>& f, float x) { return f.bandPassNormalised (x); }); break;
            case High: run (l, r, n, t0, [] (TptSvf<float>& f, float x) { return f.highPass (x); }); break;
            default:   run (l, r, n, t0, [] (TptSvf<float>&, float x) { return x; }); break;
        }
        if (fast < 1.0e-12f)
            fast = 0.0f;
        if (slow < 1.0e-12f)
            slow = 0.0f;
    }

    // Hits logged so far, and one of the last kLog of them (index count - kLog .. count - 1)
    int64_t hits() const noexcept { return count; }
    const Hit& hit (int64_t index) const noexcept { return ring[(size_t) (index % kLog)]; }

    // The latest attack that started in [from, to] among the hits detected by heardBy: true and its sample.
    bool latestOnset (int64_t from, int64_t to, int64_t heardBy, int64_t& onset) const noexcept
    {
        bool found = false;
        const int64_t first = std::max ((int64_t) 0, count - kLog);
        for (int64_t k = first; k < count; ++k)
        {
            const auto& h = hit (k);
            if (h.detected <= heardBy && h.onset >= from && h.onset <= to && (! found || h.onset > onset))
            {
                onset = h.onset;
                found = true;
            }
        }
        return found;
    }

private:
    static constexpr int kGroup = 4; // samples per envelope step
    static float maxOf (float a, float b) noexcept { return a > b ? a : b; } // maxss with MSVC, GCC and clang

    // process's loop for one band: the state in locals (the inputs could alias the members, which kept them in
    // memory on every sample), the band's choice out of the loop. A group begun in an earlier call goes on
    // sample by sample; whole groups are read at once.
    template <class Filter>
    void run (const float* l, const float* r, int n, int64_t t0, Filter filter)
    {
        TptSvf<float> f = svf;
        float g[kGroup];
        for (int j = 0; j < kGroup; ++j)
            g[j] = group[j];
        float fa = fast, sl = slow, lv = level;
        bool arm = armed;
        int64_t quiet = quietAt;
        const float fr = fastRel, sa = slowAtt, sRel = slowRel, th = threshold;
        int i = 0;
        while (i < n)
        {
            const int at = (int) ((t0 + i) & (kGroup - 1));
            if (at == 0 && i + kGroup <= n)
            {
                for (int j = 0; j < kGroup; ++j)
                    g[j] = std::abs (filter (f, finiteOrZero (0.5f * (l[i + j] + r[i + j]))));
                i += kGroup;
            }
            else
            {
                g[at] = std::abs (filter (f, finiteOrZero (0.5f * (l[i] + r[i]))));
                ++i;
                if (at != kGroup - 1)
                    continue;
            }
            // the group's end: the envelopes, then the test
            const int64_t start = t0 + i - kGroup, end = start + kGroup - 1;
            const float peak = maxOf (maxOf (g[0], g[1]), maxOf (g[2], g[3]));
            const float mean = ((g[0] + g[1]) + (g[2] + g[3])) * 0.25f;
            // a peak hold: the decayed envelope or the peak, the louder
            fa = maxOf (peak, fa * fr);
            // attack when the mean is over the envelope, release when under, without a jump: d is then
            // negative or positive and the attack's coefficient is the smaller, so the larger product
            // is the one meant (sl - mean = 0 gives the mean either way)
            const float d = sl - mean;
            sl = mean + maxOf (sa * d, sRel * d);
            if (! (fa > 1.25f * sl))
            {
                quiet = end;
                arm = true;
            }
            else
            {
                if (quiet == start - 1)
                {
                    // the quiet ended in this group: the attack starts on its first sample over the quiet level
                    int j = 0;
                    while (j < kGroup && ! (g[j] > lv))
                        ++j;
                    quiet = start + (j < kGroup ? j : 0) - 1;
                }
                if (arm && fa > th && fa > 2.0f * sl && end - lastHit >= hold)
                {
                    auto& h = ring[count % kLog];
                    h.detected = end;
                    h.onset = std::clamp (quiet + 1 - lead, end - maxBack, end);
                    ++count;
                    lastHit = end;
                    arm = false;
                }
            }
            lv = 1.25f * sl; // the next group's quiet level
        }
        svf = f;
        for (int j = 0; j < kGroup; ++j)
            group[j] = g[j];
        fast = fa;
        slow = sl;
        level = lv;
        armed = arm;
        quietAt = quiet;
    }

    double sr = 44100.0;
    float thresholdDb = -30.0f, threshold = 0.0316f, holdMs = 50.0f;
    float thresholdFor = 0.0f, holdFor = 0.0f; // the values threshold and hold were worked out for
    int band = Full, bandSet = -1;
    int64_t hold = 2205, lead = 0, maxBack = 882;
    TptSvf<float> svf;
    float fastRel = 0.0f, slowAtt = 0.0f, slowRel = 0.0f, fast = 0.0f, slow = 0.0f, level = 0.0f;
    float group[kGroup] = {}; // the |samples| of the group under way
    bool armed = true;
    int64_t quietAt = 0, lastHit = INT64_MIN / 2, count = 0;
    Hit ring[kLog];
};
} // namespace bidoo::dsp
