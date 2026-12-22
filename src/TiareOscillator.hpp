#pragma once
// TiARE's oscillator without the module (src/TIARE.cpp is its panel and jacks; tools/tests/tiare_osc_test.cpp tests it).
#include <cmath>
#include <initializer_list>
#include <simd/Vector.hpp>
#include <simd/functions.hpp>
#include <dsp/common.hpp>
#include <dsp/approx.hpp>
#include <dsp/filter.hpp>
#include "dep/bidoo-dsp/bidoo/dsp/synth/KaiserBlep.h"
#include "dep/bidoo-dsp/bidoo/dsp/oversampling/IirHalfBand.h"

namespace tiare {

using namespace rack;
using simd::float_4;

// Oscillator running at 2x the sample rate. The phase is distorted by a
// two-segment line through (X, Y). Every jump of a wave (the saw, the square, all
// of them on hard sync) and every corner (the analog saw's reset, the triangles'
// tips, the knees the distortion puts in every wave, a soft sync turning back)
// gets a band-limited step or ramp at its exact time (bidoo-dsp's KaiserBlep:
// linear phase, so the waves keep their level and DC at every pitch), found on
// the undistorted phase. In LFO mode (100 times slower) none of that is needed:
// the waves are read at the sample rate as they are.

// Accurate only on [0, 1]
template <typename T>
T sin2pi_pade_05_5_4(T x) {
	x -= 0.5f;
	return (T(-6.283185307) * x + T(33.19863968) * simd::pow(x, 3) - T(32.44191367) * simd::pow(x, 5))
	       / (1 + T(1.296008659) * simd::pow(x, 2) + T(0.7028072946) * simd::pow(x, 4));
}

template <typename T>
T expCurve(T x) {
	return (3 + x * (-13 + 5 * x)) / (3 + 2 * x);
}

// expCurve's integral from 0 to t (t in [0, 1]): 1.25 t^2 - 10.25 t + 16.875 ln ((2 t + 3) / 3)
inline double expCurveIntegral(double t) {
	return 1.25 * t * t - 10.25 * t + 16.875 * std::log((2.0 * t + 3.0) / 3.0);
}

enum TiareWave { TIARE_SIN, TIARE_TRI, TIARE_SAW, TIARE_SQR, TIARE_WAVES };

// Waves of a distorted phase in [0, 1), for one lane (float) or four (float_4).
template <typename T>
T tiareWave(int wave, T phase, bool analog, T pulseWidth) {
	switch (wave) {
		case TIARE_SIN: {
			if (analog) {
				// Quadratic approximation of sine, slightly richer harmonics
				auto halfPhase = (phase < 0.5f);
				T x = phase - simd::ifelse(halfPhase, T(0.25f), T(0.75f));
				return (1.f - 16.f * x * x) * simd::ifelse(halfPhase, T(1.f), T(-1.f));
			}
			return sin2pi_pade_05_5_4(phase);
		}
		case TIARE_TRI: {
			if (analog) {
				T x = phase + 0.25f;
				x -= simd::trunc(x);
				auto halfX = (x >= 0.5f);
				x *= 2;
				x -= simd::trunc(x);
				return expCurve(x) * simd::ifelse(halfX, T(1.f), T(-1.f));
			}
			return 1 - 4 * simd::fmin(simd::fabs(phase - 0.25f), simd::fabs(phase - 1.25f));
		}
		case TIARE_SAW: {
			T x = phase + 0.5f;
			x -= simd::trunc(x);
			return analog ? -expCurve(x) : 2 * x - 1;
		}
		default:
			return simd::ifelse(phase < pulseWidth, T(1.f), T(-1.f));
	}
}

// The integral of a wave (not the square) over its distorted phase, from 0 to d (d in [0, 1]): closed forms of
// tiareWave's pieces (the digital sine's Pade taken as the sine it stands for).
// expCurveIntegral at 0.5 and 1, worked out once (F-1066: they were worked out again at every call)
inline const double* tiareExpCurveEnds() {
	static const double e[2] = {expCurveIntegral(0.5), expCurveIntegral(1.0)};
	return e;
}

inline double tiareWaveIntegral(int wave, bool analog, double d) {
	const double e05 = tiareExpCurveEnds()[0], e1 = tiareExpCurveEnds()[1];
	switch (wave) {
		case TIARE_SIN:
			if (analog) {
				if (d < 0.5) {
					const double t = d - 0.25;
					return d - 16.0 / 3.0 * (t * t * t + 0.015625);
				}
				const double t = d - 0.75;
				return 1.0 / 3.0 - ((d - 0.5) - 16.0 / 3.0 * (t * t * t + 0.015625));
			}
			return (1.0 - std::cos(2.0 * M_PI * d)) / (2.0 * M_PI);
		case TIARE_TRI:
			if (analog) {
				const double a = -(e1 - e05) / 2.0;
				const double b = a + e1 / 2.0;
				if (d < 0.25)
					return -(expCurveIntegral(2.0 * d + 0.5) - e05) / 2.0;
				if (d < 0.75)
					return a + expCurveIntegral(2.0 * d - 0.5) / 2.0;
				return b - expCurveIntegral(2.0 * d - 1.5) / 2.0;
			}
			if (d < 0.25)
				return 2.0 * d * d;
			if (d < 0.75)
				return 2.0 * d - 2.0 * d * d - 0.25;
			return 2.0 * (1.0 - d) * (1.0 - d);
		default:   // saw
			if (analog) {
				if (d < 0.5)
					return -(expCurveIntegral(d + 0.5) - e05);
				return -(e1 - e05) - expCurveIntegral(d - 0.5);
			}
			return d < 0.5 ? d * d : (1.0 - d) * (1.0 - d);
	}
}

// A wave's mean over a cycle with the phase distorted through (x, y): the phase spends x of the cycle on [0, y]
// and 1 - x on [y, 1], so (x / y) S (y) + ((1 - x) / (1 - y)) (S (1) - S (y)).
inline double tiareWaveMean(int wave, bool analog, double x, double y) {
	// S (1) per wave and mode, worked out once
	static const double s1s[3][2] = {
		{tiareWaveIntegral(0, false, 1.0), tiareWaveIntegral(0, true, 1.0)},
		{tiareWaveIntegral(1, false, 1.0), tiareWaveIntegral(1, true, 1.0)},
		{tiareWaveIntegral(2, false, 1.0), tiareWaveIntegral(2, true, 1.0)}};
	const double sy = tiareWaveIntegral(wave, analog, y), s1 = s1s[wave < 3 ? wave : 2][analog ? 1 : 0];
	return x / y * sy + (1.0 - x) / (1.0 - y) * (s1 - sy);
}

// Distorted phase: a line from (0, 0) to (x, y), then to (1, 1).
inline float tiareDistort(float p, float x, float y) {
	return p <= x ? p * y / x : y + (p - x) * (1.f - y) / (1.f - x);
}

// Inverse of tiareDistort.
inline float tiareUndistort(float d, float x, float y) {
	return d <= y ? d * x / y : x + (d - y) * (1.f - x) / (1.f - y);
}

// Same, for four lanes at once.
inline float_4 tiareDistort(float_4 p, float_4 x, float_4 y) {
	return simd::ifelse(p <= x, p * y / x, y + (p - x) * (1.f - y) / (1.f - x));
}

inline float_4 tiareUndistort(float_4 d, float_4 x, float_4 y) {
	return simd::ifelse(d <= y, d * x / y, x + (d - y) * (1.f - x) / (1.f - y));
}

template <typename T>
struct TiareOscillator {
	bool analog = false;
	bool soft = false;
	bool syncEnabled = false;
	bool lfo = false;
	int channels = 0;

