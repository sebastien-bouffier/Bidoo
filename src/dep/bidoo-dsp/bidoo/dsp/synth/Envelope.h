#pragma once

// Envelopes.
//  - AhdsrEnvelope: potion's AHDSR, the general one. Every segment follows
//    f(t) = (1 - e^(-k t)) / (1 - e^(-k)) with k from a curve control, computed incrementally (one
//    multiply per sample); a stolen voice can restart its attack from the current level.
//  - RcEnvelope: Patriarch's analog RC ADSR (the "analog" mode): attack charges towards a target
//    above full scale, decay and release fall exponentially, a new gate never clicks.
//  - Breakpoints: Chourmo's drawable curve (up to 16 points with a bend per segment) for shapes
//    drawn by the user; evaluate it with valueAt(), play it from any envelope or LFO stage.
//  - DahdsrEnvelope: delay, attack, decay, sustain, hold after key up, release, each ramp with its
//    own curve, driven by a time step dt (DahdsrEnvelope is Mistral's, DahdsrRetourEnvelope Retour's;
//    the policy keeps each one's curve scale, minimum time and stage chaining).
//  - ExpEnvelope: FadaBox's per-sample envelope with one-pole segments (ADSR with delay, or AHD).

#include "../core/Inline.h"
#include <algorithm>
#include <cmath>
#include <bidoo/dsp/core/SampleRate.h>
#include <bidoo/dsp/core/IsFinite.h>

namespace bidoo::dsp
{
namespace detail
{
    // A finite sample count to int, saturated: (int) of a value out of range is undefined.
    inline int envelopeSamples (double s) noexcept
    {
        return s >= 2.0e9 ? 2000000000 : (s <= -2.0e9 ? -2000000000 : (int) s);
    }
    inline float finiteOr (float x, float fallback) noexcept { return isFiniteFast (x) ? x : fallback; }
} // namespace detail

struct AhdsrParams
{
    float attack = 0.001f, hold = 0.0f, decay = 1.0f, sustain = 1.0f, release = 0.015f; // seconds, sustain 0..1
    float aCurve = 0.0f, dCurve = 0.5f, rCurve = 0.5f; // -1..1: > 0 moves fast first, < 0 slow first
};

// AHDSR. Each segment follows f(t) = (1 - e^(-k t)) / (1 - e^(-k)) with k from the curve, which is
// computed incrementally (one multiply per sample).
class AhdsrEnvelope
{
public:
    enum Stage { Idle, Attack, Hold, Decay, Sustain, Release };

    void setSampleRate (double sr) { fs = safeSampleRate (sr); }

    // `fromCurrent`: start the attack from the current level instead of 0 (stolen voices).
    void noteOn (const AhdsrParams& p, bool fromCurrent)
    {
        if (! fromCurrent)
            value = 0.0f;
        start (Attack, p);
    }

    void noteOff (const AhdsrParams& p)
    {
        if (stage != Idle && stage != Release)
            start (Release, p);
    }

    void kill()
    {
        stage = Idle;
        value = 0.0f;
    }

    bool isActive() const { return stage != Idle; }
    bool isReleasing() const { return stage == Release; }
    float getValue() const { return value; }
    Stage getStage() const { return stage; }

