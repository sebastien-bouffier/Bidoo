#pragma once

// A slot of the engine: its settings, the drive that moves its parameters along their macro curves, its
// LFOs, envelope follower and fades, around one Effect (Effects.h). Engine.h runs eight of them in a chain.

#include "Effects.h"
#include "Pattern.h"
#include "Macros.h"
#include "../../core/Math.h"
#include "../../core/Smoothing.h"
#include "../../synth/ModPolarity.h"
#include "../../synth/Envelope.h"
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>
#include <vector>

namespace bidoo::dsp::glitch
{
struct ModSettings
{
    int shape = 0;           // LFO shape (lfoShapeNames)
    double rateBeats = 1.0;  // LFO cycle length
    float depth = 0.0f;
    bool byDrive = false;    // depth scaled by the drive (the modulation grows as the knob is pushed)
    // Extras (after the others; the defaults leave the LFO as it was)
    float swing = 0.0f;      // 0..1: delays the odd steps of the step shapes (Euclid, Curve) by up to half a step
    int snap = 0;            // 0 off; n: the value snaps to n levels each side of the centre
    int steps = 8;           // step shapes: steps in the cycle, 1..32
    int hits = 3;            // Euclid: hits among the steps
    int rotate = 0;          // Euclid: the pattern's rotation in steps
    bool hitRestart = false; // F-1886: a hit counted by the Hits source (divider applied) restarts the cycle too
};

// A slot's drawn envelope: up to Breakpoints::kMax points (a fixed array) over a length in beats, started by a
// block (or the knob), by a note (Engine::noteOn) or by the slot's input rising over a level.
struct DrawnSettings
{
    enum Trigger { Block = 0, Note = 1, Level = 2, Hits = 3 }; // Hits: the engine's attack detector (F-1545)

    bidoo::dsp::Breakpoints points; // sanitized by the caller
    double lengthBeats = 4.0;
    float depth = 0.0f;             // 0: not computed
    bool byDrive = false;
    bool loop = false;              // false: once, then its last value
    int trigger = Block;
    float level = 0.25f;            // Level: the envelope follower's value (linear) that starts it
};

// What one slot's parameters say for the coming block.
// Someone watching a slot's filter (Mangle's FILTER page, F-1553): handed the slot's wet signal before and after its
// filter (mono, the mean of the two channels) and the filter's frequency now (Hz, gliding and modulated) and Q, each
// piece it plays. Nobody watches by default (cOPIA never does): the slot then does what it did, at no cost.
struct FilterWatch
{
    virtual ~FilterWatch() = default;
    // The audio thread: no allocation, lock or I/O. `n` <= kMaxPiece.
    virtual void wet (const float* pre, const float* post, int n, float hz, float q) noexcept = 0;
};

struct SlotSettings
{
    Fx fx = Fx::Off;
    float base[kNumTargets] {};    // where the targets' knobs are, 0..1 (P1..P5, frequency, mix)
    float amount[kNumTargets] {};  // macro amounts, -1..1
    Curve curve[kNumTargets] {};
    uint8_t polarity[kNumTargets][kNumMods] {}; // per assignment: 0 none, 1 UNI, 2 BI (Macros::Polarity)
    float depth[kNumTargets][kNumMods] {};      // per assignment, signed, -1..1 (1: the modulator's full swing)
    int filter = 0;
    float q = 0.707f, pan = 0.0f, gain = 1.0f;

