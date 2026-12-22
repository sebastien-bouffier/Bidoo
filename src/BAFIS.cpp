#include "plugin.hpp"
#include "BidooComponents.hpp"
#include "Svf.hpp"
#include "dep/bidoo-dsp/bidoo/dsp/shaping/TanhPade.h"
#include "dep/bidoo-dsp/bidoo/dsp/core/Trig.h"
#include "dep/bidoo-dsp/bidoo/dsp/oversampling/IirHalfBand.h"
#include <cstring>

// Four bands split at three Linkwitz-Riley crossovers (24 dB/oct), each band
// distorted before or after its filters. The bands are built so they add up
// flat: band 1 is LP(f1) then allpasses at f2 and f3, band 2 HP(f1) LP(f2)
// then an allpass at f3, band 3 HP(f1) HP(f2) LP(f3), band 4 HP(f1) HP(f2)
// HP(f3), every LP / HP a pair of Butterworth stages. A band's resonance
// raises the Q of the second stage at its own edges: at its minimum the bands
// sum flat.
//
// The channels run four at a time, one per lane of a float_4 (the filters, the
// halfbands and the shapers): each lane does the arithmetic the one-channel
// code did. The glides, ducks and switches stay per channel.

using simd::float_4;
#define BAFIS_INLINE inline __attribute__((always_inline))

// coefficients of a TPT state-variable stage (T: float, or float_4 for four channels, one per lane)
template <typename T>
struct BafisSvfCoefT {
	T g = 0.f, r2g = 1.f, h = 1.f, fourR = 2.828427f;
	void set(float gain, float q) {
		float R = 0.5f / q;
		g = gain;
		r2g = 2.f * R + g;
		h = 1.f / (1.f + 2.f * R * g + g * g);
		fourR = 4.f * R;
	}
	void setLane(int l, const BafisSvfCoefT<float> &c) {
		g[l] = c.g;
		r2g[l] = c.r2g;
		h[l] = c.h;
		fourR[l] = c.fourR;
	}
};
using BafisSvfCoef = BafisSvfCoefT<float>;
using BafisSvfCoef4 = BafisSvfCoefT<float_4>;

// one stage's state
template <typename T>
struct BafisSvfT {
	T m1 = 0.f, m2 = 0.f;
	BAFIS_INLINE T lp(T x, const BafisSvfCoefT<T> &c) {
		T hp = (x - c.r2g * m1 - m2) * c.h;
		T bp = c.g * hp + m1;
		T lo = c.g * bp + m2;
		m1 = c.g * hp + bp;
		m2 = c.g * bp + lo;
		return lo;
	}
	BAFIS_INLINE T hp(T x, const BafisSvfCoefT<T> &c) {
		T hi = (x - c.r2g * m1 - m2) * c.h;
		T bp = c.g * hi + m1;
		T lo = c.g * bp + m2;
		m1 = c.g * hi + bp;
		m2 = c.g * bp + lo;
		return hi;
	}
	// allpass: lp + hp - 2R bp = x - 4R bp
	BAFIS_INLINE T ap(T x, const BafisSvfCoefT<T> &c) {
		T hi = (x - c.r2g * m1 - m2) * c.h;
		T bp = c.g * hi + m1;
		T lo = c.g * bp + m2;
		m1 = c.g * hi + bp;
		m2 = c.g * bp + lo;
		return x - c.fourR * bp;
	}
	void clearLane(int l) {
		m1[l] = 0.f;
		m2[l] = 0.f;
	}
};
using BafisSvf = BafisSvfT<float>;
using BafisSvf4 = BafisSvfT<float_4>;

// The distortions, at four times the rate (bidoo-dsp's two polyphase IIR halfband
// stages each way): the harmonics up to 3.5 x Nyquist are filtered out instead of
// folding back (2x was not enough for sin(10 x), F-1065: -17 dB of aliasing). Past
// a drive of about 2, tanh, sin and the hard clip also use first-order antiderivative
// anti-aliasing (ADAA) at that rate, which takes the rest of the folding down
// by another 10-15 dB (blended in between, as ADAA's two-sample average would
// otherwise dull the top of a clean band). The drive knob
// (1 to 10) sets d from 0.1 (near linear) to 10, and each curve is scaled so a
// full-scale input (5 V) still reaches full scale: tanh(d x) / tanh(d),
// sin(d x) / sin(d) up to d = pi / 2, clamp(d x) / min(d, 1).
using BafisStage1 = bidoo::dsp::IirHalfBandCoefs<8, 40>;    // the 2x half-band, then the 4x one: those of
using BafisStage2 = bidoo::dsp::IirHalfBandCoefs<4, 250>;   // bidoo-dsp's IirShaperOversampler<>

// bidoo-dsp's IirHalfBand on four channels, one per lane of a float_4, the same arithmetic lane by lane (its state
// open, so a lane can be reset or handed over to the one-channel shaper)
template <int N>
struct BafisHb4 {
	float_4 x[N] = {}, y[N] = {};
	inline void branches(const float *c, float_4 &a, float_4 &b) {
		for (int i = 0; i + 1 < N; i += 2) {
			const float_4 ta = (a - y[i]) * c[i] + x[i];
			x[i] = a;
			y[i] = ta;
			a = ta;
			const float_4 tb = (b - y[i + 1]) * c[i + 1] + x[i + 1];
			x[i + 1] = b;
			y[i + 1] = tb;
			b = tb;
		}
	}
	inline void up(const float *c, float_4 in, float_4 &o0, float_4 &o1) {
		o0 = in;
		o1 = in;
		branches(c, o0, o1);
	}
	inline float_4 down(const float *c, float_4 i0, float_4 i1) {
		float_4 a = i1, b = i0;
		branches(c, a, b);
		return 0.5f * (a + b);
	}
};

