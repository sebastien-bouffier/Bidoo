#pragma once

// The pattern: one lane per slot, plus the Chance lane (each of its blocks plays one slot, picked
// by the slots' weights with the scene's seed), up to 128 steps (16 beats of 8 steps). A lane holds
// blocks: runs of steps where the slot plays, each starting on a step marked as a block start, so
// two blocks can touch and still trigger twice.
//
// A block is a gesture: its start step also holds a level (0..100 %) and a shape (Hold, Ramp up,
// Ramp down, Swell, Steps). Together they are the slot's drive while the block plays, as if a hand
// turned the slot's knob. A block may also have
//   - a probability (it plays on a loop or not, a seeded draw for each loop),
//   - ratchets (it restarts its slot 2 to 8 times across its length),
//   - a late start (0 to 50 % of a step after its first step begins; it still ends on its grid),
//   - a condition (it plays on some passes of the pattern only: 1:2, 3:4, the first pass, FILL...),
//     tested before its probability,
//   - a parameter lock: the slot's seven knob targets (P1..P5, frequency, mix) as they were when
//     the lock was taken, used instead of the knobs while the block plays.
//
// The editor changes it (message thread), the audio thread reads it (and writes recorded knob
// moves): every cell is atomic, and a block being edited is never more than a moment's mix of
// before and after. As text and XML (presets, sessions): PatternText.h.

#include "Plain.h"
#include <atomic>
#include <cmath>
#include <cstdint>
#include <utility>

namespace bidoo::dsp::glitch
{
enum class Shape : uint8_t { Hold = 0, RampUp, RampDown, Swell, Steps, count };

// The drive of a block of `level` (0..1) and `shape`, at `t` (0..1) through the block.
inline float shapeValue (Shape shape, float level, float t)
{
    t = jlimit (0.0f, 1.0f, t);
    switch (shape)
    {
        case Shape::RampUp:   return level * t;
        case Shape::RampDown: return level * (1.0f - t);
        case Shape::Swell:    return level * std::sin (t * Pi<float>::pi);
        case Shape::Steps:    return level * (std::floor (t * 4.0f - 1.0e-4f) + 1.0f) * 0.25f;
        default:              return level;
    }
}

constexpr int kLockValues = 7; // the slot's targets: P1..P5, frequency, mix (0..1)

// A block's condition (drum machine trig conditions): 0 always; 1..14 "A:B", the A-th pass of
// every B (1:2 2:2, 1:4..4:4, 1:8..8:8, counted from the host's bar 0 of the pattern, so the same
// pass plays wherever the host starts); then the first pass since play started (or the host jumped
// back), every pass but that one, FILL on, FILL off.
enum Condition : uint8_t { kAlways = 0, kFirstPass = 15, kNotFirstPass, kFill, kNotFill, kNumConditions };

inline void conditionRatio (int cond, int& a, int& b)
{
    a = b = 1;
    if (cond >= 1 && cond <= 2)        { a = cond;      b = 2; }
    else if (cond >= 3 && cond <= 6)   { a = cond - 2;  b = 4; }
    else if (cond >= 7 && cond <= 14)  { a = cond - 6;  b = 8; }
}

// Does a block of condition `cond` play on pass `loop` (`firstPass`: the first since play started)?
inline bool conditionPlays (int cond, int64_t loop, bool firstPass, bool fill)
{
    switch (cond)
    {
        case kAlways:       return true;
        case kFirstPass:    return firstPass;
        case kNotFirstPass: return ! firstPass;
        case kFill:         return fill;
        case kNotFill:      return ! fill;
        default:
        {
            if (cond < 1 || cond >= kFirstPass)
                return true;
            int a, b;
            conditionRatio (cond, a, b);
            const int64_t m = ((loop % b) + b) % b; // a pass before bar 0 counts back the same way
            return m == a - 1;
        }
    }
}

// The swing (0.5 straight .. 0.75): each pair of steps keeps its length, the second starts late.
// The raw position (steps, straight) of the start of swung step k, and the swung step position at
// a raw one; an odd last step of the pattern stays straight.
inline double swungStepStart (int k, double swing, int steps)
{
    if (swing <= 0.5 || k >= steps)
        return (double) jmin (k, steps);
    if ((k & 1) == 0 || k + 1 > steps)
        return (double) k;
    return (double) (k - 1) + 2.0 * swing;
}

inline double swungStepAt (double x, double swing, int steps)
{
    if (swing <= 0.5)
        return x;
    const double p = 2.0 * std::floor (x * 0.5);
    if (p + 2.0 > (double) steps)
        return x;
    const double u = x - p, a = 2.0 * swing;
    return p + (u < a ? u / a : 1.0 + (u - a) / (2.0 - a));
}

// Everything a block holds besides its steps, kept at its start step.
struct BlockInfo
{
    uint8_t level = 100, shape = 0, probability = 100, ratchets = 1;
    uint8_t offset = 0, condition = kAlways; // the late start (0..50 % of a step), the condition
    bool locked = false;
    float lock[kLockValues] {};

