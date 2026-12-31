// pARtiCuLeS's engine without Rack: envelopes, exact timing on a clock and free running, grains that never cross the
// write head, a new buffer taken without a click, the shimmer that stays bounded, and the cost.
//   g++ -std=c++17 -O2 -D_USE_MATH_DEFINES -I src -I src/dep/bidoo-dsp tools/tests/particules_engine_test.cpp -o particules_test && ./particules_test
#include "ParticulesEngine.hpp"
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <vector>

using namespace particules;

static int failures = 0;
#define CHECK(c, ...) do { if (!(c)) { failures++; std::printf("FAIL %s:%d: ", __FILE__, __LINE__); std::printf(__VA_ARGS__); std::printf("\n"); } } while (0)

static const double SR = 48000.0;

// Runs the engine for `seconds` on a sine (103 Hz, 1 = 5 V), clock pulses at 120 BPM as positions, and returns the
// output; counts the grains started.
struct Run {
	Engine e;
	Controls c;
	std::vector<float> outL, outR;
	std::vector<int64_t> starts;
	int64_t frame = 0;
	double bpm = 120.0;
	float amp = 1.f;
	std::vector<int64_t> trigAt;
	Run() {
		e.prepare(SR);
		e.seed(7);
	}
	void go(double seconds) {
		const int blocks = (int)(seconds * SR / kBlock);
		float inL[kBlock], inR[kBlock], oL[kBlock], oR[kBlock], env[kBlock];
		double ppq[kBlock];
		bool trig[kBlock] = {}, started[kBlock];
		float voct[1] = {0.f};
		for (int b = 0; b < blocks; b++) {
			for (int i = 0; i < kBlock; i++) {
				const int64_t f = frame + i;
				inL[i] = inR[i] = amp * (float)std::sin(2.0 * M_PI * 103.0 * (double)f / SR);
				ppq[i] = (double)f * bpm / 60.0 / SR;
				trig[i] = std::find(trigAt.begin(), trigAt.end(), f) != trigAt.end();
			}
			e.process(inL, inR, ppq, true, bpm, trig, voct, 1, c, oL, oR, started, env);
			for (int i = 0; i < kBlock; i++) {
				outL.push_back(oL[i]);
				outR.push_back(oR[i]);
				if (started[i])
					starts.push_back(frame + i);
			}
			frame += kBlock;
		}
	}
	// the largest second difference from sample `from` on (5 V scale)
	float worstJump(size_t from = 0) const {
		float m = 0.f;
		for (size_t n = std::max<size_t>(from, 2); n < outL.size(); n++) {
			m = std::max(m, 5.f * std::fabs(outL[n] - 2.f * outL[n - 1] + outL[n - 2]));
			m = std::max(m, 5.f * std::fabs(outR[n] - 2.f * outR[n - 1] + outR[n - 2]));
		}
		return m;
	}
	float peak(size_t from, size_t to) const {
		float m = 0.f;
		for (size_t n = from; n < std::min(to, outL.size()); n++)
			m = std::max(m, std::max(std::fabs(outL[n]), std::fabs(outR[n])));
		return m;
	}
};

static void envelopes() {
	Engine e;
	for (float a : {0.01f, 0.5f, 0.99f})
		for (float s : {0.f, 0.5f, 1.f}) {
			CHECK(e.envelope(0.f, a, s) == 0.f && e.envelope(1.f, a, s) == 0.f, "ends at 0 (attack %.2f soft %.1f)", a, s);
			float peak = 0.f;
			for (int i = 1; i < 1000; i++)
				peak = std::max(peak, e.envelope(i / 1000.f, a, s));
			CHECK(peak > 0.9f && peak <= 1.0001f, "peak %.3f (attack %.2f soft %.1f)", peak, a, s);
		}
	// percussive: full level within the first few percent, then falling
	CHECK(e.envelope(0.02f, 0.01f, 0.f) > 0.9f, "percussive attack");
	CHECK(e.envelope(0.5f, 0.01f, 0.f) < 0.1f, "percussive decay is sharp");
}

