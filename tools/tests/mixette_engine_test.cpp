// mIXeTTe's engine alone, without Rack: the sound stays intact at the neutral position, nothing clicks, every
// output stays a bounded number, and SYNC holds the buttons until the clock.
//
//   g++ -std=c++20 -O2 -I src -I src/dep/bidoo-dsp tools/tests/mixette_engine_test.cpp src/MixetteEngine.cpp -o mixette_engine_test
//   ./mixette_engine_test          (add "measure" or "loudness" to print the levels of each filter type)
#include "MixetteEngine.hpp"

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <limits>
#include <vector>

using namespace mixette;

static int checks = 0, failures = 0;
#define CHECK(cond, ...) \
	do { \
		checks++; \
		if (!(cond)) { \
			failures++; \
			std::printf("FAILED: "); \
			std::printf(__VA_ARGS__); \
			std::printf("\n"); \
		} \
	} while (0)

static const double kFs = 48000.0;
static const float kTwoPi = 6.28318530718f;

struct Rig {
	Engine e;
	Controls c;
	Frame f;
	long n = 0;
	std::function<float(int track, int ch, long n)> source;
	std::function<void(Controls&, long block)> perBlock;
	std::vector<float> mainL, mainR, phL, phR, send0, send0R;

	Rig()
	{
		e.prepare(kFs);
		std::memset(&f, 0, sizeof f);
		source = [](int, int, long i) { return 5.f * std::sin(kTwoPi * 100.f * (float) i / (float) kFs); };
	}
	void track(int t, float level = 1.f)
	{
		c.connected[t] = true;
		c.level[t] = level;
		c.assign[t] = 1;
	}
	void run(long samples)
	{
		for (long i = 0; i < samples; i++, n++) {
			if (n % kBlock == 0) {
				if (perBlock)
					perBlock(c, n / kBlock);
				e.control(c);
				c.tick = false;
			}
			for (int t = 0; t < kTracks; t++)
				for (int ch = 0; ch < 2; ch++)
					f.in[t][ch] = c.connected[t] ? source(t, ch, n) : 0.f;
			e.process(f);
			mainL.push_back(f.main[0]);
			mainR.push_back(f.main[1]);
			phL.push_back(f.phones[0]);
			phR.push_back(f.phones[1]);
			send0.push_back(f.send[0][0]);
			send0R.push_back(f.send[0][1]);
		}
	}
	void clear()
	{
		mainL.clear();
		mainR.clear();
		phL.clear();
		phR.clear();
		send0.clear();
		send0R.clear();
	}
};

static float maxStep(const std::vector<float>& v, size_t from = 1, size_t to = 0)
{
	float m = 0.f;
	if (to == 0 || to > v.size())
		to = v.size();
	for (size_t i = from < 1 ? 1 : from; i < to; i++)
		m = std::max(m, std::fabs(v[i] - v[i - 1]));
	return m;
}
static float peak(const std::vector<float>& v, size_t from = 0)
{
	float m = 0.f;
	for (size_t i = from; i < v.size(); i++)
		m = std::max(m, std::fabs(v[i]));
	return m;
}
static float rms(const std::vector<float>& v, size_t from = 0)
{
	double s = 0.0;
	for (size_t i = from; i < v.size(); i++)
		s += (double) v[i] * v[i];
	return (float) std::sqrt(s / (double) std::max<size_t>(1, v.size() - from));
}
static bool allFinite(const std::vector<float>& v)
{
	for (float x : v)
		if (!std::isfinite(x))
			return false;
	return true;
}

// The neutral position leaves the samples intact: with the knob at the centre, the type makes no difference at
// all (bit for bit), and the output is the input times the gains.
static void testNeutral()
{
	std::vector<float> ref;
	for (int type = 0; type < kTypes; type++) {
		Rig r;
		r.c.softLimit = false;
		r.track(0);
		r.c.type[0] = type;
		r.c.masterType = type;
		r.run(4800);
		if (type == 0) {
			ref = r.mainL;
			float worst = 0.f;
			for (size_t i = 0; i < ref.size(); i++)
				worst = std::max(worst, std::fabs(ref[i] - 5.f * std::sin(kTwoPi * 100.f * (float) i / (float) kFs)));
			CHECK(worst < 2e-4f, "neutral: output is not the input (worst error %g V)", worst);
		}
		else {
			CHECK(std::memcmp(ref.data(), r.mainL.data(), ref.size() * sizeof(float)) == 0, "neutral: type %s changes the samples", typeCode(type));
		}
		CHECK(std::memcmp(r.mainL.data(), r.mainR.data(), r.mainL.size() * sizeof(float)) == 0, "neutral: a mono track is not centred (%s)", typeCode(type));
	}
}

// A change must not make a step bigger than the signal's own: a click would be a step of volts.
static void expectNoClick(const char* what, const std::function<void(Controls&)>& before, const std::function<void(Controls&)>& change,
                          bool phones = false, float limit = 0.f)
{
	Rig r;
	r.track(0);
	r.track(1);
	r.c.assign[0] = 0;
	r.c.assign[1] = 2;
	before(r.c);
	r.run(9600);
	r.clear();
	r.run(2400);
	const float steady = maxStep(phones ? r.phL : r.mainL);
	change(r.c);
	r.run(9600);
	const std::vector<float>& v = phones ? r.phL : r.mainL;
	const float moved = maxStep(v, 2400);
	const float after = maxStep(v, v.size() - 2400);
	const float allowed = limit > 0.f ? limit : 2.f * std::max(steady, after) + 0.12f;
	CHECK(allFinite(v), "%s: not a number", what);
	CHECK(moved <= allowed, "%s: step of %.3f V (allowed %.3f V)", what, moved, allowed);
}

static void testClicks()
{
	auto none = [](Controls&) {};
	expectNoClick("mute", none, [](Controls& c) { c.mute[0] = c.mute[1] = true; });
	expectNoClick("unmute", [](Controls& c) { c.mute[0] = c.mute[1] = true; }, [](Controls& c) { c.mute[0] = c.mute[1] = false; });
	expectNoClick("mute gate", none, [](Controls& c) { c.muteGate[0] = true; });
	expectNoClick("cue on", none, [](Controls& c) { c.cue[0] = true; }, true);
	expectNoClick("cue = solo", [](Controls& c) { c.cueSolo = true; }, [](Controls& c) { c.cue[0] = true; });
	expectNoClick("split cue", [](Controls& c) { c.cue[0] = true; c.cueMix = 0.5f; }, [](Controls& c) { c.splitCue = true; }, true);
	expectNoClick("A to B", none, [](Controls& c) { c.assign[0] = 2; c.assign[1] = 0; c.xfade = 0.2f; });
	expectNoClick("crossfader jump", none, [](Controls& c) { c.xfade = 1.f; });
	expectNoClick("fader jump", none, [](Controls& c) { c.level[0] = 0.f; c.level[1] = 0.3f; });
	expectNoClick("limiter off", [](Controls& c) { c.main = 1.f; }, [](Controls& c) { c.softLimit = false; });
	for (int type = 0; type < kTypes; type++) {
		char name[64];
		std::snprintf(name, sizeof name, "%s: knob jump across the centre", typeCode(type));
		expectNoClick(name, [type](Controls& c) { c.type[0] = c.type[1] = type; c.filter[0] = c.filter[1] = -0.6f; },
		              [](Controls& c) { c.filter[0] = c.filter[1] = 0.6f; });
		std::snprintf(name, sizeof name, "%s: back to the centre", typeCode(type));
		expectNoClick(name, [type](Controls& c) { c.type[0] = c.type[1] = type; c.filter[0] = c.filter[1] = 0.5f; },
		              [](Controls& c) { c.filter[0] = c.filter[1] = 0.f; });
		std::snprintf(name, sizeof name, "%s: type change while engaged", typeCode(type));
		expectNoClick(name, [type](Controls& c) { c.type[0] = c.type[1] = type; c.filter[0] = c.filter[1] = -0.5f; },
		              [type](Controls& c) { c.type[0] = c.type[1] = (type + 3) % kTypes; });
		std::snprintf(name, sizeof name, "%s: main filter type change", typeCode(type));
		expectNoClick(name, [type](Controls& c) { c.masterType = type; c.masterFilter = 0.5f; },
		              [type](Controls& c) { c.masterType = (type + 5) % kTypes; });
		std::snprintf(name, sizeof name, "%s: resonance jump", typeCode(type));
		expectNoClick(name, [type](Controls& c) { c.type[0] = c.type[1] = type; c.filter[0] = c.filter[1] = -0.4f; c.trackRes = 0.f; },
		              [](Controls& c) { c.trackRes = 0.8f; });
	}
}