struct BafisShaper {
	// IirShaperOversampler<> at 4x, written out (its state open for the hand-over to the four-channel shaper)
	bidoo::dsp::IirHalfBand<BafisStage1::size> up1, down1;
	bidoo::dsp::IirHalfBand<BafisStage2::size> up2, down2;
	float u0 = 0.f;            // ADAA: the previous (4x) sample
	double F0 = 0.0;           // and its antiderivative (double: F1 - F0 cancels)
	bool primed = false;       // F0 belongs to u0 (the previous sample took the ADAA path); not at rest, where
	                           // F0 = 0 is not -cos 0 = -1 (F-1234: -cos(u)/u on the first sample, a click)

	// log cosh u = |u| - ln 2 + log1p(t), t = e^-2|u| (2^k times a Taylor e^r), log1p(t) = 2 atanh(t / (2 + t));
	// in double, without MinGW's slow exp / log1p
	static double logCosh(float u) {
		double a = std::fabs((double)u);
		double x = std::max(-2.0 * a, -60.0);
		int k = (int)(x * 1.4426950408889634 - 0.5);
		double r = x - k * 0.6931471805599453;
		double e = 1.0 + r * (1.0 + r * (1.0 / 2 + r * (1.0 / 6 + r * (1.0 / 24 + r * (1.0 / 120 + r * (1.0 / 720 + r * (1.0 / 5040 + r * (1.0 / 40320))))))));
		uint64_t bits = (uint64_t)(k + 1023) << 52;
		double p2;
		std::memcpy(&p2, &bits, 8);
		double t = e * p2;
		double s = t / (2.0 + t), s2 = s * s;
		double l = 2.0 * s * (1.0 + s2 * (1.0 / 3 + s2 * (1.0 / 5 + s2 * (1.0 / 7 + s2 * (1.0 / 9 + s2 * (1.0 / 11 + s2 * (1.0 / 13 + s2 * (1.0 / 15))))))));
		return a - 0.6931471805599453 + l;
	}
	static float clipF(float u) {
		float a = std::fabs(u);
		return a <= 1.f ? 0.5f * u * u : a - 0.5f;
	}
	// std::sin by Trig.h's polynomial (MinGW's sinf is slow), within 1e-9 of it up to |u| = 64
	static float sinPoly(float u) {
		if (!(std::fabs(u) <= 64.f))
			return std::sin(u);
		int n;
		double r = bidoo::dsp::trig_detail::reduce((double)u, n);
		double v = (n & 1) ? bidoo::dsp::trig_detail::cosPoly(r) : bidoo::dsp::trig_detail::sinPoly(r);
		return (float)((n & 2) ? -v : v);
	}

	// -cos u, sin's antiderivative, in double (F1 - F0 cancels)
	static double negCos(float u) {
		if (!(std::fabs(u) <= 64.f))
			return -std::cos((double)u);
		int n;
		double r = bidoo::dsp::trig_detail::reduce((double)u, n);
		// cos(r + n pi / 2): cos r, -sin r, -cos r, sin r
		double v = (n & 1) ? bidoo::dsp::trig_detail::sinPoly(r) : bidoo::dsp::trig_detail::cosPoly(r);
		return ((n + 1) & 2) ? v : -v;
	}

	// the sin fold also takes ADAA since F-1065 (it went up to sin(10 x) at 2x with nothing else, and aliased)
	inline float shape(int type, float u, float w) {
		float plain = type == 0 ? bidoo::dsp::tanhPade(u) : type == 1 ? sinPoly(u) : clamp(u, -1.f, 1.f);
		if (w <= 0.f) {
			primed = false;
			return plain;
		}
		double F1 = type == 0 ? logCosh(u) : type == 1 ? negCos(u) : clipF(u);
		float du = u - u0;
		float adaa;
		if (!primed)
			adaa = plain;
		else if (std::fabs(du) < 2e-3f)
			adaa = type == 0 ? bidoo::dsp::tanhPade(0.5f * (u + u0))
				: type == 1 ? sinPoly(0.5f * (u + u0)) : clamp(0.5f * (u + u0), -1.f, 1.f);
		else if (type != 2)
			adaa = (float)((F1 - F0) / du);
		else
			adaa = ((float)F1 - (float)F0) / du;   // the clip's own float quotient, as before
		u0 = u;
		F0 = F1;
		primed = true;
		return plain + (adaa - plain) * w;
	}

	float process(int type, float d, float norm, float x) {
		// ADAA from d = 1 (fully from d = 2)
		float w = clamp(d - 1.f, 0.f, 1.f);
		float a, b, a0, a1, b0, b1;
		up1.up(BafisStage1::c, x, a, b);
		up2.up(BafisStage2::c, a, a0, a1);
		up2.up(BafisStage2::c, b, b0, b1);
		const float ya0 = shape(type, d * a0, w);
		const float ya1 = shape(type, d * a1, w);
		const float ya = down2.down(BafisStage2::c, ya0, ya1);
		const float yb0 = shape(type, d * b0, w);
		const float yb1 = shape(type, d * b1, w);
		const float yb = down2.down(BafisStage2::c, yb0, yb1);
		return down1.down(BafisStage1::c, ya, yb) * norm;
	}

	static float driveToD(float drive) {
		return 0.1f + (drive - 1.f) * (9.9f / 9.f);
	}
	static float normFor(int type, float d) {
		if (type == 0)
			return 1.f / std::tanh(d);
		if (type == 1)
			return d < 1.5707963f ? 1.f / std::sin(d) : 1.f;
		return 1.f / std::min(d, 1.f);
	}
};

// which curve each lane plays (bits: lane l is bit l)
struct BafisLanes {
	int sin = 0, tanh = 0;
	float_4 sinM, tanhM;
};

