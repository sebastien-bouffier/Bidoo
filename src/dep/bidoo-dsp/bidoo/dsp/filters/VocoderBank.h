// VocoderBank (F-1940): the channel vocoder of Tchatche (Mangle's Vocoder and cOPIA move to it later): a voice
// (the modulator) is split into 8 to 80 bands, each band's envelope sets the level of the same band of a carrier,
// and the carrier's bands add back up. Zero latency at every rate.
//
// The bank is laid out so its sum is flat: white noise at both inputs comes out white within +-1 dB between the
// first and the last band, at every band count and slope (tests/VocoderBankTests.cpp). The bands add coherently
// (the envelopes move slowly), so it is the complex sum of the band responses that must be flat, not their power
// sum: 6 dB/oct is one band-pass biquad (neighbours 90 degrees apart where they cross), 12 dB/oct that biquad
// squared with every other band inverted (as a Linkwitz-Riley crossover: -6 dB and in phase where they cross),
// 24 dB/oct a 4th-order Butterworth band-pass squared (in phase where they cross). Each slope has its own band
// width at Width 1 (kWidth: the flattest), and the first and last bands' weights are solved at design time so the
// sum is 0 dB at every band centre (a few Jacobi passes on the bank's own response).
//
// Every band is a cascade of TPT state-variable sections (Zavalishin; smooth under coefficient changes). The voice
// goes once through a Hilbert pair (two allpass chains 90 degrees apart, HilbertPair) and each analysis band runs on
// both outputs: its envelope is the magnitude of the band's analytic signal, with no ripple at twice the band
// frequency and, on noise, Rayleigh at any band shape, so the calibration below is exact. The pair delays the
// envelopes, not the sound: 0.4 ms at 1 kHz, 4 ms at 100 Hz (less than the bands' own ring time).
//
// Envelopes are in spectral density units, those of 48 kHz at every rate: a white voice of RMS v at 48 kHz gives every
// band the envelope v, whatever its width (kRef: a white voice at -20 dBFS RMS leaves the carrier at its own level), and
// a sound gives the same envelopes, so the bank the same level, at any rate (white noise of RMS v at 96 kHz, half of it
// above 24 kHz: v / sqrt 2).
//
// Carrier whitening (0 .. 1) divides each band of the carrier by its own level, measured the same way (density
// units, a 20 ms follower slower in the low bands), relative to the carrier's overall level: the gain is
// (overall / band)^amount, within +-24 dB, so a dark or bright carrier takes the voice's spectral shape and keeps its
// overall level; the gains move once per chunk of 64 samples and glide per sample.
//
// The unvoiced path (VocoderUnvoiced): a carrier has little energy where an "s" or a "t" lives, so a plain vocoder
// mumbles them. Three cues vote, per chunk, whether the voice is unvoiced: no pitch (PitchFollower), zero crossings
// as a frequency over 1.5 .. 4 kHz, the bands above 3 kHz against those under 1 kHz (-24 .. -8 dB, counted as far as
// the crossings pass 1.5 .. 1.75 kHz: a bright vowel's highs are as strong, its crossings are not); two of three at
// Sens 50 %. The crossfade glides to the vote per sample (Speed) and the carrier gives way to white noise at the
// carrier's own level (Noise; it goes through the same voice-driven bands, so it takes the sibilant's spectrum), and
// the voice's own highs above Direct HP are passed (Direct). A plosive's burst (HitDetector above 5 kHz) opens the
// crossfade at once for 4 ms, if the bands above 3 kHz outweigh those under 1 kHz. Silence stays voiced (no crossings, no band levels). In digital silence and on a
// steady vowel the path changes nothing (tests: 4 .. 10 kHz energy on a synthetic sibilant, the vowel unchanged).
//
// The ensemble (F-1943, delay/Ensemble.h): a VP-330 style chorus on the output, Off / I / II and Amount 0 .. 1; it
// widens a mono carrier. Off it costs nothing and changes nothing; on, it keeps the bank awake for its 13 ms tail.
// With it on, outL and outR must be distinct buffers.
//
// The output stage, in order: Spread (bands panned alternately), the gate, the ensemble, Mix (the dry voice, after the
// Input gain) and Level. Input, Mix, Level and Spread glide (two 10 ms one-poles); a layout change (band count, slope,
// Low, High, Width) on a playing bank crossfades from the old bands, their levels gliding to rest from where they
// stood, to the new ones over 20 ms (no click and no dip, F-2119; about one more bank of CPU while it lasts). The new layout is designed off
// the audio thread (F-2034): one design worker per module (BackgroundWorker), started with the first bank and joined
// with the last; process () asks it with an atomic store and a wake, no lock and no allocation, and copies the design
// in when it is made (setNonRealtime (true): designed in place, for offline renders). Both inputs are guarded: NaN and inf
// read as 0 and the rest is held within +-64, so a bad sample costs at most a click and the bank plays on.
//
// Denormals (F-2001): process() flushes them itself (ScopedNoDenormals, the caller's state back on return). A voice
// that stops after a loud note takes the Hilbert pair's fast stages below 1e-38 within 100 samples and its slow ones
// stall there (0.9987 times a tiny subnormal rounds back to itself), then the bands, the squares of the envelopes
// and, when the carrier stops too, the synthesis follow: without flush-to-zero every block of the tail ran 30 to 60
// times slower until the bank rests. Under flush-to-zero (every Bidoo host sets it) the sound is the same, bit for bit.
#pragma once

#include <bidoo/dsp/analysis/PitchFollower.h>
#include <bidoo/dsp/core/BackgroundWorker.h>
#include <bidoo/dsp/core/Denormals.h>
#include <bidoo/dsp/core/IdleGate.h>
#include <bidoo/dsp/core/Inline.h>
#include <bidoo/dsp/core/Math.h>
#include <bidoo/dsp/core/Random.h>
#include <bidoo/dsp/core/Simd.h>
#include <bidoo/dsp/delay/Ensemble.h>
#include <bidoo/dsp/dynamics/HitDetector.h>
#include <bidoo/dsp/filters/TptSvf.h>
#include <bidoo/dsp/synth/Noise.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <complex>
#include <initializer_list>
#include <cstdint>
#include <memory>
#include <mutex>
#include <vector>

namespace bidoo::dsp
{
enum class VocoderSlope : int
{
    dB6 = 0, // one biquad per band
    dB12 = 1, // two
    dB24 = 2, // four
};

struct VocoderLayout
{
    int bands = 20; // 8 .. 80
    double lowHz = 100.0; // centre of the first band
    double highHz = 10000.0; // centre of the last band
    double width = 1.0; // band width, 1 = the flat sum; 0.25 .. 4
    VocoderSlope slope = VocoderSlope::dB12;

    bool sameAs (const VocoderLayout& o) const
    {
        return bands == o.bands && lowHz == o.lowHz && highHz == o.highHz && width == o.width && slope == o.slope;
    }
};

// The unvoiced path: on an "s", "f", "ch" or a plosive the carrier (often a dark synth with nothing up there) gives
// way to noise through the same voice-driven bands (an "s" and a "ch" stay apart), and the voice's own highs pass.
struct VocoderUnvoiced
{
    double sens = 0.5; // 0 .. 1: how readily a sound counts as unvoiced
    double noiseDb = -6.0; // the noise replacing the carrier, against the carrier's own level; <= -96: off
    double directDb = -12.0; // the voice's highs passed on unvoiced sounds and plosives; <= -96: off
    double directHz = 5000.0; // their high-pass, 2 .. 10 kHz
    double speedMs = 8.0; // the crossfade's time, 1 .. 50 ms
};

// The band matrix: which voice band drives each carrier band (a permutation, so it costs a copy). Synthesis band j
// takes the voice band j - shift (none past the ends), mirrored when invert, then moved by the scramble: each band's
// place jitters by up to amount x bands (seeded) and the places are sorted again (0: none, 1: any order)
struct VocoderMatrix
{
    int shift = 0; // -8 .. +8 bands: the voice lands that many bands higher on the carrier
    bool invert = false; // the voice's lows drive the carrier's highs
    double scramble = 0.0; // 0 .. 1
    uint32_t seed = 1;

    bool sameAs (const VocoderMatrix& o) const
    {
        return shift == o.shift && invert == o.invert && scramble == o.scramble && seed == o.seed;
    }
    bool neutral() const { return shift == 0 && ! invert && scramble <= 0.0; }
};

namespace vocoder_detail
{
// One band-pass section in the prewarped domain (W = tan (pi f / fs)): centre w, quality q, peak gain 1
struct Section
{
    double w = 1.0, q = 1.0;
};

inline std::complex<double> sectionResponse (const Section& s, double W)
{
    const double b = s.w / s.q;
    return std::complex<double> (0.0, b * W) / std::complex<double> (s.w * s.w - W * W, b * W);
}

// A Hilbert pair: two chains of 2nd-order allpasses in z^-2 whose outputs stay 90 degrees apart within 0.07 degree
// from 0.0002 fs to 0.4998 fs (10 Hz .. 23.99 kHz at 48 kHz; the band follows the rate). Coefficients from Laurent
// de Soras's HIIR designer (PolyphaseIir2Designer::compute_coefs_spec_order_tbw, order 14, transition 0.0002;
// WTFPL, third_party/hiir-1.50): the even ones on the input, the odd ones on the input one sample late.
constexpr double kHilbertCoefs[14] = {
    0.085943281321761558, 0.2915128527715215, 0.51730207953437302, 0.69906994663551136,
    0.82257354920082526, 0.89879703621940266, 0.94336076867235541, 0.96864223102106772,
    0.98275203663701338, 0.9905639521959011, 0.99488409471282724, 0.99729741108283487,
    0.99869955608309713, 0.99961405302526984
};

struct HilbertPair
{
    static constexpr int kStages = 7;
    float x1[2][kStages] {}, x2[2][kStages] {}, y1[2][kStages] {}, y2[2][kStages] {};
    float late = 0.0f;

    void clear() { *this = HilbertPair(); }

    BIDOO_DSP_INLINE void process (float x, float& i, float& q)
    {
        i = chain (0, x);
        q = chain (1, late);
        late = x;
    }

private:
    // a - z^-2 over 1 - a z^-2 per stage: y = a (x + y[n-2]) - x[n-2]
    BIDOO_DSP_INLINE float chain (int path, float x)
    {
        for (int s = 0; s < kStages; ++s)
        {
            const float y = (float) kHilbertCoefs[2 * s + path] * (x + y2[path][s]) - x2[path][s];
            x2[path][s] = x1[path][s];
            x1[path][s] = x;
            y2[path][s] = y1[path][s];
            y1[path][s] = y;
            x = y;
        }
        return x;
    }
};

// band width factor at Width 1 per slope: the flattest coherent sum (checked from 8 to 80 bands)
constexpr double kWidth[3] = { 1.36, 1.65, 1.0 };

struct BandDesign
{
    Section sections[4];
    int count = 1;
    double w0 = 1.0; // prewarped centre
    double w1 = 1.0, w2 = 1.0; // prewarped edges
    double f1 = 1.0, f2 = 1.0; // edges in Hz
    double norm = 1.0; // 1 / |H (j w0)| of the cascade
    double noiseGain = 1.0; // the band's power gain for white noise at peak gain 1 (its share of 0 .. fs / 2)
};

// (1 / pi) times the integral over 0 .. pi of the band's |H|^2 at peak gain 1, exact for the warped bands near
// fs / 2: in W = tan (omega / 2), d omega = 2 dW / (1 + W^2), then in x = ln (W / W0) = c sinh t (points dense over
// the band, of log half width c, whatever its width; the trapezoid rule converges fast on it)
inline double bandNoiseGain (const BandDesign& d, double c)
{
    constexpr int kPoints = 160;
    c = std::max (1e-3, c);
    const double tMax = std::asinh (14.0 / c), dt = 2.0 * tMax / kPoints;
    double sum = 0.0;
    for (int i = 0; i <= kPoints; ++i)
    {
        const double t = -tMax + i * dt;
        const double W = d.w0 * std::exp (c * std::sinh (t));
        std::complex<double> h (d.norm, 0.0);
        for (int s = 0; s < d.count; ++s)
            h *= sectionResponse (d.sections[s], W);
        sum += (i == 0 || i == kPoints ? 0.5 : 1.0) * std::norm (h) * W / (1.0 + W * W) * c * std::cosh (t);
    }
    return sum * dt * 2.0 / kPi;
}

// The sections of one band between the edges centre * lo and centre * hi, at peak gain 1 (no noise gain: designBand
// adds it; the formant shift designs its synthesis bands with this alone, during a gesture)
inline BandDesign designShape (double centreHz, double lo, double hi, VocoderSlope slope, double sampleRate)
{
    BandDesign d;
    const double f1 = std::min (std::max (1.0, centreHz * lo), 0.46 * sampleRate);
    const double f2 = std::max (std::min (0.48 * sampleRate, centreHz * hi), f1 * 1.01);
    const double W1 = std::tan (kPi * f1 / sampleRate), W2 = std::tan (kPi * f2 / sampleRate);
    const double W0 = std::sqrt (W1 * W2), B = W2 - W1;
    d.w0 = W0;
    d.w1 = W1;
    d.w2 = W2;
    d.f1 = f1;
    d.f2 = f2;
    if (slope == VocoderSlope::dB24)
    {
        // 4th-order Butterworth band-pass (low-pass prototype poles e^(+-j 3 pi / 4)): two staggered sections
        const std::complex<double> p = std::polar (1.0, 0.75 * kPi);
        const std::complex<double> disc = std::sqrt (p * p * (B * B) - 4.0 * W0 * W0);
        std::complex<double> r1 = 0.5 * (p * B + disc), r2 = 0.5 * (p * B - disc);
        if (r1.imag() < 0.0)
            r1 = std::conj (r1);
        if (r2.imag() < 0.0)
            r2 = std::conj (r2);
        const Section a { std::abs (r1), std::abs (r1) / (-2.0 * r1.real()) };
        const Section b { std::abs (r2), std::abs (r2) / (-2.0 * r2.real()) };
        d.sections[0] = a;
        d.sections[1] = b;
        d.sections[2] = a;
        d.sections[3] = b;
        d.count = 4;
    }
    else
    {
        d.sections[0] = d.sections[1] = Section { W0, W0 / B };
        d.count = slope == VocoderSlope::dB6 ? 1 : 2;
    }
    std::complex<double> h0 (1.0, 0.0);
    for (int s = 0; s < d.count; ++s)
        h0 *= sectionResponse (d.sections[s], W0);
    d.norm = 1.0 / std::max (1e-12, std::abs (h0));
    return d;
}

// The sections of one band between the edges centre * ratio^(-+width kWidth / 2), and its noise gain
inline BandDesign designBand (double centreHz, double ratio, double width, VocoderSlope slope, double sampleRate)
{
    const double half = 0.5 * width * kWidth[(int) slope];
    BandDesign d = designShape (centreHz, std::pow (ratio, -half), std::pow (ratio, half), slope, sampleRate);
    d.noiseGain = bandNoiseGain (d, 0.5 * std::log (d.w2 / d.w1));
    return d;
}
} // namespace vocoder_detail

class VocoderBank
{
public:
    static constexpr int kMinBands = 8, kMaxBands = 80, kMaxSections = 4, kChunk = 64;
    static constexpr int kWeightPasses = 40;
    static constexpr float kRef = 0.1f; // a white voice of this RMS leaves the carrier at its own level
    // Under -80 dB of the reference an envelope lets go with a release of 10 ms at most (F-2031): what it still plays
    // there is 80 dB under the carrier, and the bank rests once every envelope is under -140 dB. A long release no
    // longer keeps the bank awake for the 140 dB of its decay (500 ms: about 21 s after the voice, now about 12 s;
    // 40 ms: 1.7 s, now 1.1 s). A change of slope, not of level: no step.
    static constexpr float kTailEnv = kRef * 1e-4f;
    static constexpr double kTailMs = 10.0;
    // the unvoiced detector: the lowest pitch followed, the highs-to-lows ramp of its third cue (F-2090), the level
    // (mean square) under which the pitch follower hears silence (-50 dBFS)
    static constexpr double kPitchMinHz = 70.0, kRatioFromDb = -24.0, kRatioToDb = -8.0, kQuietLevel = 1.0e-5;
    static constexpr double kDensityRate = 48000.0; // the rate whose white noise defines the density units

    // The band responses a design made on a bank's own thread works from (prepare (), reset (), offline: 205 KB, the
    // bands at every centre and halfway point) are shared by every bank of the module (F-2085): one buffer per thread
    // designing at that moment, up to kSlots, where each bank kept its own (1.6 MB in a Mangle). take () claims a free
    // one with an atomic exchange (no lock, no wait, no allocation) and gives nullptr when all are taken: that design
    // then works out the responses again at each pass (the same bits, about 10 times the time); give () hands it
    // back. The banks' constructors make them, one per bank up to kSlots, never the audio thread; the module keeps them.
    class DesignScratch
    {
    public:
        static constexpr int kSlots = 4;
        static constexpr size_t kSize = (size_t) (2 * kMaxBands * kMaxBands);

