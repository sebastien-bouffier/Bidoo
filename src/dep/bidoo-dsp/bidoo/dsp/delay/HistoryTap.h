#pragma once

// HistoryBuffer and CrossfadeTap, from Mangle's glitch engine. The history is a stereo power-of-two
// buffer that is always recording, addressed by a running sample counter, so a slice "one beat
// ago" is just an address and a capture effect engaged before audio arrives is never silent. A
// CrossfadeTap is a read head on it that advances by `rate` per sample (any rate, forwards or
// backwards: repeat, reverser, tape stop, grain) and crossfades (equal power, a few ms) from
// where it was whenever it jumps, so slice edges never click.
//
// Three reads:
//  - read: cubic (Hermite), clamped to what is held. For heads at one sample per sample or slower.
//  - readKernel: the resampler's windowed-sinc kernel (synth/KernelRead.h) instead. Faster than one
//    sample per sample Hermite's interpolation images fold back as inharmonic aliases (a 5 kHz sine
//    read 1.9x faster at 48 kHz: spurs 49 dB down), the kernel's are 90 dB down (Quality Good). It
//    does not band-limit the read itself: what lies above sr / (2 |rate|) still folds.
//  - readFast: band-limited for the speed the head really moves at. It needs the decimated copies
//    (prepare's `decimatedCopies`, Mangle uses 2): copy 1 is the history half-band low-passed at
//    half the rate, copy 2 the same again at a quarter (the MipChain's half-band for the Good kernel,
//    90 dB, written as the history is: copy k's sample j sits at counter j * 2^k), shared by every
//    reader whatever its speed. A read at a step s picks the copy where s / 2^k is at most 2, then
//    synth/StepKernels.h's kernel for s / 2^k (stopband from 0.5 / step; on a copy, from 0.41 of its
//    rate at the latest). The output is flat to about 0.5 - 0.09 s of the rate up to 2x (0.41 at
//    1x, 0.32 at 2x), then 0.16 s past each copy change (0.32 to 0.39), then 0.5 - 0.045 s again:
//    always 0.32 to 0.41 of the rate (15 to 20 kHz at 48 kHz), every alias 90 dB down, up to 2^(c+1)
//    times real time with c copies (8x with two). At |step| from 0.9 to 1 it is readKernel with the
//    Good kernel, bit for bit; slower, StepKernels' pitchDown() (64 taps, stop band from 0.5 of the
//    rate, flat to 0.41), whose images of the top of the band stay 90 dB down (F-1978: -12 dB with
//    the Good kernel, whose transition is centred on 0.5). It reaches 32 samples either side like a
//    faster read (the Good kernel 16: a head closer to `newest` reads the held edge). Over the 2 %
//    under 0.9 it blends the two (F-2020, as cOPIA's F-2012), so a speed that wobbles around 0.9
//    moves the top of the band by as little as it moves, where a switch jumped it by several dB.
//    Above 1 each change of table (every semitone) or of copy (2x, 4x, 8x) fades in over the half
//    semitone under it, and the Good kernel into the first table from 1 to 1.02 (F-2158: each jumped
//    the top of the band, -3 dB re a tone at 0.39 of the rate at each octave, a tick in a glide).
//
// Why shared decimated copies and not a write-side low pass tuned to the read speed (Chourmo's pitch
// shifter, delay/BandLimitedWrite.h): that works for a line with one reader at one known speed. A
// history has many readers at different, changing speeds, reading audio written before their speed
// was known (a freeze, a tape lag). A read-side kernel stretched by s would cost s times the taps per
// read, per reader; the copies cost one small FIR per written sample, shared, and 75 % more memory
// (two copies), and every read stays one kernel.
//
// Near the newest sample a copy's FIR has not caught up (copy 1 lags 33 samples, copy 2 99): a read
// whose kernel would reach past what that copy holds falls back to a finer one (the top band then
// folds for those few ms). A head faster than 1x closing in fades into it over the kNearFade (256)
// output samples before it must leave (F-2158: it jumped, -6 dB re a tone at 0.45 of the rate).
// A copy only uses input up to the reader's `newest`, so the output does not
// depend on the block size. With no copies (the default) prepare, write and every other read are
// what they always were, bit for bit.

#include "../oversampling/FirDesign.h"
#include "../synth/KernelRead.h"
#include "../synth/StepKernels.h"
#include "../core/IsFinite.h"
#include "../core/Inline.h"
#include <limits>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <iterator>
#include <vector>