// the shapers of one band, four channels
struct BafisShaper4 {
	BafisHb4<BafisStage1::size> up1, down1;            // 4x, the same filters as the one-channel shaper
	BafisHb4<BafisStage2::size> up2, down2;
	float_4 u0 = 0.f;                                  // ADAA: the previous (4x) sample
	alignas(16) double F0[4] = {0.0, 0.0, 0.0, 0.0};   // and its antiderivative (double: F1 - F0 cancels)
	int primed = 0;                                    // lanes whose F0 belongs to u0 (the previous sample took the ADAA path; none at rest, F-1234)

	static inline __m128d mad(__m128d a, __m128d b, double c) {
		return _mm_add_pd(_mm_set1_pd(c), _mm_mul_pd(a, b));
	}
	// two lanes of log cosh u = |u| - ln 2 + log1p(t), t = e^-2|u| (2^k times a Taylor e^r),
	// log1p(t) = 2 atanh(t / (2 + t)); in double, without MinGW's slow exp / log1p
	static inline __m128d logCosh2(__m128d u) {
		__m128d a = _mm_andnot_pd(_mm_set1_pd(-0.0), u);
		__m128d x = _mm_max_pd(_mm_mul_pd(_mm_set1_pd(-2.0), a), _mm_set1_pd(-60.0));
		__m128i k = _mm_cvttpd_epi32(_mm_sub_pd(_mm_mul_pd(x, _mm_set1_pd(1.4426950408889634)), _mm_set1_pd(0.5)));
		__m128d r = _mm_sub_pd(x, _mm_mul_pd(_mm_cvtepi32_pd(k), _mm_set1_pd(0.6931471805599453)));
		__m128d e = _mm_set1_pd(1.0 / 40320);
		e = mad(r, e, 1.0 / 5040);
		e = mad(r, e, 1.0 / 720);
		e = mad(r, e, 1.0 / 120);
		e = mad(r, e, 1.0 / 24);
		e = mad(r, e, 1.0 / 6);
		e = mad(r, e, 1.0 / 2);
		e = mad(r, e, 1.0);
		e = mad(r, e, 1.0);
		__m128i bits = _mm_slli_epi64(_mm_unpacklo_epi32(_mm_add_epi32(k, _mm_set1_epi32(1023)), _mm_setzero_si128()), 52);
		__m128d t = _mm_mul_pd(e, _mm_castsi128_pd(bits));
		__m128d s = _mm_div_pd(t, _mm_add_pd(_mm_set1_pd(2.0), t));
		__m128d s2 = _mm_mul_pd(s, s);
		__m128d q = _mm_set1_pd(1.0 / 15);
		q = mad(s2, q, 1.0 / 13);
		q = mad(s2, q, 1.0 / 11);
		q = mad(s2, q, 1.0 / 9);
		q = mad(s2, q, 1.0 / 7);
		q = mad(s2, q, 1.0 / 5);
		q = mad(s2, q, 1.0 / 3);
		q = mad(s2, q, 1.0);
		__m128d l = _mm_mul_pd(_mm_mul_pd(_mm_set1_pd(2.0), s), q);
		return _mm_add_pd(_mm_sub_pd(a, _mm_set1_pd(0.6931471805599453)), l);
	}
	static inline __m128d lo(float_4 v) { return _mm_cvtps_pd(v.v); }
	static inline __m128d hi(float_4 v) { return _mm_cvtps_pd(_mm_movehl_ps(v.v, v.v)); }
	static inline float_4 toFloat(__m128d a, __m128d b) { return float_4(_mm_movelh_ps(_mm_cvtpd_ps(a), _mm_cvtpd_ps(b))); }
	static inline __m128d maskLo(float_4 m) { return _mm_castps_pd(_mm_unpacklo_ps(m.v, m.v)); }
	static inline __m128d maskHi(float_4 m) { return _mm_castps_pd(_mm_unpackhi_ps(m.v, m.v)); }
	static inline __m128d sel(__m128d m, __m128d a, __m128d b) { return _mm_or_pd(_mm_and_pd(m, a), _mm_andnot_pd(m, b)); }

	static inline float_4 tanhPade4(float_4 x) {   // bidoo::dsp::tanhPade per lane
		x = simd::fmin(simd::fmax(x, -4.97f), 4.97f);
		float_4 x2 = x * x;
		float_4 n = x * (135135.0f + x2 * (17325.0f + x2 * (378.0f + x2)));
		float_4 d = 135135.0f + x2 * (62370.0f + x2 * (3150.0f + 28.0f * x2));
		return simd::fmin(simd::fmax(n / d, -1.0f), 1.0f);
	}
	static inline float_4 clip4(float_4 u) {   // clamp(u, -1, 1) per lane
		return simd::fmax(simd::fmin(u, 1.f), -1.f);
	}
	static inline float_4 clipF4(float_4 u) {
		float_4 a = simd::fabs(u);
		return simd::ifelse(a <= 1.f, 0.5f * u * u, a - 0.5f);
	}

