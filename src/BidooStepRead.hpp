#pragma once

// A band-limited stereo read of audio held whole (a loop, a sample) at a fractional position, for a head moving
// `step` source samples per output sample: bidoo-dsp's StepKernels (pitchDown() below 0.9x, whose stop band starts
// at 0.5 of the source rate, F-2012; Resampler.h's Good kernel from there to 1x, then the 64-tap kernels whose stop
// band starts at 0.5 / step, up to 2x; faster, the step-2 kernel stretched by step / 2, as Cantaire's ClipPlayer
// reads (32 step taps, its stop band at the output's Nyquist at any step). In place of a Hermite read, whose
// interpolation images fold back as aliases at any step and whose band is not limited above 1x (F-1068). at(i, l, r)
// gives the samples at integer index i (the caller's wrap or bounds). Call bidoo::dsp::StepKernels::shared() once off
// the audio thread first (the tables are built on the first call).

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
	constexpr int phases = dsp::StepKernels::kPhases;   // the Good kernel's too (512)
	if (s > dsp::StepKernels::kTop) {
		const auto kernel = ks.forStep(dsp::StepKernels::kTop, false, 0.0);
		const int taps = kernel.taps;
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
	// Slower than 0.9x, pitchDown(): the plain kernel's transition, centred on 0.5, lets the images of the top of the
	// band through about 12 dB down (F-2012, as HistoryTap's slow heads: F-1978). Over the 2 % under 0.9x it blends
	// into the Good kernel, so a step that wobbles there (a pulse clock's tempo moves by a few in 10^4 from one pulse
	// to the next) moves the blend by as much, where a switch changed the top of the band by several dB at each
	// pulse. Up to 1.001x the Good kernel still: at the tempo a loop was captured at, a clock's rounding lands the
	// step either side of 1, and the first 64-tap band, cut from 0.43, took the top of the band off or not.
	constexpr double kBlend = 0.02, kOneOver = 1e-3;
	const double sk = s <= 1.0 + kOneOver ? std::min(s, 1.0) : s;
	const double good = sk >= dsp::StepKernels::kDownBelow ? 1.0 : (sk - (dsp::StepKernels::kDownBelow - kBlend)) / kBlend;
	const auto kernel = good >= 1.0 ? ks.forStep(sk, false, 0.0) : ks.pitchDown();
	const bool blend = good > 0.0 && good < 1.0;
	const int taps = kernel.taps;
	const double fl = std::floor(pos);
	const int64_t i = (int64_t)fl;
	const double fp = (pos - fl) * phases;
	int p = (int)fp;
	if (p >= phases)
		p = phases - 1;
	const float frac = (float)(fp - (double)p);
	const int64_t first = i - (taps / 2 - 1);
	alignas(16) float tl[64], tr[64];
	for (int j = 0; j < taps; j++)
		at(first + j, tl[j], tr[j]);
	// the 32-tap Good kernel at the taps' middle 32 (its centre is the same sample)
	auto dot32 = [&](const float *tab, const float *xl, const float *xr, float &ol, float &orr) {
		const float *a = tab + (size_t)p * 32, *b = a + 32;
		float s0, s1;
		dsp::resampler_detail::dot2(a, b, xl, 32, s0, s1);
		ol = s0 + (s1 - s0) * frac;
		dsp::resampler_detail::dot2(a, b, xr, 32, s0, s1);
		orr = s0 + (s1 - s0) * frac;
	};
	if (taps != dsp::StepKernels::kWideTaps) {
		dot32(kernel.table, tl, tr, l, r);
		return;
	}
	const float *a = kernel.table + (size_t)p * (size_t)taps;
	dsp::step_kernels_detail::blendDot2(a, a + taps, frac, tl, tr, taps, l, r);
	if (blend) {
		constexpr int half = dsp::StepKernels::kWideTaps / 2 - 16;
		float gl, gr;
		dot32(ks.forStep(1.0, false, 0.0).table, tl + half, tr + half, gl, gr);
		l += (gl - l) * (float)good;
		r += (gr - r) * (float)good;
	}
}

} // namespace bidoo
