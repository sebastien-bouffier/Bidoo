#pragma once

// Seven spectral effects on one short-time Fourier frame loop (the sizes of SpectralDelay: 1024 points up to
// 50 kHz, hop a quarter, Hann in and out): Freeze, Smear, Scatter, Spread, Twist, Cascade, Corrupt. One instance
// per slot plays whichever the slot holds. Plain C++17.
//
// The wet signal comes one frame and one hop late (latencySamples), so a slot can delay its dry signal to match.
// The input is recorded while the slot rests (feed), and a start queues the four frames that overlap the first
// sample: the effect is at full level one hop after the start, on the sound that was there (the first hop is silent). A frame is not computed in one
// sample: its work is cut in five stages (forward FFT of each channel, the effect, inverse FFT of each channel)
// that run one at a time, spread over the hop, so no sample pays for more than one FFT (F-1129).
//
// Phases: what is held or moved in frequency keeps the phase relations of the bins around each spectral peak
// (identity phase locking; Laroche and Dolson's peak shifting), both channels with the same rotation, so a held
// or shifted sound does not turn phasy and keeps its stereo image.
//
// Real time: prepare() allocates everything; nothing else does.

#include "../../core/AlignedBuffer.h"
#include "../../core/Math.h"
#include "../../fft/Fft.h"
#include "Plain.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <cstdint>
#include <memory>
#include <utility>
#include <vector>

namespace bidoo::dsp::glitch
{
class SpectralFx
{
public:
    enum class Kind { Freeze, Smear, Scatter, Spread, Twist, Cascade, Corrupt };

    // One block's settings, in real units; what each value means depends on the kind (see the frame functions)
    struct Params
    {
        float a = 0.0f, b = 0.0f, c = 0.0f, d = 0.0f;
    };

    SpectralFx() = default;
    SpectralFx (const SpectralFx&) = delete;
    SpectralFx& operator= (const SpectralFx&) = delete;

    void prepare (double sampleRate)
    {
        sampleRate = bidoo::dsp::safeSampleRate (sampleRate); // sizes and the ring's length come from it (F-1096)
        sr = sampleRate;
        const int order = sampleRate <= 12800.0 ? 8 : sampleRate <= 25600.0 ? 9 : sampleRate <= 50000.0 ? 10
                          : sampleRate <= 100000.0 ? 11 : 12;
        size = 1 << order;
        hop = size / 4;
        half = size / 2;
        fft = std::make_unique<bidoo::dsp::Fft> (order);
        work.allocate ((size_t) size);
        window.resize ((size_t) size);
        for (int i = 0; i < size; ++i)
            window[(size_t) i] = 0.5f - 0.5f * std::cos (Pi<float>::twoPi * (float) i / (float) size);
        for (int i = 0; i <= kTable; ++i)
            sine[i] = std::sin (Pi<float>::twoPi * (float) i / (float) kTable);
        maxFrames = (int) std::ceil (sampleRate / hop) + 2; // a second: Scatter's and Cascade's reach
        for (int ch = 0; ch < 2; ++ch)
        {
            frame[ch].allocate ((size_t) size);
            out[ch].allocate ((size_t) size);
            input[ch].assign ((size_t) size * 2, 0.0f);
            output[ch].assign ((size_t) size * 2, 0.0f);
            prev[ch].assign ((size_t) size, 0.0f);
            held[ch].assign ((size_t) size, 0.0f);
            old[ch].assign ((size_t) size, 0.0f);
            ring[ch].assign ((size_t) maxFrames * (size_t) size, 0.0f);
        }
        const auto bins = (size_t) half;
        power.assign (bins, 0.0f);
        magnitude.assign (bins, 0.0f);
        peakOf.assign (bins, 0);
        rotRe.assign (bins, 1.0f);
        rotIm.assign (bins, 0.0f);
        phRe.assign (bins, 1.0f);
        phIm.assign (bins, 0.0f);
        oldRotRe.assign (bins, 1.0f);
        oldRotIm.assign (bins, 0.0f);
        oldPhRe.assign (bins, 1.0f);
        oldPhIm.assign (bins, 0.0f);
        theta.assign (bins, 0.0f);
        thetaNext.assign (bins, 0.0f);
        offsets.assign (bins, 0.0f);
        clear();
    }

    bool isPrepared() const { return fft != nullptr; }
    int latencySamples() const { return size + hop; }
    int64_t fftsRun() const { return ffts; } // for the tests: the transforms run since the start

    // Silence: nothing is left of what was heard (no allocation; the frame ring is not touched, only the frames
    // written since the start are ever read)
    void clear()
    {
        clearInput();
        restart();
    }

    // The next sample starts anew, on the input already recorded
    void restart() { startDue = true; }