    BIDOO_DSP_INLINE float process (const AhdsrParams& p) // inlined: clang-cl made it a call per sample (1.2x MSVC)
    {
        switch (stage)
        {
            case Idle:
                return 0.0f;
            case Attack:
            case Decay:
            case Release:
            {
                float f;
                if (linear)
                {
                    t += step;
                    f = t;
                }
                else
                {
                    q *= r;
                    f = (1.0f - q) * norm;
                }
                const float end = stage == Decay ? p.sustain : endValue;
                value = startValue + (end - startValue) * std::min (f, 1.0f);
                if (--remaining <= 0)
                {
                    value = end;
                    if (stage == Attack)
                        start (p.hold > 0.0f ? Hold : Decay, p);
                    else if (stage == Decay)
                        stage = Sustain;
                    else
                        stage = Idle;
                }
                return value;
            }
            case Hold:
                value = 1.0f;
                if (--remaining <= 0)
                    start (Decay, p);
                return value;
            case Sustain:
                value = p.sustain;
                return value;
        }
        return value;
    }

private:
    BIDOO_DSP_NOINLINE void start (Stage s, const AhdsrParams& p) // once per stage: out of the loop
    {
        stage = s;
        float seconds = 0.0f, curve = 0.0f;
        switch (s)
        {
            // A NaN or infinite time or curve counts as 0, a NaN level as silence: they would stay otherwise.
            case Attack: seconds = p.attack; curve = p.aCurve; startValue = detail::finiteOr (value, 0.0f); endValue = 1.0f; break;
            case Hold: remaining = std::max (1, detail::envelopeSamples (detail::finiteOr (p.hold, 0.0f) * fs)); value = 1.0f; return;
            case Decay: seconds = p.decay; curve = p.dCurve; startValue = 1.0f; endValue = p.sustain; break;
            case Release: seconds = p.release; curve = p.rCurve; startValue = detail::finiteOr (value, 0.0f); endValue = 0.0f; break;
            default: return;
        }
        remaining = std::max (1, detail::envelopeSamples (detail::finiteOr (seconds, 0.0f) * fs));
        const float k = detail::finiteOr (curve, 0.0f) * 8.0f;
        linear = std::abs (k) < 0.01f;
        if (linear)
        {
            t = 0.0f;
            step = 1.0f / (float) remaining;
        }
        else
        {
            q = 1.0f;
            r = std::exp (-k / (float) remaining);
            norm = 1.0f / (1.0f - std::exp (-k));
        }
    }

    double fs = 48000.0;
    Stage stage = Idle;
    float value = 0.0f, startValue = 0.0f, endValue = 0.0f;
    float t = 0.0f, step = 0.0f, q = 1.0f, r = 1.0f, norm = 1.0f;
    bool linear = true;
    int remaining = 0;
};


/**
    Analog-style ADSR (the "analog" mode next to AhdsrEnvelope, from Patriarch).

    Each segment is an RC curve: attack charges towards a target above full
    scale and stops at 1.0 (the classic convex analog attack), decay and
    release fall exponentially. Segment times are the time to complete the
    stage (to within about 1%).

    A new gate restarts the attack from the current level, so retriggering
    never clicks.
*/
class RcEnvelope
{
public:
    enum class Stage { Idle, Attack, Decay, Sustain, Release };

    void prepare (double newSampleRate) noexcept
    {
        newSampleRate = safeSampleRate (newSampleRate); // a NaN, an infinite, a zero or a negative rate reads as 48 kHz (F-1096)
        sampleRate = newSampleRate;
        reset();
        updateCoefficients();
    }

    void reset() noexcept { level = 0.0; stage = Stage::Idle; }

    void setParameters (double attackSeconds, double decaySeconds, double sustainLevel, double releaseSeconds) noexcept
    {
        // A NaN or infinite value is ignored (it would stay in the level): the last one holds.
        if (isFiniteFast (attackSeconds)) attack = attackSeconds;
        if (isFiniteFast (decaySeconds)) decay = decaySeconds;
        if (isFiniteFast (sustainLevel)) sustain = std::clamp (sustainLevel, 0.0, 1.0);
        if (isFiniteFast (releaseSeconds)) release = releaseSeconds;
        updateCoefficients();
    }

    void gateOn() noexcept  { stage = Stage::Attack; }
    void gateOff() noexcept { if (stage != Stage::Idle) stage = Stage::Release; }

    Stage getStage() const noexcept { return stage; }
    bool isActive() const noexcept { return stage != Stage::Idle; }
    double getLevel() const noexcept { return level; }

    double process() noexcept
    {
        switch (stage)
        {
            case Stage::Idle:
                break;

            case Stage::Attack:
                level += (kAttackTarget - level) * attackCoeff;
                if (level >= 1.0) { level = 1.0; stage = Stage::Decay; }
                break;

            case Stage::Decay:
                level += (sustain - level) * decayCoeff;
                if (std::abs (level - sustain) < 1.0e-4) { level = sustain; stage = Stage::Sustain; }
                break;

            case Stage::Sustain:
                level += (sustain - level) * decayCoeff; // follows sustain changes smoothly
                break;

            case Stage::Release:
                level += (0.0 - level) * releaseCoeff;
                if (level < 1.0e-5) { level = 0.0; stage = Stage::Idle; }
                break;
        }
        return level;
    }

private:
    static constexpr double kAttackTarget = 1.3;

