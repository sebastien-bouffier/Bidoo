// mIXeTTe's audio engine. See MixetteEngine.hpp.
//
// A filter runs only while its knob is out of the centre zone: in the zone the samples pass untouched, bit for
// bit. Every gain and every filter setting moves along a ramp inside the block, and a change of filter type
// fades the new filter in while the old one, its settings frozen, fades out under it: the unfiltered signal never
// shows in between. Where the knob's two halves are different filters, the knob passes the centre, so the old
// one fades out to the untouched signal and the new one starts from there. No click and no zipper noise.
#include "MixetteEngine.hpp"

#include "bidoo/dsp/core/IdleGate.h"
#include "bidoo/dsp/dynamics/CharacterCompressor.h"
#include "bidoo/dsp/filters/DiodeLadder.h"
#include "bidoo/dsp/filters/VoiceFilters.h"

#include <algorithm>
#include <cmath>
#include <complex>
#include <cstdint>
#include <type_traits>
#include <vector>

namespace mixette {

namespace vf = bidoo::dsp::voicefilters;
using bidoo::dsp::DiodeLadder;
using vf::SvfC;
using vf::SvfS;
using bidoo::dsp::CharacterCompressor;

namespace {

const char* const kCodes[kTypes] = {"DJ12", "DJ24", "LADD", "BAND", "PHAS", "COMB", "VOWL", "SCRM"};
const char* const kNames[kTypes] = {"DJ 12", "DJ 24", "LADDER", "BAND", "PHASER", "COMB", "VOWEL", "SCREAM"};

using Phaser6 = vf::Phaser<6, false>;
using Comb = vf::FilteredComb<vf::CombLoop::Low, false>;
using Vowels = vf::FormantBank<vf::kFemaleVowels>;
using ScreamLow = vf::Scream<false>;
using ScreamBand = vf::Scream<true>;

constexpr float kDead = 0.06f; // half width of the knob's centre zone
constexpr float kSqrt2 = 1.41421356f;
constexpr float kHalfPi = 1.57079633f;
constexpr int kMaxP = 9;
// how many numbers describe each type's filter (see design)
constexpr int kCount[kTypes] = {2, 2, 4, 4, 7, 5, 9, 4};

// The diode ladder, set as bidoo-dsp's acid voice sets it.
constexpr double kLadderBend = 0.9;
constexpr double kLadderAsymmetry = 0.15;
constexpr float kLadderPass = 1.055f; // measured: the ladder passes 1.055 / (1 + feedback) below its corner

inline float clamp01(float v) { return v > 0.f ? (v < 1.f ? v : 1.f) : 0.f; } // not a number: 0
inline int clampType(int t) { return t < 0 || t >= kTypes ? 0 : t; }
// 0 at the edge of the centre zone, 1 at the end of the knob's course
inline float travel(float x) { return std::max(0.f, (std::fabs(x) - kDead) / (1.f - kDead)); }

// The types whose two halves are different filters: crossing the centre swaps the filter.
inline bool sided(int type) { return type == kDj12 || type == kDj24 || type == kLadder || type == kScream; }

// How much of the filtered signal replaces the dry one. Types that are not transparent when just engaged come in
// along the first part of the course.
inline float depthOf(int type, float x)
{
	const float a = travel(x);
	if (a <= 0.f)
		return 0.f;
	switch (type) {
		case kLadder: return std::min(1.f, 8.f * a);
		case kPhaser: return std::min(1.f, 4.f * a);
		case kVowel: return std::min(1.f, 2.5f * a);
		case kScream: return std::min(1.f, (x > 0.f ? 2.5f : 5.f) * a);
		default: return 1.f;
	}
}

// ---- Where the knob puts each filter (shared by the audio and by the drawn curve)
inline void djPoint(float x, float res, float& hz, float& k)
{
	const float a = travel(x);
	hz = x > 0.f ? 20.f * std::pow(1000.f, a) : 20000.f * std::pow(1000.f, -a); // right: high-pass up, left: low-pass down
	k = kSqrt2 - 1.3f * res * std::min(1.f, 10.f * a);
}
inline void bandPoint(float x, float res, float& lowPassHz, float& highPassHz, float& k)
{
	const float a = travel(x);
	const float octaves = 10.f * (1.f - a) * (1.f - a) + 1.f;
	const float centre = 632.f * std::pow((x > 0.f ? 4000.f : 150.f) / 632.f, a);
	lowPassHz = centre * std::pow(2.f, 0.5f * octaves);
	highPassHz = centre * std::pow(2.f, -0.5f * octaves);
	k = kSqrt2 - 1.f * res * std::min(1.f, 10.f * a); // two resonant edges close together: less each than the DJ filters
}
inline float ladderHz(float x) { return 20000.f * std::pow(30.f / 20000.f, travel(x)); }
// left: clean, right: acid (more feedback, driven). The feedback never goes under 2: below, this ladder loses
// its bass (-5 dB at 60 Hz) and its top, as the bass machine it models does, and a mixer must not.
inline float ladderFeedback(float x, float res) { return x > 0.f ? 6.f + 10.5f * res : 2.f + 10.f * res; }
inline float ladderDrive(float x) { return x > 0.f ? 1.5f : 0.5f; }
// The ladder's core runs at about 192 kHz at every host rate, as bidoo-dsp's acid voice runs it: 4 x at 44.1 and
// 48 kHz, 2 x at 88.2 and 96 kHz, 1 x above. Each step of the core costs about 60 ns, so the factor is the filter's
// cost. Measured at 48 kHz against 8 x (the strongest fold-back line under 20 kHz, against 5 V, tones of 110 Hz to
// 18.8 kHz): the clean half is the same, -100 dB or less; the acid half is the same on saws and squares at 5 V and
// on sines up to 9.4 kHz, -97 dB or less, and comes to -60 dB on a full-level sine of 12 to 19 kHz, where fiLTRe's
// ladder and LIMBO's are at -23 and -28 dB. `high` doubles the factor (8, 4, 2: bidoo-dsp's DiodeLadder8x at 48 kHz)
// for that last margin, at twice the cost.
inline int ladderFactor(double fs, bool high) { return (fs >= 176000.0 ? 1 : fs >= 88000.0 ? 2 : 4) * (high ? 2 : 1); }
inline float phaserHz(float x) { return 1000.f * std::pow(10.f, x > 0.f ? travel(x) : -travel(x)); }
inline float combHz(float x) { return 400.f * std::pow(2.f, 3.5f * x); }
inline float combRes(float x, float res) { return std::min(1.f, 3.f * travel(x)) * (0.55f + 0.45f * res); }
inline float screamHz(float x) { return x > 0.f ? 200.f * std::pow(40.f, travel(x)) : 20000.f * std::pow(60.f / 20000.f, travel(x)); }
inline float screamRes(float res) { return 0.3f + 0.7f * res; }

inline float svfG(const SvfC& c) { return c.a2 / c.a1; }

// The numbers that describe the filter at this knob position. They are what glides from block to block.
void design(int type, float x, float res, double fs, int ladderTimes, float* p)
{
	res = clamp01(res);
	vf::Settings s;
	s.fs = fs;
	s.res = res;
	s.morph = 0.f;
	s.drive = 0.f;
	switch (type) {
		case kDj12:
		case kDj24: {
			float hz, k;
			djPoint(x, res, hz, k);
			p[0] = vf::prewarp(fs, hz);
			p[1] = k;
			break;
		}
		case kBand: {
			float lo, hi, k;
			bandPoint(x, res, lo, hi, k);
			p[0] = vf::prewarp(fs, lo);
			p[1] = k;
			p[2] = vf::prewarp(fs, hi);
			p[3] = k;
			break;
		}
		case kLadder: {
			const float K = ladderFeedback(x, res);
			const float drive = ladderDrive(x);
			p[0] = (float) DiodeLadder::gainForResonance(ladderHz(x), fs * ladderTimes);
			p[1] = K;
			p[2] = drive;
			p[3] = (1.f + K) / (kLadderPass * drive); // the level below the corner stays the input's
			break;
		}
		case kPhaser: {
			Phaser6::Coeffs c;
			s.cutoffHz = phaserHz(x);
			s.morph = 0.5f;
			Phaser6::design(c, s);
			for (int i = 0; i < 6; i++)
				p[i] = c.G[i];
			p[6] = c.fb;
			break;
		}
		case kComb: {
			Comb::Coeffs c;
			s.cutoffHz = combHz(x);
			s.res = combRes(x, res);
			s.morph = 0.3f;
			Comb::design(c, s);
			p[0] = c.delay;
			p[1] = c.fb;
			p[2] = c.gLow;
			p[3] = c.gHigh;
			p[4] = c.out;
			break;
		}
		case kVowel: {
			Vowels::Coeffs c;
			s.cutoffHz = 1000.f;
			s.morph = 0.5f + 0.5f * x; // A at the left end, U at the right end
			Vowels::design(c, s);
			// Three narrow bands keep little of a full mix (7 to 14 dB less, the more resonance the less): most of
			// it is given back, so that the vowel speaks at the level of the track instead of ducking it.
			const float makeUp = std::pow(10.f, (4.5f + 5.5f * std::pow(res, 0.6f)) / 20.f);
			for (int b = 0; b < 3; b++) {
				p[b] = svfG(c.band[b]);
				p[3 + b] = c.band[b].k;
				p[6 + b] = c.gain[b] * makeUp;
			}
			break;
		}
		default: { // kScream: a low-pass on the left, a band on the right; both have the same four numbers
			ScreamLow::Coeffs c;
			s.cutoffHz = screamHz(x);
			s.res = screamRes(res);
			s.morph = 0.4f + 0.6f * travel(x);
			s.drive = 0.5f;
			ScreamLow::design(c, s);
			p[0] = svfG(c.svf);
			p[1] = c.svf.k;
			p[2] = c.fb;
			p[3] = c.beta;
			break;
		}
	}
}

// The coefficients the per-sample code reads, made from design's numbers.
struct Kern {
	SvfC svf[2];
	Phaser6::Coeffs phaser;
	Comb::Coeffs comb;
	Vowels::Coeffs vowel;
	ScreamLow::Coeffs screamLow;
	ScreamBand::Coeffs screamBand;
	double ladderG = 0.0, ladderK = 0.0;
	float ladderIn = 1.f, ladderOut = 1.f;
};

inline void build(Kern& k, int type, int side, const float* p)
{
	switch (type) {
		case kDj12:
			k.svf[0] = SvfC::make(p[0], p[1]);
			break;
		case kDj24: // two stages: the resonance on the first, the second flat
			k.svf[0] = SvfC::make(p[0], p[1]);
			k.svf[1] = SvfC::make(p[0], kSqrt2);
			break;
		case kBand:
			k.svf[0] = SvfC::make(p[0], p[1]);
			k.svf[1] = SvfC::make(p[2], p[3]);
			break;
		case kLadder:
			k.ladderG = p[0];
			k.ladderK = p[1];
			k.ladderIn = p[2];
			k.ladderOut = p[3];
			break;
		case kPhaser:
			for (int i = 0; i < 6; i++)
				k.phaser.G[i] = p[i];
			k.phaser.fb = p[6];
			break;
		case kComb:
			k.comb.delay = p[0];
			k.comb.fb = p[1];
			k.comb.gLow = p[2];
			k.comb.gHigh = p[3];
			k.comb.out = p[4];
			break;
		case kVowel:
			for (int b = 0; b < 3; b++) {
				k.vowel.band[b] = SvfC::make(p[b], p[3 + b]);
				k.vowel.gain[b] = p[6 + b];
			}
			break;
		default:
			if (side) {
				k.screamBand.svf = SvfC::make(p[0], p[1]);
				k.screamBand.fb = p[2];
				k.screamBand.beta = p[3];
			}
			else {
				k.screamLow.svf = SvfC::make(p[0], p[1]);
				k.screamLow.fb = p[2];
				k.screamLow.beta = p[3];
			}
			break;
	}
}

// bidoo-dsp's diode ladder core between its half-bands, as DiodeLadder8x chains them (the same filters in the same
// order: at 8 x it computes what DiodeLadder8x does), with the factor asked for. Like DiodeLadder8x it rests on
// silence: after 4.5 s of exact zeros (the core's slowest pole, 20 times over) zeros in give zeros out and no work.
struct Ladder {
	using C8 = bidoo::dsp::IirHalfBandCoefs<8, 40>;
	using C4 = bidoo::dsp::IirHalfBandCoefs<4, 250>;
	DiodeLadder core;
	bidoo::dsp::IirHalfBand<8> up2, down2;
	bidoo::dsp::IirHalfBand<4> up4, down4, up8, down8;
	bidoo::dsp::IdleGate idle;
	std::int64_t tail = 0;
	double rate = 0.0;
	int factor = 0;

