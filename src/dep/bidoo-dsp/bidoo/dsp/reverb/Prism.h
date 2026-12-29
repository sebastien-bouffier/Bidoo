#pragma once

// PrismReverb: eight reverb algorithms with an optional shimmer, from fadabox's Prism. HALL, ROOM,
// CHAMBER, PLATE and CLOUD run on an eight-line feedback delay network (Hadamard mixing, modulated
// Hermite-interpolated reads, an allpass and frequency-dependent damping in every line); SPRING runs
// two dispersive spring tanks (chains of allpasses in a delay loop, the chirp of a spring); NON-LIN
// and REVERSE are dense tapped bursts with a gated or rising envelope. The shimmer is a pitch
// shifter in the feedback path (since 2026-11-26 two phase vocoders, PhaseVocoderShifter, around the whole
// reverb; before, a delay-line shifter that splices at the best correlation point, also inside three lines).
// The 2026-11-26 voicing (repos/reverb-bench, measured against Valhalla): a modulation floor (no metallic ROOM
// and PLATE, no still tail at MOD 0), dense mode no longer doubling the modulation, darker early reflections
// (DAMP), body under 300 Hz where a snare's came back thin, and the shimmer's octaves fading pass after pass.
// Moved from fadabox unchanged (bit-identical). The per-sample code (run, fdn, spring, burst, the lines' reads,
// the shifter) is here, inline; the preparation, configure()'s work and the tables are in src/Prism.cpp
// (since 2026-12-10, F-392: moved unchanged, bit for bit). It is a second, lighter network next to
// the Grotte core (Fdn16 / FdnReverb): 8 lines with one-pole damping instead of 16 with fitted
// absorption, but with the plate, spring, burst and shimmer voicings. Wet output only.
// Since 2026-11-09 (audit Q3.10, Q3.11) a moved pre-delay crossfades instead of jumping, and the shimmer's
// splice search and the lines' DC guard keep their 48 kHz times at any rate: still settings at 48 kHz bit
// for bit as before, other rates not. Since the same day (from the Bidoo VCV copy, which had them first):
// configure() returns at once when the settings did not change, the per-block coefficients are worked out
// once in prepare(), and a change of algorithm fades the output out (10 ms), clears the buffers while
// silent and fades the new algorithm in (10 ms) instead of clearing them under a playing tail (after
// reset(), when there is no tail, it still switches at once). Settings held: bit for bit as before.
// And, as FdnReverb / FdnEcoReverb: a NaN or an infinity coming in is heard as silence, and an output that
// goes non-finite resets the reverb (that block silent); finite audio bit for bit as before.
// Dense mode (prepare (rate, true); Bidoo VCV REI, 2026-11-25): the FDN algorithms run 16 lines instead of 8
// (log spaced between 0.75 x the shortest and the longest of the eight; PLATE's 2.2 x longer), with deeper,
// slower modulation and 24 diffused early reflections instead of 8 discrete ones. Measured on impulse
// responses: the tail's colour (deviation of its spectrum from a smooth one) down from 1.2-3.3 to 1.1-1.5
// times that of noise, echo density reached in 20-115 ms instead of 20-165 ms, the same RT60 and energy
// (within 0.5 dB). About twice the CPU of the FDN algorithms. Off by default: FadaBox and Potion bit for bit.
// Stretch (Settings::stretch, for cabanon's Grotte, 2026-11-26; off by default, bit for bit): a decay time per frequency
// on the network algorithms, Grotte's Stretch EQ: every line gets absorption filters (AttenuationFit, Grotte's: a
// broadband gain, two shelves and eight octave bells, in double) fitted so the line loses what its own gain and damping
// lose divided by the factor asked at each frequency. One fit at the mean loop, scaled per line; worked out again only
// when the decay, the damping, the lengths or the curve change.

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <initializer_list>
#include <new>
#include <string>
#include <type_traits>
#include <vector>
#include "../core/IdleGate.h"
#include "../core/Random.h"
#include "../core/Trig.h" // sinF: per-sample sines, cheap on MinGW (VCV) too
#include "../shaping/TanhPade.h"
#include "../fft/PhaseVocoderShifter.h"
#include <climits>
#include "AttenuationFit.h"
#include "../core/IsFinite.h"

namespace bidoo::dsp::reverb
{
namespace prism_detail
{
constexpr float kPiF = 3.14159265358979f, kTwoPiF = 2.0f * kPiF;
inline float clampf (float x, float lo, float hi) { return std::min (hi, std::max (lo, x)); }

// tanh as a rational function: within 2e-4 of std::tanh and exactly +-1 from |x| = 4.97 on. The
// shared tanhPade, with the lower clamp first so a NaN reads -4.97 as this copy always did (bit for
// bit on every input)
inline float prismFastTanh (float x) { return tanhPade (std::max (-4.97f, x)); }

inline float prismSoftClip (float x)
{
    const float a = std::abs (x);
    if (a < 0.9f)
        return x;
    const float y = 0.9f + 0.1f * std::tanh ((a - 0.9f) / 0.1f);
    return x < 0 ? -y : y;
}

// xorshift32, for the fixed random patterns of the burst algorithms
using PrismRng = XorShift32;

// in-place 8-point Hadamard transform, normalised (lossless)
template <size_t N>
inline void hadamard (std::array<float, N>& x)
{
    for (int h = 1; h < (int) N; h *= 2)
        for (int i = 0; i < (int) N; i += 2 * h)
            for (int j = i; j < i + h; ++j)
            {
                const float a = x[(size_t) j], b = x[(size_t) (j + h)];
                x[(size_t) j] = a + b;
                x[(size_t) (j + h)] = a - b;
            }
    constexpr float k = N == 8 ? 0.35355339f : 0.25f; // 1 / sqrt (N)
    for (auto& v : x)
        v *= k;
}

constexpr float kSignL[8] { 1, -1, 1, 1, -1, 1, -1, -1 };
constexpr float kSignR[8] { 1, 1, -1, -1, 1, 1, -1, -1 }; // orthogonal to kSignL: uncorrelated sides
constexpr float kErMs[8] { 7.1f, 11.3f, 17.9f, 23.3f, 31.7f, 41.9f, 53.3f, 67.1f };
constexpr float kErGain[8] { 0.85f, -0.7f, 0.62f, -0.55f, 0.46f, -0.38f, 0.3f, -0.24f };
// dense: the outputs' signs, two orthogonal Walsh rows of 16 (the parity of i & 5 and of i & 10)
constexpr float kSign16L[16] { 1, -1, 1, -1, -1, 1, -1, 1, 1, -1, 1, -1, -1, 1, -1, 1 };
constexpr float kSign16R[16] { 1, 1, -1, -1, 1, 1, -1, -1, -1, -1, 1, 1, -1, -1, 1, 1 };
// dense: the eight lengths spread to sixteen (log spaced, a little jitter so no two share a ratio)
constexpr float kJitter16[16] { 0.0f, 0.021f, -0.017f, 0.013f, -0.023f, 0.011f, -0.009f, 0.019f, -0.014f, 0.024f, -0.02f, 0.008f, -0.012f, 0.016f, -0.006f, 0.0f };
} // namespace prism_detail

// PRISM REVERB: eight reverb algorithms with an optional shimmer (a pitch shifter in the feedback path).
// HALL, ROOM, CHAMBER, PLATE and CLOUD run on an eight-line feedback delay network (Hadamard mixing,
// modulated Hermite-interpolated reads, an allpass and frequency-dependent damping in every line);
// SPRING runs two dispersive spring tanks (chains of allpasses in a delay loop, the chirp of a
// spring); NON-LIN and REVERSE are dense tapped bursts with a gated or rising envelope.
class PrismReverb
{
public:
    enum Algo { Hall, Room, Chamber, Plate, Spring, NonLin, Reverse, Cloud, NumAlgos };
    static const std::vector<std::string>& algoNames();
    static const std::vector<std::string>& intervalNames(); // shimmer pitch
    static float intervalSemis (int index, int voice); // voice 0 or 1: the stacked intervals differ
    // Settings::stretchLog2's points: 20 Hz to 20 kHz, a third of an octave apart
    static constexpr int kStretchPoints = 31;
    static double stretchFreq (int k) { return 20.0 * std::pow (1000.0, (double) k / (double) (kStretchPoints - 1)); }

