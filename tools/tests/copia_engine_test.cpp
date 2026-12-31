// cOPIA's engine without Rack: the loops' memory made for the rate (F-1069), a loop read back from the patch
// waiting for the audio to leave the loop it writes into (F-1067), the band-limited loop read above 1x (F-1068) and
// below 0.9x (F-2012), and the effect knob's saved places and the Vocoder slot (F-1946).
//   g++ -std=c++20 -O2 -D_USE_MATH_DEFINES -DPFFFT_STATIC_DEFINE -DBIDOO_DSP_NO_SEMAPHORE -I src/dep/bidoo-dsp -I src/dep/bidoo-dsp/third_party/pffft
//       -c src/dep/bidoo-dsp/src/Fft.cpp src/dep/bidoo-dsp/src/BackgroundWorker.cpp
//   gcc -O2 -DPFFFT_STATIC_DEFINE -c src/dep/bidoo-dsp/third_party/pffft/pffft*.c
//   g++ -std=c++17 -O2 -D_USE_MATH_DEFINES -DPFFFT_STATIC_DEFINE -DBIDOO_DSP_NO_SEMAPHORE -I src -I src/dep -I src/dep/bidoo-dsp -I src/dep/bidoo-dsp/third_party/pffft
//       tools/tests/copia_engine_test.cpp Fft.o BackgroundWorker.o pffft*.o -o copia_test && ./copia_test
#define BIDOO_DSP_GLITCH_LITE 1
// its own headers first, then the engine with its private part open: the test reads its loops and its reading mask
#include "dep/bidoo-dsp/bidoo/dsp/effects/glitch/Engine.h"
#include "dep/bidoo-dsp/bidoo/dsp/core/Random.h"
#include "dep/bidoo-dsp/bidoo/dsp/time/PulseClock.h"
#include "BidooStepRead.hpp"
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <thread>
#include <sstream>
#include <string>
#define private public
#include "CopiaEngine.hpp"
#undef private
#include <chrono>
#include <cstdio>
#include <memory>
#include <vector>

using namespace copia;

static int failures = 0;
#define CHECK(c, ...) do { if (!(c)) { failures++; std::printf("FAIL %s:%d: ", __FILE__, __LINE__); std::printf(__VA_ARGS__); std::printf("\n"); } } while (0)

// each loop holds kLoopSeconds at the engine's rate, not at 96 kHz; a higher rate later grows it
static void memory() {
	auto e = std::make_unique<Engine>();
	e->prepare(44100.0);
	const int64_t want = (int64_t)std::ceil(kLoopSeconds * 44100.0);
	CHECK(e->loops[0].capacity() == want && e->loops[1].capacity() == want, "44.1 kHz: %lld frames a loop, %lld wanted",
	      (long long)e->loops[0].capacity(), (long long)want);
	e->prepare(96000.0);
	CHECK(e->loops[0].capacity() == kLoopFrames, "96 kHz: %lld frames a loop", (long long)e->loops[0].capacity());
	e->prepare(48000.0);   // it only grows: what it holds stays
	CHECK(e->loops[0].capacity() == kLoopFrames, "back to 48 kHz: %lld frames a loop", (long long)e->loops[0].capacity());
	std::printf("memory: %.1f MB of loops at 44.1 kHz\n", 2.0 * 2.0 * want * sizeof(float) / 1048576.0);
}

