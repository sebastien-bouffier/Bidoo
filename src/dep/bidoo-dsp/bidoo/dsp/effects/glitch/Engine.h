#pragma once

// The engine: clock, step-accurate block splitting, the history buffer, the slot chain and the
// master section. Mangle's, moved here unchanged; cOPIA (Bidoo VCV) runs it on a captured loop.
//
// Every audio block is cut at step boundaries (and into pieces of at most 32 samples, the control
// rate), so a block in the pattern starts on its step whatever the host's buffer size. On each
// piece each slot gets one drive (0..1), Turnado's knob: from the pattern's gesture blocks, or from
// the live knob when a hand (or a controller, or automation) is on it. The drive moves the slot's
// parameters along their macro curves, the LFOs and the envelope follower are added on top, then
// the slots run in order, each one fading in and out over a few milliseconds.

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
};

// A slot's drawn envelope: up to Breakpoints::kMax points (a fixed array) over a length in beats, started by a
// block (or the knob), by a note (Engine::noteOn) or by the slot's input rising over a level.
struct DrawnSettings
{
    enum Trigger { Block = 0, Note = 1, Level = 2 };

    bidoo::dsp::Breakpoints points; // sanitized by the caller
    double lengthBeats = 4.0;
    float depth = 0.0f;             // 0: not computed
    bool byDrive = false;
    bool loop = false;              // false: once, then its last value
    int trigger = Block;
    float level = 0.25f;            // Level: the envelope follower's value (linear) that starts it
};

// What one slot's parameters say for the coming block.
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
    return std::isfinite (sum);
}