	// on: lanes on the ADAA path (w > 0), off: tanh / clip lanes off it
	BAFIS_INLINE float_4 shape(const BafisLanes &t, float_4 u, float_4 w, int on, int off) {
		const bool anyTanh = t.tanh != 0, anyClip = (t.tanh | t.sin) != 0xF;
		float_4 th = 0.f, cl = 0.f;
		if (anyTanh)
			th = tanhPade4(u);
		if (anyClip)
			cl = clip4(u);
		float_4 plain = !anyClip ? th : !anyTanh ? cl : simd::ifelse(t.tanhM, th, cl);
		float_4 res = plain;
		if (on) {
			float_4 onM = simd::movemaskInverse<float_4>(on);
			float_4 du = u - u0;
			float_4 mid = 0.5f * (u + u0);
			__m128d F0lo = _mm_load_pd(F0), F0hi = _mm_load_pd(F0 + 2);
			__m128d F1lo = _mm_setzero_pd(), F1hi = _mm_setzero_pd();
			float_4 qt = 0.f, qc = 0.f, midT = 0.f, midC = 0.f, clF = 0.f;
			if (anyTanh) {
				if (on & 3)
					F1lo = logCosh2(lo(u));
				if (on & 0xC)
					F1hi = logCosh2(hi(u));
				qt = toFloat(_mm_div_pd(_mm_sub_pd(F1lo, F0lo), lo(du)), _mm_div_pd(_mm_sub_pd(F1hi, F0hi), hi(du)));
				midT = tanhPade4(mid);
			}
			if (anyClip) {
				clF = clipF4(u);
				qc = (clF - toFloat(F0lo, F0hi)) / du;   // the clip's own float quotient, as before
				midC = clip4(mid);
				if (anyTanh) {
					F1lo = sel(maskLo(t.tanhM), F1lo, lo(clF));
					F1hi = sel(maskHi(t.tanhM), F1hi, hi(clF));
				}
				else {
					F1lo = lo(clF);
					F1hi = hi(clF);
				}
			}
			float_4 q = !anyClip ? qt : !anyTanh ? qc : simd::ifelse(t.tanhM, qt, qc);
			float_4 midV = !anyClip ? midT : !anyTanh ? midC : simd::ifelse(t.tanhM, midT, midC);
			float_4 adaa = simd::ifelse(simd::fabs(du) < 2e-3f, midV, q);
			adaa = simd::ifelse(simd::movemaskInverse<float_4>(primed), adaa, plain);
			res = simd::ifelse(onM, plain + (adaa - plain) * w, plain);
			u0 = simd::ifelse(onM, u, u0);
			_mm_store_pd(F0, sel(maskLo(onM), F1lo, F0lo));
			_mm_store_pd(F0 + 2, sel(maskHi(onM), F1hi, F0hi));
			primed |= on;
		}
		primed &= ~off;
		// the sin lanes one by one, with BafisShaper's ADAA (F-1065)
		if (t.sin) {
			for (int l = 0; l < 4; l++) {
				if (!(t.sin & (1 << l)))
					continue;
				const float ul = u[l], wl = w[l], plain = BafisShaper::sinPoly(ul);
				if (wl <= 0.f) {
					primed &= ~(1 << l);
					res[l] = plain;
					continue;
				}
				const double F1 = BafisShaper::negCos(ul);
				const float du = ul - u0[l];
				float adaa;
				if (!(primed & (1 << l)))
					adaa = plain;
				else if (std::fabs(du) < 2e-3f)
					adaa = BafisShaper::sinPoly(0.5f * (ul + u0[l]));
				else
					adaa = (float)((F1 - F0[l]) / du);
				u0[l] = ul;
				F0[l] = F1;
				primed |= 1 << l;
				res[l] = plain + (adaa - plain) * wl;
			}
		}
		return res;
	}

	// active: the lanes that play (the others are not shaped by ADAA or sin)
	BAFIS_INLINE float_4 process(const BafisLanes &t, int active, float_4 d, float_4 norm, float_4 x) {
		// ADAA from d = 1 (fully from d = 2)
		float_4 w = simd::clamp(d - 1.f, 0.f, 1.f);
		int on = simd::movemask(w > 0.f) & active & ~t.sin;   // the sin lanes take their ADAA in shape's loop
		int off = ~on & ~t.sin & 0xF;
		float_4 a, b, a0, a1, b0, b1;
		up1.up(BafisStage1::c, x, a, b);
		up2.up(BafisStage2::c, a, a0, a1);
		up2.up(BafisStage2::c, b, b0, b1);
		a0 = shape(t, d * a0, w, on, off);
		a1 = shape(t, d * a1, w, on, off);
		a = down2.down(BafisStage2::c, a0, a1);
		b0 = shape(t, d * b0, w, on, off);
		b1 = shape(t, d * b1, w, on, off);
		b = down2.down(BafisStage2::c, b0, b1);
		return down1.down(BafisStage1::c, a, b) * norm;
	}

	// the half-bands' states one after the other (f (state, index)): up1, down1, up2, down2, x then y
	static constexpr int kStates = 4 * (BafisStage1::size + BafisStage2::size);
	template <typename F>
	void forStates(F &&f) {
		int k = 0;
		auto each = [&](auto &hb) {
			for (auto &v : hb.x)
				f(v, k++);
			for (auto &v : hb.y)
				f(v, k++);
		};
		each(up1);
		each(down1);
		each(up2);
		each(down2);
	}
	void copyStates(float_4 *to) const {
		const_cast<BafisShaper4 *>(this)->forStates([&](float_4 &v, int k) { to[k] = v; });
	}
	// the one-channel shaper's half-bands, in the same order
	template <typename F>
	static void forMonoStates(BafisShaper &m, F &&f) {
		int k = 0;
		auto each = [&](auto &hb) {
			for (auto &v : hb.x)
				f(v, k++);
			for (auto &v : hb.y)
				f(v, k++);
		};
		each(m.up1);
		each(m.down1);
		each(m.up2);
		each(m.down2);
	}

	void resetLane(int l) {
		forStates([&](float_4 &v, int) { v[l] = 0.f; });
		u0[l] = 0.f;
		F0[l] = 0.0;
		primed &= ~(1 << l);   // F0 = 0 is no antiderivative of u0 = 0 for sin (F-1234)
	}
	// the lanes in bits take o's state back
	void restoreLanes(const BafisShaper4 &o, int bits) {
		float_4 m = simd::movemaskInverse<float_4>(bits);
		float_4 from[kStates];
		o.copyStates(from);
		forStates([&](float_4 &v, int k) { v = simd::ifelse(m, from[k], v); });
		u0 = simd::ifelse(m, o.u0, u0);
		for (int l = 0; l < 4; l++)
			if (bits & (1 << l))
				F0[l] = o.F0[l];
		primed = (primed & ~bits) | (o.primed & bits);
	}
};