    bool isPlain() const
    {
        return level == 100 && shape == 0 && probability == 100 && ratchets == 1 && offset == 0 && condition == kAlways && ! locked;
    }
};

class Pattern
{
public:
    static constexpr int kLanes = 9, kMaxSteps = 128;
    static constexpr int kChanceLane = 8;
    enum : uint8_t { kOff = 0, kOn = 1, kStart = 3 };

    // A lane's content, to keep and put back (the editor's drags).
    struct Lane
    {
        uint8_t cell[kMaxSteps] {};
        BlockInfo info[kMaxSteps] {};
    };

    Pattern()
    {
        for (int l = 0; l < kLanes; ++l)
            for (int s = 0; s < kMaxSteps; ++s)
                writeInfo (l, s, {});
        clear();
    }

    uint8_t cell (int lane, int step) const { return cells[lane][step].load (std::memory_order_relaxed); }
    bool isOn (int lane, int step) const { return (cell (lane, step) & kOn) != 0; }
    bool isStart (int lane, int step) const { return cell (lane, step) == kStart; }

    // A block's gesture and the rest, read at its start step.
    float levelAt (int lane, int start) const { return (float) levels[lane][start].load (std::memory_order_relaxed) * 0.01f; }
    Shape shapeAt (int lane, int start) const { return (Shape) jmin ((int) Shape::count - 1, (int) shapes[lane][start].load (std::memory_order_relaxed)); }
    float probabilityAt (int lane, int start) const { return (float) probs[lane][start].load (std::memory_order_relaxed) * 0.01f; }
    int ratchetsAt (int lane, int start) const { return jlimit (1, 8, (int) ratchets[lane][start].load (std::memory_order_relaxed)); }
    float offsetAt (int lane, int start) const { return (float) jmin (50, (int) offsets[lane][start].load (std::memory_order_relaxed)) * 0.01f; } // in steps
    int conditionAt (int lane, int start) const { return conditions[lane][start].load (std::memory_order_relaxed); }
    bool isLocked (int lane, int start) const { return locked[lane][start].load (std::memory_order_relaxed) != 0; }
    float lockValue (int lane, int start, int k) const { return locks[lane][start][k].load (std::memory_order_relaxed); }

    BlockInfo infoAt (int lane, int start) const
    {
        BlockInfo b;
        b.level = levels[lane][start].load (std::memory_order_relaxed);
        b.shape = shapes[lane][start].load (std::memory_order_relaxed);
        b.probability = probs[lane][start].load (std::memory_order_relaxed);
        b.ratchets = ratchets[lane][start].load (std::memory_order_relaxed);
        b.offset = offsets[lane][start].load (std::memory_order_relaxed);
        b.condition = conditions[lane][start].load (std::memory_order_relaxed);
        b.locked = isLocked (lane, start);
        for (int k = 0; k < kLockValues; ++k)
            b.lock[k] = lockValue (lane, start, k);
        return b;
    }

    void setInfo (int lane, int start, const BlockInfo& b)
    {
        writeInfo (lane, start, b);
        touch();
    }

    // The block holding `step`: its first and last steps (or false).
    bool blockAt (int lane, int step, int& first, int& last) const
    {
        if (! isOn (lane, step))
            return false;
        first = step;
        while (first > 0 && ! isStart (lane, first))
            --first;
        last = step;
        while (last + 1 < kMaxSteps && cell (lane, last + 1) == kOn)
            ++last;
        return true;
    }

    // A block over [from, to], replacing what was there.
    void setBlock (int lane, int from, int to, const BlockInfo& info)
    {
        clampRange (from, to);
        const auto after = infoAfter (lane, to);
        for (int s = from; s <= to; ++s)
            set (lane, s, s == from ? kStart : kOn);
        writeInfo (lane, from, info);
        startAfter (lane, to, after);
        touch();
    }

    void setBlock (int lane, int from, int to, int level = 100, Shape shape = Shape::Hold)
    {
        BlockInfo b;
        b.level = (uint8_t) jlimit (0, 100, level);
        b.shape = (uint8_t) shape;
        setBlock (lane, from, to, b);
    }

    void setGesture (int lane, int start, int level, Shape shape)
    {
        auto b = infoAt (lane, start);
        b.level = (uint8_t) jlimit (0, 100, level);
        b.shape = (uint8_t) shape;
        setInfo (lane, start, b);
    }