namespace bidoo::dsp
{
class HistoryBuffer
{
public:
    static constexpr int kMaxCopies = 3; // half, quarter and eighth rate

    // Room for `seconds` at `sampleRate` (message thread, prepare); each decimated copy holds as
    // long (at least 256 samples). Builds the StepKernels when there are copies.
    void prepare (double sampleRate, double seconds, int decimatedCopies = 0)
    {
        sampleRate = safeSampleRate (sampleRate); // (F-1096)
        if (! isFiniteFast (seconds)) // an infinite length would never end the loop below (F-1096)
            seconds = 0.0;
        size_t size = 1;
        while ((double) size < sampleRate * seconds)
            size <<= 1;
        levelCount = 1 + std::clamp (decimatedCopies, 0, kMaxCopies);
        for (int k = 0; k < kMaxCopies + 1; ++k)
        {
            auto& lv = levels[(size_t) k];
            const size_t n = k == 0 ? size : (k < levelCount ? std::max ((size_t) 256, size >> k) : 0);
            for (auto& c : lv.data)
                c.assign (n, 0.0f);
            lv.mask = (int64_t) n - 1;
            lv.written = 0;
            lv.floor = kNoFloor;
            lv.zeroedDown = 0;
        }
        clearing = false;
        for (auto& d : decimators)
            d = Decimator {};
        kernels = nullptr;
        good = &ResampleKernel::shared (ResampleQuality::Good); // built here, not by the first readFast (F-1809)
        if (levelCount == 1)
            return;

        // The half-band of Resampler.h's MipChain for the Good kernel (transition 0.09 wide, 90 dB):
        // its taps at odd distances from the centre, oldest first, after zeros up to kOddTaps.
        const auto& g = *good;
        const auto h = fir::halfBand (StepKernels::halfBandWidth (g), g.stopbandDb());
        half = ((int) h.size() - 1) / 2;
        centreTap = (float) h[(size_t) half];
        const int odd = std::min (kOddTaps, half + 1); // distances -half, -half + 2 .. half (half is odd)
        std::fill (std::begin (oddTaps), std::end (oddTaps), 0.0f);
        for (int j = 0; j < odd; ++j)
            oddTaps[kOddTaps - odd + j] = (float) h[(size_t) (2 * j)];
        kernels = &StepKernels::shared();
        levelStop = StepKernels::levelStop();
    }

    // Forgets what is held: from now on every read of it gives silence, as if the memory had been
    // zeroed. Audio thread safe at any size: the memory itself (tens of MB for 12 s with copies at
    // 192 kHz, a missed deadline at small buffers when done in one go) is zeroed by the next
    // write() calls, a bounded piece each; until that is done the reads check each level's floor.
    void clear()
    {
        for (auto& lv : levels)
        {
            lv.floor = lv.written;
            lv.zeroedDown = lv.written;
        }
        for (auto& d : decimators)
            d = Decimator {};
        clearing = true;
    }

    // Samples of the full-rate level still to zero after a clear() (0: nothing pending).
    int64_t pendingClear() const
    {
        const auto& lv = levels[0];
        return lv.floor == kNoFloor ? 0 : std::max ((int64_t) 0, lv.zeroedDown - (lv.written - (lv.mask + 1)));
    }

    // A NaN or an infinity is written as 0: one would stay in the history (and in every read and
    // decimated copy that reaches it) for as long as the buffer holds. The check is the block's sum;
    // the samples are scanned only when it is not finite, so finite audio is written as it comes.
    void write (const float* l, const float* r, int n)
    {
        auto& lv = levels[0];
        float sum = 0.0f;
        for (int i = 0; i < n; ++i)
        {
            const auto at = (size_t) ((lv.written + i) & lv.mask);
            lv.data[0][at] = l[i];
            lv.data[1][at] = r[i];
            sum += l[i] + r[i];
        }
        if (! isFiniteFast (sum))
            for (int i = 0; i < n; ++i)
            {
                const auto at = (size_t) ((lv.written + i) & lv.mask);
                for (auto& c : lv.data)
                    if (! isFiniteFast (c[at]))
                        c[at] = 0.0f;
            }
        if (levelCount == 1)
        {
            lv.written += n;
            zeroForgotten (n);
            return;
        }
        // each odd sample of a level completes a sample of the next
        int64_t from[kMaxCopies + 1];
        for (int k = 0; k < levelCount; ++k)
            from[k] = levels[(size_t) k].written;
        lv.written += n;
        for (int k = 0; k + 1 < levelCount; ++k)
            for (int64_t t = std::max ((int64_t) 0, from[k]) | 1; t < levels[(size_t) k].written; t += 2)
                push (k, t);
        zeroForgotten (n);
    }