	T phase = 0.f;
	T freq = 0.f;
	T pulseWidth = 0.5f;
	T distX = 0.5f;
	T distY = 0.5f;
	T syncDirection = 1.f;
	T lastSync = 0.f;

	// One corrector per wave, for the four lanes; each delays its wave by kKaiserBlepHalf
	// oversampled samples.
	bidoo::dsp::KaiserBlepCorrectorLanes<4> blep[TIARE_WAVES];
	// 2x decimator: bidoo-dsp's polyphase IIR half-band (8 coefficients, flat to 0.46 of the output
	// rate, -99 dB from 0.54). The 6-coefficient one before let through up to 0.58 of the output
	// rate, which folded back under Nyquist.
	bidoo::dsp::IirHalfBand<8, T> decimator[TIARE_WAVES];
	T decimatorCoefs[8];
	// After it, a double zero at Nyquist with its poles at -0.9 (-0.16 dB at 20 kHz at 48 kHz):
	// a half-band is 3 dB down at Nyquist itself, so a harmonic just above it (C6's 23rd, 24.07
	// kHz) came back just under it (23.93 kHz) almost whole; now 42 dB down.
	T nyquist1[TIARE_WAVES] = {}, nyquist2[TIARE_WAVES] = {};
	dsp::TRCFilter<T> sqrFilter;
	T out[TIARE_WAVES];
	// At the audio rate every wave but the square is centred: its mean over a cycle at this X, Y
	// taken off (worked out again when X, Y or the mode change), then scaled to stay within +-5 V
	// before band limiting, as VCV's voltage standards ask of audio: every wave spans [-1, 1] at any
	// X, Y (the distortion only moves where), so centred on a mean m it spans [-1 - m, 1 - m] and
	// 1 / (1 + |m|) brings its farther peak back to 1. The analog square, centred by its AC coupling,
	// gets the same from its own mean (worked out each step: the pulse width moves). LFO mode keeps
	// the waves as they are.
	T dcOffset[TIARE_WAVES] = {};
	T dcScale[TIARE_WAVES] = {1.f, 1.f, 1.f, 1.f};
	// the DIST and mode each wave's correction was worked out for (per lane): only the waves in use and the
	// lanes playing are worked out again when DIST moves (F-1066)
	T dcX[TIARE_WAVES], dcY[TIARE_WAVES];
	bool dcAnalog[TIARE_WAVES][4] = {};
	bool dcValid[TIARE_WAVES][4] = {};
	// the waves in use at the last audio-rate step: one that comes back starts from silence
	int prevWaves = 0;