static void clockTiming() {
	Run r;
	r.c.clockMode = true;
	r.c.division = 13;          // 1/16
	r.c.chance = 1.f;
	r.c.count = 1;
	r.c.size = 0.02f;
	r.go(0.5);                  // half a second of sound in the buffer first
	r.starts.clear();
	const int64_t from = r.frame;
	r.go(4.0);                  // two bars at 120 BPM: 32 sixteenths
	CHECK(r.starts.size() == 32, "32 sixteenths in two bars, got %zu", r.starts.size());
	// each on the first sample at or after its sixteenth (6000 samples apart)
	bool exact = true;
	for (int64_t s : r.starts) {
		const int64_t rel = s % 6000;
		exact = exact && (rel == 0);
	}
	CHECK(exact, "every grain on its sixteenth's sample (first at %lld)", r.starts.empty() ? -1LL : (long long)(r.starts[0] - from));
	// triplets: 1/8T = 1/3 beat, 12 in two beats
	Run t;
	t.c.clockMode = true;
	t.c.division = 11;
	t.c.size = 0.02f;
	t.go(0.5);
	t.starts.clear();
	t.go(1.0);
	CHECK(t.starts.size() == 6, "six 1/8T in a second at 120 BPM, got %zu", t.starts.size());
	// COUNT starts several at once, CHANCE 0 none
	Run k;
	k.c.clockMode = true;
	k.c.division = 7;           // 1/4
	k.c.count = 3;
	k.c.size = 0.05f;
	k.go(0.5);
	k.starts.clear();
	k.go(1.0);
	CHECK(k.starts.size() == 2, "two quarters a second, got %zu", k.starts.size());
	Run z;
	z.c.clockMode = true;
	z.c.chance = 0.f;
	z.go(1.0);
	CHECK(z.starts.empty(), "CHANCE 0 starts nothing, got %zu", z.starts.size());
}

// RATE at 0: nothing on its own, COUNT grains on each TRIG, on that very sample
static void trigOnly() {
	Run r;
	r.c.rate = 0.f;
	r.c.count = 2;
	r.c.size = 0.05f;
	r.go(1.0);
	CHECK(r.starts.empty(), "RATE 0 starts nothing by itself, got %zu", r.starts.size());
	r.trigAt = {r.frame + 1000, r.frame + 30017};
	r.go(1.0);
	CHECK(r.starts.size() == 2 && r.starts[0] == r.trigAt[0] && r.starts[1] == r.trigAt[1], "a grain on each TRIG's sample (%zu)", r.starts.size());
	CHECK(r.e.active.load() == 0, "they ended");
}

static void freeTiming() {
	Run r;
	r.c.rate = 10.f;
	r.c.chaos = 0.f;
	r.c.size = 0.02f;
	r.go(0.5);
	r.starts.clear();
	r.go(2.0);
	CHECK(r.starts.size() == 20, "10 a second for two seconds, got %zu", r.starts.size());
	bool regular = true;
	for (size_t i = 1; i < r.starts.size(); i++)
		regular = regular && (r.starts[i] - r.starts[i - 1] == 4800);
	CHECK(regular, "CHAOS 0: every 4800 samples");
	Run c;
	c.c.rate = 10.f;
	c.c.chaos = 1.f;
	c.c.size = 0.02f;
	c.go(0.5);
	c.starts.clear();
	c.go(20.0);
	CHECK(c.starts.size() > 160 && c.starts.size() < 240, "CHAOS 1: about 10 a second on average, got %zu in 20 s", c.starts.size());
}

// No click with smooth grains anywhere: forward, reverse, ping-pong, pitched up and down, at the newest sound while it
// records (a grain crossing the write head would read the old sound against the new)
static void noClicks() {
	for (int dir = 0; dir < 4; dir++)
		for (float tune : {-12.f, 0.f, 12.f, 24.f}) {
			Run r;
			r.c.direction = dir;
			r.c.tune = tune;
			r.c.position = 1.f;     // the newest sound
			r.c.spray = 0.3f;
			r.c.size = 0.25f;
			r.c.rate = 30.f;
			r.c.chaos = 0.5f;
			r.c.shape = 0.5f;
			r.c.soft = 1.f;
			r.c.mix = 0.f;
			r.go(1.0);
			const size_t from = r.outL.size();
			r.go(3.0);
			const float j = r.worstJump(from);
			// a 103 Hz sine an octave or two up: its own second difference, times the overlap, is about 0.01 to 0.3 V
			const float limit = 0.12f * std::pow(2.f, std::max(0.f, tune) / 12.f) * std::pow(2.f, std::max(0.f, tune) / 12.f) + 0.08f;
			CHECK(j < limit, "direction %d tune %+.0f: worst jump %.3f V (limit %.3f)", dir, tune, j, limit);
		}
}