    struct Settings
    {
        int algo = Hall;
        float preMs = 10;
        float decay = 0.5f;   // 0..1: decay time (gate length for NON-LIN / REVERSE); the top = FREEZE
        float damp = 0.4f;    // 0..1: 0 bright, 1 dark
        float mod = 0.3f;     // 0..1: line modulation (chorus in the tail, spring wobble)
        float shimmer = 0;    // 0..1: amount of pitched feedback
        int interval = 4;     // index into intervalNames()
        // (added for Potion; the defaults keep the sound bit for bit) FREEZE without DECAY at its top, so the
        // space does not grow when the tail is held (the FDN algorithms); and a glide of the FDN lines'
        // lengths when DECAY moves (one-pole, ms): 0 jumps to the new lengths, a few hundred ms make DECAY
        // smooth to modulate (a short pitch bend in the tail instead of clicks)
        bool freeze = false;
        float glideMs = 0;
        // (added for Bidoo VCV REI, 2026-11-26, from Grotte; the defaults keep the sound bit for bit) Build Up, 0..1:
        // sparse, distinct early reflections that thicken into the tail (less input diffusion, less smearing of the
        // dense mode's reflections, a weaker allpass in the FDN lines). shimmerTone, 0..1: the shimmer loop's high
        // cut, 1 kHz (dark) to 12 kHz (bright), two poles, so each pass is darker; below 0 it follows DAMP as before
        float buildUp = 0;
        float shimmerTone = -1;
        // (also for REI, Grotte's Size / Density / Depth; below 0, the default, each is as before, bit for bit)
        // size 0..1: the FDN lines' lengths x 0.5 to x 1.5 (0.5: as the algorithm made them), no longer grown by DECAY.
        // density 0..1: the input diffusers' and the lines' allpass gains x 0.5 to x 1.5 (0.5: the algorithm's).
        // depth 0..1: the early reflections from close (louder, 9 kHz) to far (quieter, 4 kHz); 0.3 their usual level
        float size = -1;
        float density = -1;
        float depth = -1;
        // (for cabanon's Grotte, 2026-11-26; off, the default, bit for bit) a decay time per frequency on the network
        // algorithms (HALL, ROOM, CHAMBER, PLATE, CLOUD), Grotte's Stretch EQ: stretchLog2[k] is the log2 of the factor on
        // the decay time at stretchFreq (k), on top of DECAY and DAMP (1: twice as long, -1: half; held within -2..2).
        // Nothing while frozen, nor on SPRING, NON-LIN or REVERSE (no decaying loop to stretch).
        bool stretch = false;
        std::array<float, kStretchPoints> stretchLog2 {};
        // (for cabanon's Grotte, 2026-11-29; 0, the default, bit for bit) rampSamples > 0: what configure () works out
        // from DECAY, DAMP, MOD, the shimmer, Build Up, density, depth and the stretch curve (line gains and damping,
        // allpass and diffuser gains, reflections' level and high cut, modulation depth, the shimmer's gains and high
        // cut, the spring's feedback, the stretch filters) runs from where it is to the new values linearly over that
        // many samples instead of jumping: an owner that moves the settings every rampSamples samples (Grotte: 32)
        // then glides without a step (zipper noise under automation). Not across a change of algorithm.
        int rampSamples = 0;
    };

    // dense: the FDN algorithms' 16-line voicing (see the top of this file), fixed until the next prepare().
    // Out of memory (std::bad_alloc in any buffer, the shimmer's FFTs included): no exception leaves it, the
    // buffers are freed and isPrepared () is false; process () then gives silence (wet only) and reset () does
    // nothing, until a prepare () succeeds (F-087).
    void prepare (float sampleRate, bool dense = false);
    bool isPrepared() const noexcept { return prepared; }
    // clears every buffer (no allocation); the next change of algorithm then switches at once (no fade)
    void reset();
    // wet output only; non-finite input samples are heard as silence, a non-finite output resets the reverb
    void process (const float* inL, const float* inR, float* outL, float* outR, int n, const Settings& s);
    // the pre-delay read now (samples; gliding under Settings::rampSamples), for tests
    double preDelayNow() const { return preCur; }
    // seconds for the decay knob of an algorithm, for the screen and tests
    static float decaySeconds (int algo, float decay01);
    static constexpr float kFreezeAt = 126.5f / 127.0f;

private:
    friend struct PrismTestAccess; // the tests reach the shimmer's shifter alone
    void allocate (float sampleRate, bool dense); // prepare ()'s work; throws std::bad_alloc
    void releaseBuffers() noexcept;
    static constexpr int kLines = 16; // storage; 8 run unless dense
    static constexpr int kEr = 24;    // storage; 8 reflections unless dense
    static constexpr int kSpringStages = 20;
    static constexpr int kTaps = 36;

    struct Allpass
    {
        std::vector<float> buf;
        int pos = 0, len = 1;
        void prepare (int maxLen);
        void reset (int written = INT_MAX); // clears the first `written` slots: all it has been given since its last reset
        void setLength (int l) { len = std::clamp (l, 1, (int) buf.size()); }
        inline float process (float x, float g)
        {
            int r = pos - len;
            if (r < 0)
                r += (int) buf.size();
            const float d = buf[(size_t) r];
            const float v = x - g * d;
            buf[(size_t) pos] = v;
            if (++pos >= (int) buf.size())
                pos = 0;
            return d + g * v;
        }
    };

    // a mono ring buffer with a power-of-two size, read with Hermite interpolation
    struct Line
    {
        std::vector<float> buf;
        int mask = 0, write = 0;
        void prepare (int minLen);
        void reset (int written = INT_MAX); // as Allpass::reset: only the slots pushed since the last reset
        inline void push (float x)
        {
            buf[(size_t) write] = x;
            write = (write + 1) & mask;
        }
        float read (float delay) const; // samples, >= 1
        inline float readInt (int delay) const { return buf[(size_t) ((write - delay) & mask)]; }
    };