    // What was recorded is not what comes before the next sample any more (the slot played something else)
    void forget() { stale = true; }

    // Record the input of a resting slot
    void feed (const float* inL, const float* inR, int n)
    {
        if (fft == nullptr)
            return;
        freshen();
        // a NaN or an infinity recorded would reach Smear's held bins and Cascade's ring for good: it reads as 0 (F-1096)
        const bool clean = bidoo::dsp::blockSumFinite (inL, n) && bidoo::dsp::blockSumFinite (inR, n);
        for (int i = 0; i < n; ++i)
        {
            input[0][(size_t) writePos] = clean ? inL[i] : bidoo::dsp::finiteOrZero (inL[i]);
            input[1][(size_t) writePos] = clean ? inR[i] : bidoo::dsp::finiteOrZero (inR[i]);
            writePos = (writePos + 1) & (size * 2 - 1);
        }
        startDue = true;
    }

    void process (Kind k, const Params& params, int seedToUse, const float* inL, const float* inR, float* outL, float* outR, int n)
    {
        if (fft == nullptr)
        {
            std::fill (outL, outL + n, 0.0f);
            std::fill (outR, outR + n, 0.0f);
            return;
        }
        // a non-finite setting is ignored, the last finite one holds: Spread's phase and the moved peaks' turns
        // would keep a NaN, a capture period of infinity would never capture again (F-1096)
        if (std::isfinite (params.a)) settings.a = params.a;
        if (std::isfinite (params.b)) settings.b = params.b;
        if (std::isfinite (params.c)) settings.c = params.c;
        if (std::isfinite (params.d)) settings.d = params.d;
        const bool clean = bidoo::dsp::blockSumFinite (inL, n) && bidoo::dsp::blockSumFinite (inR, n);
        if (startDue || stale || k != kind)
        {
            kind = k;
            seed = seedToUse;
            start();
        }
        for (int i = 0; i < n; ++i)
        {
            const float l = clean ? inL[i] : bidoo::dsp::finiteOrZero (inL[i]); // a non-finite input reads as 0 (F-1096)
            const float r = clean ? inR[i] : bidoo::dsp::finiteOrZero (inR[i]);
            if (queued > 0) // the stages of the frames waiting, spread evenly over the hop
            {
                credit += pacing;
                if (credit >= hop)
                {
                    credit -= hop;
                    runStage();
                }
            }
            const size_t at = (size_t) (readAbs & (int64_t) (size * 2 - 1));
            outL[i] = output[0][at];
            outR[i] = output[1][at];
            output[0][at] = output[1][at] = 0.0f; // read: that sample's sum is done
            ++readAbs;
            input[0][(size_t) writePos] = l;
            input[1][(size_t) writePos] = r;
            writePos = (writePos + 1) & (size * 2 - 1);
            if (++sinceFrame == hop)
            {
                sinceFrame = 0;
                queueFrame (0);
            }
        }
    }

private:
    static constexpr int kTable = 1024;
    static constexpr int kCaptureFrame = 8; // Freeze: the first frame after the start whose predecessor is whole too

    void clearInput()
    {
        for (auto& v : input)
            std::fill (v.begin(), v.end(), 0.0f);
        writePos = 0;
        stale = false;
    }

    void freshen()
    {
        if (stale)
            clearInput();
    }

    void start()
    {
        freshen();
        for (int ch = 0; ch < 2; ++ch)
        {
            std::fill (output[ch].begin(), output[ch].end(), 0.0f);
            std::fill (prev[ch].begin(), prev[ch].end(), 0.0f);
            std::fill (held[ch].begin(), held[ch].end(), 0.0f);
            std::fill (old[ch].begin(), old[ch].end(), 0.0f);
        }
        std::fill (theta.begin(), theta.end(), 0.0f);
        std::fill (rotRe.begin(), rotRe.end(), 1.0f);
        std::fill (rotIm.begin(), rotIm.end(), 0.0f);
        rng = (uint32_t) (mix ((uint64_t) (uint32_t) seed, (uint64_t) kind) | 1u);
        if (kind == Kind::Spread)
        {
            // a phase offset per bin, smooth over a few bins
            float a = 0.0f, b = 0.0f;
            for (int k = 0; k < half; ++k)
            {
                a += 0.35f * (random() * 2.0f - 1.0f - a);
                b += 0.35f * (a - b);
                offsets[(size_t) k] = jlimit (-1.0f, 1.0f, b * 3.0f);
            }
        }
        frameIndex = 0;
        lastCapture = -1;
        spreadPhase = 0.0f;
        readAbs = 0;
        sinceFrame = 0;
        startDue = false;
        head = queued = 0;
        credit = 0;
        for (int j = 3; j >= 0; --j)
            queueFrame (j);
    }

