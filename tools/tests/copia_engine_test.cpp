// cOPIA's engine without Rack: the loops' memory made for the rate (F-1069), a loop read back from the patch
// waiting for the audio to leave the loop it writes into (F-1067), and the band-limited loop read above 1x (F-1068).
//   g++ -std=c++17 -O2 -D_USE_MATH_DEFINES -DPFFFT_STATIC_DEFINE -I src -I src/dep -I src/dep/bidoo-dsp/third_party/pffft tools/tests/copia_engine_test.cpp
//       src/dep/bidoo-dsp/src/Fft.cpp (with -std=c++20) src/dep/bidoo-dsp/third_party/pffft/pffft*.c -o copia_test && ./copia_test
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

// installLoop waits while the audio reads the loop it would write, gives up after 50 ms, installs once it is free
static void installWait() {
	auto e = std::make_unique<Engine>();
	e->prepare(48000.0);
	std::vector<float> l(48000, 0.25f), r(48000, -0.25f);
	e->reading.store(1);   // no loop plays yet (front -1): loop 0 is the one written, and the audio still reads it
	auto t0 = std::chrono::steady_clock::now();
	e->installLoop(l.data(), r.data(), 48000, 0, 4.0, 0.0, 120.f, 48000.f);
	const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
	CHECK(ms >= 45.0 && ms < 100.0, "a loop still read: waited %.1f ms (about 50 wanted)", ms);
	CHECK(e->front.load() == -1 && !e->loops[0].valid.load(), "a loop still read was written into");
	CHECK(e->loops[0].l[100] == 0.f, "a loop still read was changed");
	e->reading.store(0);
	t0 = std::chrono::steady_clock::now();
	e->installLoop(l.data(), r.data(), 48000, 0, 4.0, 0.0, 120.f, 48000.f);
	const double ms2 = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
	CHECK(e->front.load() == 0 && e->loops[0].valid.load() && e->loops[0].l[100] == 0.25f, "a free loop was not installed");
	CHECK(ms2 < 40.0, "a free loop: waited %.1f ms", ms2);
	std::printf("install: %.1f ms while read (gave up), %.1f ms free\n", ms, ms2);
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
	for (double step : {1.0, 1.5}) {
		for (double at = (double)n - 80.0; at < (double)n + 80.0; at += step) {
			float l, r;
			Engine::readLoop(lp, std::fmod(at, (double)n), step, l, r);
			worst = std::max(worst, std::fabs((double)l - std::sin(2.0 * M_PI * f * at)));
		}
	}
	CHECK(worst < 0.01, "across the loop's end: error %.4f", worst);
	std::printf("wrap: worst error %.5f\n", worst);
}

int main() {
	memory();
	wrapRead();
	installWait();
	bandLimitedRead();
	std::printf(failures ? "%d FAILED\n" : "all passed\n", failures);
	return failures ? 1 : 0;
}
