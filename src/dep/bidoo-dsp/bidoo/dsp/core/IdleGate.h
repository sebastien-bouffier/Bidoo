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
    // Samples of silent input counted towards the tail so far (0 after a sounding or held block): a caller whose tail
    // can shrink while the silence runs keeps the longest one meanwhile (a ring decays as it began).
    std::int64_t silentRun() const noexcept { return run_; }

    // True when the block (one or two channels, `b` may be null) is all exact zeros and the processor is asleep:
    // output zeros, do no work. Otherwise false, and the block is to be computed.
    bool skip (const float* a, const float* b, int n, std::int64_t tail) noexcept
    {
        fell_ = false;
        if (! silent (a, n) || (b != nullptr && ! silent (b, n)))
        {
            asleep_ = false;
            run_ = 0;
            return false;
        }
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
        }
        return false;
    }

    static bool silent (const float* x, int n) noexcept
    {
        for (int i = 0; i < n; ++i)
            if (x[i] != 0.0f)
                return false;
        return true;
    }

private:
    bool asleep_ = true, fell_ = false;
    std::int64_t run_ = 0;
};
} // namespace bidoo::dsp
