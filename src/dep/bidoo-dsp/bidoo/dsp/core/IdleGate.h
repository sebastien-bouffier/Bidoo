#pragma once

// IdleGate: lets a processor rest on silence (F-1277).
//
// A processor that is fed exact zeros for longer than its tail has nothing left to say: its state has decayed
// (below -120 dB, say) and every further output sample is zero. Computing them costs as much as computing sound.
// The gate counts the silent input a processor has been given; once it has seen `tail` samples of it the processor
// is asleep, and a block of exact zeros is then answered with zeros and no work. Any non-zero input wakes it: the
// state it holds is what it decayed to (nothing, to the ear), so it wakes without a click.
//
// Use, in a block processor:
//     if (gate.skip (in, nullptr, n, tailSamples)) { std::fill (out, out + n, 0.0f); return; }
//     ... compute the block ...
//     if (gate.fellAsleep()) clearState();   // optional: the block that tipped it
// A fresh or reset processor is asleep (its state is zero): `reset()` here, with the processor's own.
// `tail` is the processor's to know (its longest delay and feedback decay, its reverb's RT60, a filter's
// time constants); err on the long side, the gate only saves the cost after it. It may change from block to block:
// `kNever` (or more) is a processor that holds what it has (a frozen loop, a loop or a filter that sings): it never
// rests, and the silence it is given meanwhile is no part of its decay, which starts when its tail is finite again
// (F-1791, F-1794: counted, it put the loop to sleep at once when FREEZE or FEEDBACK let it go, a click).
// The silence is counted per sample, from the last sounding sample, whatever the blocks (F-2036: it was counted from
// the end of the block that held it, so a processor fell asleep a block apart with the host's block size). A
// processor that plays any block as it plays others computes only [from(), to()) of a computed block and outputs
// zeros around it: it wakes on the block's first sounding sample and rests from the sample its tail ends on.

#include <algorithm>
#include <cstdint>

namespace bidoo::dsp
{
class IdleGate
{
public:
    // A tail this long or longer: the processor holds its sound and never rests (2^60 samples, 760 000 years at 48 kHz).
    static constexpr std::int64_t kNever = std::int64_t (1) << 60;

    // Asleep or awake: awake after `wake()`, asleep after construction and `reset()`.
    void reset() noexcept { asleep_ = true; fell_ = false; run_ = 0; }
    void wake() noexcept { asleep_ = false; fell_ = false; run_ = 0; }
    bool asleep() const noexcept { return asleep_; }
    // True for the block that tipped the gate asleep (the caller may clear its state once).
    bool fellAsleep() const noexcept { return fell_; }
    // Samples of silent input counted towards the tail so far (from the last sounding sample; 0 after a held block): a caller whose tail
    // can shrink while the silence runs keeps the longest one meanwhile (a ring decays as it began).
    std::int64_t silentRun() const noexcept { return run_; }

    // True when the block (one or two channels, `b` may be null) is all exact zeros and the processor is asleep:
    // output zeros, do no work. Otherwise false, and the block is to be computed: [from(), to()) at least.
    bool skip (const float* a, const float* b, int n, std::int64_t tail) noexcept
    {
        fell_ = false;
        from_ = 0;
        to_ = n;
        int first = firstSounding (a, n);
        int last = first < n ? lastSounding (a, n) : -1; // a silent block is read once
        if (b != nullptr && (first > 0 || last < n - 1))
        {
            const int fb = firstSounding (b, n);
            if (fb < n)
            {
                first = std::min (first, fb);
                last = std::max (last, lastSounding (b, n));
            }
        }
        if (first == n) // all silent
        {
            if (asleep_)
                return true;
            if (tail >= kNever)
            {
                run_ = 0; // held: nothing decays while it holds
                return false;
            }
            run_ += n;
            if (run_ >= tail)
            {
                asleep_ = true;
                fell_ = true;
                // where the tail ends in this block; 0 when the tail shrank below a run already longer (VocoderBank's
                // tail drops when its ensemble goes quiet): at rest from the block's start, never before it
                to_ = (int) std::clamp<std::int64_t> (n - (run_ - tail), 0, n);
            }
            return false;
        }
        if (asleep_)
            from_ = first; // asleep until its first sounding sample
        asleep_ = false;
        if (tail >= kNever)
        {
            run_ = 0;
            return false;
        }
        run_ = n - 1 - last; // the silence after the last sounding sample counts
        if (run_ >= tail)
        {
            asleep_ = true;
            fell_ = true;
            to_ = last + 1 + (int) std::max<std::int64_t> (tail, 0);
        }
        return false;
    }
    // The computed block's samples a processor plays: before from() it was asleep, from to() on its tail is over
    // (the block that tips it, with fellAsleep()). 0 and n for a block computed whole.
    int from() const noexcept { return from_; }
    int to() const noexcept { return to_; }

    static bool silent (const float* x, int n) noexcept
    {
        for (int i = 0; i < n; ++i)
            if (x[i] != 0.0f)
                return false;
        return true;
    }

private:
    static int firstSounding (const float* x, int n) noexcept
    {
        int i = 0;
        while (i < n && x[i] == 0.0f)
            ++i;
        return i;
    }
    static int lastSounding (const float* x, int n) noexcept
    {
        int i = n - 1;
        while (i >= 0 && x[i] == 0.0f)
            --i;
        return i;
    }

    bool asleep_ = true, fell_ = false;
    int from_ = 0, to_ = 0;
    std::int64_t run_ = 0;
};
} // namespace bidoo::dsp