// A change of type while a filter sounds: the new filter fades in as the old one fades out, and what the old one
// held back never shows in between. A 5 kHz tone under a low-pass set far below it stays down all along, on a
// track and on the main output. (The click test above cannot see this: its 100 Hz tone passes every low-pass.)
static void testTypeChange()
{
	const int lows[] = {kDj12, kDj24, kLadder}; // a low-pass on the left half of the knob
	for (int from : lows)
		for (int to : lows)
			for (int master = 0; master < 2; master++) {
				if (from == to)
					continue;
				Rig r;
				r.source = [](int, int, long i) { return 5.f * std::sin(kTwoPi * 5000.f * (float) i / (float) kFs); };
				r.track(0);
				r.c.stereo[0] = true;
				auto set = [&](int type) {
					if (master) {
						r.c.masterType = type;
						r.c.masterFilter = -0.9f;
					}
					else {
						r.c.type[0] = type;
						r.c.filter[0] = -0.9f;
					}
				};
				set(from);
				r.run(19200);
				r.clear();
				r.run(4800);
				const float before = std::max(peak(r.mainL), peak(r.mainR));
				r.clear();
				set(to);
				r.run(4800);
				const float during = std::max(peak(r.mainL), peak(r.mainR));
				r.clear();
				r.run(4800);
				const float after = std::max(peak(r.mainL), peak(r.mainR));
				if (std::getenv("MIXETTE_SHOW"))
					std::printf("%s to %s%s: %.4f V, %.4f V in the change, %.4f V\n", typeCode(from), typeCode(to), master ? " (main)" : "",
					            before, during, after);
				CHECK(before < 0.5f && after < 0.5f, "%s to %s%s: the test tone is not held back (%.3f V, %.3f V)", typeCode(from),
				      typeCode(to), master ? " (main)" : "", before, after);
				CHECK(during <= 2.f * std::max(before, after) + 0.05f, "%s to %s%s: %.3f V shows in the change (%.3f V before, %.3f V after)",
				      typeCode(from), typeCode(to), master ? " (main)" : "", during, before, after);
			}
}

// The right jack is patched while the track plays through a filter: the right side takes up from the left one,
// every sample stays a number and nothing louder than the two sides comes out.
static void testRightJoins()
{
	for (int type = 0; type < kTypes; type++) {
		Rig r;
		r.track(0);
		r.c.type[0] = type;
		r.c.filter[0] = -0.5f;
		r.run(9600);
		r.clear();
		r.run(2400);
		const float mono = std::max(peak(r.mainL), peak(r.mainR));
		r.c.stereo[0] = true;
		r.run(9600);
		CHECK(allFinite(r.mainL) && allFinite(r.mainR), "%s, right jack patched: not a number", typeCode(type));
		CHECK(peak(r.mainR, 2400) <= 1.5f * mono + 0.1f, "%s, right jack patched: %.3f V on the right (%.3f V before)", typeCode(type),
		      peak(r.mainR, 2400), mono);
		CHECK(maxStep(r.mainR, 2400) <= 2.f * maxStep(r.mainR, 1, 2400) + 0.12f, "%s, right jack patched: step of %.3f V on the right",
		      typeCode(type), maxStep(r.mainR, 2400));
	}
}

// A slow hand on the knob: the filter glides, with no stair-step between blocks.
static void testSweep()
{
	for (int type = 0; type < kTypes; type++) {
		Rig r;
		r.track(0);
		r.c.type[0] = type;
		r.c.trackRes = 0.5f;
		r.perBlock = [](Controls& c, long block) { c.filter[0] = -0.9f + 1.8f * (float) ((block / 24) % 60) / 59.f; }; // a new value every 8 ms
		r.run(48000);
		const float worst = maxStep(r.mainL);
		CHECK(allFinite(r.mainL), "%s sweep: not a number", typeCode(type));
		CHECK(worst < 1.5f, "%s sweep: step of %.3f V", typeCode(type), worst);
		CHECK(peak(r.mainL) <= 9.95f, "%s sweep: over the limiter (%.3f V)", typeCode(type), peak(r.mainL));
	}
}

// Whatever comes in (hot noise, a voltage that is not a number), every output stays a bounded number.
static void testBounds()
{
	Rig r;
	uint32_t seed = 12345u;
	auto noise = [&seed]() {
		seed = seed * 1664525u + 1013904223u;
		return (float) (int32_t) seed / 2147483648.f;
	};
	for (int t = 0; t < kTracks; t++) {
		r.track(t);
		r.c.stereo[t] = (t & 1) != 0;
		r.c.type[t] = t % kTypes;
		r.c.cue[t] = (t % 3) == 0;
		for (int j = 0; j < kAux; j++)
			r.c.aux[t][j] = 1.f;
	}
	r.c.trackRes = r.c.masterRes = 1.f;
	r.c.main = r.c.phones = 1.f;
	r.c.cueMix = 0.5f;
	r.source = [&](int t, int, long i) {
		if (i > 20000 && i < 20200 && t == 3)
			return std::numeric_limits<float>::quiet_NaN();
		if (i > 30000 && i < 30100 && t == 5)
			return std::numeric_limits<float>::infinity();
		return 60.f * noise();
	};
	r.perBlock = [&](Controls& c, long block) {
		if (block % 40 == 0) {
			for (int t = 0; t < kTracks; t++)
				c.filter[t] = noise();
			c.masterFilter = noise();
			c.masterType = (int) (block / 40) % kTypes;
		}
		if (block % 700 == 0)
			for (int t = 0; t < kTracks; t++)
				c.type[t] = (c.type[t] + 1) % kTypes;
	};
	r.run(96000);
	bool finite = allFinite(r.mainL) && allFinite(r.mainR) && allFinite(r.phL) && allFinite(r.phR) && allFinite(r.send0);
	CHECK(finite, "bounds: an output is not a number");
	CHECK(peak(r.mainL) <= 9.95f && peak(r.mainR) <= 9.95f, "bounds: MAIN over the limiter (%.2f V)", std::max(peak(r.mainL), peak(r.mainR)));
	CHECK(peak(r.phL) <= 9.95f && peak(r.phR) <= 9.95f, "bounds: PHONES over the limiter");
	CHECK(peak(r.send0) <= 24.f, "bounds: SEND over 24 V");
	// with the limiter off, the last guard still holds
	r.c.softLimit = false;
	r.clear();
	r.run(24000);
	CHECK(allFinite(r.mainL) && peak(r.mainL) <= 24.f, "bounds: MAIN over 24 V with the limiter off");
	// and the mixer sounds again once the bad input stops
	r.source = [](int, int, long i) { return 1.f * std::sin(kTwoPi * 220.f * (float) i / (float) kFs); };
	r.perBlock = nullptr;
	r.clear();
	r.run(24000);
	CHECK(allFinite(r.mainL) && rms(r.mainL, 12000) > 0.01f, "bounds: silent or broken after the bad input");
}