        std::complex<double>* take() noexcept
        {
            for (int k = 0; k < kSlots; ++k)
                if (std::complex<double>* p = ptr[k].load (std::memory_order_acquire))
                    if (! busy[k].exchange (true, std::memory_order_acquire))
                        return p;
            return nullptr;
        }

        void give (std::complex<double>* p) noexcept
        {
            for (int k = 0; k < kSlots; ++k)
                if (p != nullptr && ptr[k].load (std::memory_order_relaxed) == p)
                    busy[k].store (false, std::memory_order_release);
        }

        // the buffers made so far (never fewer than the banks alive, up to kSlots)
        int made() const noexcept { return count.load (std::memory_order_acquire); }

        // one more buffer while there are fewer than `banks` (the caller's lock held; not on the audio thread)
        void grow (int banks)
        {
            const int k = count.load (std::memory_order_relaxed);
            if (k >= kSlots || k >= banks)
                return;
            own[k] = std::make_unique<std::complex<double>[]> (kSize);
            ptr[k].store (own[k].get(), std::memory_order_release);
            count.store (k + 1, std::memory_order_release);
        }

    private:
        std::unique_ptr<std::complex<double>[]> own[kSlots];
        std::atomic<std::complex<double>*> ptr[kSlots] {};
        std::atomic<bool> busy[kSlots] {};
        std::atomic<int> count { 0 };
    };

    // the module's shared design scratch (F-2085)
    static DesignScratch& designScratch() { return DesignService::get().scratch; }

    VocoderBank() : job (std::make_unique<DesignJob>())
    {
        std::fill (levelTarget, levelTarget + kMaxBands, 1.0f);
        prepare (48000.0);
    }

    void prepare (double sampleRate)
    {
        rate = sampleRate > 0.0 && std::isfinite (sampleRate) ? sampleRate : 48000.0;
        shapeFollow = (float) (1.0 - std::exp (-1.0 / (0.010 * rate)));
        chunkFollow = (float) (1.0 - std::exp (-kChunk / (0.010 * rate)));
        fadeStep = (float) (1.0 / (0.010 * rate)); // a layout change's fade, 10 ms
        fadeHoldLength = (int) std::lround (0.010 * rate); // after 10 ms of the old bands alone
        fadeGlide = (float) std::exp (-1.0 / (0.0005 * rate)); // the levels' last slope comes to rest over 0.5 ms
        {
            const double pole = std::exp (-1.0 / (0.0005 * rate)); // the whitening gains' rounding, 0.5 ms
            double d = 1.0;
            for (int i = 0; i < kChunk; ++i)
                whitenDecay[i] = (float) (d *= pole);
            whitenLagRatio = (float) (pole / (1.0 - pole));
        }
        routeStep = 1.0 / (0.020 * rate);
        layout = clamped (layoutAsked); // the range asked for, within this rate's
        layoutWaiting = false;
        design (layout);
        setTimes (attackMs, releaseMs);
        pitch.prepare (rate, kPitchMinHz, 1000.0); // a speaking or singing voice
        hits.prepare (rate);
        hits.set (-40.0f, HitDetector::High, 40.0f); // a plosive's burst, above 5 kHz (a vowel's onset has little there)
        setUnvoiced (unvoicedSet);
        formantRate = 1.0 / (0.015 * rate);
        depthFollow = (float) (1.0 - std::exp (-kDepthGlideStep / (0.010 * rate)));
        gateFollow = (float) (1.0 - std::exp (-1.0 / (0.005 * rate)));
        gateRise = (float) (1.0 - std::exp (-1.0 / (0.001 * rate)));
        gateFall = (float) (1.0 - std::exp (-1.0 / (0.020 * rate)));
        gateHoldN = (int) (0.010 * rate);
        ensemble.prepare (rate);
        reset();
        fresh = true; // a layout set before the first process is designed at once, on prepare's thread
    }

    void setUnvoiced (const VocoderUnvoiced& in)
    {
        const VocoderUnvoiced def; // NaN: the default
        VocoderUnvoiced clean = in;
        clean.sens = in.sens == in.sens ? in.sens : def.sens;
        clean.noiseDb = in.noiseDb == in.noiseDb ? in.noiseDb : def.noiseDb;
        clean.directDb = in.directDb == in.directDb ? in.directDb : def.directDb;
        clean.directHz = in.directHz == in.directHz ? in.directHz : def.directHz;
        clean.speedMs = in.speedMs == in.speedMs ? in.speedMs : def.speedMs;
        unvoicedSet = clean;
        noiseGain = clean.noiseDb <= -96.0 ? 0.0f : (float) (std::sqrt (3.0) * std::pow (10.0, std::min (clean.noiseDb, 6.0) / 20.0));
        directGain = clean.directDb <= -96.0 ? 0.0f : (float) std::pow (10.0, std::min (clean.directDb, 6.0) / 20.0);
        sens = (float) std::clamp (clean.sens, 0.0, 1.0);
        glide = (float) (1.0 - std::exp (-1000.0 / (std::clamp (clean.speedMs, 1.0, 50.0) * rate)));
        const double hz = std::clamp (clean.directHz, 2000.0, std::min (10000.0, 0.45 * rate));
        directHp[0].set (hz, 0.5412, rate); // 4th-order Butterworth
        directHp[1].set (hz, 1.3066, rate);
        // the detector's constants, per chunk
        zcrPole = (float) std::exp (-kTwoPi * 100.0 / rate);
        zcrFollow = 1.0 - std::exp (-kChunk / (0.005 * rate));
        levelFollow = 1.0 - std::exp (-kChunk / (0.050 * rate));
        voiceFast = 1.0 - std::exp (-kChunk / (0.010 * rate));
        voiceSlowRise = 1.0 - std::exp (-kChunk / (0.060 * rate));
        pitchSettle = (int) std::lround ((1.0 / kPitchMinHz + 0.025) * rate);
        burstFall = (float) std::exp (-1.0 / (0.010 * rate));
        burstHold = (int) (0.004 * rate);
        if (! started)
            snapUnvoicedGains();
    }
    const VocoderUnvoiced& getUnvoiced() const { return unvoicedSet; }

    // A new layout (band count, range, width, slope) while the bank plays comes in at the grid's next edge: the new
    // bands start (their filters' states and the voice's levels following by frequency, F-2162) while the old ones, their
    // own analysis still following the voice, play on alone for 10 ms and then fade into them over 10 ms (F-2119).
    // A layout asked
    // during a fade comes in at the first edge after it. While the bank rests it comes in at once. Called after
    // prepare () and before the first process, it applies at once, designed on the caller's thread (prepare's).
    // Otherwise the design (up to 2 ms at 80 bands) is made on the design worker, never on the audio thread
    // (F-2034): the call costs a few stores and a wake, no lock and no allocation, and the bands change once it is
    // made (or at rest, or at the first sample after a reset); the old bands play on until then. The samples where
    // the bands change then depend on the machine: setNonRealtime (true) for offline renders.
    void setLayout (const VocoderLayout& l)
    {
        layoutAsked = l;
        const VocoderLayout c = clamped (l);
        if (c.sameAs (layoutWaiting ? pendingLayout : layout))
            return;
        if (c.sameAs (layout))
        {
            layoutWaiting = false; // back to the bands that play: nothing changes
            return;
        }
        pendingLayout = c;
        layoutWaiting = true;
        if (nonRealtime ? (! started || idle.asleep()) : fresh)
            switchLayout();
        else if (! nonRealtime)
            requestDesign();
    }
    const VocoderLayout& getLayout() const { return layoutWaiting ? pendingLayout : layout; }

    // Offline renders and tests: a layout change is designed at once on the calling thread, at the grid's edge or
    // while the bank rests, so the output is the same, bit for bit, on any machine (a design costs up to 2 ms there).
    // Off by default: the design worker makes it (setLayout).
    void setNonRealtime (bool on) { nonRealtime = on; }
    bool isNonRealtime() const { return nonRealtime; }
    // no layout waits, or the waiting one is designed (it comes in at the grid's edge or at rest); audio thread only
    bool layoutDesigned() const { return ! layoutWaiting || nonRealtime || readyDesign() != nullptr; }

    // Attack and release of the voice's envelopes at 1 kHz; low bands are slower, high bands faster
    // (sqrt (1 kHz / f), 0.5 .. 2.5 times, from the design)
    void setTimes (double attack, double release)
    {
        attackMs = std::max (0.05, attack);
        releaseMs = std::max (0.05, release);
        for (int b = 0; b < nb; ++b)
        {
            const double scale = timeScale[b] > 0.0 ? timeScale[b] : 2.5; // 0 before the first design
            atk[b] = (float) (1.0 - std::exp (-1000.0 / (attackMs * scale * rate)));
            rel[b] = (float) (1.0 - std::exp (-1000.0 / (releaseMs * scale * rate)));
            relTail[b] = (float) (1.0 - std::exp (-1000.0 / (std::min (releaseMs, kTailMs) * scale * rate)));
            carrierRate[b] = 1000.0 / (kCarrierMs * scale * rate);
        }
    }

    // Carrier whitening, 0 (off) .. 1 (each band's carrier level divided out, within +-24 dB)
    // (glides over about 20 ms, per chunk)
    void setWhitening (double amount)
    {
        whitenAmount = (float) std::clamp (finiteOrZero (amount), 0.0, 1.0);
        if (! started)
            whitenA = whitenNow = whitenAmount;
    }

    // Formant shift, -12 .. +12 semitones: the synthesis bands move, the voice's analysis stays (its envelope lands
    // that much higher or lower on the carrier); glides over about 15 ms, the bands designed again per chunk meanwhile
    // (a cost during the gesture only); bands moved above 0.45 fs fade out within a sixth of an octave
    void setFormant (double semitones)
    {
        formantTarget = std::clamp (finiteOrZero (semitones), -12.0, 12.0);
        if (! started)
        {
            formantNow = formantTarget;
            designSynthesis (formantNow);
            commitSynthesis();
        }
    }
    double getFormant() const { return formantTarget; }

    // Depth, 0 .. 2: the voice's envelope contrast across the bands (0 flat: the carrier at the voice's level, 1 as is,
    // 2 doubled in dB), at the same overall level; glides over about 40 ms; no cost at 1
    void setDepth (double depth)
    {
        depthTarget = (float) std::clamp (finiteOrZero (depth), 0.0, 2.0);
        if (! started)
            depthNow = depthMid = depthTarget;
    }
    double getDepth() const { return depthTarget; }

    // Gate, the voice's level (5 ms mean square, dBFS) under which the output closes (no carrier leaks on a breath or a
    // room's hiss): opens above it in 1 ms, closes 3 dB under it after 10 ms, over 20 ms; -120 or lower: off (the
    // default); a stopped bank starts closed
    void setGate (double thresholdDb)
    {
        gateDb = std::clamp (thresholdDb == thresholdDb ? thresholdDb : -120.0, -120.0, 0.0);
        gateOpenMs = (float) std::pow (10.0, gateDb / 10.0);
        gateCloseMs = (float) std::pow (10.0, (gateDb - 3.0) / 10.0);
        if (! started)
            resetGate();
    }
    double getGate() const { return gateDb; }

    // Freeze: the bands hold an envelope instead of following the voice (crossfaded per sample over about 40 ms).
    // Off A/B it holds what the voice had when the freeze went on; with A/B on it holds slot A morphed into slot B
    // (linear in level, the morph glides too). The live voice's unvoiced path fades out with it and the gate opens:
    // a frozen vowel plays on with the voice silent
    void setFreeze (bool on)
    {
        holdPending = on && (holdPending || ! freezeOn); // the hold is taken at the next chunk
        freezeOn = on;
        if (! started)
            freeze1 = freeze2 = on ? 1.0f : 0.0f;
    }
    bool getFreeze() const { return freezeOn; }
    void setFreezeAB (bool on)
    {
        frozenDirty = frozenDirty || on != freezeAB;
        freezeAB = on;
    }
    bool getFreezeAB() const { return freezeAB; }
    void setMorph (double amount) // 0: A .. 1: B
    {
        const float m = (float) std::clamp (finiteOrZero (amount), 0.0, 1.0);
        frozenDirty = frozenDirty || m != morph;
        morph = m;
    }
    double getMorph() const { return morph; }
    // copies the voice's envelopes into slot 0 (A) or 1 (B) at the next chunk (a button, a MIDI note)
    void captureFreeze (int slot)
    {
        if (slot == 0 || slot == 1)
            capturePending |= 1 << slot;
    }
    // a slot's levels, one per band (the plugin saves them with its state); returns the band count
    int getFreezeSlot (int slot, float* levels, int maxBands) const
    {
        const int k = std::clamp (slot, 0, 1);
        const int count = levels != nullptr ? std::clamp (maxBands, 0, nb) : 0;
        std::copy (slots[k], slots[k] + count, levels);
        return nb;
    }
    // sets a slot from `bands` levels spread over the bank's range (another band count is resampled by position)
    void setFreezeSlot (int slot, const float* levels, int bands)
    {
        if ((slot != 0 && slot != 1) || levels == nullptr || bands < 1)
            return;
        for (int b = 0; b < nb; ++b)
        {
            const double x = nb > 1 ? (double) b * (bands - 1) / (nb - 1) : 0.0;
            const int i = std::min ((int) x, bands - 1), i2 = std::min (i + 1, bands - 1);
            const double f = x - i;
            slots[slot][b] = std::max (0.0f, finiteOrZero ((float) (levels[i] + f * (levels[i2] - levels[i]))));
        }
        frozenDirty = true;
    }

    // A level per synthesis band, -inf .. +6 dB (under -120: silent); glides over about 40 ms
    void setBandLevel (int band, double db)
    {
        if (band < 0 || band >= kMaxBands)
            return;
        const double d = db == db ? std::min (db, 6.0) : 0.0;
        const float g = d <= -120.0 ? 0.0f : (float) std::pow (10.0, d / 20.0);
        levelsDirty = levelsDirty || g != levelTarget[band];
        levelTarget[band] = g;
        if (! started)
            level1[band] = level2[band] = levelTarget[band];
    }
    double getBandLevel (int band) const
    {
        const float g = band >= 0 && band < kMaxBands ? levelTarget[band] : 1.0f;
        return g > 0.0f ? 20.0 * std::log10 ((double) g) : -144.0;
    }

    // The band matrix (VocoderMatrix); a change crossfades the routings per sample over 20 ms (one at a time: a
    // change during it follows when it ends)
    void setMatrix (const VocoderMatrix& m)
    {
        VocoderMatrix c = m;
        c.shift = std::clamp (m.shift, -8, 8);
        c.scramble = std::clamp (finiteOrZero (m.scramble), 0.0, 1.0);
        routeDirty = routeDirty || ! c.sameAs (matrixSet);
        matrixSet = c;
        if (! started)
            snapRoute();
    }
    const VocoderMatrix& getMatrix() const { return matrixSet; }

    // The output's ensemble (Off / I / II, amount 0 .. 1); every change glides (delay/Ensemble.h).
    void setEnsemble (EnsembleMode mode, double amount)
    {
        ensemble.setMode (mode);
        ensemble.setAmount (amount);
    }
    EnsembleMode getEnsembleMode() const { return ensemble.mode(); }
    double getEnsembleAmount() const { return ensemble.amount(); }

    // The output stage. Each glides (two one-poles of 10 ms, per sample; Spread per chunk) and costs nothing at its
    // default. Input, -24 .. +24 dB: the voice into the bank (its analysis, the gate, the unvoiced path and the
    // direct highs; not the dry voice of Mix).
    void setInput (double db)
    {
        inTarget = (float) std::pow (10.0, std::clamp (finiteOrZero (db), -24.0, 24.0) / 20.0);
        if (! started)
            inA = inNow = inTarget;
    }
    double getInput() const { return 20.0 * std::log10 ((double) inTarget); }
    // Spread, 0 (centred, the default) .. 1: the bands panned alternately, even ones left and odd ones right (a
    // rotation of the bands' sum and alternating difference, 45 degrees at 1: each band on one side). It keeps the power
    // of uncorrelated bands; neighbours overlap and add in phase in the centred sum, so full spread plays a broadband
    // sound about 2 dB softer, and a tone at a band's centre about 6 dB louder on its side (12 dB, 20 bands); a stereo
    // carrier's sides each pan their own bands (a silent side stays silent)
    void setSpread (double amount)
    {
        spreadTarget = (float) std::clamp (finiteOrZero (amount), 0.0, 1.0);
        if (! started)
            snapSpread();
    }
    double getSpread() const { return spreadTarget; }
    // Mix, 0 (the dry voice alone) .. 1 (the vocoder alone, the default): the dry voice blended in after the ensemble
    void setMix (double amount)
    {
        mixTarget = (float) std::clamp (amount == amount ? amount : 1.0, 0.0, 1.0);
        if (! started)
            mixA = mixNow = mixTarget;
    }
    double getMix() const { return mixTarget; }
    // Level, the output after Mix, up to +12 dB (-120 or lower: silent)
    void setLevel (double db)
    {
        const double d = std::min (db == db ? db : 0.0, 12.0);
        levelOut = d <= -120.0 ? 0.0f : (float) std::pow (10.0, d / 20.0);
        if (! started)
            outA = outNow = levelOut;
    }
    double getLevel() const { return levelOut > 0.0f ? 20.0 * std::log10 ((double) levelOut) : -144.0; }

