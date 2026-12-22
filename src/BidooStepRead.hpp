#pragma once

// A band-limited stereo read of audio held whole (a loop, a sample) at a fractional position, for a head moving
// `step` source samples per output sample: bidoo-dsp's StepKernels (Resampler.h's Good kernel up to 1x, then the
// 64-tap kernels whose stop band starts at 0.5 / step, up to 2x; faster, the step-2 kernel stretched by step / 2, as
// Cantaire's ClipPlayer reads (32 step taps, its stop band at the output's Nyquist at any step). In place of a
// Hermite read, whose interpolation images fold back as aliases at any step and whose band is not limited above 1x
// (F-1068). at(i, l, r) gives the samples at integer index i (the caller's wrap or bounds). Call
// bidoo::dsp::StepKernels::shared() once off the audio thread first (the tables are built on the first call).

#include "dep/bidoo-dsp/bidoo/dsp/synth/StepKernels.h"
#include <cmath>
#include <cstdint>

namespace bidoo {

// The stretch stops at 8x (256 taps): faster reads fold a little above 8x instead of costing without bound
constexpr double kStepStretchMax = 8.0;

// How far stepRead2 reads on either side of pos at `step` (in source samples, rounded up)
inline int stepReach(double step) {
	const double s = std::min(std::fabs(step), kStepStretchMax);
	return s <= dsp::StepKernels::kTop ? dsp::StepKernels::kWideTaps / 2 + 1
	                                   : (int)std::ceil(0.5 * dsp::StepKernels::kWideTaps * s / dsp::StepKernels::kTop) + 1;
}

template <typename At>
inline void stepRead2(double pos, double step, At &&at, float &l, float &r) {
	const auto &ks = dsp::StepKernels::shared();
	const double s = std::min(std::fabs(step), kStepStretchMax);
	const auto kernel = ks.forStep(std::min(s, dsp::StepKernels::kTop), false, 0.0);
	const int taps = kernel.taps;
	constexpr int phases = dsp::StepKernels::kPhases;   // the Good kernel's too (512)
	if (s > dsp::StepKernels::kTop) {
		// the step-2 kernel h (stop band from a quarter of the source rate) stretched: h(t / k) / k with k = step / 2,
		// so its stop band starts at the output's Nyquist; read at the table's phases (it holds t = (j - centre) -
		// phase / phases)
		const int centre = taps / 2 - 1;
		const double scale = dsp::StepKernels::kTop / s;   // 1 / k
		const double reach = 0.5 * taps / scale;
		const int64_t lo = (int64_t)std::ceil(pos - reach), hi = (int64_t)std::floor(pos + reach);
		float sl = 0.f, sr = 0.f;
		for (int64_t n = lo; n <= hi; n++) {
			const double kf = (double)(n - pos) * scale + centre;
			const double kc = std::ceil(kf);
			const int ki = (int)kc;
			if (ki < 0 || ki >= taps)
				continue;
			const double fq = (kc - kf) * phases;
			int q = (int)fq;
			if (q >= phases)
				q = phases - 1;
			const float *t = kernel.table + (size_t)q * (size_t)taps + ki;
			const float w = t[0] + (t[taps] - t[0]) * (float)(fq - (double)q);
			float a, b;
			at(n, a, b);
			sl += w * a;
			sr += w * b;
		}
		l = sl * (float)scale;
		r = sr * (float)scale;
		return;
	}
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