    float knob = 0.0f;          // the live knob, 0..1
    bool knobInControl = false; // touched, held or moving: it punches in over the pattern
    ModSettings lfo[2];
    float envAttackMs = 5.0f, envReleaseMs = 120.0f, envDepth = 0.0f;
    bool envByDrive = false;
    DrawnSettings drawn;
    GateSettings gate;          // the Gate's drawn steps and Level settings (F-1548)
    float delayOffset = 0.0f;   // the Delay's left / right offset (F-1550): -0.5..0.5, how much later one side repeats
    FilterWatch* watch = nullptr; // F-1553: who watches this slot's filter (none: nobody)
};

// The dry / wet laws (Turnado's five): the dry and wet gains for a mix of 0..1.
inline void lawGains (int law, float m, float& dry, float& wet)
{
    switch (law)
    {
        case 1:  dry = 1.0f - m; wet = m; break;                     // X-Fade
        case 2:  dry = 1.0f; wet = m; break;                         // Dry: the dry stays
        case 3:  dry = 1.0f - m; wet = 1.0f; break;                  // Wet: the wet stays
        case 4:  dry = 0.0f; wet = m; break;                         // Wet only
        default: dry = std::cos (m * Pi<float>::halfPi);
                 wet = std::sin (m * Pi<float>::halfPi); break; // Equal power
    }
}

// The engine protects itself from NaN and infinity (core/Math.h's zeroNonFinite, the plugins' block
// guard): what comes in (the input, the sidechain, cOPIA's live history: HistoryBuffer::write) is
// heard as silence where it is not finite, and a slot whose output goes non-finite starts again from
// silence. Each check is a block's sum, the samples scanned only when it is not finite, so finite
// audio goes through bit for bit and the cost is one add per sample.
inline bool blockIsFinite (const float* x, int n)
{
    float sum = 0.0f;
    for (int i = 0; i < n; ++i)
        sum += x[i];
    return isFiniteFast (sum);
}

inline bool blockIsFinite (const float* l, const float* r, int n)
{
    float sum = 0.0f;
    for (int i = 0; i < n; ++i)
        sum += l[i] + r[i];
    return isFiniteFast (sum);
}

// A gain that glides towards its target sample by sample (about 15 ms). Targets change only at
// control points, so the result is the same whatever the host's buffer size.
struct Smooth
{
    bidoo::dsp::IncrementalSmoother<float> s;
    float target = 0.0f;
    bool started = false;

    void prepare (double sr)
    {
        s.setCoefficient (bidoo::dsp::IncrementalSmoother<float>::coefficientForSamples (0.015 * sr));
        started = false;
    }

    void set (float t)
    {
        if (! isFiniteFast (t))
            return; // a non-finite gain or pan is ignored: the last target holds (F-1096)
        target = t;
        if (! started)
        {
            s.setCurrentValue (t);
            started = true;
        }
    }

    float next() { return s.next (target); }
};

// The control rate: the targets are worked out every 32 samples of the history's counter (and at
// every step), whatever the host's buffer size.
constexpr int kControl = 32;

// The slot's input, kept for the few milliseconds an effect with latency (Texture, Cross Mod, Resonator, Modal,
// Pitch, the spectral kit) is late, so that the slot's dry signal can be delayed by as much and the two stay in phase.
// Slot::prepare sizes it to the effect's longest latency at that rate (F-1796: the spectral kit's frame and hop grow by
// powers of two with the rate, past 40 ms from 50 001 to 51 150 Hz and from 100 001 to 102 350 Hz, where the dry was early).
class DryDelay
{
public:
    void prepare (double sampleRate, double seconds = 0.04)
    {
        sampleRate = safeSampleRate (sampleRate); // (F-1096)
        int size = 1;
        while (size < (int) (sampleRate * seconds) + 2)
            size <<= 1;
        for (auto& b : buf)
            b.assign ((size_t) size, 0.0f);
        mask = size - 1;
        pos = 0;
    }

    // Silence, as after prepare (audio thread: allocates nothing)
    void clear()
    {
        for (auto& b : buf)
            std::fill (b.begin(), b.end(), 0.0f);
        pos = 0;
    }

    void push (float l, float r)
    {
        buf[0][(size_t) pos] = l;
        buf[1][(size_t) pos] = r;
        pos = (pos + 1) & mask;
    }

    // n samples at once (the same as n pushes)
    void pushBlock (const float* l, const float* r, int n)
    {
        const int size = mask + 1;
        if (n >= size)
        {
            pos = (pos + n - size) & mask; // the samples before the last `size` only move the write place
            l += n - size;
            r += n - size;
            n = size;
        }
        const int first = jmin (n, size - pos);
        std::copy (l, l + first, buf[0].data() + pos);
        std::copy (r, r + first, buf[1].data() + pos);
        if (first < n)
        {
            std::copy (l + first, l + n, buf[0].data());
            std::copy (r + first, r + n, buf[1].data());
        }
        pos = (pos + n) & mask;
    }

    int maxDelay() const { return mask; }

    // `delay` samples ago (0: the one pushed last)
    void read (int delay, float& l, float& r) const
    {
        const auto at = (size_t) ((pos - 1 - jlimit (0, mask, delay)) & mask);
        l = buf[0][at];
        r = buf[1][at];
    }

private:
    std::vector<float> buf[2];
    int mask = 0, pos = 0;
};

// Up to kBank envelope followers of the same input run together: each is the serial chain it always was, and the
// chains are independent, so the processor works on all of them at once (the arithmetic of each is unchanged)
constexpr int kBank = 9;
inline void followBank (float* const* envs, const float* att, const float* rel, int count,
                        const float* l, const float* r, int n)
{
    float e[kBank] {}, a[kBank] {}, d[kBank] {};
    for (int k = 0; k < count; ++k)
    {
        e[k] = *envs[k];
        a[k] = att[k];
        d[k] = rel[k];
    }
    for (int i = 0; i < n; ++i)
    {
        const float x = jmax (std::abs (l[i]), std::abs (r[i]));
        for (int k = 0; k < kBank; ++k)
            e[k] += (x > e[k] ? a[k] : d[k]) * (x - e[k]);
    }
    for (int k = 0; k < count; ++k)
        *envs[k] = e[k] < 1.0e-9f ? 0.0f : e[k];
}

// ---------------------------------------------------------------------------------------------
class Slot
{
public:
    static constexpr int kMaxPiece = 32;
    static constexpr float kKnobThreshold = 0.02f; // the live knob engages the slot above this