struct BAFIS : BidooModule {
	enum ParamIds {
		FREQ_PARAM,
		Q_PARAM = FREQ_PARAM + 3,
		GAIN_PARAM = Q_PARAM + 4,
		TYPE_PARAM = GAIN_PARAM + 4,
		PREPOST_PARAM = TYPE_PARAM + 4,
		VOLUME_PARAM = PREPOST_PARAM + 4,
		NUM_PARAMS = VOLUME_PARAM + 4
	};
	enum InputIds {
		IN,
		FREQ_INPUT,
		Q_INPUT = FREQ_INPUT + 3,
		GAIN_INPUT = Q_INPUT + 4,
		TYPE_INPUT = GAIN_INPUT + 4,
		PREPOST_INPUT = TYPE_INPUT + 4,
		VOLUME_INPUT = PREPOST_INPUT + 4,
		NUM_INPUTS = VOLUME_INPUT + 4
	};
	enum OutputIds {
		OUT,
		NUM_OUTPUTS
	};
	enum LightIds {
		NUM_LIGHTS
	};

	static constexpr int CONTROL = 16;
	static constexpr float BUTTERWORTH = 0.70710678f;

	// a band's controls, per channel (and its filters and shaper when only one channel plays)
	struct Band {
		BafisSvf s[6];
		BafisShaper shaper;
		// what is playing, and what the knobs / CVs ask for
		int type = 0, wantType = 0;
		bool post = false, wantPost = false;
		// a type or pre/post change ducks the band for 2.5 ms, switches, then
		// brings it back in 2.5 ms
		float duck = 1.f;
		float d = 0.1f, norm = 1.f, volume = 0.5f;          // smoothed
		float dTarget = 0.1f, volumeTarget = 0.5f;
		// norm follows the drive's glide by a straight line per control block
		// (its tanh / sin worked out once a block), landing on normFor(d) exactly
		float normEnd = 1.f, normStep = 0.f;
		int normLeft = 0;

		// back to rest: filters and shaper emptied
		void clearState() {
			for (BafisSvf &f : s)
				f = BafisSvf();
			shaper = BafisShaper();
		}
		// norm set at once (a new channel, a type change while ducked)
		void setNorm() {
			norm = normEnd = BafisShaper::normFor(type, d);
			normLeft = 0;
		}

		// one sample of the duck and the glides; true when the type or pre/post
		// switches (the band's shaper then starts again from rest)
		bool step(bool tick, float glideLeft, float smooth, float duckStep) {
			bool reset = false;
			bool change = wantType != type || wantPost != post;
			if (change) {
				duck -= duckStep;
				if (duck <= 0.f) {
					duck = 0.f;
					type = wantType;
					post = wantPost;
					reset = true;
					setNorm();
				}
			}
			else if (duck < 1.f)
				duck = std::min(1.f, duck + duckStep);
			// once a control block: aim norm at the drive the glide reaches by the block's end
			if (tick && (d != dTarget || norm != normEnd)) {
				float dEnd = dTarget + (d - dTarget) * glideLeft;
				if (std::fabs(dTarget - dEnd) < 1e-4f)
					dEnd = dTarget;
				normEnd = BafisShaper::normFor(type, dEnd);
				normStep = (normEnd - norm) * (1.f / CONTROL);
				normLeft = CONTROL;
			}
			if (d != dTarget) {
				d += (dTarget - d) * smooth;
				if (std::fabs(dTarget - d) < 1e-4f)
					d = dTarget;
			}
			if (normLeft > 0) {
				norm = --normLeft > 0 ? norm + normStep : normEnd;
			}
			volume += (volumeTarget - volume) * smooth;
			return reset;
		}
	};

	struct Channel {
		Band band[4];
		// crossover i: Butterworth stage; band b's resonant stages at its lower
		// (hpRes) and upper (lpRes) edges
		BafisSvfCoef bw[3], lpRes[4], hpRes[4];
		SvfGainCache gain[3];
	};

	// four channels' filters and shapers, one per lane (from two channels on; one channel
	// runs on its bands' own, without the lanes' overhead)
	struct Group {
		// per band, the filter stages in the order of the chain described above
		BafisSvf4 s[4][6];
		BafisShaper4 shaper[4];
		BafisSvfCoef4 bw[3], lpRes[4], hpRes[4];

		// a lane back to rest: its filters and shapers emptied
		void clearLane(int l) {
			for (int b = 0; b < 4; b++) {
				for (BafisSvf4 &f : s[b])
					f.clearLane(l);
				shaper[b].resetLane(l);
			}
		}
	};

	Channel ch[PORT_MAX_CHANNELS];
	Group grp[PORT_MAX_CHANNELS / 4];
	dsp::ClockDivider control;
	int lastChannels = 0;
	KnobGlide xoverGlide[3];

	static float knobToPitch(float v) { return 4.5f + 9.5f * v; }
	static float freqToKnob(float f) { return (std::log2(f) - 4.5f) / 9.5f; }