// installLoop waits while the audio reads the loop it would write: it never gives up before its deadline, it leaves a
// loop still read at the deadline alone, it installs as soon as the loop is freed during the wait, and at once when
// free. Only lower bounds on the time (a busy machine makes every wait longer, never shorter).
static void installWait() {
	std::vector<float> l(48000, 0.25f), r(48000, -0.25f);
	auto install = [&](Engine &e) { e.installLoop(l.data(), r.data(), 48000, 0, 4.0, 0.0, 120.f, 48000.f); };
	auto installed = [](Engine &e) { return e.front.load() == 0 && e.loops[0].valid.load() && e.loops[0].l[100] == 0.25f; };
	{
		auto e = std::make_unique<Engine>();
		e->prepare(48000.0);
		e->reading.store(1);   // no loop plays yet (front -1): loop 0 is the one written, and the audio still reads it
		const auto t0 = std::chrono::steady_clock::now();
		install(*e);
		const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
		CHECK(ms >= 50.0, "a loop still read: gave up after %.1f ms, before its 50 ms deadline", ms);
		CHECK(e->front.load() == -1 && !e->loops[0].valid.load() && e->loops[0].l[100] == 0.f, "a loop still read was written into");
		std::printf("install: gave up after %.1f ms (deadline 50)\n", ms);
	}
	{
		auto e = std::make_unique<Engine>();
		e->prepare(48000.0);
		e->installWaitMax = std::chrono::milliseconds(60000);   // a deadline no busy machine reaches
		e->reading.store(1);
		std::thread audio([&] {
			std::this_thread::sleep_for(std::chrono::milliseconds(5));
			e->reading.store(0);   // the fade out ends during the wait
		});
		install(*e);
		audio.join();
		CHECK(installed(*e), "a loop freed during the wait was not installed");
	}
	{
		auto e = std::make_unique<Engine>();
		e->prepare(48000.0);
		e->installWaitMax = std::chrono::milliseconds(0);   // free: no wait needed, even with no time allowed
		install(*e);
		CHECK(installed(*e), "a free loop was not installed");
	}
}

// a loop holding a sine read at `step`: the RMS of what comes out (after the read's own delay)
static double readRms(double cyclesPerSample, double step) {
	static Loop lp;
	const int64_t n = 1 << 16;
	lp.allocate(n);
	lp.pre = 0;
	lp.frames = n;
	for (int64_t i = 0; i < n; i++)
		lp.l[(size_t)i] = lp.r[(size_t)i] = (float)std::sin(2.0 * M_PI * cyclesPerSample * (double)i);
	double sq = 0.0;
	int count = 0;
	double at = 1000.25;
	for (int k = 0; k < 8000; k++, at += step) {
		float l, r;
		Engine::readLoop(lp, at, step, l, r);
		sq += (double)l * l;
		count++;
	}
	return std::sqrt(sq / count);
}

// a tone below the output's Nyquist passes whole; one above it (it would fold back) is stopped
static void bandLimitedRead() {
	bidoo::dsp::StepKernels::shared();
	const double pass1 = readRms(0.05, 1.0), pass2 = readRms(0.1, 1.9);
	const double fold15 = readRms(0.40, 1.5), fold2 = readRms(0.30, 2.0);
	CHECK(std::fabs(pass1 - M_SQRT1_2) < 0.01 && std::fabs(pass2 - M_SQRT1_2) < 0.02, "passband: rms %.3f at 1x, %.3f at 1.9x", pass1, pass2);
	CHECK(fold15 < 0.01 && fold2 < 0.01, "a tone above Nyquist folds back: rms %.4f at 1.5x, %.4f at 2x (Hermite: ~0.7)", fold15, fold2);
	std::printf("read: passband %.3f %.3f, folded %.1f dB at 1.5x, %.1f dB at 2x\n", pass1, pass2,
	            20.0 * std::log10(fold15 / M_SQRT1_2 + 1e-12), 20.0 * std::log10(fold2 / M_SQRT1_2 + 1e-12));
	// past 2x (the stretched step-2 kernel): the top octave of the loop, above the output's Nyquist, is stopped up to
	// 4x, and what lies under it passes (its flat band reaches about 0.3 / step)
	for (double step : {2.5, 3.0, 4.0}) {
		const double pass = readRms(0.15 / step, step), fold = readRms(0.6 / step, step), top = readRms(0.45, step);
		CHECK(std::fabs(pass - M_SQRT1_2) < 0.02, "passband at %.1fx: rms %.3f", step, pass);
		CHECK(fold < 0.01 && top < 0.01, "a tone above Nyquist folds back at %.1fx: rms %.4f (0.6 / step), %.4f (0.45)", step, fold, top);
		std::printf("read %.1fx: passband %.3f, folded %.1f dB (0.6 / step), %.1f dB (0.45)\n", step, pass,
		            20.0 * std::log10(fold / M_SQRT1_2 + 1e-12), 20.0 * std::log10(top / M_SQRT1_2 + 1e-12));
	}
}