    void updateCoefficients() noexcept
    {
        // Attack: from 0, reach 1.0 of a 1.3 target in `attack` seconds.
        const double attackTau = attack / std::log (kAttackTarget / (kAttackTarget - 1.0));
        attackCoeff = coefficient (attackTau);
        // Decay and release: about 4.6 time constants to get within 1%.
        decayCoeff = coefficient (decay / 4.6);
        releaseCoeff = coefficient (release / 4.6);
    }

    double coefficient (double tauSeconds) const noexcept
    {
        return tauSeconds <= 0.0 ? 1.0 : 1.0 - std::exp (-1.0 / (tauSeconds * sampleRate));
    }

    double sampleRate = 48000.0;
    double attack = 0.005, decay = 0.3, sustain = 0.7, release = 0.3;
    double attackCoeff = 1.0, decayCoeff = 1.0, releaseCoeff = 1.0;
    double level = 0.0;
    Stage stage = Stage::Idle;
};


struct Breakpoints
{
    static constexpr int kMax = 16;
    // Curvature -1..1 maps to this exponential bend: ±1 puts a segment's
    // middle at about 2% or 98% of the way.
    static constexpr float kBend = 8.0f;

    int count{2};
    float x[kMax]{};
    float y[kMax]{};
    float c[kMax]{};

    // Count in 2..kMax, values in range, x rising from 0 to 1.
    void sanitize()
    {
        count = std::clamp(count, 2, kMax);
        for (int i = 0; i < kMax; ++i)
        {
            x[i] = clamp01(x[i]);
            y[i] = clamp01(y[i]);
            c[i] = c[i] == c[i] ? std::clamp(c[i], -1.0f, 1.0f) : 0.0f;
        }
        x[0] = 0.0f;
        x[count - 1] = 1.0f;
        for (int i = 1; i < count; ++i)
            x[i] = std::max(x[i], x[i - 1]);
    }

    // The bend of one segment: 0..1 to 0..1, linear at curvature 0;
    // positive curvature starts slow, negative starts fast.
    static float curve(float u, float curvature)
    {
        const float k = curvature * kBend;
        if (std::fabs(k) < 1e-3f)
            return u;
        return std::expm1(k * u) / std::expm1(k);
    }

    // The curvature whose segment passes through `fraction` (0..1 of the
    // way from start to end) at its middle.
    static float curvatureThrough(float fraction)
    {
        const float m = std::clamp(fraction, 0.001f, 0.999f);
        return std::clamp(2.0f * std::log(1.0f / m - 1.0f) / kBend, -1.0f, 1.0f);
    }

    // The segment holding t (0..count-2).
    int segmentAt(float t) const
    {
        int i = 0;
        while (i < count - 2 && t >= x[i + 1])
            ++i;
        return i;
    }

    float segmentValue(int i, float u) const { return y[i] + (y[i + 1] - y[i]) * curve(clamp01(u), c[i]); }

    // The curve at t (0..1).
    float valueAt(float t) const
    {
        t = clamp01(t);
        const int i = segmentAt(t);
        const float w = x[i + 1] - x[i];
        if (w <= 1e-7f)
            return y[i + 1];
        return segmentValue(i, (t - x[i]) / w);
    }

    // Adds a point at (px, py) between its neighbours; returns its index,
    // or -1 when full.
    int insert(float px, float py)
    {
        if (count >= kMax)
            return -1;
        px = clamp01(px);
        int at = 1;
        while (at < count - 1 && x[at] <= px)
            ++at;
        for (int i = count; i > at; --i)
        {
            x[i] = x[i - 1];
            y[i] = y[i - 1];
            c[i] = c[i - 1];
        }
        x[at] = px;
        y[at] = clamp01(py);
        c[at] = c[at - 1]; // both halves keep the bend of the split segment
        ++count;
        return at;
    }

