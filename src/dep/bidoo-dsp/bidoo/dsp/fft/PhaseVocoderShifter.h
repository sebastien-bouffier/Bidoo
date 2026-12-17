#pragma once

// PhaseVocoderShifter: a pitch shifter for dense, polyphonic sound (a reverb tail, pads, a shimmer's
// feedback), by a phase vocoder with identity phase locking (Laroche & Dolson, "Improved phase vocoder
// time-scale modification of audio", 1999, written from the paper). Each frame's spectral peaks move to
// ratio x their frequency, their phase advanced at the new frequency; the bins around a peak keep their
// phase offset to it (times the ratio), so a partial's bins stay coherent and don't beat.
// Frames of 8192 samples at 44.1 / 48 kHz (16384 above 64 kHz: the same resolution in hertz), 8 x overlap.
// Measured on an octave up (repos\reverb-bench\shifters\shootout.py): the energy off the shifted partials is
// -41 dB on a pad chord and -21 dB on 30 random sines, against -10 / -8 dB for GranularPitchShifter and
// -8.5 / -14 dB for Prism's splice shifter; no splice roughness. The cost: a latency of one frame plus half a hop (180 ms)
// and transients smeared over a frame. For shimmers and pads; for drums, voices or a delay's head use
// GranularPitchShifter, PsolaStream or PitchHeads. Mono: one per channel. prepare() allocates; process() does
// not (two FFTs every hop, 1024 samples at 48 kHz, spread over half a hop in 27 steps: no call does more than one FFT).
// Out of memory in prepare(): nothing kept and isPrepared () false (no exception leaves it); process() and
// reset() are then the owner's to skip (Prism: no shimmer, decided once per block), as before any prepare().

#include "Fft.h"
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
            allocate (sampleRate);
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
            std::fill (outPhase.begin(), outPhase.end(), 0.0);
            used = false;
        }
        writePos = 0;
        readPos = 0;
        count = (int) (stagger * (float) hop);
        step = kSteps; // no frame in flight
    }

    // Where this shifter's frame grid sits inside the hop, 0..1 (set before prepare () or reset ()). Two shifters
    // on one stereo pair use 0 and 0.5: their frame work never falls in the same sample. Time is not moved
    // (the latency is the same for every offset); only the analysis grid is.
    void setStagger (float fractionOfHop) { stagger = std::clamp (fractionOfHop, 0.0f, 0.99f); }

    void setRatio (float r) { ratio = std::clamp (r, 0.25f, 4.0f); }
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
        outPhase.assign ((size_t) bins_, 0.0);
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
        std::vector<double>().swap (outPhase);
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

    // the peaks: local maxima over two bins each side, above -80 dB of the loudest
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
    }

    // the peaks' regions, in order (a peak's phase may feed a later one when two land on one bin). A chunk takes an
    // eighth of the bins (not of the peaks: one peak's region can be the whole spectrum); a peak's phase advances in
    // the chunk its region starts in, so the order is the one a single pass would have
    void synthesise (int chunk)
    {
        if (chunk == 0)
            peakCursor = 0;
        const int b0 = (int) ((long long) chunk * bins_ / kChunks), b1 = (int) ((long long) (chunk + 1) * bins_ / kChunks);
        while (peakCursor < numPeaks)
        {
            const int i = peakCursor, p = peaks[(size_t) i];
            const int lo = i == 0 ? 0 : (peaks[(size_t) (i - 1)] + p) / 2;
            const int hi = i == numPeaks - 1 ? bins_ : (p + peaks[(size_t) (i + 1)]) / 2;
            if (lo >= b1)
                break; // starts in a later chunk
            const int q = (int) std::lround (p * frameRatio);
            if (q >= bins_)
            {
                peakCursor = numPeaks; // later peaks land higher still
                break;
            }
            if (lo >= b0)
                outPhase[(size_t) q] = std::fmod (outPhase[(size_t) q] + (double) frameRatio * advance[(size_t) p], 2.0 * kPi);
            for (int b = std::max (lo, b0); b < std::min (hi, b1); ++b)
            {
                const int t = (int) std::lround (b * frameRatio);
                if (t >= bins_)
                    break;
                const double a = outPhase[(size_t) q] + (double) frameRatio * ((double) phase[(size_t) b] - phase[(size_t) p]);
                outRe[(size_t) t] += mag[(size_t) b] * (float) std::cos (a);
                outIm[(size_t) t] += mag[(size_t) b] * (float) std::sin (a);
            }
            if (hi > b1)
                break; // its region goes on in the next chunk
            ++peakCursor;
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
    int step = kSteps, numPeaks = 0, peakCursor = 0, outBase = 0;
    float ratio = 2.0f, frameRatio = 2.0f, outScale = 1.0f, maxMag = 0.0f, stagger = 0.0f;
    std::unique_ptr<Fft> fft;
    std::vector<float> window, input, output, frame, mag, phase, lastPhase, advance, outRe, outIm;
    std::vector<double> outPhase;
    std::vector<int> peaks;
};
} // namespace bidoo::dsp