    void prepare (double sampleRate, int index)
    {
        sampleRate = safeSampleRate (sampleRate); // (F-1096)
        sr = sampleRate;
        slot = index;
        fadeStep = (float) (1.0 / (0.004 * sampleRate)); // 4 ms fades in and out
        declickLen = jmax (16, (int) (0.003 * sampleRate));
        declickLeft = 0;
        retrigger = false;
        lastWet[0] = lastWet[1] = prevWet[0] = prevWet[1] = 0.0f;
        inFade = 1.0f;
#ifndef BIDOO_DSP_GLITCH_LITE
        effect.seedNoise (0x21u + 0x9E3779B1u * (uint32_t) (index + 1)); // (F-067) each slot's own random draws
#endif
        effect.prepare (sampleRate);
        dryDelay.prepare (sampleRate, std::max (0.04, (double) effect.longestLatency() / safeSampleRate (sampleRate)));
        filter.reset();
        fade = 0.0f;
        playing = false;
        lastFx = Fx::Off;
        dryLatency = -1;
        dryFadeLeft = 0;
        drive = target = env = 0.0f;
        sinceTrigger = 0;
        lastControl = 0;
        levelTime = -1;
        levelArmed = true;
        drawnPos = -1.0f;
        freqLog = -1.0f;
        paramRampLeft = 0;
        for (auto* g : { &dryGain, &wetGain, &panL, &panR })
            g->prepare (sampleRate);
    }

    // Back to silence, as prepare leaves the slot (a host reset; audio thread: allocates nothing). The
    // effect's big buffers are cleared before their next use (Effect::recover).
    void reset()
    {
        declickLeft = 0;
        retrigger = false;
        declick[0] = declick[1] = 0.0f;
        lastWet[0] = lastWet[1] = prevWet[0] = prevWet[1] = 0.0f;
        inFade = 1.0f;
        effect.recover();
        dryDelay.clear();
        filter.reset();
        fade = 0.0f;
        playing = false;
        lastFx = Fx::Off;
        dryLatency = -1;
        dryFadeLeft = 0;
        drive = target = env = 0.0f;
        sinceTrigger = 0;
        lastControl = 0;
        levelTime = -1;
        levelArmed = true;
        drawnPos = -1.0f;
        freqLog = -1.0f;
        paramRampLeft = 0;
        for (auto* g : { &dryGain, &wetGain, &panL, &panR })
            g->prepare (sr);
    }

    // The word for this piece: playing or not, a block (or the knob) starting here, and the drive.
    // True when the slot starts from silence.
    bool setLane (bool on, bool blockStart, float driveTarget, const SlotSettings& s, const Clock& c, int seed)
    {
        if (! isFiniteFast (driveTarget))
            driveTarget = target; // a non-finite knob or level is ignored: the last drive holds (F-1096)
        target = driveTarget;
        bool fromSilence = false;
        if (on && (blockStart || ! playing))
        {
            const bool continuing = fade > 0.0f;
            fromSilence = ! continuing;
            if (! continuing)
            {
                inFade = 0.0f; // the effect's input comes in with the slot (its delay lines start empty)
                filter.reset();
                drive = driveTarget;
                dryLatency = -1; // from silence the dry tap jumps straight to the effect's latency
            }
            sinceTrigger = 0;
            lastControl = c.counter;
            computeTargets (s, c, seed);
            effect.trigger (s.fx, p, c, continuing);
            snapParams();
            retrigger = continuing; // a block on a block: the effect starts afresh while it sounds
            lastFx = s.fx;
        }
        playing = on;
        return fromSilence;
    }