    static uint64_t mix (uint64_t a, uint64_t b)
    {
        uint64_t h = a * 0x9e3779b97f4a7c15ull + b + 0x632be59bd9b4e019ull;
        h = (h ^ (h >> 30)) * 0xbf58476d1ce4e5b9ull;
        h = (h ^ (h >> 27)) * 0x94d049bb133111ebull;
        return h ^ (h >> 31);
    }

    // the same value for the same (seed, stream, index): 0..1
    float drawAt (uint64_t stream, uint64_t index) const
    {
        return (float) (mix (mix ((uint64_t) (uint32_t) seed, stream), index) >> 40) * (1.0f / 16777216.0f);
    }

    float random()
    {
        rng ^= rng << 13;
        rng ^= rng >> 17;
        rng ^= rng << 5;
        return (float) (rng >> 8) * (1.0f / 16777216.0f);
    }

    // cos and sin of `cycles` turns
    void phasor (float cycles, float& c, float& s) const
    {
        const float x = (cycles - std::floor (cycles)) * (float) kTable;
        const int i = (int) x & (kTable - 1);
        const int q = (i + kTable / 4) & (kTable - 1);
        const float f = x - (float) (int) x;
        s = sine[i] + f * (sine[i + 1] - sine[i]);
        c = sine[q] + f * (sine[q + 1] - sine[q]);
    }

    // What a random turn of at most `diffuse` half turns leaves of the level, made up for: overlapping frames
    // with unrelated phases add in power (a quarter of the coherent sum's)
    static float diffuseGain (float diffuse)
    {
        if (diffuse <= 0.0f)
            return 1.0f;
        const float x = Pi<float>::pi * diffuse;
        const float sinc = std::sin (x) / x;
        return 1.0f / std::sqrt (0.25f + 0.75f * sinc * sinc);
    }

    // ---- the frame: the last `size` samples ending `back` hops ago, changed, added into the output ----
    // Queued now, run in five stages over the next hop (or a little more at a start, which queues four frames)
    struct Job { int back = 0, stage = 0, gather = 0; int64_t land = 0; };

    void queueFrame (int back)
    {
        if (queued == kJobs) // never in practice (the pace is set so the stages finish within a hop); the oldest is dropped rather than overrun
        {
            head = (head + 1) & (kJobs - 1);
            --queued;
        }
        Job& j = jobs[(size_t) ((head + queued) & (kJobs - 1))];
        j.back = back;
        j.stage = 0;
        j.gather = writePos;
        j.land = readAbs + hop - (int64_t) back * hop; // the frame lands one hop after the sample it was cut at
        ++queued;
        // the stages waiting are all run within the hop that follows
        pacing = 5 * queued;
        credit = std::min (credit, hop - 1);
    }

    void runStage()
    {
        Job& j = jobs[(size_t) head];
        switch (j.stage)
        {
            case 0: forwardOf (j, 0); break;
            case 1: forwardOf (j, 1); break;
            case 2: applyKind(); break;
            case 3: inverseOf (j, 0); break;
            default: inverseOf (j, 1); break;
        }
        if (++j.stage == 5)
        {
            head = (head + 1) & (kJobs - 1);
            --queued;
        }
    }

    void forwardOf (const Job& j, int ch)
    {
        const int from = j.gather - j.back * hop - size + size * 4;
        float* f = frame[ch].data();
        for (int i = 0; i < size; ++i)
            f[i] = input[ch][(size_t) ((from + i) & (size * 2 - 1))] * window[(size_t) i];
        pffft_transform_ordered (fft->getSetup(), f, f, work.data(), PFFFT_FORWARD);
        ++ffts;
        std::copy (f, f + size, out[ch].data()); // [DC, Nyquist, re1, im1, ...]
    }

    void applyKind()
    {
        switch (kind)
        {
            case Kind::Freeze:  freezeFrame(); break;
            case Kind::Smear:   smearFrame(); break;
            case Kind::Scatter: scatterFrame(); break;
            case Kind::Spread:  spreadFrame(); break;
            case Kind::Twist:   twistFrame(); break;
            case Kind::Cascade: cascadeFrame(); break;
            case Kind::Corrupt: corruptFrame(); break;
        }
        ++frameIndex;
    }

    void inverseOf (const Job& j, int ch)
    {
        const float scale = 1.0f / ((float) size * 1.5f); // Hann twice at 75 % overlap sums to 1.5
        float* f = out[ch].data();
        pffft_transform_ordered (fft->getSetup(), f, f, work.data(), PFFFT_BACKWARD);
        ++ffts;
        for (int i = j.back * hop; i < size; ++i) // what lies before the next sample is past
        {
            const int64_t at = j.land + i;
            if (at >= readAbs) // a sample already played stays as it was
                output[ch][(size_t) (at & (int64_t) (size * 2 - 1))] += f[i] * window[(size_t) i] * scale;
        }
    }