	TiareOscillator() {
		for (int k = 0; k < 8; k++)
			decimatorCoefs[k] = bidoo::dsp::IirHalfBandCoefs<8, 40>::c[k];
	}

	void setPitch(T pitch, int factor) {
		lfo = factor != 1;
		freq = dsp::FREQ_C4 * dsp::exp2_taylor5(pitch + 30) / 1073741824 / factor;
	}

	void setPulseWidth(T pw) {
		pulseWidth = simd::clamp(pw, 0.01f, 0.99f);
	}

	float laneWave(int wave, int i, float p) {
		p -= std::floor(p);
		return tiareWave<float>(wave, tiareDistort(p, distX[i], distY[i]), analog, pulseWidth[i]);
	}

	// The same in double, for the corrections' values and slopes: they are read a hundredth of
	// the room to the next event beside an event, which in float can round onto (or past) the
	// event itself when two events lie close (the saw's reset next to the knee at X): the slope
	// came out in the hundreds of thousands and the ramp put hundreds of volts out (F-084).
	double laneWaveD(int wave, int i, double p) {
		p -= std::floor(p);
		const double x = distX[i], y = distY[i];
		const double d = p <= x ? p * y / x : y + (p - x) * (1.0 - y) / (1.0 - x);
		return tiareWave<double>(wave, d, analog, (double)pulseWidth[i]);
	}

	// the DC of each wave in use (bit mask `waves`) at each playing lane's DIST; the square has none
	void updateDc(int waves) {
		const int lanes = std::max(1, std::min(channels, 4));
		for (int w = 0; w < TIARE_WAVES; w++) {
			if (w == TIARE_SQR || !(waves & (1 << w)))
				continue;
			for (int i = 0; i < lanes; i++) {
				if (dcValid[w][i] && dcAnalog[w][i] == analog && distX[i] == dcX[w][i] && distY[i] == dcY[w][i])
					continue;
				dcValid[w][i] = true;
				dcAnalog[w][i] = analog;
				dcX[w][i] = distX[i];
				dcY[w][i] = distY[i];
				// a lane at the same DIST as one before it (DIST from the knob: all of them) takes its result
				int same = -1;
				for (int j = 0; j < i && same < 0; j++)
					if (distX[j] == distX[i] && distY[j] == distY[i])
						same = j;
				if (same >= 0) {
					dcOffset[w][i] = dcOffset[w][same];
					dcScale[w][i] = dcScale[w][same];
					continue;
				}
				const double m = tiareWaveMean(w, analog, distX[i], distY[i]);
				dcOffset[w][i] = (float)m;
				dcScale[w][i] = (float)(1.0 / (1.0 + std::fabs(m)));
			}
		}
	}