// A new buffer (a file loaded) while grains play: they fade out from the old one, no click; the old one comes back
static void bufferHandoff() {
	Run r;
	r.c.size = 0.3f;
	r.c.rate = 20.f;
	r.c.soft = 1.f;
	r.c.mix = 0.f;
	r.c.record = false;
	r.go(1.5);
	const size_t from = r.outL.size();
	Buffer *nb = new Buffer;
	std::vector<float> l((size_t)SR), rr((size_t)SR);
	for (size_t i = 0; i < l.size(); i++)
		l[i] = rr[i] = 0.8f * (float)std::sin(2.0 * M_PI * 307.0 * (double)i / SR);
	nb->fill(l.data(), rr.data(), (int64_t)l.size(), SR);
	r.e.pending.store(nb);
	r.go(1.0);
	CHECK(r.e.buffer() == nb, "the new buffer is the one read");
	Buffer *old = r.e.retired.exchange(nullptr);
	CHECK(old != nullptr, "the old buffer came back to be freed");
	delete old;
	const float j = r.worstJump(from);
	CHECK(j < 0.3f, "no click when the buffer changes: worst jump %.3f V", j);
}

static float burstPeak(float shimmer) {
	Run r;
	r.c.shimmer = shimmer;
	r.c.decay = 30.f;
	r.c.mix = 1.f;
	r.c.rate = 40.f;
	r.c.size = 0.1f;
	r.go(8.0);
	return r.peak(0, r.outL.size());
}

// Shimmer at the top, the longest decay: a burst, then silence for 20 s: the tail must not grow
static void shimmerBounded() {
	for (int iv = 0; iv < kNumIntervals; iv++) {
		Run r;
		r.c.shimmer = 1.f;
		r.c.interval = iv;
		r.c.decay = 30.f;
		r.c.mix = 1.f;
		r.c.rate = 40.f;
		r.c.size = 0.1f;
		r.go(2.0);
		r.c.rate = 0.05f;
		r.c.record = false;
		r.amp = 0.f;
		r.go(14.0);
		const size_t s = (size_t)SR;
		const float early = r.peak(3 * s, 6 * s), late = r.peak(12 * s, 16 * s);
		CHECK(std::isfinite(late) && late <= early * 1.5f + 1e-3f, "interval %s: the tail does not grow: %.3f then %.3f", kIntervalNames[iv], early, late);
	}
	Run r;
	r.c.shimmer = 1.f;
	r.c.decay = 30.f;
	r.c.mix = 1.f;
	r.c.rate = 40.f;
	r.c.size = 0.1f;
	r.go(2.0);
	r.c.rate = 0.05f;           // nearly no grains
	r.c.record = false;
	r.amp = 0.f;
	r.go(20.0);
	bool finite = true;
	for (float v : r.outL)
		finite = finite && std::isfinite(v);
	CHECK(finite, "finite output");
	const size_t s = (size_t)SR;
	const float early = r.peak(3 * s, 6 * s), late = r.peak(18 * s, 22 * s);
	CHECK(late <= early * 1.5f + 1e-3f, "the shimmer tail does not grow: %.3f then %.3f", early, late);
	const float with = burstPeak(1.f), without = burstPeak(0.f);
	CHECK(with < 1.6f * without, "the shimmer adds at most 60 %% to the reverb's peak: %.3f against %.3f", with, without);
}

static void cost() {
	Run r;
	r.c.rate = 200.f;
	r.c.size = 1.f;             // 64 grains at once
	r.c.shimmer = 0.5f;
	r.c.mix = 0.5f;
	r.go(1.0);
	const auto t0 = std::chrono::steady_clock::now();
	r.go(5.0);
	const double s = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
	std::printf("64 grains + reverb + shimmer: %.2f %% of a core\n", 100.0 * s / 5.0);
	for (int part = 0; part < 2; part++) {
		Run q;
		q.c.rate = part == 0 ? 200.f : 0.05f;
		q.c.size = part == 0 ? 1.f : 0.01f;
		q.c.shimmer = part == 0 ? 0.f : 0.5f;
		q.go(1.0);
		const auto u0 = std::chrono::steady_clock::now();
		q.go(5.0);
		const double us = std::chrono::duration<double>(std::chrono::steady_clock::now() - u0).count();
		std::printf("  %s: %.2f %%\n", part == 0 ? "64 grains + reverb, no shimmer" : "no grains, reverb + shimmer", 100.0 * us / 5.0);
	}
	CHECK(r.e.active.load() >= 60, "about 64 grains at once, got %d", r.e.active.load());
}