    // The peaks of both channels' power, and for every bin the peak whose region it lies in
    void findPeaks (const float* l, const float* r)
    {
        for (int k = 1; k < half; ++k)
            power[(size_t) k] = l[2 * k] * l[2 * k] + l[2 * k + 1] * l[2 * k + 1] + r[2 * k] * r[2 * k] + r[2 * k + 1] * r[2 * k + 1];
        const auto at = [this] (int k) { return k >= 1 && k < half ? power[(size_t) k] : 0.0f; };
        int last = 0;
        for (int k = 1; k < half; ++k)
        {
            const float p = power[(size_t) k];
            if (p > at (k - 1) && p >= at (k + 1) && p > at (k - 2) && p >= at (k + 2))
            {
                const int border = last == 0 ? 1 : (last + k) / 2 + 1;
                for (int j = border; j <= k; ++j)
                    peakOf[(size_t) j] = k;
                if (last != 0)
                    for (int j = last; j < border; ++j)
                        peakOf[(size_t) j] = last;
                last = k;
            }
        }
        for (int j = last == 0 ? 1 : last; j < half; ++j)
            peakOf[(size_t) j] = last == 0 ? j : last;
    }

    // Each bin's turn per hop, taken from its peak's last two frames (both channels)
    void peakRotors (std::vector<float>& re, std::vector<float>& im)
    {
        for (int k = 1; k < half; ++k)
        {
            const int p = peakOf[(size_t) k];
            if (p != k)
                continue;
            float x = 0.0f, y = 0.0f;
            for (int ch = 0; ch < 2; ++ch)
            {
                const float ar = frame[ch][(size_t) (2 * p)], ai = frame[ch][(size_t) (2 * p + 1)];
                const float br = prev[ch][(size_t) (2 * p)], bi = prev[ch][(size_t) (2 * p + 1)];
                x += ar * br + ai * bi;
                y += ai * br - ar * bi;
            }
            const float m = std::sqrt (x * x + y * y);
            re[(size_t) p] = m > 1.0e-20f ? x / m : 1.0f;
            im[(size_t) p] = m > 1.0e-20f ? y / m : 0.0f;
        }
        for (int k = 1; k < half; ++k)
        {
            const int p = peakOf[(size_t) k];
            re[(size_t) k] = re[(size_t) p];
            im[(size_t) k] = im[(size_t) p];
        }
    }

    void keepFrame()
    {
        for (int ch = 0; ch < 2; ++ch)
            std::copy (frame[ch].data(), frame[ch].data() + size, prev[ch].begin());
    }

    // A held spectrum one hop on: ph turns by rot
    static void advance (std::vector<float>& re, std::vector<float>& im, const std::vector<float>& rr, const std::vector<float>& ri, int bins)
    {
        for (int k = 1; k < bins; ++k)
        {
            const float x = re[(size_t) k] * rr[(size_t) k] - im[(size_t) k] * ri[(size_t) k];
            const float y = re[(size_t) k] * ri[(size_t) k] + im[(size_t) k] * rr[(size_t) k];
            const float g = 1.5f - 0.5f * (x * x + y * y); // stays on the unit circle
            re[(size_t) k] = x * g;
            im[(size_t) k] = y * g;
        }
    }