	// At the host's rate fs, the core `times` faster (1, 2, 4 or 8). Control rate: the core's sections are set again
	// when either changed. The ladder starts from silence.
	void prepare(double fs, int times)
	{
		if (fs != rate || times != factor) {
			rate = fs;
			factor = times;
			core.prepare(fs * factor);
			core.setNonlinearity(kLadderBend, kLadderAsymmetry);
		}
		tail = (std::int64_t) (4.5 * fs);
		reset();
	}
	// The menu changed the core's factor while this ladder plays (F-1518): the core moves to its new rate with its
	// state (bidoo-dsp's setRate, no reset: a fresh core took the coupling capacitors' 0.22 s to settle), and the
	// half-bands the old factor left out start from silence. Control rate.
	void setFactor(int times)
	{
		if (times == factor)
			return;
		core.setRate(rate * times);
		if (factor < 2 && times >= 2)
			up2 = down2 = {};
		if (factor < 4 && times >= 4)
			up4 = down4 = {};
		if (factor < 8 && times >= 8)
			up8 = down8 = {};
		factor = times;
	}
	void reset()
	{
		idle.reset();
		clear();
	}
	void clear()
	{
		core.reset();
		up2 = {};
		down2 = {};
		up4 = {};
		down4 = {};
		up8 = {};
		down8 = {};
	}
	inline float process(float x, double g, double K)
	{
		if (idle.skip(&x, nullptr, 1, tail))
			return 0.f;
		if (idle.fellAsleep())
			clear(); // what is left is under -170 dB: it wakes as a fresh one
		if (factor == 1)
			return (float) core.process(x, g, K);
		float a[2], b[4], u[8];
		float* w = a;
		up2.up(C8::c, x, a[0], a[1]);
		if (factor > 2) {
			for (int i = 0; i < 2; i++)
				up4.up(C4::c, a[i], b[2 * i], b[2 * i + 1]);
			w = b;
		}
		if (factor > 4) {
			for (int i = 0; i < 4; i++)
				up8.up(C4::c, b[i], u[2 * i], u[2 * i + 1]);
			w = u;
		}
		for (int i = 0; i < factor; i++)
			w[i] = (float) core.process(w[i], g, K);
		if (factor > 4)
			for (int i = 0; i < 4; i++)
				b[i] = down8.down(C4::c, u[2 * i], u[2 * i + 1]);
		if (factor > 2)
			for (int i = 0; i < 2; i++)
				a[i] = down4.down(C4::c, b[2 * i], b[2 * i + 1]);
		return down2.down(C8::c, a[0], a[1]);
	}
};

// One channel's filter memory, for every type.
struct Chan {
	SvfS s[2];
	Phaser6::State phaser;
	Comb::State comb;
	Vowels::State vowel;
	ScreamLow::State screamLow;
	ScreamBand::State screamBand;
	Ladder ladder;