// The polyphonic outputs (F-689): one channel per V/O channel, dry. `nv` V/O channels, `pch` channels asked for
// (0: the mode is off). Returns the mono output too, to compare.
struct PolyRun {
	Engine e;
	Controls c;
	std::vector<float> outL, outR;
	std::vector<std::vector<float>> pl = std::vector<std::vector<float>>(kPolyMax), pe = std::vector<std::vector<float>>(kPolyMax);
	std::vector<float> sum;
	bool allFinite = true;
	std::vector<int> startsMono, startsPoly = std::vector<int>(kPolyMax, 0);
	PolyOut poly;
	int64_t frame = 0;
	PolyRun() {
		e.prepare(SR);
		e.seed(11);
		c.rate = 40.f;
		c.size = 0.05f;
		c.chaos = 0.5f;
		c.mix = 0.f;
		c.shimmer = 0.f;
		c.width = 1.f;
		c.level = 0.8f;
	}
	void go(double seconds, int nv, int pch, bool usePoly = true) {
		const int blocks = (int)(seconds * SR / kBlock);
		float inL[kBlock], inR[kBlock], oL[kBlock], oR[kBlock], env[kBlock];
		double ppq[kBlock] = {};
		bool trig[kBlock] = {}, started[kBlock];
		float voct[16];
		for (int k = 0; k < 16; k++)
			voct[k] = 0.1f * (float)k;
		for (int b = 0; b < blocks; b++) {
			for (int i = 0; i < kBlock; i++)
				inL[i] = inR[i] = (float)std::sin(2.0 * M_PI * 103.0 * (double)(frame + i) / SR);
			poly.channels = pch;
			e.process(inL, inR, ppq, false, 120.0, trig, voct, nv, c, oL, oR, started, env, usePoly ? &poly : nullptr);
			for (int i = 0; i < kBlock; i++) {
				outL.push_back(oL[i]);
				outR.push_back(oR[i]);
				startsMono.push_back(started[i] ? 1 : 0);
				float tot = 0.f;
				for (int k = 0; k < pch; k++) {
					tot += poly.l[k][i];
					allFinite = allFinite && std::isfinite(poly.l[k][i]) && std::isfinite(poly.env[k][i]);
					pl[k].push_back(poly.l[k][i]);
					pe[k].push_back(poly.env[k][i]);
					startsPoly[k] += poly.started[k][i] ? 1 : 0;
				}
				sum.push_back(tot);
			}
			frame += kBlock;
		}
	}
};

