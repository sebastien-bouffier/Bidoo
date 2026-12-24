// PrismReverb's preparation, configuration and tables (reverb/Prism.h holds the per-sample code, inline).
// Moved out of the header unchanged (2026-12-10, F-392): the same code, so the same output bit for bit.

#include <bidoo/dsp/reverb/Prism.h>
#include <bidoo/dsp/core/Math.h>

namespace bidoo::dsp::reverb
{
namespace prism_detail
{
// The FDN algorithms: line lengths (ms), decay range (s), input diffusers (ms) and gain, the allpass
// in each line (ms) and gain, modulation depth (ms), early reflections level and spacing
struct FdnDef
{
    std::array<float, 8> lens;
    float tLo, tHi;
    std::array<float, 4> diff;
    float diffGain;
    float apMs, apGain;
    float modMs;
    float er, erScale;
    float sizeFromDecay; // how much DECAY also grows the space
    float level;
};

static const FdnDef& fdnDef (int algo)
{
    static const FdnDef hall { { 37.1f, 41.9f, 47.3f, 53.9f, 61.7f, 71.3f, 83.1f, 97.7f }, 0.8f, 14.0f, { 4.77f, 3.59f, 12.73f, 9.3f }, 0.62f,
                               5.3f, 0.4f, 1.1f, 0.32f, 1.0f, 0.3f, 1.0f };
    static const FdnDef room { { 11.3f, 13.7f, 16.1f, 18.9f, 21.7f, 24.3f, 27.1f, 30.7f }, 0.2f, 3.0f, { 1.9f, 2.7f, 4.1f, 3.3f }, 0.5f,
                               2.1f, 0.3f, 0.15f, 0.6f, 0.35f, 0.4f, 1.0f };
    static const FdnDef chamber { { 19.3f, 23.1f, 26.9f, 31.3f, 35.9f, 40.1f, 45.7f, 51.1f }, 0.4f, 6.0f, { 3.1f, 4.3f, 7.7f, 5.9f }, 0.62f,
                                  3.7f, 0.45f, 0.6f, 0.45f, 0.6f, 0.3f, 1.0f };
    static const FdnDef plate { { 9.1f, 11.9f, 14.3f, 17.7f, 20.9f, 24.7f, 28.1f, 33.3f }, 0.4f, 9.0f, { 4.77f, 3.59f, 12.73f, 9.3f }, 0.72f,
                                6.1f, 0.6f, 0.25f, 0.0f, 1.0f, 0.0f, 0.85f };
    static const FdnDef cloud { { 67.3f, 79.1f, 93.7f, 108.9f, 127.3f, 143.1f, 161.9f, 183.7f }, 2.0f, 40.0f, { 11.3f, 17.9f, 23.7f, 29.1f }, 0.7f,
                                9.7f, 0.55f, 1.6f, 0.0f, 1.0f, 0.15f, 0.9f };
    switch (algo)
    {
        case PrismReverb::Room: return room;
        case PrismReverb::Chamber: return chamber;
        case PrismReverb::Plate: return plate;
        case PrismReverb::Cloud: return cloud;
        default: return hall;
    }
}

// The Hermite read of a modulated line (reverb/Prism.h Line::read) is a low-pass of its own: averaged over the
// fractions the modulation sweeps, about -0.27 dB per pass at 10 kHz (-1.4 dB at 16 kHz), which the decay setting
// never knew about (F-1019: highs died up to 14 dB/s too early). Its RMS gain at the angular frequency w:
static float hermiteLossGain (float w)
{
    constexpr int kFr = 16;
    double acc = 0;
    for (int k = 0; k < kFr; ++k)
    {
        const double x = ((double) k + 0.5) / kFr;
        const double c[4] { -0.5 * x * x * x + x * x - 0.5 * x, 1.5 * x * x * x - 2.5 * x * x + 1.0, -1.5 * x * x * x + 2.0 * x * x + 0.5 * x, 0.5 * x * x * x - 0.5 * x * x };
        double re = 0, im = 0;
        for (int t = 0; t < 4; ++t)
        {
            re += c[t] * std::cos ((double) w * (t - 1));
            im -= c[t] * std::sin ((double) w * (t - 1));
        }
        acc += re * re + im * im;
    }
    return (float) std::sqrt (acc / kFr);
}

// the damping one-pole's gain at w for its coefficient b (DC gain 1)
static float dampGainAt (float b, float w)
{
    return (1.0f - b) / std::sqrt (std::max (1e-12f, 1.0f - 2.0f * b * std::cos (w) + b * b));
}

// the damping coefficient b, eased so that the one-pole and the read loss together give what b alone was meant to
// at w (never below 0: the one-pole cannot boost, and a boost would not follow the loss's f^4 slope)
static float compensateDamp (float b, float w, float readLoss)
{
    if (b <= 0.0f || readLoss >= 0.9999f)
        return b;
    const float want = dampGainAt (b, w) / readLoss;
    if (want >= 1.0f)
        return 0.0f;
    float lo = 0.0f, hi = b; // dampGainAt falls as b grows
    for (int it = 0; it < 24; ++it)
    {
        const float mid = 0.5f * (lo + hi);
        (dampGainAt (mid, w) > want ? lo : hi) = mid;
    }
    return 0.5f * (lo + hi);
}
} // namespace prism_detail

const std::vector<std::string>& PrismReverb::algoNames()
{
    static const std::vector<std::string> n { "HALL", "ROOM", "CHAMBER", "PLATE", "SPRING", "NON-LIN", "REVERSE", "CLOUD" };
    return n;
}

const std::vector<std::string>& PrismReverb::intervalNames()
{
    // the last three stack two intervals: one on each side of the shimmer, and on alternate tank lines
    static const std::vector<std::string> n { "-OCT", "-5TH", "+4TH", "+5TH", "+OCT", "+OCT+5", "+2OCT", "+OCT/+5TH", "+OCT/-OCT",
                                              "+OCT/+2OCT" };
    return n;
}

float PrismReverb::intervalSemis (int index, int voice)
{
    static constexpr float a[] { -12, -7, 5, 7, 12, 19, 24, 12, 12, 12 };
    static constexpr float b[] { -12, -7, 5, 7, 12, 19, 24, 7, -12, 24 };
    const int i = std::clamp (index, 0, 9);
    return voice == 0 ? a[i] : b[i];
}

float PrismReverb::decaySeconds (int a, float d)
{
    d = prism_detail::clampf (d, 0.0f, 1.0f);
    float lo = 0.5f, hi = 6.0f;
    if (prism_detail::isFdn (a))
    {
        lo = prism_detail::fdnDef (a).tLo;
        hi = prism_detail::fdnDef (a).tHi;
    }
    else if (a == NonLin)
    {
        lo = 0.08f;
        hi = 0.6f;
    }
    else if (a == Reverse)
    {
        lo = 0.1f;
        hi = 0.8f;
    }
    return lo * std::pow (hi / lo, d);
}

// --- building blocks
void PrismReverb::Allpass::prepare (int maxLen)
{
    buf.assign ((size_t) std::max (2, maxLen), 0.0f);
    len = std::min (len, (int) buf.size());
    pos = 0;
}

void PrismReverb::Allpass::reset (int written)
{
    std::fill (buf.begin(), buf.begin() + std::min ((size_t) std::max (written, 0), buf.size()), 0.0f);
    pos = 0; // the next sample goes to slot 0: what was written is exactly [0, samples since)
}

void PrismReverb::Line::prepare (int minLen)
{
    int size = 16;
    while (size < minLen + 8)
        size *= 2;
    buf.assign ((size_t) size, 0.0f);
    mask = size - 1;
    write = 0;
}

void PrismReverb::Line::reset (int written)
{
    std::fill (buf.begin(), buf.begin() + std::min ((size_t) std::max (written, 0), buf.size()), 0.0f);
    write = 0;
}

void PrismReverb::Shifter::prepare (float rate)
{
    line.prepare ((int) (rate * 0.25f));
    const float toRef = rate / 48000.0f;
    matchLen = (int) std::lround (384.0f * toRef);
    matchStep = std::max (1, (int) std::lround (3.0f * toRef));
    coarseStep = std::max (1, (int) std::lround (6.0f * toRef));
    fineReach = std::max (1, (int) std::lround (5.0f * toRef));
    search = (int) std::lround (480.0f * toRef);
    searchF = (float) search;
    reset();
}

void PrismReverb::Shifter::reset()
{
    line.reset();
    d = 0;
    d2 = 0;
    fade = 1;
    fadeInc = 0;
}

// --- setup
void PrismReverb::prepare (float sampleRate, bool denseMode)
{
    sampleRate = (float) safeSampleRate (sampleRate); // a NaN, an infinite, a zero or a negative rate reads as 48 kHz (F-1096)
    prepared = false;
    try
    {
        allocate (sampleRate, denseMode);
    }
    catch (const std::bad_alloc&)
    {
        releaseBuffers();
        return;
    }
    prepared = true;
    reset();
}

void PrismReverb::releaseBuffers() noexcept
{
    // every buffer freed (a failed prepare keeps nothing): the vectors emptied, the shifters released by a
    // prepare that cannot succeed being skipped, so a fresh object's state is enough here
    const auto drop = [] (auto& v) { std::decay_t<decltype (v)>().swap (v); };
    drop (preL.buf);
    drop (preR.buf);
    for (auto* group : { &inDiffL, &inDiffR })
        for (auto& a : *group)
            drop (a.buf);
    for (int i = 0; i < kLines; ++i)
    {
        drop (lines[(size_t) i].buf);
        drop (lineAp[(size_t) i].buf);
        drop (lineAp2[(size_t) i].buf);
    }
    for (auto* group : { &erApL, &erApR, &outDiffL, &outDiffR })
        for (auto& a : *group)
            drop (a.buf);
    for (auto& t : tanks)
    {
        drop (t.line.buf);
        drop (t.apX);
        drop (t.apY);
    }
    drop (burstL.buf);
    drop (burstR.buf);
    shiftL = PhaseVocoderShifter();
    shiftR = PhaseVocoderShifter();
}

void PrismReverb::allocate (float sampleRate, bool denseMode)
{
    sr = sampleRate;
    dense = denseMode;
    nLines = dense ? 16 : 8;
    nEr = dense ? kEr : 8;
    dcA = 0.0008f * (48000.0f / sr);
    preFadeInc = 1.0f / (0.01f * sr);
    preGlideA = 1.0 - std::exp (-1.0 / (0.03 * (double) sr));
    shimHpA = 1.0f - std::exp (-prism_detail::kTwoPiF * 160.0f / sr);
    gateA = 1.0f - std::exp (-1.0f / (0.02f * sr));
    envAtk = 1.0f - std::exp (-1.0f / (0.005f * sr));
    envRel = 1.0f - std::exp (-1.0f / (0.3f * sr));
    inRelA = 1.0f - std::exp (-1.0f / (2.5f * sr));
    preL.prepare ((int) (sr * 0.5f));
    preR.prepare ((int) (sr * 0.5f));
    for (int i = 0; i < 4; ++i)
    {
        inDiffL[(size_t) i].prepare ((int) (sr * 0.035f));
        inDiffR[(size_t) i].prepare ((int) (sr * 0.035f));
    }
    for (int i = 0; i < kLines; ++i) // the eight lines dense mode adds stay tiny without it
    {
        lines[(size_t) i].prepare (i < nLines ? (int) (sr * 0.3f) : 0);
        lineAp[(size_t) i].prepare (i < nLines ? (int) (sr * 0.02f) : 0);
        lineAp2[(size_t) i].prepare (i < nLines ? (int) (sr * 0.02f) : 0);
    }
    for (int i = 0; i < 2; ++i)
    {
        erApL[(size_t) i].prepare (dense ? (int) (sr * 0.01f) : 0);
        erApR[(size_t) i].prepare (dense ? (int) (sr * 0.01f) : 0);
    }
    const int k = std::max (1, (int) std::lround (sr / (2.0f * 4400.0f)));
    for (auto& t : tanks)
    {
        t.line.prepare ((int) (sr * 0.1f));
        t.apX.assign ((size_t) (kSpringStages * k), 0.0f);
        t.apY.assign ((size_t) (kSpringStages * k), 0.0f);
        t.stretch = k;
    }
    burstL.prepare ((int) (sr * 0.85f));
    burstR.prepare ((int) (sr * 0.85f));
    for (int i = 0; i < 2; ++i)
    {
        outDiffL[(size_t) i].prepare ((int) (sr * 0.01f));
        outDiffR[(size_t) i].prepare ((int) (sr * 0.01f));
    }
    shiftL.setStagger (0.0f); // the two shifters' frame work half a hop apart: never in the same sample
    shiftR.setStagger (0.5f);
    shiftL.prepare (sr);
    shiftR.prepare (sr);
    if (! shiftL.isPrepared() || ! shiftR.isPrepared())
        throw std::bad_alloc(); // their FFTs: the same failure as a buffer's
    stretchFit.prepare (sr);
    for (int i = 0; i < nLines; ++i)
    {
        lfoPhase[(size_t) i] = (float) i / (float) nLines;
        // advanced every 8 samples; dense: sixteen rates over about the same span
        lfoInc[(size_t) i] = (0.11f + (dense ? 0.1f : 0.137f) * (float) i) / sr * 8.0f;
    }
    algo = -1;
}

void PrismReverb::reset()
{
    if (! prepared)
        return; // no buffers (prepare () failed or never ran)
    clear();
    switchGain = 1;
    idle.reset();       // empty: at rest (F-1277)
    idleTailSeconds = 0.0;
    snapAlgo = true;    // empty: a new algorithm may start at once
    configured = false; // the next configure() works everything out again (snapPre, snapLen)
}

void PrismReverb::clear()
{
    const int w = (int) std::min<unsigned long long> (sinceClear, (unsigned long long) INT_MAX);
    sinceClear = 0;
    preL.reset (w);
    preR.reset (w);
    for (auto& a : inDiffL)
        a.reset (w);
    for (auto& a : inDiffR)
        a.reset (w);
    for (auto& l : lines)
        l.reset (w);
    for (auto& a : lineAp2)
        a.reset (w);
    for (auto& a : lineAp)
        a.reset (w);
    for (auto& a : erApL)
        a.reset (w);
    for (auto& a : erApR)
        a.reset (w);
    dampZ.fill (0);
    dcZ.fill (0);
    for (auto& line : lineEq)
        for (auto& bq : line)
            bq.reset();
    for (auto& t : tanks)
    {
        t.line.reset (w);
        std::fill (t.apX.begin(), t.apX.end(), 0.0f);
        std::fill (t.apY.begin(), t.apY.end(), 0.0f);
        t.apPos = 0;
        t.lp = t.hp = t.out = 0;
    }
    burstL.reset (w);
    burstR.reset (w);
    for (auto& a : outDiffL)
        a.reset (w);
    for (auto& a : outDiffR)
        a.reset (w);
    burstDampZL = burstDampZR = 0;
    shiftL.reset();
    shiftR.reset();
    shimLp2L = shimLp2R = erLpL = erLpR = warmL = warmR = 0;
    inGate = 1;
    snapLen = true;
    snapPre = true;
    preFade = 1;
    if (tapGlideLeft > 0)
    {
        // (a tap glide under way lands at once)
        for (int k = 0; k < kTaps; ++k)
            tapPos[(size_t) k] = (float) tapTime[(size_t) k];
        tapGlideLeft = 0;
    }
    shimL = shimR = shimEnv = inEnv = shimHpL = shimHpR = shimLpL = shimLpR = 0;
    counter = 0;
    // the modulation starts where prepare() started it, so a reset (or a change of algorithm) plays
    // exactly as a fresh reverb (it went on from the last user's phases, 2026-11-25)
    for (int i = 0; i < nLines; ++i)
        lfoPhase[(size_t) i] = (float) i / (float) nLines;
    lfoNow.fill (0);
    lfoStep.fill (0);
    for (auto& t : tanks)
        t.lfo = 0;
}

void PrismReverb::reconfigure (const Settings& s)
{
    const int a = std::clamp (s.algo, 0, (int) NumAlgos - 1);
    // Settings::rampSamples: from where the values are now (a ramp under way included) to the new ones; never the
    // first time nor across a change of algorithm
    const bool ramp = s.rampSamples > 0 && configured && a == algo;
    if (ramp)
        saveRampStart();
    configured = true;
    lastSettings = s;
    if (a != algo)
    {
        algo = a;
        clear();
        // fixed per algorithm: diffuser lengths, early reflections, burst taps
        const float ms = sr * 0.001f;
        if (prism_detail::isFdn (a))
        {
            const auto& d = prism_detail::fdnDef (a);
            for (int i = 0; i < 4; ++i)
            {
                inDiffL[(size_t) i].setLength ((int) (d.diff[(size_t) i] * ms));
                inDiffR[(size_t) i].setLength ((int) (d.diff[(size_t) i] * 1.13f * ms));
            }
            inDiffBase = d.diffGain;
            for (int i = 0; i < 8; ++i)
            {
                if (dense)
                    continue;
                erTimeL[(size_t) i] = (int) (prism_detail::kErMs[i] * d.erScale * ms);
                erTimeR[(size_t) i] = (int) (prism_detail::kErMs[i] * d.erScale * 1.09f * ms + 0.7f * ms);
                erGain[(size_t) i] = prism_detail::kErGain[i] * (i % 3 == 1 ? -1.0f : 1.0f);
                lineAp[(size_t) i].setLength ((int) (d.apMs * (0.62f + 0.11f * (float) i) * ms));
                lineAp2[(size_t) i].setLength ((int) (d.apMs * (0.31f + 0.067f * (float) ((i * 3) % 8)) * ms));
            }
            erLevelBase = d.er;
            apBase = d.apGain;
            outGain = d.level * 0.55f;
            if (dense)
            {
                // sixteen lines: lengths log spaced over the eight's span (PLATE's 2.2 x longer: its short
                // lines rang on a few modes), allpasses spread the same way
                const float stretch = a == Plate ? 2.2f : 1.0f;
                const float lo = d.lens[0] * 0.75f * stretch, hi = d.lens[7] * stretch;
                for (int i = 0; i < kLines; ++i)
                {
                    lens16[(size_t) i] = lo * std::pow (hi / lo, (float) i / 15.0f) * (1.0f + prism_detail::kJitter16[i]);
                    lineAp[(size_t) i].setLength ((int) (d.apMs * (0.62f + 0.055f * (float) i) * ms));
                    lineAp2[(size_t) i].setLength ((int) (d.apMs * (0.31f + 0.0335f * (float) ((i * 7) % 16)) * ms));
                }
                // 24 reflections over the eight's span (5-67 ms x erScale), denser late, gains falling with
                // time and the energy of the eight, then smeared by two allpasses: no discrete flams
                prism_detail::PrismRng rr { 0xe41u };
                float sum = 0;
                for (int k = 0; k < kEr; ++k)
                {
                    const float x = ((float) k + 0.5f + 0.35f * rr.bipolar()) / (float) kEr;
                    const float t = 5.0f + 62.0f * std::pow (x, 1.4f);
                    const float tR = 5.0f + 62.0f * std::pow (std::min (1.0f, x + 0.3f * rr.bipolar() / (float) kEr), 1.4f);
                    erTimeL[(size_t) k] = std::max (1, (int) (t * d.erScale * ms));
                    erTimeR[(size_t) k] = std::max (1, (int) (tR * d.erScale * 1.07f * ms + 0.4f * ms));
                    const float g = std::exp (-t / 45.0f) * (rr.uniform() < 0.5f ? -1.0f : 1.0f) * (0.6f + 0.4f * rr.uniform());
                    erGain[(size_t) k] = g;
                    sum += g * g;
                }
                const float norm = std::sqrt (2.75f / std::max (1.0e-6f, sum));
                for (auto& g : erGain)
                    g *= norm;
                erApL[0].setLength ((int) (1.3f * ms));
                erApL[1].setLength ((int) (2.9f * ms));
                erApR[0].setLength ((int) (1.7f * ms));
                erApR[1].setLength ((int) (3.4f * ms));
                // the same energy as the eight-line voicing (measured)
                outGain *= a == Plate ? 1.75f : 1.29f;
            }
        }
        else
        {
            // spring and bursts: light input diffusion
            static constexpr float diff[4] { 1.3f, 2.1f, 3.7f, 5.3f };
            for (int i = 0; i < 4; ++i)
            {
                inDiffL[(size_t) i].setLength ((int) (diff[i] * ms));
                inDiffR[(size_t) i].setLength ((int) (diff[i] * 1.17f * ms));
            }
            inDiffBase = a == Spring ? 0.3f : 0.6f;
            erLevelBase = 0;
            outGain = a == Spring ? 0.7f : 0.7f;
            outDiffL[0].setLength ((int) (1.7f * ms));
            outDiffL[1].setLength ((int) (3.3f * ms));
            outDiffR[0].setLength ((int) (2.1f * ms));
            outDiffR[1].setLength ((int) (3.9f * ms));
        }
        lastBurstDecay = -1;
    }

    {
        // Build Up (Grotte's, 2026-11-26): less input diffusion and less smearing of the reflections, so the first
        // echoes stay distinct, and a weaker allpass in the lines, so density grows pass after pass through the
        // matrix instead of at once (the same energy: allpasses only). 0 multiplies by exactly 1: as before
        const float bu = prism_detail::clampf (s.buildUp, 0.0f, 1.0f);
        inDiffGain = inDiffBase * (1.0f - 0.8f * bu);
        apGain = apBase * (1.0f - 0.7f * bu);
        erApG = 1.0f - bu;
        // Density: more or less diffusion around the algorithm's (kept under the gains where allpasses ring)
        if (s.density >= 0.0f)
        {
            const float fd = 0.5f + prism_detail::clampf (s.density, 0.0f, 1.0f);
            inDiffGain = std::min (0.8f, inDiffGain * fd);
            apGain = std::min (0.75f, apGain * fd);
        }
        // Depth: the reflections quieter as the source moves away (Grotte's 1.15 - 0.85 x distance, 1 at 0.3)
        erLevel = erLevelBase;
        if (s.depth >= 0.0f)
            erLevel *= (1.15f - 0.85f * prism_detail::clampf (s.depth, 0.0f, 1.0f)) / (1.15f - 0.85f * 0.3f);
    }

    preTarget = std::max (1, (int) (prism_detail::clampf (s.preMs, 0.0f, 300.0f) * sr * 0.001f));
    if (snapPre) // after a reset the lines are empty: nothing to fade
    {
        preSamples = preTarget;
        preCur = preMid = preTarget;
        snapPre = false;
    }
    // Settings::rampSamples: a moved pre-delay glides (a fractional read through two 30 ms one-poles, the reflections
    // with it) instead of crossfading 10 ms to each new place: a pre-delay moved once per block changes its speed
    // smoothly, not at every block (one pole made the pitch of a tone jump at each step, -38 dB of clicks on SPRING at
    // 96 kHz); it lands exactly on the whole number, where the read is the integer one
    preGlide = s.rampSamples > 0;
    // DEC at its top: FREEZE (the FDN algorithms): the tail stops decaying and new input is shut out
    freeze = prism_detail::isFdn (a) && (s.decay >= kFreezeAt || s.freeze);
    const float t60 = decaySeconds (a, s.decay);
    // damping: 0 = open (18 kHz), 1 = dark (1 kHz)
    const float dampHz = 18000.0f * std::pow (1000.0f / 18000.0f, prism_detail::clampf (s.damp, 0.0f, 1.0f));
    dampA = 1.0f - std::exp (-prism_detail::kTwoPiF * std::min (dampHz, sr * 0.45f) / sr);
    const float hfRatio = std::pow (0.07f, prism_detail::clampf (s.damp, 0.0f, 1.0f)); // high frequencies' share of the decay time

    if (! prism_detail::isFdn (a))
        stretchOn = false; // (Settings::stretch: the network algorithms only)
    if (prism_detail::isFdn (a))
    {
        const auto& d = prism_detail::fdnDef (a);
        const float size = s.size >= 0.0f ? 0.5f + prism_detail::clampf (s.size, 0.0f, 1.0f)
                                          : 1.0f - d.sizeFromDecay * 0.15f + d.sizeFromDecay * 0.3f * s.decay;
        const float readW = prism_detail::kTwoPiF * std::min (10000.0f, sr * 0.4f) / sr; // F-1019
        const float readLoss = prism_detail::hermiteLossGain (readW);
        for (int i = 0; i < nLines; ++i)
        {
            baseLen[(size_t) i] = (dense ? lens16[(size_t) i] : d.lens[(size_t) i]) * size * sr * 0.001f;
            const float loop = baseLen[(size_t) i] + (float) (lineAp[(size_t) i].len + lineAp2[(size_t) i].len);
            // frequency-dependent decay (Jot): the low end decays in T60, the top in T60 * hf, for
            // any line length, through a one-pole whose DC gain is g and Nyquist gain g_hf
            const float g = std::pow (10.0f, -3.0f * loop / (sr * t60));
            const float gHf = std::pow (10.0f, -3.0f * loop / (sr * t60 * hfRatio));
            gain[(size_t) i] = freeze ? 1.0f : g;
            dampB[(size_t) i] = freeze ? 0.0f : prism_detail::compensateDamp ((g - gHf) / (g + gHf), readW, readLoss);
        }
        designStretch (s, t60, hfRatio);
        lenGlide = s.glideMs > 0.0f ? 1.0f - std::exp (-1.0f / (s.glideMs * 0.001f * sr)) : 0.0f;
        if (snapLen || lenGlide == 0.0f)
            curLen = baseLen;
        snapLen = false;
        // MOD sets the depth over a floor (since 2026-11-26): below about 0.3 ms the modes stand still and the tail
        // rings like metal (ROOM and PLATE gave 0.045 / 0.075 ms at MOD 0.3: 8.5 / 7.6 dB of ripple in the tail's
        // spectrum against 5.6 for noise and Valhalla's). Dense mode no longer doubles it (up to 6 x for PLATE): a
        // held note spread 51 Hz in HALL; its sixteen lines are smooth enough on the floor.
        modDepth = std::max (kModFloorMs * (a == Room || a == Plate ? 1.4f : 1.0f), d.modMs * prism_detail::clampf (s.mod, 0.0f, 1.0f)) * sr * 0.001f;
    }
    else if (a == Spring)
    {
        tanks[0].length = 0.0413f * sr;
        tanks[1].length = 0.0467f * sr;
        springA = -0.62f;
        const float loop = 0.044f * sr + (float) (kSpringStages * tanks[0].stretch) * 4.0f;
        springFb = std::pow (10.0f, -3.0f * loop / (sr * t60));
        const float lpHz = 6500.0f * std::pow (2500.0f / 6500.0f, prism_detail::clampf (s.damp, 0.0f, 1.0f));
        springLpA = 1.0f - std::exp (-prism_detail::kTwoPiF * lpHz / sr);
        springHpA = 1.0f - std::exp (-prism_detail::kTwoPiF * 120.0f / sr);
        modDepth = prism_detail::clampf (s.mod, 0.0f, 1.0f) * 0.0012f * sr;
    }
    else if (std::abs (s.decay - lastBurstDecay) > 0.002f)
    {
        // NON-LIN: flat then a short fade (a gate); REVERSE: rising, then cut
        lastBurstDecay = s.decay;
        const float gate = t60 * sr;
        prism_detail::PrismRng r { 0x5eedu };
        float sum = 0;
        for (int k = 0; k < kTaps; ++k)
        {
            const float x = ((float) k + 0.5f + 0.4f * r.bipolar()) / (float) kTaps;
            tapTime[(size_t) k] = std::max (1, (int) (x * gate));
            float g = 1.0f;
            if (a == NonLin)
                g = x < 0.75f ? 1.0f : 1.0f - (x - 0.75f) / 0.25f * 0.85f;
            else
                g = x * x;
            g *= (r.uniform() < 0.5f ? -1.0f : 1.0f) * (0.8f + 0.2f * r.uniform());
            tapGain[(size_t) k] = g;
            sum += g * g;
        }
        const float norm = 1.0f / std::sqrt (std::max (1.0e-6f, sum));
        for (auto& g : tapGain)
            g *= norm;
        // (rampSamples: the taps glide to their new places over 20 ms, from where they are, instead of jumping)
        if (ramp)
        {
            tapGlideLeft = std::max (s.rampSamples, (int) (0.02f * sr));
            for (int k = 0; k < kTaps; ++k)
                tapStep[(size_t) k] = ((float) tapTime[(size_t) k] - tapPos[(size_t) k]) / (float) tapGlideLeft;
        }
        else
        {
            for (int k = 0; k < kTaps; ++k)
                tapPos[(size_t) k] = (float) tapTime[(size_t) k];
            tapGlideLeft = 0;
        }
    }

    // shimmer
    shimRatio = std::pow (2.0f, intervalSemis (s.interval, 0) / 12.0f);
    shimRatio2 = std::pow (2.0f, intervalSemis (s.interval, 1) / 12.0f);
    {
        // one interval: the two sides a few cents apart (two voices, wide and soft)
        const float detune = shimRatio == shimRatio2 ? std::pow (2.0f, 0.04f / 12.0f) : 1.0f;
        shiftL.setRatio (shimRatio * detune);
        shiftR.setRatio (shimRatio2 / detune);
    }
    // DAMP darkens the climbing octaves (two poles in the loop, each pass darker): 6 kHz open, 1.8 kHz dark; or
    // shimmerTone sets it on its own, 1 to 12 kHz (Grotte's TONE)
    const float shimLpHz = s.shimmerTone >= 0.0f ? 1000.0f * std::pow (12.0f, prism_detail::clampf (s.shimmerTone, 0.0f, 1.0f))
                                                 : kShimLpHz * std::pow (0.3f, prism_detail::clampf (s.damp, 0.0f, 1.0f));
    shimLpA = 1.0f - std::exp (-prism_detail::kTwoPiF * std::min (shimLpHz, sr * 0.45f) / sr);
    // the early reflections: 9 kHz open, 4 kHz dark (DAMP), or 9 kHz close, 4 kHz far (Settings::depth)
    const float erHz = s.depth >= 0.0f ? 9000.0f - 5000.0f * prism_detail::clampf (s.depth, 0.0f, 1.0f)
                                       : 9000.0f * std::pow (4000.0f / 9000.0f, prism_detail::clampf (s.damp, 0.0f, 1.0f));
    erLpA = 1.0f - std::exp (-prism_detail::kTwoPiF * std::min (erHz, sr * 0.45f) / sr);
    {
        // measured on a snare against ValhallaRoom / VintageVerb (repos/reverb-bench, balance.py): 125 / 250 Hz back
        // from -0.3..-2.8 dB to about +0.5..+2; HALL and ROOM (eight lines) were already full
        static constexpr float warmDb[2][NumAlgos] { { 0, 0, 2.0f, 2.0f, 0, 0, 0, 1.5f }, { 3.0f, 1.5f, 2.0f, 1.0f, 0, 0, 0, 0.5f } };
        const float db = warmDb[dense ? 1 : 0][a];
        warmGain = std::pow (10.0f, db / 20.0f) - 1.0f;
        warmA = 1.0f - std::exp (-prism_detail::kTwoPiF * 300.0f / sr);
    }
    // frozen, the shimmer would climb forever: it holds what it has
    const float shim = freeze ? 0.0f : prism_detail::clampf (s.shimmer, 0.0f, 1.0f);
    shimGain = shim * kShimGain;
    shimDirect = shim * (prism_detail::isFdn (a) ? 0.5f : 0.7f);
    if (ramp)
        startRamp (s.rampSamples);
    else
        rampLeft = 0;
}

void PrismReverb::saveRampStart()
{
    int k = 0;
    forRamped ([this, &k] (float& v) { rampFrom[(size_t) k++] = v; });
    stretchWasOn = stretchOn;
    if (stretchOn)
        for (int i = 0; i < nLines; ++i)
        {
            eqGainFrom[(size_t) i] = lineEqGain[(size_t) i];
            for (int st = 0; st < AttenuationFit::kStages; ++st)
            {
                const auto& q = lineEq[(size_t) i][(size_t) st];
                eqFrom[(size_t) i][(size_t) st] = { q.b0, q.b1, q.b2, q.a1, q.a2 };
            }
        }
}

void PrismReverb::startRamp (int samples)
{
    const float k = 1.0f / (float) samples;
    int idx = 0;
    forRamped ([&] (float& v)
               {
                   const size_t i = (size_t) idx++;
                   rampTo[i] = v;
                   rampStep[i] = (v - rampFrom[i]) * k;
                   v = rampFrom[i];
                   rampOff[i] = reinterpret_cast<char*> (&v) - reinterpret_cast<char*> (this);
               });
    rampActiveN = 0;
    for (int i = 0; i < kRamped; ++i)
        if (! (rampStep[(size_t) i] == 0.0f)) // (a NaN step stays in)
            rampActive[(size_t) rampActiveN++] = i;
    // the stretch filters ramp only while they stay on (switched on, they start at their design, from rest)
    rampEq = stretchWasOn && stretchOn;
    if (rampEq)
    {
        const double kd = 1.0 / samples;
        for (int i = 0; i < nLines; ++i)
        {
            eqGainTo[(size_t) i] = lineEqGain[(size_t) i];
            eqGainStep[(size_t) i] = (eqGainTo[(size_t) i] - eqGainFrom[(size_t) i]) * kd;
            lineEqGain[(size_t) i] = eqGainFrom[(size_t) i];
            for (int st = 0; st < AttenuationFit::kStages; ++st)
            {
                auto& q = lineEq[(size_t) i][(size_t) st];
                auto& to = eqTo[(size_t) i][(size_t) st];
                const auto& from = eqFrom[(size_t) i][(size_t) st];
                to = { q.b0, q.b1, q.b2, q.a1, q.a2 };
                for (int c = 0; c < 5; ++c)
                    eqStep[(size_t) i][(size_t) st][(size_t) c] = (to[(size_t) c] - from[(size_t) c]) * kd;
                q.b0 = from[0];
                q.b1 = from[1];
                q.b2 = from[2];
                q.a1 = from[3];
                q.a2 = from[4];
            }
        }
    }
    rampLeft = samples;
}

// The stretch filters on the target of the ramp under way (what stepRamp's last step leaves).
void PrismReverb::finishEqRamp()
{
    for (int i = 0; i < nLines; ++i)
    {
        lineEqGain[(size_t) i] = eqGainTo[(size_t) i];
        for (int st = 0; st < AttenuationFit::kStages; ++st)
        {
            auto& q = lineEq[(size_t) i][(size_t) st];
            const auto& to = eqTo[(size_t) i][(size_t) st];
            q.b0 = to[0];
            q.b1 = to[1];
            q.b2 = to[2];
            q.a1 = to[3];
            q.a2 = to[4];
        }
    }
}

// Settings::stretch: the lines' absorption filters for the curve asked, from configure () once the lines' gains and
// damping are set (their loss is what the filters scale).
void PrismReverb::designStretch (const Settings& s, float t60, float hfRatio)
{
    if (! s.stretch || freeze)
    {
        stretchOn = false;
        stretchKey = {};
        return;
    }
    StretchKey key;
    key.t60 = t60;
    key.hfRatio = hfRatio;
    for (int i = 0; i < nLines; ++i)
        key.len[(size_t) i] = baseLen[(size_t) i];
    for (int k = 0; k < kStretchPoints; ++k)
        key.curve[(size_t) k] = prism_detail::clampf (s.stretchLog2[(size_t) k], -2.0f, 2.0f);
    if (stretchOn && key == stretchKey)
    {
        // the same curve, but a ramp may be under way (the owner moved another setting): the filters are mid-way, and
        // the ramp that starts now takes what is in them for its target. Put them back on their target first (F-025).
        if (rampLeft > 0 && rampEq)
            finishEqRamp();
        return;
    }
    stretchKey = key;
    // the mean loop, its gain and damping as configure () gives a line (Jot: DC g, Nyquist g_hf)
    double ref = 0.0;
    std::array<double, kLines> loop {};
    for (int i = 0; i < nLines; ++i)
    {
        loop[(size_t) i] = (double) baseLen[(size_t) i] + (double) (lineAp[(size_t) i].len + lineAp2[(size_t) i].len);
        ref += loop[(size_t) i];
    }
    ref /= nLines;
    const double g = std::pow (10.0, -3.0 * ref / (sr * t60)), gHf = std::pow (10.0, -3.0 * ref / (sr * t60 * hfRatio));
    const double b = (g - gHf) / (g + gHf);
    constexpr int kPoints = AttenuationFit::kPoints;
    double base[kPoints], target[kPoints], wanted[kPoints], gains[AttenuationFit::kFilters], got[kPoints];
    for (int k = 0; k < kPoints; ++k)
    {
        const double f = stretchFit.freqAt (k), w = 2.0 * 3.14159265358979323846 * f / sr;
        // the line's loss per pass now (dB, negative): its gain and its one-pole damping (1 - b) / (1 - b z^-1)
        base[k] = 20.0 * std::log10 (g) + 20.0 * std::log10 ((1.0 - b) / std::sqrt (1.0 - 2.0 * b * std::cos (w) + b * b));
        const double x = prism_detail::clampf ((float) ((kStretchPoints - 1) * std::log (f / 20.0) / std::log (1000.0)), 0.0f,
                                               (float) (kStretchPoints - 1));
        const int i0 = std::min ((int) x, kStretchPoints - 2);
        const double l2 = key.curve[(size_t) i0] + (x - i0) * (key.curve[(size_t) (i0 + 1)] - key.curve[(size_t) i0]);
        wanted[k] = base[k] * std::pow (2.0, -l2); // the time x 2^l2: the loss / 2^l2
        target[k] = wanted[k] - base[k];
    }
    stretchFit.fit (target, gains, false);
    // the loop stays lossy: no point closer to 0 dB than half the smallest loss asked
    stretchFit.response (gains, got);
    double excess = -1.0e9, leastLoss = -1.0e9;
    for (int k = 0; k < kPoints; ++k)
    {
        excess = std::max (excess, base[k] + got[k]);
        leastLoss = std::max (leastLoss, wanted[k]);
    }
    if (excess > 0.5 * leastLoss)
        gains[0] -= excess - 0.5 * leastLoss;
    for (int i = 0; i < nLines; ++i)
    {
        const double r = loop[(size_t) i] / ref; // a longer line loses more per pass
        lineEqGain[(size_t) i] = std::pow (10.0, gains[0] * r / 20.0);
        for (int st = 0; st < AttenuationFit::kStages; ++st)
        {
            const double gs = gains[st + 1] * r;
            lineEq[(size_t) i][(size_t) st].set (std::abs (gs) < 1.0e-7 ? BiquadCoeffs::identity() : stretchFit.designStage (st + 1, gs));
        }
    }
    if (! stretchOn)
        for (auto& line : lineEq)
            for (auto& bq : line)
                bq.reset();
    stretchOn = true;
}

} // namespace bidoo::dsp::reverb
