// TiARE's oscillator without Rack, at the module's defaults (analog, DIST X = Y = 0.5, hard sync), one voice per key
// from C2 to C8 held 2 s, measured as bidoo-doctor does: DC, and the energy away from the harmonics (Blackman-Harris,
// +-max (8 bins, 0.6 %) around each n f0) re the harmonics. Also with phase distortion, with hard and soft sync, and
// the CPU of four voices. Before 2026-11-29: the saw's DC -14 dBFS, the fold-back -38 / -32 dB at C5 / C6.
//   g++ -std=c++17 -O3 -march=nehalem -funsafe-math-optimizations -D_USE_MATH_DEFINES -I src -I G:/Rack-SDK/include
//       -I G:/Rack-SDK/dep/include tools/tests/tiare_osc_test.cpp -o tiare_osc_test && ./tiare_osc_test
#include "TiareOscillator.hpp"
#include <algorithm>
#include <chrono>
#include <complex>
#include <cstdio>
#include <cstdlib>
#include <vector>

using namespace tiare;

static int failures = 0;
#define CHECK(c, ...) do { if (!(c)) { failures++; std::printf("FAIL %s:%d: ", __FILE__, __LINE__); std::printf(__VA_ARGS__); std::printf("\n"); } } while (0)

static void fft(std::vector<std::complex<double>> &a) {
	const size_t n = a.size();
	for (size_t i = 1, j = 0; i < n; i++) {
		size_t b = n >> 1;
		for (; j & b; b >>= 1)
			j ^= b;
		j ^= b;
		if (i < j)
			std::swap(a[i], a[j]);
	}
	for (size_t len = 2; len <= n; len <<= 1) {
		const std::complex<double> wl = std::polar(1.0, -2.0 * M_PI / (double)len);
		for (size_t i = 0; i < n; i += len) {
			std::complex<double> w(1.0, 0.0);
			for (size_t j = 0; j < len / 2; j++, w *= wl) {
				const auto u = a[i + j], t = a[i + j + len / 2] * w;
				a[i + j] = u + t;
				a[i + j + len / 2] = u - t;
			}
		}
	}
}

// energy away from the harmonics of f0 re the harmonics', the last 1.37 s of x
static double inharmonicDb(const std::vector<float> &x, double sr, double f0) {
	const size_t n = sr > 50000.0 ? 131072 : 65536;
	std::vector<std::complex<double>> a(n);
	for (size_t i = 0; i < n; i++) {
		const double t = 2.0 * M_PI * (double)i / (double)(n - 1);
		a[i] = x[x.size() - n + i] * (0.35875 - 0.48829 * std::cos(t) + 0.14128 * std::cos(2.0 * t) - 0.01168 * std::cos(3.0 * t));
	}
	fft(a);
	const long half = (long)n / 2;
	const double bin = sr / (double)n;
	std::vector<char> harm((size_t)half + 1, 0);
	for (int k = 1; k * f0 < 0.5 * sr; k++) {
		const double c = k * f0, w = std::max(8.0 * bin, 0.006 * c);
		for (long b = std::max(0L, (long)std::floor((c - w) / bin)); b <= std::min(half, (long)std::ceil((c + w) / bin)); b++)
			harm[(size_t)b] = 1;
	}
	double he = 0.0, oe = 0.0;
	for (long b = (long)std::ceil(20.0 / bin); b < half; b++)
		(harm[(size_t)b] ? he : oe) += std::norm(a[(size_t)b]);
	return 10.0 * std::log10(std::max(oe, 1e-300) / std::max(he, 1e-300));
}

struct Setup {
	int wave = TIARE_SAW;
	bool analog = true, soft = false;
	float x = 0.5f, y = 0.5f;
	double syncHz = 0.0;   // a sine on SYNC
	int voices = 1;
};

// one held note of `seconds` on every voice; returns voice 0's output in volts and the time spent
static std::vector<float> play(const Setup &s, double sr, float volts, double seconds, double *ns = nullptr) {
	TiareOscillator<float_4> o;
	o.channels = s.voices;
	o.analog = s.analog;
	o.soft = s.soft;
	o.syncEnabled = s.syncHz > 0.0;
	o.distX = s.x;
	o.distY = s.y;
	o.setPulseWidth(0.5f);
	const int n = (int)(seconds * sr);
	std::vector<float> out((size_t)n);
	double sph = 0.0;
	const auto t0 = std::chrono::steady_clock::now();
	for (int i = 0; i < n; i++) {
		o.setPitch(float_4(volts), 1);
		float sync = 0.f;
		if (s.syncHz > 0.0) {
			sph += s.syncHz / sr;
			sph -= std::floor(sph);
			sync = (float)std::sin(2.0 * M_PI * sph);
		}
		o.process(1.f / (float)sr, float_4(sync), 1 << s.wave);
		out[(size_t)i] = 5.f * o.out[s.wave][0];
	}
	if (ns)
		*ns = 1e9 * std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count() / n;
	return out;
}