    void reset()
    {
        whitenLive = false;
        hilbert.clear();
        voiceState.clear();
        voiceStateQ.clear();
        leftState.clear();
        rightState.clear();
        rightLive = false;
        std::fill (env, env + kMaxBands, 0.0f);
        resetUnvoiced();
        noiseL.seed (0x2545F491u);
        noiseR.seed (0x9E3779B9u);
        formantNow = formantTarget;
        designSynthesis (formantNow);
        commitSynthesis();
        formantRamp = false;
        depthNow = depthMid = depthTarget;
        std::fill (depthEnv, depthEnv + kMaxBands, 0.0f);
        restartDepth();
        resetGate();
        resetShaping();
        ensemble.reset();
        // a layout still waiting (set less than a design's time before): the worker's design if it is made, else one
        // made here, the same bit for bit, so a restart plays as a fresh bank (rule 4.6b); up to 2 ms, only then
        if (layoutWaiting)
        {
            const Design* d = nonRealtime ? nullptr : readyDesign();
            switchLayout (d);
            if (d != nullptr)
                job->state.store (0, std::memory_order_release);
        }
        played = false;
        layoutFade = false;
        snapUnvoicedGains();
        whitenA = whitenNow = whitenAmount;
        inA = inNow = inTarget;
        mixA = mixNow = mixTarget;
        outA = outNow = levelOut;
        snapSpread();
        started = false;
        fresh = false; // after a reset a layout is designed on the worker (prepare () sets it again)
        gridPos = 0;
        idle.reset(); // everything is at rest
    }

    // voice: the modulator; carrierR may be null (mono carrier: outR gets outL); outputs may alias the inputs
    void process (const float* voice, const float* carrierL, const float* carrierR, float* outL, float* outR, int n)
    {
        const ScopedNoDenormals noDenormals; // a silent tail never runs through subnormals, whatever the caller set (F-2001)
        fresh = false; // a layout set from now on is designed on the worker
        // At rest without a voice (the study: no CPU then): once the voice has been silent until every band's
        // envelope is below -140 dB, the bank sleeps and a silent voice gives silence at no cost, whatever the
        // carrier plays. A held sound (freeze, a capture to take) never sleeps. It rests and wakes on the sample,
        // whatever the blocks (F-2034): the silence is counted per sample, the tail read on the grid's edges (the
        // envelopes there are the same whatever the blocks), the voice's first sample wakes it and its tail's end
        // puts it to rest within the chunk.
        for (int done = 0; done < n;)
        {
            // the chunks end on the stream's grid of 64 samples, whatever the blocks: a block that ends within one
            // leaves the rest of it to the next block (the whitening's levels and gains move at the grid's edges)
            const int m = std::min (kChunk - gridPos, n - done);
            if (gridPos == 0)
            {
                tailNow = restTail();
                heldEdge = held(); // held at the grid's edge: the whole piece plays, whatever the blocks
            }
            if (heldEdge || held())
            {
                idle.wake();
                playPiece (voice, carrierL, carrierR, outL, outR, done, m);
            }
            else if (idle.skip (voice + done, nullptr, m, tailNow))
                restPiece (carrierL, carrierR, outL, outR, done, m);
            else
            {
                const int from = idle.from(), to = idle.to();
                const bool fell = idle.fellAsleep();
                if (from > 0)
                    restPiece (carrierL, carrierR, outL, outR, done, from);
                if (to > from) // empty when the tail shrank below the silence already counted
                    playPiece (voice, carrierL, carrierR, outL, outR, done + from, to - from);
                if (fell)
                {
                    clearForRest();
                    if (to < m)
                        restPiece (carrierL, carrierR, outL, outR, done + to, m - to);
                }
            }
            done += m;
        }
    }

    // tests: false runs every band through the scalar loop, the reference of the four-band one (-120 dBFS)
    void setSimd (bool on) { simdOn = on; }
    // true while the bank rests (a silent voice costs nothing)
    bool resting() const { return idle.asleep(); }

    // inspection (tests, displays)
    int bands() const { return nb; }
    double centreHz (int b) const { return centres[b]; }
    double synthesisHz (int b) const { return synCentres[b]; } // the centre of the band it plays on the carrier
    float gate() const { return gateGain; } // the gate's gain at the end of the last chunk, 0 .. 1
    float envelope (int b) const { return env[b]; } // spectral density units (a white voice of RMS v: v)
    // the unvoiced crossfade at the end of the last chunk: 0 voiced (the carrier) .. 1 unvoiced (noise, highs)
    float unvoiced() const { return unvoicedLive ? uLast : 0.0f; }
    // a band's carrier level as the whitening follows it (density units, as envelope (b)); 0 while it is off
    float carrierBandLevel (int b) const { return whitenLive ? (float) std::sqrt (carrierPow[b]) : 0.0f; }
    // a capture asked (captureFreeze) that the voice's next piece takes
    bool captureWaiting (int slot) const { return (slot == 0 || slot == 1) && (capturePending & (1 << slot)) != 0; }
    // a layout asked (setLayout) that waits for its design, the grid's edge or the end of a fade to come in
    bool layoutPending() const { return layoutWaiting; }
    // a sound the bank holds without the voice (a freeze, a capture waiting): it never rests then
    bool held() const { return freezeOn || freeze1 != 0.0f || freeze2 != 0.0f || capturePending != 0; }
    // the voice's pitch follower (the unvoiced detection's), as of the last chunk
    const PitchFollower& pitchFollower() const { return pitch; }
    // the complex response of the carrier's band sum at unit envelopes (kRef), at hz
    std::complex<double> sumResponse (double hz) const
    {
        const double W = std::tan (kPi * hz / rate);
        std::complex<double> sum (0.0, 0.0);
        for (int b = 0; b < nb; ++b)
        {
            std::complex<double> h (1.0, 0.0);
            for (int s = 0; s < ns; ++s)
                h *= vocoder_detail::sectionResponse (synSections[s][b], W);
            sum += (double) synOut[b] * h;
        }
        return sum;
    }

private:
    // one piece of a chunk of the grid played: [done, done + m) of the block
    void playPiece (const float* voice, const float* carrierL, const float* carrierR, float* outL, float* outR, int done, int m)
    {
        // a waiting layout: at once while nothing sounds, else at the grid's edge once the fade before it is done
        if (layoutWaiting && ! layoutFade && (gridPos == 0 || ! played))
            startLayout();
        started = true;
        // the inputs guarded (NaN, inf and absurd levels read as silence), the voice through Input, the dry voice
        // kept for Mix (the outputs may alias the inputs)
        const bool dry = mixNow != 1.0f || mixA != 1.0f || mixTarget != 1.0f;
        takeInputs (voice + done, carrierL + done, carrierR != nullptr ? carrierR + done : nullptr, m);
        const float* v = voiceIn;
        if (layoutWaiting && ! nonRealtime)
            requestDesign(); // asked again as soon as the worker has made a design that came too late
        if (m == 1 && played)
            std::copy (env, env + nb, envPrev);
        switch (ns)
        {
            case 1: analyse<1> (v, m); break;
            case 2: analyse<2> (v, m); break;
            default: analyse<4> (v, m); break;
        }
        if (m > 1 || ! played) // the envelope a sample before the piece's end (keepOldBands)
            for (int b = 0; b < nb; ++b)
                envPrev[b] = envBuf[b][m > 1 ? m - 2 : 0];
        const bool frozen = applyFreeze (m);
        if (depthNow != 1.0f || depthMid != 1.0f || depthTarget != 1.0f)
            applyDepth (m);
        else
        {
            for (int b = 0; b < nb; ++b)
                depthEnv[b] = envBuf[b][m - 1]; // where the depth's glide starts from
            restartDepth();
        }
        applyMatrix (m);
        applyLevels (m);
        // a formant glide: the bands designed once per chunk of the grid (at its start, for its end), the
        // coefficients ramping per sample across it, whatever the blocks
        if (gridPos == 0 && formantNow != formantTarget)
        {
            formantNow += (1.0 - std::exp (-kChunk * formantRate)) * (formantTarget - formantNow);
            if (std::abs (formantTarget - formantNow) < 1e-3)
                formantNow = formantTarget;
            designSynthesis (formantNow);
            formantRamp = true;
        }
        const bool ramp = formantRamp;
        const float* cl = carrierInL;
        const float* cr = carrierR != nullptr ? carrierInR : nullptr;
        // the unvoiced path runs while any part of it sounds or fades
        const bool direct = directGain > 0.0f || directA > 0.0f || directNow > 0.0f;
        const bool unvoicedOn = noiseGain > 0.0f || noiseFade > 0.0f || noiseFadeA > 0.0f || direct;
        bool noise = false;
        if (unvoicedOn)
        {
            if (! unvoicedLive)
                resetUnvoiced();
            unvoicedLive = true;
            detectUnvoiced (v, m);
            if (frozen)
                freezeVote (m);
            noise = noiseShare (m);
        }
        else
            unvoicedLive = false;
        const bool whiten = whitenAmount > 0.0f || whitenNow > 0.0f || whitenLive;
        if (whiten)
            applyWhitening (m, noise ? uNoise : nullptr);
        float* pw = whiten ? carrierPw : nullptr;
        if (noise)
        {
            mixNoise (cl, cr, m);
            cl = carrierMixL;
            cr = cr != nullptr ? carrierMixR : nullptr;
        }
        if (unvoicedOn) // after the noise: a chunk's noise plays at the level of the chunks before it, whatever the blocks
            followCarrierLevel (carrierInL, carrierR != nullptr ? carrierInR : nullptr, m);
        const bool spreading = spreadNow != 0.0f || spreadTarget != 0.0f || panS != 0.0f; // the ramp ends too
        // While the carrier is mono the right side's filters stand still: turned stereo they carry on from the left's
        // (the old bands' too, in a layout's fade), so the right starts where the left is, as in SpectralVocoder and
        // LpcVocoder (for the same carrier, the same output). From where they had stopped the right clicked (F-2168:
        // Tchatche's Unison, one voice to several, -1 to -32 dB with Spread)
        if (cr != nullptr && ! rightLive)
        {
            rightState = leftState;
            if (layoutFade)
                fadeRight = fadeLeft;
        }
        rightLive = cr != nullptr;
        synthesise (cl, accL, leftState, m, pw, ramp, spreading ? sideL : nullptr);
        if (cr != nullptr)
            synthesise (cr, accR, rightState, m, pw, ramp, spreading ? sideR : nullptr);
        for (int b = 0; b < nb; ++b) // where the bands stand and stood a sample before, should the next layout fade them out
        {
            lastGain2[b] = m > 1 ? envBuf[b][m - 2] : played ? lastGain[b] : envBuf[b][0];
            lastGain[b] = envBuf[b][m - 1];
        }
        if (layoutFade)
            fadeOldBands (cl, cr, m, spreading);
        if (ramp && gridPos + m == kChunk)
        {
            commitSynthesis();
            formantRamp = false;
        }
        if (whiten)
            updateWhitening (m, carrierR != nullptr ? 2 : 1, noise ? uNoiseMean : 0.0f);
        if (spreading)
            pan (m, cr != nullptr);
        const bool stereo = cr != nullptr || spreading;
        if (unvoicedOn && direct)
            addDirect (v, m, stereo);
        if (gateDb > -120.0 || gateGain != 1.0f)
            applyGate (v, m, stereo, frozen);
        std::copy (accL, accL + m, outL + done);
        std::copy (stereo ? accR : accL, (stereo ? accR : accL) + m, outR + done);
        ensemble.process (outL + done, outR + done, m); // returns at once when off
        if (dry)
            mixDry (outL + done, outR + done, m);
        if (outA != 1.0f || outNow != 1.0f || levelOut != 1.0f)
            applyLevel (outL + done, outR + done, m);
        gridPos = (gridPos + m) % kChunk;
        played = true;
    }

    // one piece of a chunk of the grid at rest: silence out, at no cost but the carrier's level (the unvoiced noise
    // starts from it when the voice comes back) and the grid's place
    void restPiece (const float* carrierL, const float* carrierR, float* outL, float* outR, int done, int m)
    {
        // nothing sounds: a waiting layout comes in as soon as it is designed (a voice that comes first plays the old
        // bands until then, and they fade into the new ones)
        if (layoutWaiting)
            trySwitchLayout();
        played = false;
        layoutFade = false;
        if (noiseGain > 0.0f)
        {
            if (! unvoicedLive)
                resetUnvoiced();
            unvoicedLive = true;
            followCarrierLevel (carrierL + done, carrierR != nullptr ? carrierR + done : nullptr, m);
        }
        gridPos = (gridPos + m) % kChunk;
        // after the carrier is read: the outputs may alias the inputs
        std::fill (outL + done, outL + done + m, 0.0f);
        std::fill (outR + done, outR + done + m, 0.0f);
    }

    struct States
    {
        float s1[kMaxSections][kMaxBands] {}, s2[kMaxSections][kMaxBands] {};
        void clear()
        {
            for (int s = 0; s < kMaxSections; ++s)
                for (int b = 0; b < kMaxBands; ++b)
                    s1[s][b] = s2[s][b] = 0.0f;
        }
    };

    // A layout's design: the bands' filters, gains and weights, as computeDesign makes them (on the design worker,
    // or on the bank's thread at prepare (), reset (), offline or before the first process) and installDesign copies
    // them into the bank (F-2034).
    struct Design
    {
        VocoderLayout layout; // clamped
        double rate = 0.0;
        int nb = 0, ns = 1;
        double edgeLo = 1.0, edgeHi = 1.0;
        double centres[kMaxBands] {}, logCentres[kMaxBands] {}, timeScale[kMaxBands] {}, bandNorm[kMaxBands] {},
            anaBw[kMaxBands] {}, carrierDensity[kMaxBands] {}, weightW[kMaxBands] {};
        float anaGain[kMaxBands] {}, outGain[kMaxBands] {};
        vocoder_detail::Section sections[kMaxSections][kMaxBands] {};
        float coefG[kMaxSections][kMaxBands] {}, coefA[kMaxSections][kMaxBands] {}, coefD[kMaxSections][kMaxBands] {},
            coefR2[kMaxSections][kMaxBands] {};
    };

    struct DesignJob;

    // The design worker of every bank in the module: one thread, started with the first bank and joined with the last
    // (no thread outlives the banks). It designs the layouts the banks ask for; the audio thread only stores an
    // atomic and wakes it (no lock, no allocation). The locks are taken by the worker and by the banks' constructors
    // and destructors alone.
    class DesignService
    {
    public:
        static DesignService& get()
        {
            static DesignService service;
            return service;
        }

        void add (DesignJob* j)
        {
            const std::lock_guard<std::mutex> life (lifeLock);
            {
                const std::lock_guard<std::mutex> g (jobsLock);
                jobs.push_back (j);
                scratch.grow ((int) jobs.size());
            }
            if (! worker.isRunning())
                worker.start ([this] { run(); }, 250);
        }

        void remove (DesignJob* j)
        {
            const std::lock_guard<std::mutex> life (lifeLock);
            bool last = false;
            {
                const std::lock_guard<std::mutex> g (jobsLock);
                jobs.erase (std::remove (jobs.begin(), jobs.end(), j), jobs.end());
                last = jobs.empty();
            }
            if (last)
                worker.stop();
        }

        void wake() noexcept { worker.wake(); }

    private:
        DesignService() : response ((size_t) (2 * kMaxBands * kMaxBands)) {}

        void run()
        {
            const std::lock_guard<std::mutex> g (jobsLock);
            for (DesignJob* j : jobs)
                if (j->state.load (std::memory_order_acquire) == 1)
                {
                    computeDesign (j->ask, j->askRate, j->result, response.data());
                    j->state.store (2, std::memory_order_release);
                }
        }

        std::mutex lifeLock, jobsLock;
        std::vector<DesignJob*> jobs;
        std::vector<std::complex<double>> response; // computeDesign's scratch, the worker's alone

    public:
        DesignScratch scratch; // the banks' own designs' (F-2085)

    private:
        BackgroundWorker worker; // last: joined before the rest goes
    };

    // A bank's link to the worker. state 0: the bank holds ask and result; 1: asked, the worker holds them; 2: made
    // (result is ask at askRate), the bank holds them again. `now` is the bank's own design, made on its thread.
    struct DesignJob
    {
        std::atomic<int> state { 0 };
        VocoderLayout ask;
        double askRate = 48000.0;
        Design result, now;
        DesignService* service = nullptr;

        DesignJob() : service (&DesignService::get()) { service->add (this); }
        ~DesignJob() { service->remove (this); }
        DesignJob (const DesignJob&) = delete;
        DesignJob& operator= (const DesignJob&) = delete;
    };

    static std::complex<double> bandResponse (const Design& d, int b, double W)
    {
        std::complex<double> h (d.bandNorm[b], 0.0);
        for (int s = 0; s < d.ns; ++s)
            h *= vocoder_detail::sectionResponse (d.sections[s][b], W);
        return h;
    }