    // Samples written so far: the counter of the next one.
    int64_t getWritten() const { return levels[0].written; }
    int64_t capacity() const { return levels[0].mask + 1; }
    int decimatedCopies() const { return levelCount - 1; }

    // At a fractional counter position, cubic (Hermite) interpolation. `newest` is the last counter
    // that may be read; positions outside what is held are clamped to it.
    void read (double pos, int64_t newest, float& l, float& r) const
    {
        const auto& lv = levels[0];
        const double oldest = (double) (newest - (lv.mask - 4));
        pos = std::min (std::max (oldest, pos), (double) newest); // a NaN position reads the oldest, not cast (F-1096)
        const auto i = (int64_t) std::floor (pos);
        const float f = (float) (pos - (double) i);
        if (i - 1 >= lv.floor) // nothing forgotten under the four taps: the plain reads
        {
            l = interp<false> (lv, lv.data[0], i, f, newest);
            r = interp<false> (lv, lv.data[1], i, f, newest);
            return;
        }
        l = interp<true> (lv, lv.data[0], i, f, newest);
        r = interp<true> (lv, lv.data[1], i, f, newest);
    }

    // The same read with a ResampleKernel (k.taps() samples around pos; ResampleKernel::shared,
    // called once off the audio thread). Positions are clamped as in read(), with room for the
    // kernel at the old end; taps past `newest` read `newest` (as read() does).
    void readKernel (const ResampleKernel& k, double pos, int64_t newest, float& l, float& r) const
    {
        const auto& lv = levels[0];
        const auto mask = lv.mask;
        const int taps = k.taps();
        const double oldest = (double) (newest - (mask - taps - 4));
        pos = std::min (std::max (oldest, pos), (double) newest); // a NaN position reads the oldest, not cast (F-1096)
        const auto w = kernel_read_detail::locate (k, pos);
        float s0, s1;
        const int64_t start = w.first & mask;
        if (w.first + taps - 1 <= newest && start + taps <= mask + 1 && w.first >= lv.floor)
        {
            resampler_detail::dot2 (w.a, w.b, lv.data[0].data() + start, taps, s0, s1);
            l = s0 + (s1 - s0) * w.frac;
            resampler_detail::dot2 (w.a, w.b, lv.data[1].data() + start, taps, s0, s1);
            r = s0 + (s1 - s0) * w.frac;
            return;
        }
        float tmp[2][64];
        for (int j = 0; j < taps; ++j)
        {
            tmp[0][j] = at (lv, lv.data[0], w.first + j, newest);
            tmp[1][j] = at (lv, lv.data[1], w.first + j, newest);
        }
        resampler_detail::dot2 (w.a, w.b, tmp[0], taps, s0, s1);
        l = s0 + (s1 - s0) * w.frac;
        resampler_detail::dot2 (w.a, w.b, tmp[1], taps, s0, s1);
        r = s0 + (s1 - s0) * w.frac;
    }

