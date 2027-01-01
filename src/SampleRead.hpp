#pragma once
#include <algorithm>
#include <array>
#include <cmath>
#include <vector>

#include "dep/bidoo-dsp/bidoo/dsp/core/IsFinite.h"
#include "dep/bidoo-dsp/bidoo/dsp/synth/StepKernels.h"

// Sample reading shared by the sample players (POUPRE, MAGMA, OAI, OUAIVE,
// CANARD, SPORE, EDSAROS, and FREIN's tape): band-limited kernels at every
// speed, as bidoo-dsp's readers: Resampler.h's Good kernel (32 taps) from 0.9x
// to 1x, 64-tap kernels below 0.9x and over 1x, read over 2x from half-band
// copies of the sample at 1/2, 1/4... of its rate (Hermite let the images of
// the top of the band through, at -11 to -25 dB under 1x, up to -1 dB over),
// and a declicker (a fade-in of the play head plus a short fading copy of the
// old head).
//
// Data is interleaved, C channels per frame (mono: C = 1; dsp::Frame<2>
// vectors: C = 2, two packed floats per frame).

namespace sampleread {

// 4-point Hermite (Catmull-Rom), t in [0, 1) between p1 and p2.
inline float hermite(float p0, float p1, float p2, float p3, float t) {
	float c1 = 0.5f * (p2 - p0);
	float c2 = p0 - 2.5f * p1 + 2.f * p2 - 0.5f * p3;
	float c3 = 0.5f * (p3 - p0) + 1.5f * (p1 - p2);
	return ((c3 * t + c2) * t + c1) * t + p1;
}

// Reads from 0.9x to 1x go through Resampler.h's Good kernel (32 taps, 512
// phases, Kaiser 90 dB, flat to 0.41 of the sample's rate, stop band from
// 0.59), as bidoo-dsp's HistoryTap and SampleResampler do (F-2151): the images
// of the flat band are 90 dB down, where Hermite's were 11 to 25 dB down. A
// read on a whole frame is that frame. Reads slower than SLOW_BELOW go through
// the pitchDown kernel (64 taps, 512 phases, Kaiser 90 dB, stop band from 0.5),
// as cOPIA's do (F-2012). Over the SLOW_BLEND below SLOW_BELOW it fades into
// the Good kernel on the same frames (both are centred on the read), so a
// moving speed does not jump at 0.9x. Tap j of the slow read is frame
// floor(pos) - SLOW_BEFORE + j, of the Good read floor(pos) - GOOD_BEFORE + j.
constexpr float SLOW_BELOW = 0.9f, SLOW_BLEND = 0.02f;
constexpr int SLOW_TAPS = 64, SLOW_BEFORE = SLOW_TAPS / 2 - 1, SLOW_AFTER = SLOW_TAPS / 2;
constexpr int GOOD_TAPS = 32, GOOD_BEFORE = GOOD_TAPS / 2 - 1, GOOD_AFTER = GOOD_TAPS / 2;
constexpr int GOOD_AT = SLOW_BEFORE - GOOD_BEFORE;  // where the Good read's frames start in the slow read's
static_assert(bidoo::dsp::StepKernels::kWideTaps == SLOW_TAPS, "pitchDown() is 64 taps");

inline const bidoo::dsp::ResampleKernel &goodKernel() {
	return bidoo::dsp::ResampleKernel::shared(bidoo::dsp::ResampleQuality::Good);
}

struct HalfBand;
inline const HalfBand &halfBand();

// The kernels and the half-band are built on their first use (about 1.8 MB):
// each module that reads slower or faster than 1x calls this off the audio
// thread, in its constructor.
inline void prepareSlowReads() {
	bidoo::dsp::StepKernels::shared();
	halfBand();
}

// How much of the kernel a read at |speed| takes: 1 under 0.88x, 0 from 0.9x.
inline float slowWeight(float absSpeed) {
	return std::min(1.f, std::max(0.f, (SLOW_BELOW - absSpeed) / SLOW_BLEND));
}

// a . x over n floats (n a multiple of 8), a blended towards b by frac: the
// mono blendDot2.
inline float slowBlendDot1(const float *a, const float *b, float frac, const float *x, int n) {
#if defined(__SSE2__) || defined(_M_X64) || (defined(_M_IX86_FP) && _M_IX86_FP >= 2)
	const __m128 f = _mm_set1_ps(frac);
	__m128 x0 = _mm_setzero_ps(), x1 = _mm_setzero_ps();
	for (int k = 0; k < n; k += 8) {
		const __m128 a0 = _mm_loadu_ps(a + k), a1 = _mm_loadu_ps(a + k + 4);
		const __m128 c0 = _mm_add_ps(a0, _mm_mul_ps(_mm_sub_ps(_mm_loadu_ps(b + k), a0), f));
		const __m128 c1 = _mm_add_ps(a1, _mm_mul_ps(_mm_sub_ps(_mm_loadu_ps(b + k + 4), a1), f));
		x0 = _mm_add_ps(x0, _mm_mul_ps(c0, _mm_loadu_ps(x + k)));
		x1 = _mm_add_ps(x1, _mm_mul_ps(c1, _mm_loadu_ps(x + k + 4)));
	}
	__m128 t = _mm_add_ps(x0, x1);
	t = _mm_add_ps(t, _mm_movehl_ps(t, t));
	t = _mm_add_ss(t, _mm_shuffle_ps(t, t, 1));
	return _mm_cvtss_f32(t);
#elif defined(__ARM_NEON) || defined(__aarch64__) || defined(_M_ARM64)
	const float32x4_t f = vdupq_n_f32(frac);
	float32x4_t x0 = vdupq_n_f32(0.f), x1 = x0;
	for (int k = 0; k < n; k += 8) {
		const float32x4_t a0 = vld1q_f32(a + k), a1 = vld1q_f32(a + k + 4);
		const float32x4_t c0 = vaddq_f32(a0, vmulq_f32(vsubq_f32(vld1q_f32(b + k), a0), f));
		const float32x4_t c1 = vaddq_f32(a1, vmulq_f32(vsubq_f32(vld1q_f32(b + k + 4), a1), f));
		x0 = vaddq_f32(x0, vmulq_f32(c0, vld1q_f32(x + k)));
		x1 = vaddq_f32(x1, vmulq_f32(c1, vld1q_f32(x + k + 4)));
	}
	const float32x4_t t = vaddq_f32(x0, x1);
	const float32x2_t h = vadd_f32(vget_low_f32(t), vget_high_f32(t));
	return vget_lane_f32(vpadd_f32(h, h), 0);
#else
	float s0 = 0.f, s1 = 0.f, s2 = 0.f, s3 = 0.f;
	for (int k = 0; k < n; k += 4) {
		s0 += (a[k] + (b[k] - a[k]) * frac) * x[k];
		s1 += (a[k + 1] + (b[k + 1] - a[k + 1]) * frac) * x[k + 1];
		s2 += (a[k + 2] + (b[k + 2] - a[k + 2]) * frac) * x[k + 2];
		s3 += (a[k + 3] + (b[k + 3] - a[k + 3]) * frac) * x[k + 3];
	}
	return (s0 + s2) + (s1 + s3);
#endif
}

// The stereo one on interleaved frames (x: L0 R0 L1 R1 ...): the same blended
// kernel, each coefficient paired for both channels, so no copy is needed.
inline void slowBlendDotI2(const float *a, const float *b, float frac, const float *x, int n, float &sl, float &sr) {
#if defined(__SSE2__) || defined(_M_X64) || (defined(_M_IX86_FP) && _M_IX86_FP >= 2)
	const __m128 f = _mm_set1_ps(frac);
	__m128 s0 = _mm_setzero_ps(), s1 = _mm_setzero_ps(), s2 = _mm_setzero_ps(), s3 = _mm_setzero_ps();
	for (int k = 0; k < n; k += 8) {
		const __m128 a0 = _mm_loadu_ps(a + k), a1 = _mm_loadu_ps(a + k + 4);
		const __m128 c0 = _mm_add_ps(a0, _mm_mul_ps(_mm_sub_ps(_mm_loadu_ps(b + k), a0), f));
		const __m128 c1 = _mm_add_ps(a1, _mm_mul_ps(_mm_sub_ps(_mm_loadu_ps(b + k + 4), a1), f));
		const float *p = x + 2 * k;
		s0 = _mm_add_ps(s0, _mm_mul_ps(_mm_unpacklo_ps(c0, c0), _mm_loadu_ps(p)));
		s1 = _mm_add_ps(s1, _mm_mul_ps(_mm_unpackhi_ps(c0, c0), _mm_loadu_ps(p + 4)));
		s2 = _mm_add_ps(s2, _mm_mul_ps(_mm_unpacklo_ps(c1, c1), _mm_loadu_ps(p + 8)));
		s3 = _mm_add_ps(s3, _mm_mul_ps(_mm_unpackhi_ps(c1, c1), _mm_loadu_ps(p + 12)));
	}
	__m128 t = _mm_add_ps(_mm_add_ps(s0, s1), _mm_add_ps(s2, s3));  // L R L R
	t = _mm_add_ps(t, _mm_movehl_ps(t, t));
	sl = _mm_cvtss_f32(t);
	sr = _mm_cvtss_f32(_mm_shuffle_ps(t, t, 1));
#elif defined(__ARM_NEON) || defined(__aarch64__) || defined(_M_ARM64)
	const float32x4_t f = vdupq_n_f32(frac);
	float32x4_t s0 = vdupq_n_f32(0.f), s1 = s0, s2 = s0, s3 = s0;
	for (int k = 0; k < n; k += 8) {
		const float32x4_t a0 = vld1q_f32(a + k), a1 = vld1q_f32(a + k + 4);
		const float32x4_t c0 = vaddq_f32(a0, vmulq_f32(vsubq_f32(vld1q_f32(b + k), a0), f));
		const float32x4_t c1 = vaddq_f32(a1, vmulq_f32(vsubq_f32(vld1q_f32(b + k + 4), a1), f));
		const float32x4x2_t z0 = vzipq_f32(c0, c0), z1 = vzipq_f32(c1, c1);
		const float *p = x + 2 * k;
		s0 = vaddq_f32(s0, vmulq_f32(z0.val[0], vld1q_f32(p)));
		s1 = vaddq_f32(s1, vmulq_f32(z0.val[1], vld1q_f32(p + 4)));
		s2 = vaddq_f32(s2, vmulq_f32(z1.val[0], vld1q_f32(p + 8)));
		s3 = vaddq_f32(s3, vmulq_f32(z1.val[1], vld1q_f32(p + 12)));
	}
	const float32x4_t t = vaddq_f32(vaddq_f32(s0, s1), vaddq_f32(s2, s3));
	const float32x2_t h = vadd_f32(vget_low_f32(t), vget_high_f32(t));
	sl = vget_lane_f32(h, 0);
	sr = vget_lane_f32(h, 1);
#else
	float l0 = 0.f, l1 = 0.f, r0 = 0.f, r1 = 0.f;
	for (int k = 0; k < n; k += 2) {
		const float c0 = a[k] + (b[k] - a[k]) * frac, c1 = a[k + 1] + (b[k + 1] - a[k + 1]) * frac;
		l0 += c0 * x[2 * k];
		r0 += c0 * x[2 * k + 1];
		l1 += c1 * x[2 * k + 2];
		r1 += c1 * x[2 * k + 3];
	}
	sl = l0 + l1;
	sr = r0 + r1;
#endif
}

// A read of `taps` contiguous frames of C interleaved channels through `table`
// (phases + 1 phases of `taps`, ResampleKernel's layout, phase p at p / phases
// of a frame); t: pos - floor(pos).
template <int C>
inline void tableDot(const float *table, int taps, int phases, const float *x, double t, float *out) {
	static_assert(C == 1 || C == 2, "mono or stereo");
	const double fp = t * (double)phases;
	int p = (int)fp;
	p = std::min(std::max(p, 0), phases - 1);
	const float frac = (float)(fp - (double)p);
	const float *a = table + (size_t)p * taps;
	if (C == 2)
		slowBlendDotI2(a, a + taps, frac, x, taps, out[0], out[C - 1]);
	else
		out[0] = slowBlendDot1(a, a + taps, frac, x, taps);
}

// The Good read from GOOD_TAPS frames (frame j is floor(pos) - GOOD_BEFORE +
// j); on a whole frame (t = 0), that frame, bit for bit.
template <int C>
inline void goodDot(const float *x, double t, float *out) {
	if (t == 0.0) {
		for (int c = 0; c < C; c++)
			out[c] = x[GOOD_BEFORE * C + c];
		return;
	}
	const bidoo::dsp::ResampleKernel &g = goodKernel();
	tableDot<C>(g.phase(0), GOOD_TAPS, g.phases(), x, t, out);
}

// A kernel read from SLOW_TAPS contiguous frames (frame j is floor(pos) -
// SLOW_BEFORE + j) through `table` (one of StepKernels' 64-tap tables, 512
// phases and one more); w: how much of the kernel, against the Good read on
// the same frames (none at 0: the Good read alone).
template <int C>
inline void kernelDot(const float *table, const float *x, double t, float w, float *out) {
	const int phases = bidoo::dsp::StepKernels::shared().phases();
	if (!(w < 1.f)) {
		tableDot<C>(table, SLOW_TAPS, phases, x, t, out);
		return;
	}
	float g[C];
	goodDot<C>(x + GOOD_AT * C, t, g);
	if (w <= 0.f) {
		for (int c = 0; c < C; c++)
			out[c] = g[c];
		return;
	}
	tableDot<C>(table, SLOW_TAPS, phases, x, t, out);
	for (int c = 0; c < C; c++)
		out[c] = g[c] + (out[c] - g[c]) * w;
}

// The slow read (pitchDown()); w: slowWeight().
template <int C>
inline void slowDot(const float *x, double t, float w, float *out) {
	kernelDot<C>(bidoo::dsp::StepKernels::shared().pitchDown().table, x, t, w, out);
}

// TAPS frames of d (n frames, n > 0) from frame i - BEFORE on: in place, or
// copied to buf with the indices clamped to the buffer.
template <int C, int TAPS, int BEFORE>
inline const float *framesAt(const float *d, int n, int i, float *buf) {
	const int first = i - BEFORE;
	if (first >= 0 && first + TAPS <= n)
		return d + (size_t)first * C;
	const int last = n - 1;
	for (int j = 0; j < TAPS; j++) {
		const int k = std::min(std::max(first + j, 0), last);
		for (int c = 0; c < C; c++)
			buf[j * C + c] = d[(size_t)k * C + c];
	}
	return buf;
}

// pos kept within SLOW_TAPS frames of d's ends (n frames): past them every tap
// clamps to an end anyway, and a NaN, an infinity or a position out of int's
// range reads an end, inside the buffer.
inline double withinReach(double pos, int n) {
	constexpr double reach = SLOW_TAPS;
	return pos > -reach ? (pos < n + reach ? pos : n + reach) : -reach;
}

// A kernel read at a fractional frame of d (n frames), indices clamped.
template <int C>
inline void kernelAt(const float *table, const float *d, int n, double pos, float w, float *out) {
	if (n <= 0) {
		for (int c = 0; c < C; c++)
			out[c] = 0.f;
		return;
	}
	pos = withinReach(pos, n);
	const double fl = std::floor(pos);
	alignas(16) float buf[SLOW_TAPS * C];
	kernelDot<C>(table, framesAt<C, SLOW_TAPS, SLOW_BEFORE>(d, n, (int)fl, buf), pos - fl, w, out);
}

// The Good read at a fractional frame, indices clamped.
template <int C>
inline void goodAt(const float *d, int n, double pos, float *out) {
	if (n <= 0) {
		for (int c = 0; c < C; c++)
			out[c] = 0.f;
		return;
	}
	pos = withinReach(pos, n);
	const double fl = std::floor(pos);
	alignas(16) float buf[GOOD_TAPS * C];
	goodDot<C>(framesAt<C, GOOD_TAPS, GOOD_BEFORE>(d, n, (int)fl, buf), pos - fl, out);
}

// A read slower than SLOW_BELOW at a fractional frame.
template <int C>
inline void slowAt(const float *d, int n, double pos, float absSpeed, float *out) {
	kernelAt<C>(bidoo::dsp::StepKernels::shared().pitchDown().table, d, n, pos, slowWeight(absSpeed), out);
}

// Reads faster than 1x go through bidoo-dsp's pitch-up kernels, as cOPIA's
// SampleResampler's do (F-2154): the same 64 taps and 512 phases, a table per
// semitone of step from 1 to 2 (stop band from 0.5 / step), read from the
// level where the step is at most 2: the sample itself up to 2x, its half-rate
// copy up to 4x, and so on. Over FAST_BLEND above 1x the kernel fades in from
// the Good read on the same frames, so a speed moving across 1x does not jump. Over the
// last semitone under 2x (4x, 8x...) the read fades into the next level, whose
// kernel cuts the top of the band lower (from 0.32 to 0.41 of the output rate
// it passes less): a speed moving across an octave does not jump either.
constexpr float FAST_BLEND = 0.02f;
constexpr double LEVEL_FADE = 0.9438743126816935;  // 2^(-1/12): the fade starts a semitone under the level's top

// The half-band that builds each level from the one above: MipChain's for the
// Good kernel (Resampler.h: transition 0.09 of the rate, 90 dB, 67 taps of
// which 35 are not zero), so a level is clean up to StepKernels::levelStop()
// (0.41) of its rate, where the kernels that read a level start their stop band.
constexpr int HB_HALF = 33, HB_PAIRS = (HB_HALF + 1) / 2;
struct HalfBand {
	int half = 0;              // the design's half length: HB_HALF
	float centre = 0.5f;
	float odd[HB_PAIRS] = {};  // the taps at +-(2j + 1)
};

// Built on its first use, off the audio thread (prepareSlowReads, Mip::build, LiveMip::resize).
inline const HalfBand &halfBand() {
	static const HalfBand hb = [] {
		namespace bd = bidoo::dsp;
		const auto &g = bd::ResampleKernel::shared(bd::ResampleQuality::Good);
		const auto h = bd::fir::halfBand(bd::StepKernels::halfBandWidth(g), g.stopbandDb());
		HalfBand b;
		b.half = ((int)h.size() - 1) / 2;
		b.centre = (float)h[(size_t)b.half];
		for (int j = 0; j < HB_PAIRS && b.half + 2 * j + 1 < (int)h.size(); j++)
			b.odd[j] = (float)h[(size_t)(b.half + 2 * j + 1)];
		return b;
	}();
	return hb;
}

// Off the audio thread: the half-band of `in` (n frames) at its even frames,
// so out holds the (n + 1) / 2 frames of the next level. The frames past
// either end repeat the end one (a constant stays constant up to the ends, as
// the clamped reads of the level do), and a NaN or infinite one counts as 0
// (it would spread to every level).
template <int C>
inline void decimate(const float *in, int n, std::vector<float> &out) {
	const HalfBand &h = halfBand();
	const int m = (n + 1) / 2, last = n - 1;
	out.assign((size_t)m * C, 0.f);
	auto at = [&](int i, int c) {
		const float v = in[(size_t)std::min(std::max(i, 0), last) * C + c];
		return bidoo::dsp::isFiniteFast(v) ? v : 0.f;
	};
	for (int u = 0; u < m; u++) {
		const int i = 2 * u;
		for (int c = 0; c < C; c++) {
			float acc = h.centre * at(i, c);
			for (int j = 0; j < HB_PAIRS; j++)
				acc += h.odd[j] * (at(i - 2 * j - 1, c) + at(i + 2 * j + 1, c));
			out[(size_t)u * C + c] = acc;
		}
	}
}

// Band-limited copies of a sample, for reading it faster than 2x: level k
// holds the sample at 1/2^k of its rate, clean up to 0.41 of that rate, so
// the kernel read with a step of 1 to 2 on it is clean. About 0.94 times the
// sample's memory on top of it.
template <int C>
struct Mip {
	static constexpr int LEVELS = 4;  // up to 4x, 8x, 16x, 32x
	// Longer samples (about 5.8 min at 48 kHz) get no copies, to keep the
	// memory sane: over 2x they alias.
	static constexpr int MAX_FRAMES = 1 << 24;
	std::vector<float> lv[LEVELS];    // lv[k - 1]: level k
	int n[LEVELS] = {};
	int count = 0;                    // the levels built