	void reset(int type)
	{
		switch (type) {
			case kLadder: ladder.reset(); break;
			case kPhaser: phaser.reset(); break;
			case kComb: comb.reset(); break;
			case kVowel: vowel.reset(); break;
			case kScream:
				screamLow.reset();
				screamBand.reset();
				break;
			default:
				s[0].reset();
				s[1].reset();
				break;
		}
	}
};

// A change of type copies the channels on the audio thread: no memory of their own
static_assert(std::is_trivially_copyable<Chan>::value, "Chan is copied on the audio thread");

inline float tick(Chan& ch, const Kern& k, int type, int side, float x)
{
	switch (type) {
		case kDj12: {
			const auto o = ch.s[0].tick(x, k.svf[0]);
			return side ? o.hp : o.lp;
		}
		case kDj24: {
			const auto a = ch.s[0].tick(x, k.svf[0]);
			const auto b = ch.s[1].tick(side ? a.hp : a.lp, k.svf[1]);
			return side ? b.hp : b.lp;
		}
		case kBand:
			return ch.s[1].tick(ch.s[0].tick(x, k.svf[0]).lp, k.svf[1]).hp;
		case kLadder:
			return ch.ladder.process(x * k.ladderIn, k.ladderG, k.ladderK) * k.ladderOut;
		case kPhaser:
			return Phaser6::process(ch.phaser, k.phaser, x);
		case kComb:
			return Comb::process(ch.comb, k.comb, x);
		case kVowel:
			return Vowels::process(ch.vowel, k.vowel, x);
		default:
			return side ? ScreamBand::process(ch.screamBand, k.screamBand, x) : ScreamLow::process(ch.screamLow, k.screamLow, x);
	}
}

struct Rates {
	double fs = 48000.0;
	float gainCoef = 1.f;  // 5 ms, per block
	float knobCoef = 1.f;  // 10 ms, per block
	float mixStep = 1.f;   // the dry/filtered blend crosses its whole range in 5 ms
	int ladderTimes = 4;   // the ladder's core against the host's rate, for a ladder that starts now
	float meterFall = 0.f; // per block
};

// A gain that follows its target with a 5 ms time constant and moves on a line inside the block.
struct Ramp {
	float cur = 0.f, end = 0.f, inc = 0.f;
	void set(float target, float coef)
	{
		if (coef >= 1.f) { // straight to its place, with no ramp
			cur = end = target;
			inc = 0.f;
			return;
		}
		cur = end;
		const float d = target - end;
		end = std::fabs(d) < 1e-5f ? target : end + coef * d;
		inc = (end - cur) * (1.f / kBlock);
	}
	float next()
	{
		cur += inc;
		return cur;
	}
	bool live() const { return cur != 0.f || end != 0.f; }
	// To a target that is smoothed already: there by the block's end, on a line.
	void to(float target)
	{
		cur = end;
		end = target;
		inc = (end - cur) * (1.f / kBlock);
	}
	bool at(float v) const { return cur == v && end == v; }
};

// One filter: a track's or the main bus's. Two channels share the settings.
struct Unit {
	int type = kDj12, side = 0; // the filter that runs now
	int ladderTimes = 4;        // its core's factor, when it is a ladder
	bool active = false;        // false: the samples pass untouched
	bool moving = false;        // the settings glide in this block
	float knob = 0.f, lastKnob = 0.f, lastRes = 0.f;
	float mix = 0.f, mixEnd = 0.f, mixInc = 0.f;
	float feed = 1.f, feedInc = 0.f; // what enters a comb that starts fades in too, so its delay line holds no step
	float cur[kMaxP] = {}, tgt[kMaxP] = {}, inc[kMaxP] = {};
	Kern k;
	Chan ch[2];
	// The filter a change of type leaves: it runs on as it stood and fades out under the new one
	int oldType = kDj12, oldSide = 0;
	float oldMix = 0.f, oldEnd = 0.f, oldInc = 0.f;
	float oldFeed = 1.f, oldFeedInc = 0.f;
	Kern oldK;
	Chan oldCh[2];