    // Removes an inner point (the end points stay).
    bool remove(int index)
    {
        if (index <= 0 || index >= count - 1)
            return false;
        for (int i = index; i < count - 1; ++i)
        {
            x[i] = x[i + 1];
            y[i] = y[i + 1];
            c[i] = c[i + 1];
        }
        --count;
        x[count] = 1.0f;
        y[count] = 0.0f;
        c[count] = 0.0f;
        return true;
    }

  private:
    static float clamp01(float v) { return v == v ? std::clamp(v, 0.0f, 1.0f) : 0.0f; }
};

// ---------------------------------------------------------------------------------------------
//  DahdsrEnvelope: delay, attack, decay, sustain, hold (after key up), release, driven by a time step.
// ---------------------------------------------------------------------------------------------

// A ramp's bend: slope -1..1, 0 linear, > 0 fast first (an RC charge), < 0 the other way round.
inline float dahdsrCurve (float x, float slope, float scale = 5.0f, float eps = 0.01f, bool epsOnK = false)
{
    x = std::clamp (x, 0.0f, 1.0f);
    const float k = scale * slope;
    if ((epsOnK ? std::abs (k) : std::abs (slope)) < eps)
        return x;
    return (1.0f - std::exp (-k * x)) / (1.0f - std::exp (-k));
}

struct DahdsrParams
{
    // Times in the unit of the dt given to advance() (seconds for Mistral, milliseconds for Retour).
    float delay = 0.0f, attack = 0.01f, decay = 0.3f, sustain = 1.0f, hold = 0.0f, release = 0.3f;
    float slope = 0.0f, slopeDecay = 0.0f, slopeRelease = 0.0f; // the curve of attack, decay and release
};

// What differs between the plugins' versions (compile-time, so each costs nothing); the stages and the
// maths are the same.
struct DahdsrMistralPolicy
{
    static constexpr float curveScale = 5.0f;           // k = scale * slope
    static constexpr float curveEps = 0.01f;            // |slope| below this is a straight line
    static constexpr bool epsOnK = false;               // the test is on k = scale * slope instead
    static constexpr float minTime = 1.0e-4f;           // > 0: ramps last at least this long; 0: a time of 0 or less is instant
    static constexpr float sustainRate = 1.0f / 0.015f; // > 0: the sustain level follows changes at this rate per unit of dt; 0: exact
    static constexpr bool chain = true;                 // a finished delay or hold goes on into the next stage within the same advance()
};
// Retour: milliseconds, k = 6 slope, exact sustain, one stage change per advance().
struct DahdsrRetourPolicy
{
    static constexpr float curveScale = 6.0f, curveEps = 1.0e-3f, minTime = 0.0f, sustainRate = 0.0f;
    static constexpr bool chain = false;
    static constexpr bool epsOnK = true;
};

template <class Policy>
class BasicDahdsrEnvelope
{
public:
    enum Stage { Idle, Delay, Attack, Decay, Sustain, Hold, Release };

    void reset()
    {
        stage = Idle;
        value = 0.0f;
        x = 0.0f;
        start = 0.0f;
    }

    // Starts from the current value so a retrigger or a stolen voice doesn't click.
    void noteOn()
    {
        start = value;
        x = 0.0f;
        stage = Delay;
    }

    // Key up: the value is held for the hold time, then released.
    void noteOff()
    {
        if (stage == Idle || stage == Release || stage == Hold)
            return;
        start = value;
        x = 0.0f;
        stage = Hold;
    }

    void kill() { stage = Idle; value = 0.0f; }

    bool isActive() const { return stage != Idle; }
    bool isReleasing() const { return stage == Hold || stage == Release; }
    float get() const { return value; }
    Stage getStage() const { return stage; }
    float stageProgress() const { return std::min (1.0f, x); }

    // Advances by `dt` and returns the new value. A NaN or infinite dt, time, level or curve leaves the
    // envelope where it was (it would stay in the stage's progress or the level otherwise; an infinite
    // dt, a rate of 0 as n / 0, would end an attack, decay or release at once: a jump, F-1747).
    float advance (float dt, const DahdsrParams& p)
    {
        if (! isFiniteFast (dt))
            return value;
        const Stage stage0 = stage;
        const float value0 = value, start0 = start, x0 = x;
        const float v = step (dt, p);
        if (isFiniteFast (v + x))
            return v;
        stage = stage0;
        value = detail::finiteOr (value0, 0.0f);
        start = detail::finiteOr (start0, 0.0f);
        x = detail::finiteOr (x0, 0.0f);
        return value;
    }