    // the design of a clamped layout at a rate (any thread: it reads nothing of the bank); response: 2 kMaxBands^2
    static void computeDesign (const VocoderLayout& lay, double atRate, Design& out, std::complex<double>* response)
    {
        out.layout = lay;
        out.rate = atRate;
        const int nBands = out.nb = lay.bands;
        const double ratio = std::pow (lay.highHz / lay.lowHz, 1.0 / (nBands - 1));
        out.edgeLo = std::pow (ratio, -0.5 * lay.width * vocoder_detail::kWidth[(int) lay.slope]);
        out.edgeHi = std::pow (ratio, 0.5 * lay.width * vocoder_detail::kWidth[(int) lay.slope]);
        double w0[kMaxBands];
        for (int b = 0; b < nBands; ++b)
        {
            out.centres[b] = lay.lowHz * std::pow (ratio, (double) b);
            out.logCentres[b] = std::log (out.centres[b]);
            out.timeScale[b] = std::clamp (std::sqrt (1000.0 / out.centres[b]), 0.5, 2.5);
            const auto bd = vocoder_detail::designBand (out.centres[b], ratio, lay.width, lay.slope, atRate);
            out.ns = bd.count;
            w0[b] = bd.w0;
            out.bandNorm[b] = bd.norm;
            out.anaBw[b] = bd.f2 - bd.f1;
            for (int s = 0; s < out.ns; ++s)
            {
                out.sections[s][b] = bd.sections[s];
                storeSection (bd.sections[s], out.coefG[s][b], out.coefA[s][b], out.coefD[s][b], out.coefR2[s][b]);
            }
            // density units: the band's analytic signal on white noise of RMS v is complex Gaussian, its magnitude
            // Rayleigh of mean v sqrt (noise gain * pi / 2); the share is of 0 .. 24 kHz (kDensityRate), not of
            // 0 .. fs / 2, so the envelopes of a sound do not move with the rate
            const double share = bd.noiseGain * (atRate / kDensityRate);
            out.anaGain[b] = (float) (bd.norm / std::sqrt (share * 0.5 * kPi));
            out.carrierDensity[b] = bd.norm * bd.norm / share; // a band's mean square to density squared
        }
        // weights: the sum near 0 dB at every band centre and halfway between centres (the end bands have no outer
        // neighbour, so centres alone leave a dip inside them): each pass moves a band's weight by the sum at its
        // centre and at its two halfway points (geometric mean, half steps: plain ones oscillate). Narrower bands
        // than the flat sum's dip between their centres whatever the weights: those aim at the centres alone as the
        // width goes to 0.25 (the halfway points raised there boosted a tone at a centre by 24 dB), and no weight
        // goes above +12 dB (at width 4 and 12 dB/oct the neighbours, of opposite signs, cancel; wide bands need
        // weights far under 0 dB, and get them)
        const double polarity = lay.slope == VocoderSlope::dB12 ? -1.0 : 1.0;
        double sign[kMaxBands], w[kMaxBands];
        for (int b = 0; b < nBands; ++b)
        {
            sign[b] = (b & 1) != 0 ? polarity : 1.0;
            w[b] = 1.0;
        }
        // the bands' responses at each point, kept in `response` (2 kMaxBands x kMaxBands) or, without one (every
        // shared scratch taken: F-2085), worked out again at each pass, the same bits
        const int points = 2 * nBands - 1; // centre b at 2b, halfway b..b+1 at 2b+1
        double pointW[2 * kMaxBands];
        for (int p = 0; p < points; ++p)
        {
            const double W = pointW[p] = (p & 1) == 0 ? w0[p / 2] : std::sqrt (w0[p / 2] * w0[p / 2 + 1]);
            if (response != nullptr)
                for (int c = 0; c < nBands; ++c)
                    response[(size_t) (p * nBands + c)] = sign[c] * bandResponse (out, c, W);
        }
        const double atCentre = lay.width >= 1.0 ? 0.5 : 0.5 + 0.5 * (1.0 - lay.width) / 0.75,
                     atHalf = 0.5 * (1.0 - atCentre);
        for (int pass = 0; pass < kWeightPasses; ++pass)
        {
            double level[2 * kMaxBands];
            for (int p = 0; p < points; ++p)
            {
                std::complex<double> s (0.0, 0.0);
                if (response != nullptr)
                    for (int c = 0; c < nBands; ++c)
                        s += w[c] * response[(size_t) (p * nBands + c)];
                else
                    for (int c = 0; c < nBands; ++c)
                        s += w[c] * (sign[c] * bandResponse (out, c, pointW[p]));
                level[p] = std::log (std::max (1e-6, std::abs (s)));
            }
            for (int b = 0; b < nBands; ++b)
            {
                const double lo = b > 0 ? level[2 * b - 1] : level[0], hi = b < nBands - 1 ? level[2 * b + 1] : level[2 * b];
                w[b] = std::clamp (w[b] * std::exp (-0.5 * (atCentre * level[2 * b] + atHalf * (lo + hi))), 1e-3, 4.0);
            }
        }
        for (int b = 0; b < nBands; ++b)
        {
            out.weightW[b] = sign[b] * w[b];
            out.outGain[b] = (float) (out.weightW[b] * out.bandNorm[b]);
        }
    }

    // a design becomes the bank's (its thread): the bands it covers copied, the synthesis bands, the voice's levels
    // and the route follow
    void installDesign (const Design& d)
    {
        double oldLog[kMaxBands];
        const int oldN = nb, oldNs = ns;
        const bool had = centres[0] > 0.0;
        std::copy (logCentres, logCentres + kMaxBands, oldLog);
        layout = d.layout;
        nb = d.nb;
        ns = d.ns;
        edgeLo = d.edgeLo;
        edgeHi = d.edgeHi;
        std::copy (d.centres, d.centres + nb, centres);
        std::copy (d.logCentres, d.logCentres + nb, logCentres);
        std::copy (d.timeScale, d.timeScale + nb, timeScale);
        std::copy (d.bandNorm, d.bandNorm + nb, bandNorm);
        std::copy (d.anaBw, d.anaBw + nb, anaBw);
        std::copy (d.carrierDensity, d.carrierDensity + nb, carrierDensity);
        std::copy (d.weightW, d.weightW + nb, weightW);
        std::copy (d.anaGain, d.anaGain + nb, anaGain);
        std::copy (d.outGain, d.outGain + nb, outGain);
        for (int s = 0; s < ns; ++s)
        {
            std::copy (d.sections[s], d.sections[s] + nb, sections[s]);
            std::copy (d.coefG[s], d.coefG[s] + nb, coefG[s]);
            std::copy (d.coefA[s], d.coefA[s] + nb, coefA[s]);
            std::copy (d.coefD[s], d.coefD[s] + nb, coefD[s]);
            std::copy (d.coefR2[s], d.coefR2[s] + nb, coefR2[s]);
        }
        designSynthesis (formantNow);
        commitSynthesis();
        if (had) // the slots, the freeze's and the voice's levels, the filters' states follow the spectrum to the new bands
            remapBands (oldLog, oldN, oldNs);
        restartDepth(); // its line was drawn between the old bands
        snapRoute();
    }

    // a layout designed here, on the bank's thread (up to 2 ms at 80 bands), in a shared scratch (F-2085)
    void design (const VocoderLayout& l)
    {
        DesignScratch& s = job->service->scratch;
        std::complex<double>* response = s.take();
        computeDesign (clamped (l), rate, job->now, response);
        s.give (response);
        installDesign (job->now);
    }

    // the worker's design of the waiting layout at this rate, once made
    const Design* readyDesign() const
    {
        if (job->state.load (std::memory_order_acquire) != 2)
            return nullptr;
        const Design& d = job->result;
        return d.rate == rate && d.layout.sameAs (pendingLayout) ? &d : nullptr;
    }

    // asks the worker for the waiting layout (audio thread: stores and a wake, no lock); nothing while it designs
    void requestDesign()
    {
        if (job->state.load (std::memory_order_acquire) == 1 || readyDesign() != nullptr)
            return;
        job->ask = pendingLayout;
        job->askRate = rate;
        job->state.store (1, std::memory_order_release);
        job->service->wake();
    }

    // the waiting layout comes in if it is designed (offline: designed here); false while the worker makes it
    bool trySwitchLayout()
    {
        if (nonRealtime)
        {
            switchLayout();
            return true;
        }
        if (const Design* d = readyDesign())
        {
            switchLayout (d);
            job->state.store (0, std::memory_order_release);
            return true;
        }
        requestDesign();
        return false;
    }

    static void storeSection (const vocoder_detail::Section& sec, float& g, float& a, float& d, float& r2)
    {
        const double gg = sec.w, rr = 1.0 / sec.q;
        g = (float) gg;
        a = (float) (rr + gg);
        d = (float) (1.0 / (1.0 + rr * gg + gg * gg));
        r2 = (float) rr;
    }

    // the synthesis bands at a formant shift, into the targets (commitSynthesis makes them current): at 0 the analysis
    // bands themselves; otherwise each centre moved, its edges kept in ratio, its weight kept, faded above 0.45 fs
    void designSynthesis (double semitones)
    {
        if (semitones == 0.0)
        {
            for (int b = 0; b < nb; ++b)
            {
                for (int s = 0; s < ns; ++s)
                {
                    tgtG[s][b] = coefG[s][b];
                    tgtA[s][b] = coefA[s][b];
                    tgtD[s][b] = coefD[s][b];
                    tgtR2[s][b] = coefR2[s][b];
                    synSections[s][b] = sections[s][b];
                }
                tgtOut[b] = outGain[b];
                synCentres[b] = centres[b];
                synDensity[b] = carrierDensity[b];
            }
            return;
        }
        const double k = std::exp2 (semitones / 12.0), top = 0.45 * rate;
        for (int b = 0; b < nb; ++b)
        {
            double f = centres[b] * k, fade = 1.0;
            if (f > top)
            {
                fade = std::clamp (1.0 - 6.0 * std::log2 (f / top), 0.0, 1.0);
                f = top;
            }
            const auto d = vocoder_detail::designShape (f, edgeLo, edgeHi, layout.slope, rate);
            for (int s = 0; s < ns; ++s)
            {
                synSections[s][b] = d.sections[s];
                storeSection (d.sections[s], tgtG[s][b], tgtA[s][b], tgtD[s][b], tgtR2[s][b]);
            }
            tgtOut[b] = (float) (weightW[b] * d.norm * fade);
            synCentres[b] = f;
            // the carrier's level per band (whitening): a band's noise power follows its width in Hz and its peak gain
            // (1 / norm), the analysis band's noise gain scaled (its exact integral is too dear for a gesture)
            const double k2 = d.norm / bandNorm[b];
            synDensity[b] = carrierDensity[b] * k2 * k2 * anaBw[b] / std::max (1e-9, d.f2 - d.f1);
        }
    }

    void commitSynthesis()
    {
        for (int s = 0; s < ns; ++s)
        {
            std::copy (tgtG[s], tgtG[s] + nb, synG[s]);
            std::copy (tgtA[s], tgtA[s] + nb, synA[s]);
            std::copy (tgtD[s], tgtD[s] + nb, synD[s]);
            std::copy (tgtR2[s], tgtR2[s] + nb, synR2[s]);
        }
        std::copy (tgtOut, tgtOut + nb, synOut);
    }

    // two one-poles in a row toward t, the shape of every glide here (no corner where it starts); they land on t
    // exactly within tol, or as soon as float rounding stops them short of it: near 1 a 10 ms step at 48 kHz
    // rounds to nothing 1.4e-5 away (more at higher rates), and a frozen bank stayed that much live
    static BIDOO_DSP_INLINE bool glideTwo (float& a, float& b, float t, float k, float tol) noexcept
    {
        const float na = a + k * (t - a), nb = b + k * (na - b);
        if ((std::abs (t - na) <= tol && std::abs (t - nb) <= tol) || (na == a && nb == b))
        {
            a = b = t;
            return true;
        }
        a = na;
        b = nb;
        return false;
    }

    // one TPT state-variable section (band pass out, peak gain r2 bp = 1 at the centre), on one band (float) or four
    // (simd::float4) with the same arithmetic, lane for lane
    template <class T>
    static BIDOO_DSP_INLINE T svf (T x, T& s1, T& s2, T g, T a, T d, T r2)
    {
        const T hp = (x - a * s1 - s2) * d;
        const T v1 = g * hp;
        const T bp = v1 + s1;
        s1 = bp + v1;
        const T v2 = g * bp;
        s2 = s2 + (v2 + v2); // 2 v2, exactly
        return r2 * bp;
    }

    static BIDOO_DSP_INLINE simd::float4 load4 (const float* p) { return simd::unchecked_load_f4 (p); }

    // the bands done four at a time (lanes b .. b + 3), the rest one by one; the scalar path alone is the tests'
    // reference (setSimd (false))
    int quadBands() const { return simdOn ? nb / 4 * 4 : 0; }

    // the silence the bank still needs before it rests: none more than a margin once every envelope is below
    // -140 dB of the reference (the direct highs' filters ring for less than that), none counted before (kNever: the
    // envelopes' decay is what it waits for, whatever their release, the bands' ringing and the depth make of it)
    std::int64_t restTail() const
    {
        if (layoutFade) // the old bands still play: a rest would cut them dead
            return IdleGate::kNever;
        const float floor = kRef * 1e-7f;
        for (int b = 0; b < nb; ++b)
            if (! (env[b] < floor))
                return IdleGate::kNever;
        return 2 * kChunk + ensemble.tailSamples();
    }

    // the chunk that put the bank to rest: what decayed goes to zero, and the carrier's filters too (they stop
    // following the carrier: when the voice comes back they start from rest, as at the start, not from a carrier
    // long gone); the whitening measures the carrier again from its first chunk
    void clearForRest()
    {
        played = false;
        layoutFade = false;
        hilbert.clear();
        voiceState.clear();
        voiceStateQ.clear();
        leftState.clear();
        rightState.clear();
        rightLive = false;
        std::fill (env, env + kMaxBands, 0.0f);
        std::fill (depthEnv, depthEnv + kMaxBands, 0.0f);
        restartDepth();
        ensemble.clear(); // its lines hold less than -140 dB by now; it wakes as a fresh one
        if (whitenLive)
        {
            whitenFresh = true;
            clearWhitenSums();
        }
        if (unvoicedLive)
        {
            // the detectors start again as in a new bank; the carrier's level goes on (above)
            const double level = carrierLevel, sum = carrierSum;
            const int values = carrierValues, samples = carrierSamples;
            resetUnvoiced();
            carrierLevel = level;
            carrierSum = sum;
            carrierValues = values;
            carrierSamples = samples;
        }
    }

    // the voice's envelopes of a chunk into envBuf, in density units
    template <int NS>
    void analyse (const float* x, int n)
    {
        for (int i = 0; i < n; ++i)
            hilbert.process (x[i], voiceI[i], voiceQ[i]);
        analyseBands<NS> (n);
    }

    // the bands' envelopes of the chunk's analytic voice (voiceI, voiceQ) into envBuf
    template <int NS>
    void analyseBands (int n)
    {
        const int quads = quadBands();
        for (int b = 0; b < quads; b += 4)
            analyseQuad<NS> (b, n);
        for (int b = quads; b < nb; ++b)
        {
            float s1[NS], s2[NS], t1[NS], t2[NS], g[NS], a[NS], d[NS], r2[NS];
            for (int s = 0; s < NS; ++s)
            {
                s1[s] = voiceState.s1[s][b];
                s2[s] = voiceState.s2[s][b];
                t1[s] = voiceStateQ.s1[s][b];
                t2[s] = voiceStateQ.s2[s][b];
                g[s] = coefG[s][b];
                a[s] = coefA[s][b];
                d[s] = coefD[s][b];
                r2[s] = coefR2[s][b];
            }
            const float ga = anaGain[b], at = atk[b], rl = rel[b], rt = relTail[b];
            float e = env[b];
            float* out = envBuf[b];
            for (int i = 0; i < n; ++i)
            {
                float yi = voiceI[i], yq = voiceQ[i];
                for (int s = 0; s < NS; ++s)
                {
                    yi = svf (yi, s1[s], s2[s], g[s], a[s], d[s], r2[s]);
                    yq = svf (yq, t1[s], t2[s], g[s], a[s], d[s], r2[s]);
                }
                const float m = ga * std::sqrt (yi * yi + yq * yq);
                e += (m > e ? at : (e < kTailEnv ? rt : rl)) * (m - e); // per sample: the same whatever the blocks
                out[i] = e;
            }
            env[b] = e;
            for (int s = 0; s < NS; ++s)
            {
                voiceState.s1[s][b] = s1[s];
                voiceState.s2[s][b] = s2[s];
                voiceStateQ.s1[s][b] = t1[s];
                voiceStateQ.s2[s][b] = t2[s];
            }
        }
    }