	void idle()
	{
		active = moving = false;
		mix = mixEnd = mixInc = 0.f;
		oldMix = oldEnd = oldInc = 0.f;
	}

	// A track that was mono gets its right input. The right channel's filters did not run meanwhile: they take up
	// the left one's memory, the nearest thing to what a stereo pair would have left there
	void rightJoins()
	{
		if (active)
			join(ch, type);
		if (oldMix > 0.f)
			join(oldCh, oldType);
	}
	static void join(Chan* c, int t)
	{
		float* const own = c[1].comb.ring.d; // its own delay line
		c[1] = c[0];
		c[1].comb.ring.d = own;
		if (t == kComb && own != nullptr && c[0].comb.ring.d != nullptr)
			std::copy(c[0].comb.ring.d, c[0].comb.ring.d + c[0].comb.ring.n, own);
	}

	void start(int wantType, int wantSide, float res, const Rates& r)
	{
		// a ladder that plays and only changes its factor (the menu) plays on; any other starts from silence
		const bool playsOn = active && type == kLadder && wantType == kLadder && wantSide == side;
		type = wantType;
		side = wantSide;
		ladderTimes = r.ladderTimes;
		if (type == kLadder)
			for (Chan& c : ch) {
				if (playsOn)
					c.ladder.setFactor(ladderTimes);
				else
					c.ladder.prepare(r.fs, ladderTimes);
			}
		design(type, knob, res, r.fs, ladderTimes, tgt);
		for (int i = 0; i < kMaxP; i++) {
			cur[i] = tgt[i];
			inc[i] = 0.f;
		}
		build(k, type, side, cur);
		if (!playsOn) {
			ch[0].reset(type);
			ch[1].reset(type);
		}
		active = true;
		moving = false;
		feed = type == kComb ? 0.f : 1.f;
		feedInc = r.mixStep * (1.f / kBlock);
		lastKnob = knob;
		lastRes = res;
	}

	void control(int wantType, float knobTarget, float res, bool run, const Rates& r)
	{
		if (!run) {
			knob = knobTarget;
			idle();
			return;
		}
		const int n = kCount[type];
		mix = mixEnd;
		oldMix = oldEnd;
		if (moving)
			for (int i = 0; i < n; i++)
				cur[i] = tgt[i];
		const float d = knobTarget - knob;
		knob = std::fabs(d) < 1e-4f ? knobTarget : knob + r.knobCoef * d;
		const int wantSide = sided(wantType) ? (knob > 0.f ? 1 : 0) : 0;
		// the menu changed the ladder's factor: as for another type, the new one fades in and this one fades out under it
		// (the new one plays on from this one's state, start ())
		const bool otherCore = active && type == kLadder && wantType == kLadder && ladderTimes != r.ladderTimes;
		float depth = 0.f;
		if (!active) {
			depth = depthOf(wantType, knob);
			if (depth > 0.f) // the knob left the centre zone: start from silence inside the filter
				start(wantType, wantSide, res, r);
		}
		else if (wantType != type || wantSide != side || otherCore) {
			if (moving) {
				build(k, type, side, cur);
				moving = false;
			}
			const float wantDepth = (wantType != type || otherCore) ? depthOf(wantType, knob) : 0.f;
			if (wantDepth > 0.f) {
				// another type, and its filter is to sound: the new one starts now and this one fades out under it.
				// While an earlier change still fades, this one waits and nothing moves
				depth = mix;
				if (oldMix == 0.f) {
					oldType = type;
					oldSide = side;
					oldK = k;
					oldCh[0] = ch[0];
					oldCh[1] = ch[1];
					oldMix = mix;
					oldFeed = feed;
					oldFeedInc = feedInc;
					start(wantType, wantSide, res, r);
					mix = 0.f;
					depth = wantDepth;
				}
			}
			// else the other half of the knob, or a type that is off here: this one fades out as it stands,
			// then the branch above starts the new one
		}
		else {
			if (knob != lastKnob || res != lastRes) {
				design(type, knob, res, r.fs, ladderTimes, tgt);
				for (int i = 0; i < n; i++)
					inc[i] = (tgt[i] - cur[i]) * (1.f / kBlock);
				moving = true;
				lastKnob = knob;
				lastRes = res;
			}
			else if (moving) {
				build(k, type, side, cur);
				moving = false;
			}
			depth = depthOf(type, knob);
		}
		mixEnd = mix + std::min(std::max(depth - mix, -r.mixStep), r.mixStep);
		mixInc = (mixEnd - mix) * (1.f / kBlock);
		oldEnd = std::max(0.f, oldMix - r.mixStep);
		oldInc = (oldEnd - oldMix) * (1.f / kBlock);
		if (active && mix == 0.f && mixEnd == 0.f && oldMix == 0.f)
			idle();
	}