    Stage stage = Idle;

private:
    float step (float dt, const DahdsrParams& p)
    {
        for (int guard = 0; guard < 6; ++guard)
        {
            switch (stage)
            {
                case Idle: value = 0.0f; return value;
                case Delay:
                    if (p.delay <= 0.0f || (x += dt / p.delay) >= 1.0f)
                    {
                        enter (Attack);
                        if (Policy::chain)
                            continue;
                    }
                    return value;
                case Attack:
                    x += inc (dt, p.attack);
                    if (x >= 1.0f)
                    {
                        value = 1.0f;
                        stage = Decay;
                        x = 0.0f;
                        return value;
                    }
                    value = start + (1.0f - start) * curve (x, p.slope);
                    return value;
                case Decay:
                    x += inc (dt, p.decay);
                    if (x >= 1.0f)
                    {
                        stage = Sustain;
                        value = p.sustain;
                        return value;
                    }
                    value = 1.0f - (1.0f - p.sustain) * curve (x, p.slopeDecay);
                    return value;
                case Sustain:
                    if (Policy::sustainRate > 0.0f)
                        value += (1.0f - std::exp (-dt * Policy::sustainRate)) * (p.sustain - value);
                    else
                        value = p.sustain;
                    return value;
                case Hold:
                    if (p.hold <= 0.0f || (x += dt / p.hold) >= 1.0f)
                    {
                        enter (Release);
                        if (Policy::chain)
                            continue;
                    }
                    return value;
                case Release:
                default:
                    x += inc (dt, p.release);
                    if (x >= 1.0f)
                    {
                        stage = Idle;
                        value = 0.0f;
                        return value;
                    }
                    value = start * (1.0f - curve (x, p.slopeRelease));
                    return value;
            }
        }
        return value;
    }

    void enter (Stage s)
    {
        stage = s;
        start = value;
        x = 0.0f;
    }
    static float inc (float dt, float time)
    {
        return Policy::minTime > 0.0f ? dt / std::max (time, Policy::minTime) : (time <= 0.0f ? 1.0f : dt / time);
    }
    static float curve (float u, float slope) { return dahdsrCurve (u, slope, Policy::curveScale, Policy::curveEps, Policy::epsOnK); }

    float value = 0.0f, start = 0.0f, x = 0.0f;
};

using DahdsrEnvelope = BasicDahdsrEnvelope<DahdsrMistralPolicy>;       // Mistral: seconds
using DahdsrRetourEnvelope = BasicDahdsrEnvelope<DahdsrRetourPolicy>;  // Retour: milliseconds


// ---------------------------------------------------------------------------------------------
//  ExpEnvelope: FadaBox's per-sample envelope. Delay (holding the level the note starts from), attack
//  (linear), hold, then decay and release as one-pole exponentials (-60 dB over the given time). In AHD
//  mode the decay runs to zero and note-off is ignored unless hold is "until note off" (a negative hold
//  time).
// ---------------------------------------------------------------------------------------------
class ExpEnvelope
{
public:
    enum Stage { Idle, Delay, Attack, Hold, Decay, Sustain, Release };

    void setSampleRate (float sr) { sampleRate = (float) safeSampleRate (sr); }

    void setAdsr (float delaySec, float atkSec, float decSec, float sus, float relSec)
    {
        // A NaN or infinite value is ignored (an endless stage, or (int) NaN): the last one holds.
        ahd = false;
        if (isFiniteFast (delaySec)) delaySamples = detail::envelopeSamples (delaySec * sampleRate);
        if (isFiniteFast (atkSec)) setAttack (atkSec);
        if (isFiniteFast (decSec)) decayCoef = coefFor (decSec);
        if (isFiniteFast (sus)) sustain = std::min (1.0f, std::max (0.0f, sus));
        if (isFiniteFast (relSec)) releaseCoef = coefFor (relSec);
    }