	BAFIS() {
		config(NUM_PARAMS, NUM_INPUTS, NUM_OUTPUTS, NUM_LIGHTS);
		const float defaults[3] = {200.f, 1000.f, 5000.f};
		for (int i = 0; i < 3; i++) {
			configParam(FREQ_PARAM + i, 0.f, 1.f, freqToKnob(defaults[i]), "Crossover " + std::to_string(i + 1), " Hz", std::pow(2.f, 9.5f), std::pow(2.f, 4.5f));
			configInput(FREQ_INPUT + i, "Crossover " + std::to_string(i + 1) + " CV (1V/oct)");
		}
		for (int i = 0; i < 4; i++) {
			std::string band = "Band " + std::to_string(i + 1) + " ";
			configParam(Q_PARAM + i, .1f, 1.f, .1f, band + "resonance (minimum: the bands add up flat)", "%", 0.f, 100.f);
			configParam(GAIN_PARAM + i, 1.f, 10.f, 1.f, band + "drive (1: clean)", "x");
			configSwitch(TYPE_PARAM + i, 0.f, 2.f, 0.f, band + "distortion", {"tanh", "sin", "digital"});
			configSwitch(PREPOST_PARAM + i, 0.f, 1.f, 0.f, band + "distortion", {"Before the filter", "After the filter"});
			configParam(VOLUME_PARAM + i, 0.f, 1.f, 0.5f, band + "volume", "%", 0.f, 100.f);
			configInput(Q_INPUT + i, band + "resonance CV");
			configInput(GAIN_INPUT + i, band + "drive CV");
			configInput(TYPE_INPUT + i, band + "distortion CV (0-3.3 V tanh, 3.3-6.7 V sin, above digital)");
			configInput(PREPOST_INPUT + i, band + "pre/post CV (1 V and above: after the filter)");
			configInput(VOLUME_INPUT + i, band + "volume CV");
		}
		configInput(IN, "Audio");
		configOutput(OUT, "Audio");
		configBypass(IN, OUT);
		control.setDivision(CONTROL);
	}

	// knobs and CVs, every CONTROL samples (and at once when the channel count changes)
	void readControls(int channels, float sampleRate) {
		// the crossover knobs glide (in pitch): a knob moves in steps, one per frame of the UI
		float xoverPitch[3];
		const float xoverStep = std::min(1.f, knobGlideCoef(sampleRate) * (float)CONTROL);
		for (int i = 0; i < 3; i++)
			xoverPitch[i] = xoverGlide[i].step(knobToPitch(params[FREQ_PARAM + i].getValue()), xoverStep);
		for (int c = 0; c < channels; c++) {
			Channel &k = ch[c];
			// crossovers kept in order
			float g[3];
			float pitch = 0.f;
			for (int i = 0; i < 3; i++) {
				float p = clamp(xoverPitch[i] + inputs[FREQ_INPUT + i].getPolyVoltage(c), 4.5f, 14.f);
				pitch = i == 0 ? p : std::max(pitch, p);
				g[i] = k.gain[i].get(dsp::exp2_taylor5(pitch), sampleRate);
				k.bw[i].set(g[i], BUTTERWORTH);
			}
			for (int b = 0; b < 4; b++) {
				Band &band = k.band[b];
				// resonance: Butterworth at the knob's minimum, up to Q 10
				float r = clamp((params[Q_PARAM + b].getValue() + inputs[Q_INPUT + b].getPolyVoltage(c) * 0.1f - 0.1f) / 0.9f, 0.f, 1.f);
				float q = BUTTERWORTH * std::pow(10.f / BUTTERWORTH, r);
				if (b < 3)
					k.lpRes[b].set(g[b], q);
				if (b > 0)
					k.hpRes[b].set(g[b - 1], q);
				float drive = clamp(params[GAIN_PARAM + b].getValue() + inputs[GAIN_INPUT + b].getPolyVoltage(c), 1.f, 10.0f);
				band.dTarget = BafisShaper::driveToD(drive);
				band.volumeTarget = clamp(params[VOLUME_PARAM + b].getValue() + inputs[VOLUME_INPUT + b].getPolyVoltage(c) * 0.1f, 0.f, 1.0f);
				band.wantType = inputs[TYPE_INPUT + b].isConnected()
					? clamp((int)(inputs[TYPE_INPUT + b].getPolyVoltage(c) * 0.3f), 0, 2)
					: clamp((int)params[TYPE_PARAM + b].getValue(), 0, 2);
				band.wantPost = inputs[PREPOST_INPUT + b].isConnected()
					? inputs[PREPOST_INPUT + b].getPolyVoltage(c) >= 1.f
					: params[PREPOST_PARAM + b].getValue() > 0.5f;
			}
			// into the channel's lane
			Group &G = grp[c >> 2];
			const int l = c & 3;
			for (int i = 0; i < 3; i++)
				G.bw[i].setLane(l, k.bw[i]);
			for (int b = 0; b < 4; b++) {
				G.lpRes[b].setLane(l, k.lpRes[b]);
				G.hpRes[b].setLane(l, k.hpRes[b]);
			}
		}
	}

	// the band's filters (s: its stages, see the top)
	template <typename T, typename K>
	static BAFIS_INLINE T filterBand(int b, BafisSvfT<T> *s, const K &k, T x) {
		switch (b) {
			case 0:
				x = s[1].lp(s[0].lp(x, k.bw[0]), k.lpRes[0]);
				x = s[2].ap(x, k.bw[1]);
				return s[3].ap(x, k.bw[2]);
			case 1:
				x = s[1].hp(s[0].hp(x, k.bw[0]), k.hpRes[1]);
				x = s[3].lp(s[2].lp(x, k.bw[1]), k.lpRes[1]);
				return s[4].ap(x, k.bw[2]);
			case 2:
				x = s[1].hp(s[0].hp(x, k.bw[0]), k.bw[0]);
				x = s[3].hp(s[2].hp(x, k.bw[1]), k.hpRes[2]);
				return s[5].lp(s[4].lp(x, k.bw[2]), k.lpRes[2]);
			default:
				x = s[1].hp(s[0].hp(x, k.bw[0]), k.bw[0]);
				x = s[3].hp(s[2].hp(x, k.bw[1]), k.bw[1]);
				return s[5].hp(s[4].hp(x, k.bw[2]), k.hpRes[3]);
		}
	}