// F-2012: a loop read slower than 0.9x (a tempo below the capture's) is an upsampling read, whose images of the top of
// the loop's band lie just above 0.5 of its rate, at (1 - f) step of the output. The plain Good kernel's transition is
// centred on 0.5 and let them through about 12 dB down (a 22 kHz partial at 0.5x left an image at 12.5 kHz); the
// read takes StepKernels' pitchDown(), whose stop band starts at 0.5, as HistoryTap's slow heads do (F-1978).
static double slowImageDb(double f, double step) {
	static Loop lp;
	const int64_t n = 1 << 16;
	lp.allocate(n);
	lp.pre = 0;
	lp.frames = n;
	for (int64_t i = 0; i < n; i++)
		lp.l[(size_t)i] = lp.r[(size_t)i] = (float)std::sin(2.0 * M_PI * f * (double)i);
	constexpr int m = 16384;
	const double g = (1.0 - f) * step;
	double a = 0.0, b = 0.0;
	for (int i = 0; i < m; i++) {
		float l, r;
		Engine::readLoop(lp, 1000.25 + (double)i * step, step, l, r);
		const double w = 0.5 - 0.5 * std::cos(2.0 * M_PI * (double)i / (double)m);   // Hann: the tone itself leaks nothing
		a += w * l * std::sin(2.0 * M_PI * g * i);
		b += w * l * std::cos(2.0 * M_PI * g * i);
	}
	return 20.0 * std::log10(4.0 * std::sqrt(a * a + b * b) / (double)m + 1e-30);
}
static void slowRead() {
	bidoo::dsp::StepKernels::shared();
	double worst = -300.0;
	for (double step : {0.5, 0.75}) {
		for (double f : {0.46, 0.48}) {
			const double img = slowImageDb(f, step);
			std::printf("read %.2fx: a tone at %.2f of the loop's rate, image at %.3f of the output %.1f dB\n", step, f,
			            (1.0 - f) * step, img);
			worst = std::max(worst, img);
		}
		const double pass = readRms(0.2, step);
		CHECK(std::fabs(pass - M_SQRT1_2) < 0.01, "passband at %.2fx: rms %.3f", step, pass);
	}
	CHECK(worst < -80.0, "a slow read lets an image of the top of the band through at %.1f dB", worst);
}

