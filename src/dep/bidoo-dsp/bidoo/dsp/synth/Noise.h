#pragma once

// White and pink noise for synth voices (from Chourmo's Noise module).
//  - WhiteNoise: xorshift32, [-1, 1). One per voice and channel; seedFor(index) spreads
//    neighbouring indices far apart so voices are not correlated.
//  - PinkNoise: Paul Kellet's filter on a white input (about -3 dB per octave from 10 Hz to
//    Nyquist, within 0.5 dB), scaled so the peaks stay near 1. Clear it on a new note.
// For repeatable streams across platforms use core/Random.h's Rng when the stream must match a
// seed given by a project; these two are the cheapest per sample.

#include "../core/Inline.h"
#include "../core/IsFinite.h"
#include <cmath>
#include <cstdint>

namespace bidoo::dsp
{
class WhiteNoise
{
public:
    explicit WhiteNoise (uint32_t seed = 1) noexcept { state = seed != 0 ? seed : 0x6D2B79F5u; }

    // A non-zero seed for stream number `index` (splitmix-style hash).
    static uint32_t seedFor (uint64_t index) noexcept
    {
        uint64_t z = (index + 1) * 0x9E3779B97F4A7C15ull;
        z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
        z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
        const uint32_t s = (uint32_t) (z ^ (z >> 31));
        return s != 0 ? s : 0x6D2B79F5u;
    }

    void seed (uint32_t s) noexcept { state = s != 0 ? s : 0x6D2B79F5u; }
    uint32_t getState() const noexcept { return state; }

    // [-1, 1)
    BIDOO_DSP_INLINE float next() noexcept { return step (state); }

    // The same generator on a caller-owned state word (for arrays of voices).
    BIDOO_DSP_INLINE static float step (uint32_t& x) noexcept
    {
        x ^= x << 13;
        x ^= x >> 17;
        x ^= x << 5;
        return (float) (int32_t) x * (1.0f / 2147483648.0f);
    }

private:
    uint32_t state = 1;
};

class PinkNoise
{
public:
    void reset() noexcept
    {
        for (auto& v : b)
            v = 0.0f;
    }

    // Filters one white sample; the output is clamped to [-1, 1] (rms about 0.19).
    BIDOO_DSP_INLINE float process (float w) noexcept
    {
        w = isFiniteFast (w) ? w : 0.0f; // a NaN or infinity would stay in the filters
        b[0] = 0.99886f * b[0] + w * 0.0555179f;
        b[1] = 0.99332f * b[1] + w * 0.0750759f;
        b[2] = 0.96900f * b[2] + w * 0.1538520f;
        b[3] = 0.86650f * b[3] + w * 0.3104856f;
        b[4] = 0.55000f * b[4] + w * 0.5329522f;
        b[5] = -0.7616f * b[5] - w * 0.0168980f;
        const float p = b[0] + b[1] + b[2] + b[3] + b[4] + b[5] + b[6] + w * 0.5362f;
        b[6] = w * 0.115926f;
        const float y = p * 0.11f;
        return y < -1.0f ? -1.0f : (y > 1.0f ? 1.0f : y);
    }

private:
    float b[7] {};
};
} // namespace bidoo::dsp