    // holdSec < 0 means hold until note off
    void setAhd (float atkSec, float holdSec, float decSec)
    {
        ahd = true;
        delaySamples = 0;
        if (isFiniteFast (atkSec)) setAttack (atkSec); // a NaN or infinite value is ignored, as in setAdsr
        if (isFiniteFast (holdSec))
        {
            holdUntilNoteOff = holdSec < 0;
            holdSamples = holdSec < 0 ? 0 : detail::envelopeSamples (holdSec * sampleRate);
        }
        if (isFiniteFast (decSec)) decayCoef = coefFor (decSec);
        releaseCoef = decayCoef;
        sustain = 0;
    }

    // startLevel: carry on from a previous note's level instead of restarting from zero (held through
    // the delay, then the attack climbs on from it)
    void noteOn (float startLevel = 0.0f)
    {
        gate = true;
        level = std::min (1.0f, std::max (0.0f, startLevel));
        counter = 0;
        stage = delaySamples > 0 ? Delay : Attack;
    }

    void noteOff()
    {
        gate = false;
        if (stage == Idle)
            return;
        if (ahd)
        {
            if (stage == Hold && holdUntilNoteOff)
                stage = Decay;
            return;
        }
        // a key up in the delay: no note, unless it started from a level, which then releases
        stage = stage == Delay && level <= 0.0f ? Idle : Release;
    }

    void fastRelease (float sec)
    {
        releaseCoef = isFiniteFast (sec) ? coefFor (sec) : 0.0f; // a NaN or infinite time: at once
        decayCoef = releaseCoef;
        ahd = false;
        gate = false;
        stage = stage == Idle ? Idle : Release;
    }

    bool isActive() const { return stage != Idle; }
    Stage getStage() const { return stage; }
    float getLevel() const { return level; }

    BIDOO_DSP_INLINE float next()
    {
        switch (stage)
        {
            case Idle: return 0.0f;
            case Delay:
                if (++counter >= delaySamples)
                {
                    stage = Attack;
                    counter = 0;
                }
                return level; // the level the note started from (0, or a previous note's): no jump
            case Attack:
                level += attackInc;
                if (level >= 1.0f)
                {
                    level = 1.0f;
                    counter = 0;
                    if (ahd)
                        stage = (holdUntilNoteOff && ! gate) ? Decay : Hold;
                    else
                        stage = gate ? Decay : Release;
                }
                return level;
            case Hold:
                if (! holdUntilNoteOff && ++counter >= holdSamples)
                    stage = Decay;
                return level;
            case Decay:
            {
                const float target = ahd ? 0.0f : sustain;
                const float prevLevel = level;
                level = target + (level - target) * decayCoef;
                if (std::abs (level - target) < 1.0e-6f || level == prevLevel) // -120 dB (it cut at -80 dB)
                {
                    level = target;
                    if (ahd || target <= 0.0f)
                        stage = Idle;
                    else
                        stage = gate ? Sustain : Release;
                }
                return level;
            }
            case Sustain:
                level = sustain;
                if (! gate)
                    stage = Release;
                return level;
            case Release:
                level *= releaseCoef;
                if (level < 1.0e-6f) // -120 dB (it cut at -80 dB)
                {
                    level = 0;
                    stage = Idle;
                }
                return level;
        }
        return 0.0f;
    }

    // Advance n samples at once (control-rate envelopes)
    float advance (int n)
    {
        float v = level;
        for (int i = 0; i < n; ++i)
            v = next();
        return v;
    }

private:
    float coefFor (float sec) const
    {
        const float samples = std::max (1.0f, sec * sampleRate);
        return std::exp (-6.9f / samples); // -60 dB over the given time
    }
    void setAttack (float sec) { attackInc = 1.0f / std::max (1.0f, sec * sampleRate); }

    float sampleRate = 48000;
    Stage stage = Idle;
    bool ahd = false, gate = false, holdUntilNoteOff = false;
    int delaySamples = 0, holdSamples = 0, counter = 0;
    float attackInc = 1, decayCoef = 0.99f, releaseCoef = 0.99f, sustain = 1, level = 0;
};

} // namespace bidoo::dsp