// The ladder's core runs 4, 2 or 1 times the host's rate, by the rate, and twice that with the menu's option: the
// same corner and the same level at each, on both halves of the knob.
static void testRates()
{
	for (int half = 0; half < 2; half++) {
		float ref[2] = {};
		for (double fs : {48000.0, 44100.0, 88200.0, 96000.0, 176400.0, 192000.0})
			for (int high = 0; high < 2; high++) {
				int k = 0;
				for (double hz : {100.0, 4000.0}) {
					Rig r;
					r.e.prepare(fs);
					r.track(0);
					r.c.stereo[0] = true;
					r.c.type[0] = kLadder;
					r.c.filter[0] = half ? 0.5f : -0.5f;
					r.c.trackRes = 0.5f;
					r.c.ladderHigh = high != 0;
					r.c.main = 1.f;
					r.source = [=](int, int, long i) { return (float) (5.0 * std::sin(6.283185307179586 * hz * (double) i / fs)); };
					r.run((long) fs);
					const float got = rms(r.mainL, (size_t) (fs / 2));
					const char* name = half ? "acid" : "clean";
					CHECK(allFinite(r.mainL) && allFinite(r.mainR), "rates: the %s ladder's output is not a number at %.0f Hz", name, fs);
					if (fs == 48000.0 && !high) {
						ref[k] = got;
						CHECK(got > 1e-4f, "rates: the %s ladder is silent at 48 kHz (%.0f Hz in)", name, hz);
					}
					else
						CHECK(std::fabs(20.f * std::log10(got / ref[k])) < 1.f,
						      "rates: %.0f Hz through the %s ladder at %.0f Hz%s is %.2f dB away from 48 kHz", hz, name, fs,
						      high ? ", option on" : "", 20.f * std::log10(got / ref[k]));
					k++;
				}
			}
		CHECK(ref[1] < 0.5f * ref[0], "rates: the %s ladder does not cut above its corner (%.3f against %.3f V)", half ? "acid" : "clean", ref[1],
		      ref[0]);
	}
}

// The menu's option doubles the ladder's oversampling while it plays: the ladder that ran fades out under the new
// one, on a track and on the main output, in both directions. No sample jumps and the level comes back to what it
// was. The new ladder starts from rest, as when the type changes: under a loud tone that it holds back, its bias
// settles through its coupling capacitors (a quarter of a second) and shows as a slow bump, kept here under -28 dB
// of the tone.
static void testLadderOption()
{
	for (int master = 0; master < 2; master++)
		for (int toHigh = 0; toHigh < 2; toHigh++)
			for (int half = 0; half < 2; half++) {
				Rig r;
				// held back by the clean half, passed by the acid one: a jump shows on both
				const float hz = half ? 200.f : 5000.f;
				r.source = [hz](int, int, long i) { return 5.f * std::sin(kTwoPi * hz * (float) i / (float) kFs); };
				r.track(0);
				r.c.stereo[0] = true;
				const float knob = half ? 0.5f : -0.9f;
				if (master) {
					r.c.masterType = kLadder;
					r.c.masterFilter = knob;
				}
				else {
					r.c.type[0] = kLadder;
					r.c.filter[0] = knob;
				}
				r.c.ladderHigh = !toHigh;
				r.run(96000);
				r.clear();
				r.run(4800);
				const float before = std::max(peak(r.mainL), peak(r.mainR));
				const float stepBefore = std::max(maxStep(r.mainL), maxStep(r.mainR));
				r.clear();
				r.c.ladderHigh = toHigh != 0;
				r.run(4800);
				const float during = std::max(peak(r.mainL), peak(r.mainR));
				const float stepDuring = std::max(maxStep(r.mainL), maxStep(r.mainR));
				r.run(91200);
				r.clear();
				r.run(4800);
				const float after = std::max(peak(r.mainL), peak(r.mainR));
				const float stepAfter = std::max(maxStep(r.mainL), maxStep(r.mainR));
				const char* where = master ? " (main)" : "";
				const char* way = toHigh ? "on" : "off";
				if (std::getenv("MIXETTE_SHOW"))
					std::printf("ladder option %s%s, %s half: %.4f V, %.4f V in the change, %.4f V; steps %.4f, %.4f, %.4f V\n", way, where,
					            half ? "acid" : "clean", before, during, after, stepBefore, stepDuring, stepAfter);
				CHECK(std::fabs(after - before) <= 0.1f * std::max(before, after) + 0.005f, "ladder option %s%s: the level moves from %.4f to %.4f V",
				      way, where, before, after);
				CHECK(during <= 1.1f * std::max(before, after) + 0.2f, "ladder option %s%s: %.3f V shows in the change (%.3f V before, %.3f V after)",
				      way, where, during, before, after);
				CHECK(stepDuring <= 1.5f * std::max(stepBefore, stepAfter) + 0.02f,
				      "ladder option %s%s: a jump of %.3f V in the change (%.3f V before, %.3f V after)", way, where, stepDuring, stepBefore,
				      stepAfter);
			}
}

// The ladder option flipped while a ladder plays: the ladder plays on from where it was (F-1518: its core started
// again from rest, and for the coupling capacitors' 0.22 s it answered as a fresh one: a burst of what the filter
// holds back, 60 dB over it, and still 14 dB over it a second later). The level in every 10 ms of the half second
// after the change stays within 3 dB of the levels before and after it.
static void testLadderOptionKeepsPlaying()
{
	for (int master = 0; master < 2; master++)
		for (int toHigh = 0; toHigh < 2; toHigh++)
			for (int half = 0; half < 2; half++) {
				Rig r;
				const float hz = half ? 200.f : 5000.f;
				r.source = [hz](int, int, long i) { return 5.f * std::sin(kTwoPi * hz * (float) i / (float) kFs); };
				r.track(0);
				r.c.stereo[0] = true;
				const float knob = half ? 0.5f : -0.9f;
				if (master) {
					r.c.masterType = kLadder;
					r.c.masterFilter = knob;
				}
				else {
					r.c.type[0] = kLadder;
					r.c.filter[0] = knob;
				}
				r.c.ladderHigh = !toHigh;
				r.run(96000);
				r.clear();
				r.run(4800);
				const float before = rms(r.mainL);
				r.clear();
				r.c.ladderHigh = toHigh != 0;
				r.run(24000);
				std::vector<float> change = r.mainL;
				r.run(24000);
				r.clear();
				r.run(4800);
				const float after = rms(r.mainL);
				float lowest = before, highest = before;
				for (size_t at = 0; at + 480 <= change.size(); at += 480) {
					double s = 0.0;
					for (size_t i = at; i < at + 480; i++)
						s += (double) change[i] * change[i];
					lowest = std::min(lowest, (float) std::sqrt(s / 480.0));
					highest = std::max(highest, (float) std::sqrt(s / 480.0));
				}
				const char* where = master ? " (main)" : "";
				if (std::getenv("MIXETTE_SHOW"))
					std::printf("ladder option %s%s, %s half: %.5f V before, %.5f to %.5f V in the change, %.5f V after\n", toHigh ? "on" : "off",
					            where, half ? "acid" : "clean", before, lowest, highest, after);
				// (5 mV: -60 dB under the input; the half-bands' delay changing with the factor leaves -70 dB, 5 ms crossfaded)
				CHECK(lowest >= 0.707f * std::min(before, after) - 0.005f && highest <= 1.414f * std::max(before, after) + 0.005f,
				      "ladder option %s%s, %s half: %.5f to %.5f V in the change (%.5f V before, %.5f V after)", toHigh ? "on" : "off", where,
				      half ? "acid" : "clean", lowest, highest, before, after);
			}
}