static void polyOutputs() {
	// the mono output is the same samples with the mode on or off
	PolyRun off, on;
	off.go(2.0, 4, 0, false);
	on.go(2.0, 4, 4);
	CHECK(off.outL == on.outL && off.outR == on.outR, "the mono outputs are the same samples with the polyphonic mode on");
	// MIX at 0: the channels sum to the mono output (LEVEL included), the grains' starts add up
	double worst = 0.0, peak = 0.0;
	for (size_t n = 24000; n < on.outL.size(); n++) {
		float s = 0.f;
		for (int k = 0; k < 4; k++)
			s += on.pl[k][n];
		worst = std::max(worst, (double)std::fabs(s - on.outL[n]));
		peak = std::max(peak, (double)std::fabs(on.outL[n]));
	}
	CHECK(peak > 0.05 && worst < 1e-5, "4 channels sum to the mono output: peak %.3f, worst difference %.2e", peak, worst);
	int total = 0, mono = 0;
	for (int k = 0; k < 4; k++) {
		total += on.startsPoly[k];
		CHECK(on.startsPoly[k] > 0, "channel %d got grains", k);
	}
	for (int v : on.startsMono)
		mono += v;
	CHECK(total == mono, "the grain flags per channel add up to the mono flags: %d against %d", total, mono);
	// each channel holds only its own grains: 2 V/O channels asked on 4 channels, the others are exactly silent
	PolyRun two;
	two.go(2.0, 2, 4);
	for (int k = 2; k < 4; k++) {
		float m = 0.f;
		for (float v : two.pl[k])
			m = std::max(m, std::fabs(v));
		CHECK(m == 0.f && two.startsPoly[k] == 0, "channel %d has no V/O channel behind it, so no grains", k);
	}
	float m0 = 0.f, m1 = 0.f;
	for (size_t n = 0; n < two.pl[0].size(); n++) {
		m0 = std::max(m0, std::fabs(two.pl[0][n]));
		m1 = std::max(m1, std::fabs(two.pl[1][n]));
	}
	CHECK(m0 > 0.05f && m1 > 0.05f, "both channels play: %.3f %.3f", m0, m1);
	// one V/O channel: one channel, the same as the mono output
	PolyRun one;
	one.go(1.0, 1, 1);
	double d1 = 0.0;
	for (size_t n = 0; n < one.outL.size(); n++)
		d1 = std::max(d1, (double)std::fabs(one.pl[0][n] - one.outL[n]));
	CHECK(d1 < 1e-6, "one channel equals the mono output: %.2e", d1);
	// the count drops (4 -> 2) and rises (-> 16) while grains play: nothing lost, nothing out of bounds, nothing not finite
	PolyRun sw;
	sw.go(1.0, 4, 4);
	sw.go(0.5, 2, 2);
	sw.go(0.5, 16, 16);
	sw.go(0.5, 3, 3);
	double sdiff = 0.0;
	for (size_t n = 24000; n < sw.outL.size(); n++)
		if (n < 48000 || n > 48000 + 2400)   // the first samples after a change glide with MIX / LEVEL smoothing only
			sdiff = std::max(sdiff, (double)std::fabs(sw.sum[n] - sw.outL[n]));
	const bool finite = sw.allFinite;
	CHECK(finite, "all channel samples stay finite when the count changes");
	CHECK(sdiff < 1e-5, "after a drop or a rise the channels still sum to the mono output (a grain folds into the last one): %.2e", sdiff);
}

static void polyCost() {
	for (int ch : {0, 1, 4, 16}) {
		PolyRun r;
		r.c.rate = 200.f;
		r.c.size = 1.f;
		r.c.mix = 0.5f;
		r.go(1.0, ch ? ch : 1, ch, ch > 0);
		double best = 1e9;
		for (int rep = 0; rep < 3; rep++) {
			PolyRun q;
			q.c = r.c;
			q.go(1.0, ch ? ch : 1, ch, ch > 0);
			const auto t0 = std::chrono::steady_clock::now();
			q.go(3.0, ch ? ch : 1, ch, ch > 0);
			best = std::min(best, std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count());
		}
		std::printf("  64 grains + reverb, %s %d: %.2f %%\n", ch ? "polyphonic" : "mono, V/O", ch ? ch : 1, 100.0 * best / 3.0);
	}
}

// the V/O turn counter stays bounded: started near the int limit it never goes negative or out of range, and across
// its wrap the grains still take the channels in the order of a counter that never wraps
static void voctTurnBounded() {
	for (int phase = 0; phase < 2; phase++) {
		Engine e;
		e.prepare(SR);
		e.seed(7);
		Controls c;
		float inL[kBlock] = {}, inR[kBlock] = {}, oL[kBlock], oR[kBlock], env[kBlock];
		double ppq[kBlock] = {};
		bool trig[kBlock] = {}, started[kBlock];
		float voct[5] = {0.f, 0.1f, 0.2f, 0.3f, 0.4f};
		const int t0 = phase == 0 ? 2147483647 - 2 : 720720 - 2;   // before the fix: 2^31 - 1 then negative, voct[] out of bounds
		e.setVoctTurn(t0);
		int bad = 0, grains = 0;
		for (int b = 0; b < 400 && grains < 30; b++) {
			const int nv = (phase == 1 && b >= 200) ? 3 : 5;   // the count changes while playing
			trig[0] = true;
			e.process(inL, inR, ppq, true, 120.0, trig, voct, nv, c, oL, oR, started, env);
			if (!started[0])
				continue;
			const int ch = e.lastSpawnChannel();
			if (ch < 0 || ch >= nv || e.voctTurn() < 0)
				bad++;
			if (phase == 1 && nv == 5 && ch != (int)(((int64_t)t0 + grains) % 5))
				bad++;
			grains++;
		}
		CHECK(grains >= 10 && bad == 0, "phase %d: grains %d, channel faults %d with the V/O counter near its limit", phase, grains, bad);
	}
}