	// How far from phase th, towards side (+1 above, -1 below), the next event of wave w of lane i
	// lies (at most a cycle). th is one of eventPhases' own values (or a sync point).
	double room(int w, int i, double th, double side) {
		double ev[4];
		const int n = eventPhases(w, i, ev);
		return room(ev, n, th, side);
	}

	// The same from a list eventPhases gave.
	static double room(const double* ev, int n, double th, double side) {
		double best = 1.0;
		for (int k = 0; k < n; k++) {
			double d = side > 0.0 ? ev[k] - th : th - ev[k];
			d -= std::floor(d);
			if (d > kSame)
				best = std::min(best, d);
		}
		return best;
	}

	// Wave w of lane i on one side of phase th (side +1 above, -1 below): its value there and its
	// slope against the phase, from three points just beside th (second order), all closer to th
	// than a third of the way to the next event that side, so none lies past one. In double, at an
	// event as eventPhases finds it in double: in float the nearest point, a hundredth of the room
	// away, rounded onto the event or across it when two events lay close (the saw's reset beside
	// the knee at X), and the slope came out in the hundreds of thousands: hundreds of volts (F-084).
	void sideOf(int w, int i, double th, double side, float& value, float& slope) {
		sideOf(w, i, th, side, room(w, i, th, side), value, slope);
	}

	// The same with the room that side already known.
	void sideOf(int w, int i, double th, double side, double roomSide, float& value, float& slope) {
		const double h = std::min(1e-3, roomSide / 3.0), e = 0.01 * h;
		const double a = laneWaveD(w, i, th + side * e);
		const double b = laneWaveD(w, i, th + side * (e + h));
		const double c = laneWaveD(w, i, th + side * (e + 2.0 * h));
		const double s = side * (-3.0 * a + 4.0 * b - c) / (2.0 * h);
		slope = (float)s;
		value = (float)(a - side * s * e);
	}

	// Events of one lane closer than this (in cycles) are one event.
	static constexpr double kSame = 1e-9;

	// The phases where wave w jumps or turns a corner, in double: its own (saw reset, square edges,
	// triangle tips) and the distortion's knees (at X, and at 0) when X and Y differ.
	int eventPhases(int w, int i, double* th) {
		const double x = distX[i], y = distY[i];
		double d[4];
		int n = 0;
		if (w == TIARE_SAW)
			d[n++] = 0.5;
		else if (w == TIARE_SQR) {
			d[n++] = pulseWidth[i];
			d[n++] = 0.0;
		}
		else if (w == TIARE_TRI) {
			d[n++] = 0.25;
			d[n++] = 0.75;
		}
		if (w != TIARE_SQR && std::fabs(distX[i] - distY[i]) > 1e-6f) {   // as scanEventsLanes
			d[n++] = y;
			d[n++] = 0.0;
		}
		int m = 0;
		for (int k = 0; k < n; k++) {
			const double p = d[k] <= y ? d[k] * x / y : x + (d[k] - y) * (1.0 - x) / (1.0 - y);
			bool seen = false;
			for (int j = 0; j < m; j++)
				seen = seen || std::fabs(th[j] - p) <= kSame;
			if (!seen)
				th[m++] = p;
		}
		return m;
	}

