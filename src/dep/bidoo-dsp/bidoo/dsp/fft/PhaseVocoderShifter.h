#pragma once

// PhaseVocoderShifter: a pitch shifter for dense, polyphonic sound (a reverb tail, pads, a shimmer's
// feedback), by a phase vocoder with partial tracking. Each frame's spectral peaks are the partials: a peak's
// frequency is read from its phase advance over a hop, the partial is matched to the nearest one of the frame
// before (a track), and its output phase goes on from that track's, advanced at ratio x its frequency, so a glide
// or a vibrato moves a partial from bin to bin without a jump (Laroche & Dolson's identity phase locking, 1999,
// kept the phase by the bin the partial lands on: a partial changing bin changed phase; written from the paper).
// The partial is then written as the Hann window's own main lobe (and the first side lobes) at the exact shifted
// frequency, at the peak's amplitude: a partial keeps its level at any ratio (a bin-to-bin mapping sampled the lobe
// at the ratio's stride: up to -7 dB at some ratios, -4 dB at an octave) and its bins stay coherent, no beating.
// Frames of 8192 samples at 44.1 / 48 kHz (16384 above 64 kHz: the same resolution in hertz), 8 x overlap.
// Measured on an octave up (repos\reverb-bench\shifters\shootout.py): the energy off the shifted partials is
// -41 dB on a pad chord and -21 dB on 30 random sines, against -10 / -8 dB for GranularPitchShifter and
// -8.5 / -14 dB for Prism's splice shifter; no splice roughness. The cost: a latency of one frame plus half a hop
// (180 ms) and transients smeared over a frame. For shimmers and pads; for drums, voices or a delay's head use
// GranularPitchShifter, PsolaStream or PitchHeads. Mono: one per channel. prepare() allocates; process() does
// not (two FFTs every hop, 1024 samples at 48 kHz, spread over half a hop in 27 steps: no call does more than one FFT).
// Out of memory in prepare(): nothing kept and isPrepared () false (no exception leaves it); process() and
// reset() are then the owner's to skip (Prism: no shimmer, decided once per block), as before any prepare().

#include "Fft.h"
#include "bidoo/dsp/core/SampleRate.h"
#include "../core/IsFinite.h"
#include <algorithm>
#include <cmath>
#include <memory>
#include <new>
#include <vector>

namespace bidoo::dsp
{
class PhaseVocoderShifter
{
public:
    void prepare (double sampleRate)
    {
        try
        {
            allocate (bidoo::dsp::safeSampleRate (sampleRate)); // (F-1096)
        }
        catch (const std::bad_alloc&)
        {
            release();
        }
    }

    bool isPrepared() const noexcept { return fft != nullptr; }

    void reset()
    {
        if (used) // a shifter never run since its last reset holds nothing: no fill (F-659)
        {
            std::fill (input.begin(), input.end(), 0.0f);
            std::fill (output.begin(), output.end(), 0.0f);
            std::fill (lastPhase.begin(), lastPhase.end(), 0.0f);
            used = false;
        }
        writePos = 0;
        readPos = 0;
        numPrev = 0; // no partial to go on from
        count = (int) (stagger * (float) hop);
        step = kSteps; // no frame in flight
    }

    // Where this shifter's frame grid sits inside the hop, 0..1 (set before prepare () or reset ()). Two shifters
    // on one stereo pair use 0 and 0.5: their frame work never falls in the same sample. Time is not moved
    // (the latency is the same for every offset); only the analysis grid is.
    void setStagger (float fractionOfHop)
    {
        if (isFiniteFast (fractionOfHop)) // NaN passes std::clamp; (int) of it in reset() is undefined
            stagger = std::clamp (fractionOfHop, 0.0f, 0.99f);
    }

    // A NaN or infinite ratio (or shift) is ignored: it would stay in the synthesis phases.
    void setRatio (float r)
    {
        if (isFiniteFast (r))
            ratio = std::clamp (r, 0.25f, 4.0f);
    }
    void setSemitones (float semitones) { setRatio (std::pow (2.0f, semitones / 12.0f)); }

