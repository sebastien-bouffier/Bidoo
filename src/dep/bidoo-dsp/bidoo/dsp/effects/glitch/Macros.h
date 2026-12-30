#pragma once

// The macro mapping (Turnado's one knob): what a slot's drive does to its parameters, and which
// modulators move them.
//
// Every slot has seven targets: its five effect parameters, its filter frequency and its mix. Each
// target has
//   - an amount (-100..100 % of the knob's range) and a curve: the drive (0..1) moves the target
//     from where its knob is by amount x curve(drive);
//   - an assignment for each modulator (LFO 1, LFO 2, the envelope follower, the global sidechain
//     envelope, seeded random and step index, and the slot's drawn envelope): none, UNI or BI (the shared modulation
//     model: one way from the knob, or both ways around it), and a signed depth (-1..1, 1 = the
//     modulator's full swing: at depth 100 % a BI LFO moves the target by the knob's whole range
//     both ways) that scales what that one assignment adds. Invert (a menu item) negates the depth.
//
// Each slot also holds its drawn envelope's points, so that scenes, their copies and undo keep them with the
// assignments (clearTarget leaves them: they belong to the slot, not to its effect).
//
// Edited on the message thread, read by the audio thread (atomics), part of the sound (presets,
// undo, A/B) through the kit's extra state; as XML in MacrosText.h.

#include "Plain.h"
#include "EffectDefs.h" // kGateSteps, the Gate's drawn steps
#include "../../synth/Envelope.h" // Breakpoints, a slot's drawn envelope
#include <atomic>
#include <cmath>

namespace bidoo::dsp::glitch
{
constexpr int kNumTargets = 7;   // P1..P5, Frequency, Mix
constexpr int kTargetFreq = 5, kTargetMix = 6;
constexpr int kNumMods = 8;      // LFO 1, LFO 2, envelope follower (the slot's); sidechain, random, step (global); drawn (the slot's); hits (global)
constexpr int kNumSlotMods = 3;  // the slot's own before the globals
constexpr int kNumGlobalMods = 4;
constexpr int kModDrawn = 6;     // the slot's drawn envelope, after the first globals so their indices keep their meaning
constexpr int kModHits = 7;      // the hits pulse (F-1545), last: the presets' assignments are stored by index
// The modulator index of global source g (0 sidechain, 1 random, 2 step, 3 hits).
constexpr int globalModIndex (int g) { return g < 3 ? kNumSlotMods + g : kModHits; }

enum class Curve : uint8_t { Linear = 0, Log, Exp, Delayed, Stepped, Gap, count };

inline float curveValue (Curve c, float d)
{
    d = jlimit (0.0f, 1.0f, d);
    switch (c)
    {
        case Curve::Log:     return 1.0f - (1.0f - d) * (1.0f - d) * (1.0f - d);
        case Curve::Exp:     return d * d * d;
        case Curve::Delayed: return jmax (0.0f, d * 2.0f - 1.0f);
        case Curve::Stepped: return std::floor (d * 4.0f + 1.0e-4f) * 0.25f;
        case Curve::Gap:     return d < 0.5f ? 0.0f : d;
        default:             return d;
    }
}

// The modulators' natural ranges: the LFOs and the random swing both ways (-1..1), the envelope
// follower, the sidechain, the step and the drawn envelope move one way (0..1). A new assignment starts there.
inline bool modIsBipolar (int mod) { return mod == 0 || mod == 1 || mod == 4; }

// The depth a new assignment gets: +25 % (bidoo::look::mod::kNewConnectionAmount, the same in every plugin).
constexpr float kNewAssignmentDepth = 0.25f;

class Macros
{
public:
    // An assignment's polarity (the shared modulation model): none, UNI (the target moves one way from
    // its knob: up with a positive depth, down with a negative one) or BI (both ways around it).
    enum Polarity : uint8_t { None = 0, Uni = 1, Bi = 2 };

    Macros() { clear(); }

    // A slot's drawn envelope before anyone draws: full at the start, down to nothing at the end.
    static bidoo::dsp::Breakpoints defaultDrawn()
    {
        bidoo::dsp::Breakpoints b;
        b.count = 2;
        b.x[1] = 1.0f;
        b.y[0] = 1.0f;
        return b;
    }