    // readKernel with the kernel's two phases blended once for both channels (blendDot2): half
    // the multiplies of dot2 per channel, rounded differently (within 1e-6 of readKernel). For a
    // reader whose sound has no older readKernel to match bit for bit (Mangle's slowed-down reads).
    void readKernelBlend (const ResampleKernel& k, double pos, int64_t newest, float& l, float& r) const
    {
        const auto& lv = levels[0];
        const auto mask = lv.mask;
        const int taps = k.taps();
        const double oldest = (double) (newest - (mask - taps - 4));
        pos = std::clamp (pos, oldest, (double) newest);
        const auto w = kernel_read_detail::locate (k, pos);
        const int64_t start = w.first & mask;
        if (w.first + taps - 1 <= newest && start + taps <= mask + 1 && w.first >= lv.floor)
        {
            step_kernels_detail::blendDot2 (w.a, w.b, w.frac, lv.data[0].data() + start, lv.data[1].data() + start, taps, l, r);
            return;
        }
        float tmp[2][64];
        for (int j = 0; j < taps; ++j)
        {
            tmp[0][j] = at (lv, lv.data[0], w.first + j, newest);
            tmp[1][j] = at (lv, lv.data[1], w.first + j, newest);
        }
        step_kernels_detail::blendDot2 (w.a, w.b, w.frac, tmp[0], tmp[1], taps, l, r);
    }
    // A read head moving `step` counters per sample (either way), band-limited for it: the copy and
    // the kernel for |step| (see the top of the file). Without decimated copies it is readKernel
    // with the Good kernel.
    void readFast (double pos, double step, int64_t newest, float& l, float& r) const
    {
        if (kernels == nullptr)
        {
            readKernel (good != nullptr ? *good : ResampleKernel::shared (ResampleQuality::Good), pos, newest, l, r); // shared: never prepared
            return;
        }
        if (! (std::abs (pos) < 1.0e15)) // a NaN, infinite or huge position is not cast below: the newest (F-1096)
            pos = (double) newest;
        double s = std::abs (step);
        int k = 0;
        while (s > StepKernels::kTop && k + 1 < levelCount)
        {
            s *= 0.5;
            ++k;
        }
        if (k == 0 && s <= 1.0)
        {
            if (s >= StepKernels::kDownBelow)
            {
                readLevel<32> (levels[0], kernels->forStep (1.0, false, levelStop).table, pos, newest, l, r);
                return;
            }
            readLevel<StepKernels::kWideTaps> (levels[0], kernels->pitchDown().table, pos, newest, l, r);
            if (s > StepKernels::kDownBelow - kDownBlend)
            {
                // pitchDown() blended into the Good kernel, which the read takes from 0.9 on (F-2020)
                const float good = (float) ((s - (StepKernels::kDownBelow - kDownBlend)) / kDownBlend);
                float gl, gr;
                readLevel<32> (levels[0], kernels->forStep (1.0, false, levelStop).table, pos, newest, gl, gr);
                l += (gl - l) * good;
                r += (gr - r) * good;
            }
            return;
        }
        // each change of table or copy fades over half a semitone (StepKernels::fadeFor; F-2158)
        const auto f = kernels->fadeFor (std::min (s, StepKernels::kTop), k > 0, levelStop, k + 1 < levelCount);
        const double far = kNearFade * std::max (s * (double) (1 << k) - 1.0, 1.0); // input samples
        // Most reads: one table of the speed's own copy, no blend into the Good kernel, and the head at least `far`
        // (plus a sample) from the end of the copy: readFading with every room 1, without its divisions (`lead`:
        // what its `ahead` takes off at copy k, in closed form)
        if (f.mix <= 0.0f && ! (k == 0 && s < 1.0 + StepKernels::kUpBlend))
        {
            if (k == 0)
            {
                readLevel<StepKernels::kWideTaps> (levels[0], f.a.table, pos, newest, l, r);
                return;
            }
            const int lead = (half + 1) * ((1 << k) - 1) + StepKernels::kWideTaps / 2 * (1 << k);
            if ((double) newest - pos - (double) lead >= far + 1.0)
            {
                int64_t lim = newest; // what copy k holds from input up to `newest`
                for (int j = 1; j <= k; ++j)
                    lim = (lim - half) >> 1; // floor
                readLevel<StepKernels::kWideTaps> (levels[(size_t) k], f.a.table, pos * kScale[k], lim, l, r);
                return;
            }
        }
        readFading (pos, s, k, far, newest, l, r);
    }

private:
    static constexpr double kScale[kMaxCopies + 1] = { 1.0, 0.5, 0.25, 0.125 }; // each copy's rate