    // samples between an input and its shifted output: one frame, plus the half hop the frame's work is
    // spread over
    int latency() const { return n + span; }

    // only while isPrepared (). A frame (window, forward FFT, bins, peaks, synthesis, inverse FFT, overlap-add)
    // is cut into kSteps steps, one per call, spread over the half hop that follows the frame's last input:
    // no call carries more than one FFT or an eighth of the bins. Its output is read from half a hop later.
    float process (float x)
    {
        used = true;
        input[(size_t) writePos] = x;
        writePos = (writePos + 1) & (n - 1);
        const float y = output[(size_t) readPos];
        output[(size_t) readPos] = 0.0f; // overlap-add adds to a clean slot
        readPos = (readPos + 1) & (2 * n - 1);
        if (++count == hop)
        {
            count = 0;
            step = 0;
            frameRatio = ratio;
            outBase = (readPos + span) & (2 * n - 1); // where the frame's first output sample is read
        }
        if (step < kSteps && count == (int) ((long long) step * span / kSteps))
        {
            runStep (step++);
            ++stepCount;
        }
        return y;
    }

    // steps run so far (a test's proof, without a clock, that no call does two, and that two shifters half a hop
    // apart never step in the same call)
    unsigned long long stepsRun() const noexcept { return stepCount; }
    static constexpr int stepsPerFrame() { return kSteps; }

private:
    static constexpr double kPi = 3.14159265358979323846;
    static constexpr int kChunks = 8;
    static constexpr int kSteps = 1 + kChunks + 1 + kChunks + 1 + kChunks;

    void allocate (double sampleRate)
    {
        release(); // a failure part way leaves nothing of the last rate either
        const int order = sampleRate > 64000.0 ? 14 : 13;
        n = 1 << order;
        hop = n / 8;
        span = hop / 2;
        bins_ = n / 2 + 1;
        window.resize ((size_t) n);
        double sumSq = 0.0;
        for (int i = 0; i < n; ++i)
        {
            window[(size_t) i] = (float) (0.5 - 0.5 * std::cos (2.0 * kPi * i / n));
            sumSq += (double) window[(size_t) i] * window[(size_t) i];
        }
        outScale = (float) (hop / sumSq); // the windowed overlap-add sums to one
        input.assign ((size_t) n, 0.0f);
        output.assign ((size_t) (2 * n), 0.0f); // ring: a frame's overlap-add lands ahead of the read position
        frame.assign ((size_t) (2 * n), 0.0f);
        mag.assign ((size_t) bins_, 0.0f);
        phase.assign ((size_t) bins_, 0.0f);
        lastPhase.assign ((size_t) bins_, 0.0f);
        advance.assign ((size_t) bins_, 0.0f);
        for (auto* v : { &trFb, &trTb, &trAcc, &prFb, &prTb, &prAcc })
            v->assign ((size_t) bins_, 0.0);
        prUsed.assign ((size_t) bins_, 0);
        outRe.assign ((size_t) bins_, 0.0f);
        outIm.assign ((size_t) bins_, 0.0f);
        peaks.assign ((size_t) bins_, 0);
        fft = std::make_unique<Fft> (order); // last: isPrepared () only once everything is there
        reset();
    }

    void release() noexcept
    {
        fft.reset();
        for (auto* v : { &window, &input, &output, &frame, &mag, &phase, &lastPhase, &advance, &outRe, &outIm })
            std::vector<float>().swap (*v);
        for (auto* v : { &trFb, &trTb, &trAcc, &prFb, &prTb, &prAcc })
            std::vector<double>().swap (*v);
        std::vector<unsigned char>().swap (prUsed);
        std::vector<int>().swap (peaks);
    }

    void runStep (int j)
    {
        if (j == 0)
            analyse();
        else if (j <= kChunks)
            bins (j - 1);
        else if (j == kChunks + 1)
            findPeaks();
        else if (j <= 2 * kChunks + 1)
            synthesise (j - kChunks - 2);
        else if (j == 2 * kChunks + 2)
            inverse();
        else
            overlapAdd (j - 2 * kChunks - 3);
    }