    bool isSounding() const { return playing || fade > 0.0f; }
    const float* globals = nullptr;      // the global sources' values now, natural range (the engine's)
    const float* globalScales = nullptr; // and their depths
    const int64_t* noteTime = nullptr;   // the last note's sample (the history's count), -1 before any
    const int64_t* hitTime = nullptr;    // the last hit counted (Hits source, divider applied), -1 before any
    // The input's attacks Repeat and Slicer start a slice on (F-1545), null: on the grid as before
    void setHitLog (const bidoo::dsp::HitDetector* log) noexcept { effect.hitLog = log; }
    int getGateStep() const { return effect.drawnGateStep(); } // the Gate's drawn step now, -1 outside Drawn
    float getDrawnPos() const { return drawnPos; } // 0..1 through the drawn envelope, -1 while not running
    float getDrive() const { return playing ? drive : 0.0f; }
    float getTarget (int t) const { return live[t]; }
    float getMod (int m) const { return modNow[m]; }            // modulator m now, in its natural range (-1..1 or 0..1)
    float getModScale (int m) const { return modScaleNow[m]; }  // and its depth (x the drive with By drive)
    float getLfoPhase (int m) const                              // 0..1 through the cycle (display only: worked out when read)
    {
        const double cycles = lfoBeats[m] / jmax (1.0e-6, lfoRateBeats[m]);
        return (float) (cycles - std::floor (cycles));
    }