    // ---- Freeze: a: frames between two captures, b: diffusion 0..1, c: the share of that time the new one fades in ----
    void freezeFrame()
    {
        const int every = jmax (8, roundToInt (settings.a / (float) hop));
        const bool capture = frameIndex >= kCaptureFrame && (lastCapture < 0 || frameIndex - lastCapture >= every);
        if (lastCapture >= 0)
        {
            advance (phRe, phIm, rotRe, rotIm, half);
            advance (oldPhRe, oldPhIm, oldRotRe, oldRotIm, half);
        }
        if (capture)
        {
            for (int ch = 0; ch < 2; ++ch)
            {
                std::swap (old[ch], held[ch]);
                std::copy (frame[ch].data(), frame[ch].data() + size, held[ch].begin());
            }
            oldRotRe.swap (rotRe);
            oldRotIm.swap (rotIm);
            oldPhRe.swap (phRe);
            oldPhIm.swap (phIm);
            findPeaks (frame[0].data(), frame[1].data());
            peakRotors (rotRe, rotIm);
            std::fill (phRe.begin(), phRe.end(), 1.0f);
            std::fill (phIm.begin(), phIm.end(), 0.0f);
            firstCapture = lastCapture < 0;
            lastCapture = frameIndex;
        }
        keepFrame();
        if (lastCapture < 0)
            return; // until then the sound passes

        const float fade = jlimit (0.0f, 1.0f, settings.c) * (float) every;
        const float t = firstCapture ? 1.0f : jmin (1.0f, (float) (frameIndex - lastCapture + 1) / (fade + 1.0f));
        const float diffuse = jlimit (0.0f, 1.0f, settings.b);
        const float gain = diffuseGain (diffuse);
        const float gNew = std::sqrt (t) * gain, gOld = std::sqrt (1.0f - t) * gain;
        for (int k = 1; k < half; ++k)
        {
            float jr = 1.0f, ji = 0.0f;
            if (diffuse > 0.0f)
                phasor (0.5f * diffuse * (random() * 2.0f - 1.0f), jr, ji); // the same for both channels
            for (int ch = 0; ch < 2; ++ch)
            {
                const float* h = held[ch].data() + 2 * k;
                const float* o = old[ch].data() + 2 * k;
                const float x = gNew * (h[0] * phRe[(size_t) k] - h[1] * phIm[(size_t) k])
                                + gOld * (o[0] * oldPhRe[(size_t) k] - o[1] * oldPhIm[(size_t) k]);
                const float y = gNew * (h[0] * phIm[(size_t) k] + h[1] * phRe[(size_t) k])
                                + gOld * (o[0] * oldPhIm[(size_t) k] + o[1] * oldPhRe[(size_t) k]);
                out[ch][(size_t) (2 * k)] = x * jr - y * ji;
                out[ch][(size_t) (2 * k + 1)] = x * ji + y * jr;
            }
        }
        out[0][0] = out[0][1] = out[1][0] = out[1][1] = 0.0f; // DC and Nyquist are not held: none of the live sound
    }

    // ---- Smear: a: the tail's time to -60 dB in seconds, b: blur 0..1, c: diffusion 0..1 ----
    void smearFrame()
    {
        const float decay = std::exp (-6.9078f * (float) hop / (jmax (0.01f, settings.a) * (float) sr));
        const float blur = 0.5f * jlimit (0.0f, 1.0f, settings.b);
        const float diffuse = jlimit (0.0f, 1.0f, settings.c);
        findPeaks (frame[0].data(), frame[1].data());
        peakRotors (phRe, phIm); // this frame's turns: kept by the bins taken now
        for (int ch = 0; ch < 2; ++ch)
        {
            float* h = held[ch].data();
            float* r = old[ch].data(); // the turn of each held bin
            for (int k = 1; k < half; ++k)
                magnitude[(size_t) k] = std::sqrt (h[2 * k] * h[2 * k] + h[2 * k + 1] * h[2 * k + 1]);
            float below = 0.0f;
            for (int k = 1; k < half; ++k)
            {
                const float m = magnitude[(size_t) k], above = k + 1 < half ? magnitude[(size_t) (k + 1)] : 0.0f;
                const float spread = decay * ((1.0f - blur) * m + 0.5f * blur * (below + above));
                below = m;
                const float xr = frame[ch][(size_t) (2 * k)], xi = frame[ch][(size_t) (2 * k + 1)];
                if (xr * xr + xi * xi >= spread * spread)
                {
                    h[2 * k] = xr;
                    h[2 * k + 1] = xi;
                    r[2 * k] = phRe[(size_t) k];
                    r[2 * k + 1] = phIm[(size_t) k];
                    continue; // out already holds the input
                }
                float x, y;
                if (m > 1.0e-9f)
                {
                    const float g = spread / m;
                    x = g * (h[2 * k] * r[2 * k] - h[2 * k + 1] * r[2 * k + 1]);
                    y = g * (h[2 * k] * r[2 * k + 1] + h[2 * k + 1] * r[2 * k]);
                }
                else // a bin the blur reaches for the first time
                {
                    r[2 * k] = phRe[(size_t) k];
                    r[2 * k + 1] = phIm[(size_t) k];
                    float c, s;
                    phasor (drawAt ((uint64_t) frameIndex * 2 + 3001, (uint64_t) k), c, s); // the same for both channels
                    x = spread * c;
                    y = spread * s;
                }
                h[2 * k] = x;
                h[2 * k + 1] = y;
                float jr = 1.0f, ji = 0.0f;
                if (diffuse > 0.0f)
                {
                    phasor (0.5f * diffuse * (drawAt ((uint64_t) frameIndex * 2 + 3002, (uint64_t) k) * 2.0f - 1.0f), jr, ji);
                    const float g = diffuseGain (diffuse);
                    jr *= g;
                    ji *= g;
                }
                out[ch][(size_t) (2 * k)] = x * jr - y * ji;
                out[ch][(size_t) (2 * k + 1)] = x * ji + y * jr;
            }
        }
        keepFrame();
    }