// a grain reads the buffer band-limited at its own speed (F-1064; Hermite before): a tone that would fold back
// above the output's Nyquist is stopped, one under it passes whole, up to +48 semitones (16x)
static double grainRms(double cyclesPerSample, double step) {
	static Buffer b;
	const int64_t n = 1 << 18;
	std::vector<float> s((size_t)n);
	for (int64_t i = 0; i < n; i++)
		s[(size_t)i] = (float)std::sin(2.0 * M_PI * cyclesPerSample * (double)i);
	b.fill(s.data(), s.data(), n, 48000.0);
	double sq = 0.0, pos = 2000.37;   // away from the file's start (silence before it: an edge, not an alias)
	const int count = 4000;
	for (int k = 0; k < count; k++, pos += step) {
		float l, r;
		b.read(pos, step, l, r);
		sq += (double)l * l;
	}
	return std::sqrt(sq / count);
}

static void grainsBandLimited() {
	const double pass1 = grainRms(0.05, 1.0), pass4 = grainRms(0.02, 4.0), pass16 = grainRms(0.004, 16.0);
	const double fold2 = grainRms(0.30, 2.0), fold8 = grainRms(0.08, 8.0), fold16 = grainRms(0.04, 16.0);
	CHECK(std::fabs(pass1 - M_SQRT1_2) < 0.02 && std::fabs(pass4 - M_SQRT1_2) < 0.05 && std::fabs(pass16 - M_SQRT1_2) < 0.05,
	      "grain passband: rms %.3f at 1x, %.3f at 4x, %.3f at 16x", pass1, pass4, pass16);
	CHECK(fold2 < 0.03 && fold8 < 0.03 && fold16 < 0.03, "grain folds back: rms %.4f at 2x, %.4f at 8x, %.4f at 16x (Hermite: ~0.7)",
	      fold2, fold8, fold16);
	std::printf("grains: passband %.3f %.3f %.3f, folded %.1f %.1f %.1f dB at 2x 8x 16x\n", pass1, pass4, pass16,
	            20.0 * std::log10(fold2 / M_SQRT1_2 + 1e-12), 20.0 * std::log10(fold8 / M_SQRT1_2 + 1e-12),
	            20.0 * std::log10(fold16 / M_SQRT1_2 + 1e-12));
}

// a ring that has wrapped (written 2.5 times over), whose length is or is not a power of two: a read anywhere in it,
// across its index 0 too (one stretch of time once it has wrapped), gives what was recorded there; the oldest and the
// newest frames are read too (the kernel's reach older than the ring is history the copy still holds)
static void ringReads() {
	for (int64_t cap : {3000, 4096}) {
		Buffer b;
		b.allocate(cap, SR);
		const double f = 0.01;   // cycles a frame
		const int64_t total = cap * 5 / 2;
		for (int64_t i = 0; i < total; i++) {
			const float x = (float)std::sin(2.0 * M_PI * f * (double)i);
			b.record(x, -x, 1.f);
		}
		double worst = 0.0, worstAt = 0.0;
		for (double step : {1.0, 4.0, 16.0}) {
			const int margin = step > 4.0 ? 600 : step > 1.0 ? 140 : 40;   // the newest frames: the kernel's reach ahead is not written yet
			for (double p = 0.25; p < (double)cap; p += 7.5) {
				double back = (double)(b.write - 1) - p;
				back -= std::floor(back / (double)cap) * (double)cap;
				if (back < margin)
					continue;
				float l, r;
				b.read(p, step, l, r);
				const double want = std::sin(2.0 * M_PI * f * ((double)(total - 1) - back));
				const double err = std::max(std::fabs(l - want), std::fabs(r + want));
				if (err > worst) {
					worst = err;
					worstAt = back;
				}
			}
		}
		CHECK(b.length == cap && b.write == total % cap, "ring of %lld: length %lld, write %lld", (long long)cap, (long long)b.length,
		      (long long)b.write);
		CHECK(worst < 0.01, "ring of %lld after a wrap: error %.4f at %.1f frames back", (long long)cap, worst, worstAt);
		std::printf("ring of %lld, wrapped: worst read error %.5f\n", (long long)cap, worst);
	}
}