    // readFast while a table, a copy or the Good kernel fades in, or the head closes in on the end of its copy:
    // out of readFast's code (its reads take the stack of a few kernels' samples), two reads or more anyway
    BIDOO_DSP_NOINLINE void readFading (double pos, double s, int k, double far, int64_t newest, float& l, float& r) const
    {
        const auto f = kernels->fadeFor (std::min (s, StepKernels::kTop), k > 0, levelStop, k + 1 < levelCount);
        // What each copy holds from input up to `newest` (lim)
        int64_t lim[kMaxCopies + 1] = { newest, 0, 0, 0 };
        for (int j = 1; j < levelCount; ++j)
            lim[j] = (lim[j - 1] - half) >> 1; // floor
        // A bound under `lim` that follows `newest` by fractions of a sample. A head faster than 1x that closes in
        // on the end of its copy fades into the finer copies (read at the kTop table, the top of the band aliased as
        // before) over the kNearFade samples it takes to gain the last (|step| - 1) * kNearFade samples of the copy,
        // each copy's share its room (1: far enough, 0: too close), instead of jumping to the finer one (F-2158).
        float room[kMaxCopies + 1] = { 1.0f, 0.0f, 0.0f, 0.0f };
        double bound = (double) newest;
        const double near = 1.0 / far; // per sample of the input
        for (int j = 1; j < levelCount; ++j)
        {
            bound = (bound - (double) half - 1.0) * 0.5; // never above lim[j]
            const double ahead = (bound - pos * kScale[j] - StepKernels::kWideTaps / 2) / kScale[j]; // input samples
            room[j] = (float) std::clamp (ahead * near, 0.0, 1.0);
        }
        const auto read = [&] (int j, const float* table, float& a, float& b)
        {
            readLevel<StepKernels::kWideTaps> (levels[(size_t) j], table, pos * kScale[j], lim[j], a, b);
        };
        const float next = f.nextLevel ? f.mix * room[k + 1] : 0.0f; // the next copy's share
        if (next >= 1.0f)
        {
            read (k + 1, f.b.table, l, r);
            return;
        }
        // the read at the speed's own copy and table(s)
        const auto own = [&] (float& a, float& b)
        {
            if (f.nextLevel || f.mix <= 0.0f)
                read (k, f.a.table, a, b);
            else if (f.mix >= 1.0f)
                read (k, f.b.table, a, b);
            else
            {
                float bl, br;
                read (k, f.a.table, a, b);
                read (k, f.b.table, bl, br);
                a += (bl - a) * f.mix;
                b += (br - b) * f.mix;
            }
            if (k == 0 && s < 1.0 + StepKernels::kUpBlend)
            {
                // the Good kernel, which the read takes up to 1, blended into the first table (F-2158)
                const float up = (float) ((s - 1.0) / StepKernels::kUpBlend);
                float gl, gr;
                readLevel<32> (levels[0], kernels->forStep (1.0, false, levelStop).table, pos, newest, gl, gr);
                a = gl + (a - gl) * up;
                b = gr + (b - gr) * up;
            }
        };
        int j = k;
        while (room[j] < 1.0f) // room[0] is 1
            --j;
        if (j == k)
            own (l, r);
        else
        {
            read (j, kernels->forStep (StepKernels::kTop, j > 0, levelStop).table, l, r);
            while (++j <= k)
                if (room[j] > 0.0f)
                {
                    float a, b;
                    if (j == k)
                        own (a, b);
                    else
                        read (j, kernels->forStep (StepKernels::kTop, true, levelStop).table, a, b);
                    l += (a - l) * room[j];
                    r += (b - r) * room[j];
                }
        }
        if (next > 0.0f)
        {
            float bl, br;
            read (k + 1, f.b.table, bl, br);
            l += (bl - l) * next;
            r += (br - r) * next;
        }
    }

    static constexpr double kDownBlend = 0.02; // the steps under kDownBelow where pitchDown() blends into the Good kernel
    static constexpr double kNearFade = 256.0; // the samples over which a fast head closing in on the input leaves a copy
    static constexpr int kOddTaps = 40; // the half-band's taps at odd distances (34), padded to a multiple of 8
    static constexpr int kRing = 64;    // the last odd samples of a level, doubled so the newest kOddTaps are contiguous

    static constexpr int64_t kNoFloor = std::numeric_limits<int64_t>::min();
    static constexpr int64_t kClearPerSample = 256; // samples zeroed per sample written after a clear()

    struct Level
    {
        std::vector<float> data[2];
        int64_t mask = 0, written = 0;
        // after a clear(): counters under `floor` read as silence; the memory from `zeroedDown`
        // up to the floor is zeroed already. kNoFloor: nothing forgotten is left in the memory.
        int64_t floor = kNoFloor, zeroedDown = 0;
    };

    // The odd samples of one level, for the half-band that makes the next.
    struct Decimator
    {
        float odd[2][2 * kRing] {};
        int at = 0; // where the next odd sample goes
    };

    static float at (const Level& lv, const std::vector<float>& c, int64_t i, int64_t newest)
    {
        const int64_t j = std::min (i, newest);
        return j < lv.floor ? 0.0f : c[(size_t) (j & lv.mask)];
    }