    void erase (int lane, int from, int to)
    {
        clampRange (from, to);
        const auto after = infoAfter (lane, to);
        for (int s = from; s <= to; ++s)
            set (lane, s, kOff);
        startAfter (lane, to, after);
        touch();
    }

    // Splits a block at `step` (the new block takes everything of the first), or joins it to the block before.
    void splitOrJoin (int lane, int step)
    {
        if (! isOn (lane, step))
            return;
        if (isStart (lane, step))
        {
            if (step > 0 && isOn (lane, step - 1))
                set (lane, step, kOn);
        }
        else
        {
            int first, last;
            blockAt (lane, step, first, last);
            set (lane, step, kStart);
            writeInfo (lane, step, infoAt (lane, first));
        }
        touch();
    }

    void clearLane (int lane)
    {
        for (int s = 0; s < kMaxSteps; ++s)
            set (lane, s, kOff);
        touch();
    }

    void clear()
    {
        for (int l = 0; l < kLanes; ++l)
            clearLane (l);
    }

    void getLane (int lane, Lane& out) const
    {
        for (int s = 0; s < kMaxSteps; ++s)
        {
            out.cell[s] = cell (lane, s);
            out.info[s] = infoAt (lane, s);
        }
    }

    void setLane (int lane, const Lane& in)
    {
        for (int s = 0; s < kMaxSteps; ++s)
        {
            set (lane, s, in.cell[s]);
            writeInfo (lane, s, in.info[s]);
        }
        touch();
    }

    // Everything of `other` (another scene's pattern) into this one.
    void copyFrom (const Pattern& other)
    {
        Lane l;
        for (int lane = 0; lane < kLanes; ++lane)
        {
            other.getLane (lane, l);
            setLane (lane, l);
        }
        setSeed (other.getSeed());
    }

    int getSeed() const { return seed.load(); }
    void setSeed (int s) { seed.store (s); touch(); }

    // Changes whenever the pattern does (the kit's undo and preset reference watch it).
    int getRevision() const { return revision.load(); }

private:
    void set (int lane, int step, uint8_t v) { cells[lane][step].store (v, std::memory_order_relaxed); }
    void touch() { revision.fetch_add (1); }

    void writeInfo (int lane, int step, const BlockInfo& b)
    {
        levels[lane][step].store (b.level, std::memory_order_relaxed);
        shapes[lane][step].store (b.shape, std::memory_order_relaxed);
        probs[lane][step].store (b.probability, std::memory_order_relaxed);
        ratchets[lane][step].store (b.ratchets, std::memory_order_relaxed);
        offsets[lane][step].store ((uint8_t) jmin (50, (int) b.offset), std::memory_order_relaxed);
        conditions[lane][step].store (b.condition < kNumConditions ? b.condition : (uint8_t) kAlways, std::memory_order_relaxed);
        locked[lane][step].store (b.locked ? 1 : 0, std::memory_order_relaxed);
        for (int k = 0; k < kLockValues; ++k)
            if (b.lock[k] == b.lock[k]) // a NaN lock is ignored: the last value holds (F-1096)
                locks[lane][step][k].store (b.lock[k], std::memory_order_relaxed);
    }

    static void clampRange (int& from, int& to)
    {
        if (from > to)
            std::swap (from, to);
        from = jlimit (0, kMaxSteps - 1, from);
        to = jlimit (0, kMaxSteps - 1, to);
    }

    // What the block going on after `to` holds (to keep it when what is before changes).
    BlockInfo infoAfter (int lane, int to) const
    {
        int first, last;
        if (to + 1 < kMaxSteps && cell (lane, to + 1) == kOn && blockAt (lane, to + 1, first, last))
            return infoAt (lane, first);
        return {};
    }

    // What follows [.., to] starts a block of its own, holding what the block it was in held.
    void startAfter (int lane, int to, const BlockInfo& info)
    {
        if (to + 1 < kMaxSteps && cell (lane, to + 1) == kOn)
        {
            set (lane, to + 1, kStart);
            writeInfo (lane, to + 1, info);
        }
    }

    std::atomic<uint8_t> cells[kLanes][kMaxSteps];
    std::atomic<uint8_t> levels[kLanes][kMaxSteps], shapes[kLanes][kMaxSteps];
    std::atomic<uint8_t> probs[kLanes][kMaxSteps], ratchets[kLanes][kMaxSteps], locked[kLanes][kMaxSteps];
    std::atomic<uint8_t> offsets[kLanes][kMaxSteps], conditions[kLanes][kMaxSteps];
    std::atomic<float> locks[kLanes][kMaxSteps][kLockValues];
    std::atomic<int> seed { 1 }, revision { 0 };
};
} // namespace bidoo::dsp::glitch