	inline void tickPair(float& l, float& r, bool stereo)
	{
		if (!active)
			return;
		if (moving) {
			const int n = kCount[type];
			for (int i = 0; i < n; i++)
				cur[i] += inc[i];
			build(k, type, side, cur);
		}
		mix += mixInc;
		float oldL = 0.f, oldR = 0.f; // what the filter that fades out still adds
		if (oldMix > 0.f) {
			oldMix += oldInc;
			float og = 1.f;
			if (oldFeed < 1.f) {
				oldFeed = std::min(1.f, oldFeed + oldFeedInc);
				og = oldFeed;
			}
			float o = tick(oldCh[0], oldK, oldType, oldSide, l * og);
			if (!(std::fabs(o) < 1e10f)) {
				oldCh[0].reset(oldType);
				o = 0.f;
			}
			oldL = oldMix * (o - og * l);
			if (stereo) {
				o = tick(oldCh[1], oldK, oldType, oldSide, r * og);
				if (!(std::fabs(o) < 1e10f)) {
					oldCh[1].reset(oldType);
					o = 0.f;
				}
				oldR = oldMix * (o - og * r);
			}
		}
		float gain = 1.f;
		if (feed < 1.f) {
			feed = std::min(1.f, feed + feedInc);
			gain = feed;
		}
		float w = tick(ch[0], k, type, side, l * gain);
		if (!(std::fabs(w) < 1e10f)) { // a filter that blew up starts again from silence
			ch[0].reset(type);
			w = 0.f;
		}
		l += mix * (w - gain * l) + oldL; // against what the filter was fed: a comb that fades in makes no dip
		if (stereo) {
			w = tick(ch[1], k, type, side, r * gain);
			if (!(std::fabs(w) < 1e10f)) {
				ch[1].reset(type);
				w = 0.f;
			}
			r += mix * (w - gain * r) + oldR;
		}
		else {
			r = l;
		}
	}
};

// A track's compressor, after its filter and before its fader, its sends and its cue. It runs only while COMP is up
// or a reduction is still on its way back: at 0 the track's samples are not touched.
struct Comp {
	CharacterCompressor cell;
	float amount = 0.f;      // COMP, smoothed
	float setAmount = -1.f;  // what the cell's settings were made for (-1: none yet)
	int setCharacter = -1, setTimes = -1;
	float makeup = 1.f;
	Ramp gMake, gWet;        // the makeup, and the compressed track against the untouched one (1 while it runs)
	bool live = false;

	void stop()
	{
		cell.reset();
		live = false;
		setAmount = -1.f;
	}