    // `control`: a control point (every kControl samples of the history, and every step).
    // (sideL, sideR): the sidechain (the plugin's input without one), for the effects that take a second signal.
    void process (const SlotSettings& s, int law, int seed, const History& h, const Clock& c, float* l, float* r, int n, bool control,
                  const float* sideL = nullptr, const float* sideR = nullptr)
    {
        if (! playing && fade <= 0.0f)
        {
            if (control)
                watchLevel (s.drawn, c.counter);
            follow (s, l, r, n); // the envelope follower listens all the time
            effect.listen (s.fx, s.base, l, r, n);
            for (int i = 0; i < n; ++i)
                dryDelay.push (l[i], r[i]);
            sinceTrigger += n;
            return;
        }

        effect.gateSet = s.gate;
        effect.delayOffset = s.delayOffset;
        if (control)
        {
            // the drive glides (about 8 ms); the targets follow it and the modulators
            const float elapsed = (float) (c.counter - lastControl);
            lastControl = c.counter;
            drive += (1.0f - std::exp (-elapsed / (float) (0.008 * sr))) * (target - drive);
            computeTargets (s, c, seed);
            if (s.fx != lastFx)
            {
                effect.trigger (s.fx, p, c, true); // another effect while playing: starts afresh, crossfaded
                lastFx = s.fx;
                retrigger = true;
                snapParams();
            }
            else
                glideParams();
            if (s.filter > 0)
            {
                const float f = std::log (freqMap().convertFrom0to1 (live[kTargetFreq]));
                const bool first = freqLog < 0.0f;
                freqLog = first ? f : freqLog + (1.0f - std::exp (-elapsed / (float) (0.015 * sr))) * (f - freqLog);
                if (first)
                    filter.set (std::exp (freqLog), s.q, sr);
                else
                    filter.glide (std::exp (freqLog), s.q, sr, kControl); // to the next control point, sample by sample
            }
            float dg, wg;
            lawGains (law, live[kTargetMix], dg, wg);
            dryGain.set (dg);
            wetGain.set (wg * s.gain);
            panL.set (jmin (1.0f, 1.0f - s.pan));
            panR.set (jmin (1.0f, 1.0f + s.pan));
        }

        follow (s, l, r, n); // after the control point: what it read is the same whatever the buffer size

        float wl[kMaxPiece], wr[kMaxPiece];
        // From silence the effect's input fades in with the slot, as its output does: a delay line starts
        // empty, and an input let in at once would come out of it as a step (Delay's first echo, the
        // flanger's tap) long after the slot's own fade
        const float* effL = l;
        const float* effR = r;
        float fl[kMaxPiece], fr[kMaxPiece];
        if (inFade < 1.0f)
        {
            for (int i = 0; i < n; ++i)
            {
                inFade = jmin (1.0f, inFade + fadeStep);
                fl[i] = l[i] * inFade;
                fr[i] = r[i] * inFade;
            }
            if (lastFx != Fx::Pitch && (lastFx < Fx::Freeze || lastFx > Fx::Corrupt)) // these recorded the input while resting: a ramp in it would be heard later
            {
                effL = fl;
                effR = fr;
            }
        }
        int done = 0;
        for (; done < n && paramRampLeft > 0; ++done)
        {
            // a parameter gliding to the control point's value: the effect runs a sample at a time
            if (--paramRampLeft == 0)
                std::copy (p, p + kNumEffectParams, pNow);
            else
                for (int k = 0; k < kNumEffectParams; ++k)
                    pNow[k] += pStep[k];
            Clock at = c;
            at.counter += done;
            at.offset += done;
            effect.process (lastFx, pNow, seed, slot, h, at, effL + done, effR + done, wl + done, wr + done, 1,
                            sideL != nullptr ? sideL + done : nullptr, sideR != nullptr ? sideR + done : nullptr);
        }
        if (done < n)
        {
            Clock at = c;
            at.counter += done;
            at.offset += done;
            effect.process (lastFx, pNow, seed, slot, h, at, effL + done, effR + done, wl + done, wr + done, n - done,
                            sideL != nullptr ? sideL + done : nullptr, sideR != nullptr ? sideR + done : nullptr);
        }
        const int latency = effect.latency (lastFx, p);
        if (latency != dryLatency)
        {
            // another effect (or Cross Mod's vocoder type) while playing: the wet crossfades, so the
            // dry crossfades from its old tap to the new one too (a jump between taps clicks when
            // the mix lets the dry through)
            if (dryLatency >= 0)
            {
                dryFrom = dryLatency;
                dryFadeLeft = kDryFade;
            }
            dryLatency = latency;
        }

        float watchedPre[kMaxPiece];
        FilterWatch* const watch = s.watch;
        if (watch != nullptr)
            for (int i = 0; i < n; ++i)
                watchedPre[i] = 0.5f * (wl[i] + wr[i]);

        if (s.filter > 0)
            for (int i = 0; i < n; ++i)
            {
                filter.step();
                wl[i] = filter.tick (0, wl[i], s.filter);
                wr[i] = filter.tick (1, wr[i], s.filter);
            }

        if (watch != nullptr)
        {
            float watchedPost[kMaxPiece];
            for (int i = 0; i < n; ++i)
                watchedPost[i] = 0.5f * (wl[i] + wr[i]);
            // the filter's frequency as it plays (gliding to the modulated target); off, where it would be
            const float hz = s.filter > 0 && freqLog >= 0.0f ? std::exp (freqLog) : freqMap().convertFrom0to1 (live[kTargetFreq]);
            watch->wet (watchedPre, watchedPost, n, hz, s.q);
        }

        // An effect started afresh while it sounds (Gate's envelope, Tape's head, the grains, the flanger's
        // delay start over) would switch its output in one sample: the step to where it was glides away over
        // 3 ms (raised cosine), so the wet carries on from its last two samples
        if (retrigger)
        {
            retrigger = false;
            declick[0] = 2.0f * lastWet[0] - prevWet[0] - wl[0];
            declick[1] = 2.0f * lastWet[1] - prevWet[1] - wr[0];
            declickLeft = declickLen;
        }
        for (int i = 0; i < n; ++i)
        {
            if (declickLeft > 0)
            {
                const float t = 0.5f - 0.5f * std::cos (Pi<float>::pi * (float) declickLeft-- / (float) declickLen);
                wl[i] += declick[0] * t;
                wr[i] += declick[1] * t;
            }
            prevWet[0] = lastWet[0];
            prevWet[1] = lastWet[1];
            lastWet[0] = wl[i];
            lastWet[1] = wr[i];
            fade = playing ? jmin (1.0f, fade + fadeStep) : jmax (0.0f, fade - fadeStep);
            const float d = dryGain.next(), w = wetGain.next();
            dryDelay.push (l[i], r[i]);
            float dl = l[i], dr = r[i]; // the dry signal, as late as the wet one
            if (latency > 0)
                dryDelay.read (latency, dl, dr);
            if (dryFadeLeft > 0)
            {
                float ol, orr;
                dryDelay.read (dryFrom, ol, orr);
                // the old tap's share, a raised cosine: no kink in the slope at either end
                const float t = 0.5f - 0.5f * std::cos (Pi<float>::pi * (float) dryFadeLeft-- / (float) kDryFade);
                dl += (ol - dl) * t;
                dr += (orr - dr) * t;
            }
            const float outL = dl * d + wl[i] * w * panL.next();
            const float outR = dr * d + wr[i] * w * panR.next();
            l[i] += (outL - l[i]) * fade;
            r[i] += (outR - r[i]) * fade;
        }
        sinceTrigger += n;

        // A non-finite output (an overflow: the slot's input is always finite) would stay in the
        // effect's loops and reach every slot after this one: the bad samples go silent and the slot
        // starts again from silence. The check is the piece's sum, so finite audio is untouched.
        if (! blockIsFinite (l, r, n))
        {
            float* ch[2] = { l, r };
            bidoo::dsp::zeroNonFinite (ch, 2, n);
            effect.recover();
            filter.reset();
            freqLog = -1.0f;
            env = 0.0f;
            // the declick reads the last wet samples: none of the bad ones may come back through it (F-1096)
            declickLeft = 0;
            declick[0] = declick[1] = 0.0f;
            lastWet[0] = lastWet[1] = prevWet[0] = prevWet[1] = 0.0f;
        }
    }

private:
    // The step shapes (Euclid: a decaying pulse on each hit, -1 between; Curve: seeded random points joined by
    // smooth ramps) with swing, and the snap of any shape.
    float lfoExtra (const ModSettings& m, double cycles, float ph, int seed, int index) const
    {
        float v;
        if (m.shape < 6)
            v = lfoBase (m.shape, ph, cycles, seed, index);
        else
        {
            const int n = jlimit (1, 32, m.steps);
            const double x = (cycles - std::floor (cycles)) * n;
            const double sw = (double) jlimit (0.0f, 1.0f, m.swing) * 0.5;
            const double pair = std::floor (x * 0.5), pp = x - 2.0 * pair;
            int i = (int) pair * 2;
            double f;
            if (pp < 1.0 + sw)
                f = pp / (1.0 + sw);
            else
            {
                ++i;
                f = (pp - 1.0 - sw) / (1.0 - sw);
            }
            i = jmin (i, n - 1);
            if ((n & 1) != 0 && i == n - 1)
                f = pp; // an odd count's last step has no partner: it keeps its length
            const float ff = (float) jlimit (0.0, 1.0, f);
            if (m.shape == 6)
            {
                const int h = jlimit (0, n, m.hits);
                const int k = (((i + m.rotate) % n) + n) % n;
                v = ((k * h) % n < h) ? 1.0f - 2.0f * ff : -1.0f;
            }
            else
            {
                const int64_t base = (int64_t) std::floor (cycles) * n + i;
                float a, b, c, d;
                draw2 (seed, 600 + slot * 4 + index, base, a, b);
                draw2 (seed, 600 + slot * 4 + index, base + 1, c, d);
                const float t = ff * ff * (3.0f - 2.0f * ff);
                v = 2.0f * (a + (c - a) * t) - 1.0f;
            }
        }
        if (m.snap > 0)
            v = std::round (v * (float) m.snap) / (float) m.snap;
        return v;
    }