// DC of the last second, Blackman-Harris weighted (a plain mean over a part of a cycle is not the DC)
static double dcOf(const std::vector<float> &x, double sr) {
	const size_t n = (size_t)sr;
	double m = 0.0, wsum = 0.0;
	for (size_t i = 0; i < n; i++) {
		const double t = 2.0 * M_PI * (double)i / (double)(n - 1);
		const double w = 0.35875 - 0.48829 * std::cos(t) + 0.14128 * std::cos(2.0 * t) - 0.01168 * std::cos(3.0 * t);
		m += w * x[x.size() - n + i];
		wsum += w;
	}
	return m / wsum;
}

int main() {
	const char *names[TIARE_WAVES] = {"sin", "tri", "saw", "sqr"};
	for (double sr : {48000.0, 96000.0}) {
		for (int wave : {TIARE_SAW, TIARE_SQR}) {
			std::printf("%s at %.0f Hz (defaults), C2..C8: fold-back dB re harmonics / DC volts\n ", names[wave], sr);
			for (int key = 36; key <= 108; key += 12) {
				Setup s;
				s.wave = wave;
				const float volts = (key - 60) / 12.f;
				const auto y = play(s, sr, volts, 2.0);
				const double f0 = 261.6255653 * std::pow(2.0, volts);
				const double ih = inharmonicDb(y, sr, f0), dc = dcOf(y, sr);
				std::printf(" %d: %.1f / %.4f", key, ih, dc);
				CHECK(ih < (key <= 60 ? -90.0 : -60.0), "%s key %d at %.0f Hz: fold-back %.1f dB", names[wave], key, sr, ih);
				CHECK(std::fabs(dc) < 0.002, "%s key %d at %.0f Hz: DC %.4f V", names[wave], key, sr, dc);
			}
			std::printf("\n");
		}
	}
	// phase distortion (X 0.3, Y 0.7: knees in every wave), every wave, digital and analog, at 48 kHz
	for (bool analog : {false, true})
		for (int wave = 0; wave < TIARE_WAVES; wave++) {
			std::printf("%s %s, X 0.3 Y 0.7:", names[wave], analog ? "analog" : "digital");
			for (int key = 36; key <= 108; key += 24) {
				Setup s;
				s.wave = wave;
				s.analog = analog;
				s.x = 0.3f;
				s.y = 0.7f;
				const float volts = (key - 60) / 12.f;
				const double ih = inharmonicDb(play(s, 48000.0, volts, 2.0), 48000.0, 261.6255653 * std::pow(2.0, volts));
				std::printf(" %d: %.1f", key, ih);
				CHECK(ih < (key <= 84 ? -70.0 : -55.0), "%s X 0.3 Y 0.7 key %d: fold-back %.1f dB", names[wave], key, ih);
			}
			std::printf("\n");
		}
	// sync on a 440 Hz sine: hard (period 1 / 440) and soft (it turns back: period 2 / 440)
	for (bool soft : {false, true})
		for (int wave : {TIARE_SIN, TIARE_SAW}) {
			std::printf("%s, %s sync at 440 Hz:", names[wave], soft ? "soft" : "hard");
			for (int key = 60; key <= 108; key += 24) {
				Setup s;
				s.wave = wave;
				s.soft = soft;
				s.syncHz = 440.0;
				const double ih = inharmonicDb(play(s, 48000.0, (key - 60) / 12.f, 2.0), 48000.0, soft ? 220.0 : 440.0);
				std::printf(" %d: %.1f", key, ih);
				CHECK(ih < -70.0, "%s %s sync key %d: fold-back %.1f dB", names[wave], soft ? "soft" : "hard", key, ih);
			}
			std::printf("\n");
		}
	// CPU: four voices, the saw out, C4
	{
		Setup s;
		s.voices = 4;
		double best = 1e9;
		for (int r = 0; r < 5; r++) {
			double ns = 0.0;
			play(s, 48000.0, 0.f, 1.0, &ns);
			best = std::min(best, ns);
		}
		std::printf("four voices, saw out, 48 kHz: %.1f ns a sample\n", best);
	}
	std::printf(failures ? "%d FAILED\n" : "all passed\n", failures);
	return failures ? 1 : 0;
}