    // the last n inputs, oldest first, windowed, to the spectrum
    void analyse()
    {
        for (int i = 0; i < n; ++i)
            frame[(size_t) i] = input[(size_t) ((writePos + i) & (n - 1))] * window[(size_t) i];
        fft->performRealOnlyForwardTransform (frame.data(), true);
        maxMag = 0.0f;
    }

    void bins (int chunk)
    {
        const double hopPhase = 2.0 * kPi * hop / n;
        for (int k = chunk * bins_ / kChunks; k < (chunk + 1) * bins_ / kChunks; ++k)
        {
            const float re = frame[(size_t) (2 * k)], im = frame[(size_t) (2 * k + 1)];
            const float m = std::sqrt (re * re + im * im);
            const float ph = std::atan2 (im, re);
            mag[(size_t) k] = m;
            maxMag = std::max (maxMag, m);
            // the bin's true phase advance over a hop: the expected one plus the wrapped deviation
            const double expected = hopPhase * k;
            double dev = (double) ph - lastPhase[(size_t) k] - expected;
            dev -= 2.0 * kPi * std::floor ((dev + kPi) / (2.0 * kPi));
            advance[(size_t) k] = (float) (expected + dev);
            lastPhase[(size_t) k] = ph;
            phase[(size_t) k] = ph;
        }
    }

    // the Hann window's spectrum at x bins from the partial, x/(1 - x^2) of the sinc, 1 at the centre, 1/2 a bin away
    static double lobe (double s, double x) // s = sin (pi x)
    {
        if (std::abs (x) < 1.0e-6)
            return 1.0;
        const double d = 1.0 - x * x;
        if (std::abs (d) < 1.0e-6)
            return 0.5;
        return s / (kPi * x * d);
    }

    // the peaks: local maxima over two bins each side, above -80 dB of the loudest. Each is a partial: its frequency
    // (in bins) from its phase advance, its track (the nearest partial of the frame before, within two bins) and
    // the output phase it goes on from
    void findPeaks()
    {
        numPeaks = 0;
        const float floor = maxMag * 1.0e-4f;
        for (int k = 2; k < bins_ - 2; ++k)
        {
            const float m = mag[(size_t) k];
            if (m > floor && m > mag[(size_t) (k - 1)] && m > mag[(size_t) (k - 2)] && m >= mag[(size_t) (k + 1)] && m >= mag[(size_t) (k + 2)])
                peaks[(size_t) numPeaks++] = k;
        }
        std::fill (outRe.begin(), outRe.end(), 0.0f);
        std::fill (outIm.begin(), outIm.end(), 0.0f);

        const double hopPhase = 2.0 * kPi * hop / n, tol = 2.0;
        std::fill (prUsed.begin(), prUsed.begin() + numPrev, (unsigned char) 0);
        int j = 0, kept = 0;
        for (int i = 0; i < numPeaks; ++i)
        {
            const int p = peaks[(size_t) i];
            const double fb = std::clamp ((double) advance[(size_t) p] / hopPhase, (double) p - 1.0, (double) p + 1.0);
            if (! (fb == fb))
                continue; // a non-finite input left no frequency: no partial
            while (j < numPrev && prFb[(size_t) j] < fb - tol)
                ++j;
            int best = -1;
            double bd = tol;
            for (int c = j; c < numPrev && prFb[(size_t) c] <= fb + tol; ++c)
                if (prUsed[(size_t) c] == 0 && std::abs (prFb[(size_t) c] - fb) < bd)
                {
                    bd = std::abs (prFb[(size_t) c] - fb);
                    best = c;
                }
            const double tb = (double) frameRatio * fb;
            if (tb >= (double) (bins_ - 4))
                break; // this one and the higher ones land above Nyquist
            double acc;
            if (best >= 0)
            {
                prUsed[(size_t) best] = 1;
                acc = prAcc[(size_t) best] + hopPhase * tb; // the partial's phase at the frame's centre, advanced over a hop
            }
            else // a new partial: the phase it has in the input (a bin's phase is the centre's, less pi x the bin)
                acc = (double) phase[(size_t) p] + kPi * (double) p;
            acc = std::fmod (acc, 2.0 * kPi);
            peaks[(size_t) kept] = p;
            trFb[(size_t) kept] = fb;
            trTb[(size_t) kept] = tb;
            trAcc[(size_t) kept] = acc;
            ++kept;
        }
        numPeaks = kept;
        std::swap (trFb, prFb);
        std::swap (trTb, prTb);
        std::swap (trAcc, prAcc);
        numPrev = numPeaks; // the tracks of this frame (now in pr*) are read by synthesise () below, and by the next frame
    }