// F-2012: the step that chooses the loop's kernel. The read itself: from 0.88 to 0.9x the kernel blends from
// pitchDown into the Good kernel, so a step a few in 10^4 off (a pulse clock's tempo moves by that much from one pulse
// to the next; COPIA.cpp's free clock rounds by far less, but always to the same side) moves the read by a few
// hundredths of the switch it made there; at 1x the Good kernel holds up to 1.001x, so a clock that lands either side
// of 1 changes nothing. A white-noise loop shows any change: above 0.4 of its rate the kernels differ by several dB.
// Then the engine: it chooses the kernel for the clock's tempo, not for the step of each sample, where a pulse
// clock's position holds half a sample below the next pulse and one or two samples a pulse move half as far.
static void steadyKernel() {
	bidoo::dsp::StepKernels::shared();
	static Loop lp;
	const int64_t n = 1 << 16;
	lp.allocate(n);
	lp.pre = 0;
	lp.frames = n;
	uint32_t seed = 12345u;
	for (int64_t i = 0; i < n; i++) {
		seed = seed * 1664525u + 1013904223u;
		lp.l[(size_t)i] = (float)((double)(seed >> 8) / 8388608.0 - 1.0);
		seed = seed * 1664525u + 1013904223u;
		lp.r[(size_t)i] = (float)((double)(seed >> 8) / 8388608.0 - 1.0);
	}
	// the largest change, against the read at exactly `ratio`, of the read at the steps stepAt(i) gives
	auto change = [&](double ratio, auto &&stepAt) {
		double worst = 0.0;
		for (int i = 0; i < 16384; i++) {
			const double at = 1000.25 + (double)i * ratio;
			float l, r, el, er;
			Engine::readLoop(lp, at, stepAt(i), l, r);
			Engine::readLoop(lp, at, ratio, el, er);
			worst = std::max(worst, (double)std::max(std::fabs(l - el), std::fabs(r - er)));
		}
		return worst;
	};
	const double framesPerBeat = 96000.0 / 4.0;   // 4 beats captured at 120 BPM at 48 kHz, as source() divides
	const double kernels = change(0.9, [](int) { return 0.85; });   // pitchDown against the Good kernel
	for (double ratio : {0.9, 1.0}) {
		double ppq = 0.0;
		const double inc = 120.0 * ratio / 60.0 / 48000.0;
		for (int k = 0; k < 48000 * 20; k++)   // 20 s in: the position's rounding grows with it
			ppq += inc;
		int below = 0, above = 0;
		const double rounded = change(ratio, [&](int) {
			const double prev = ppq;
			ppq += inc;
			const double step = framesPerBeat * (ppq - prev);
			below += step < ratio;
			above += step > ratio;
			return step;
		});
		// a pulse clock's tempo, 5 in 10^4 either side from one pulse (1111 samples at 108 BPM, 24 PPQN) to the next
		const double wobble = change(ratio, [&](int i) { return ratio * ((i / 1111) % 2 ? 1.0005 : 0.9995); });
		std::printf("read at a clock's %.1fx: rounded under %d times, over %d, change %.2g; tempo +-5e-4, change %.2g "
		            "(pitchDown against Good: %.2f)\n", ratio, below, above, rounded, wobble, kernels);
		const double most = ratio < 1.0 ? 0.05 * kernels : 1e-6;
		CHECK(rounded < most && wobble < most, "a clock's step switches the kernel at %.1fx: %.2g, %.2g off the exact step",
		      ratio, rounded, wobble);
	}

	auto e = std::make_unique<Engine>();
	e->prepare(48000.0);
	bidoo::dsp::PulseClock clock;
	clock.setPpqn(24);
	const double period = 48000.0 * 60.0 / (108.0 * 24.0);   // 1111.1 samples: pulses 1111 or 1112 apart
	Controls ctl;
	float in[kBlock] = {}, oL[kBlock], oR[kBlock], wL[kBlock], wR[kBlock];
	double ppq[kBlock];
	double nextPulse = 0.0, prev = 0.0, lo = 1e9, hi = 0.0, rawLo = 1e9, rawHi = 0.0;
	int64_t t = 0;
	for (int b = 0; b < 48000 * 3 / kBlock; b++) {
		for (int i = 0; i < kBlock; i++, t++) {
			const bool pulse = (double)t >= nextPulse;
			if (pulse)
				nextPulse += period;
			clock.tick(pulse, 48000.0);
			ppq[i] = clock.position();
			if (t > 48000) {
				rawLo = std::min(rawLo, ppq[i] - prev);
				rawHi = std::max(rawHi, ppq[i] - prev);
			}
			prev = ppq[i];
		}
		e->process(in, in, ppq, clock.running(), clock.bpm(), false, ctl, oL, oR, wL, wR);
		if (t > 48000) {
			lo = std::min(lo, e->readStep);
			hi = std::max(hi, e->readStep);
		}
	}
	const double nominal = 108.0 / 60.0 / 48000.0;
	std::printf("pulse clock at 108 BPM: the clock moves %.3f to %.3f of its speed a sample, the kernel's step %.5f to "
	            "%.5f\n", rawLo / nominal, rawHi / nominal, lo / nominal, hi / nominal);
	CHECK(lo / nominal > 0.999 && hi / nominal < 1.001, "the kernel's step follows a pulse clock's pulses: %.5f to %.5f",
	      lo / nominal, hi / nominal);
}

// a loop of whole sine cycles read across its end: the wrap reads the start again, no jump
static void wrapRead() {
	static Loop lp;
	const int64_t n = 1 << 12;
	lp.allocate(n);
	lp.pre = 0;
	lp.frames = n;
	const double f = 37.0 / (double)n;
	for (int64_t i = 0; i < n; i++)
		lp.l[(size_t)i] = lp.r[(size_t)i] = (float)std::sin(2.0 * M_PI * f * (double)i);
	double worst = 0.0;
	for (double step : {0.5, 0.89, 1.0, 1.5, 3.0}) {
		for (double at = (double)n - 80.0; at < (double)n + 80.0; at += step) {
			float l, r;
			Engine::readLoop(lp, std::fmod(at, (double)n), step, l, r);
			worst = std::max(worst, std::fabs((double)l - std::sin(2.0 * M_PI * f * at)));
		}
	}
	CHECK(worst < 0.01, "across the loop's end: error %.4f", worst);
	std::printf("wrap: worst error %.5f\n", worst);
}