    float* ringAt (int ch, int64_t index) { return ring[ch].data() + (size_t) (index % maxFrames) * (size_t) size; }

    // ---- Scatter: a: samples between two maps, b: the furthest a band reaches back (samples),
    //      c: the share of bands moved, d: the bands' width 0..1 ----
    void scatterFrame()
    {
        const int every = jmax (4, roundToInt (settings.a / (float) hop));
        const int reach = jlimit (1, maxFrames - 1, roundToInt (settings.b / (float) hop));
        const int width = 1 + roundToInt (jlimit (0.0f, 1.0f, settings.d) * (float) (size / 16));
        const float amount = jlimit (0.0f, 1.0f, settings.c);
        const uint64_t map = (uint64_t) (frameIndex / every);
        for (int ch = 0; ch < 2; ++ch)
            std::copy (frame[ch].data(), frame[ch].data() + size, ringAt (ch, frameIndex));
        for (int first = 1, band = 0; first < half; first += width, ++band)
        {
            if (drawAt (map * 2, (uint64_t) band) >= amount)
                continue;
            int back = 1 + (int) (drawAt (map * 2 + 1, (uint64_t) band) * (float) reach);
            back = (int) jmin ((int64_t) back, frameIndex); // only what was recorded since the start
            const int count = 2 * jmin (width, half - first);
            for (int ch = 0; ch < 2; ++ch)
            {
                const float* past = ringAt (ch, frameIndex - back) + 2 * first;
                std::copy (past, past + count, out[ch].data() + 2 * first);
            }
        }
    }

    // ---- Spread: a: width 0..1, b: how many times the image swings across the spectrum, c: its motion in Hz,
    //      d: decorrelation 0..1 ----
    void spreadFrame()
    {
        const float width = jlimit (0.0f, 1.0f, settings.a);
        const float swings = settings.b;
        const float decor = jlimit (0.0f, 1.0f, settings.d);
        spreadPhase += settings.c * (float) hop / (float) sr;
        spreadPhase -= std::floor (spreadPhase);
        const float binHz = (float) sr / (float) size;
        const float low = 150.0f; // the bass stays in the middle
        const float span = std::log ((float) sr * 0.5f / low);
        for (int k = 1; k < half; ++k)
        {
            const float hz = (float) k * binHz;
            if (hz <= low)
                continue;
            const float x = std::log (hz / low) / span;
            float c, s;
            phasor (x * swings * 0.5f + spreadPhase, c, s);
            const float pan = width * s * jmin (1.0f, (hz - low) / low);
            const float gain[2] { std::sqrt (jmax (0.0f, 1.0f - pan)), std::sqrt (jmax (0.0f, 1.0f + pan)) };
            phasor (0.25f * decor * offsets[(size_t) k], c, s);
            for (int ch = 0; ch < 2; ++ch)
            {
                const float t = ch == 0 ? s : -s;
                const float re = frame[ch][(size_t) (2 * k)], im = frame[ch][(size_t) (2 * k + 1)];
                out[ch][(size_t) (2 * k)] = gain[ch] * (re * c - im * t);
                out[ch][(size_t) (2 * k + 1)] = gain[ch] * (re * t + im * c);
            }
        }
    }

    // The spectrum `from`, each peak's region moved to (bin * ratio + shift) as one, into `to`
    void movePeaks (const float* fromL, const float* fromR, float* toL, float* toR, float ratio, float shiftBins)
    {
        findPeaks (fromL, fromR);
        std::fill (toL + 2, toL + size, 0.0f);
        std::fill (toR + 2, toR + size, 0.0f);
        int move = 0;
        float c = 1.0f, s = 0.0f, turn = 0.0f;
        for (int k = 1, peak = -1; k < half; ++k)
        {
            if (peakOf[(size_t) k] != peak)
            {
                peak = peakOf[(size_t) k];
                // the peak's place between bins (a parabola through the log powers)
                float at = (float) peak;
                if (peak > 1 && peak < half - 1)
                {
                    const float a = std::log (power[(size_t) (peak - 1)] + 1.0e-20f), b = std::log (power[(size_t) peak] + 1.0e-20f),
                                d = std::log (power[(size_t) (peak + 1)] + 1.0e-20f);
                    const float bend = a - 2.0f * b + d;
                    if (bend < -1.0e-6f)
                        at += jlimit (-0.5f, 0.5f, 0.5f * (a - d) / bend);
                }
                const float delta = at * (ratio - 1.0f) + shiftBins;
                move = roundToInt (delta);
                turn = theta[(size_t) peak] + delta * 0.25f; // a hop is a quarter of the frame
                turn -= std::floor (turn);
                phasor (turn, c, s);
            }
            thetaNext[(size_t) k] = turn;
            const int j = k + move;
            if (j < 1 || j >= half)
                continue;
            toL[2 * j] += fromL[2 * k] * c - fromL[2 * k + 1] * s;
            toL[2 * j + 1] += fromL[2 * k] * s + fromL[2 * k + 1] * c;
            toR[2 * j] += fromR[2 * k] * c - fromR[2 * k + 1] * s;
            toR[2 * j + 1] += fromR[2 * k] * s + fromR[2 * k + 1] * c;
        }
        theta.swap (thetaNext);
    }