    // the partials, a chunk of them at a time: each one's lobe at ratio x its frequency, at its peak's amplitude, at
    // its track's phase
    void synthesise (int chunk)
    {
        const int i0 = (int) ((long long) chunk * numPeaks / kChunks), i1 = (int) ((long long) (chunk + 1) * numPeaks / kChunks);
        for (int i = i0; i < i1; ++i)
        {
            const int p = peaks[(size_t) i];
            const double x = prFb[(size_t) i] - (double) p;
            const double wa = lobe (std::sin (kPi * x), x); // 1/2 .. 1: the peak's share of the partial's amplitude
            const double tb = prTb[(size_t) i];
            const int t0 = (int) std::floor (tb);
            const double x0 = tb - (double) t0, sx = std::sin (kPi * x0);
            const double ph = prAcc[(size_t) i] - kPi * (double) t0; // the centre's phase, less pi x the bin (the lobe's start phase and its own turn together)
            const double gain = (double) mag[(size_t) p] / wa;
            const double gr = gain * std::cos (ph), gi = gain * std::sin (ph);
            for (int t = std::max (t0 - 2, 1); t <= std::min (t0 + 3, bins_ - 2); ++t)
            {
                const int k = t0 - t; // the lobe alternates in sign from one bin to the next
                const double xt = x0 + (double) k;
                const double w = lobe ((k & 1) != 0 ? -sx : sx, xt) * ((k & 1) != 0 ? -1.0 : 1.0);
                outRe[(size_t) t] += (float) (gr * w);
                outIm[(size_t) t] += (float) (gi * w);
            }
        }
    }

    void inverse()
    {
        for (int k = 0; k < bins_; ++k)
        {
            frame[(size_t) (2 * k)] = outRe[(size_t) k];
            frame[(size_t) (2 * k + 1)] = outIm[(size_t) k];
        }
        frame[1] = 0.0f; // DC and Nyquist are real
        frame[(size_t) (2 * (bins_ - 1) + 1)] = 0.0f;
        fft->performRealOnlyInverseTransform (frame.data());
    }

    void overlapAdd (int chunk)
    {
        for (int i = chunk * n / kChunks; i < (chunk + 1) * n / kChunks; ++i)
            output[(size_t) ((outBase + i) & (2 * n - 1))] += frame[(size_t) i] * window[(size_t) i] * outScale;
    }

    int n = 8192, hop = 1024, span = 512, bins_ = 4097, writePos = 0, readPos = 0, count = 0;
    unsigned long long stepCount = 0;
    bool used = false; // process () ran since the last reset ()
    int step = kSteps, numPeaks = 0, numPrev = 0, outBase = 0;
    float ratio = 2.0f, frameRatio = 2.0f, outScale = 1.0f, maxMag = 0.0f, stagger = 0.0f;
    std::unique_ptr<Fft> fft;
    std::vector<float> window, input, output, frame, mag, phase, lastPhase, advance, outRe, outIm;
    std::vector<double> trFb, trTb, trAcc, prFb, prTb, prAcc; // partials of this frame (building) and of the frame before / this one (read)
    std::vector<unsigned char> prUsed;
    std::vector<int> peaks;
};
} // namespace bidoo::dsp