// a slot's effect knob is saved as its place in kEffects: the places a saved patch used stay where they were, and the
// Vocoder (F-1946) comes after them
static void effectPlaces() {
	using F = g::Fx;
	const F saved[] = {F::Off, F::Repeat, F::Reverser, F::Slicer, F::Gate, F::Tape, F::Grain, F::Crush, F::Drive,
	                   F::Filter, F::Delay, F::Ring, F::Flanger, F::Phaser, F::FilterPattern, F::Reactor, F::Stretch,
	                   F::Varispeed, F::Pitch, F::Freeze, F::Smear, F::Scatter, F::Spread, F::Twist, F::Cascade,
	                   F::Corrupt};
	const int n = (int)(sizeof(saved) / sizeof(saved[0]));
	CHECK(kNumEffects == n + 1, "%d effects, %d wanted", kNumEffects, n + 1);
	for (int i = 0; i < n && i < kNumEffects; i++)
		CHECK(kEffects[i].fx == saved[i], "place %d holds %s, a saved patch's %s", i, g::kEffectNames[(int)kEffects[i].fx],
		      g::kEffectNames[(int)saved[i]]);
	CHECK(n < kNumEffects && kEffects[n].fx == F::Vocoder && effectIndex(F::Vocoder) == n, "no Vocoder after the saved places");
	for (int i = 0; i < kNumEffects; i++)
		CHECK(std::string(kEffects[i].shortName).size() <= 6, "%s: short name longer than 6", kEffects[i].shortName);
}

// F-1946: a slot that plays the Vocoder runs bidoo-dsp's VocoderBank, which cOPIA's prepare makes (a bank never
// made plays silence): a buzz at the input sounds through the chord, and the bank comes to rest once every band
// has fallen 140 dB (3 s after the buzz stops at the default Release, 60 ms): from 4 s on the slot plays exact 0
static void vocoderSlot() {
	const double sr = 48000.0, bpm = 120.0;
	auto e = std::make_unique<Engine>();
	e->prepare(sr);
	Scene &sc = e->scenes[0];
	sc.pattern.clear();
	for (int s = 0; s < kSlots; s++)
		sc.slot[s].reset(g::Fx::Off);
	sc.slot[0].reset(g::Fx::Vocoder);
	sc.slot[0].live.store(true);
	sc.pattern.setBlock(0, 0, sc.steps(4) - 1);
	Controls ctl;
	ctl.inQuant = 0;
	ctl.wantIn = true;
	float inL[kBlock], inR[kBlock], outL[kBlock], outR[kBlock], wetL[kBlock], wetR[kBlock];
	double ppq[kBlock];
	double pos = 0.0, ph = 0.0, sound = 0.0;
	int64_t soundN = 0, awake = 0;
	const int blocks = (int)(7.0 * sr) / kBlock; // 2 s of a 150 Hz saw at -6 dBFS, then 5 s of silence
	for (int b = 0; b < blocks; b++) {
		const bool buzz = b < (int)(2.0 * sr) / kBlock;
		for (int i = 0; i < kBlock; i++) {
			ppq[i] = pos;
			pos += bpm / 60.0 / sr;
			ph += 150.0 / sr;
			ph -= std::floor(ph);
			inL[i] = inR[i] = buzz ? (float)(0.5 * (2.0 * ph - 1.0)) : 0.f;
		}
		e->process(inL, inR, ppq, true, bpm, false, ctl, outL, outR, wetL, wetR);
		const int64_t at = (int64_t)b * kBlock;
		for (int i = 0; i < kBlock; i++) {
			if (buzz && at + i >= (int64_t)sr) {
				sound += (double)wetL[i] * wetL[i] + (double)wetR[i] * wetR[i];
				soundN += 2;
			}
			if (!buzz && at + i >= (int64_t)(6.0 * sr) && (wetL[i] != 0.f || wetR[i] != 0.f))
				awake++;
		}
	}
	const double db = 10.0 * std::log10(sound / (double)std::max<int64_t>(1, soundN) + 1e-30);
	CHECK(db > -40.0, "the Vocoder slot plays %.1f dB RMS under the buzz", db);
	CHECK(awake == 0, "%lld samples off 0 from 4 s after the input stopped", (long long)awake);
	std::printf("vocoder slot: %.1f dB RMS under the buzz, %lld samples off 0 at rest\n", db, (long long)awake);
}

int main() {
	effectPlaces();
	memory();
	wrapRead();
	installWait();
	bandLimitedRead();
	slowRead();
	steadyKernel();
	vocoderSlot();
	std::printf(failures ? "%d FAILED\n" : "all passed\n", failures);
	return failures ? 1 : 0;
}