    // a delay-line pitch shifter that splices like a tape loop: the read point slides at the pitch ratio
    // and, when it runs out of room, jumps by about a window to the point where the signal best matches
    // (a correlation search), then crossfades; aligned splices keep notes clean instead of rough
    struct Shifter
    {
        Line line;
        float d = 0, d2 = 0, fade = 1, fadeInc = 0;
        // the splice search in samples: set by ear at 48 kHz (384, 3, 6, 5, 480), the same times at any rate
        int matchLen = 384, matchStep = 3, coarseStep = 6, fineReach = 5, search = 480;
        float searchF = 480; // (search as a float, for the per-sample bounds)
        void prepare (float sr);
        void reset();
        float process (float x, float ratio, float windowSamples);
        int bestJump (int from, int lo, int hi) const;
        // the search's numbers: as constants at 48 kHz (so the loops compile as they always did), or scaled
        struct At48k
        {
            static constexpr int len = 384, step = 3, coarse = 6, reach = 5;
        };
        struct Scaled
        {
            int len, step, coarse, reach;
        };
        template <class Numbers>
        int bestJumpWith (int from, int lo, int hi, Numbers numbers) const;
    };

    static bool sameSettings (const Settings& a, const Settings& b)
    {
        return a.algo == b.algo && a.preMs == b.preMs && a.decay == b.decay && a.damp == b.damp && a.mod == b.mod && a.shimmer == b.shimmer
               && a.interval == b.interval && a.freeze == b.freeze && a.glideMs == b.glideMs && a.buildUp == b.buildUp
               && a.shimmerTone == b.shimmerTone && a.size == b.size && a.density == b.density && a.depth == b.depth
               && a.stretch == b.stretch && (! a.stretch || a.stretchLog2 == b.stretchLog2);
    }
    // the buffers and the running state, for reset() and a change of algorithm. Every ring is written once per
    // sample from its start after a clear, so only the first sinceClear slots of each hold anything (a rung-out
    // reverb's buffers are cleared in full, a fresh one's not at all: F-659)
    void clear();
    unsigned long long sinceClear = 0;
    void processFinite (const float* inL, const float* inR, float* outL, float* outR, int n, const Settings& s);
    void configure (const Settings& s);
    // A NaN or an infinite setting would poison the coefficients and then the lines: it is ignored, the
    // last finite value (or the default, before the first configure) holds (F-1096). The check is per
    // block; the copy is made only when a field is not finite.
    static bool settingsFinite (const Settings& s) noexcept;
    Settings finiteSettings (const Settings& s) const noexcept;
    void reconfigure (const Settings& s); // configure()'s work when the settings changed
    // transient: a pre-delay crossfading or the output fading for a change of algorithm (the still loop
    // stays what it always was); with fadingOut, returns as soon as the output has faded out
    template <bool transient>
    int run (const float* inL, const float* inR, float* outL, float* outR, int n, bool fadingOut);
    template <int N>
    void fdn (float inL, float inR, float& outL, float& outR);
    void spring (float inL, float inR, float& outL, float& outR);
    void burst (float inL, float inR, float& outL, float& outR);
    void designStretch (const Settings& s, float t60, float hfRatio);