// A ladder rests on silence: fed exact zeros, it rings out, then gives exact zeros and no work; the rest takes
// nothing audible away (the ringing is far under the noise by then) and the ladder that wakes answers as one that
// never rested. The second rig is kept awake by a sample of 1e-30 V every second.
static void testLadderRest()
{
	const long burst = 24000, silence = 5 * 48000, tail = (long) (4.5 * 48000);
	for (int half = 0; half < 2; half++) {
		Rig rested, awake;
		for (Rig* r : {&rested, &awake}) {
			r->track(0);
			r->c.stereo[0] = true;
			r->c.type[0] = kLadder;
			r->c.filter[0] = half ? 1.f : -1.f; // the lowest corner: the longest ringing
			r->c.trackRes = 1.f;
		}
		auto tone = [=](long i) {
			const long at = i % (burst + silence);
			return at < burst ? 5.f * std::sin(kTwoPi * 100.f * (float) at / (float) kFs) : 0.f;
		};
		rested.source = [=](int, int, long i) { return tone(i); };
		awake.source = [=](int, int, long i) {
			const long at = i % (burst + silence);
			return at >= burst && (at - burst) % 48000 == 100 ? 1e-30f : tone(i);
		};
		rested.run(2 * (burst + silence));
		awake.run(2 * (burst + silence));
		const char* name = half ? "acid" : "clean";
		const std::vector<float>& y = rested.mainL;
		// the last 50 ms before the rest, the sample of the rest left out (the half-bands' delay is a few samples)
		float residue = 0.f;
		bool sounding = false;
		for (long i = burst + tail - 2400; i < burst + tail - 64; i++) {
			residue = std::max(residue, std::fabs(y[(size_t) i]));
			sounding = sounding || y[(size_t) i] != 0.f;
		}
		bool zeros = true;
		for (long i = burst + tail + 64; i < burst + silence; i++)
			zeros = zeros && y[(size_t) i] == 0.f && rested.mainR[(size_t) i] == 0.f;
		float gap = 0.f, level = 0.f;
		for (long i = burst + silence; i < 2 * burst + silence; i++) {
			gap = std::max(gap, std::fabs(y[(size_t) i] - awake.mainL[(size_t) i]));
			level = std::max(level, std::fabs(y[(size_t) i]));
		}
		if (std::getenv("MIXETTE_SHOW"))
			std::printf("ladder rest, %s half: %.3g V left before the rest, %s after it; awake again %.3g V away at %.3f V\n", name, residue,
			            zeros ? "zeros" : "not zeros", gap, level);
		CHECK(residue < 5e-6f, "ladder rest, %s half: %.3g V still rings when the ladder goes to rest", name, residue);
		CHECK(sounding, "ladder rest, %s half: nothing is left 50 ms before the rest, the test proves nothing", name);
		CHECK(zeros, "ladder rest, %s half: the rested ladder does not give exact zeros", name);
		CHECK(level > 0.1f, "ladder rest, %s half: the ladder that wakes is silent (%.3g V)", name, level);
		CHECK(gap < 1e-5f * std::max(level, 1.f), "ladder rest, %s half: the ladder that wakes is %.3g V away from one that never rested", name,
		      gap);
	}
}

static void testRouting()
{
	{ // mute ends in true silence
		Rig r;
		r.track(0);
		r.c.mute[0] = true;
		r.run(24000);
		CHECK(peak(r.mainL, 19200) == 0.f, "mute: not silent (%g V)", peak(r.mainL, 19200));
	}
	{ // SYNC: the button waits for the clock
		Rig r;
		r.track(0);
		r.run(4800);
		r.c.sync = true;
		r.c.mute[0] = true;
		r.c.cue[0] = true;
		r.c.assign[0] = 2;
		r.clear();
		r.run(4800);
		CHECK(!r.e.effMute[0] && !r.e.effCue[0] && r.e.effAssign[0] == 1, "sync: a button acted before the clock");
		CHECK(rms(r.mainL) > 3.f, "sync: the mute acted before the clock");
		r.c.tick = true;
		r.clear();
		r.run(9600);
		CHECK(r.e.effMute[0] && r.e.effCue[0] && r.e.effAssign[0] == 2, "sync: the clock did not apply the buttons");
		CHECK(peak(r.mainL, 4800) < 1e-3f, "sync: not muted after the clock");
		// the MUTES CV does not wait
		r.c.mute[0] = false;
		r.c.tick = true;
		r.run(4800);
		r.c.muteGate[0] = true;
		r.clear();
		r.run(9600);
		CHECK(peak(r.mainL, 4800) < 1e-3f, "sync: the MUTES CV waited for the clock");
	}
	{ // crossfader
		Rig r;
		r.c.softLimit = false;
		r.track(0);
		r.c.assign[0] = 0;
		r.c.xfade = 0.f;
		r.run(9600);
		const float atA = rms(r.mainL, 4800);
		r.c.xfade = 1.f;
		r.clear();
		r.run(9600);
		const float atB = rms(r.mainL, 4800);
		r.c.xfade = 0.5f;
		r.clear();
		r.run(9600);
		const float middle = rms(r.mainL, 4800);
		r.c.curve = 1.f;
		r.clear();
		r.run(9600);
		const float middleCut = rms(r.mainL, 4800);
		CHECK(std::fabs(atA - 3.5355f) < 0.01f, "crossfader: A side not at full level (%.3f V rms)", atA);
		CHECK(atB < 1e-3f, "crossfader: A track heard on the B side (%g)", atB);
		CHECK(std::fabs(middle - 2.5f) < 0.02f, "crossfader: middle of the smooth curve (%.3f V rms)", middle);
		CHECK(std::fabs(middleCut - 3.5355f) < 0.01f, "crossfader: middle of the cut curve (%.3f V rms)", middleCut);
	}
	{ // sends: after the fader, or before it with PRE; cue: before the fader, whatever the mute
		Rig r;
		r.track(0, 0.f);
		r.c.aux[0][0] = 1.f;
		r.c.cue[0] = true;
		r.c.mute[0] = false;
		r.run(9600);
		CHECK(peak(r.send0, 4800) == 0.f, "send: heard with the fader down and PRE off");
		CHECK(rms(r.phL, 4800) > 3.f, "cue: not heard with the fader down");
		r.c.pre[0] = true;
		r.clear();
		r.run(9600);
		CHECK(std::fabs(rms(r.send0, 4800) - 3.5355f) < 0.01f, "send: PRE does not take the signal before the fader");
		r.c.mute[0] = true;
		r.clear();
		r.run(9600);
		CHECK(peak(r.send0, 4800) < 1e-3f, "send: a muted track still feeds the bus");
		CHECK(rms(r.phL, 4800) > 3.f, "cue: a muted track is not heard in the phones");
	}
	{ // CUE = solo and split cue
		Rig r;
		r.track(0);
		r.track(1);
		r.c.cueSolo = true;
		r.c.cue[0] = true;
		r.source = [](int t, int, long i) { return t == 0 ? 2.f * std::sin(kTwoPi * 100.f * (float) i / (float) kFs) : 2.f; };
		r.run(9600);
		CHECK(std::fabs(rms(r.mainL, 4800) - 1.4142f) < 0.01f, "cue = solo: the other track is not cut from MAIN (%.3f)", rms(r.mainL, 4800));
		r.c.cueSolo = false;
		r.c.splitCue = true;
		r.c.cueMix = 0.5f;
		r.clear();
		r.run(9600);
		CHECK(std::fabs(rms(r.phL, 4800) - 1.4142f) < 0.02f, "split cue: the left ear is not the cue (%.3f)", rms(r.phL, 4800));
		CHECK(rms(r.phR, 4800) > 2.3f, "split cue: the right ear is not the main (%.3f)", rms(r.phR, 4800));
	}
}