    // the analysis of bands b .. b + 3 at once: the scalar loop's arithmetic lane for lane
    template <int NS>
    void analyseQuad (int b, int n)
    {
        using simd::float4;
        float4 s1[NS], s2[NS], t1[NS], t2[NS], g[NS], a[NS], d[NS], r2[NS];
        for (int s = 0; s < NS; ++s)
        {
            s1[s] = load4 (&voiceState.s1[s][b]);
            s2[s] = load4 (&voiceState.s2[s][b]);
            t1[s] = load4 (&voiceStateQ.s1[s][b]);
            t2[s] = load4 (&voiceStateQ.s2[s][b]);
            g[s] = load4 (&coefG[s][b]);
            a[s] = load4 (&coefA[s][b]);
            d[s] = load4 (&coefD[s][b]);
            r2[s] = load4 (&coefR2[s][b]);
        }
        float4 e = load4 (&env[b]);
        const float4 ga = load4 (&anaGain[b]), at = load4 (&atk[b]), rl = load4 (&rel[b]), rt = load4 (&relTail[b]),
                     tail (kTailEnv);
        float* o0 = envBuf[b];
        float* o1 = envBuf[b + 1];
        float* o2 = envBuf[b + 2];
        float* o3 = envBuf[b + 3];
        for (int i = 0; i < n; ++i)
        {
            float4 yi (voiceI[i]), yq (voiceQ[i]);
            for (int s = 0; s < NS; ++s)
            {
                yi = svf (yi, s1[s], s2[s], g[s], a[s], d[s], r2[s]);
                yq = svf (yq, t1[s], t2[s], g[s], a[s], d[s], r2[s]);
            }
            const float4 m = ga * simd::sqrt (yi * yi + yq * yq);
            e = e + simd::select (m > e, at, simd::select (e < tail, rt, rl)) * (m - e);
            float lane[4];
            simd::unchecked_store (e, lane);
            o0[i] = lane[0];
            o1[i] = lane[1];
            o2[i] = lane[2];
            o3[i] = lane[3];
        }
        simd::unchecked_store (e, &env[b]);
        for (int s = 0; s < NS; ++s)
        {
            simd::unchecked_store (s1[s], &voiceState.s1[s][b]);
            simd::unchecked_store (s2[s], &voiceState.s2[s][b]);
            simd::unchecked_store (t1[s], &voiceStateQ.s1[s][b]);
            simd::unchecked_store (t2[s], &voiceStateQ.s2[s][b]);
        }
    }

    // the whitening gains of the grid's last chunk glide to the ones measured since, into the envelopes, over the
    // grid's chunk (n samples from gridPos); the noise that replaces the carrier on unvoiced sounds is white already
    // (blend: the crossfade, the gains go to 1 with it). The linear ramps meet at corners every 64 samples, and a gain
    // moves up to x16: a click at -82 dB on a whitening gesture (F-2001); a one-pole of 0.5 ms rounds them, written
    // in closed form so the loop stays a plain multiply (a ramp of slope d through a one-pole lags it by q d, q =
    // (1 - k) / k, and the lag's distance to that moves by (1 - k) per sample: lag_i = q d + (lag - q d) decay[i])
    void applyWhitening (int n, const float* blend)
    {
        if (! whitenLive)
        {
            std::fill (carrierPow, carrierPow + kMaxBands, 0.0);
            std::fill (whitenGain, whitenGain + kMaxBands, 1.0f);
            std::fill (whitenTarget, whitenTarget + kMaxBands, 1.0f);
            std::fill (whitenLag, whitenLag + kMaxBands, 0.0f);
            whitenLive = whitenFresh = true;
            clearWhitenSums();
        }
        const float step = 1.0f / (float) kChunk;
        const int pos = gridPos;
        const bool ends = pos + n == kChunk;
        const float* decay = whitenDecay;
        for (int b = 0; b < nb; ++b)
        {
            const float g0 = whitenGain[b], dg = (whitenTarget[b] - g0) * step;
            const float fixedLag = whitenLagRatio * dg, c = whitenLag[b] - fixedLag;
            const float base = g0 + dg * (float) (pos + 1) - fixedLag;
            float* e = envBuf[b];
            if (blend != nullptr)
                for (int i = 0; i < n; ++i)
                {
                    const float g = base + dg * (float) i - c * decay[i];
                    e[i] *= g + (1.0f - g) * blend[i];
                }
            else
                for (int i = 0; i < n; ++i)
                    e[i] *= base + dg * (float) i - c * decay[i];
            whitenLag[b] = fixedLag + c * decay[n - 1];
            if (ends)
                whitenGain[b] = whitenTarget[b];
        }
    }

    // the carrier's powers summed since the grid's last edge (synthesise adds them), and what they took
    void clearWhitenSums() noexcept
    {
        std::fill (carrierPw, carrierPw + kMaxBands, 0.0f);
        whitenSamples = whitenValues = 0;
        whitenHold = 0.0;
    }

    // each band's carrier level (density squared, followed per chunk of the grid) against the overall level; noiseHold
    // 0 .. 1: the share of noise in the carrier, whose levels are not the carrier's (they hold while the noise plays);
    // n samples of channels from gridPos: the levels and the targets move once the grid's chunk is whole
    void updateWhitening (int n, int channels, float noiseHold)
    {
        whitenSamples += n;
        whitenValues += n * channels;
        whitenHold += (double) noiseHold * n;
        if (gridPos + n < kChunk)
            return;
        const int len = whitenSamples; // a whole chunk, or less when the whitening started within it
        const double h = whitenHold / len;
        double total = 0.0;
        for (int b = 0; b < nb; ++b)
        {
            const double mean = (double) carrierPw[b] / whitenValues;
            // the first chunk sets the levels (the low bands' slower followers would start them low)
            const double k = whitenFresh ? 1.0 : (1.0 - h) * (1.0 - std::exp (-len * carrierRate[b]));
            carrierPow[b] += k * (mean * synDensity[b] - carrierPow[b]);
            total += carrierPow[b];
        }
        clearWhitenSums();
        whitenFresh = false;
        const double overall = total / nb;
        glideTwo (whitenA, whitenNow, whitenAmount, chunkFollow, 1e-5f); // the amount, per chunk
        bool settled = whitenNow == 0.0f;
        for (int b = 0; b < nb; ++b)
        {
            float t = 1.0f;
            if (whitenNow > 0.0f && overall > 1e-18)
            {
                const double ratio = std::clamp (overall / std::max (carrierPow[b], 1e-30), 1.0 / 256.0, 256.0);
                t = (float) std::exp (0.5 * whitenNow * std::log (ratio));
            }
            whitenTarget[b] = t;
            settled = settled && whitenGain[b] == 1.0f && std::abs (whitenLag[b]) < 1e-6f;
        }
        if (settled)
            whitenLive = false;
    }

    // side: also the bands' alternating sum (even bands less odd ones, for Spread), or null
    void synthesise (const float* x, float* acc, States& st, int n, float* pw, bool ramp, float* side)
    {
        std::fill (acc, acc + n, 0.0f);
        if (ramp)
            synthesiseAt<true> (x, acc, st, n, pw, side);
        else
            synthesiseAt<false> (x, acc, st, n, pw, side);
    }

    template <bool Ramp>
    void synthesiseAt (const float* x, float* acc, States& st, int n, float* pw, float* side)
    {
        if (pw != nullptr)
            switch (ns)
            {
                case 1: synthesiseBands<1, true, Ramp> (x, acc, st, n, pw, side); break;
                case 2: synthesiseBands<2, true, Ramp> (x, acc, st, n, pw, side); break;
                default: synthesiseBands<4, true, Ramp> (x, acc, st, n, pw, side); break;
            }
        else
            switch (ns)
            {
                case 1: synthesiseBands<1, false, Ramp> (x, acc, st, n, pw, side); break;
                case 2: synthesiseBands<2, false, Ramp> (x, acc, st, n, pw, side); break;
                default: synthesiseBands<4, false, Ramp> (x, acc, st, n, pw, side); break;
            }
    }

    // Ramp: a formant glide, the sections' g and 1 / q and the band's gain move per sample from the current bands to
    // the targets (a and d follow them; any g, 1 / q > 0 is a stable SVF, so the ramp is too)
    // The bands of a whole number of quads are summed in four lanes (band b in lane b % 4, the lanes added once all
    // are in), the rest one after the other, on either path: the scalar path (setSimd (false), the tests' reference)
    // then adds in the SIMD path's order and gives its output bit for bit. With side, every band goes into the lanes
    // (lanes 0 and 2 hold the even bands, 1 and 3 the odd ones).
    template <int NS, bool Measure, bool Ramp>
    void synthesiseBands (const float* x, float* acc, States& st, int n, float* pw, float* side)
    {
        const int lanes = side != nullptr ? nb : nb / 4 * 4, quads = quadBands();
        if (lanes > 0)
        {
            std::fill (accQuad, accQuad + 4 * n, 0.0f);
            for (int b = 0; b < quads; b += 4)
                synthesiseQuad<NS, Measure, Ramp> (x, st, b, n, pw);
            for (int b = quads; b < lanes; ++b)
                synthesiseBand<NS, Measure, Ramp> (x, accQuad + (b & 3), 4, st, b, n, pw);
            for (int i = 0; i < n; ++i)
                acc[i] += simd::reduce (load4 (accQuad + 4 * i));
            if (side != nullptr)
                for (int i = 0; i < n; ++i)
                {
                    const float* q = accQuad + 4 * i;
                    side[i] = (q[0] + q[2]) - (q[1] + q[3]);
                }
        }
        for (int b = lanes; b < nb; ++b)
            synthesiseBand<NS, Measure, Ramp> (x, acc, 1, st, b, n, pw);
    }

    // band b alone, added into acc[i * stride]
    template <int NS, bool Measure, bool Ramp>
    void synthesiseBand (const float* x, float* acc, int stride, States& st, int b, int n, float* pw)
    {
        const float step = 1.0f / (float) kChunk; // a formant ramp runs across the grid's chunk
        float s1[NS], s2[NS], g[NS], a[NS], d[NS], r2[NS], dg[NS], dr[NS];
        for (int s = 0; s < NS; ++s)
        {
            s1[s] = st.s1[s][b];
            s2[s] = st.s2[s][b];
            g[s] = synG[s][b];
            a[s] = synA[s][b];
            d[s] = synD[s][b];
            r2[s] = synR2[s][b];
            if constexpr (Ramp)
            {
                dg[s] = (tgtG[s][b] - g[s]) * step;
                dr[s] = (tgtR2[s][b] - r2[s]) * step;
            }
        }
        const float og0 = synOut[b] / kRef, dog = Ramp ? (tgtOut[b] / kRef - og0) * step : 0.0f;
        const float* e = envBuf[b];
        float power = 0.0f;
        for (int i = 0; i < n; ++i)
        {
            float y = x[i];
            if constexpr (Ramp)
            {
                const float t = (float) (gridPos + i + 1);
                for (int s = 0; s < NS; ++s)
                {
                    const float gi = synG[s][b] + dg[s] * t, ri = synR2[s][b] + dr[s] * t;
                    y = svf (y, s1[s], s2[s], gi, ri + gi, 1.0f / (1.0f + ri * gi + gi * gi), ri);
                }
            }
            else
                for (int s = 0; s < NS; ++s)
                    y = svf (y, s1[s], s2[s], g[s], a[s], d[s], r2[s]);
            if constexpr (Measure)
                power += y * y;
            if constexpr (Ramp)
                acc[i * stride] += y * e[i] * (og0 + dog * (float) (gridPos + i + 1));
            else
                acc[i * stride] += y * e[i] * og0;
        }
        if constexpr (Measure)
            pw[b] += power;
        for (int s = 0; s < NS; ++s)
        {
            st.s1[s][b] = s1[s];
            st.s2[s][b] = s2[s];
        }
    }

    // the synthesis of bands b .. b + 3 at once into accQuad (four lanes a sample, summed once all bands are in):
    // the scalar loop's arithmetic lane for lane but for the order of the bands' sum
    template <int NS, bool Measure, bool Ramp>
    void synthesiseQuad (const float* x, States& st, int b, int n, float* pw)
    {
        using simd::float4;
        const float step = 1.0f / (float) kChunk; // a formant ramp runs across the grid's chunk
        float4 s1[NS], s2[NS], g[NS], a[NS], d[NS], r2[NS], dg[NS], dr[NS];
        for (int s = 0; s < NS; ++s)
        {
            s1[s] = load4 (&st.s1[s][b]);
            s2[s] = load4 (&st.s2[s][b]);
            g[s] = load4 (&synG[s][b]);
            a[s] = load4 (&synA[s][b]);
            d[s] = load4 (&synD[s][b]);
            r2[s] = load4 (&synR2[s][b]);
            if constexpr (Ramp)
            {
                dg[s] = (load4 (&tgtG[s][b]) - g[s]) * float4 (step);
                dr[s] = (load4 (&tgtR2[s][b]) - r2[s]) * float4 (step);
            }
        }
        const float4 ref (kRef), one (1.0f);
        const float4 og0 = load4 (&synOut[b]) / ref;
        const float4 dog = Ramp ? (load4 (&tgtOut[b]) / ref - og0) * float4 (step) : float4 (0.0f);
        const float* e0 = envBuf[b];
        const float* e1 = envBuf[b + 1];
        const float* e2 = envBuf[b + 2];
        const float* e3 = envBuf[b + 3];
        float4 power (0.0f);
        for (int i = 0; i < n; ++i)
        {
            float4 y (x[i]);
            if constexpr (Ramp)
            {
                const float4 t ((float) (gridPos + i + 1));
                for (int s = 0; s < NS; ++s)
                {
                    const float4 gi = g[s] + dg[s] * t, ri = r2[s] + dr[s] * t;
                    y = svf (y, s1[s], s2[s], gi, ri + gi, one / (one + ri * gi + gi * gi), ri);
                }
            }
            else
                for (int s = 0; s < NS; ++s)
                    y = svf (y, s1[s], s2[s], g[s], a[s], d[s], r2[s]);
            if constexpr (Measure)
                power = power + y * y;
            const float lanes[4] = { e0[i], e1[i], e2[i], e3[i] };
            const float4 e = load4 (lanes);
            float4 out;
            if constexpr (Ramp)
                out = y * e * (og0 + dog * float4 ((float) (gridPos + i + 1)));
            else
                out = y * e * og0;
            simd::unchecked_store (load4 (accQuad + 4 * i) + out, accQuad + 4 * i);
        }
        if constexpr (Measure)
        {
            float p[4];
            simd::unchecked_store (power, p);
            for (int k = 0; k < 4; ++k)
                pw[b + k] += p[k];
        }
        for (int s = 0; s < NS; ++s)
        {
            simd::unchecked_store (s1[s], &st.s1[s][b]);
            simd::unchecked_store (s2[s], &st.s2[s][b]);
        }
    }

    // Depth: the envelopes raised to the power depth (0 flat, 2 doubled contrast in dB), scaled back to the voice's
    // overall power (bands weighted by their width, their centre: log spaced); computed every kDepthStep samples of
    // the stream's grid, every kDepthGlideStep while the depth glides (its bends there would click), and interpolated
    // over the step. A step takes its target at its first sample, so a block that ends within it leaves the rest of
    // the same line to the next block: any block plays as one (a target at the step's end was not there yet, and the
    // line drawn to the block's last sample differed with the blocks). The glide is two one-poles of 10 ms in a row,
    // so it starts without a corner (one alone made highs at -60 dB on a jump)
    void applyDepth (int n)
    {
        for (int j = 0; j < n;)
        {
            if (depthAt >= depthLen)
            {
                const bool gliding = depthNow != depthTarget || depthMid != depthTarget;
                const int step = gliding ? kDepthGlideStep : kDepthStep, p = gridPos + j;
                depthLen = step - p % step;
                depthAt = 0;
                if (gliding && p % kDepthGlideStep == 0)
                    glideTwo (depthMid, depthNow, depthTarget, depthFollow, 1e-5f);
                std::copy (depthEnv, depthEnv + nb, depthFrom);
                if (depthNow == 1.0f)
                    for (int b = 0; b < nb; ++b)
                        depthEnv[b] = envBuf[b][j];
                else
                {
                    double s2 = 0.0, s2d = 0.0;
                    for (int b = 0; b < nb; ++b)
                    {
                        const float e = std::max (envBuf[b][j], 1e-12f);
                        const float d = std::exp (depthNow * std::log (e));
                        s2 += centres[b] * (double) e * e;
                        s2d += centres[b] * (double) d * d;
                        depthEnv[b] = d;
                    }
                    const float k = s2 < 1e-24 || s2d <= 0.0 ? 0.0f : (float) std::sqrt (s2 / s2d);
                    for (int b = 0; b < nb; ++b)
                        depthEnv[b] *= k;
                }
            }
            const int len = std::min (depthLen - depthAt, n - j);
            const float w = 1.0f / (float) depthLen;
            for (int b = 0; b < nb; ++b)
            {
                float* e = envBuf[b] + j;
                const float e0 = depthFrom[b], de = (depthEnv[b] - e0) * w;
                for (int i = 0; i < len; ++i)
                    e[i] = e0 + de * (float) (depthAt + i + 1);
            }
            depthAt += len;
            j += len;
        }
    }

    // the depth's step starts again (from where the envelopes are)
    void restartDepth() { depthAt = depthLen = 0; }

    void resetGate()
    {
        gateMs = 0.0f;
        gateHold = 0;
        gateOpen = false;
        gateGain = gateDb > -120.0 ? 0.0f : 1.0f;
    }