	void clear() {
		for (int k = 0; k < LEVELS; k++) {
			std::vector<float>().swap(lv[k]);
			n[k] = 0;
		}
		count = 0;
	}

	// Off the audio thread (it allocates: a std::bad_alloc is the caller's).
	void build(const float *src, int frames, int levels = LEVELS, int maxFrames = MAX_FRAMES) {
		clear();
		if (frames < 2 || frames > maxFrames)
			return;
		const float *in = src;
		int m = frames;
		for (int k = 0; k < std::min(levels, LEVELS) && m >= 2; k++) {
			decimate<C>(in, m, lv[k]);
			n[k] = (int)(lv[k].size() / C);
			count = k + 1;
			in = lv[k].data();
			m = n[k];
		}
	}

	size_t bytes() const {
		size_t b = 0;
		for (int k = 0; k < LEVELS; k++)
			b += lv[k].capacity() * sizeof(float);
		return b;
	}
};

// What a read at |speed| over 1x takes, worked out again only when the speed
// or the levels at hand change. Kept by the reader (a voice, a declick tail):
// a View made afresh each sample would work it out on every read.
struct OctaveCache {
	float speed = -1.f;
	int levels = -1;               // the levels at hand when it was worked out
	int level = 0;                 // the level read (0: the sample itself)
	double scale = 1.0;            // 1 / 2^level
	const float *table = nullptr;  // the kernel
	float w = 1.f;                 // the kernel against the Good read
	const float *next = nullptr;   // in the fade into the next level (level + 1 at half the step): its kernel
	float mix = 0.f;               // and how much of it

