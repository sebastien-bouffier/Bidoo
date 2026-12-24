// The sample rate a prepare() works at when the host gives none it can use (F-1096). Kept apart from Math.h so
// a header that needs only this brings no kPi or other names into a plugin that has its own.
#pragma once

namespace bidoo::dsp
{
constexpr double kFallbackSampleRate = 48000.0;

// A NaN, an infinite, a zero, a negative or an absurd (above 10 MHz) rate reads as 48 kHz; any real rate is kept.
inline double safeSampleRate (double sr) noexcept { return sr > 0.0 && sr <= 1.0e7 ? sr : kFallbackSampleRate; }
} // namespace bidoo::dsp
