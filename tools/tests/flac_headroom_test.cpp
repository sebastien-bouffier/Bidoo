// sOUNAiRe's FLAC writer (also cOPIA's and pARtiCuLeS's patch storage) without Rack: a recording louder than full
// scale (5 V) comes back whole, read as the modules read it (dr_flac, times flacStoredGain); before F-1061 it was
// clipped at 5 V. A file within full scale has no gain block and reads as before (gain 1).
//   g++ -std=c++17 -O2 -I src -I src/dep/dr_flac tools/tests/flac_headroom_test.cpp -o flac_headroom_test && ./flac_headroom_test
#define DR_FLAC_IMPLEMENTATION
#include "dr_flac.h"
#include "SounaireFlac.hpp"
#include <cmath>
#include <cstdio>
#include <vector>

static int failures = 0;
#define CHECK(c, ...) do { if (!(c)) { failures++; std::printf("FAIL %s:%d: ", __FILE__, __LINE__); std::printf(__VA_ARGS__); std::printf("\n"); } } while (0)

// writes a stereo sine of `peak` (1 = full scale), reads it back; the worst error re the peak
static double roundTrip(float peak, int bps, float &gainOut) {
	const int n = 20000;
	std::vector<float> ch[2];
	for (int c = 0; c < 2; c++) {
		ch[c].resize(n);
		for (int i = 0; i < n; i++)
			ch[c][i] = peak * (float)std::sin(0.01 * i * (c + 1));
	}
	ch[0][123] = NAN;   // a non-finite sample is written as 0, it does not break the file
	const char *path = "flac_headroom_test.flac";
	if (!sounaire::flacWriteFile(path, ch, 2, n, 48000, bps))
		return 1e9;
	unsigned int channels = 0, rate = 0;
	drflac_uint64 frames = 0;
	float *d = drflac_open_file_and_read_pcm_frames_f32(path, &channels, &rate, &frames, nullptr);
	gainOut = sounaire::flacStoredGain(path);
	std::remove(path);
	if (!d || channels != 2 || frames != (drflac_uint64)n)
		return 1e9;
	double worst = 0.0;
	for (int i = 0; i < n; i++)
		for (int c = 0; c < 2; c++)
			if (!(c == 0 && i == 123))
				worst = std::max(worst, std::fabs((double)d[i * 2 + c] * gainOut - ch[c][i]) / peak);
	CHECK(d[123 * 2] == 0.f, "the NaN sample should read 0");
	drflac_free(d, nullptr);
	return worst;
}

int main() {
	float g = 0.f;
	double e = roundTrip(0.9f, 24, g);
	std::printf("0.9 full scale, 24 bit: gain %g, error %.2e\n", g, e);
	CHECK(g == 1.f && e < 1e-6, "within full scale: no gain, exact");
	e = roundTrip(3.f, 24, g);   // 15 V in sOUNAiRe or cOPIA
	std::printf("3x full scale, 24 bit: gain %g, error %.2e\n", g, e);
	CHECK(g == 4.f && e < 1e-5, "3x full scale should come back whole (gain 4)");
	e = roundTrip(40.f, 16, g);
	std::printf("40x full scale, 16 bit: gain %g, error %.2e\n", g, e);
	CHECK(g == 64.f && e < 1e-3, "40x full scale should come back whole (gain 64)");
	std::printf(failures ? "%d failures\n" : "all passed\n", failures);
	return failures ? 1 : 0;
}