	void update(float absSpeed, int avail) {
		if (absSpeed == speed && avail == levels)
			return;
		using bidoo::dsp::StepKernels;
		speed = absSpeed;
		levels = avail;
		double step = absSpeed;
		level = 0;
		while (step >= StepKernels::kTop && level < avail) {   // at the top itself the fade below is all the next level
			step *= 0.5;
			level++;
		}
		// past the last level the 2x table: the top aliases
		scale = 1.0 / (double)(1 << level);
		table = StepKernels::shared().forStep(step, level > 0, StepKernels::levelStop()).table;
		w = level > 0 ? 1.f : std::min(1.f, (absSpeed - 1.f) / FAST_BLEND);
		const double lo = StepKernels::kTop * LEVEL_FADE;
		if (level < avail && step > lo) {
			next = StepKernels::shared().forStep(step * 0.5, true, StepKernels::levelStop()).table;
			mix = (float)((step - lo) / (StepKernels::kTop - lo));
		} else {
			next = nullptr;
			mix = 0.f;
		}
	}
};

// The same reads for a live signal kept in a ring buffer (SPORE, up to 4x):
// level 1 is written one input frame in two as the input comes, in a ring of
// its own, half the input's.
struct LiveMip {
	// How old a read must be: from level 1 at pos it takes the level's frames
	// up to pos / 2 + SLOW_AFTER, and frame u is written HB_HALF frames after
	// input frame 2u.
	static constexpr int LATENCY = 2 * SLOW_AFTER + HB_HALF + 4;
	std::vector<float> lv;    // level 1: frame u (input frame 2u) at u & mask
	long long mask = 0;
	HalfBand hb;
	mutable OctaveCache oc;   // SPORE's grains share one speed