    // Gate: the voice's 5 ms mean square against the open and close levels, the output's gain gliding to 1 or 0
    void applyGate (const float* voice, int n, bool stereo, bool frozen)
    {
        const bool on = gateDb > -120.0;
        bool unity = true;
        for (int i = 0; i < n; ++i)
        {
            const float x = finiteOrZero (voice[i]);
            gateMs += gateFollow * (x * x - gateMs);
            if (! on || gateMs > gateOpenMs || (gateOpen && gateMs >= gateCloseMs))
            {
                gateOpen = true;
                gateHold = gateHoldN;
            }
            else if (gateOpen)
            {
                if (gateHold > 0)
                    --gateHold;
                else
                    gateOpen = false;
            }
            const float to = gateOpen ? 1.0f : 0.0f;
            const float g = gateGain + (gateOpen ? gateRise : gateFall) * (to - gateGain);
            gateGain = std::abs (to - g) < 1e-4f || g == gateGain ? to : g; // a long fall stalls short of 0 too
            gateBuf[i] = frozen ? 1.0f - (1.0f - gateGain) * (1.0f - freezeBuf[i]) : gateGain; // exactly 1 frozen
            unity = unity && gateBuf[i] == 1.0f;
        }
        if (unity)
            return;
        for (int i = 0; i < n; ++i)
            accL[i] *= gateBuf[i];
        if (stereo)
            for (int i = 0; i < n; ++i)
                accR[i] *= gateBuf[i];
    }

    // Freeze, band levels and matrix. Every glide is two one-poles of 10 ms in a row (no corner where it starts: one
    // alone clicks) or a smoothstep, per sample; nothing runs at rest past a compare per chunk
    void resetShaping()
    {
        freeze1 = freeze2 = freezeOn ? 1.0f : 0.0f;
        holdPending = freezeOn;
        capturePending = 0;
        std::fill (hold, hold + kMaxBands, 0.0f);
        frozenTargets();
        std::copy (frozenTarget, frozenTarget + kMaxBands, frozenMid);
        std::copy (frozenTarget, frozenTarget + kMaxBands, frozenNow);
        frozenDirty = frozenMoving = false;
        frozenSnap = true; // the first freeze starts on its levels, as a fresh bank's does
        std::copy (levelTarget, levelTarget + kMaxBands, level1);
        std::copy (levelTarget, levelTarget + kMaxBands, level2);
        levelsDirty = levelsMoving = false;
        snapRoute();
    }

    void frozenTargets()
    {
        for (int b = 0; b < kMaxBands; ++b)
            frozenTarget[b] = freezeAB ? slots[0][b] + morph * (slots[1][b] - slots[0][b]) : hold[b];
    }

    // the freeze: each band's frozen level (the hold, or slot A morphed into B) glides to its target while it moves;
    // the freeze amount crossfades the live and the frozen levels; returns whether the freeze plays
    bool applyFreeze (int n)
    {
        if (capturePending != 0) // the live levels, before anything holds them
        {
            for (int k = 0; k < 2; ++k)
                if ((capturePending & (1 << k)) != 0)
                    for (int b = 0; b < nb; ++b)
                        slots[k][b] = envBuf[b][0];
            capturePending = 0;
            frozenDirty = true;
        }
        if (holdPending)
        {
            for (int b = 0; b < nb; ++b)
                hold[b] = envBuf[b][0];
            holdPending = false;
            frozenDirty = true;
        }
        if (! freezeOn && freeze1 == 0.0f && freeze2 == 0.0f)
            return false;
        if (frozenDirty)
        {
            frozenTargets();
            frozenDirty = false;
            frozenMoving = true;
        }
        if (frozenSnap || (freeze1 == 0.0f && freeze2 == 0.0f)) // not heard yet: start where they go
        {
            std::copy (frozenTarget, frozenTarget + nb, frozenMid);
            std::copy (frozenTarget, frozenTarget + nb, frozenNow);
            frozenMoving = frozenSnap = false;
        }
        const float to = freezeOn ? 1.0f : 0.0f;
        bool full = true;
        for (int i = 0; i < n; ++i)
        {
            if (freeze1 != to || freeze2 != to)
                glideTwo (freeze1, freeze2, to, shapeFollow, 1e-5f);
            freezeBuf[i] = freeze2;
            full = full && freeze2 == 1.0f;
        }
        for (int b = 0; b < nb; ++b)
        {
            float* e = envBuf[b];
            if (frozenMoving)
            {
                const float t = frozenTarget[b], tol = 1e-5f * t + 1e-9f;
                float fm = frozenMid[b], fz = frozenNow[b];
                for (int i = 0; i < n; ++i)
                {
                    if (fm != t || fz != t)
                        glideTwo (fm, fz, t, shapeFollow, tol);
                    e[i] += (fz - e[i]) * freezeBuf[i];
                }
                frozenMid[b] = fm;
                frozenNow[b] = fz;
            }
            else if (full)
                std::fill (e, e + n, frozenNow[b]);
            else
                for (int i = 0; i < n; ++i)
                    e[i] += (frozenNow[b] - e[i]) * freezeBuf[i];
        }
        if (frozenMoving)
        {
            bool settled = true;
            for (int b = 0; b < nb && settled; ++b)
                settled = frozenMid[b] == frozenTarget[b] && frozenNow[b] == frozenTarget[b];
            frozenMoving = ! settled;
        }
        return true;
    }

    // a frozen voice's unvoiced path fades with the freeze (the held vowel plays on the carrier alone)
    void freezeVote (int n)
    {
        float sum = 0.0f;
        for (int i = 0; i < n; ++i)
        {
            uBuf[i] *= 1.0f - freezeBuf[i];
            sum += uBuf[i];
        }
        uLast = uBuf[n - 1];
        uMean = sum / (float) n;
    }

    // the routing of a matrix: per synthesis band, the voice band it plays (-1: none)
    void routeOf (const VocoderMatrix& m, int* src) const
    {
        int perm[kMaxBands];
        for (int p = 0; p < nb; ++p)
            perm[p] = p;
        if (m.scramble > 0.0)
        {
            double key[kMaxBands];
            for (int p = 0; p < nb; ++p)
                key[p] = p + m.scramble * nb * (2.0 * hash01 (m.seed, (uint64_t) p, 0x5C4Au) - 1.0);
            std::sort (perm, perm + nb, [&key] (int a, int b) { return key[a] < key[b] || (key[a] == key[b] && a < b); });
        }
        for (int j = 0; j < nb; ++j)
        {
            int p = j - m.shift;
            if (p < 0 || p >= nb)
            {
                src[j] = -1;
                continue;
            }
            if (m.invert)
                p = nb - 1 - p;
            src[j] = perm[p];
        }
    }

    bool routeIsIdentity() const
    {
        for (int j = 0; j < nb; ++j)
            if (routeTo[j] != j)
                return false;
        return true;
    }

    void snapRoute()
    {
        routeOf (matrixSet, routeTo);
        std::copy (routeTo, routeTo + nb, routeFrom);
        routeX = 1.0;
        routeDirty = false;
        routeIdentity = routeIsIdentity();
    }

    // the band matrix: synthesis band j plays voice band routeTo[j]; a change crossfades from the routing before
    // (smoothstep, per sample, 20 ms); a change during the crossfade follows when it ends
    void applyMatrix (int n)
    {
        if (routeDirty && routeX >= 1.0)
        {
            int next[kMaxBands];
            routeOf (matrixSet, next);
            routeDirty = false;
            if (! std::equal (next, next + nb, routeTo))
            {
                std::copy (routeTo, routeTo + nb, routeFrom);
                std::copy (next, next + nb, routeTo);
                routeX = 0.0;
                routeIdentity = routeIsIdentity();
            }
        }
        const bool fading = routeX < 1.0;
        if (! fading && routeIdentity)
            return;
        for (int b = 0; b < nb; ++b)
            std::copy (envBuf[b], envBuf[b] + n, routeBuf[b]);
        if (fading)
        {
            float w[kChunk];
            for (int i = 0; i < n; ++i)
            {
                routeX = std::min (1.0, routeX + routeStep);
                w[i] = (float) (routeX * routeX * (3.0 - 2.0 * routeX));
            }
            for (int j = 0; j < nb; ++j)
            {
                const float* a = routeFrom[j] >= 0 ? routeBuf[routeFrom[j]] : nullptr;
                const float* c = routeTo[j] >= 0 ? routeBuf[routeTo[j]] : nullptr;
                float* e = envBuf[j];
                for (int i = 0; i < n; ++i)
                {
                    const float ea = a != nullptr ? a[i] : 0.0f, ec = c != nullptr ? c[i] : 0.0f;
                    e[i] = ea + (ec - ea) * w[i];
                }
            }
            return;
        }
        for (int j = 0; j < nb; ++j)
        {
            if (routeTo[j] >= 0)
                std::copy (routeBuf[routeTo[j]], routeBuf[routeTo[j]] + n, envBuf[j]);
            else
                std::fill (envBuf[j], envBuf[j] + n, 0.0f);
        }
    }

    // the band levels, per synthesis band, gliding while they move
    void applyLevels (int n)
    {
        if (levelsDirty)
        {
            levelsDirty = false;
            levelsMoving = true;
        }
        bool settled = true;
        for (int j = 0; j < nb; ++j)
        {
            const float t = levelTarget[j];
            float* e = envBuf[j];
            if (! levelsMoving || (level1[j] == t && level2[j] == t))
            {
                if (level2[j] != 1.0f)
                    for (int i = 0; i < n; ++i)
                        e[i] *= level2[j];
                continue;
            }
            float l1 = level1[j], l2 = level2[j];
            for (int i = 0; i < n; ++i)
            {
                if (l1 != t || l2 != t)
                    glideTwo (l1, l2, t, shapeFollow, 1e-6f * t);
                e[i] *= l2;
            }
            if (l1 != t || l2 != t)
                settled = false;
            level1[j] = l1;
            level2[j] = l2;
        }
        if (settled)
            levelsMoving = false;
    }

    // a per-band state carried to another layout, interpolated in log frequency from the old centres
    // the slots, the freeze's and the voice's levels read at the new bands, between the two old bands around each
    // (on a log scale; one walk for all of them, no libm call: this runs on the audio thread at a layout's switch)
    void remapBands (const double* oldLog, int oldN, int oldNs)
    {
        int lo[kMaxBands], hi[kMaxBands];
        double frac[kMaxBands];
        int i = 0;
        for (int b = 0; b < nb; ++b)
        {
            const double c = logCentres[b];
            if (c <= oldLog[0])
            {
                lo[b] = hi[b] = 0;
                frac[b] = 0.0;
            }
            else if (c >= oldLog[oldN - 1])
            {
                lo[b] = hi[b] = oldN - 1;
                frac[b] = 0.0;
            }
            else
            {
                while (oldLog[i + 1] < c) // the centres rise: the walk never goes back
                    ++i;
                lo[b] = i;
                hi[b] = i + 1;
                frac[b] = (c - oldLog[i]) / (oldLog[i + 1] - oldLog[i]);
            }
        }
        float out[kMaxBands];
        for (float* v : { slots[0], slots[1], hold, frozenTarget, frozenMid, frozenNow, env, depthEnv })
        {
            for (int b = 0; b < nb; ++b)
                out[b] = (float) (v[lo[b]] + frac[b] * (v[hi[b]] - v[lo[b]]));
            std::copy (out, out + nb, v);
        }
        // The filters' states too (F-2162): from rest, the new analysis filters met the voice as if it began there,
        // a step that every band caught, the high ones too, and their envelopes let the carrier's top in on their
        // release: a burst under a sine 10 to 100 ms after the change (the fade's hold hid the first 10 ms), up to
        // -39 dB at 192 kHz (Width 0.5 -> 2), more as the rate rose. Carried from the old bands around each new one,
        // the filters keep the voice's past and only settle within their own band. A section the old layout did not
        // run starts from rest: its input is its band already
        for (States* st : { &voiceState, &voiceStateQ, &leftState, &rightState })
            for (int s = 0; s < kMaxSections; ++s)
                for (float* v : { st->s1[s], st->s2[s] })
                {
                    for (int b = 0; b < nb; ++b)
                        out[b] = s < oldNs ? (float) (v[lo[b]] + frac[b] * (v[hi[b]] - v[lo[b]])) : 0.0f;
                    std::copy (out, out + nb, v);
                    std::fill (v + nb, v + kMaxBands, 0.0f);
                }
    }

    void resetUnvoiced()
    {
        pitch.reset();
        hits.reset();
        hitsSeen = 0;
        clock = 0;
        u = uLast = burst = 0.0f;
        burstLeft = pendingLeft = pendingAt = 0;
        zcrHz = 0.0;
        zcrHp = zcrLast = 0.0f;
        zcrSign = 0;
        uMean = uVote = 0.0f;
        burstFrom = -1;
        cueCrossings = cueSamples = 0;
        cueEnergy = voiceLevel = voiceFloor = 0.0;
        attackLeft = 0;
        carrierLevel = -1.0;
        carrierSum = 0.0;
        carrierValues = carrierSamples = 0;
        for (auto& f : directHp)
            f.reset();
    }

    static float ramp (double x) { return (float) std::clamp (x, 0.0, 1.0); }

    // Three cues, each 0 (voiced) .. 1 (unvoiced), gathered over each chunk of the grid and voted on once it is whole,
    // whatever the blocks (F-2033: a vote per piece of a block followed the host's blocks): the pitch follower found no
    // pitch; the zero crossings (a vowel crosses under 1.5 kHz, a sibilant over 4 kHz); the bank's bands above 3 kHz
    // against those under 1 kHz (-24 dB .. -8 dB: on ten real voices, F-2090, fricatives read -10.7 dB (median), a
    // third of them under -12 dB, vowels -32 dB). Two of three make a sound unvoiced at Sens 50 % (the pitch follower
    // lags by 30 ms, the other two by a few ms, so a vowel after an "s" comes back as fast as they do). The pitch
    // follower finds no pitch in the first 30 ms of a sound, nor in silence (under -50 dBFS), and the bank's narrow low
    // bands ring up slower than its wide high ones, so the first 5 ms of any sound read its highs only 8 .. 13 dB under
    // its lows: for the pitch follower's window after the voice rises by 6 dB (10 ms against 60 ms), and in silence,
    // the stronger of the other two votes alone (the pitch cue made every attack noisy where one cue is enough,
    // F-2090): the highs' balance counts only as far as the crossings back it, so a vowel's attack stays voiced at any
    // Sens, and an "s" or a breathy fricative from silence, loud or quiet, opens at once. The crossfade
    // glides to the last vote per sample (Speed), one chunk of the grid behind the cues; a plosive's burst (HitDetector
    // above 5 kHz) opens it at once for 4 ms (one chunk late too, at the burst's place in it), then lets it go in 10 ms.
    void detectUnvoiced (const float* voice, int n)
    {
        // the crossfade, per sample
        for (int i = 0; i < n; ++i)
        {
            if (gridPos + i == burstFrom)
                burstLeft = burstHold;
            if (burstLeft > 0)
            {
                burst = 1.0f;
                --burstLeft;
            }
            else
                burst *= burstFall;
            u += glide * (uVote - u);
            uBuf[i] = std::max (u, burst);
        }
        uLast = uBuf[n - 1];
        float sum = 0.0f;
        for (int i = 0; i < n; ++i)
            sum += uBuf[i];
        uMean = sum / (float) n;
        // the cues of this piece
        pitch.process (voice, n);
        hits.process (voice, voice, n, clock);
        clock += n;
        // zero crossings of the voice above 100 Hz (no DC or rumble), hysteresis at -80 dBFS
        for (int i = 0; i < n; ++i)
        {
            const float x = finiteOrZero (voice[i]);
            zcrHp = zcrPole * (zcrHp + x - zcrLast);
            zcrLast = x;
            cueEnergy += (double) x * x;
            const int sign = zcrHp > 1e-4f ? 1 : zcrHp < -1e-4f ? -1 : 0;
            if (sign != 0 && sign != zcrSign)
            {
                cueCrossings += zcrSign != 0 ? 1 : 0;
                zcrSign = sign;
            }
        }
        cueSamples += n;
        if (gridPos + n == kChunk)
            voteUnvoiced();
    }

