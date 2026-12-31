// cOPIA's engine without Rack: the loops' memory made for the rate (F-1069), a loop read back from the patch
// waiting for the audio to leave the loop it writes into (F-1067), the band-limited loop read above 1x (F-1068), and
// the effect knob's saved places (F-1946).
//   g++ -std=c++20 -O2 -D_USE_MATH_DEFINES -DPFFFT_STATIC_DEFINE -I src/dep/bidoo-dsp -I src/dep/bidoo-dsp/third_party/pffft
//       -c src/dep/bidoo-dsp/src/Fft.cpp -o Fft.o
//   gcc -O2 -DPFFFT_STATIC_DEFINE -c src/dep/bidoo-dsp/third_party/pffft/pffft*.c
//   g++ -std=c++17 -O2 -D_USE_MATH_DEFINES -DPFFFT_STATIC_DEFINE -I src -I src/dep -I src/dep/bidoo-dsp -I src/dep/bidoo-dsp/third_party/pffft
//       tools/tests/copia_engine_test.cpp Fft.o pffft*.o -o copia_test && ./copia_test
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
	for (double step : {1.0, 1.5, 3.0}) {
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

int main() {
	effectPlaces();
	memory();
	wrapRead();
	installWait();
	bandLimitedRead();
	std::printf(failures ? "%d FAILED\n" : "all passed\n", failures);
	return failures ? 1 : 0;
}