	// n: a power of two, the size of the input ring.
	void resize(long long n) {
		hb = halfBand();
		lv.assign((size_t)(n / 2), 0.f);
		mask = n / 2 - 1;
	}

	// The input ring `x` (mask xm) was just written at frame `now`.
	void push(const float *x, long long xm, long long now) {
		const long long t = now - HB_HALF;
		if (t & 1)
			return;
		float acc = hb.centre * x[t & xm];
		for (int j = 0; j < HB_PAIRS; j++) {
			const long long d = 2 * j + 1;
			acc += hb.odd[j] * (x[(t - d) & xm] + x[(t + d) & xm]);
		}
		lv[(size_t)((t >> 1) & mask)] = acc;
	}

	// TAPS frames of a ring from frame i - BEFORE on: in place, or copied to
	// buf across the wrap.
	template <int TAPS, int BEFORE>
	static const float *ringFrames(const float *d, long long m, long long i, float *buf) {
		const long long s = (i - BEFORE) & m;
		if (s + TAPS <= m + 1)
			return d + s;
		const int k1 = (int)(m + 1 - s);
		std::copy(d + s, d + m + 1, buf);
		std::copy(d, d + (TAPS - k1), buf + k1);
		return buf;
	}

	// A kernel read from a ring at `pos` of its frames: its SLOW_BEFORE older
	// frames must not be overwritten yet, its SLOW_AFTER newer ones written.
	static float kernelRing(const float *table, const float *d, long long m, double pos, float w) {
		const double fl = std::floor(pos);
		alignas(16) float buf[SLOW_TAPS];
		float out;
		kernelDot<1>(table, ringFrames<SLOW_TAPS, SLOW_BEFORE>(d, m, (long long)fl, buf), pos - fl, w, &out);
		return out;
	}

