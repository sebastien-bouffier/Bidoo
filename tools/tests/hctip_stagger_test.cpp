// HCTIP's 16 pitch shifters without Rack: started together, each cleared with its lane's hop phase as HCTIP does
// (lanePhase: (tick + c * stepSize / 16) % stepSize), at most one of them does its FFT frame on any sample; cleared
// with phase 0 (before F-1063) all 16 frame on the same sample. Also: a shifter's output with a phase is the same
// signal, as late: the peak of a click comes out at the same place (within a few samples); the click sits away from the window edges.
//   gcc -c -O2 -msse2 -DPFFFT_STATIC_DEFINE src/dep/bidoo-dsp/third_party/pffft/pffft.c src/dep/bidoo-dsp/third_party/pffft/pffft_common.c
//   g++ -std=c++17 -O2 -D_USE_MATH_DEFINES -DPFFFT_STATIC_DEFINE -I src/dep/bidoo-dsp/third_party/pffft -I src
//       tools/tests/hctip_stagger_test.cpp pffft.o pffft_common.o -o hctip_stagger_test && ./hctip_stagger_test
#include "dep/filters/pitchshifter.h"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <vector>

static int failures = 0;
#define CHECK(c, ...) do { if (!(c)) { failures++; std::printf("FAIL %s:%d: ", __FILE__, __LINE__); std::printf(__VA_ARGS__); std::printf("\n"); } } while (0)

// the most shifters doing a frame on one sample, over 4096 samples, with each cleared by phase(c) at tick 37
static int mostFramesOnOneSample(bool staggered) {
	std::vector<PitchShifter> s(16);
	const long tick = 37;
	for (int c = 0; c < 16; c++) {
		s[c].init(2048, 8, 48000.f);
		s[c].phaseLock = true;
		const long step = s[c].stepSize;
		s[c].clear(staggered ? (tick + (long)c * step / 16) % step : 0);
	}
	int most = 0;
	for (int n = 0; n < 4096; n++) {
		int frames = 0;
		for (int c = 0; c < 16; c++) {
			const long before = s[c].gRover;
			s[c].step(1.5f, 0.1f * std::sin(0.05f * n));
			frames += s[c].gRover < before;   // the rover went back: a frame was done on this sample
		}
		most = std::max(most, frames);
	}
	return most;
}

static long clickPeak(long phase) {
	PitchShifter s;
	s.init(2048, 8, 48000.f);
	s.clear(phase);
	long at = -1;
	float peak = 0.f;
	for (long n = 0; n < 8192; n++) {
		const float y = std::fabs(s.step(1.0f, n == 600 ? 1.f : 0.f));
		if (y > peak) {
			peak = y;
			at = n;
		}
	}
	return at;   // the click's peak out
}

int main() {
	const int before = mostFramesOnOneSample(false), after = mostFramesOnOneSample(true);
	std::printf("frames on one sample: %d with phase 0, %d staggered\n", before, after);
	CHECK(before == 16, "phase 0 should frame all 16 together (got %d)", before);
	CHECK(after == 1, "staggered: at most one frame a sample (got %d)", after);
	const long l0 = clickPeak(0), l1 = clickPeak(100), l2 = clickPeak(255);
	std::printf("a click's peak out at: %ld (phase 0), %ld (100), %ld (255)\n", l0, l1, l2);
	CHECK(l0 > 0 && std::labs(l1 - l0) <= 4 && std::labs(l2 - l0) <= 4, "the latency moved by more than a hop");
	std::printf(failures ? "%d failures\n" : "all passed\n", failures);
	return failures ? 1 : 0;
}