	// channel 0's state between its bands (one channel) and lane 0 (more)
	void monoToLane() {
		Group &G = grp[0];
		for (int b = 0; b < 4; b++) {
			Band &band = ch[0].band[b];
			for (int i = 0; i < 6; i++) {
				G.s[b][i].m1[0] = band.s[i].m1;
				G.s[b][i].m2[0] = band.s[i].m2;
			}
			BafisShaper4 &v = G.shaper[b];
			const BafisShaper &m = band.shaper;
			float mono[BafisShaper4::kStates];
			BafisShaper4::forMonoStates(const_cast<BafisShaper &>(m), [&](float &s, int k) { mono[k] = s; });
			v.forStates([&](float_4 &s, int k) { s[0] = mono[k]; });
			v.u0[0] = m.u0;
			v.F0[0] = m.F0;
			v.primed = (v.primed & ~1) | (m.primed ? 1 : 0);
		}
	}
	void laneToMono() {
		Group &G = grp[0];
		for (int b = 0; b < 4; b++) {
			Band &band = ch[0].band[b];
			for (int i = 0; i < 6; i++) {
				band.s[i].m1 = G.s[b][i].m1[0];
				band.s[i].m2 = G.s[b][i].m2[0];
			}
			const BafisShaper4 &v = G.shaper[b];
			BafisShaper &m = band.shaper;
			float_4 lanes[BafisShaper4::kStates];
			v.copyStates(lanes);
			BafisShaper4::forMonoStates(m, [&](float &s, int k) { s = lanes[k][0]; });
			m.u0 = v.u0[0];
			m.F0 = v.F0[0];
			m.primed = v.primed & 1;
		}
	}

	void process(const ProcessArgs &args) override {
		if (!outputs[OUT].isConnected())   // nothing listens: skip the 4 oversampled bands
			return;
		int channels = std::max(1, inputs[IN].getChannels());
		const bool tick = control.process();
		if (tick || channels != lastChannels) {
			readControls(channels, args.sampleRate);
			if (channels != lastChannels) {
				// new channels (or ones coming back) start from rest, at what their knobs say
				for (int c = lastChannels; c < channels; c++) {
					for (Band &band : ch[c].band) {
						band.type = band.wantType;
						band.post = band.wantPost;
						band.d = band.dTarget;
						band.volume = band.volumeTarget;
						band.duck = 1.f;
						band.setNorm();
					}
					ch[c].band[0].clearState();
					ch[c].band[1].clearState();
					ch[c].band[2].clearState();
					ch[c].band[3].clearState();
					grp[c >> 2].clearLane(c & 3);
				}
				if (lastChannels == 1 && channels > 1)
					monoToLane();
				else if (lastChannels > 1 && channels == 1)
					laneToMono();
				lastChannels = channels;
			}
		}
		// 5 ms glides for drive and volume, 2.5 ms ducks for a type or pre/post change
		float smooth = std::min(1.f, 1.f / (0.005f * args.sampleRate));
		float duckStep = 1.f / (0.0025f * args.sampleRate);
		// what is left of a drive glide after one control block
		const float glideLeft = tick ? std::pow(1.f - smooth, (float)CONTROL) : 0.f;

		if (channels == 1) {
			processMono(smooth, duckStep, glideLeft, tick);
			outputs[OUT].setChannels(1);
			return;
		}
		for (int c0 = 0; c0 < channels; c0 += 4) {
			Group &G = grp[c0 >> 2];
			const int n = std::min(4, channels - c0);
			const int active = (1 << n) - 1;
			float_4 in = 0.f;
			for (int l = 0; l < n; l++) {
				float v = inputs[IN].getVoltage(c0 + l) * 0.2f;
				// a NaN or infinity at the input would stay in the filters and the halfbands for good
				in[l] = std::isfinite(v) ? v : 0.f;
			}
			float_4 out = 0.f;
			for (int b = 0; b < 4; b++) {
				BafisShaper4 &sh = G.shaper[b];
				float_4 d, norm, volume, duck;
				BafisLanes t;
				int post = 0;
				for (int l = 0; l < 4; l++) {
					// the lanes past the last channel copy the first one's controls (one path for all lanes)
					Band &band = ch[c0 + (l < n ? l : 0)].band[b];
					if (l < n && band.step(tick, glideLeft, smooth, duckStep))
						sh.resetLane(l);
					d[l] = band.d;
					norm[l] = band.norm;
					volume[l] = band.volume;
					duck[l] = band.duck;
					if (band.type == 0)
						t.tanh |= 1 << l;
					else if (band.type == 1 && l < n)
						t.sin |= 1 << l;
					if (band.post)
						post |= 1 << l;
				}
				t.sinM = simd::movemaskInverse<float_4>(t.sin);
				t.tanhM = simd::movemaskInverse<float_4>(t.tanh);

				float_4 x;
				if (post == 0) {
					x = sh.process(t, active, d, norm, in);
					x = filterBand(b, G.s[b], G, x);
				}
				else if (post == 0xF) {
					x = filterBand(b, G.s[b], G, in);
					x = sh.process(t, active, d, norm, x);
				}
				else {
					// some lanes before the filters, some after: each lane's shaper moves once
					float_4 postM = simd::movemaskInverse<float_4>(post);
					BafisShaper4 keep = sh;
					float_4 pre = sh.process(t, active, d, norm, in);
					sh.restoreLanes(keep, post);
					x = filterBand(b, G.s[b], G, simd::ifelse(postM, in, pre));
					keep = sh;
					float_4 after = sh.process(t, active, d, norm, x);
					sh.restoreLanes(keep, ~post & 0xF);
					x = simd::ifelse(postM, after, x);
				}
				out += x * volume * duck;
			}
			for (int l = 0; l < n; l++) {
				float o = out[l];
				// blown up anyway (a NaN from inside): the channel starts again from rest
				if (!std::isfinite(o)) {
					G.clearLane(l);
					o = 0.f;
				}
				outputs[OUT].setVoltage(bidooSoftLimit(o * 5.0f), c0 + l);
			}
		}
		outputs[OUT].setChannels(channels);
	}