	static float goodRing(const float *d, long long m, double pos) {
		const double fl = std::floor(pos);
		alignas(16) float buf[GOOD_TAPS];
		float out;
		goodDot<1>(ringFrames<GOOD_TAPS, GOOD_BEFORE>(d, m, (long long)fl, buf), pos - fl, &out);
		return out;
	}

	static float slowRing(const float *d, long long m, double pos, float absSpeed) {
		return kernelRing(bidoo::dsp::StepKernels::shared().pitchDown().table, d, m, pos, slowWeight(absSpeed));
	}

	// Frame `pos` of the input (ring x, mask xm) read at |speed|, at least
	// LATENCY frames old. Over 4x the top aliases.
	float read(const float *x, long long xm, double pos, float absSpeed) const {
		if (absSpeed < SLOW_BELOW)
			return slowRing(x, xm, pos, absSpeed);
		if (!(absSpeed > 1.f))
			return goodRing(x, xm, pos);
		oc.update(absSpeed, 1);
		if (oc.level > 0)
			return kernelRing(oc.table, lv.data(), mask, pos * 0.5, 1.f);
		const float out = kernelRing(oc.table, x, xm, pos, oc.w);
		if (!oc.next)
			return out;
		return out + (kernelRing(oc.next, lv.data(), mask, pos * 0.5, 1.f) - out) * oc.mix;
	}
};

// Read at frame `pos` (of the full-rate sample) playing at |speed|: the slow
// kernel under 0.9x, the Good kernel on the full-rate data from 0.9x to 1x,
// the pitch-up kernels over 1x (on the levels of `mip`; without one, on the
// sample alone, clean up to 2x).
template <int C>
inline void readAA(const float *d0, int n0, const Mip<C> *mip, double pos, float absSpeed, OctaveCache &oc, float *out) {
	if (absSpeed < SLOW_BELOW) {
		slowAt<C>(d0, n0, pos, absSpeed, out);
		return;
	}
	if (!(absSpeed > 1.f)) {
		goodAt<C>(d0, n0, pos, out);
		return;
	}
	oc.update(absSpeed, mip ? mip->count : 0);
	if (oc.level == 0)
		kernelAt<C>(oc.table, d0, n0, pos, oc.w, out);
	else
		kernelAt<C>(oc.table, mip->lv[oc.level - 1].data(), mip->n[oc.level - 1], pos * oc.scale, 1.f, out);
	if (oc.next) {   // the fade into the next level (there is one: oc.level < mip->count)
		float o2[C];
		kernelAt<C>(oc.next, mip->lv[oc.level].data(), mip->n[oc.level], pos * oc.scale * 0.5, 1.f, o2);
		for (int c = 0; c < C; c++)
			out[c] += (o2[c] - out[c]) * oc.mix;
	}
}

// A view of a sample to read: full-rate data plus its mip copies (or none).
template <int C>
struct View {
	const float *d = nullptr;
	int n = 0;
	const Mip<C> *mip = nullptr;
	mutable OctaveCache oc;   // for a View its reader keeps