    // The drawn envelope's points (fixed storage, no allocation). Read on the audio thread.
    bidoo::dsp::Breakpoints drawnPoints (int slot) const
    {
        bidoo::dsp::Breakpoints b;
        for (int tries = 0; tries < 64 && ! loadDrawn (slot, b); ++tries) {}
        b.sanitize();
        return b;
    }

    // The audio thread's read: `out` keeps what it held while the points are being written (never two drawings mixed).
    bool readDrawnPoints (int slot, bidoo::dsp::Breakpoints& out) const
    {
        bidoo::dsp::Breakpoints b;
        for (int tries = 0; tries < 4; ++tries)
            if (loadDrawn (slot, b))
            {
                b.sanitize();
                out = b;
                return true;
            }
        return false;
    }

private:
    // False when a write overlapped the read.
    bool loadDrawn (int slot, bidoo::dsp::Breakpoints& b) const
    {
        const uint32_t before = drawnEnded[slot].load();
        b.count = drawnCount[slot].load (std::memory_order_relaxed);
        for (int i = 0; i < bidoo::dsp::Breakpoints::kMax; ++i)
        {
            b.x[i] = drawnX[slot][i].load (std::memory_order_relaxed);
            b.y[i] = drawnY[slot][i].load (std::memory_order_relaxed);
            b.c[i] = drawnC[slot][i].load (std::memory_order_relaxed);
        }
        std::atomic_thread_fence (std::memory_order_acquire);
        return drawnBegun[slot].load() == before;
    }

public:
    void setDrawnPoints (int slot, bidoo::dsp::Breakpoints b)
    {
        storeDrawn (slot, b);
        touch();
    }

    // The Gate's drawn steps (F-1548): a level 0..1 per step of its 16, in the state like the drawn envelope.
    // Each step is read alone: a block that reads while a DICE writes hears some old steps and some new, once.
    float gateStep (int slot, int i) const { return gateSteps[slot][i].load (std::memory_order_relaxed); }
    void readGateSteps (int slot, float* out) const
    {
        for (int i = 0; i < kGateSteps; ++i)
            out[i] = gateStep (slot, i);
    }
    bool gateStepsAreDefault (int slot) const
    {
        for (int i = 0; i < kGateSteps; ++i)
            if (gateStep (slot, i) != defaultGateSteps()[i])
                return false;
        return true;
    }
    void setGateSteps (int slot, const float* levels)
    {
        storeGate (slot, levels);
        touch();
    }
    void setGateStep (int slot, int i, float level)
    {
        if (i < 0 || i >= kGateSteps)
            return;
        gateSteps[slot][i].store (clampLevel (level), std::memory_order_relaxed);
        touch();
    }

    float amount (int slot, int target) const { return amounts[slot][target].load (std::memory_order_relaxed); }
    Curve curve (int slot, int target) const { return (Curve) curves[slot][target].load (std::memory_order_relaxed); }
    Polarity polarity (int slot, int target, int mod) const { return (Polarity) assigns[slot][target][mod].load (std::memory_order_relaxed); }
    bool isAssigned (int slot, int target, int mod) const { return polarity (slot, target, mod) != None; }
    bool isBipolar (int slot, int target, int mod) const { return polarity (slot, target, mod) == Bi; }

    float depth (int slot, int target, int mod) const { return depths[slot][target][mod].load (std::memory_order_relaxed); } // signed

    void setDepth (int slot, int target, int mod, float d)
    {
        if (d != d)
            return; // a NaN depth is ignored: the last one holds (F-1096)
        depths[slot][target][mod].store (jlimit (-1.0f, 1.0f, d));
        touch();
    }

    void setAmount (int slot, int target, float a)
    {
        if (a != a)
            return; // a NaN amount is ignored: the last one holds (F-1096)
        amounts[slot][target].store (jlimit (-1.0f, 1.0f, a));
        touch();
    }

    void setCurve (int slot, int target, Curve c)
    {
        curves[slot][target].store ((uint8_t) c);
        touch();
    }

    // Sets an assignment (None removes it) with its signed depth.
    void setAssignment (int slot, int target, int mod, Polarity p, float d)
    {
        if (d != d)
            d = depth (slot, target, mod); // a NaN depth is ignored: the last one holds (F-1096)
        depths[slot][target][mod].store (p == None ? 0.0f : jlimit (-1.0f, 1.0f, d));
        assigns[slot][target][mod].store ((uint8_t) p);
        touch();
    }