    // After a clear(): zeroes a piece of the forgotten memory of each level, newest first, sized by
    // what was just written (n samples), and drops the floor once none of it is left.
    void zeroForgotten (int n)
    {
        if (! clearing)
            return;
        bool pending = false;
        for (int k = 0; k < levelCount; ++k)
        {
            auto& lv = levels[(size_t) k];
            if (lv.floor == kNoFloor)
                continue;
            const int64_t size = lv.mask + 1, oldest = lv.written - size; // under it: overwritten since
            const int64_t piece = std::max ((int64_t) 64, ((int64_t) n * kClearPerSample) >> k);
            const int64_t lo = std::max (lv.zeroedDown - piece, oldest);
            for (int64_t t = lo; t < lv.zeroedDown;)
            {
                const auto from = (size_t) (t & lv.mask);
                const auto count = (size_t) std::min (lv.zeroedDown - t, size - (int64_t) from);
                for (auto& c : lv.data)
                    std::fill_n (c.begin() + (std::ptrdiff_t) from, count, 0.0f);
                t += (int64_t) count;
            }
            lv.zeroedDown = std::min (lv.zeroedDown, lo);
            if (lv.zeroedDown <= oldest)
                lv.floor = kNoFloor;
            else
                pending = true;
        }
        clearing = pending;
    }

    static float held (const Level& lv, const std::vector<float>& c, int64_t i, int64_t newest)
    {
        return c[(size_t) (std::min (i, newest) & lv.mask)];
    }

    // floorCheck: some tap may lie under the level's floor (after a clear()).
    template <bool floorCheck>
    static float interp (const Level& lv, const std::vector<float>& c, int64_t i, float f, int64_t newest)
    {
        const auto tap = [&] (int64_t k) { return floorCheck ? at (lv, c, k, newest) : held (lv, c, k, newest); };
        const float y0 = tap (i - 1), y1 = tap (i), y2 = tap (i + 1), y3 = tap (i + 2);
        const float c1 = 0.5f * (y2 - y0);
        const float c2 = y0 - 2.5f * y1 + 2.0f * y2 - 0.5f * y3;
        const float c3 = 0.5f * (y3 - y0) + 1.5f * (y1 - y2);
        return ((c3 * f + c2) * f + c1) * f + y1;
    }

    // readKernel on one level, with a kernel table (ResampleKernel's layout, StepKernels::kPhases
    // phases): positions clamped to what is held, taps past `newest` read `newest`.
    template <int taps>
    static void readLevel (const Level& lv, const float* table, double pos, int64_t newest, float& l, float& r)
    {
        constexpr int phases = StepKernels::kPhases;
        const auto mask = lv.mask;
        const double oldest = (double) (newest - (mask - taps - 4));
        pos = std::min (std::max (oldest, pos), (double) newest); // a NaN position reads the oldest, not cast (F-1096)
        // kernel_read_detail::locate
        const double fl = std::floor (pos);
        const int64_t i = (int64_t) fl;
        const double fp = (pos - fl) * phases;
        int p = (int) fp;
        if (p >= phases)
            p = phases - 1;
        const int64_t first = i - (taps / 2 - 1);
        const float* a = table + (size_t) p * taps;
        const float* b = a + taps;
        const float frac = (float) (fp - (double) p);

        const int64_t start = first & mask;
        if constexpr (taps == StepKernels::kWideTaps)
        {
            if (first + taps - 1 <= newest && start + taps <= mask + 1 && first >= lv.floor)
            {
                step_kernels_detail::blendDot2 (a, b, frac, lv.data[0].data() + start, lv.data[1].data() + start, taps, l, r);
                return;
            }
            float tmp[2][taps];
            for (int j = 0; j < taps; ++j)
            {
                tmp[0][j] = at (lv, lv.data[0], first + j, newest);
                tmp[1][j] = at (lv, lv.data[1], first + j, newest);
            }
            step_kernels_detail::blendDot2 (a, b, frac, tmp[0], tmp[1], taps, l, r);
            return;
        }
        float s0, s1;
        if (first + taps - 1 <= newest && start + taps <= mask + 1 && first >= lv.floor)
        {
            resampler_detail::dot2 (a, b, lv.data[0].data() + start, taps, s0, s1);
            l = s0 + (s1 - s0) * frac;
            resampler_detail::dot2 (a, b, lv.data[1].data() + start, taps, s0, s1);
            r = s0 + (s1 - s0) * frac;
            return;
        }
        float tmp[2][taps];
        for (int j = 0; j < taps; ++j)
        {
            tmp[0][j] = at (lv, lv.data[0], first + j, newest);
            tmp[1][j] = at (lv, lv.data[1], first + j, newest);
        }
        resampler_detail::dot2 (a, b, tmp[0], taps, s0, s1);
        l = s0 + (s1 - s0) * frac;
        resampler_detail::dot2 (a, b, tmp[1], taps, s0, s1);
        r = s0 + (s1 - s0) * frac;
    }