    // the vote on a whole chunk of the grid (or what the path saw of it, when it started within it), for the next one
    void voteUnvoiced()
    {
        const int len = cueSamples;
        const int64_t start = clock - len;
        int hitAt = len;
        for (; hitsSeen < hits.hits(); ++hitsSeen)
            if (hitsSeen >= hits.hits() - HitDetector::kLog)
                hitAt = std::min (hitAt, (int) std::clamp<int64_t> (hits.hit (hitsSeen).detected - start, 0, len - 1));
        if (hitAt < len)
        {
            pendingAt = kChunk - len + hitAt; // its place on the grid
            pendingLeft = burstHold + hitAt; // the bands have 4 ms to show a burst's balance
        }
        const double perSecond = 0.5 * cueCrossings * rate / len; // as a frequency: two crossings a period
        zcrHz += zcrFollow * ((double) len / kChunk) * (perSecond - zcrHz);
        double hi = 0.0, lo = 0.0;
        int nh = 0, nl = 0;
        for (int b = 0; b < nb; ++b)
        {
            const double e = (double) env[b] * env[b];
            if (centres[b] >= 3000.0)
                hi += e, ++nh;
            else if (centres[b] <= 1000.0)
                lo += e, ++nl;
        }
        float cueRatio = 0.0f;
        double ratioDb = -300.0;
        if (nh > 0 && nl > 0 && hi + lo > 1e-14) // under -140 dB: silence, no vote
        {
            ratioDb = 10.0 * std::log10 ((hi / nh + 1e-30) / (lo / nl + 1e-30));
            cueRatio = ramp ((ratioDb - kRatioFromDb) / (kRatioToDb - kRatioFromDb));
        }
        // a hit above 5 kHz is a plosive's burst only where the highs come within 6 dB of the lows (a vowel's pitch
        // pulses have highs too, after an "s" they read as hits)
        burstFrom = -1;
        if (pendingLeft > 0)
        {
            if (ratioDb >= -6.0)
            {
                burstFrom = pendingAt;
                pendingLeft = 0;
            }
            else
                pendingLeft -= len;
            pendingAt = 0;
        }
        const float cueZcr = ramp ((zcrHz - 1500.0) / 2500.0); // crossings as a frequency, 1.5 .. 4 kHz
        // the voice's level, 10 ms, against its floor (rising in 60 ms, falling as fast): a rise of 6 dB is an attack
        const double scale = (double) len / kChunk, ms = cueEnergy / len;
        voiceLevel += voiceFast * scale * (ms - voiceLevel);
        voiceFloor += (voiceLevel > voiceFloor ? voiceSlowRise : voiceFast) * scale * (voiceLevel - voiceFloor);
        attackLeft = voiceLevel > 4.0 * voiceFloor + 1e-12 ? pitchSettle : std::max (0, attackLeft - len);
        const float cuePitch = pitch.voiced() ? 0.0f : 1.0f;
        // a bright vowel's highs come within 8 dB of its lows as a fricative's do, but its crossings follow its pitch
        // (under 1.5 kHz) where a fricative's pass 1.75 kHz: the highs' balance counts as far as the crossings back it
        // (alone it turned bright vowels and vowel attacks to noise)
        const float ratioVote = ramp (cueZcr * 10.0f) * cueRatio;
        // in a voice's first 30 ms and under -50 dBFS the pitch follower reads "unvoiced" whatever the sound: the
        // stronger of the other two cues votes alone there (the crossings alone missed breathy fricatives)
        const bool starting = attackLeft > 0 || voiceLevel < kQuietLevel;
        const float score = starting ? std::max (cueZcr, ratioVote) : (cuePitch + cueZcr + ratioVote) / 3.0f;
        uVote = ramp ((score - (0.75f - 0.5f * sens)) * 4.0f + 0.5f);
        cueCrossings = cueSamples = 0;
        cueEnergy = 0.0;
    }

    // the carrier's level (mean square, 50 ms) per chunk of the grid, whatever the blocks: the first whole chunk sets it,
    // the noise is silent before (so is the crossfade, until the first vote); it goes on while the bank rests (a mean
    // square, the only work then), so the noise of the first sound after a rest is set by the carrier playing then
    void followCarrierLevel (const float* cl, const float* cr, int n)
    {
        for (int i = 0; i < n; ++i)
        {
            const double l = guardIn (cl[i]), r = cr != nullptr ? guardIn (cr[i]) : 0.0f; // at rest the inputs come unguarded
            carrierSum += l * l + r * r;
        }
        carrierValues += n * (cr != nullptr ? 2 : 1);
        carrierSamples += n;
        if (gridPos + n < kChunk)
            return;
        double ms = carrierSum / carrierValues;
        if (! std::isfinite (ms))
            ms = 0.0;
        if (carrierLevel < 0.0)
            carrierLevel = ms;
        else
            carrierLevel += levelFollow * ((double) carrierSamples / kChunk) * (ms - carrierLevel);
        carrierSum = 0.0;
        carrierValues = carrierSamples = 0;
    }

    // the crossfade's share that goes to noise (uNoise, its mean uNoiseMean): the crossfade itself while Noise is on,
    // faded out and in with Noise off and on (the carrier's duck releases with the noise); false once nothing is left
    bool noiseShare (int n)
    {
        const float to = noiseGain > 0.0f ? 1.0f : 0.0f;
        if (noiseFadeA == to && noiseFade == to)
        {
            if (to == 0.0f)
                return false;
            std::copy (uBuf, uBuf + n, uNoise);
            uNoiseMean = uMean; // the same sum, the same mean
            return true;
        }
        float sum = 0.0f;
        for (int i = 0; i < n; ++i)
        {
            glideTwo (noiseFadeA, noiseFade, to, shapeFollow, 1e-6f);
            uNoise[i] = uBuf[i] * noiseFade;
            sum += uNoise[i];
        }
        uNoiseMean = sum / (float) n;
        return true;
    }

    // the carrier gives way to white noise at its own level (times Noise; the density of white noise at that level at
    // 48 kHz, so the noise keeps its share at any rate), per sample; Noise glides (held while it fades out)
    void mixNoise (const float* cl, const float* cr, int n)
    {
        const float carrier = (float) std::sqrt (std::max (carrierLevel, 0.0) * (rate / kDensityRate)); // -1: none yet
        const bool moving = noiseGain > 0.0f && (noiseA != noiseGain || noiseNow != noiseGain);
        if (moving)
            for (int i = 0; i < n; ++i)
            {
                glideTwo (noiseA, noiseNow, noiseGain, shapeFollow, 1e-6f);
                noiseLevel[i] = noiseNow * carrier;
            }
        else
            std::fill (noiseLevel, noiseLevel + n, noiseNow * carrier);
        for (int i = 0; i < n; ++i)
            carrierMixL[i] = cl[i] * (1.0f - uNoise[i]) + noiseLevel[i] * uNoise[i] * noiseL.next();
        if (cr != nullptr)
            for (int i = 0; i < n; ++i)
                carrierMixR[i] = cr[i] * (1.0f - uNoise[i]) + noiseLevel[i] * uNoise[i] * noiseR.next();
    }

    // the voice's highs (4th-order high-pass at Direct HP) on unvoiced sounds and plosives; Direct glides
    void addDirect (const float* voice, int n, bool stereo)
    {
        const bool moving = directA != directGain || directNow != directGain;
        for (int i = 0; i < n; ++i)
        {
            if (moving)
                glideTwo (directA, directNow, directGain, shapeFollow, 1e-6f);
            const float h = directHp[1].highPass (directHp[0].highPass (voice[i])) * directNow * uBuf[i];
            accL[i] += h;
            if (stereo)
                accR[i] += h;
        }
    }

    // Spread: the bands' sum M and alternating sum S of each side rotated, L = c M + s S, R = c M - s S (a stereo
    // carrier: each side its own M and S), c = cos (pi / 4 x), s = sin (pi / 4 x); the amount glides per sample (two
    // one-poles, 10 ms) and c, s follow it per sample while it moves (c and s ramped per chunk had corners every 64
    // samples: a click at -85 dB on a spread gesture, F-2001)
    void pan (int n, bool stereoCarrier)
    {
        const float* mr = stereoCarrier ? accR : accL;
        const float* sr = stereoCarrier ? sideR : sideL;
        for (int i = 0; i < n; ++i)
        {
            if (spreadA != spreadTarget || spreadNow != spreadTarget)
            {
                glideTwo (spreadA, spreadNow, spreadTarget, shapeFollow, 1e-6f);
                panC = (float) std::cos (0.25 * kPi * spreadNow);
                panS = (float) std::sin (0.25 * kPi * spreadNow);
            }
            const float l = panC * accL[i] + panS * sideL[i], r = panC * mr[i] - panS * sr[i];
            accL[i] = l;
            accR[i] = r;
        }
    }

    void snapSpread()
    {
        spreadA = spreadNow = spreadTarget;
        panC = (float) std::cos (0.25 * kPi * spreadNow);
        panS = (float) std::sin (0.25 * kPi * spreadNow);
    }

    void snapUnvoicedGains()
    {
        noiseA = noiseNow = noiseGain;
        noiseFadeA = noiseFade = noiseGain > 0.0f ? 1.0f : 0.0f;
        directA = directNow = directGain;
    }

    // A new layout on a playing bank (startLayout): the old bands play on beside the new ones, alone for 10 ms (the new
    // bands' filters and envelopes take the old bands' states by frequency, F-2162, but a band far from its old
    // neighbours needs 15 to 20 ms to reach its level: from rest, under a shorter hold, the sum dipped 7 to 13 dB),
    // then fade into them over 10 ms (a smoothstep), per sample. Their own analysis goes on, so they follow the voice
    // as they would have: an onset or a stop within the fade is heard at once (held levels missed an onset by 52 to 56
    // dB for 10 ms). Each band's level is the one it had times its voice band's envelope over the envelope then (the
    // rest of the chain, levels, matrix and whitening, taken as it was); under a depth, the voice's overall level over
    // the one then (a quiet band the depth lifted would overshoot); under a freeze, the level it had. The fade costs
    // about one more bank while it lasts, nothing after.
    void fadeOldBands (const float* cl, const float* cr, int n, bool spreading)
    {
        swapBands();
        if (fadeMode == FadeMode::hold)
            for (int b = 0; b < nb; ++b)
                std::fill (envBuf[b], envBuf[b] + n, fadeGain[b]);
        else
        {
            swapAnalysis();
            switch (ns)
            {
                case 1: analyseBands<1> (n); break;
                case 2: analyseBands<2> (n); break;
                default: analyseBands<4> (n); break;
            }
            swapAnalysis();
            if (fadeMode == FadeMode::overall)
            {
                float r[kChunk] {};
                for (int b = 0; b < nb; ++b)
                    for (int i = 0; i < n; ++i)
                        r[i] += envBuf[b][i] * envBuf[b][i];
                for (int i = 0; i < n; ++i)
                    r[i] = std::sqrt (r[i] * fadeRefInv);
                for (int b = 0; b < nb; ++b)
                    for (int i = 0; i < n; ++i)
                        envBuf[b][i] = fadeGain[b] * r[i];
            }
            else if (fadeIdentity)
            {
                for (int b = 0; b < nb; ++b)
                    for (int i = 0; i < n; ++i)
                        envBuf[b][i] *= fadeScale[b];
            }
            else
            {
                for (int b = 0; b < nb; ++b)
                    std::copy (envBuf[b], envBuf[b] + n, routeBuf[b]);
                const float w = fadeRouteW;
                for (int j = 0; j < nb; ++j)
                {
                    const float* a = fadeFrom[j] >= 0 ? routeBuf[fadeFrom[j]] : nullptr;
                    const float* c = fadeTo[j] >= 0 ? routeBuf[fadeTo[j]] : nullptr;
                    for (int i = 0; i < n; ++i)
                    {
                        const float ea = a != nullptr ? a[i] : 0.0f, ec = c != nullptr ? c[i] : 0.0f;
                        envBuf[j][i] = fadeScale[j] * (ea + (ec - ea) * w);
                    }
                }
            }
        }
        for (int b = 0; fadeMode != FadeMode::band && b < nb; ++b) // see followSlope
        {
            float c = fadeC[b], dc = fadeDc[b];
            float* e = envBuf[b];
            for (int i = 0; i < n; ++i)
            {
                c += dc;
                dc *= fadeGlide;
                e[i] *= c;
            }
            fadeC[b] = c;
            fadeDc[b] = dc;
        }
        synthesise (cl, fadeL, fadeLeft, n, nullptr, false, spreading ? fadeSideL : nullptr);
        if (cr != nullptr)
            synthesise (cr, fadeR, fadeRight, n, nullptr, false, spreading ? fadeSideR : nullptr);
        swapBands();
        for (int i = 0; i < n; ++i)
        {
            float g = 0.0f;
            if (fadeHold > 0)
                --fadeHold;
            else
            {
                fadePos = std::min (fadePos + fadeStep, 1.0f);
                g = fadePos * fadePos * (3.0f - 2.0f * fadePos);
            }
            accL[i] = fadeL[i] + g * (accL[i] - fadeL[i]);
            if (cr != nullptr)
                accR[i] = fadeR[i] + g * (accR[i] - fadeR[i]);
            if (spreading)
            {
                sideL[i] = fadeSideL[i] + g * (sideL[i] - fadeSideL[i]);
                if (cr != nullptr)
                    sideR[i] = fadeSideR[i] + g * (sideR[i] - fadeSideR[i]);
            }
        }
        if (fadeHold == 0 && fadePos == 1.0f)
            layoutFade = false;
    }

    // the synthesis bands that play and the old ones of a fade trade places (synthesise () reads the first)
    void swapBands()
    {
        std::swap (synG, fadeG);
        std::swap (synA, fadeA);
        std::swap (synD, fadeD);
        std::swap (synR2, fadeR2);
        std::swap (synOut, fadeOut);
        std::swap (nb, fadeNb);
        std::swap (ns, fadeNs);
    }

    // the analysis that plays and the old one of a fade trade places (analyseBands () reads the first)
    void swapAnalysis()
    {
        std::swap (coefG, fadeCoefG);
        std::swap (coefA, fadeCoefA);
        std::swap (coefD, fadeCoefD);
        std::swap (coefR2, fadeCoefR2);
        std::swap (anaGain, fadeAnaGain);
        std::swap (atk, fadeAtk);
        std::swap (rel, fadeRel);
        std::swap (relTail, fadeRelTail);
        std::swap (env, fadeEnv);
        std::swap (voiceState, fadeVoice);
        std::swap (voiceStateQ, fadeVoiceQ);
    }

    // a waiting layout comes in (the start of a piece: at the grid's edge, or while nothing sounds): on a bank that
    // plays, the old bands and their analysis are kept to fade into the new ones (fadeOldBands); not designed yet,
    // the old bands play on
    void startLayout()
    {
        if (! nonRealtime && readyDesign() == nullptr)
        {
            requestDesign();
            return;
        }
        if (played)
            keepOldBands();
        trySwitchLayout();
        if (played)
        {
            layoutFade = true;
            fadeHold = fadeHoldLength;
            fadePos = 0.0f;
        }
    }

    // the old bands of a layout change as they play: their synthesis, their analysis, their levels over the voice's
    // envelopes (fadeOldBands)
    void keepOldBands()
    {
        fadeNb = nb;
        fadeNs = ns;
        std::copy (&synG[0][0], &synG[0][0] + kMaxSections * kMaxBands, &fadeG[0][0]);
        std::copy (&synA[0][0], &synA[0][0] + kMaxSections * kMaxBands, &fadeA[0][0]);
        std::copy (&synD[0][0], &synD[0][0] + kMaxSections * kMaxBands, &fadeD[0][0]);
        std::copy (&synR2[0][0], &synR2[0][0] + kMaxSections * kMaxBands, &fadeR2[0][0]);
        std::copy (synOut, synOut + kMaxBands, fadeOut);
        std::copy (lastGain, lastGain + kMaxBands, fadeGain);
        fadeLeft = leftState;
        fadeRight = rightState;
        fadeMode = freezeOn || freeze1 != 0.0f || freeze2 != 0.0f ? FadeMode::hold
                 : depthNow != 1.0f || depthMid != 1.0f || depthTarget != 1.0f ? FadeMode::overall
                                                                             : FadeMode::band;
        if (fadeMode == FadeMode::hold)
        {
            for (int b = 0; b < nb; ++b)
                followSlope (b, 1.0f);
            return;
        }
        std::copy (&coefG[0][0], &coefG[0][0] + kMaxSections * kMaxBands, &fadeCoefG[0][0]);
        std::copy (&coefA[0][0], &coefA[0][0] + kMaxSections * kMaxBands, &fadeCoefA[0][0]);
        std::copy (&coefD[0][0], &coefD[0][0] + kMaxSections * kMaxBands, &fadeCoefD[0][0]);
        std::copy (&coefR2[0][0], &coefR2[0][0] + kMaxSections * kMaxBands, &fadeCoefR2[0][0]);
        std::copy (anaGain, anaGain + kMaxBands, fadeAnaGain);
        std::copy (atk, atk + kMaxBands, fadeAtk);
        std::copy (rel, rel + kMaxBands, fadeRel);
        std::copy (relTail, relTail + kMaxBands, fadeRelTail);
        std::copy (env, env + kMaxBands, fadeEnv);
        fadeVoice = voiceState;
        fadeVoiceQ = voiceStateQ;
        float sum = 0.0f;
        for (int b = 0; b < nb; ++b)
            sum += env[b] * env[b];
        const float tiny = kRef * 1e-9f;
        fadeRefInv = 1.0f / std::max (sum, tiny * tiny);
        const bool moving = routeX < 1.0;
        fadeIdentity = routeIdentity && ! moving;
        fadeRouteW = moving ? (float) (routeX * routeX * (3.0 - 2.0 * routeX)) : 1.0f;
        for (int j = 0; j < nb; ++j)
        {
            fadeFrom[j] = fadeIdentity ? j : moving ? routeFrom[j] : routeTo[j];
            fadeTo[j] = fadeIdentity ? j : routeTo[j];
            const float ea = fadeFrom[j] >= 0 ? env[fadeFrom[j]] : 0.0f, ec = fadeTo[j] >= 0 ? env[fadeTo[j]] : 0.0f;
            const float mix = std::max (ea + (ec - ea) * fadeRouteW, tiny);
            // the band's level over its envelope: whitening and level make it at most 32 (+24 and +6 dB); a band
            // over a trace of an envelope would blow up whatever came into it, so it stops there (a floor under the
            // loudest band instead shrank every band 60 dB under it at the switch: -77 dB on a Slope change)
            fadeScale[j] = std::min (fadeGain[j] / mix, kFadeScaleMax);
        }
        if (fadeMode == FadeMode::overall)
        {
            float prev = 0.0f;
            for (int b = 0; b < nb; ++b)
                prev += envPrev[b] * envPrev[b];
            const float q = std::sqrt (std::max (sum, tiny * tiny) / std::max (prev, tiny * tiny));
            for (int b = 0; b < nb; ++b)
                followSlope (b, q);
        }
    }