    float lfoBase (int shape, float ph, double cycles, int seed, int index) const
    {
        switch (shape)
        {
            case 1:  return 1.0f - 4.0f * std::abs (ph - 0.5f);
            case 2:  return 2.0f * ph - 1.0f;
            case 3:  return 1.0f - 2.0f * ph;
            case 4:  return ph < 0.5f ? 1.0f : -1.0f;
            case 5:
            {
                float a, b;
                draw2 (seed, 16 + slot * 4 + index, (int64_t) std::floor (cycles), a, b);
                return 2.0f * a - 1.0f;
            }
            default: return std::sin (ph * Pi<float>::twoPi);
        }
    }

    // An LFO's value (-1..1), `beats` after the slot was triggered (the knob or a block restarts it).
    float lfoValue (const ModSettings& m, double beats, int seed, int index) const
    {
        const double cycles = beats / jmax (1.0e-6, m.rateBeats);
        const float ph = (float) (cycles - std::floor (cycles));
        if (m.shape >= 6 || m.snap > 0)
            return lfoExtra (m, cycles, ph, seed, index);
        switch (m.shape)
        {
            case 1:  return 1.0f - 4.0f * std::abs (ph - 0.5f);     // triangle
            case 2:  return 2.0f * ph - 1.0f;                        // saw up
            case 3:  return 1.0f - 2.0f * ph;                        // saw down
            case 4:  return ph < 0.5f ? 1.0f : -1.0f;                // square
            case 5:                                                  // random, seeded per cycle
            {
                float a, b;
                draw2 (seed, 16 + slot * 4 + index, (int64_t) std::floor (cycles), a, b);
                return 2.0f * a - 1.0f;
            }
            default: return std::sin (ph * Pi<float>::twoPi);
        }
    }

public:
    // The envelope follower's coefficients, worked out again only when the times or the rate changed (the same
    // arithmetic as before: two std::exp per slot per control point were a good part of an idle slot's cost)
    void followCoefs (const SlotSettings& s, float& att, float& rel)
    {
        if (s.envAttackMs != coefAttMs || sr != coefSr)
        {
            coefAttMs = s.envAttackMs;
            coefAtt = 1.0f - std::exp (-1.0f / (float) (jmax (0.1f, s.envAttackMs) * 0.001 * sr));
        }
        if (s.envReleaseMs != coefRelMs || sr != coefSr)
        {
            coefRelMs = s.envReleaseMs;
            coefRel = 1.0f - std::exp (-1.0f / (float) (jmax (1.0f, s.envReleaseMs) * 0.001 * sr));
        }
        coefSr = sr;
        att = coefAtt;
        rel = coefRel;
    }