	// A band-limited step for the jump and a band-limited ramp for the change of slope of wave w,
	// lane i, at the event at phase th (one of eventPhases'), met moving by dp per oversampled
	// sample, `since` samples ago. The square is flat: its edges are steps of exactly 2 (down at the
	// pulse width, up at 0), no ramp.
	void correct(int w, int i, double th, float dp, float since) {
		const float dir = dp > 0.f ? 1.f : -1.f;
		if (w == TIARE_SQR) {
			const double pwEdge = tiareUndistort(pulseWidth[i], distX[i], distY[i]);
			blep[w].step(i, dir * (std::fabs(th - pwEdge) < std::fabs(th) ? -2.f : 2.f), since);
			return;
		}
		double ev[4];
		const int n = eventPhases(w, i, ev);
		const double below = room(ev, n, th, -1.0), above = room(ev, n, th, 1.0);
		float vb, sb, va, sa;
		sideOf(w, i, th, -1.0, below, vb, sb);
		sideOf(w, i, th, 1.0, above, va, sa);
		blep[w].step(i, dir * (va - vb), since);
		// The ramp only where the wave runs on without an event for an oversampled step each side: a
		// piece shorter than that (X or Y near an end at a high note) is a burst no ramp describes,
		// and its corners' ramps (up to a hundred a sample, the piece bending back within it) left up
		// to 35 V of residue on a steady note (F-084); without them, as in 2.7.12, it is aliased.
		if (below >= std::fabs(dp) && above >= std::fabs(dp))
			limitedRamp(w, i, (sa - sb) * std::fabs(dp), since);
	}

	// A ramp of at most the wave's whole span (2) a sample. A sync ramp takes the slopes at the
	// sync point and where the phase goes on (0 for a hard sync), which can lie on a piece as steep
	// as a hundred a sample: unlimited, a noisy or fast sync at a high note put out up to 75 V
	// (F-084). The corners' ramps get the same limit (X, Y and the pitch moving can make a short
	// piece's two corners decide differently).
	void limitedRamp(int w, int i, float amount, float since) {
		blep[w].ramp(i, math::clamp(amount, -2.f, 2.f), since);
	}

	// A crossing scanEventsLanes found in float at th, corrected at its phase in double: a knee (own
	// < 0) is at X or 0, exact in float; the wave's own event (own: its place on the distorted phase)
	// is worked out again in double, and takes with it the knees scanEventsLanes left out for lying
	// within 1e-6 of it (the same test, in float, so each event is corrected once and only once).
	void correctNear(int w, int i, float th, float own, float dp, float since) {
		if (w == TIARE_SQR || own < 0.f) {
			correct(w, i, th, dp, since);
			return;
		}
		const double x = distX[i], y = distY[i], o = own;
		const double te = o <= y ? o * x / y : x + (o - y) * (1.0 - x) / (1.0 - y);
		correct(w, i, te, dp, since);
		if (std::fabs(distX[i] - distY[i]) > 1e-6f)
			for (float k : {distX[i], 0.f})
				if (std::fabs(th - k) <= 1e-6f && std::fabs(te - k) > kSame)
					correct(w, i, k, dp, since);
	}

	// The events met while lane i moves from p over span (one direction, no wrap of more than one
	// cycle). t0 and tLen place this segment inside the oversampled step; dp is the lane's phase
	// increment per oversampled sample (signed).
	void scanEvents(int i, float p, float span, float t0, float tLen, float dp, int waves) {
		if (span == 0.f)
			return;
		for (int w = 0; w < TIARE_WAVES; w++) {
			if (!(waves & (1 << w)))
				continue;
			double ev[4];
			const int n = eventPhases(w, i, ev);
			for (int k = 0; k < n; k++) {
				const float th = (float)ev[k];
				float delta = span > 0.f ? th - p : p - th;
				delta -= std::floor(delta);
				if (delta == 0.f || delta > std::fabs(span))
					continue;
				const float when = t0 + tLen * delta / std::fabs(span);
				correct(w, i, ev[k], dp, 1.f - when);
			}
		}
	}