    // ---- Twist: a: shift in Hz, b: stretch (every frequency times b) ----
    void twistFrame()
    {
        movePeaks (frame[0].data(), frame[1].data(), out[0].data(), out[1].data(), settings.b, settings.a * (float) size / (float) sr);
        out[0][0] = out[0][1] = out[1][0] = out[1][1] = 0.0f;
    }

    // ---- Cascade: a: the echo time in samples, b: the frequency ratio of each repeat, c: feedback 0..1,
    //      d: how much later the highs come (0..1: up to twice the time) ----
    void cascadeFrame()
    {
        const float time = settings.a / (float) hop;
        const float sweep = jlimit (0.0f, 1.0f, settings.d);
        const float feedback = jlimit (0.0f, 0.95f, settings.c);
        float* l = held[0].data();
        float* r = held[1].data();
        const float perOctave = 1.0f / std::log ((float) half);
        for (int k = 1; k < half; ++k)
        {
            const float x = k < 2 ? 0.0f : std::log ((float) k) * perOctave;
            const int back = jlimit (1, maxFrames - 1, roundToInt (time * (1.0f + sweep * x)));
            const bool there = back <= frameIndex; // only what was recorded since the start
            for (int ch = 0; ch < 2; ++ch)
            {
                float* t = ch == 0 ? l : r;
                const float* past = there ? ringAt (ch, frameIndex - back) : nullptr;
                t[2 * k] = past != nullptr ? past[2 * k] : 0.0f;
                t[2 * k + 1] = past != nullptr ? past[2 * k + 1] : 0.0f;
            }
        }
        movePeaks (l, r, old[0].data(), old[1].data(), settings.b, 0.0f);
        // where two moved regions fall on each other they add: a repeat never gets louder than what it repeats
        float before = 0.0f, after = 0.0f;
        for (int ch = 0; ch < 2; ++ch)
            for (int i = 2; i < size; ++i)
            {
                before += held[ch][(size_t) i] * held[ch][(size_t) i];
                after += old[ch][(size_t) i] * old[ch][(size_t) i];
            }
        const float fed = after > before && after > 0.0f ? feedback * std::sqrt (before / after) : feedback;
        for (int ch = 0; ch < 2; ++ch)
        {
            const float* echo = old[ch].data();
            float* now = ringAt (ch, frameIndex);
            for (int i = 2; i < size; ++i)
                now[i] = out[ch][(size_t) i] = frame[ch][(size_t) i] + fed * echo[i];
        }
    }

    // ---- Corrupt: a: coarseness 0..1, b: holes 0..1, c: lost packets 0..1, d: samples in a packet ----
    // ln of a positive normal float, to about 1e-9 (the exponent from the bits, the mantissa by an odd series)
    static float fastLn (float x)
    {
        uint32_t bits;
        std::memcpy (&bits, &x, sizeof bits);
        int e = (int) (bits >> 23) - 127;
        bits = (bits & 0x007fffffu) | 0x3f800000u;
        float m;
        std::memcpy (&m, &bits, sizeof m);
        if (m > 1.41421356f)
        {
            m *= 0.5f;
            ++e;
        }
        const float t = (m - 1.0f) / (m + 1.0f), t2 = t * t;
        return (float) e * 0.69314718f + 2.0f * t * (1.0f + t2 * (1.0f / 3.0f + t2 * (0.2f + t2 * (1.0f / 7.0f + t2 * (1.0f / 9.0f)))));
    }

    // e^x for |x| <= 2: the Taylor series of x/2, squared
    static float fastExp (float x)
    {
        const float h = 0.5f * x;
        const float y = 1.0f + h * (1.0f + h * (0.5f + h * (1.0f / 6.0f + h * (1.0f / 24.0f + h * (1.0f / 120.0f + h * (1.0f / 720.0f + h * (1.0f / 5040.0f + h * (1.0f / 40320.0f))))))));
        return y * y;
    }