// Printed on request, to set the filters' levels by ear and by number. Not a pass/fail test.
// The pan: the same power at every place, the centre untouched, a side alone 3 dB up and the other silent.
static void testPan()
{
	const size_t settled = 4800;
	float centre = 0.f;
	for (int step = -8; step <= 8; step++) {
		const float pan = (float) step / 8.f;
		Rig r;
		r.c.softLimit = false;
		r.track(0);
		r.c.pan[0] = pan;
		r.run(9600);
		const float l = rms(r.mainL, settled), rr = rms(r.mainR, settled);
		const float power = l * l + rr * rr;
		if (step == -8)
			centre = 2.f * 12.5f; // a 5 V sine on both sides
		CHECK(std::fabs(power / centre - 1.f) < 2e-3f, "pan %+.3f: the power is %.4f times the centre's", pan, power / centre);
		if (step == 0) {
			float worst = 0.f;
			for (size_t i = 0; i < r.mainL.size(); i++)
				worst = std::max(worst, std::fabs(r.mainL[i] - 5.f * std::sin(kTwoPi * 100.f * (float) i / (float) kFs)));
			CHECK(worst < 2e-4f, "pan: the centre changes the track (worst error %g V)", worst);
			CHECK(std::memcmp(r.mainL.data(), r.mainR.data(), r.mainL.size() * sizeof(float)) == 0, "pan: the centre is not the middle");
		}
		if (step == -8)
			CHECK(peak(r.mainR) == 0.f && std::fabs(l / rr - 1.f) > 1e3f, "pan: full left leaves %g V on the right", peak(r.mainR));
		if (step == 8)
			CHECK(peak(r.mainL) == 0.f, "pan: full right leaves %g V on the left", peak(r.mainL));
		if (step < 0)
			CHECK(l > rr, "pan %+.3f: the left is not the louder side", pan);
		if (step > 0)
			CHECK(rr > l, "pan %+.3f: the right is not the louder side", pan);
	}
	{ // a stereo track: a balance, each side keeps its own signal
		Rig r;
		r.c.softLimit = false;
		r.track(0);
		r.c.stereo[0] = true;
		r.source = [](int, int ch, long i) { return 5.f * std::sin(kTwoPi * (ch ? 150.f : 100.f) * (float) i / (float) kFs); };
		r.c.pan[0] = -1.f;
		r.run(9600);
		CHECK(peak(r.mainR) == 0.f, "balance: full left leaves %g V on the right", peak(r.mainR));
		float worst = 0.f;
		for (size_t i = 0; i < r.mainL.size(); i++)
			worst = std::max(worst, std::fabs(r.mainL[i] - 1.41421356f * 5.f * std::sin(kTwoPi * 100.f * (float) i / (float) kFs)));
		CHECK(worst < 5e-4f, "balance: full left is not the left input 3 dB up (worst error %g V)", worst);
	}
	{ // a jump from side to side: the power holds on the way, so the place moves and not the two gains
		Rig r;
		r.c.softLimit = false;
		r.track(0);
		r.source = [](int, int, long) { return 5.f; };
		r.c.pan[0] = -1.f;
		r.run(4800);
		r.clear();
		r.c.pan[0] = 1.f;
		r.run(4800);
		float low = 1e9f, high = 0.f, firstStep = std::fabs(r.mainR[0]);
		for (size_t i = 0; i < r.mainL.size(); i++) {
			const float p = (r.mainL[i] * r.mainL[i] + r.mainR[i] * r.mainR[i]) / 50.f;
			low = std::min(low, p);
			high = std::max(high, p);
		}
		CHECK(low > 0.995f && high < 1.005f, "pan jump: the power goes from %.4f to %.4f of its value", low, high);
		CHECK(firstStep < 0.1f && maxStep(r.mainR) < 0.1f && maxStep(r.mainL) < 0.1f, "pan jump: a step of %.3f V",
		      std::max(firstStep, std::max(maxStep(r.mainR), maxStep(r.mainL))));
		CHECK(peak(r.mainL, 2400) == 0.f, "pan jump: %g V left on the left after 50 ms", peak(r.mainL, 2400));
	}
	expectNoClick("pan from left to right", [](Controls& c) { c.pan[0] = -1.f; }, [](Controls& c) { c.pan[0] = 1.f; });
	expectNoClick("pan back to the centre", [](Controls& c) { c.pan[1] = 1.f; }, [](Controls& c) { c.pan[1] = 0.f; });
	{ // the sends follow the pan, the cue does not
		Rig r;
		r.track(0);
		r.c.aux[0][0] = 1.f;
		r.c.cue[0] = true;
		r.c.cueMix = 0.f;
		r.c.pan[0] = 1.f;
		r.run(9600);
		CHECK(peak(r.send0) == 0.f && rms(r.send0R, settled) > 4.f, "pan: the send is not at the track's place (left %g V, right %g V)",
		      peak(r.send0), rms(r.send0R, settled));
		CHECK(rms(r.phL, settled) > 1.f, "pan: the cue is not heard before the pan (%g V in the left ear)", rms(r.phL, settled));
	}
	{ // not a number: the centre; beyond the range: the side
		Rig r;
		r.c.softLimit = false;
		r.track(0);
		r.c.pan[0] = std::nanf("");
		r.run(4800);
		CHECK(allFinite(r.mainL) && std::fabs(rms(r.mainL, 2400) - rms(r.mainR, 2400)) < 1e-4f && rms(r.mainL, 2400) > 3.f, "pan: not a number is not the centre");
		r.clear();
		r.c.pan[0] = 1e30f;
		r.run(4800);
		CHECK(allFinite(r.mainL) && allFinite(r.mainR) && peak(r.mainL, 2400) == 0.f, "pan: a wild value is not the right side");
	}
}

// Two test signals for the compressor, 5 V peak and mono: a drum loop at 120 BPM (a kick on the beats, a snare on 2
// and 4, a hat on the eighths, about 17 dB of crest) and a pad (a chord of three saws that swells, about 6 dB).
static float drumLoop(long i, double fs)
{
	const double t = (double) i / fs;
	const double beat = std::fmod(t, 0.5), eighth = std::fmod(t, 0.25);
	uint32_t h = (uint32_t) i * 2654435761u;
	h ^= h >> 15;
	h *= 2246822519u;
	h ^= h >> 13;
	const float noise = (float) (int32_t) h / 2147483648.f;
	const float kick = (float) (std::exp(-beat / 0.12) * std::sin(6.283185307179586 * (55.0 * beat + 1.5 * (1.0 - std::exp(-beat * 25.0)))));
	const bool snareBeat = ((long) (t / 0.5)) % 2 == 1;
	const float snare = snareBeat ? (float) (std::exp(-beat / 0.06) * (0.6 * noise + 0.4 * std::sin(6.283185307179586 * 190.0 * beat))) : 0.f;
	const float hat = 0.25f * noise * (float) std::exp(-eighth / 0.015);
	return 5.f * 0.8f * (kick + 0.7f * snare + hat);
}
static float padChord(long i, double fs)
{
	const double t = (double) i / fs;
	double s = 0.0;
	for (double hz : {110.0, 138.59, 164.81})
		s += 2.0 * (hz * t - std::floor(hz * t)) - 1.0;
	return (float) (5.0 * (s / 3.0) * (0.55 + 0.45 * std::sin(6.283185307179586 * 0.25 * t)));
}