	// Same as scanEvents for the lanes in laneMask, all moving by their whole deltaPhase: the
	// crossings are found for the four lanes at once, and only the lanes that meet one are
	// handled one by one (eventPhases' list, as vectors).
	void scanEventsLanes(T p, T span, int laneMask, int waves) {
		const T forward = span > 0.f;
		const T dist = simd::fabs(span);
		const T knee = simd::fabs(distX - distY) > 1e-6f;
		const T all = T::mask();
		for (int w = 0; w < TIARE_WAVES; w++) {
			if (!(waves & (1 << w)))
				continue;
			T th[4], valid[4];
			float own[4] = {-1.f, -1.f, -1.f, -1.f};   // an own event's place on the distorted phase
			int n = 0;
			if (w == TIARE_SAW) {
				own[n] = 0.5f;
				th[n] = tiareUndistort(T(0.5f), distX, distY);
				valid[n++] = all;
			}
			else if (w == TIARE_SQR) {
				th[n] = tiareUndistort(pulseWidth, distX, distY);
				valid[n++] = all;
				th[n] = 0.f;
				valid[n++] = simd::fabs(th[0]) > 1e-6f;
			}
			else if (w == TIARE_TRI) {
				own[n] = 0.25f;
				th[n] = tiareUndistort(T(0.25f), distX, distY);
				valid[n++] = all;
				own[n] = 0.75f;
				th[n] = tiareUndistort(T(0.75f), distX, distY);
				valid[n++] = all;
			}
			if (w != TIARE_SQR) {
				// the knees at X and at 0, unless the wave has its own event there already
				const int owns = n;
				for (T k : {distX, T(0.f)}) {
					T v = knee;
					for (int j = 0; j < owns; j++)
						v = v & (simd::fabs(th[j] - k) > 1e-6f);
					th[n] = k;
					valid[n++] = v;
				}
			}
			for (int k = 0; k < n; k++) {
				T delta = simd::ifelse(forward, th[k] - p, p - th[k]);
				delta -= simd::floor(delta);
				int hits = simd::movemask(valid[k] & (delta > 0.f) & (delta <= dist)) & laneMask;
				for (int i = 0; hits; i++, hits >>= 1) {
					if (hits & 1)
						correctNear(w, i, th[k][i], own[k], span[i], 1.f - delta[i] / dist[i]);
				}
			}
		}
	}

	// LFO mode: one step at the sample rate, the waves as they are (no band limiting, no
	// oversampling); a sync restarts (hard) or turns back (soft) the phase
	void processLfo(float sampleTime, T syncValue, int waves) {
		prevWaves = 0;   // back at the audio rate, every wave starts clean
		T deltaPhase = simd::clamp(freq * sampleTime, 1e-9f, 0.35f);
		if (syncEnabled) {
			T sync = (lastSync <= 0.f) & (syncValue > 0.f);
			int syncMask = simd::movemask(sync) & ((1 << channels) - 1);
			if (syncMask) {
				if (soft)
					syncDirection = simd::ifelse(sync, -syncDirection, syncDirection);
				else
					phase = simd::ifelse(sync, T(0.f), phase);
			}
		}
		lastSync = syncValue;
		if (soft)
			deltaPhase *= syncDirection;
		else
			syncDirection = 1.f;
		phase += deltaPhase;
		phase -= simd::floor(phase);
		T distorted = tiareDistort(phase, distX, distY);
		for (int w = 0; w < TIARE_WAVES; w++) {
			if (waves & (1 << w))
				out[w] = tiareWave<T>(w, distorted, analog, pulseWidth);
		}
	}