inline bool blockIsFinite (const float* l, const float* r, int n)
{
    float sum = 0.0f;
    for (int i = 0; i < n; ++i)
        sum += l[i] + r[i];
    return std::isfinite (sum);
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
        if (! std::isfinite (t))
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
// Pitch: the longest, 31 ms) is late, so that the slot's dry signal can be delayed by as much and the two stay in phase.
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
        dryDelay.prepare (sampleRate);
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
        if (! std::isfinite (driveTarget))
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
    float getDrawnPos() const { return drawnPos; } // 0..1 through the drawn envelope, -1 while not running
    float getDrive() const { return playing ? drive : 0.0f; }
    float getTarget (int t) const { return live[t]; }
    float getMod (int m) const { return modNow[m]; }            // modulator m now, in its natural range (-1..1 or 0..1)
    float getModScale (int m) const { return modScaleNow[m]; }  // and its depth (x the drive with By drive)
    float getLfoPhase (int m) const                              // 0..1 through the cycle (display only: worked out when read)
    {
        const double cycles = lfoBeats / jmax (1.0e-6, lfoRateBeats[m]);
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

        if (s.filter > 0)
            for (int i = 0; i < n; ++i)
            {
                filter.step();
                wl[i] = filter.tick (0, wl[i], s.filter);
                wr[i] = filter.tick (1, wr[i], s.filter);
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
        const double beats = (double) sinceTrigger * c.beatsPerSample;
        lfoBeats = beats; // the LFOs' phases for the display: getLfoPhase
        for (int m = 0; m < 2; ++m)
            lfoRateBeats[m] = s.lfo[m].rateBeats;
        // Each modulator in its natural range (LFOs and random -1..1, the envelopes and the step 0..1)
        // and its depth; each assignment converts it to its own UNI / BI (the shared modulation model,
        // bidoo-dsp ModPolarity) and scales it by its signed depth. At depth 100 % on both, a BI
        // modulator swings its target by the knob's whole range both ways.
        float mods[kNumMods], scales[kNumMods];
        for (int m = 0; m < 2; ++m)
        {
            const bool on = s.lfo[m].depth > 0.0f;
            scales[m] = on ? s.lfo[m].depth * (s.lfo[m].byDrive ? drive : 1.0f) : 0.0f;
            mods[m] = on ? lfoValue (s.lfo[m], beats, seed, m) : 0.0f;
        }
        mods[2] = env > 1.0e-5f ? jlimit (0.0f, 1.0f, (gainToDecibels (env) + 48.0f) / 48.0f) : 0.0f;
        scales[2] = s.envDepth * (s.envByDrive ? drive : 1.0f);
        for (int m = kNumSlotMods; m < kNumSlotMods + kNumGlobalMods; ++m)
        {
            mods[m] = globals != nullptr ? globals[m - kNumSlotMods] : 0.0f;
            scales[m] = globalScales != nullptr ? globalScales[m - kNumSlotMods] : 0.0f;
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
    double lfoBeats = 0.0, lfoRateBeats[2] { 1.0, 1.0 };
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

// ---------------------------------------------------------------------------------------------
// Where the host is (or nothing: the engine runs its own clock).
struct HostPosition
{
    bool valid = false, playing = false;
    double ppq = 0.0, bpm = 120.0;
};

// A note of the host's MIDI that plays a scene (the processor keeps the knobs' keys and CCs).
struct NoteEvent
{
    int pos, note;
    bool on;
};

// The global modulation sources, the same for every slot.
struct GlobalSettings
{
    float scAttackMs = 5.0f, scReleaseMs = 150.0f, scDepth = 0.5f;   // sidechain envelope (the input without a sidechain)
    double randomBeats = 0.5;                                        // seeded random: a new value every...
    float randomSmooth = 0.0f, randomDepth = 0.5f;                   // ...glided over this part of it
    int stepMode = 0;                                                // step index over the pattern, the bar or the beat
    float stepDepth = 0.5f;
};

struct EngineSettings
{
    SlotSettings slots[kNumSlots];
    bool laneOn[kNumSlots] {}; // the effect, mute and solo applied
    float weight[kNumSlots] {}; // the Chance lane's odds for each slot
    int trigger = 0;            // what a scene note does: 0 Host (the scene only), 1 Gate, 2 Latch
    bool gated = false;         // Gate and Latch modes: the pattern runs only while a note has it open
    double quantizeBeats = 0.0; // the grid a scene note waits for (0: at once)
    bool sceneLock = false;     // notes leave the scene alone (they still start and stop)
    Pattern* record = nullptr;  // REC: the knobs in control write their moves into this pattern
    int order[kNumSlots] { 0, 1, 2, 3, 4, 5, 6, 7 }; // the slots, in the order the signal goes through them
    bool dynamicFlow = false;   // the slot started last goes first (Turnado's dynamic signal flow)
    GlobalSettings global;
    int law = 0, seed = 1;
    bool internalClock = false;
    double tempo = 120.0;
    int beats = 4, divisions = 4;
    float masterMix = 1.0f, masterPan = 0.0f, masterGain = 1.0f;
    // A second history the capture effects of some slots read instead of the engine's own (cOPIA: the
    // engine runs on a captured loop, and a LIVE slot stutters the live input). The caller writes it
    // in step with the engine: as many samples, from the same moment, before each process() call, so
    // the engine's counter addresses both. Null (Mangle): every slot reads the engine's history.
    const History* liveHistory = nullptr;
    bool liveSource[kNumSlots] {};
};

class Engine
{
public:
    static constexpr int kChunk = 2048;
    bool display = true;     // setDisplay
    float shownStep = -1.0f; // the play head at the end of the last chunk, for playStep

    // maxBlock: the host's block size (a mono input's second side is that long)
    void prepare (double sampleRate, int maxBlock = kChunk)
    {
        sampleRate = safeSampleRate (sampleRate); // (F-1096)
        sr = sampleRate;
        lastBpm = 120.0;
        nextPpq = 0.0;
        sideAttMs = sideRelMs = std::numeric_limits<float>::quiet_NaN(); // NaN: no value equals it, so the first use works them out
        monoRight.assign ((size_t) jmax (1, maxBlock), 0.0f);
        pendingScene = -1;
        pendingStart = pendingStop = pendingDue = false;
        activeNote = -1;
        open = false; // patternStart stays: only a start sets it
        history.prepare (sampleRate, 12.0, 2); // half- and quarter-rate copies for readFast
        for (int s = 0; s < kNumSlots; ++s)
        {
            slots[s].prepare (sampleRate, s);
            slots[s].globals = globalMods;
            slots[s].globalScales = globalScales;
            slots[s].noteTime = &noteTime;
        }
        scEnv = randomValue = 0.0f;
        flowWasDynamic = false;
        lastGlobalControl = 0;
        noteTime = -1;
        numNotesDue = 0;
        for (auto& g : globalMods)
            g = 0.0f;
        for (auto& g : globalScales)
            g = 0.0f;
        intClock.reset();
        lastStep = -1;
        chosen = -1;
        for (auto& w : laneWasOn)
            w = false;
        for (auto& b : blocks)
            b = {};
        for (auto& rec : recording)
            rec = {};
        limiterGain = 1.0f;
        limiterRelease = 1.0f - std::exp (-1.0f / (float) (0.12 * sampleRate));
        {
            // eight slots' latencies in a row. A spectral-kit one is size + hop, the size growing with the rate
            // (SpectralFx: 1024 to 50 kHz, 2048 to 100 kHz, 4096 above): 0.3 s is enough except just above a step,
            // where eight of them last longer (at 50.1 kHz 0.41 s).
            const int fftSize = sampleRate <= 12800.0 ? 256 : sampleRate <= 25600.0 ? 512 : sampleRate <= 50000.0 ? 1024
                              : sampleRate <= 100000.0 ? 2048 : 4096;
            masterDry.prepare (sampleRate, std::max (0.3, 8.0 * (double) (fftSize + fftSize / 4) / sampleRate));
        }
        masterLatency = masterFrom = masterFadeLeft = 0;
        for (auto* g : { &mDry, &mWet, &mPanL, &mPanR })
            g->prepare (sampleRate);
        playStep.store (-1.0f);
        shownStep = -1.0f;
    }

    // A host's reset (CLAP reset, a VST3 stop): every slot, the history, the internal clock and the
    // pattern's place back to silence, as after prepare; the scene notes waiting are dropped. Audio
    // thread: allocates nothing; the history forgets at once and zeroes its memory over the next writes
    // (HistoryBuffer::clear: in one go it was 56 MB at 192 kHz, 5.8 ms, 17 blocks of 64 samples; now
    // 0.014 ms), and each slot's recover clears its effects' state.
    void reset()
    {
        pendingScene = -1;
        pendingStart = pendingStop = pendingDue = false;
        activeNote = -1;
        open = false;
        history.clear();
        for (auto& s : slots)
            s.reset();
        scEnv = randomValue = 0.0f;
        flowWasDynamic = false;
        lastGlobalControl = 0;
        noteTime = -1;
        numNotesDue = 0;
        for (auto& g : globalMods)
            g = 0.0f;
        for (auto& g : globalScales)
            g = 0.0f;
        intClock.reset();
        lastStep = -1;
        chosen = -1;
        for (auto& w : laneWasOn)
            w = false;
        for (auto& b : blocks)
            b = {};
        for (auto& rec : recording)
            rec = {};
        limiterGain = 1.0f;
        masterDry.clear();
        masterLatency = masterFrom = masterFadeLeft = 0;
        for (auto* g : { &mDry, &mWet, &mPanL, &mPanR })
            g->prepare (sr);
        playStep.store (-1.0f);
        shownStep = -1.0f;
    }

    // In place on (l, r), any length. (scL, scR): the sidechain, or null (then the input).
    void process (float* l, float* r, int n, const HostPosition& hostIn, const EngineSettings& set, const Pattern& pattern,
                  const float* scL = nullptr, const float* scR = nullptr)
    {
        const HostPosition host = sanePosition (hostIn);
        const bool internal = set.internalClock || ! host.valid;
        const double bpm = tempoOf (internal, host, set);
        lastBpm = bpm;
        const double beatsPerSample = bpm / 60.0 / sr;
        const bool running = (internal || host.playing) && (! set.gated || open);
        playStart = set.gated ? patternStart : 0.0;

        // the internal clock counts samples at its tempo (a tempo change starts a new origin)
        if (internal)
            intClock.setTempo (bpm, sr);
        const double origin = internal ? intClock.origin() : host.ppq;
        const int64_t first = internal ? intClock.samples() : 0;

        for (int done = 0; done < n;)
        {
            const int len = jmin (kChunk, n - done);
            processChunk (l + done, r + done, len, origin, first + done, beatsPerSample, running, set, pattern,
                          scL != nullptr ? scL + done : nullptr, scR != nullptr ? scR + done : nullptr);
            done += len;
        }
        if (internal)
            intClock.advance (n);
        else
            nextPpq = origin + n * beatsPerSample; // where the host should be next: a non-finite position reads it (F-1096)
        if (display)
            publishDisplay();
    }

    // Whether an editor or panel reads the displays below (default true: cOPIA's panel is always there; Mangle
    // sets it from the kit's editorOpen () every block). False: nothing is published. Audio thread, before process.
    void setDisplay (bool on) noexcept { display = on; }

    const History& getHistory() const { return history; }

    // A note for the drawn envelopes triggered by notes, `pos` samples into the next block (in time order; at most
    // kMaxNotes waiting, a later one then takes the last place). Audio thread, before process / processBlock.
    void noteOn (int pos)
    {
        numNotesDue = jmin (numNotesDue + 1, kMaxNotes);
        notesDue[numNotesDue - 1] = history.getWritten() + jmax (0, pos);
    }

    // The play head position (beats) `i` samples into the next block, as process() will count it.
    double ppqAt (int i, const HostPosition& hostIn, const EngineSettings& set) const
    {
        const HostPosition host = sanePosition (hostIn);
        const bool internal = set.internalClock || ! host.valid;
        const double bpm = tempoOf (internal, host, set);
        if (! internal)
            return host.ppq + i * bpm / 60.0 / sr;
        return intClock.ppqAt (i, bpm, sr);
    }

    // The pattern starts again from its first step (a scene note in Gate and Latch modes).
    void restart()
    {
        lastStep = -1;
        for (auto& w : laneWasOn)
            w = false;
    }

    // Gate and Latch modes: a note has the pattern running.
    bool isOpen() const { return open; }
    // How late the chain's output is now, in samples (F-1010): what a dry path around the engine
    // (Mangle's bass bypass) waits for.
    int chainLatency() const { return masterLatency; }
    // The most chainLatency can ever report, in samples (the master's dry delay line): after prepare. A dry path
    // around the engine sizes its own delay from it, never from a second constant.
    int maxChainLatency() const { return masterDry.maxDelay(); }

    // Whether slot s's lane (its block, a Chance pick or the knob) had it playing at the end of the last block.
    bool isLaneOn (int s) const { return laneWasOn[s]; }

    // The host's block, scene notes included. The notes ask for a scene switch, a start or a stop,
    // due at the next step of the quantize grid (scheduleNotes); the block is cut where one is due.
    // r: null for a mono input (the engine runs on the one channel on both sides, then averages them).
    // `scenes` is the processor's side of a switch:
    //   const EngineSettings& settings()   this block's settings (as they are after a switch)
    //   const Pattern& pattern()           the pattern that plays
    //   bool switchTo (int scene)          the switch; false when the scenes' store is busy (try again
    //                                      on the next sample)
    //   void reread (int numSamples)       the settings again, for the rest of the block
    template <class Scenes>
    void processBlock (float* l, float* r, int n, const HostPosition& hostIn, const NoteEvent* notes, int numNotes,
                       const float* scL, const float* scR, Scenes& scenes)
    {
        const HostPosition host = sanePosition (hostIn);
        scheduleNotes (notes, numNotes, host, scenes.settings());

        // mono: the engine runs on monoRight's length at most (a host may send more than it said)
        const int maxRun = r != nullptr ? n : (int) monoRight.size();
        const auto& first = scenes.settings();
        const double beatsPerSample = tempoOf (first.internalClock || ! host.valid, host, first) / 60.0 / sr;
        for (int done = 0; done < n;)
        {
            auto hostHere = host;
            hostHere.ppq = host.ppq + done * beatsPerSample;
            int end = n;
            if (pendingDue)
            {
                const double ppqHere = ppqAt (0, hostHere, scenes.settings()); // the engine's position now
                const double dueF = std::ceil ((pendingPpq - ppqHere) / beatsPerSample - 1.0e-6);
                const int due = (int) std::min (std::max (0.0, dueF), (double) (n - done)); // a NaN reads 0: no cast of it (F-1096)
                if (due == 0)
                {
                    // now: the scene, then the start or stop
                    if (pendingScene < 0 || scenes.switchTo (pendingScene))
                    {
                        pendingScene = -1;
                        if (pendingStart)
                        {
                            open = true;
                            patternStart = pendingPpq;
                            restart();
                        }
                        if (pendingStop)
                            open = false;
                        pendingStart = pendingStop = pendingDue = false;
                        scenes.reread (n - done);
                    }
                    else
                    {
                        pendingPpq = ppqAt (1, hostHere, scenes.settings()); // the store is busy: try on the next sample
                    }
                }
                end = done + jmax (1, due);
            }
            end = jmin (end, done + maxRun);

            float* right = r != nullptr ? r + done : monoRight.data();
            if (r == nullptr)
                std::copy (l + done, l + end, right);
            process (l + done, right, end - done, hostHere, scenes.settings(), scenes.pattern(),
                     scL != nullptr ? scL + done : nullptr, scR != nullptr ? scR + done : nullptr);
            if (r == nullptr)
                for (int i = 0; i < end - done; ++i)
                    l[done + i] = 0.5f * (l[done + i] + right[i]);
            done = end;
        }
    }

    // For the editor: the step under the play head (fractional, -1 when stopped), which slots sound,
    // their drives and where their targets are.
    std::atomic<float> playStep { -1.0f };
    std::atomic<bool> sounding[kNumSlots] {};
    std::atomic<float> liveDrive[kNumSlots] {};
    std::atomic<float> liveTarget[kNumSlots][kNumTargets] {};
    std::atomic<float> liveMod[kNumSlots][kNumMods] {};      // each modulator now, natural range, per slot
    std::atomic<float> liveModScale[kNumSlots][kNumMods] {}; // and its depth
    std::atomic<float> liveLfoPhase[kNumSlots][2] {};     // the LFOs' position in their cycle, 0..1
    std::atomic<float> liveDrawnPos[kNumSlots] {};        // the drawn envelope's position, 0..1, -1 while not running
    std::atomic<float> liveGlobal[3] {}; // the sidechain envelope, the random value, the step index (0..1, -1..1, 0..1)

private:
    // The tempo, 20..999 BPM: a NaN tempo is ignored, the last one holds (F-1096).
    double tempoOf (bool internal, const HostPosition& host, const EngineSettings& set) const
    {
        const double raw = internal ? set.tempo : host.bpm;
        return jlimit (20.0, 999.0, raw == raw ? raw : lastBpm);
    }

    // The host's position with a NaN read as where it should be by now, and within a billion beats (F-1096).
    HostPosition sanePosition (HostPosition h) const
    {
        if (h.ppq != h.ppq)
            h.ppq = nextPpq;
        h.ppq = std::min (std::max (-1.0e9, h.ppq), 1.0e9);
        return h;
    }

    // What the notes ask for, due at the next step of the quantize grid. In Host mode a note switches
    // the scene under the host's play head; in Gate mode it also starts the pattern from its first step
    // and stops it on release; in Latch mode it starts it, and the same note again stops it.
    void scheduleNotes (const NoteEvent* notes, int numNotes, const HostPosition& host, const EngineSettings& set)
    {
        const int mode = set.trigger;
        const double grid = set.quantizeBeats;
        const bool running = set.internalClock || ! host.valid || host.playing;
        for (int i = 0; i < numNotes; ++i)
        {
            const auto& e = notes[i];
            const double at = ppqAt (e.pos, host, set);
            const double due = grid > 0.0 && running ? std::ceil (at / grid - 1.0e-9) * grid : at;
            if (e.on)
            {
                if (mode == 2 && open && e.note == activeNote && ! pendingStart)
                {
                    pendingStop = true; // Latch: the same note again
                    pendingScene = -1;
                }
                else
                {
                    pendingScene = set.sceneLock ? -1 : e.note;
                    pendingStart = mode != 0;
                    pendingStop = false;
                    activeNote = e.note;
                }
                pendingPpq = due;
                pendingDue = true;
            }
            else if (mode == 1 && e.note == activeNote)
            {
                // Gate: the release stops at once (and drops a start still waiting)
                pendingStart = false;
                pendingStop = true;
                pendingPpq = at;
                pendingDue = true;
                activeNote = -1;
            }
        }
    }

    // The notes reached by now: the last one is the drawn envelopes' start.
    void takeNotes (int64_t now)
    {
        int taken = 0;
        while (taken < numNotesDue && notesDue[taken] <= now)
            noteTime = notesDue[taken++];
        if (taken > 0)
        {
            std::copy (notesDue + taken, notesDue + numNotesDue, notesDue);
            numNotesDue -= taken;
        }
    }
    static constexpr int kMaxNotes = 64;
    int64_t notesDue[kMaxNotes] {}, noteTime = -1;
    int numNotesDue = 0;

    struct BlockState
    {
        bool on = false, start = false;
        int first = 0, length = 1;
        float level = 1.0f;
        Shape shape = Shape::Hold;
        int ratchets = 1;
        bool locked = false;
        float lock[kLockValues] {};
    };

    // A knob's moves being written into its lane (REC): the run of steps it has held up so far.
    struct Recording
    {
        int first = -1, last = -1;
        float start = 0.0f, peak = 0.0f;
    };

    void processChunk (float* l, float* r, int n, double origin, int64_t offset, double beatsPerSample, bool running,
                       const EngineSettings& set, const Pattern& pattern, const float* scL, const float* scR)
    {
        // a NaN or an infinity in comes in as silence (the processor's own guard, if any, makes this a no-op)
        {
            float* ch[2] = { l, r };
            bidoo::dsp::zeroNonFinite (ch, 2, n);
        }
        std::copy (l, l + n, dryL);
        std::copy (r, r + n, dryR);
        if (set.dynamicFlow != flowWasDynamic)
        {
            // dynamic flow from the fixed order, as it is now
            std::copy (set.order, set.order + kNumSlots, flow);
            flowWasDynamic = set.dynamicFlow;
        }
        const float* sideL = scL != nullptr ? scL : dryL; // no sidechain: the input
        const float* sideR = scR != nullptr ? scR : dryR;
        // the sidechain is the caller's (const): a copy with the bad samples silent, only when it has any
        if (scL != nullptr && ! blockIsFinite (scL, n))
        {
            std::copy (scL, scL + n, sideSafeL);
            float* ch[1] = { sideSafeL };
            bidoo::dsp::zeroNonFinite (ch, 1, n);
            sideL = sideSafeL;
        }
        if (scR != nullptr && ! blockIsFinite (scR, n))
        {
            std::copy (scR, scR + n, sideSafeR);
            float* ch[1] = { sideSafeR };
            bidoo::dsp::zeroNonFinite (ch, 1, n);
            sideR = sideSafeR;
        }

        const int beats = set.beats, div = set.divisions;
        const int steps = jmin (Pattern::kMaxSteps, beats * div);
        const double samplesPerBeat = 1.0 / beatsPerSample;

        for (int i = 0; i < n;)
        {
            const Clock c { history.getWritten(), origin, offset + i, beatsPerSample, samplesPerBeat, beats, playStart };
            const double stepF = c.posAt (0) * div;
            const int step = jlimit (0, steps - 1, (int) std::floor (stepF + 1.0e-9));
            const double toNext = ((double) (step + 1) - stepF) / div * samplesPerBeat;
            const int toControl = kControl - (int) (c.counter % kControl);
            const int len = (int) std::min (std::max (1.0, std::ceil (toNext - 1.0e-6)), (double) jmin (toControl, n - i)); // clamped before the cast (F-1096)

            const bool stepChanged = ! running || step != lastStep;
            const bool control = c.counter % kControl == 0 || stepChanged;
            if (control)
                updateGlobals (set, c, step, steps, div);
            takeNotes (c.counter);
            if (stepChanged)
            {
                // REC: the knobs in control write the step they start
                if (set.record != nullptr && running)
                    for (int s = 0; s < kNumSlots; ++s)
                    {
                        if (set.slots[s].knobInControl && set.laneOn[s])
                            recordStep (*set.record, s, step, set.slots[s].knob);
                        else
                            recording[s] = {};
                    }
                // the blocks under the play head, read again when the step changes
                const auto loop = (int64_t) std::floor ((c.ppqAt (0) - c.patternStart) / beats + 1.0e-9);
                for (int lane = 0; lane < Pattern::kLanes; ++lane)
                    readBlock (pattern, lane, step, steps, running, loop, set.seed);
                // a Chance block plays one slot, picked by weight when it starts
                auto& ch = blocks[Pattern::kChanceLane];
                if (ch.on && (ch.start || chosen < 0))
                    chosen = pickSlot (set, ch.first);
                if (! ch.on)
                    chosen = -1;
            }
            for (int s = 0; s < kNumSlots; ++s)
            {
                const auto& ss = set.slots[s];
                const auto& own = blocks[s];
                // a slot's own block, or the Chance lane's when it picked this slot
                const auto& b = own.on || chosen != s ? own : blocks[Pattern::kChanceLane];

                bool on, start = false;
                float driveTarget;
                used[s] = &ss;
                if (ss.knobInControl)
                {
                    // the hand punches in over the pattern
                    on = set.laneOn[s] && ss.knob > Slot::kKnobThreshold;
                    driveTarget = ss.knob;
                }
                else
                {
                    on = set.laneOn[s] && b.on;
                    start = on && stepChanged && b.start;
                    const float t = (float) ((stepF - b.first) / b.length);
                    driveTarget = b.on ? shapeValue (b.shape, b.level, t) : 0.0f;
                    if (on && b.ratchets > 1 && control)
                    {
                        // ratchets: the slot starts again on every equal part of the block (seen at
                        // the control points, so on the same sample whatever the buffer size)
                        const int sub = jlimit (0, b.ratchets - 1, (int) (t * (float) b.ratchets));
                        if (sub > 0 && (sub != ratchetSub[s] || b.first != ratchetFirst[s]))
                            start = true;
                        ratchetSub[s] = sub;
                        ratchetFirst[s] = b.first;
                    }
                    if (on && b.locked)
                    {
                        // a parameter lock: the block's own values instead of the knobs
                        locked[s] = ss;
                        for (int k = 0; k < kLockValues; ++k)
                            locked[s].base[k] = b.lock[k];
                        used[s] = &locked[s];
                    }
                }
                if (slots[s].setLane (on, start || ! laneWasOn[s], driveTarget, *used[s], c, set.seed) && set.dynamicFlow)
                {
                    // dynamic flow: this slot goes first
                    int at = 0;
                    while (at < kNumSlots - 1 && flow[at] != s)
                        ++at;
                    for (; at > 0; --at)
                        flow[at] = flow[at - 1];
                    flow[0] = s;
                }
                laneWasOn[s] = on;
            }
            lastStep = running ? step : -1;

            history.write (l + i, r + i, len);
            // the side chain follower, after the control point: the same at every buffer size. With no side chain it
            // hears the input the first slots hear: it runs with theirs
            bool sideDone = false;
            for (int position = 0; position < kNumSlots;)
            {
                const int s = set.dynamicFlow ? flow[position] : set.order[position];
                if (slots[s].isIdle())
                {
                    // the run of idle slots from here: the signal goes through them unchanged
                    int group[kNumSlots], count = 0;
                    float* envs[kBank];
                    float att[kBank], rel[kBank];
                    int at = position;
                    for (; at < kNumSlots && count < kNumSlots; ++at)
                    {
                        const int t = set.dynamicFlow ? flow[at] : set.order[at];
                        if (! slots[t].isIdle())
                            break;
                        group[count] = t;
                        envs[count] = &slots[t].envelope();
                        if (control)
                            slots[t].watchLevel (used[t]->drawn, c.counter); // before the followers run, as a playing slot
                        slots[t].followCoefs (*used[t], att[count], rel[count]);
                        ++count;
                    }
                    const bool withSide = position == 0 && scL == nullptr && scR == nullptr && count < kBank;
                    if (withSide)
                    {
                        envs[count] = &scEnv;
                        sideCoefs (set.global, att[count], rel[count]);
                    }
                    followBank (envs, att, rel, count + (withSide ? 1 : 0), l + i, r + i, len);
                    sideDone = sideDone || withSide;
                    if (position == 0 && ! withSide)
                    {
                        followSidechain (set.global, sideL + i, sideR + i, len);
                        sideDone = true;
                    }
                    for (int g = 0; g < count; ++g)
                        slots[group[g]].idleRest (*used[group[g]], l + i, r + i, len);
                    position = at;
                    continue;
                }
                if (! sideDone)
                {
                    followSidechain (set.global, sideL + i, sideR + i, len);
                    sideDone = true;
                }
                const History& source = set.liveHistory != nullptr && set.liveSource[s] ? *set.liveHistory : history;
                slots[s].process (*used[s], set.law, set.seed, source, c, l + i, r + i, len, control, sideL + i, sideR + i);
                ++position;
            }

            i += len;
        }

        // ---- master: mix with the input, pan, volume, safety limiter ----
        float dg, wg;
        lawGains (set.law, set.masterMix, dg, wg);
        mDry.set (dg);
        mWet.set (wg * set.masterGain);
        mPanL.set (jmin (1.0f, 1.0f - set.masterPan));
        mPanR.set (jmin (1.0f, 1.0f + set.masterPan));
        // The input mixed in comes as late as the chain's output (F-1010): the sum of the sounding
        // slots' latencies (a Spectral slot's 1024 samples), so a master mix under 100 % does not comb.
        // A change of it crossfades between the two taps (raised cosine), as a slot's own dry does.
        int chain = 0;
        for (const auto& s : slots)
            chain += s.soundingLatency();
        chain = jmin (chain, masterDry.maxDelay());
        if (chain != masterLatency)
        {
            masterFrom = masterLatency;
            masterFadeLeft = kMasterFade;
            masterLatency = chain;
        }
        constexpr float ceiling = 0.977f; // -0.2 dBFS
        const bool late = masterLatency > 0 || masterFadeLeft > 0; // else the dry as it is, kept in one copy
        if (! late)
            masterDry.pushBlock (dryL, dryR, n);
        for (int i = 0; i < n; ++i)
        {
            const float w = mWet.next(), d = mDry.next();
            float xl = dryL[i], xr = dryR[i];
            if (late)
                masterDry.push (xl, xr);
            if (masterLatency > 0)
                masterDry.read (masterLatency, xl, xr);
            if (masterFadeLeft > 0)
            {
                float ol, orr;
                masterDry.read (masterFrom, ol, orr);
                const float t = 0.5f - 0.5f * std::cos (Pi<float>::pi * (float) masterFadeLeft-- / (float) kMasterFade);
                xl += (ol - xl) * t;
                xr += (orr - xr) * t;
            }
            const float ol = (xl * d + l[i] * w) * mPanL.next();
            const float orr = (xr * d + r[i] * w) * mPanR.next();
            const float peak = jmax (std::abs (ol), std::abs (orr)) * limiterGain;
            if (peak > ceiling)
                limiterGain *= ceiling / peak;
            else
                limiterGain += limiterRelease * (1.0f - limiterGain);
            l[i] = ol * limiterGain;
            r[i] = orr * limiterGain;
        }
        // the slots' outputs are finite; only an overflow in the mix can get here (a huge finite input)
        if (! blockIsFinite (l, r, n))
        {
            float* ch[2] = { l, r };
            bidoo::dsp::zeroNonFinite (ch, 2, n);
            if (! std::isfinite (limiterGain))
                limiterGain = 1.0f;
        }

        if (display)
        {
            const Clock end { 0, origin, offset, beatsPerSample, samplesPerBeat, beats, playStart };
            shownStep = running ? (float) (end.posAt (n) * div) : -1.0f;
        }
    }

    // The displays, once per process () while one is read (relaxed: each value stands alone)
    void publishDisplay() noexcept
    {
        constexpr auto rlx = std::memory_order_relaxed;
        playStep.store (shownStep, rlx);
        for (int s = 0; s < kNumSlots; ++s)
        {
            sounding[s].store (slots[s].isSounding(), rlx);
            liveDrive[s].store (slots[s].getDrive(), rlx);
            for (int t = 0; t < kNumTargets; ++t)
                liveTarget[s][t].store (slots[s].getTarget (t), rlx);
            for (int m = 0; m < kNumMods; ++m)
            {
                liveMod[s][m].store (slots[s].getMod (m), rlx);
                liveModScale[s][m].store (slots[s].getModScale (m), rlx);
            }
            for (int m = 0; m < 2; ++m)
                liveLfoPhase[s][m].store (slots[s].getLfoPhase (m), rlx);
            liveDrawnPos[s].store (slots[s].getDrawnPos(), rlx);
        }
        for (int k = 0; k < 3; ++k)
            liveGlobal[k].store (globalMods[k], rlx);
    }

    // The global sources at a control point: the sidechain envelope, the seeded random (a new value
    // on its grid, gliding), the step index.
    void updateGlobals (const EngineSettings& set, const Clock& c, int step, int steps, int div)
    {
        const auto& g = set.global;
        const float elapsed = (float) jmax ((int64_t) 1, c.counter - lastGlobalControl);
        lastGlobalControl = c.counter;

        const float sc = scEnv > 1.0e-5f ? jlimit (0.0f, 1.0f, (gainToDecibels (scEnv) + 48.0f) / 48.0f) : 0.0f;

        const auto index = (int64_t) std::floor (c.posAt (0) / jmax (1.0e-3, g.randomBeats) + 1.0e-9);
        float u, v;
        draw2 (set.seed, 900, index, u, v);
        const float target = 2.0f * u - 1.0f;
        const float glide = (float) (g.randomSmooth * g.randomBeats * c.samplesPerBeat * 0.5);
        randomValue = ! (glide >= 1.0f) ? target : randomValue + (1.0f - std::exp (-elapsed / glide)) * (target - randomValue);

        float stepIndex;
        switch (g.stepMode)
        {
            case 1:  { const int n = jmin (steps, div * 4); stepIndex = n > 1 ? (float) (step % n) / (float) (n - 1) : 0.0f; break; } // the bar
            case 2:  stepIndex = div > 1 ? (float) (step % div) / (float) (div - 1) : 0.0f; break;                                         // the beat
            default: stepIndex = steps > 1 ? (float) step / (float) (steps - 1) : 0.0f; break;                                             // the pattern
        }

        globalMods[0] = sc; // natural ranges; the depths scale them after each assignment's UNI / BI
        globalMods[1] = randomValue;
        globalMods[2] = stepIndex;
        globalScales[0] = g.scDepth;
        globalScales[1] = g.randomDepth;
        globalScales[2] = g.stepDepth;
    }

    void sideCoefs (const GlobalSettings& g, float& att, float& rel)
    {
        if (g.scAttackMs != sideAttMs)
        {
            sideAttMs = g.scAttackMs;
            sideAtt = 1.0f - std::exp (-1.0f / (float) (jmax (0.1f, g.scAttackMs) * 0.001 * sr));
        }
        if (g.scReleaseMs != sideRelMs)
        {
            sideRelMs = g.scReleaseMs;
            sideRel = 1.0f - std::exp (-1.0f / (float) (jmax (1.0f, g.scReleaseMs) * 0.001 * sr));
        }
        att = sideAtt;
        rel = sideRel;
    }
    float sideAttMs = std::numeric_limits<float>::quiet_NaN(), sideRelMs = std::numeric_limits<float>::quiet_NaN(), sideAtt = 0.0f, sideRel = 0.0f;

    void followSidechain (const GlobalSettings& g, const float* sl, const float* sr2, int n)
    {
        float att, rel;
        sideCoefs (g, att, rel);
        for (int i = 0; i < n; ++i)
        {
            const float x = jmax (std::abs (sl[i]), std::abs (sr2[i]));
            scEnv += (x > scEnv ? att : rel) * (x - scEnv);
        }
        if (scEnv < 1.0e-9f)
            scEnv = 0.0f;
    }

    void readBlock (const Pattern& pattern, int lane, int step, int steps, bool running, int64_t loop, int seed)
    {
        auto& b = blocks[lane];
        b.on = running && pattern.isOn (lane, step);
        b.start = b.on && (pattern.isStart (lane, step) || step == 0);
        if (! b.on)
            return;
        int first = step, last = step;
        pattern.blockAt (lane, step, first, last);
        if (step == 0)
            first = 0; // a block never runs on from the end of the pattern
        b.first = first;
        b.length = jmax (1, jmin (last, steps - 1) - first + 1);
        b.level = pattern.levelAt (lane, first);
        b.shape = pattern.shapeAt (lane, first);
        b.ratchets = pattern.ratchetsAt (lane, first);
        b.locked = pattern.isLocked (lane, first);
        for (int k = 0; k < kLockValues; ++k)
            b.lock[k] = pattern.lockValue (lane, first, k);

        // its probability: a seeded draw for this block on this loop (the same on every playback)
        if (const float prob = pattern.probabilityAt (lane, first); prob < 1.0f)
        {
            float u, v;
            draw2 (seed, 300 + lane, loop * Pattern::kMaxSteps + first, u, v);
            if (u >= prob)
                b.on = b.start = false;
        }
    }

    // REC: the knob of slot `s` at the start of `step`, written into its lane. Above the engage
    // threshold the steps it holds make one block (its level the highest the knob reached, ramping
    // when the knob clearly rose or fell); below, the step is erased.
    void recordStep (Pattern& into, int s, int step, float knob)
    {
        auto& r = recording[s];
        if (knob <= Slot::kKnobThreshold)
        {
            into.erase (s, step, step);
            r = {};
            return;
        }
        if (r.first < 0 || r.last != step - 1)
            r = { step, step, knob, knob };
        r.last = step;
        r.peak = jmax (r.peak, knob);
        BlockInfo info;
        info.level = (uint8_t) roundToInt (r.peak * 100.0f);
        info.shape = (uint8_t) (knob > r.start + 0.2f && r.start < 0.35f * knob ? Shape::RampUp
                                : r.start > knob + 0.2f && knob < 0.35f * r.start ? Shape::RampDown
                                                                                   : Shape::Hold);
        into.setBlock (s, r.first, step, info);
    }

    // The slot a Chance block starting at `first` plays: by weight, the same on every loop.
    int pickSlot (const EngineSettings& set, int first) const
    {
        float total = 0.0f;
        for (int s = 0; s < kNumSlots; ++s)
            if (set.laneOn[s])
                total += set.weight[s];
        if (total <= 0.0f)
            return -1;
        float u, v;
        draw2 (set.seed, 99, first, u, v);
        float x = u * total;
        for (int s = 0; s < kNumSlots; ++s)
            if (set.laneOn[s] && set.weight[s] > 0.0f)
            {
                if (x < set.weight[s])
                    return s;
                x -= set.weight[s];
            }
        return -1;
    }

    double sr = 44100.0;
    History history;
    Slot slots[kNumSlots];
    double lastBpm = 120.0, nextPpq = 0.0; // the last finite tempo, the host's expected position (F-1096)
    bidoo::dsp::InternalClock intClock; // the internal clock: beats at its last tempo change and samples since
    int lastStep = -1;
    bool laneWasOn[kNumSlots] {};
    BlockState blocks[Pattern::kLanes];
    Recording recording[kNumSlots];
    int ratchetSub[kNumSlots] {}, ratchetFirst[kNumSlots] {};
    SlotSettings locked[kNumSlots];               // a slot's settings with its block's parameter lock
    const SlotSettings* used[kNumSlots] {};       // what each slot plays this piece
    int chosen = -1; // the slot the Chance block under the play head plays
    int flow[kNumSlots] { 0, 1, 2, 3, 4, 5, 6, 7 }; // dynamic flow: the slots, the last started first
    bool flowWasDynamic = false;
    float globalMods[3] {}, globalScales[3] {}, scEnv = 0.0f, randomValue = 0.0f;
    int64_t lastGlobalControl = 0;
    float dryL[kChunk] {}, dryR[kChunk] {};
    float sideSafeL[kChunk] {}, sideSafeR[kChunk] {}; // a sidechain block that had NaN or inf in it, cleaned
    float limiterGain = 1.0f, limiterRelease = 0.001f;
    Smooth mDry, mWet, mPanL, mPanR;
    static constexpr int kMasterFade = 64;
    DryDelay masterDry;                                   // the master's dry, as late as the chain (F-1010)
    int masterLatency = 0, masterFrom = 0, masterFadeLeft = 0;

    // scene notes: a switch, a start or a stop waiting for its quantized time; Gate and Latch's state
    int pendingScene = -1;
    bool pendingStart = false, pendingStop = false, pendingDue = false;
    double pendingPpq = 0.0;
    int activeNote = -1;
    bool open = false;
    double patternStart = 0.0, playStart = 0.0; // where a gated pattern started; where this block's starts
    std::vector<float> monoRight;               // the second side of a mono input
};
} // namespace bidoo::dsp::glitch