// The compressor of a track: at 0 it is not there at all; up, it holds the peaks harder and harder while the makeup
// keeps the track about as loud; it comes back from silence with nothing held; no clicks; every rate; a restart
// keeps nothing.
static void testComp()
{
	const size_t settled = 48000;
	// at 0: the track bit for bit as without a compressor, whatever the character and the times; and back at 0,
	// once the reduction is back, the same samples again
	{
		Rig a, b;
		for (Rig* r : {&a, &b}) {
			r->c.softLimit = false;
			r->track(0);
			r->source = [](int, int, long i) { return drumLoop(i, kFs); };
		}
		b.c.compCharacter = kCompFet;
		b.c.compTimes = kCompFast;
		b.c.comp[0] = 1.f;
		float most = 0.f;
		b.perBlock = [&](Controls&, long) { most = std::max(most, b.e.trackGr[0]); };
		a.run(48000);
		b.run(48000);
		b.perBlock = nullptr;
		CHECK(most > 3.f, "comp: no reduction at the top (%.2f dB at most)", most);
		b.c.comp[0] = 0.f;
		a.clear();
		b.clear();
		a.run(96000);
		b.run(96000);
		CHECK(b.e.trackGr[0] == 0.f, "comp: back at 0, %.3g dB of reduction still shows", b.e.trackGr[0]);
		size_t from = 0;
		for (size_t i = 0; i < a.mainL.size(); i++)
			if (a.mainL[i] != b.mainL[i])
				from = i + 1;
		CHECK(from < 24000, "comp: back at 0, the track is not the untouched one after %.0f ms", 1000.0 * (double) from / kFs);
		Rig c;
		c.c.softLimit = false;
		c.track(0);
		c.source = a.source;
		c.c.compCharacter = kCompOpto;
		c.c.compTimes = kCompSlow;
		c.c.comp[1] = std::nanf(""); // a track with no input, and a NaN: nothing
		c.c.comp[0] = -3.f;
		c.run(48000);
		Rig d;
		d.c.softLimit = false;
		d.track(0);
		d.source = a.source;
		d.run(48000);
		CHECK(std::memcmp(c.mainL.data(), d.mainL.data(), c.mainL.size() * sizeof(float)) == 0 && c.e.trackGr[0] == 0.f,
		      "comp: at 0 the character and the times change the track");
		CHECK(std::memcmp(c.phL.data(), d.phL.data(), c.phL.size() * sizeof(float)) == 0, "comp: at 0 the cue is not the track");
	}
	// up: more reduction, about the same loudness, for every character and times, on drums and on a pad
	const char* sources[2] = {"drums", "pad"};
	for (int s = 0; s < 2; s++)
		for (int ch = 0; ch < kCompCharacters; ch++)
			for (int tm = 0; tm < kCompTimesCount; tm++) {
				float last = -1.f, worst = 0.f, ref = 0.f, refPeak = 0.f, worstPeak = 0.f;
				for (float amount : {0.f, 0.1f, 0.25f, 0.5f, 0.75f, 1.f}) {
					Rig r;
					r.c.softLimit = false;
					r.track(0);
					r.c.compCharacter = ch;
					r.c.compTimes = tm;
					r.c.comp[0] = amount;
					r.source = s == 0 ? std::function<float(int, int, long)>([](int, int, long i) { return drumLoop(i, kFs); })
					                  : std::function<float(int, int, long)>([](int, int, long i) { return padChord(i, kFs); });
					double grSum = 0.0;
					long grCount = 0;
					r.perBlock = [&](Controls&, long block) {
						if (block * kBlock >= (long) settled) {
							grSum += r.e.trackGr[0];
							grCount++;
						}
					};
					r.run(4 * 48000);
					const float level = 20.f * std::log10(rms(r.mainL, settled)), top = 20.f * std::log10(peak(r.mainL, settled));
					const float gr = (float) (grSum / (double) std::max(1L, grCount));
					if (amount == 0.f) {
						ref = level;
						refPeak = top;
						CHECK(gr == 0.f, "comp: reduction at 0");
					}
					else {
						worst = std::max(worst, std::fabs(level - ref));
						worstPeak = std::max(worstPeak, top - refPeak);
						CHECK(gr > last + 0.01f, "comp %s %s on %s: %.2f dB of reduction at %.2f, %.2f below", compCharacterName(ch),
						      compTimesName(tm), sources[s], gr, amount, last);
					}
					CHECK(allFinite(r.mainL) && allFinite(r.mainR), "comp %s %s on %s at %.2f: not a number", compCharacterName(ch),
					      compTimesName(tm), sources[s], amount);
					last = gr;
				}
				CHECK(last > 1.5f, "comp %s %s on %s: %.2f dB of reduction at the top", compCharacterName(ch), compTimesName(tm), sources[s], last);
				CHECK(worst < 2.5f, "comp %s %s on %s: the loudness moves by %.2f dB", compCharacterName(ch), compTimesName(tm), sources[s], worst);
				CHECK(worstPeak < 6.f, "comp %s %s on %s: the peaks rise by %.2f dB", compCharacterName(ch), compTimesName(tm), sources[s], worstPeak);
				if (std::getenv("MIXETTE_COMP"))
					std::printf("comp %-7s %-6s %-5s loudness within %.2f dB, peaks %+.2f dB\n", compCharacterName(ch), compTimesName(tm),
					            sources[s], worst, worstPeak);
			}
	// silence: the reduction comes back to nothing, the output is exact zeros, and the track that comes back sounds
	// as on a compressor that only ever heard silence (after 16 s: the Opto keeps a memory of 2 s, its character)
	for (int ch = 0; ch < kCompCharacters; ch++) {
		Rig a, b;
		for (Rig* r : {&a, &b}) {
			r->c.softLimit = false;
			r->track(0);
			r->c.compCharacter = ch;
			r->c.compTimes = kCompSlow;
			r->c.comp[0] = 1.f;
		}
		a.source = [](int, int, long i) { return i < 48000 ? drumLoop(i, kFs) : i < 17 * 48000 ? 0.f : drumLoop(i - 17 * 48000, kFs); };
		b.source = [](int, int, long i) { return i < 17 * 48000 ? 0.f : drumLoop(i - 17 * 48000, kFs); };
		a.run(17 * 48000);
		b.run(17 * 48000);
		CHECK(a.e.trackGr[0] < 1e-3f, "comp %s: %.3g dB still held after 16 s of silence", compCharacterName(ch), a.e.trackGr[0]);
		CHECK(peak(a.mainL, 3 * 48000) == 0.f, "comp %s: %g V in the silence", compCharacterName(ch), peak(a.mainL, 3 * 48000));
		a.clear();
		b.clear();
		a.run(48000);
		b.run(48000);
		float diff = 0.f;
		for (size_t i = 0; i < a.mainL.size(); i++)
			diff = std::max(diff, std::fabs(a.mainL[i] - b.mainL[i]));
		CHECK(diff < 1e-3f, "comp %s: after the silence the track is %.3g V away from a fresh compressor's", compCharacterName(ch), diff);
	}
	// every rate: numbers, and the same reduction (its times follow the rate)
	for (int ch = 0; ch < kCompCharacters; ch++) {
		float ref = 0.f;
		for (double fs : {48000.0, 44100.0, 96000.0}) {
			Rig r;
			r.e.prepare(fs);
			r.c.softLimit = false;
			r.track(0);
			r.c.compCharacter = ch;
			r.c.compTimes = kCompFast;
			r.c.comp[0] = 0.8f;
			r.source = [fs](int, int, long i) { return drumLoop(i, fs); };
			double grSum = 0.0;
			long grCount = 0;
			r.perBlock = [&](Controls&, long block) {
				if ((double) (block * kBlock) >= fs) {
					grSum += r.e.trackGr[0];
					grCount++;
				}
			};
			r.run((long) (3 * fs));
			const float gr = (float) (grSum / (double) std::max(1L, grCount));
			CHECK(allFinite(r.mainL) && allFinite(r.mainR) && allFinite(r.phL), "comp %s: not a number at %.0f Hz", compCharacterName(ch), fs);
			if (fs == 48000.0)
				ref = gr;
			else
				CHECK(std::fabs(gr - ref) < 1.f, "comp %s: %.2f dB of reduction at %.0f Hz, %.2f dB at 48 kHz", compCharacterName(ch), gr, fs, ref);
		}
	}
	// no clicks: the knob, the character and the times, on the 100 Hz tone
	expectNoClick("comp up", [](Controls&) {}, [](Controls& c) { c.comp[0] = c.comp[1] = 1.f; });
	expectNoClick("comp back to 0", [](Controls& c) { c.comp[0] = c.comp[1] = 1.f; }, [](Controls& c) { c.comp[0] = c.comp[1] = 0.f; });
	expectNoClick("comp up, cue", [](Controls& c) { c.cue[0] = true; }, [](Controls& c) { c.comp[0] = 1.f; }, true);
	for (int ch = 0; ch < kCompCharacters; ch++) {
		char name[64];
		std::snprintf(name, sizeof name, "comp: %s to the next character", compCharacterName(ch));
		expectNoClick(name, [ch](Controls& c) { c.comp[0] = c.comp[1] = 0.7f; c.compCharacter = ch; },
		              [ch](Controls& c) { c.compCharacter = (ch + 1) % kCompCharacters; });
	}
	for (int tm = 0; tm < kCompTimesCount; tm++) {
		char name[64];
		std::snprintf(name, sizeof name, "comp: %s to the next times", compTimesName(tm));
		expectNoClick(name, [tm](Controls& c) { c.comp[0] = c.comp[1] = 0.7f; c.compTimes = tm; },
		              [tm](Controls& c) { c.compTimes = (tm + 1) % kCompTimesCount; });
	}
	// a turn of the knob on drums: the level glides, with no bump above the two settings' own
	{
		Rig r;
		r.c.softLimit = false;
		r.track(0);
		r.source = [](int, int, long i) { return drumLoop(i, kFs); };
		r.run(96000);
		const float before = peak(r.mainL, 48000);
		r.clear();
		r.c.comp[0] = 1.f;
		r.run(96000);
		const float during = peak(r.mainL, 0), after = peak(r.mainL, 48000);
		std::printf("comp up on drums: peaks %.2f V before, %.2f V while it settles, %.2f V after\n", before, during, after);
		CHECK(during < 1.12f * std::max(before, after), "comp up on drums: a bump of %.2f V over %.2f V", during, std::max(before, after));
	}
	// a restart keeps nothing: a used engine reset, against a fresh one, bit for bit
	{
		Rig used, fresh;
		for (Rig* r : {&used, &fresh}) {
			r->c.softLimit = false;
			r->track(0);
			r->source = [](int, int, long i) { return drumLoop(i, kFs); };
		}
		used.c.comp[0] = 1.f;
		used.c.compCharacter = kCompOpto;
		used.c.compTimes = kCompFast;
		used.run(48000);
		used.e.reset();
		used.n = 0;
		used.clear();
		for (Rig* r : {&used, &fresh}) {
			r->c.comp[0] = 0.6f;
			r->c.compCharacter = kCompVca;
			r->c.compTimes = kCompMedium;
		}
		used.run(48000);
		fresh.run(48000);
		CHECK(std::memcmp(used.mainL.data(), fresh.mainL.data(), used.mainL.size() * sizeof(float)) == 0,
		      "comp: a restarted engine does not sound as a fresh one");
	}
}