	// waves: bit mask of the outputs in use.
	void process(float sampleTime, T syncValue, int waves) {
		if (lfo) {
			processLfo(sampleTime, syncValue, waves);
			return;
		}
		// a wave plugged in again (or back from LFO mode) starts from silence, not from what its
		// corrector, decimator and filters held when it stopped
		const int fresh = waves & ~prevWaves;
		prevWaves = waves;
		for (int w = 0; w < TIARE_WAVES; w++) {
			if (!(fresh & (1 << w)))
				continue;
			blep[w].reset();
			decimator[w] = {};
			nyquist1[w] = nyquist2[w] = 0.f;
			if (w == TIARE_SQR)
				sqrFilter.reset();
		}
		updateDc(waves);
		float dt = sampleTime * 0.5f;
		T sub[TIARE_WAVES][2];
		T syncStart = lastSync;
		lastSync = syncValue;
		const int laneMask = (1 << channels) - 1;

		for (int s = 0; s < 2; s++) {
			T syncFrom = syncStart + (syncValue - syncStart) * (s * 0.5f);
			T syncTo = syncStart + (syncValue - syncStart) * ((s + 1) * 0.5f);

			T deltaPhase = simd::clamp(freq * dt, 1e-7f, 0.35f);
			if (soft)
				deltaPhase *= syncDirection;
			else
				syncDirection = 1.f;

			int syncMask = 0;
			T syncCrossing = 0.f;
			if (syncEnabled) {
				// Rising through 0 V, including from a gate resting at exactly 0 V.
				T sync = (syncFrom <= 0.f) & (syncTo > 0.f);
				syncMask = simd::movemask(sync) & laneMask;
				syncCrossing = simd::clamp(-syncFrom / simd::fmax(syncTo - syncFrom, 1e-9f), 1e-6f, 1.f);
			}

			for (int w = 0; w < TIARE_WAVES; w++) {
				if (waves & (1 << w))
					blep[w].advance();
			}

			T newPhase = phase + deltaPhase;
			scanEventsLanes(phase, deltaPhase, laneMask & ~syncMask, waves);
			for (int i = 0; syncMask >> i; i++) {
				if (!(syncMask & (1 << i)))
					continue;
				const float p = phase[i];
				const float d = deltaPhase[i];
				const float sc = syncCrossing[i];
				const float at = p + d * sc;
				scanEvents(i, p, d * sc, 0.f, sc, d, waves);
				if (soft) {
					// Soft sync: the phase turns back at the crossing, every slope flips there.
					for (int w = 0; w < TIARE_SQR; w++) {   // the square is flat: nothing to turn back
						if (!(waves & (1 << w)))
							continue;
						float v, sl;
						sideOf(w, i, at, d > 0.f ? -1.0 : 1.0, v, sl);
						limitedRamp(w, i, -2.f * sl * d, 1.f - sc);
					}
					scanEvents(i, at, -d * (1.f - sc), sc, 1.f - sc, -d, waves);
					syncDirection[i] = -syncDirection[i];
					newPhase[i] = at - d * (1.f - sc);
				}
				else {
					// Hard sync: back to the start of the cycle (d > 0 here).
					for (int w = 0; w < TIARE_WAVES; w++) {
						if (!(waves & (1 << w)))
							continue;
						// the values right at the sync point and at 0, wherever the events lie
						blep[w].step(i, laneWave(w, i, 0.f) - laneWave(w, i, at), 1.f - sc);
						if (w == TIARE_SQR)
							continue;
						float vb, sb, va, sa;
						sideOf(w, i, at, -1.0, vb, sb);
						sideOf(w, i, 0.0, 1.0, va, sa);
						limitedRamp(w, i, (sa - sb) * d, 1.f - sc);
					}
					const float restart = (1.f - sc) * d;
					scanEvents(i, 0.f, restart, sc, 1.f - sc, d, waves);
					newPhase[i] = restart;
				}
			}
			phase = newPhase - simd::floor(newPhase);

			T distorted = tiareDistort(phase, distX, distY);

			for (int w = 0; w < TIARE_WAVES; w++) {
				if (!(waves & (1 << w)))
					continue;
				float lanes[4];
				(tiareWave<T>(w, distorted, analog, pulseWidth) - dcOffset[w]).store(lanes);
				blep[w].push(lanes);
				blep[w].pull(lanes);
				sub[w][s] = T::load(lanes);
			}
		}

		for (int w = 0; w < TIARE_WAVES; w++) {
			if (waves & (1 << w)) {
				const T x = decimator[w].down(decimatorCoefs, sub[w][0], sub[w][1]);
				// transposed direct form II of 0.9025 (1 + z^-1)^2 / (1 + 0.9 z^-1)^2 (unity at DC)
				const T y = 0.9025f * x + nyquist1[w];
				nyquist1[w] = 1.805f * x - 1.8f * y + nyquist2[w];
				nyquist2[w] = 0.9025f * x - 0.81f * y;
				out[w] = y * dcScale[w];
			}
		}

		// Analog square: AC-coupled like a real VCO, but not in LFO mode; high for u of the cycle (the
		// pulse width's place on the undistorted phase), so centred on 2 u - 1 and scaled as the others.
		if (analog && !lfo && (waves & (1 << TIARE_SQR))) {
			sqrFilter.setCutoffFreq(20.f * sampleTime);
			sqrFilter.process(out[TIARE_SQR]);
			const T u = tiareUndistort(pulseWidth, distX, distY);
			out[TIARE_SQR] = sqrFilter.highpass() * 0.95f / (1.f + simd::fabs(2.f * u - 1.f));
		}
	}
};

} // namespace tiare