    void follow (const SlotSettings& s, const float* l, const float* r, int n)
    {
        float att, rel;
        followCoefs (s, att, rel);
        for (int i = 0; i < n; ++i)
        {
            const float x = jmax (std::abs (l[i]), std::abs (r[i]));
            env += (x > env ? att : rel) * (x - env);
        }
        if (env < 1.0e-9f)
            env = 0.0f;
    }

    float coefAttMs = -1.0f, coefRelMs = -1.0f, coefAtt = 0.0f, coefRel = 0.0f;
    double coefSr = 0.0;

public:
    // A slot that neither plays nor fades: the signal goes through it as it is (the engine runs the followers
    // of such slots together, followBank)
    bool isIdle() const { return ! playing && fade <= 0.0f; }
    float& envelope() { return env; }
    // the rest of an idle slot's block (its follower is run by the caller)
    void idleRest (const SlotSettings& s, const float* l, const float* r, int n)
    {
        effect.listen (s.fx, s.base, l, r, n);
        dryDelay.pushBlock (l, r, n);
        sinceTrigger += n;
    }

private:
    // The targets now: knob + amount x curve(drive) + the modulators, 0..1.
    void computeTargets (const SlotSettings& s, const Clock& c, int seed)
    {
        // Each LFO runs from the slot's trigger (a block or the knob) or, with hitRestart, from the last hit
        // counted when that came later (F-1886).
        const double beats = (double) sinceTrigger * c.beatsPerSample;
        const int64_t sinceHit = hitTime != nullptr && *hitTime >= 0 ? jmax ((int64_t) 0, c.counter - *hitTime) : sinceTrigger;
        double lfoAt[2];
        for (int m = 0; m < 2; ++m)
        {
            lfoAt[m] = s.lfo[m].hitRestart && sinceHit < sinceTrigger ? (double) sinceHit * c.beatsPerSample : beats;
            lfoBeats[m] = lfoAt[m]; // the LFOs' phases for the display: getLfoPhase
            lfoRateBeats[m] = s.lfo[m].rateBeats;
        }
        // Each modulator in its natural range (LFOs and random -1..1, the envelopes and the step 0..1)
        // and its depth; each assignment converts it to its own UNI / BI (the shared modulation model,
        // bidoo-dsp ModPolarity) and scales it by its signed depth. At depth 100 % on both, a BI
        // modulator swings its target by the knob's whole range both ways.
        float mods[kNumMods], scales[kNumMods];
        for (int m = 0; m < 2; ++m)
        {
            const bool on = s.lfo[m].depth > 0.0f;
            scales[m] = on ? s.lfo[m].depth * (s.lfo[m].byDrive ? drive : 1.0f) : 0.0f;
            mods[m] = on ? lfoValue (s.lfo[m], lfoAt[m], seed, m) : 0.0f;
        }
        mods[2] = env > 1.0e-5f ? jlimit (0.0f, 1.0f, (gainToDecibels (env) + 48.0f) / 48.0f) : 0.0f;
        scales[2] = s.envDepth * (s.envByDrive ? drive : 1.0f);
        for (int g = 0; g < kNumGlobalMods; ++g)
        {
            mods[globalModIndex (g)] = globals != nullptr ? globals[g] : 0.0f;
            scales[globalModIndex (g)] = globalScales != nullptr ? globalScales[g] : 0.0f;
        }
        computeDrawn (s.drawn, c, mods[kModDrawn], scales[kModDrawn]);

        for (int m = 0; m < kNumMods; ++m)
        {
            modNow[m] = mods[m];
            modScaleNow[m] = scales[m];
        }
        for (int t = 0; t < kNumTargets; ++t)
        {
            float v = s.base[t] + s.amount[t] * curveValue (s.curve[t], drive);
            for (int m = 0; m < kNumMods; ++m)
                if (const auto pol = s.polarity[t][m]; pol != 0)
                    v += s.depth[t][m]
                         * (scales[m] * bidoo::dsp::convertModSource (mods[m], modIsBipolar (m), pol == 2 ? bidoo::dsp::ModPolarity::Bi
                                                                                                         : bidoo::dsp::ModPolarity::Uni));
            if (v == v) // a NaN (a knob, an amount, a depth or a modulator) is ignored: the last value holds (F-1096)
                live[t] = jlimit (0.0f, 1.0f, v);
        }
        for (int k = 0; k < kNumEffectParams; ++k)
            p[k] = live[k];
    }