    void setPolarity (int slot, int target, int mod, Polarity p)
    {
        if (isAssigned (slot, target, mod) && p != None)
        {
            assigns[slot][target][mod].store ((uint8_t) p);
            touch();
        }
    }

    // Invert (the menus): negates the assignment's depth.
    void invert (int slot, int target, int mod) { setDepth (slot, target, mod, -depth (slot, target, mod)); }

    // A modulator dropped on a target (the editor's drag and drop): a new assignment gets the
    // modulator's natural range at +25 % (-25 % with `negative`); an existing one stays as it is.
    void assignMod (int slot, int target, int mod, bool negative)
    {
        if (! isAssigned (slot, target, mod))
            setAssignment (slot, target, mod, modIsBipolar (mod) ? Bi : Uni, negative ? -kNewAssignmentDepth : kNewAssignmentDepth);
    }

    // Everything of one target back to nothing (when its effect changes, the meaning goes).
    void clearTarget (int slot, int target)
    {
        amounts[slot][target].store (0.0f);
        curves[slot][target].store (0);
        for (int m = 0; m < kNumMods; ++m)
        {
            assigns[slot][target][m].store (None);
            depths[slot][target][m].store (0.0f);
        }
        touch();
    }

    void clear()
    {
        for (int s = 0; s < 8; ++s)
        {
            storeDrawn (s, defaultDrawn());
            storeGate (s, defaultGateSteps());
            for (int t = 0; t < kNumTargets; ++t)
                clearTarget (s, t);
        }
    }

    void copyFrom (const Macros& other)
    {
        for (int s = 0; s < 8; ++s)
        {
            storeDrawn (s, other.drawnPoints (s));
            float g[kGateSteps];
            other.readGateSteps (s, g);
            storeGate (s, g);
        }
        for (int s = 0; s < 8; ++s)
            for (int t = 0; t < kNumTargets; ++t)
            {
                amounts[s][t].store (other.amount (s, t));
                curves[s][t].store ((uint8_t) other.curve (s, t));
                for (int m = 0; m < kNumMods; ++m)
                {
                    assigns[s][t][m].store ((uint8_t) other.polarity (s, t, m));
                    depths[s][t][m].store (other.depth (s, t, m));
                }
            }
        touch();
    }

    int getRevision() const { return revision.load(); }

private:
    void touch() { revision.fetch_add (1); }

    static float clampLevel (float v) { return std::isfinite (v) ? (v < 0.0f ? 0.0f : (v > 1.0f ? 1.0f : v)) : 0.0f; }
    void storeGate (int slot, const float* levels)
    {
        for (int i = 0; i < kGateSteps; ++i)
            gateSteps[slot][i].store (clampLevel (levels[i]), std::memory_order_relaxed);
    }

    void storeDrawn (int slot, bidoo::dsp::Breakpoints b)
    {
        b.sanitize();
        drawnBegun[slot].fetch_add (1);
        drawnCount[slot].store (b.count);
        for (int i = 0; i < bidoo::dsp::Breakpoints::kMax; ++i)
        {
            drawnX[slot][i].store (b.x[i]);
            drawnY[slot][i].store (b.y[i]);
            drawnC[slot][i].store (b.c[i]);
        }
        drawnEnded[slot].fetch_add (1);
    }

    std::atomic<float> amounts[8][kNumTargets];
    std::atomic<uint8_t> curves[8][kNumTargets];
    std::atomic<uint8_t> assigns[8][kNumTargets][kNumMods]; // Polarity
    std::atomic<float> depths[8][kNumTargets][kNumMods];    // signed, -1..1
    std::atomic<uint32_t> drawnBegun[8] {}, drawnEnded[8] {}; // writes started and finished (equal: at rest)
    std::atomic<int> drawnCount[8];
    std::atomic<float> drawnX[8][bidoo::dsp::Breakpoints::kMax], drawnY[8][bidoo::dsp::Breakpoints::kMax], drawnC[8][bidoo::dsp::Breakpoints::kMax];
    std::atomic<float> gateSteps[8][kGateSteps];
    std::atomic<int> revision { 0 };
};
} // namespace bidoo::dsp::glitch