	// one channel: the bands one after the other
	void processMono(float smooth, float duckStep, float glideLeft, bool tick) {
		Channel &k = ch[0];
		float in = inputs[IN].getVoltage(0) * 0.2f;
		// a NaN or infinity at the input would stay in the filters and the halfbands for good
		if (!std::isfinite(in))
			in = 0.f;
		float out = 0.f;
		for (int b = 0; b < 4; b++) {
			Band &band = k.band[b];
			if (band.step(tick, glideLeft, smooth, duckStep))
				band.shaper = BafisShaper();
			float x = band.post ? in : band.shaper.process(band.type, band.d, band.norm, in);
			x = filterBand(b, band.s, k, x);
			if (band.post)
				x = band.shaper.process(band.type, band.d, band.norm, x);
			out += x * band.volume * band.duck;
		}
		// blown up anyway (a NaN from inside): the channel starts again from rest
		if (!std::isfinite(out)) {
			for (Band &band : k.band)
				band.clearState();
			out = 0.f;
		}
		outputs[OUT].setVoltage(bidooSoftLimit(out * 5.0f), 0);
	}
};


struct BAFISWidget : BidooWidget {
	BAFISWidget(BAFIS *module) {
		setModule(module);
		prepareThemes(asset::plugin(pluginInstance, "res/BAFIS.svg"));

		theme::addScrews(this);

		// The panel of tools/panels/bafis.py: the old arrangement, the controls at their old heights (specific: they are
		// the panel's picture of the module), IN and OUT on the grid. Three frequency knobs with their CV jacks over the
		// filter shapes; four columns of Q, gain, type, pre/post and volume, each control with its tiny CV jack kJackGap
		// under it, joined by a line the panel draws. Full jacks don't fit: a small knob, the gap and a PJ301M are 52 px,
		// the rows 46.6 apart. kColRight, kRow, kJackGap and the anchors are the same in tools/panels/bafis.py.
		const float w = box.size.x;
		const float kColRight = 35.f;    // across, between columns and between frequency knobs
		const float kJackGap = 5.f;      // a control's bottom to its jack's top
		const float kRow = 46.6f;        // the columns' rows
		const theme::Size kSmallKnobSize = {mm2px(8.f), mm2px(8.f)};   // BidooSmallBlueKnob
		const theme::Size kCKSSSize = {14.f, 20.64111f};               // CKSS
		// the columns: on their CV jacks' old column (the knobs were 0.31 px right of it), so the four are centred on
		// the panel
		const float qTop = 82.f;
		const theme::Pos qCv = theme::specificCorner(15, qTop + kSmallKnobSize.h + kJackGap, theme::kTinyJackSize);
		const theme::Pos q = theme::colRow(qCv, theme::specificCorner(11, qTop, kSmallKnobSize));
		// the switch centred on its row, as the knobs are
		const theme::Pos prePost = theme::colRow(q, theme::specificCorner(16, qTop + 3 * kRow + (kSmallKnobSize.h - kCKSSSize.h) * 0.5f, kCKSSSize));
		// the frequency knobs and their jacks halfway between the columns (they were 0.24 and 0.5 px left of it): the
		// middle one on the panel's centre
		const theme::Pos freq = theme::colRow(q.right(kColRight * 0.5f), theme::specificCorner(25, 26, theme::kBlueKnobSize));
		const theme::Pos freqCv = theme::colRow(freq, theme::specificCorner(32, 61, theme::kTinyJackSize));
		for (int i = 0; i < 3; i++)
			addParam(theme::param<BidooBlueKnob>(freq.right(kColRight * i), module, BAFIS::FREQ_PARAM + i));
		for (int i = 0; i < 3; i++)
			addInput(theme::input<TinyPJ301MPort>(freqCv.right(kColRight * i), module, BAFIS::FREQ_INPUT + i));
		for (int i = 0; i < 4; i++) {
			const float dx = kColRight * i;
			addParam(theme::param<BidooSmallBlueKnob>(q.right(dx), module, BAFIS::Q_PARAM + i));
			addInput(theme::input<TinyPJ301MPort>(qCv.right(dx), module, BAFIS::Q_INPUT + i));
			addParam(theme::param<BidooSmallBlueKnob>(q.offset(dx, kRow), module, BAFIS::GAIN_PARAM + i));
			addInput(theme::input<TinyPJ301MPort>(qCv.offset(dx, kRow), module, BAFIS::GAIN_INPUT + i));
			addParam(theme::param<BidooSmallSnapBlueKnob>(q.offset(dx, 2 * kRow), module, BAFIS::TYPE_PARAM + i));
			addInput(theme::input<TinyPJ301MPort>(qCv.offset(dx, 2 * kRow), module, BAFIS::TYPE_INPUT + i));
			addParam(theme::param<CKSS>(prePost.right(dx), module, BAFIS::PREPOST_PARAM + i));
			addInput(theme::input<TinyPJ301MPort>(qCv.offset(dx, 3 * kRow), module, BAFIS::PREPOST_INPUT + i));
			addParam(theme::param<BidooSmallBlueKnob>(q.offset(dx, 4 * kRow), module, BAFIS::VOLUME_PARAM + i));
			addInput(theme::input<TinyPJ301MPort>(qCv.offset(dx, 4 * kRow), module, BAFIS::VOLUME_INPUT + i));
		}

		// IN and OUT: the outer boxes of the bottom row's four columns
		addInput(theme::input<PJ301MPort>(theme::jackAt(0, 4, 0, w), module, BAFIS::IN));
		addOutput(theme::output<PJ301MPort>(theme::jackAt(3, 4, 0, w), module, BAFIS::OUT));
	}
};

Model *modelBAFIS = createModel<BAFIS, BAFISWidget>("BAFIS");