    // The drawn envelope now (0..1) and its depth; 0 before its first trigger.
    void computeDrawn (const DrawnSettings& d, const Clock& c, float& value, float& scale)
    {
        value = scale = 0.0f;
        drawnPos = -1.0f;
        if (d.depth <= 0.0f)
        {
            levelArmed = true;
            return;
        }
        watchLevel (d, c.counter);
        scale = d.depth * (d.byDrive ? drive : 1.0f);
        int64_t since = sinceTrigger;
        if (d.trigger == DrawnSettings::Note)
        {
            if (noteTime == nullptr || *noteTime < 0)
                return;
            since = jmax ((int64_t) 0, c.counter - *noteTime);
        }
        else if (d.trigger == DrawnSettings::Level)
        {
            if (levelTime < 0)
                return;
            since = c.counter - levelTime;
        }
        else if (d.trigger == DrawnSettings::Hits)
        {
            if (hitTime == nullptr || *hitTime < 0)
                return;
            since = jmax ((int64_t) 0, c.counter - *hitTime);
        }
        const double cycles = (double) since * c.beatsPerSample / jmax (1.0e-6, d.lengthBeats);
        drawnPos = (float) (d.loop ? cycles - std::floor (cycles) : jmin (1.0, cycles));
        value = d.points.valueAt (drawnPos);
    }

public:
    // The level trigger, at every control point, playing or not (between blocks too): the input over the level
    // starts the drawn envelope; it arms again 3 dB under.
    void watchLevel (const DrawnSettings& d, int64_t counter)
    {
        if (d.depth <= 0.0f || d.trigger != DrawnSettings::Level)
            return;
        if (levelArmed && env > d.level)
        {
            levelTime = counter;
            levelArmed = false;
        }
        else if (env < d.level * 0.708f)
            levelArmed = true;
    }

private:
    int64_t levelTime = -1;
    bool levelArmed = true;
    float drawnPos = -1.0f;
    double sr = 44100.0;
    int slot = 0;
    float fade = 0.0f, fadeStep = 0.01f;
    bool playing = false;
    float drive = 0.0f, target = 0.0f, env = 0.0f;
    int64_t sinceTrigger = 0, lastControl = 0;
    float freqLog = -1.0f; // the filter frequency's log, gliding (below 0: not started)
    float live[kNumTargets] {}, p[kNumEffectParams] {};
    // What the effect plays: p, or on its way there. A continuous parameter that moved at a control point
    // glides to its new value over the next kControl samples, a step per sample (no zipper); a stepped one
    // (a mode, a length, semitones) changes at once. paramRampLeft 0: pNow is p.
    float pNow[kNumEffectParams] {}, pStep[kNumEffectParams] {};
    int paramRampLeft = 0;

    void snapParams()
    {
        std::copy (p, p + kNumEffectParams, pNow);
        paramRampLeft = 0;
    }

    void glideParams()
    {
        bool moving = false;
        for (int k = 0; k < kNumEffectParams; ++k)
        {
            if (numSteps (paramDef (lastFx, k)) > 0)
            {
                pNow[k] = p[k];
                pStep[k] = 0.0f;
                continue;
            }
            pStep[k] = (p[k] - pNow[k]) / (float) kControl;
            moving = moving || p[k] != pNow[k];
        }
        if (moving)
            paramRampLeft = kControl;
        else
            snapParams();
    }
    float modNow[kNumMods] {}, modScaleNow[kNumMods] {};
    double lfoBeats[2] {}, lfoRateBeats[2] { 1.0, 1.0 };
    Fx lastFx = Fx::Off;
    static constexpr int kDryFade = 64; // samples: the dry tap's crossfade when the latency changes
public:
    // How late this slot's output is (F-1010): its effect's latency while it sounds, 0 at rest.
    int soundingLatency() const { return (playing || fade > 0.0f) && dryLatency > 0 ? dryLatency : 0; }
private:
    int dryLatency = -1, dryFrom = 0, dryFadeLeft = 0;
    bool retrigger = false;             // the effect started afresh while sounding: its wet glides from where it was
    int declickLen = 128, declickLeft = 0;
    float declick[2] {}, lastWet[2] {}, prevWet[2] {};
    float inFade = 1.0f;                // the effect's input, fading in after a start from silence
    Effect effect;
    DryDelay dryDelay;
    Svf filter;
    Smooth dryGain, wetGain, panL, panR;
};
} // namespace bidoo::dsp::glitch