// The drum loop's highest peak (its hat and kick meet above the 5 V of a hit alone), measured once.
static float drumsPeak()
{
	static const float p = [] {
		float m = 0.f;
		for (long k = 0; k < 8 * 48000; k++)
			m = std::max(m, std::fabs(drumLoop(k, 48000.0)));
		return m;
	}();
	return p;
}

// A mix, mono: the drum loop and the pad together, scaled to the RMS asked for (in volts).
static float mixAt(long i, double fs, float rmsVolts)
{
	// the RMS of drums + pad over their 8 s period, measured once
	static const float own = [] {
		double s = 0.0;
		const long n = 8 * 48000;
		for (long k = 0; k < n; k++) {
			const double x = (double) drumLoop(k, 48000.0) + (double) padChord(k, 48000.0);
			s += x * x;
		}
		return (float) std::sqrt(s / (double) n);
	}();
	return (drumLoop(i, fs) + padChord(i, fs)) * (rmsVolts / own);
}

// The auto gain (on by default): the makeup is a static gain set by COMP alone. On, the track keeps its loudness
// within about 2 dB at the default character and times (over 8 s: two swells of the pad); off, the compressor only
// lowers the track, sample by sample, so it never sends more into MAIN than the track itself; on against off is one
// constant ratio over the whole render (nothing pumps); turning it off or on glides.
static void testAutoGain()
{
	const size_t settled = 48000;
	auto render = [](int ch, int tm, float amount, bool autoGain, const std::function<float(long)>& src, long samples) {
		Rig r;
		r.c.softLimit = false;
		r.track(0);
		r.c.compCharacter = ch;
		r.c.compTimes = tm;
		r.c.comp[0] = amount;
		r.c.compAutoGain = autoGain;
		r.source = [src](int, int, long i) { return src(i); };
		r.run(samples);
		return r.mainL;
	};
	const std::function<float(long)> drums = [](long i) { return drumLoop(i, kFs); };
	const std::function<float(long)> pad = [](long i) { return padChord(i, kFs); };
	const std::function<float(long)> mix = [](long i) { return mixAt(i, kFs, 10.f * 0.125893f); }; // -18 dBFS RMS, 10 V = 0 dBFS
	const std::function<float(long)>* sources[3] = {&drums, &pad, &mix};
	const char* names[3] = {"drums", "pad", "mix at -18 dBFS"};
	for (int s = 0; s < 3; s++) {
		const std::vector<float> dry = render(kCompVca, kCompMedium, 0.f, true, *sources[s], 9 * 48000);
		const float ref = 20.f * std::log10(rms(dry, settled));
		float worst = 0.f;
		for (float amount : {0.1f, 0.25f, 0.5f, 0.75f, 1.f}) {
			const std::vector<float> on = render(kCompVca, kCompMedium, amount, true, *sources[s], 9 * 48000);
			worst = std::max(worst, std::fabs(20.f * std::log10(rms(on, settled)) - ref));
		}
		CHECK(worst < 2.25f, "auto gain: at the default character and times, the %s move by %.2f dB", names[s], worst);
	}
	for (int ch = 0; ch < kCompCharacters; ch++)
		for (int tm = 0; tm < kCompTimesCount; tm++) {
			const std::vector<float> on = render(ch, tm, 1.f, true, drums, 2 * 48000);
			const std::vector<float> off = render(ch, tm, 1.f, false, drums, 2 * 48000);
			float over = 0.f;
			for (size_t i = 0; i < off.size(); i++)
				over = std::max(over, std::fabs(off[i]) - std::fabs(drumLoop((long) i, kFs)));
			CHECK(over <= 1e-5f, "auto gain off, %s %s: the track leaves %.3g V above its input", compCharacterName(ch), compTimesName(tm), over);
			// on against off, by windows of 50 ms once the makeup is in place: one ratio, which is the makeup
			float lo = 1e9f, hi = -1e9f;
			for (size_t w = 4800; w + 2400 <= on.size(); w += 2400) {
				double a = 0.0, b = 0.0;
				for (size_t i = w; i < w + 2400; i++) {
					a += (double) on[i] * on[i];
					b += (double) off[i] * off[i];
				}
				const float db = 10.f * (float) std::log10(a / b);
				lo = std::min(lo, db);
				hi = std::max(hi, db);
			}
			CHECK(hi - lo < 0.01f && lo > 0.5f, "auto gain, %s %s: on against off moves from %+.3f to %+.3f dB", compCharacterName(ch),
			      compTimesName(tm), lo, hi);
		}
	expectNoClick("auto gain turned off", [](Controls& c) { c.comp[0] = c.comp[1] = 1.f; c.compCharacter = kCompFet; },
	              [](Controls& c) { c.compAutoGain = false; });
	expectNoClick("auto gain turned on", [](Controls& c) { c.comp[0] = c.comp[1] = 1.f; c.compCharacter = kCompFet; c.compAutoGain = false; },
	              [](Controls& c) { c.compAutoGain = true; });
}