    void corruptFrame()
    {
        const float crush = jlimit (0.0f, 1.0f, settings.a);
        const float holes = jlimit (0.0f, 1.0f, settings.b);
        const float loss = jlimit (0.0f, 1.0f, settings.c);
        const int every = jmax (4, roundToInt (settings.d / (float) hop));
        const uint64_t packet = (uint64_t) (frameIndex / every);

        if (packet > 0 && drawAt (1000, packet) < loss)
        {
            // the packet is lost: the last frame heard carries on
            for (int ch = 0; ch < 2; ++ch)
            {
                float* h = held[ch].data();
                for (int k = 1; k < half; ++k)
                {
                    const float re = h[2 * k], im = h[2 * k + 1];
                    const int quarter = k & 3; // a hop on: a quarter turn per bin number
                    h[2 * k] = quarter == 0 ? re : quarter == 1 ? -im : quarter == 2 ? -re : im;
                    h[2 * k + 1] = quarter == 0 ? im : quarter == 1 ? re : quarter == 2 ? -im : -re;
                }
                std::copy (held[ch].begin() + 2, held[ch].end(), out[ch].data() + 2);
                out[ch][0] = out[ch][1] = 0.0f;
            }
            return;
        }

        float loudest = 0.0f;
        for (int k = 1; k < half; ++k)
        {
            float p = 0.0f;
            for (int ch = 0; ch < 2; ++ch)
                p += frame[ch][(size_t) (2 * k)] * frame[ch][(size_t) (2 * k)] + frame[ch][(size_t) (2 * k + 1)] * frame[ch][(size_t) (2 * k + 1)];
            power[(size_t) k] = p;
            loudest = jmax (loudest, p);
        }
        // what is quieter than this goes, as a coder would drop it (-60 dB to -18 dB under the loudest bin)
        const float floor = holes > 0.0f ? loudest * std::pow (10.0f, -6.0f + 4.2f * holes) : 0.0f;
        const float step = crush * 24.0f * 0.11513f; // up to 24 dB, in nepers
        float before = 0.0f, after = 0.0f; // the energy kept, before and after the rounding
        for (int first = 1, band = 0; first < half; first += 4, ++band)
        {
            const bool gone = drawAt (packet * 2 + 2001, (uint64_t) band) < 0.4f * holes;
            for (int k = first; k < jmin (half, first + 4); ++k)
                for (int ch = 0; ch < 2; ++ch)
                {
                    float* o = out[ch].data() + 2 * k;
                    float g = gone || power[(size_t) k] < floor ? 0.0f : 1.0f;
                    if (g > 0.0f && step > 0.01f)
                    {
                        const float pw = o[0] * o[0] + o[1] * o[1];
                        if (pw > 1.0e-18f) // m > 1e-9: the level rounded in nepers, from the power's log (no sqrt, log, exp or divide per bin)
                        {
                            const float lnp = fastLn (pw);
                            g = fastExp (std::floor (0.5f * lnp / step + 0.5f) * step - 0.5f * lnp);
                        }
                        before += pw;
                        after += g * g * pw;
                    }
                    o[0] *= g;
                    o[1] *= g;
                }
        }
        // rounding up must not make the sound louder
        const float level = after > before ? std::sqrt (before / after) : 1.0f;
        for (int ch = 0; ch < 2; ++ch)
        {
            if (level < 1.0f)
                for (int i = 2; i < size; ++i)
                    out[ch][(size_t) i] *= level;
            std::copy (out[ch].data(), out[ch].data() + size, held[ch].begin());
        }
    }

    std::unique_ptr<bidoo::dsp::Fft> fft;
    bidoo::dsp::AlignedBuffer<float> work, frame[2], out[2];
    std::vector<float> window, input[2], output[2], prev[2], held[2], old[2], ring[2];
    std::vector<float> power, magnitude, rotRe, rotIm, phRe, phIm, oldRotRe, oldRotIm, oldPhRe, oldPhIm, theta, thetaNext, offsets;
    std::vector<int> peakOf;
    float sine[kTable + 1] {};
    Params settings;
    Kind kind = Kind::Freeze;
    double sr = 44100.0;
    int size = 1024, hop = 256, half = 512, maxFrames = 2;
    static constexpr int kJobs = 8;
    Job jobs[kJobs];
    int head = 0, queued = 0, pacing = 0, credit = 0;
    int64_t readAbs = 0, ffts = 0;
    int writePos = 0, sinceFrame = 0, seed = 0;
    int64_t frameIndex = 0, lastCapture = -1;
    float spreadPhase = 0.0f;
    uint32_t rng = 1;
    bool startDue = true, stale = false, firstCapture = true;
};
} // namespace bidoo::dsp::glitch
