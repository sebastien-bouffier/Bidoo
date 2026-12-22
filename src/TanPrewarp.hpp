#pragma once
#include <cmath>
#include <simd/Vector.hpp>
#include <simd/functions.hpp>

// tan(x) on [0, 0.45 pi], for float or simd::float_4 (one value per lane, the same arithmetic in each): Cephes' tanf
// polynomial on [0, pi / 4], 1 / tan(pi / 2 - x) above, pi / 2 in two parts. Within 4e-7 of tan(x) relative (about
// 3 ulp; MinGW's tanf, the libm of Rack's Windows builds, costs some 30 ns a call): a filter's gain moved by that is
// a change under -130 dB.
template <typename T>
inline T tanPrewarp(T x) {
	const T big = x > float(M_PI / 4.0);
	const T r = rack::simd::ifelse(big, (1.57079637f - x) - 4.37113883e-8f, x);
	const T z = r * r;
	const T p = (((((9.38540185543e-3f * z + 3.11992232697e-3f) * z + 2.44301354525e-2f) * z + 5.34112807005e-2f) * z
		+ 1.33387994085e-1f) * z + 3.33331568548e-1f) * z * r + r;
	return rack::simd::ifelse(big, 1.f / p, p);
}

// svfGain (src/Svf.hpp) for float or four lanes: the cutoff kept between 1 Hz and 0.45 of the rate
template <typename T>
inline T svfGainT(T freq, float sampleRate) {
	freq = rack::simd::fmin(rack::simd::fmax(freq, T(1.0f)), T(0.45f * sampleRate));
	return tanPrewarp<T>(float(M_PI) * freq / sampleRate);
}

// The gains of a group of cutoffs, worked out again only when one of them or the rate moves
template <typename T>
struct SvfGainCacheT {
	T freq = -1.0f, g = 0.0f;
	float rate = 0.0f;

	static bool same(float a, float b) { return a == b; }
	static bool same(rack::simd::float_4 a, rack::simd::float_4 b) { return rack::simd::movemask(a == b) == 0xf; }

	T get(T f, float sampleRate) {
		if (!same(f, freq) || sampleRate != rate) {
			freq = f;
			rate = sampleRate;
			g = svfGainT<T>(f, sampleRate);
		}
		return g;
	}
};