	View() = default;
	View(const float *d_, int n_, const Mip<C> *mip_) : d(d_), n(n_), mip(mip_) {}

	void read(double pos, float absSpeed, float *out) const {
		readAA<C>(d, n, mip, pos, absSpeed, oc, out);
	}

	// the same read, with the reader's own cache (a View made afresh each sample)
	void read(double pos, float absSpeed, float *out, OctaveCache &c) const {
		readAA<C>(d, n, mip, pos, absSpeed, c, out);
	}
};

// Declick length: 2 ms, at least 16 samples.
inline int declickLength(float sampleRate) {
	return std::max(16, (int)(0.002f * sampleRate));
}

// The declicker of one play head. On a jump or a restart the old head goes
// on as a tail that fades out while the new one fades in; on a stop only the
// tail plays.
template <int C>
struct Declick {
	float in = 1.f, inStep = 0.f;  // fade-in of the main head
	double tPos = 0.0;
	float tSpeed = 0.f, tGain = 0.f;
	int tLeft = 0, tLen = 1;
	OctaveCache oct;   // the tail's log2 of its speed

	void reset() {
		in = 1.f;
		inStep = 0.f;
		tLeft = 0;
	}

	// The main head starts again (from silence, or after a jump).
	void fadeIn(int len) {
		in = 0.f;
		inStep = 1.f / (float)std::max(len, 1);
	}

	// The old head at `pos`, moving `speed` frames per sample at `gain`, fades
	// out over `len` samples. A tail already playing is replaced.
	void tail(double pos, float speed, float gain, int len) {
		if (gain == 0.f)
			return;
		tPos = pos;
		tSpeed = speed;
		tGain = gain;
		tLen = std::max(len, 1);
		tLeft = tLen;
	}

	// The gain of the main head for this sample.
	float nextIn() {
		float g = in;
		if (in < 1.f) {
			in += inStep;
			if (in > 1.f)
				in = 1.f;
		}
		return g;
	}

	bool tailActive() const {
		return tLeft > 0;
	}

	// Adds this sample of the tail to acc.
	void addTail(const View<C> &v, float *acc) {
		if (tLeft <= 0)
			return;
		float o[C];
		v.read(tPos, std::fabs(tSpeed), o, oct);
		float g = tGain * (float)tLeft / (float)tLen;
		for (int c = 0; c < C; c++)
			acc[c] += o[c] * g;
		tPos += tSpeed;
		tLeft--;
	}
};

}  // namespace sampleread