	// COMP's law: the threshold falls and the ratio rises together, from 0 dB and 1:1 at 0 to -20 dB and 4:1 at the
	// top (0 dB is 5 V); the threshold on a square root, so the first quarter of the knob already holds the peaks.
	// The makeup (the auto gain, on by default) is the reduction of the static curve at a reference level that goes
	// from -10 to -14 dB with the knob, trimmed where a character and its times catch more, or less, than the curve
	// says: a static gain set by the knob, as FabFilter Pro-C's, never by the signal, so it does not pump. Tuned on a
	// drum loop and a pad at 5 V peak: the track stays within about 1.5 dB of its loudness for every character, time
	// and setting (2.5 dB at most, on a mix at 1.26 V RMS: tools/tests/mixette_engine_test.cpp), and the drums'
	// peaks rise by 5 dB at most (a deeper law, -30 dB and 8:1, kept the loudness as well but let the kick's attack
	// out 13 dB higher, into the master).
	void configure(float a, int character, int times)
	{
		static constexpr float kAttack[kCompTimesCount] = {1.f, 10.f, 30.f};    // ms
		static constexpr float kRelease[kCompTimesCount] = {60.f, 150.f, 400.f};
		static constexpr float kHold[kCompTimesCount] = {10.f, 0.f, 0.f};       // fast: a bass does not shake it
		static constexpr float kTrim[kCompCharacters][kCompTimesCount] = {
			{3.8f, 1.8f, 1.5f}, {4.f, 3.1f, 3.f}, {0.5f, 0.6f, 0.5f}, {3.6f, 1.9f, 1.5f}};
		const float threshold = -20.f * std::sqrt(a), ratio = 1.f + 3.f * a;
		cell.setType(character);
		cell.setHold(kHold[times]);
		cell.setParams(threshold, ratio, kAttack[times], kRelease[times]);
		const float makeupDb = -CharacterCompressor::staticGrDb(character, -10.f - 4.f * a, threshold, ratio)
		                       + kTrim[character][times] * a;
		makeup = std::pow(10.f, makeupDb * 0.05f);
		setAmount = a;
		setCharacter = character;
		setTimes = times;
	}
};

struct Track {
	Unit unit;
	Comp comp;
	Ramp gMain, gCue, gAux[kAux];
	// The pan: the place is smoothed, and the two gains follow it along the equal-power curve
	Ramp gPan[2];
	float pan = 0.f, panAt = 0.f, panGain[2] = {1.f, 1.f};
	bool panLive = false; // false at the centre: the samples are not touched
	bool on = false, stereo = false;
	bool mainLive = false, cueLive = false, auxLive[kAux] = {};
	float peak = 0.f;
};

// Volts in, engine level out. Anything that is not a number becomes silence, and a wild voltage is held at 100 V.
inline float fromVolts(float v)
{
	return std::fabs(v) <= 100.f ? v * 0.2f : (v > 100.f ? 20.f : v < -100.f ? -20.f : 0.f);
}

// ACnE's soft limit: untouched up to 8 V, then a curve that never passes 9.95 V.
inline float softLimit(float x)
{
	const float a = std::fabs(x);
	return a <= 8.f ? x : std::copysign(8.f + 1.95f * std::tanh((a - 8.f) * 0.5f), x);
}

// The last guard on an output that has no limiter: nothing leaves above 24 V.
inline float guard(float v) { return v < -24.f ? -24.f : v > 24.f ? 24.f : v; }

} // namespace

const char* typeCode(int type) { return kCodes[clampType(type)]; }
const char* typeName(int type) { return kNames[clampType(type)]; }

const char* compCharacterName(int character)
{
	static const char* const names[kCompCharacters] = {"VCA", "FET", "Opto", "Vari-Mu"};
	return names[character < 0 || character >= kCompCharacters ? 0 : character];
}

const char* compTimesName(int times)
{
	static const char* const names[kCompTimesCount] = {"Fast", "Medium", "Slow"};
	return names[times < 0 || times >= kCompTimesCount ? kCompMedium : times];
}

struct Engine::Impl {
	Rates r;
	Track tr[kTracks];
	Unit master;
	Ramp gRet[kAux], gOut, gLimit, gPhones[8];
	float resTrack = 0.3f, resMaster = 0.3f;
	float peakMain[2] = {};
	std::vector<float> combMemory;
	bool first = true;
};

Engine::Engine() : impl(new Impl) { prepare(48000.0); }
Engine::~Engine() = default;

void Engine::prepare(double sampleRate)
{
	Impl& m = *impl;
	const double fs = sampleRate > 1000.0 ? sampleRate : 48000.0;
	m.r.fs = fs;
	m.r.gainCoef = 1.f - (float) std::exp(-kBlock / (0.005 * fs));
	m.r.knobCoef = 1.f - (float) std::exp(-kBlock / (0.010 * fs));
	m.r.mixStep = (float) (kBlock / (0.005 * fs));
	m.r.meterFall = (float) std::exp(-kBlock / (0.2 * fs));
	const int length = Comb::memoryNeeded(fs);
	m.combMemory.assign((size_t) length * 2 * (kTracks + 1), 0.f);
	float* memory = m.combMemory.data();
	for (int t = 0; t <= kTracks; t++) {
		Unit& u = t < kTracks ? m.tr[t].unit : m.master;
		for (Chan& ch : u.ch) {
			Comb::attach(ch.comb, memory, fs);
			memory += length;
			ch.ladder.prepare(fs, ladderFactor(fs, false));
		}
	}
	for (Track& k : m.tr)
		k.comp.cell.prepare(fs);
	reset();
}

void Engine::reset()
{
	Impl& m = *impl;
	for (Track& k : m.tr) {
		k.unit.idle();
		k.peak = 0.f;
		k.comp.stop();
		k.comp.amount = 0.f;
	}
	m.master.idle();
	m.peakMain[0] = m.peakMain[1] = 0.f;
	m.first = true; // the next control() puts every gain at its place without a ramp
	for (float& v : trackMeter)
		v = 0.f;
	for (float& v : trackGr)
		v = 0.f;
	mainMeter[0] = mainMeter[1] = 0.f;
}

void Engine::control(const Controls& c)
{
	Impl& m = *impl;
	m.r.ladderTimes = ladderFactor(m.r.fs, c.ladderHigh);
	const Rates& r = m.r;
	const bool snap = m.first;
	m.first = false;
	const float gc = snap ? 1.f : r.gainCoef;
	const float kc = snap ? 1.f : r.knobCoef;
	auto follow = [kc](float& v, float target) {
		const float d = target - v;
		v = std::fabs(d) < 1e-4f ? target : v + kc * d;
	};
	follow(m.resTrack, clamp01(c.trackRes));
	follow(m.resMaster, clamp01(c.masterRes));

	// With SYNC, the buttons wait for the clock; without, they act at once.
	const bool now = snap || !c.sync || c.tick;
	bool anyCue = false;
	for (int t = 0; t < kTracks; t++) {
		if (now) {
			effMute[t] = c.mute[t];
			effCue[t] = c.cue[t];
			effAssign[t] = c.assign[t];
		}
		anyCue = anyCue || (effCue[t] && c.connected[t]);
	}

	float gA, gB;
	crossfaderGains(c.xfade, c.curve, gA, gB);
	const int compCharacter = c.compCharacter >= 0 && c.compCharacter < kCompCharacters ? c.compCharacter : kCompVca;
	const int compTimes = c.compTimes >= 0 && c.compTimes < kCompTimesCount ? c.compTimes : kCompMedium;

	for (int t = 0; t < kTracks; t++) {
		Track& k = m.tr[t];
		k.on = c.connected[t];
		if (c.stereo[t] && !k.stereo)
			k.unit.rightJoins();
		k.stereo = c.stereo[t];
		const bool muted = effMute[t] || c.muteGate[t];
		const bool soloedOut = c.cueSolo && anyCue && !effCue[t];
		const float lv = clamp01(c.level[t]);
		const float fader = lv * lv;
		const float side = effAssign[t] == 0 ? gA : effAssign[t] == 2 ? gB : 1.f;
		const float open = (k.on && !muted && !soloedOut) ? 1.f : 0.f;
		k.gMain.set(open * fader * side, gc);
		k.mainLive = k.gMain.live();
		k.gCue.set(k.on && effCue[t] ? 1.f : 0.f, gc); // heard before the fader, whatever the mute
		k.cueLive = k.gCue.live();
		for (int j = 0; j < kAux; j++) {
			const float a = clamp01(c.aux[t][j]);
			k.gAux[j].set(open * a * a * (c.pre[j] ? 1.f : fader), gc);
			k.auxLive[j] = k.gAux[j].live();
		}
		// The pan, a balance on a stereo track: equal power, and 0 dB on both sides at the centre, so a track in the
		// middle is what it was. Left squared plus right squared is the same at every place: a side alone is 3 dB up.
		// The place moves with the gains' 5 ms, not the two gains: half way through a jump the sum is still that one.
		float pan = c.pan[t];
		pan = pan >= -1.f && pan <= 1.f ? pan : (pan > 1.f ? 1.f : pan < -1.f ? -1.f : 0.f);
		const float toPan = pan - k.pan;
		k.pan = (snap || std::fabs(toPan) < 1e-4f) ? pan : k.pan + gc * toPan;
		if (snap || k.pan != k.panAt) {
			k.panAt = k.pan;
			const float a = kHalfPi * 0.5f * (k.pan + 1.f);
			k.panGain[0] = k.pan == 0.f ? 1.f : std::max(0.f, kSqrt2 * std::cos(a));
			k.panGain[1] = k.pan == 0.f ? 1.f : std::max(0.f, kSqrt2 * std::sin(a));
		}
		for (int i = 0; i < 2; i++) {
			if (snap)
				k.gPan[i].set(k.panGain[i], 1.f);
			else
				k.gPan[i].to(k.panGain[i]);
		}
		k.panLive = !(k.gPan[0].at(1.f) && k.gPan[1].at(1.f));

		float knob = c.filter[t];
		knob = knob >= -1.f && knob <= 1.f ? knob : (knob > 1.f ? 1.f : knob < -1.f ? -1.f : 0.f);
		k.unit.control(clampType(c.type[t]), knob, m.resTrack, k.on, r);

		// The compressor. Its settings change with the smoothed knob, its makeup on a ramp (auto gain off: a ramp
		// to unity); a change of character or times moves the reduction along its own attack and release, so
		// nothing clicks.
		Comp& q = k.comp;
		const float amount = c.comp[t] > 0.f ? (c.comp[t] < 1.f ? c.comp[t] : 1.f) : 0.f; // a NaN reads as 0
		follow(q.amount, amount);
		if (!k.on) {
			if (q.live)
				q.stop();
		}
		else {
			if (q.amount > 0.f && !q.live) {
				q.live = true;
				q.gMake.set(1.f, 1.f); // from the untouched track
				q.gWet.set(1.f, 1.f);
			}
			if (q.live) {
				if (q.amount != q.setAmount || compCharacter != q.setCharacter || compTimes != q.setTimes)
					q.configure(q.amount, compCharacter, compTimes);
				q.gMake.set(c.compAutoGain ? q.makeup : 1.f, gc);
				// at 0 the compressed track fades into the untouched one once the reduction is back, then it stops
				q.gWet.set(q.amount > 0.f || q.cell.getGrDb() < -0.01f ? 1.f : 0.f, gc);
				if (q.gWet.at(0.f))
					q.stop();
			}
		}
		trackGr[t] = q.live ? std::max(0.f, -q.cell.getGrDb()) : 0.f;

		trackMeter[t] = std::max(k.peak * 5.f, trackMeter[t] * r.meterFall);
		if (trackMeter[t] < 1e-4f)
			trackMeter[t] = 0.f;
		k.peak = 0.f;
	}

	float knob = c.masterFilter;
	knob = knob >= -1.f && knob <= 1.f ? knob : (knob > 1.f ? 1.f : knob < -1.f ? -1.f : 0.f);
	m.master.control(clampType(c.masterType), knob, m.resMaster, true, r);

	for (int j = 0; j < kAux; j++) {
		const float v = clamp01(c.ret[j]);
		m.gRet[j].set(v * v, gc);
	}
	const float mainLevel = clamp01(c.main);
	m.gOut.set(2.f * mainLevel * mainLevel, gc);
	m.gLimit.set(c.softLimit ? 1.f : 0.f, gc);

	// The phones: cue and main blended, or split (cue in the left ear, main in the right, both mono).
	// Eight gains: cue L, cue R, main L, main R into the left ear, then the same into the right ear.
	const float ph = clamp01(c.phones);
	const float P = 2.f * ph * ph;
	const float mix = clamp01(c.cueMix);
	float g[8] = {};
	if (c.splitCue) {
		g[0] = g[1] = 0.5f * P * std::min(1.f, 2.f * (1.f - mix));
		g[6] = g[7] = 0.5f * P * std::min(1.f, 2.f * mix);
	}
	else {
		g[0] = g[5] = P * (1.f - mix);
		g[2] = g[7] = P * mix;
	}
	for (int i = 0; i < 8; i++)
		m.gPhones[i].set(g[i], gc);

	for (int i = 0; i < 2; i++) {
		mainMeter[i] = std::max(m.peakMain[i], mainMeter[i] * r.meterFall);
		if (mainMeter[i] < 1e-4f)
			mainMeter[i] = 0.f;
		m.peakMain[i] = 0.f;
	}
}

void Engine::process(Frame& f)
{
	Impl& m = *impl;
	float mainL = 0.f, mainR = 0.f, cueL = 0.f, cueR = 0.f;
	float send[kAux][2] = {};
	for (int t = 0; t < kTracks; t++) {
		Track& k = m.tr[t];
		if (!k.on)
			continue;
		float l = fromVolts(f.in[t][0]);
		float r = k.stereo ? fromVolts(f.in[t][1]) : l;
		k.unit.tickPair(l, r, k.stereo);
		if (k.comp.live) {
			// the detector hears both sides (the louder one); processBlock() rests while the track is silent
			Comp& q = k.comp;
			float g = std::max(std::fabs(l), std::fabs(r));
			q.cell.processBlock(&g, &g, 1);
			const float w = q.gWet.next();
			const float cg = 1.f + w * (g * q.gMake.next() - 1.f);
			l *= cg;
			r *= cg;
		}
		const float peak = std::max(std::fabs(l), std::fabs(r));
		if (peak > k.peak)
			k.peak = peak;
		// the main bus and the sends take the track at its place; the cue hears it before the pan, as before the fader
		float pl = l, pr = r;
		if (k.panLive) {
			pl *= k.gPan[0].next();
			pr *= k.gPan[1].next();
		}
		if (k.mainLive) {
			const float g = k.gMain.next();
			mainL += pl * g;
			mainR += pr * g;
		}
		if (k.cueLive) {
			const float g = k.gCue.next();
			cueL += l * g;
			cueR += r * g;
		}
		for (int j = 0; j < kAux; j++) {
			if (k.auxLive[j]) {
				const float g = k.gAux[j].next();
				send[j][0] += pl * g;
				send[j][1] += pr * g;
			}
		}
	}
	for (int j = 0; j < kAux; j++) {
		f.send[j][0] = guard(send[j][0] * 5.f);
		f.send[j][1] = guard(send[j][1] * 5.f);
		const float g = m.gRet[j].next();
		mainL += fromVolts(f.ret[j][0]) * g;
		mainR += fromVolts(f.ret[j][1]) * g;
	}
	m.master.tickPair(mainL, mainR, true);

	float g[8];
	for (int i = 0; i < 8; i++)
		g[i] = m.gPhones[i].next();
	// the phones always pass the soft limit: they sit on someone's ears
	f.phones[0] = softLimit(5.f * (g[0] * cueL + g[1] * cueR + g[2] * mainL + g[3] * mainR));
	f.phones[1] = softLimit(5.f * (g[4] * cueL + g[5] * cueR + g[6] * mainL + g[7] * mainR));

	const float out = 5.f * m.gOut.next();
	const float limit = m.gLimit.next();
	for (int i = 0; i < 2; i++) {
		float v = (i ? mainR : mainL) * out;
		if (limit >= 1.f)
			v = softLimit(v);
		else if (limit > 0.f)
			v += limit * (softLimit(v) - v);
		v = guard(v);
		f.main[i] = v;
		const float a = std::fabs(v);
		if (a > m.peakMain[i])
			m.peakMain[i] = a;
	}
}

bool Engine::neutral(float knob) { return std::fabs(knob) <= kDead; }

// An equal-power blend, squeezed towards the two ends as CURVE goes to "cut": each side fades over the last part of
// the travel towards the other end, the whole travel for a blend, 6 % of it for a cut.
void Engine::crossfaderGains(float xfade, float curve, float& a, float& b)
{
	const float p = clamp01(xfade);
	const float edge = 1.f - 0.94f * clamp01(curve);
	a = std::cos(kHalfPi * clamp01((p - (1.f - edge)) / edge));
	b = std::cos(kHalfPi * clamp01((1.f - p - (1.f - edge)) / edge));
}

// An analog sketch of the filter, good enough to show on the screen where it cuts and where it rings.
float Engine::responseDb(int type, float x, float res, float hz)
{
	using C = std::complex<float>;
	type = clampType(type);
	res = clamp01(res);
	const float depth = depthOf(type, x);
	if (depth <= 0.f)
		return 0.f;
	auto low = [](float w, float k) { return C(1.f) / C(1.f - w * w, k * w); };
	auto high = [](float w, float k) { return C(-w * w) / C(1.f - w * w, k * w); };
	auto band = [](float w, float k) { return C(0.f, k * w) / C(1.f - w * w, k * w); };
	const bool right = x > 0.f;
	C h(1.f);
	switch (type) {
		case kDj12:
		case kDj24: {
			float fc, k;
			djPoint(x, res, fc, k);
			const float w = hz / fc;
			h = right ? high(w, k) : low(w, k);
			if (type == kDj24)
				h *= right ? high(w, kSqrt2) : low(w, kSqrt2);
			break;
		}
		case kBand: {
			float lo, hi, k;
			bandPoint(x, res, lo, hi, k);
			h = low(hz / lo, k) * high(hz / hi, k);
			break;
		}
		case kLadder: {
			const float K = ladderFeedback(x, res);
			const float loop = 3.8f * K / 17.f; // 4 would be the edge of self-oscillation of a four-pole ladder
			const C one(1.f, hz / ladderHz(x));
			h = C(1.f + loop) / (one * one * one * one + loop);
			break;
		}
		case kPhaser: {
			const float fc = phaserHz(x);
			C a(1.f);
			for (int i = 0; i < 6; i++) {
				const float w = hz / (fc * std::pow(2.f, 2.f * (i / 5.f - 0.5f)));
				a *= C(1.f, -w) / C(1.f, w);
			}
			h = 0.5f * (C(1.f) + a / (C(1.f) - 0.9f * res * a));
			break;
		}
		case kComb: {
			const float fb = 0.985f * combRes(x, res);
			h = C(1.f - 0.5f * fb) / (C(1.f) - fb * std::polar(1.f, -4.f * kHalfPi * hz / combHz(x)));
			break;
		}
		case kVowel: {
			const float pos = clamp01(0.5f + 0.5f * x) * 4.f;
			const int i = std::min(3, (int) pos);
			const float frac = pos - (float) i;
			const float k = 1.f / (4.f + 16.f * res);
			h = C(0.f);
			for (int b = 0; b < 3; b++) {
				const float f = vf::kFemaleVowels[i].f[b][0] + frac * (vf::kFemaleVowels[i + 1].f[b][0] - vf::kFemaleVowels[i].f[b][0]);
				const float db = vf::kFemaleVowels[i].f[b][1] + frac * (vf::kFemaleVowels[i + 1].f[b][1] - vf::kFemaleVowels[i].f[b][1]);
				h += band(hz / f, k) * (2.f * std::pow(10.f, db / 20.f));
			}
			break;
		}
		default: {
			const float k = 2.f - 1.6f * screamRes(res);
			const float w = hz / screamHz(x);
			h = right ? band(w, k) : low(w, k);
			break;
		}
	}
	h = C(1.f) + depth * (h - C(1.f));
	return 20.f * std::log10(std::max(std::abs(h), 1e-4f));
}

} // namespace mixette