    float sr = 48000;
    int algo = -1;
    // input
    Line preL, preR;
    std::array<Allpass, 4> inDiffL, inDiffR;
    float inDiffGain = 0.6f, inDiffBase = 0.6f; // the gain used, and the algorithm's (Build Up lowers it)
    // early reflections (from the predelayed input)
    std::array<int, kEr> erTimeL {}, erTimeR {};
    std::array<float, kEr> erGain {};
    std::array<Allpass, 2> erApL, erApR; // dense: the reflections smeared by two allpasses a side
    float erApG = 1;                     // their gains' scale (Build Up: less smearing)
    float erLevelBase = 0;               // the algorithm's reflections level (Settings::depth scales it)
    bool dense = false;
    int nLines = 8, nEr = 8;
    float erLevel = 0;
    // FDN
    std::array<Line, kLines> lines;
    std::array<Allpass, kLines> lineAp, lineAp2; // two allpasses per line: a denser, smoother tail
    std::array<float, kLines> baseLen {}, gain {}, dampB {}, dampZ {}, dcZ {}, lfoPhase {}, lfoInc {}, lfoNow {}, lfoStep {};
    std::array<float, kLines> curLen {}; // the lengths read now: baseLen, or gliding towards it (Settings::glideMs)
    std::array<float, kLines> lens16 {}; // dense: the sixteen lengths (ms) of the algorithm
    float apGain = 0.3f, apBase = 0.3f, dampA = 0.5f, modDepth = 0, lenGlide = 0;
    bool snapLen = true;
    // Settings::stretch: each line's absorption filters (double) and broadband gain; what they were designed from
    AttenuationFit stretchFit;
    std::array<std::array<DBiquad, AttenuationFit::kStages>, kLines> lineEq {};
    std::array<double, kLines> lineEqGain {};
    bool stretchOn = false;
    struct StretchKey
    {
        float t60 = -1, hfRatio = -1;
        std::array<float, kLines> len {};
        std::array<float, kStretchPoints> curve {};
        // (by hand: the VCV copy builds as C++17, no defaulted comparison)
        bool operator== (const StretchKey& o) const { return t60 == o.t60 && hfRatio == o.hfRatio && len == o.len && curve == o.curve; }
    } stretchKey;
    // spring tanks
    struct Tank
    {
        Line line;
        std::vector<float> apX, apY; // the allpass stages' K-sample memories
        int apPos = 0, stretch = 1;  // K
        float lp = 0, hp = 0, out = 0;
        float length = 2000;
        double lfo = 0;
    };
    std::array<Tank, 2> tanks;
    float springA = 0.6f, springFb = 0.8f, springLpA = 0.5f, springHpA = 0.01f;
    // NON-LIN / REVERSE burst
    Line burstL, burstR;
    std::array<int, kTaps> tapTime {};
    std::array<float, kTaps> tapGain {};
    float lastBurstDecay = -1;
    // Settings::rampSamples: the taps' read places (samples) gliding linearly to tapTime when DECAY moved them, the
    // step per sample and the samples left (the last one lands on tapTime: the integer reads again)
    std::array<float, kTaps> tapPos {}, tapStep {};
    int tapGlideLeft = 0;
    std::array<Allpass, 2> outDiffL, outDiffR;
    float burstDampZL = 0, burstDampZR = 0;
    // shimmer: around the whole reverb, every algorithm (since 2026-11-26 two phase vocoders, and no more
    // shifters inside the FDN's lines: their splices left junk between the octaves and their loss was made up,
    // so the octaves outlived the note)
    PhaseVocoderShifter shiftL, shiftR;
    bool prepared = false; // isPrepared ()
    float shimL = 0, shimR = 0, shimEnv = 0, inEnv = 0, shimHpL = 0, shimHpR = 0, shimLpL = 0, shimLpR = 0;
    float shimLp2L = 0, shimLp2R = 0;
    // the early reflections' high cut (since 2026-11-26: walls take the highs off; it followed DAMP nowhere)
    float erLpA = 1, erLpL = 0, erLpR = 0;
    // body: the wet lows lifted under about 300 Hz where an algorithm gave a snare's body back thinner than its top
    // (since 2026-11-26; dB per algorithm in configure)
    float warmGain = 0, warmA = 0, warmL = 0, warmR = 0;
    float shimRatio = 2, shimRatio2 = 2, shimLpA = 0.5f, inGate = 1, shimGain = 0, shimDirect = 0;
    float outGain = 1;
    int preSamples = 0, preTarget = 0, preOld = 0; // the pre-delay read now, the one wanted, the one fading out
    float preFade = 1, preFadeInc = 0;             // below 1: a moved pre-delay crossfading (10 ms)
    double preCur = 0, preMid = 0, preGlideA = 0;  // Settings::rampSamples: the gliding pre-delay (samples), its first
                                                   // stage and their pole
    bool preGlide = false;
    bool snapPre = true;
    float dcA = 0.0008f; // the lines' DC guard: 0.0008 at 48 kHz (about 6 Hz), the same corner at any rate
    // per-block coefficients of run(), from the rate (prepare())
    float shimHpA = 0, gateA = 0, envAtk = 0, envRel = 0, inRelA = 0;
    // the settings last configured: configure() returns at once when they are the same
    Settings lastSettings;
    static constexpr float kModFloorMs = 0.3f; // the lines' least modulation depth (ROOM and PLATE 0.42: their lines are short)
    static constexpr float kShimGain = 0.7f;   // the shimmer loop's gain at SHIMMER 1 (3.2 before the phase vocoders:
                                               // at SHIMMER 0.5 the octave rang 5.7 dB over the note in the tail;
                                               // with the phase vocoder keeping its level at any ratio (F-1032) and 0.7: -3.6 / -5.8 / -38 dB for the first
                                               // three octaves, dense -7 / -23 / -45)
    static constexpr float kShimLpHz = 6000.0f; // its high cut with DAMP at 0
    bool configured = false;
    // Settings::rampSamples: the values configure () ramps (forRamped's order), where they started, their step per
    // sample and their targets; the stretch filters too while they stay on (rampEq)
    static constexpr int kRamped = 12 + 2 * kLines;
    static constexpr int kRampShimGain = 7; // shimGain's place in forRamped's order
    std::array<float, kRamped> rampFrom {}, rampTo {}, rampStep {};
    // (F-024) only the values that move are stepped: where they live (offsets), and their indices (a value whose step is 0 stays where
    // it is, exactly; most of the 12 + 2 x 16 do not move when a knob does, and the lines' own are unused by some algorithms)
    std::array<std::ptrdiff_t, kRamped> rampOff {}; // (byte offsets from this: a copy or a move keeps them right)
    std::array<int, kRamped> rampActive {};
    int rampActiveN = 0;
    std::array<double, kLines> eqGainFrom {}, eqGainTo {}, eqGainStep {};
    std::array<std::array<std::array<double, 5>, AttenuationFit::kStages>, kLines> eqFrom {}, eqTo {}, eqStep {};
    int rampLeft = 0;
    bool rampEq = false, stretchWasOn = false;
    template <class F>
    void forRamped (F&& f)
    {
        for (float* v : { &apGain, &inDiffGain, &erLevel, &erApG, &modDepth, &erLpA, &shimLpA, &shimGain, &shimDirect, &springFb,
                          &springLpA, &dampA })
            f (*v);
        for (auto& g : gain)
            f (g);
        for (auto& b : dampB)
            f (b);
    }
    void saveRampStart();
    void startRamp (int samples);
    void stepRamp();
    void finishEqRamp();
    // a change of algorithm: the output fades out (the old algorithm playing on), the buffers are cleared
    // while silent, the new algorithm fades in; snapAlgo: just reset, nothing to fade
    float switchGain = 1;
    bool snapAlgo = true;
    bool freeze = false;
    unsigned counter = 0;
    // At rest (F-1277): exact zeros in, the tail gone (2.4 x the longest decay time asked since sound last went
    // in, x the stretch, + the pre-delay's and the reflections' reach) and no shimmer or freeze holding it up:
    // the block is silence and the network is left alone, the settings still followed (restBlock).
    bidoo::dsp::IdleGate idle;
    double idleTailSeconds = 0.0;
    double idleTail (const Settings& s) const;
    void restBlock (const Settings& s, int n);
};

namespace prism_detail
{

inline bool isFdn (int algo)
{
    return algo == PrismReverb::Hall || algo == PrismReverb::Room || algo == PrismReverb::Chamber || algo == PrismReverb::Plate
           || algo == PrismReverb::Cloud;
}
} // namespace prism_detail

inline float PrismReverb::Line::read (float delay) const
{
    delay = std::max (1.0f, std::min (delay, (float) (mask - 4)));
    const int i = (int) delay;
    const float t = delay - (float) i;
    // Hermite between the samples delay - 1 .. delay + 2 (older samples are further back)
    const float x0 = buf[(size_t) ((write - i) & mask)];
    const float x1 = buf[(size_t) ((write - i - 1) & mask)];
    const float xm1 = buf[(size_t) ((write - i + 1) & mask)];
    const float x2 = buf[(size_t) ((write - i - 2) & mask)];
    const float c1 = 0.5f * (x1 - xm1);
    const float c2 = xm1 - 2.5f * x0 + 2.0f * x1 - 0.5f * x2;
    const float c3 = 0.5f * (x2 - xm1) + 1.5f * (x0 - x1);
    return ((c3 * t + c2) * t + c1) * t + x0;
}

// the jump (in samples, lo..hi) where the signal best matches the signal at delay 'from' (both compared
// over the stretch just before them, normalised so loudness doesn't decide)
template <class Numbers>
inline int PrismReverb::Shifter::bestJumpWith (int from, int lo, int hi, Numbers numbers) const
{
    constexpr bool fixed = std::is_same_v<Numbers, At48k>;
    const int kLen = fixed ? At48k::len : numbers.len, kStep = fixed ? At48k::step : numbers.step;
    const int coarse = fixed ? At48k::coarse : numbers.coarse, reach = fixed ? At48k::reach : numbers.reach;
    float e0 = 1.0e-9f;
    for (int j = 0; j < kLen; j += kStep)
    {
        const float a = line.readInt (from + j);
        e0 += a * a;
    }
    auto score = [&] (int k)
    {
        float c = 0, e1 = 1.0e-9f;
        for (int j = 0; j < kLen; j += kStep)
        {
            const float b = line.readInt (from + k + j);
            c += line.readInt (from + j) * b;
            e1 += b * b;
        }
        return c / std::sqrt (e0 * e1);
    };
    // coarse (every 6 samples at 48 kHz: no note below 4 kHz slips between), then the best neighbourhood finely
    int best = (lo + hi) / 2;
    float bestScore = -2;
    for (int k = lo; k <= hi; k += coarse)
        if (const float sc = score (k); sc > bestScore)
        {
            bestScore = sc;
            best = k;
        }
    const int centre = best;
    for (int k = std::max (lo, centre - reach); k <= std::min (hi, centre + reach); ++k)
        if (k != centre)
            if (const float sc = score (k); sc > bestScore)
            {
                bestScore = sc;
                best = k;
            }
    return best;
}

inline int PrismReverb::Shifter::bestJump (int from, int lo, int hi) const
{
    // at 48 kHz with the numbers as constants, as it always was (the compiler unrolls them)
    if (matchLen == At48k::len && matchStep == At48k::step && coarseStep == At48k::coarse && fineReach == At48k::reach)
        return bestJumpWith (from, lo, hi, At48k {});
    return bestJumpWith (from, lo, hi, Scaled { matchLen, matchStep, coarseStep, fineReach });
}

inline float PrismReverb::Shifter::process (float x, float ratio, float window)
{
    line.push (x);
    const float slide = ratio - 1.0f; // how fast the read point moves towards the present
    // (searchF: 10 ms, enough to find a period of any note above 100 Hz)
    // the old read point must not reach the present while it fades out
    const float fadeLen = std::max (64.0f, std::min (window * 0.35f, (window - searchF) / (std::abs (slide) + 1.0f)));
    const float lowest = std::max (0.0f, slide) * fadeLen + 4.0f;
    const float highest = window + searchF + 8.0f;
    if (d <= 0.0f)
        d = slide > 0.0f ? lowest + window : 8.0f;
    d -= slide;
    if (fade < 1.0f)
    {
        d2 -= slide;
        fade = std::min (1.0f, fade + fadeInc);
    }
    else if (slide > 0.0f ? d < lowest : (slide < 0.0f && d > highest))
    {
        // splice: the old read point fades out, the new one fades in about a window away
        const int w = (int) window;
        const int jump = slide > 0.0f ? bestJump ((int) d, w - search, w + search) : bestJump ((int) d, -w - search, -w + search);
        d2 = d;
        d += (float) jump;
        fade = 0;
        fadeInc = 1.0f / fadeLen;
    }
    if (fade >= 1.0f)
        return line.read (d);
    const float g = sinF (0.5f * prism_detail::kPiF * fade);
    return g * g * line.read (d) + (1.0f - g * g) * line.read (d2);
}

inline void PrismReverb::configure (const Settings& s)
{
    // the same settings give the same coefficients (everything below depends on them and the rate only)
    if (configured && sameSettings (s, lastSettings))
        return;
    reconfigure (s);
}

inline void PrismReverb::stepRamp()
{
    const bool last = --rampLeft == 0;
    if (last) // every value on its target, the skipped ones too (a step of 0 can hide a target that differs by a sign of zero)
        for (int i = 0; i < kRamped; ++i)
            *reinterpret_cast<float*> (reinterpret_cast<char*> (this) + rampOff[(size_t) i]) = rampTo[(size_t) i];
    else
        for (int j = 0; j < rampActiveN; ++j)
        {
            const size_t i = (size_t) rampActive[(size_t) j];
            float& v = *reinterpret_cast<float*> (reinterpret_cast<char*> (this) + rampOff[i]);
            v += rampStep[i];
        }
    if (rampEq)
        for (int i = 0; i < nLines; ++i)
        {
            lineEqGain[(size_t) i] = last ? eqGainTo[(size_t) i] : lineEqGain[(size_t) i] + eqGainStep[(size_t) i];
            for (int st = 0; st < AttenuationFit::kStages; ++st)
            {
                auto& q = lineEq[(size_t) i][(size_t) st];
                const auto& to = eqTo[(size_t) i][(size_t) st];
                const auto& d = eqStep[(size_t) i][(size_t) st];
                if (last)
                {
                    q.b0 = to[0];
                    q.b1 = to[1];
                    q.b2 = to[2];
                    q.a1 = to[3];
                    q.a2 = to[4];
                }
                else
                {
                    q.b0 += d[0];
                    q.b1 += d[1];
                    q.b2 += d[2];
                    q.a1 += d[3];
                    q.a2 += d[4];
                }
            }
        }
}

// --- the algorithms, one stereo sample each
template <int N>
inline void PrismReverb::fdn (float inL, float inR, float& outL, float& outR)
{
    // N = 8: the original voicing, unchanged; 16: dense
    constexpr const float* signL = N == 8 ? prism_detail::kSignL : prism_detail::kSign16L;
    constexpr const float* signR = N == 8 ? prism_detail::kSignR : prism_detail::kSign16R;
    if ((counter++ & 7) == 0)
        for (int i = 0; i < N; ++i)
        {
            auto& ph = lfoPhase[(size_t) i];
            ph += lfoInc[(size_t) i];
            ph -= std::floor (ph);
            // the read modulation: the sine every 8 samples, the read glides to it in between (steps of 8 samples
            // put side lines at -45 to -55 dB, F-1035)
            lfoStep[(size_t) i] = (1.0f + sinF (prism_detail::kTwoPiF * ph) - lfoNow[(size_t) i]) * 0.125f;
        }
    std::array<float, N> y {};
    float l = 0, r = 0;
    for (int i = 0; i < N; ++i)
    {
        if (lenGlide > 0.0f)
            curLen[(size_t) i] += lenGlide * (baseLen[(size_t) i] - curLen[(size_t) i]);
        lfoNow[(size_t) i] += lfoStep[(size_t) i];
        const float d = curLen[(size_t) i] + modDepth * lfoNow[(size_t) i];
        y[(size_t) i] = lines[(size_t) i].read (d);
        l += signL[i] * y[(size_t) i];
        r += signR[i] * y[(size_t) i];
        // damping (high frequencies decay faster) and a DC guard, then the decay gain
        auto& z = dampZ[(size_t) i];
        const float b = dampB[(size_t) i];
        z = (1.0f - b) * y[(size_t) i] + b * z;
        auto& dc = dcZ[(size_t) i];
        dc += dcA * (z - dc);
        y[(size_t) i] = (z - dc) * gain[(size_t) i];
        if (stretchOn) // Settings::stretch: the line's absorption filters
        {
            double v = (double) y[(size_t) i] * lineEqGain[(size_t) i];
            for (auto& bq : lineEq[(size_t) i])
                v = bq.process (v);
            y[(size_t) i] = (float) v;
        }
    }
    prism_detail::hadamard (y);
    constexpr float inK = N == 8 ? 0.5f : 0.3535534f; // the same input power into twice the lines
    for (int i = 0; i < N; ++i)
    {
        const float in = (i % 2 == 0 ? inL : inR) * (i % 4 < 2 ? inK : -inK);
        lines[(size_t) i].push (lineAp2[(size_t) i].process (lineAp[(size_t) i].process (y[(size_t) i] + in, apGain), apGain * 0.8f));
    }
    constexpr float outK = N == 8 ? 0.35355339f : 0.25f;
    outL = l * outK;
    outR = r * outK;
}

inline void PrismReverb::spring (float inL, float inR, float& outL, float& outR)
{
    const float in[2] { inL, inR };
    float out[2] {};
    for (int t = 0; t < 2; ++t)
    {
        auto& k = tanks[(size_t) t];
        k.lfo += (0.6 + 0.23 * t) / sr;
        k.lfo -= std::floor (k.lfo);
        const float d = k.line.read (k.length + modDepth * (1.0f + sinF (prism_detail::kTwoPiF * (float) k.lfo)));
        out[t] = d;
        // loop filters: the spring's bandwidth
        k.lp += springLpA * (d - k.lp);
        k.hp += springHpA * (k.lp - k.hp);
        const float fbSig = (k.lp - k.hp) * springFb;
        const float cross = tanks[(size_t) (1 - t)].out * 0.12f;
        float x = in[t] * 0.6f + fbSig * 0.94f + cross * springFb;
        // dispersion: stretched first-order allpasses (a + z^-K) / (1 + a z^-K), the chirp
        const int K = k.stretch;
        const int pos = k.apPos;
        for (int s = 0; s < kSpringStages; ++s)
        {
            float* bx = k.apX.data() + s * K;
            float* by = k.apY.data() + s * K;
            const float xd = bx[pos], yd = by[pos];
            const float yv = springA * x + xd - springA * yd;
            bx[pos] = x;
            by[pos] = yv;
            x = yv;
        }
        k.line.push (prism_detail::prismSoftClip (x));
    }
    for (auto& k : tanks)
        k.apPos = (k.apPos + 1) % k.stretch;
    tanks[0].out = out[0];
    tanks[1].out = out[1];
    // the two springs leak into each other's side a little, like one tank with two pickups
    outL = out[0] + 0.3f * out[1];
    outR = out[1] + 0.3f * out[0];
}

inline void PrismReverb::burst (float inL, float inR, float& outL, float& outR)
{
    burstL.push (inL);
    burstR.push (inR);
    float l = 0, r = 0;
    if (tapGlideLeft > 0)
    {
        // the taps on their way to the places DECAY moved them to (Settings::rampSamples), read between samples
        const bool last = --tapGlideLeft == 0;
        for (int k = 0; k < kTaps; ++k)
        {
            float& p = tapPos[(size_t) k];
            p = last ? (float) tapTime[(size_t) k] : p + tapStep[(size_t) k];
            l += tapGain[(size_t) k] * burstL.read (p);
            r += tapGain[(size_t) (kTaps - 1 - k)] * (k % 2 == 0 ? 1.0f : -1.0f) * burstR.read (p + (k % 2 == 0 ? 37.0f : 71.0f));
        }
    }
    else
        for (int k = 0; k < kTaps; ++k)
        {
            const int t = tapTime[(size_t) k];
            l += tapGain[(size_t) k] * burstL.readInt (t);
            r += tapGain[(size_t) (kTaps - 1 - k)] * (k % 2 == 0 ? 1.0f : -1.0f) * burstR.readInt (t + (k % 2 == 0 ? 37 : 71));
        }
    l = outDiffL[1].process (outDiffL[0].process (l, 0.6f), 0.55f);
    r = outDiffR[1].process (outDiffR[0].process (r, 0.6f), 0.55f);
    burstDampZL += dampA * (l - burstDampZL);
    burstDampZR += dampA * (r - burstDampZR);
    outL = burstDampZL;
    outR = burstDampZR;
}

inline bool PrismReverb::settingsFinite (const Settings& s) noexcept
{
    float sum = s.preMs + s.decay + s.damp + s.mod + s.shimmer + s.glideMs + s.buildUp + s.shimmerTone + s.size + s.density + s.depth;
    if (s.stretch)
        for (float v : s.stretchLog2)
            sum += v;
    // each field is far below 1e38 when finite, so a finite sum means every field is finite
    return isFiniteFast (sum);
}

inline PrismReverb::Settings PrismReverb::finiteSettings (const Settings& s) const noexcept
{
    static const Settings defaults {};
    const Settings& held = configured ? lastSettings : defaults;
    Settings c = s;
    const auto fix = [] (float& v, float last) {
        if (! isFiniteFast (v))
            v = last;
    };
    fix (c.preMs, held.preMs);
    fix (c.decay, held.decay);
    fix (c.damp, held.damp);
    fix (c.mod, held.mod);
    fix (c.shimmer, held.shimmer);
    fix (c.glideMs, held.glideMs);
    fix (c.buildUp, held.buildUp);
    fix (c.shimmerTone, held.shimmerTone);
    fix (c.size, held.size);
    fix (c.density, held.density);
    fix (c.depth, held.depth);
    for (int k = 0; k < kStretchPoints; ++k)
        fix (c.stretchLog2[(size_t) k], held.stretchLog2[(size_t) k]);
    return c;
}

inline void PrismReverb::process (const float* inL, const float* inR, float* outL, float* outR, int n, const Settings& settings)
{
    if (! prepared) // out of memory at prepare (): silence, decided once per block
    {
        std::fill (outL, outL + n, 0.0f);
        std::fill (outR, outR + n, 0.0f);
        return;
    }
    Settings cleaned;
    const bool settingsOk = settingsFinite (settings);
    if (! settingsOk)
        cleaned = finiteSettings (settings);
    const Settings& s = settingsOk ? settings : cleaned;
    // At rest (F-1277): a block of exact zeros after the tail is gone is silence, whatever the network would add
    idleTailSeconds = std::max (idleTailSeconds, idleTail (s));
    {
        const int want = std::clamp (s.algo, 0, (int) NumAlgos - 1);
        const bool held = (prism_detail::isFdn (want) && (s.decay >= kFreezeAt || s.freeze)) || s.shimmer > 0.0f || shimGain > 0.0f;
        if (held)
            idle.wake(); // a frozen tail does not decay, a shimmer's loop feeds itself: never at rest
        else if (idle.skip (inL, inR, n, (std::int64_t) (idleTailSeconds * (double) sr)))
        {
            restBlock (s, n);
            std::fill (outL, outL + n, 0.0f);
            std::fill (outR, outR + n, 0.0f);
            return;
        }
    }
    // A NaN or an infinity would stay in the lines for good: the reverb hears silence in its place. A sum
    // per block, so finite audio goes through untouched (bit for bit) for about one add per sample.
    float inSum = 0.0f;
    for (int i = 0; i < n; ++i)
        inSum += inL[i] + inR[i];
    if (isFiniteFast (inSum))
        processFinite (inL, inR, outL, outR, n, s);
    else
    {
        constexpr int kChunk = 64;
        float cleanL[kChunk], cleanR[kChunk];
        for (int done = 0; done < n; done += kChunk)
        {
            const int m = std::min (kChunk, n - done);
            for (int i = 0; i < m; ++i)
            {
                cleanL[i] = isFiniteFast (inL[done + i]) ? inL[done + i] : 0.0f;
                cleanR[i] = isFiniteFast (inR[done + i]) ? inR[done + i] : 0.0f;
            }
            processFinite (cleanL, cleanR, outL + done, outR + done, m, s);
        }
    }
    // the state overflowed (finite input, but far too loud) or something else went wrong: start again,
    // this block silent (reset() only clears: no allocation)
    float outSum = 0.0f;
    for (int i = 0; i < n; ++i)
        outSum += outL[i] + outR[i];
    if (! isFiniteFast (outSum))
    {
        reset();
        std::fill (outL, outL + n, 0.0f);
        std::fill (outR, outR + n, 0.0f);
    }
    else if (idle.fellAsleep())
        idleTailSeconds = 0.0; // the block that tipped it: the tail is over, the next longest decay counts from here
}

// the seconds a tail can last under these settings, until it is under -120 dB: 2.4 x the decay time (the stretch's
// longest factor on the network algorithms), the pre-delay, and the reflections' and diffusers' reach (0.6 s)
inline double PrismReverb::idleTail (const Settings& s) const
{
    const int a = std::clamp (s.algo, 0, (int) NumAlgos - 1);
    double t60 = (double) decaySeconds (a, s.decay);
    if (s.stretch && prism_detail::isFdn (a))
    {
        float top = -2.0f;
        for (float v : s.stretchLog2)
            top = std::max (top, v);
        t60 *= std::exp2 (std::min (2.0, (double) top)); // (held within -2..2)
    }
    return 2.4 * t60 + 0.6 + (double) prism_detail::clampf (s.preMs, 0.0f, 300.0f) * 0.001;
}

// A block at rest: nothing runs, but what the settings would have done to an empty reverb is done, so that the
// next sound meets what a reference that ran through the silence would have: a new algorithm switched at once
// (nothing to fade), a ramp, a moved pre-delay and the lines' glide landed, the modulation's phases turned ahead.
inline void PrismReverb::restBlock (const Settings& s, int n)
{
    if (std::clamp (s.algo, 0, (int) NumAlgos - 1) != algo)
        snapAlgo = true;
    configure (s);
    snapAlgo = false; // (as processFinite () does: the next change of algorithm fades, as on a reverb that ran)
    if (rampLeft > 0)
    {
        rampLeft = 1;
        stepRamp();
    }
    switchGain = 1.0f;
    preFade = 1.0f;
    preSamples = preTarget;
    preCur = preMid = (double) preTarget;
    curLen = baseLen;
    if (tapGlideLeft > 0)
    {
        for (int k = 0; k < kTaps; ++k)
            tapPos[(size_t) k] = (float) tapTime[(size_t) k];
        tapGlideLeft = 0;
    }
    // the autonomous modulation: the phases as after n more samples (double, one step), the reads at their places
    const unsigned before = counter;
    counter += (unsigned) n;
    if (prism_detail::isFdn (algo))
    {
        // (fdn () advances the phases when counter++ & 7 == 0: once per eight calls). The phases take the same float steps
        // as the running reverb (a closed form drifts after minutes of silence and the modulation would meet the next
        // sound in another place); the reads' glide (lfoNow) ends where the last of those steps leaves it.
        const unsigned first = (8u - (before & 7u)) & 7u; // the sample of the first step in this block
        if ((unsigned) n > first)
        {
            const unsigned calls = (((unsigned) n - first) + 7u) >> 3;
            const unsigned lastAt = first + 8u * (calls - 1u);
            const float k = (float) ((unsigned) n - lastAt); // glide steps taken since the last one
            for (int i = 0; i < nLines; ++i)
            {
                auto& ph = lfoPhase[(size_t) i];
                const float inc = lfoInc[(size_t) i];
                for (unsigned c = 1; c < calls; ++c)
                {
                    ph += inc;
                    ph -= std::floor (ph);
                }
                const float prevTarget = 1.0f + sinF (prism_detail::kTwoPiF * ph);
                ph += inc;
                ph -= std::floor (ph);
                const float target = 1.0f + sinF (prism_detail::kTwoPiF * ph);
                const float step = (target - prevTarget) * 0.125f;
                lfoNow[(size_t) i] = prevTarget + k * step;
                lfoStep[(size_t) i] = step;
            }
        }
        else
            for (int i = 0; i < nLines; ++i)
                lfoNow[(size_t) i] += (float) n * lfoStep[(size_t) i]; // still gliding to the last target
    }
    else if (algo == Spring)
        for (int t = 0; t < 2; ++t)
        {
            auto& k = tanks[(size_t) t];
            // (the running reverb's own sums, so minutes of rest leave the phase where running through them would)
            for (int i = 0; i < n; ++i)
            {
                k.lfo += (0.6 + 0.23 * t) / sr;
                if (k.lfo >= 1.0)
                    k.lfo -= 1.0; // (what floor () takes off: the step is far under 1)
            }
            k.apPos = (int) ((unsigned long long) k.apPos + (unsigned long long) n) % k.stretch; // the dispersion's ring turns too
        }
}

inline void PrismReverb::processFinite (const float* inL, const float* inR, float* outL, float* outR, int n, const Settings& s)
{
    const int want = std::clamp (s.algo, 0, (int) NumAlgos - 1);
    for (int done = 0; done < n;)
    {
        // a new algorithm while a tail plays: the old one plays on (with the other settings new) while the
        // output fades out; once silent, configure() switches (clearing the buffers) and the new one fades in
        const bool fadingOut = algo >= 0 && want != algo && ! snapAlgo && switchGain > 0.0f;
        if (fadingOut)
        {
            Settings held = s;
            held.algo = algo;
            configure (held);
        }
        else
            configure (s);
        snapAlgo = false;
        int ran = 0;
        // the crossfades only while something moves: still, the loop is what it always was
        if (! fadingOut && switchGain >= 1.0f && preFade >= 1.0f && preTarget == preSamples && preCur == (double) preTarget
            && preMid == (double) preTarget)
            ran = run<false> (inL + done, inR + done, outL + done, outR + done, n - done, false);
        else
            ran = run<true> (inL + done, inR + done, outL + done, outR + done, n - done, fadingOut);
        done += ran;
        sinceClear += (unsigned long long) ran;
    }
}

template <bool transient>
inline int PrismReverb::run (const float* inL, const float* inR, float* outL, float* outR, int n, bool fadingOut)
{
    // (a shimmer ramping up from 0 is on from this call's first sample: Settings::rampSamples)
    const bool shimmerOn = shimGain > 0.0f || (rampLeft > 0 && rampTo[kRampShimGain] > 0.0f);
    if (! shimmerOn)
        shimL = shimR = 0;
    const float hpA = shimHpA;
    const float gateTarget = freeze ? 0.0f : 1.0f;
    for (int i = 0; i < n; ++i)
    {
        if (rampLeft > 0)
            stepRamp(); // Settings::rampSamples
        const float lpA = shimLpA;
        preL.push (inL[i]);
        preR.push (inR[i]);
        inGate += gateA * (gateTarget - inGate);
        // A moved pre-delay would jump to another place in the input (a click): 10 ms of crossfade
        // instead, to where it is wanted when the fade starts, so a knob on the move is chased.
        float preG = 1, preInL = 0, preInR = 0;
        bool preFrac = false; // a gliding pre-delay between two samples (Settings::rampSamples)
        if constexpr (transient)
        {
            if (preGlide)
            {
                // (no crossfade: one under way lands, the read glides, in double so it reaches the target)
                preFade = 1.0f;
                preSamples = preTarget;
                if (preCur != (double) preTarget || preMid != (double) preTarget)
                {
                    preMid += preGlideA * ((double) preTarget - preMid);
                    preCur += preGlideA * (preMid - preCur);
                    // (in double the steps stay far above the rounding down to here: it always lands)
                    if (std::abs ((double) preTarget - preCur) < 1.0e-4 && std::abs ((double) preTarget - preMid) < 1.0e-4)
                        preCur = preMid = (double) preTarget;
                }
                preFrac = preCur != (double) preTarget;
            }
            if (preFrac)
            {
                preInL = preL.read ((float) preCur);
                preInR = preR.read ((float) preCur);
            }
            else if (preFade >= 1.0f && preTarget != preSamples)
            {
                preOld = preSamples;
                preSamples = preTarget;
                preFade = 0;
            }
            if (! preFrac)
            {
                preInL = preL.readInt (preSamples);
                preInR = preR.readInt (preSamples);
            }
            if (preFade < 1.0f)
            {
                preFade = std::min (1.0f, preFade + preFadeInc);
                preG = preFade * preFade * (3.0f - 2.0f * preFade);
                preInL = preG * preInL + (1.0f - preG) * preL.readInt (preOld);
                preInR = preG * preInR + (1.0f - preG) * preR.readInt (preOld);
            }
            if (! preGlide)
                preCur = preMid = preSamples; // (the crossfade's place: where a glide would start)
        }
        else
        {
            preInL = preL.readInt (preSamples);
            preInR = preR.readInt (preSamples);
        }
        float xL = inGate * preInL + shimL, xR = inGate * preInR + shimR;
        for (int k = 0; k < 4; ++k)
        {
            xL = inDiffL[(size_t) k].process (xL, inDiffGain);
            xR = inDiffR[(size_t) k].process (xR, inDiffGain);
        }
        float oL = 0, oR = 0;
        if (prism_detail::isFdn (algo))
        {
            if (dense)
                fdn<16> (xL, xR, oL, oR);
            else
                fdn<8> (xL, xR, oL, oR);
        }
        else if (algo == Spring)
            spring (xL, xR, oL, oR);
        else
            burst (xL, xR, oL, oR);
        if (erLevel > 0.0f)
        {
            float eL = 0, eR = 0;
            if (preFrac) // the reflections glide with the pre-delay
                for (int k = 0; k < nEr; ++k)
                {
                    eL += erGain[(size_t) k] * preL.read ((float) (preCur + erTimeL[(size_t) k]));
                    eR += erGain[(size_t) k] * preR.read ((float) (preCur + erTimeR[(size_t) k]));
                }
            else
                for (int k = 0; k < nEr; ++k)
                {
                    eL += erGain[(size_t) k] * preL.readInt (preSamples + erTimeL[(size_t) k]);
                    eR += erGain[(size_t) k] * preR.readInt (preSamples + erTimeR[(size_t) k]);
                }
            if (transient && preG < 1.0f) // the pre-delay on the move: the old reflections fade out with it
            {
                float oldL = 0, oldR = 0;
                for (int k = 0; k < nEr; ++k)
                {
                    oldL += erGain[(size_t) k] * preL.readInt (preOld + erTimeL[(size_t) k]);
                    oldR += erGain[(size_t) k] * preR.readInt (preOld + erTimeR[(size_t) k]);
                }
                eL = preG * eL + (1.0f - preG) * oldL;
                eR = preG * eR + (1.0f - preG) * oldR;
            }
            erLpL += erLpA * (eL - erLpL);
            erLpR += erLpA * (eR - erLpR);
            eL = erLpL;
            eR = erLpR;
            if (dense)
            {
                eL = erApL[1].process (erApL[0].process (eL, 0.6f * erApG), 0.55f * erApG);
                eR = erApR[1].process (erApR[0].process (eR, 0.6f * erApG), 0.55f * erApG);
            }
            oL += inGate * erLevel * 0.5f * eL;
            oR += inGate * erLevel * 0.5f * eR;
        }
        if (warmGain > 0.0f)
        {
            warmL += warmA * (oL - warmL);
            warmR += warmA * (oR - warmR);
            oL += warmGain * warmL;
            oR += warmGain * warmR;
        }
        oL *= outGain;
        oR *= outGain;

        // shimmer: the wet signal pitch shifted and band limited, heard directly and fed back into the
        // input so every pass climbs (or falls) another interval; a level follower and a soft clip keep
        // the pitched tail from running away
        if (shimmerOn)
        {
            const float inLvl = 0.5f * (std::abs (inL[i]) + std::abs (inR[i]));
            inEnv += (inLvl > inEnv ? envAtk : inRelA) * (inLvl - inEnv);
            const float lvl = 0.5f * (std::abs (shimLpL) + std::abs (shimLpR));
            shimEnv += (lvl > shimEnv ? envAtk : envRel) * (lvl - shimEnv);
            // the pitched tail may grow up to about the input's level, never past it
            const float agc = std::min (1.0f, (0.35f * inEnv + 1.0e-5f) / (shimEnv + 1.0e-5f));
            float sL = shiftL.process (oL), sR = shiftR.process (oR);
            shimHpL += hpA * (sL - shimHpL);
            shimHpR += hpA * (sR - shimHpR);
            sL -= shimHpL;
            sR -= shimHpR;
            shimLp2L += lpA * (sL - shimLp2L);
            shimLp2R += lpA * (sR - shimLp2R);
            shimLpL += lpA * (shimLp2L - shimLpL);
            shimLpR += lpA * (shimLp2R - shimLpR);
            shimL = prism_detail::prismFastTanh (shimLpL * shimGain * agc);
            shimR = prism_detail::prismFastTanh (shimLpR * shimGain * agc);
            oL += shimDirect * shimLpL;
            oR += shimDirect * shimLpR;
        }
        if constexpr (transient)
        {
            // a change of algorithm: 10 ms out, 10 ms in (smoothstep; exactly 1 when not switching)
            switchGain = fadingOut ? std::max (0.0f, switchGain - preFadeInc) : std::min (1.0f, switchGain + preFadeInc);
            const float g = switchGain * switchGain * (3.0f - 2.0f * switchGain);
            outL[i] = oL * g;
            outR[i] = oR * g;
            if (fadingOut && switchGain <= 0.0f)
                return i + 1; // silent: process() switches and goes on with the new algorithm
        }
        else
        {
            outL[i] = oL;
            outR[i] = oR;
        }
    }
    return n;
}
} // namespace bidoo::dsp::reverb