// A change of sample rate (REC on, the buffer recorded at another rate): a sine at 0.9 of the old Nyquist, taken down
// to a lower rate, leaves nothing above -80 dB but itself where it is still under the new Nyquist (F-1083; Hermite
// folded it back, at 96 -> 48 kHz near 0 dB). Taken up to a rate over 1 / 0.9 of the old one, the read is slower than
// 0.9x: the images of the top of the old band (0.46, 0.48 of it) lie just above the old Nyquist, where the plain Good
// kernel left them about 12 dB down (an octave-down grain then played them at 12.5 kHz); StepKernels' pitchDown()
// stops them (F-2012, as F-1978)
static double worstAlias(double fromRate, double toRate, double tone = 0.45) {
	const double f = tone * fromRate;
	const int64_t n = (int64_t)(fromRate * 1.0);
	std::vector<float> l((size_t)n), r((size_t)n);
	for (int64_t i = 0; i < n; i++)
		l[(size_t)i] = r[(size_t)i] = (float)std::sin(2.0 * M_PI * f * (double)i / fromRate);
	Buffer src, dst;
	src.fill(l.data(), r.data(), n, fromRate);
	dst.resampleFrom(src, toRate);
	const int N = 4096;
	const int64_t at = dst.length / 2 - N / 2;
	std::vector<double> w(N);
	double wsum = 0.0;
	for (int i = 0; i < N; i++) {
		const double x = 2.0 * M_PI * i / (N - 1);
		w[i] = 0.35875 - 0.48829 * std::cos(x) + 0.14128 * std::cos(2 * x) - 0.01168 * std::cos(3 * x);   // Blackman-Harris, -92 dB
		wsum += w[i];
	}
	const bool kept = f < 0.5 * toRate;   // the tone itself stays, the rest is what folded
	double worst = -300.0;
	for (int k = 1; k < N / 2; k++) {
		const double hz = k * toRate / N;
		if (kept && std::fabs(hz - f) < 6.0 * toRate / N)
			continue;
		double re = 0.0, im = 0.0;
		for (int i = 0; i < N; i++) {
			const double v = w[i] * dst.l[(size_t)(at + i)], ph = 2.0 * M_PI * (double)k * i / N;
			re += v * std::cos(ph);
			im -= v * std::sin(ph);
		}
		worst = std::max(worst, 20.0 * std::log10(std::sqrt(re * re + im * im) / (0.5 * wsum) + 1e-30));
	}
	return worst;
}
static void resampleNoAlias() {
	const double rates[][2] = {{96000.0, 48000.0}, {48000.0, 44100.0}, {96000.0, 44100.0}, {192000.0, 48000.0}};
	for (auto &rt : rates) {
		const double a = worstAlias(rt[0], rt[1]);
		std::printf("resample %.0f -> %.0f: worst alias %.1f dB\n", rt[0], rt[1], a);
		CHECK(a < -80.0, "resample %.0f -> %.0f: alias %.1f dB", rt[0], rt[1], a);
	}
	const double up[][2] = {{48000.0, 96000.0}, {44100.0, 96000.0}, {44100.0, 88200.0}};
	for (auto &rt : up)
		for (double tone : {0.46, 0.48}) {
			const double a = worstAlias(rt[0], rt[1], tone);
			std::printf("resample %.0f -> %.0f, a tone at %.2f of the old rate: worst image %.1f dB\n", rt[0], rt[1], tone, a);
			CHECK(a < -80.0, "resample %.0f -> %.0f, tone at %.2f: image %.1f dB", rt[0], rt[1], tone, a);
		}
}

int main() {
	ringReads();
	grainsBandLimited();
	envelopes();
	clockTiming();
	trigOnly();
	freeTiming();
	noClicks();
	bufferHandoff();
	shimmerBounded();
	cost();
	polyOutputs();
	polyCost();
	voctTurnBounded();
	resampleNoAlias();
	std::printf(failures ? "%d FAILED\n" : "all passed\n", failures);
	return failures ? 1 : 0;
}
