#pragma once

// A band-limited stereo read of audio held whole (a loop, a sample) at a fractional position, for a head moving
// `step` source samples per output sample: bidoo-dsp's StepKernels (Resampler.h's Good kernel up to 1x, then the
// 64-tap kernels whose stop band starts at 0.5 / step, up to 2x; faster than 2x the top band folds). In place of a
// Hermite read, whose interpolation images fold back as aliases at any step and whose band is not limited above 1x
// (F-1068). at(i, l, r) gives the samples at integer index i (the caller's wrap or bounds). Call
// bidoo::dsp::StepKernels::shared() once off the audio thread first (the tables are built on the first call).

#include "dep/bidoo-dsp/bidoo/dsp/synth/StepKernels.h"
#include <cmath>
#include <cstdint>

namespace bidoo {

template <typename At>
inline void stepRead2(double pos, double step, At &&at, float &l, float &r) {
	const auto &ks = dsp::StepKernels::shared();
	const auto kernel = ks.forStep(std::min(std::fabs(step), dsp::StepKernels::kTop), false, 0.0);
	const int taps = kernel.taps;
	constexpr int phases = dsp::StepKernels::kPhases;   // the Good kernel's too (512)
	const double fl = std::floor(pos);
	const int64_t i = (int64_t)fl;
	const double fp = (pos - fl) * phases;
	int p = (int)fp;
	if (p >= phases)
		p = phases - 1;
	const float frac = (float)(fp - (double)p);
	const float *a = kernel.table + (size_t)p * (size_t)taps;
	const float *b = a + taps;
	const int64_t first = i - (taps / 2 - 1);
	alignas(16) float tl[64], tr[64];
	for (int j = 0; j < taps; j++)
		at(first + j, tl[j], tr[j]);
	if (taps == dsp::StepKernels::kWideTaps) {
		dsp::step_kernels_detail::blendDot2(a, b, frac, tl, tr, taps, l, r);
		return;
	}
	float s0, s1;
	dsp::resampler_detail::dot2(a, b, tl, taps, s0, s1);
	l = s0 + (s1 - s0) * frac;
	dsp::resampler_detail::dot2(a, b, tr, taps, s0, s1);
	r = s0 + (s1 - s0) * frac;
}

} // namespace bidoo