// The levels with and without the auto gain (dBFS, 10 V = 0 dBFS as on VCV's audio interface): the RMS and the
// highest peak on MAIN, the soft limiter off, then the samples over 10 V; and the highest peak with the limiter on.
static void autoGainLevels()
{
	struct Src { const char* name; std::function<float(long)> f; };
	const Src srcs[] = {
		{"sine 1 kHz, 0 dBFS", [](long i) { return 10.f * std::sin(kTwoPi * 1000.f * (float) i / (float) kFs); }},
		{"mix, -18 dBFS RMS", [](long i) { return mixAt(i, kFs, 10.f * 0.125893f); }},
		{"drums, 0 dBFS peak", [](long i) { return drumLoop(i, kFs) * (10.f / drumsPeak()); }},
	};
	auto db = [](float v) { return 20.f * std::log10(std::max(1e-9f, v / 10.f)); };
	for (const Src& s : srcs)
		for (int ch : {kCompVca, kCompFet, kCompOpto, kCompVariMu})
			for (float amount : {0.f, 0.25f, 0.5f, 1.f})
				for (bool autoGain : {true, false}) {
					if (amount == 0.f && !autoGain)
						continue;
					float lev[2], top[2];
					long over = 0;
					for (int lim = 0; lim < 2; lim++) {
						Rig r;
						r.c.softLimit = lim == 1;
						r.track(0);
						r.c.compCharacter = ch;
						r.c.comp[0] = amount;
						r.c.compAutoGain = autoGain;
						r.source = [&s](int, int, long i) { return s.f(i); };
						r.run(9 * 48000);
						lev[lim] = db(rms(r.mainL, 48000));
						top[lim] = db(peak(r.mainL, 48000));
						if (lim == 0)
							for (size_t i = 48000; i < r.mainL.size(); i++)
								over += std::fabs(r.mainL[i]) > 10.f;
					}
					std::printf("%-19s %-7s COMP %.2f auto gain %-3s: RMS %6.1f dBFS, peak %+5.1f dBFS, %6ld samples over 0 dBFS; limiter on: peak %+5.1f\n",
					            s.name, compCharacterName(ch), amount, autoGain ? "on" : "off", lev[0], top[0], over, top[1]);
				}
}

static void measure()
{
	const float freqs[] = {50.f, 100.f, 1000.f, 5000.f};
	const float knobs[] = {-0.9f, -0.5f, -0.2f, 0.2f, 0.5f, 0.9f};
	for (int type = 0; type < kTypes; type++) {
		for (float res : {0.f, 0.5f, 1.f}) {
			std::printf("%s res %.1f\n", typeCode(type), res);
			for (float knob : knobs) {
				std::printf("  knob %+.1f:", knob);
				for (float hz : freqs) {
					Rig r;
					r.c.softLimit = false;
					r.track(0);
					r.c.type[0] = type;
					r.c.filter[0] = knob;
					r.c.trackRes = res;
					r.source = [hz](int, int, long i) { return 5.f * std::sin(kTwoPi * hz * (float) i / (float) kFs); };
					r.run(24000);
					std::printf("  %5.0f Hz %6.1f dB (peak %5.1f V)", hz, 20.f * std::log10(std::max(1e-6f, rms(r.mainL, 12000) / 3.5355f)), peak(r.mainL, 12000));
				}
				std::printf("\n");
			}
		}
	}
}

// The level of a full mix (pink noise) through each type, along the knob: what the hand hears as "louder" or "quieter".
static void loudness()
{
	const float knobs[] = {-1.f, -0.8f, -0.6f, -0.4f, -0.2f, -0.1f, 0.1f, 0.2f, 0.4f, 0.6f, 0.8f, 1.f};
	std::printf("knob         ");
	for (float knob : knobs)
		std::printf(" %+5.1f", knob);
	std::printf("   (dB of pink noise, then the highest peak in V for 5 V peaks in)\n");
	for (int type = 0; type < kTypes; type++) {
		for (float res : {0.f, 0.3f, 1.f}) {
			std::printf("%s res %.1f:", typeCode(type), res);
			float worst = 0.f;
			for (float knob : knobs) {
				Rig r;
				r.c.softLimit = false;
				r.track(0);
				r.c.type[0] = type;
				r.c.filter[0] = knob;
				r.c.trackRes = res;
				uint32_t seed = 777u;
				float b0 = 0.f, b1 = 0.f, b2 = 0.f;
				double in2 = 0.0;
				r.source = [&](int, int ch, long) {
					if (ch == 1)
						return 0.f;
					seed = seed * 1664525u + 1013904223u;
					const float white = (float) (int32_t) seed / 2147483648.f;
					b0 = 0.99765f * b0 + white * 0.0990460f; // Paul Kellet's economy pink filter
					b1 = 0.96300f * b1 + white * 0.2965164f;
					b2 = 0.57000f * b2 + white * 1.0526913f;
					const float pink = 1.3f * (b0 + b1 + b2 + white * 0.1848f);
					in2 += (double) pink * pink;
					return pink;
				};
				r.run(96000);
				const float in = (float) std::sqrt(in2 / 96000.0);
				std::printf(" %+5.1f", 20.f * std::log10(std::max(1e-6f, rms(r.mainL, 24000) / in)));
				worst = std::max(worst, peak(r.mainL, 24000));
			}
			std::printf("   %.1f\n", worst);
		}
	}
}

int main(int argc, char** argv)
{
	if (argc > 1 && std::strcmp(argv[1], "measure") == 0) {
		measure();
		return 0;
	}
	if (argc > 1 && std::strcmp(argv[1], "loudness") == 0) {
		loudness();
		return 0;
	}
	if (argc > 1 && std::strcmp(argv[1], "autogain") == 0) {
		autoGainLevels();
		return 0;
	}
	testNeutral();
	testClicks();
	testTypeChange();
	testRightJoins();
	testSweep();
	testBounds();
	testRates();
	testLadderOption();
	testLadderOptionKeepsPlaying();
	testLadderRest();
	testRouting();
	testPan();
	testComp();
	testAutoGain();
	std::printf("mixette_engine_test: %d checks, %d failed\n", checks, failures);
	return failures ? 1 : 0;
}