    // Level k holds its odd sample t: that completes level k + 1's sample (t - half) / 2, the
    // half-band of level k centred on its sample t - half (linear phase, so level k's sample j sits
    // at counter j * 2^k).
    void push (int k, int64_t t)
    {
        const Level& src = levels[(size_t) k];
        Level& dst = levels[(size_t) k + 1];
        auto& d = decimators[(size_t) k];
        const int64_t o = (t - half) >> 1;
        const auto in = (size_t) (t & src.mask);
        d.odd[0][d.at] = d.odd[0][d.at + kRing] = src.data[0][in];
        d.odd[1][d.at] = d.odd[1][d.at + kRing] = src.data[1][in];
        const int newest = d.at + kRing;
        d.at = (d.at + 1) & (kRing - 1);
        if (o < 0)
            return;
        const auto centre = (size_t) ((t - half) & src.mask), out = (size_t) (o & dst.mask);
        float sl, sr;
        step_kernels_detail::dot2ch (oddTaps, d.odd[0] + newest - (kOddTaps - 1), d.odd[1] + newest - (kOddTaps - 1), kOddTaps, sl,
                                     sr);
        const bool forgotten = t - half < src.floor; // the centre is from before a clear(): silence
        dst.data[0][out] = centreTap * (forgotten ? 0.0f : src.data[0][centre]) + sl;
        dst.data[1][out] = centreTap * (forgotten ? 0.0f : src.data[1][centre]) + sr;
        dst.written = o + 1;
    }

    std::array<Level, kMaxCopies + 1> levels;
    std::array<Decimator, kMaxCopies> decimators;
    float oddTaps[kOddTaps] {}; // the half-band's taps at odd distances, oldest first
    float centreTap = 0.5f;
    int half = 0, levelCount = 1;
    bool clearing = false; // a clear()'s memory is still being zeroed (zeroForgotten)
    double levelStop = 0.41;
    const StepKernels* kernels = nullptr;
    const ResampleKernel* good = nullptr; // readFast's kernel without copies, taken at prepare
};

// ---------------------------------------------------------------------------------------------
// A read head on the history: it advances by `rate` per sample and crossfades (equal power) from
// where it was whenever it jumps.
class CrossfadeTap
{
public:
    void reset() { valid = false; xf = 0; }

    // A NaN or infinite position or rate is ignored, the last one holds: `pos += rate` would keep it (F-1096).
    void jump (double newPos, double newRate, int crossfade)
    {
        if (! isFiniteFast (newPos))
            newPos = pos;
        if (! isFiniteFast (newRate))
            newRate = rate;
        if (valid && crossfade > 0)
        {
            oldPos = pos;
            oldRate = rate;
            xf = xfLen = crossfade;
        }
        pos = newPos;
        rate = newRate;
        valid = true;
    }

    bool isValid() const { return valid; }
    double position() const { return pos; }

    void read (const HistoryBuffer& h, int64_t now, float& l, float& r)
    {
        h.read (pos, now, l, r);
        if (xf > 0)
        {
            float ol, orr;
            h.read (oldPos, now, ol, orr);
            const float g = (float) xf / (float) xfLen; // old's share
            const float gOld = std::sin (g * 1.57079632679489661923f);
            const float gNew = std::cos (g * 1.57079632679489661923f);
            l = l * gNew + ol * gOld;
            r = r * gNew + orr * gOld;
            oldPos += oldRate;
            --xf;
        }
        pos += rate;
    }

private:
    double pos = 0.0, rate = 1.0, oldPos = 0.0, oldRate = 1.0;
    int xf = 0, xfLen = 1;
    bool valid = false;
};
} // namespace bidoo::dsp