    // where the old bands' levels no longer follow their own envelopes (held under a freeze, the overall level under a
    // depth), band b's level besides what the overall envelope moves it by (q: its rise over the last sample) goes on
    // along its last slope and comes to rest: stopped dead, the voice's motion is a corner in the band's gain; within
    // 1/2 .. 2 of where it stands (where the band's own envelope runs on, the slope is already there)
    void followSlope (int b, float q)
    {
        const float g1 = lastGain[b], lim = 1.0f - fadeGlide;
        const float c0 = g1 > 0.0f ? lastGain2[b] / g1 * q : 1.0f;
        fadeC[b] = 1.0f;
        fadeDc[b] = std::clamp (1.0f - c0, -0.5f * lim, lim);
    }

    // the layout as design () takes it: bands 8 .. 80, width 0.25 .. 4, low 20 Hz .. 0.225 fs, high an octave
    // above it .. 0.45 fs (NaN: the default)
    VocoderLayout clamped (const VocoderLayout& l) const
    {
        const VocoderLayout def;
        VocoderLayout c = l;
        const double top = 0.45 * rate;
        c.bands = std::clamp (l.bands, kMinBands, kMaxBands);
        c.width = std::clamp (l.width == l.width ? l.width : def.width, 0.25, 4.0);
        c.lowHz = std::clamp (l.lowHz == l.lowHz ? l.lowHz : def.lowHz, 20.0, top / 2.0);
        c.highHz = std::clamp (l.highHz == l.highHz ? l.highHz : def.highHz, c.lowHz * 2.0, top);
        if ((int) c.slope < 0 || (int) c.slope > 2)
            c.slope = def.slope;
        return c;
    }

    // the waiting layout becomes the bank's (designed by the worker, or here): its filters take the old ones' states
    // and the voice's levels by frequency (remapBands), the whitening measures the carrier again
    void switchLayout (const Design* designed = nullptr)
    {
        layoutWaiting = false;
        whitenLive = false;
        if (designed != nullptr)
            installDesign (*designed);
        else
            design (pendingLayout);
        setTimes (attackMs, releaseMs);
    }

    // an input sample as the bank takes it: NaN and inf read as silence, the level kept within +36 dBFS
    static BIDOO_DSP_INLINE float guardIn (float x) noexcept { return std::clamp (finiteOrZero (x), -kInLimit, kInLimit); }

    // a glide to t per sample into buf; false (buf untouched) when it is at rest on t
    bool glideBuf (float& a, float& b, float t, float* buf, int n) const
    {
        if (a == t && b == t)
            return false;
        for (int i = 0; i < n; ++i)
        {
            glideTwo (a, b, t, shapeFollow, 1e-6f);
            buf[i] = b;
        }
        return true;
    }

    // the chunk's inputs, guarded; the voice through Input; the dry voice for Mix
    void takeInputs (const float* voice, const float* cl, const float* cr, int n)
    {
        for (int i = 0; i < n; ++i)
            dryBuf[i] = guardIn (voice[i]);
        if (glideBuf (inA, inNow, inTarget, inBuf, n))
            for (int i = 0; i < n; ++i)
                voiceIn[i] = dryBuf[i] * inBuf[i];
        else if (inNow != 1.0f)
            for (int i = 0; i < n; ++i)
                voiceIn[i] = dryBuf[i] * inNow;
        else
            std::copy (dryBuf, dryBuf + n, voiceIn);
        for (int i = 0; i < n; ++i)
            carrierInL[i] = guardIn (cl[i]);
        if (cr != nullptr)
            for (int i = 0; i < n; ++i)
                carrierInR[i] = guardIn (cr[i]);
    }

    // Mix: the vocoder (w) and the dry voice (1 - w); w glides
    void mixDry (float* l, float* r, int n)
    {
        if (glideBuf (mixA, mixNow, mixTarget, mixBuf, n))
            for (int i = 0; i < n; ++i)
            {
                const float w = mixBuf[i], d = dryBuf[i] * (1.0f - w);
                l[i] = l[i] * w + d;
                r[i] = r[i] * w + d;
            }
        else
        {
            const float w = mixNow, k = 1.0f - w;
            for (int i = 0; i < n; ++i)
            {
                const float d = dryBuf[i] * k;
                l[i] = l[i] * w + d;
                r[i] = r[i] * w + d;
            }
        }
    }

    // Level, gliding
    void applyLevel (float* l, float* r, int n)
    {
        if (glideBuf (outA, outNow, levelOut, outBuf, n))
            for (int i = 0; i < n; ++i)
            {
                l[i] *= outBuf[i];
                r[i] *= outBuf[i];
            }
        else
            for (int i = 0; i < n; ++i)
            {
                l[i] *= outNow;
                r[i] *= outNow;
            }
    }

    static constexpr double kCarrierMs = 20.0; // the carrier's band levels (whitening), at 1 kHz

    double rate = 48000.0, attackMs = 4.0, releaseMs = 40.0;
    VocoderLayout layout;
    int nb = 20, ns = 2;
    double centres[kMaxBands] {}, logCentres[kMaxBands] {}, timeScale[kMaxBands] {}, bandNorm[kMaxBands] {};
    vocoder_detail::Section sections[kMaxSections][kMaxBands] {};
    float coefG[kMaxSections][kMaxBands] {}, coefA[kMaxSections][kMaxBands] {}, coefD[kMaxSections][kMaxBands] {},
        coefR2[kMaxSections][kMaxBands] {};
    float anaGain[kMaxBands] {}, outGain[kMaxBands] {}, atk[kMaxBands] {}, rel[kMaxBands] {}, env[kMaxBands] {};
    float relTail[kMaxBands] {}; // the release under kTailEnv (F-2031)
    vocoder_detail::HilbertPair hilbert;
    States voiceState, voiceStateQ, leftState, rightState;
    bool rightLive = false; // the last piece played ran the right side (a stereo carrier)
    float voiceI[kChunk] {}, voiceQ[kChunk] {};
    float envBuf[kMaxBands][kChunk] {};
    float accL[kChunk] {}, accR[kChunk] {};
    float accQuad[4 * kChunk] {}; // the four-band groups' sums per sample, lane by lane
    bool simdOn = true;
    float whitenAmount = 0.0f;
    bool whitenLive = false, whitenFresh = false;
    int whitenSamples = 0, whitenValues = 0; // what the sums took since the grid's last edge (values: per channel)
    double whitenHold = 0.0; // the noise's share, summed per sample
    int gridPos = 0; // samples into the stream's current chunk of 64 (the chunks end on its grid)
    double carrierRate[kMaxBands] {}, carrierDensity[kMaxBands] {}, carrierPow[kMaxBands] {};
    float carrierPw[kMaxBands] {}, whitenGain[kMaxBands] {}, whitenTarget[kMaxBands] {};
    // the smoothed gains' distance behind the ramps; the one-pole's decay over 1 .. kChunk samples, and its lag per
    // unit of slope
    float whitenLag[kMaxBands] {}, whitenDecay[kChunk] {}, whitenLagRatio = 0.0f;
    std::unique_ptr<DesignJob> job; // the bank's link to the design worker and its shared scratch
    // the synthesis bands (moved by the formant shift): current, targets (a glide's chunk end), shape
    double weightW[kMaxBands] {}, anaBw[kMaxBands] {}, edgeLo = 1.0, edgeHi = 1.0;
    float synG[kMaxSections][kMaxBands] {}, synA[kMaxSections][kMaxBands] {}, synD[kMaxSections][kMaxBands] {},
        synR2[kMaxSections][kMaxBands] {}, synOut[kMaxBands] {};
    float tgtG[kMaxSections][kMaxBands] {}, tgtA[kMaxSections][kMaxBands] {}, tgtD[kMaxSections][kMaxBands] {},
        tgtR2[kMaxSections][kMaxBands] {}, tgtOut[kMaxBands] {};
    vocoder_detail::Section synSections[kMaxSections][kMaxBands] {};
    double synCentres[kMaxBands] {}, synDensity[kMaxBands] {};
    double formantTarget = 0.0, formantNow = 0.0, formantRate = 1.0 / 720.0;
    bool started = false;
    bool formantRamp = false; // the synthesis bands ramp to their targets across the grid's chunk
    IdleGate idle;
    std::int64_t tailNow = IdleGate::kNever; // the rest tail read at the last edge of the grid
    bool heldEdge = false; // held() at the last edge of the grid (a capture taken there holds its piece)
    Ensemble ensemble;
    // depth
    static constexpr int kDepthStep = 16, kDepthGlideStep = 4;
    static constexpr float kFadeScaleMax = 32.0f; // a band's level over its envelope, whitened and raised (+30 dB)
    float depthTarget = 1.0f, depthMid = 1.0f, depthNow = 1.0f, depthFollow = 1.0f;
    float depthEnv[kMaxBands] {}, depthFrom[kMaxBands] {}; // the depth's step: its target, where it started
    int depthAt = 0, depthLen = 0; // samples of the step done, its length
    // gate
    double gateDb = -120.0;
    float gateOpenMs = 0.0f, gateCloseMs = 0.0f, gateFollow = 1.0f, gateRise = 1.0f, gateFall = 1.0f;
    float gateMs = 0.0f, gateGain = 1.0f;
    int gateHoldN = 0, gateHold = 0;
    bool gateOpen = false;
    float gateBuf[kChunk] {};
    // the unvoiced path
    VocoderUnvoiced unvoicedSet;
    float noiseGain = 0.0f, directGain = 0.0f, sens = 0.5f, glide = 1.0f, zcrPole = 0.0f, burstFall = 0.0f;
    double zcrFollow = 1.0, levelFollow = 1.0; // per full chunk (a shorter last chunk scales them)
    int burstHold = 0;
    PitchFollower pitch;
    HitDetector hits;
    int64_t hitsSeen = 0, clock = 0;
    float u = 0.0f, uLast = 0.0f, uMean = 0.0f, burst = 0.0f;
    int burstLeft = 0, pendingLeft = 0, pendingAt = 0, zcrSign = 0;
    double zcrHz = 0.0, carrierLevel = -1.0;
    double carrierSum = 0.0; // the chunk's sum of squares so far
    int carrierValues = 0, carrierSamples = 0;
    float uVote = 0.0f; // the last whole chunk's vote
    int burstFrom = -1, cueCrossings = 0, cueSamples = 0; // the burst's place on the grid in this chunk (-1: none)
    double cueEnergy = 0.0, voiceLevel = 0.0, voiceFloor = 0.0; // the voice's sum of squares, its level and floor
    double voiceFast = 1.0, voiceSlowRise = 1.0; // per full chunk
    int attackLeft = 0, pitchSettle = 0; // samples left of the pitch follower's window after an attack, its length
    float zcrHp = 0.0f, zcrLast = 0.0f;
    TptSvf<float> directHp[2];
    WhiteNoise noiseL, noiseR;
    float uBuf[kChunk] {}, carrierMixL[kChunk] {}, carrierMixR[kChunk] {};
    bool unvoicedLive = false;
    // freeze
    float shapeFollow = 1.0f; // one stage of 10 ms, per sample
    bool freezeOn = false, freezeAB = false, holdPending = false, frozenDirty = false, frozenMoving = false,
         frozenSnap = true;
    int capturePending = 0;
    float morph = 0.0f, freeze1 = 0.0f, freeze2 = 0.0f;
    float freezeBuf[kChunk] {};
    float slots[2][kMaxBands] {}, hold[kMaxBands] {}, frozenTarget[kMaxBands] {}, frozenMid[kMaxBands] {},
        frozenNow[kMaxBands] {};
    // band levels (the constructor sets them to 1)
    float levelTarget[kMaxBands] {}, level1[kMaxBands] {}, level2[kMaxBands] {};
    bool levelsDirty = false, levelsMoving = false;
    // matrix
    VocoderMatrix matrixSet;
    bool routeDirty = false, routeIdentity = true;
    int routeFrom[kMaxBands] {}, routeTo[kMaxBands] {};
    double routeX = 1.0, routeStep = 1.0 / 960.0;
    float routeBuf[kMaxBands][kChunk] {};
    // a layout change (applied at the grid's edge, the old bands fading into the new), the glides of the per-chunk
    // amounts
    VocoderLayout pendingLayout;
    VocoderLayout layoutAsked; // as the host set it (prepare clamps it to the rate again)
    bool layoutWaiting = false;
    bool nonRealtime = false; // layouts designed on the bank's thread (setNonRealtime)
    bool fresh = true; // prepare () and no process or reset since: a layout set now is designed at once
    bool played = false; // the bands played the piece before (their filters and levels are live)
    bool layoutFade = false; // the old bands fade into the new ones (fadeOldBands)
    int fadeHold = 0, fadeHoldLength = 480; // samples of the old bands alone left after a layout change, their number
    float fadePos = 1.0f, fadeStep = 1.0f / 480.0f, fadeGlide = 0.96f, chunkFollow = 1.0f;
    // the old bands of a fade: their synthesis sections, filters and held levels, and their output
    int fadeNb = 0, fadeNs = 1;
    float fadeG[kMaxSections][kMaxBands] {}, fadeA[kMaxSections][kMaxBands] {}, fadeD[kMaxSections][kMaxBands] {},
        fadeR2[kMaxSections][kMaxBands] {}, fadeOut[kMaxBands] {};
    float fadeGain[kMaxBands] {}, lastGain[kMaxBands] {}, lastGain2[kMaxBands] {}, envPrev[kMaxBands] {};
    // their analysis, and how their levels follow it: each band's level over its voice band's envelope then (band),
    // the voice's overall level over the one then (overall, under a depth) or held (hold, under a freeze)
    enum class FadeMode { band, overall, hold } fadeMode = FadeMode::band;
    float fadeCoefG[kMaxSections][kMaxBands] {}, fadeCoefA[kMaxSections][kMaxBands] {},
        fadeCoefD[kMaxSections][kMaxBands] {}, fadeCoefR2[kMaxSections][kMaxBands] {};
    float fadeAnaGain[kMaxBands] {}, fadeAtk[kMaxBands] {}, fadeRel[kMaxBands] {}, fadeEnv[kMaxBands] {};
    float fadeRelTail[kMaxBands] {};
    float fadeScale[kMaxBands] {}, fadeRefInv = 0.0f, fadeRouteW = 1.0f;
    // what moved the levels besides the voice (the whitening's and the levels' glides), going on along its last
    // slope and coming to rest, as a factor on each old band's level
    float fadeC[kMaxBands] {}, fadeDc[kMaxBands] {};
    int fadeFrom[kMaxBands] {}, fadeTo[kMaxBands] {};
    bool fadeIdentity = true;
    States fadeVoice, fadeVoiceQ;
    States fadeLeft, fadeRight;
    float fadeL[kChunk] {}, fadeR[kChunk] {}, fadeSideL[kChunk] {}, fadeSideR[kChunk] {};
    // the glides of the unvoiced levels, the whitening amount
    float noiseA = 0.0f, noiseNow = 0.0f, noiseFadeA = 0.0f, noiseFade = 0.0f, directA = 0.0f, directNow = 0.0f;
    float uNoise[kChunk] {}, noiseLevel[kChunk] {}, uNoiseMean = 0.0f;
    float whitenA = 0.0f, whitenNow = 0.0f;
    // the output stage: Input, Spread, Mix, Level
    static constexpr float kInLimit = 64.0f; // +36 dBFS
    float inTarget = 1.0f, inA = 1.0f, inNow = 1.0f;
    float inBuf[kChunk] {}, voiceIn[kChunk] {}, dryBuf[kChunk] {}, carrierInL[kChunk] {}, carrierInR[kChunk] {};
    float spreadTarget = 0.0f, spreadA = 0.0f, spreadNow = 0.0f, panC = 1.0f, panS = 0.0f;
    float sideL[kChunk] {}, sideR[kChunk] {};
    float mixTarget = 1.0f, mixA = 1.0f, mixNow = 1.0f, mixBuf[kChunk] {};
    float levelOut = 1.0f, outA = 1.0f, outNow = 1.0f, outBuf[kChunk] {};
};
} // namespace bidoo::dsp
