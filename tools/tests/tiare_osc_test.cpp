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
	float pw = 0.5f;
	double syncHz = 0.0;   // a sine on SYNC
	double syncToHz = 0.0; // if set, the sine sweeps (exponentially) from syncHz to it: an unlocked master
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
	o.setPulseWidth(s.pw);
	const int n = (int)(seconds * sr);
	std::vector<float> out((size_t)n);
	double sph = 0.0;
	const auto t0 = std::chrono::steady_clock::now();
	for (int i = 0; i < n; i++) {
		o.setPitch(float_4(volts), 1);
		float sync = 0.f;
		if (s.syncHz > 0.0) {
			const double hz = s.syncToHz > 0.0 ? s.syncHz * std::pow(s.syncToHz / s.syncHz, (double)i / n) : s.syncHz;
			sph += hz / sr;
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
	// pulse widths at their ends with X and Y at theirs: an edge 1e-4 of a cycle from the next one
	for (bool analog : {false, true})
		for (float pw : {0.01f, 0.99f}) {
			std::printf("sqr %s, PW %.2f, X %.2f Y %.2f:", analog ? "analog" : "digital", pw, pw, 1.f - pw);
			for (int key = 36; key <= 84; key += 24) {
				Setup s;
				s.wave = TIARE_SQR;
				s.analog = analog;
				s.pw = pw;
				s.x = pw;
				s.y = 1.f - pw;
				const float volts = (key - 60) / 12.f;
				const auto y = play(s, 48000.0, volts, 2.0);
				float peak = 0.f;
				for (float v : y)
					peak = std::max(peak, std::fabs(v));
				const double ih = inharmonicDb(y, 48000.0, 261.6255653 * std::pow(2.0, volts));
				std::printf(" %d: %.1f dB, peak %.2f V", key, ih, peak);
				// a 1 % pulse is nearly flat in harmonics: what folds back at C6 is the decimator's, not a burst
				CHECK(ih < (key <= 60 ? -75.0 : -50.0) && peak < 6.5f, "sqr PW %.2f key %d: fold-back %.1f dB, peak %.2f V", pw, key, ih, peak);
			}
			std::printf("\n");
		}
	// a wave's value and slope just beside a phase are read from points that never reach past the next event, so a
	// sync point (or an event) close to another one gets the right step and ramp: points 1e-4 to 1.5e-3 of a cycle
	// from every event, both sides, against a one-sided difference over 1e-5
	for (bool analog : {false, true})
		for (int wave : {TIARE_SIN, TIARE_TRI, TIARE_SAW})
			for (const auto &xy : {std::pair<float, float>(0.5f, 0.5f), std::pair<float, float>(0.3f, 0.7f)}) {
				TiareOscillator<float_4> o;
				o.channels = 1;
				o.analog = analog;
				o.distX = xy.first;
				o.distY = xy.second;
				double ev[4];
				const int n = o.eventPhases(wave, 0, ev);
				double worst = 0.0;
				for (int k = 0; k < n; k++)
					for (float off : {1e-4f, 5e-4f, 1.5e-3f})
						for (float at : {(float)ev[k] + off, (float)ev[k] - off})
							for (float side : {-1.f, 1.f}) {
								float v, sl;
								o.sideOf(wave, 0, at, side, v, sl);
								const float e = 1e-5f;
								const float a = o.laneWave(wave, 0, at + side * e), b = o.laneWave(wave, 0, at + side * 2.f * e);
								const double ref = side * (b - a) / e;
								worst = std::max(worst, std::fabs(sl - ref) / (std::fabs(ref) + 1.0));
								worst = std::max(worst, (double)std::fabs(v - o.laneWave(wave, 0, at + side * 1e-6f)));
							}
				CHECK(worst < 0.05, "%s %s X %.1f Y %.1f: value or slope beside an event off by %.3f", names[wave], analog ? "analog" : "digital", xy.first, xy.second, worst);
			}
	// sync from an unlocked master sweeping 100 Hz to 3 kHz: the sync points fall anywhere, right beside events too
	// (printed: the third difference's crest; with every step and ramp right it stays near the steady saw's)
	for (bool soft : {false, true})
		for (int wave : {TIARE_SIN, TIARE_TRI, TIARE_SAW, TIARE_SQR}) {
			Setup s;
			s.wave = wave;
			s.analog = false;
			s.soft = soft;
			s.syncHz = 100.0;
			s.syncToHz = 3000.0;
			s.x = 0.3f;
			s.y = 0.7f;
			s.pw = 0.3f;
			const auto y = play(s, 48000.0, 1.f, 4.0);
			// clicks: the third difference's largest value against its RMS
			double ms = 0.0, worst = 0.0;
			for (size_t i = 3; i < y.size(); i++) {
				const double d3 = (double)y[i] - 3.0 * y[i - 1] + 3.0 * y[i - 2] - y[i - 3];
				ms += d3 * d3;
				worst = std::max(worst, std::fabs(d3));
			}
			const double crest = 20.0 * std::log10(worst / std::sqrt(ms / (double)(y.size() - 3)));
			std::printf("%s, %s sync from a sweeping master: third difference's crest %.1f dB\n", names[wave], soft ? "soft" : "hard", crest);
			CHECK(std::isfinite(crest) && crest < 30.0, "%s %s sweeping sync: third difference's crest %.1f dB", names[wave], soft ? "soft" : "hard", crest);
		}
	// DC with phase distortion: every wave but the square (a pulse's DC is its width) centred at any X / Y
	for (bool analog : {false, true})
		for (int wave : {TIARE_SIN, TIARE_TRI, TIARE_SAW})
			for (const auto &xy : {std::pair<float, float>(0.3f, 0.7f), std::pair<float, float>(0.8f, 0.2f), std::pair<float, float>(0.1f, 0.5f)}) {
				Setup s;
				s.wave = wave;
				s.analog = analog;
				s.x = xy.first;
				s.y = xy.second;
				const double dc = dcOf(play(s, 48000.0, 0.f, 1.5), 48000.0);
				CHECK(std::fabs(dc) < 0.005, "%s %s X %.1f Y %.1f: DC %.4f V", names[wave], analog ? "analog" : "digital", xy.first, xy.second, dc);
			}
	// LFO mode keeps the waves as they always were (modulation): the analog saw spans -5 to +5 V
	{
		TiareOscillator<float_4> o;
		o.channels = 1;
		o.analog = true;
		float lo = 0.f, hi = 0.f;
		for (int i = 0; i < 48000; i++) {
			o.setPitch(float_4(0.f), 100);   // 2.6 Hz
			o.process(1.f / 48000.f, float_4(0.f), 1 << TIARE_SAW);
			lo = std::min(lo, 5.f * o.out[TIARE_SAW][0]);
			hi = std::max(hi, 5.f * o.out[TIARE_SAW][0]);
		}
		std::printf("LFO analog saw: %.3f to %.3f V\n", lo, hi);
		CHECK(std::fabs(lo + 5.f) < 0.05f && std::fabs(hi - 5.f) < 0.05f, "LFO analog saw spans %.3f to %.3f V", lo, hi);
	}
	// an output plugged in again, or the oscillator back from LFO mode, starts clean: as one whose wave never ran
	for (int from : {0, 1}) {   // 0: the saw unplugged for a while, 1: LFO mode for a while
		TiareOscillator<float_4> a, c;
		for (auto *o : {&a, &c}) {
			o->channels = 1;
			o->analog = true;
		}
		bool same = true;
		const int n = 48000;
		for (int i = 0; i < 3 * n; i++) {
			const bool middle = i >= n && i < 2 * n;
			const int factor = from == 1 && middle ? 100 : 1;
			const int wa = from == 0 && middle ? 0 : 1 << TIARE_SAW;
			const int wc = i < 2 * n ? 0 : 1 << TIARE_SAW;
			// at 2 kHz the saw has jumps pending in its corrector at any moment
			a.setPitch(float_4(3.f), factor);
			c.setPitch(float_4(3.f), factor);
			a.process(1.f / 48000.f, float_4(0.f), wa);
			c.process(1.f / 48000.f, float_4(0.f), wc);
			if (i >= 2 * n)
				same = same && a.out[TIARE_SAW][0] == c.out[TIARE_SAW][0];
		}
		CHECK(same, "%s: the saw plays on stale state", from ? "back from LFO mode" : "plugged in again");
	}
	// F-084: no spike, whatever moves. The saw's reset right beside the knee at X (1.6e-5 of a cycle apart) read its
	// slope across the reset in float (-557174, a ramp of 24054: 180 V out), and short pieces (X or Y near an end at a
	// high note) and sync ramps put out up to 75 V. Here: the reset beside the knee, then 400 trials of four voices
	// with every wave out, both modes, no / hard / soft sync, pitch (up to 9.5 V), X, Y, PW and sync each constant, a
	// slow LFO, an audio-rate sine or noise per sample. 2.7.12 peaked at 31 V on these, now 13 V (the ringing of steps
	// and ramps crowded by noise on sync, PW, X or Y): the bound is 15 V. Elsewhere VCV's +-12 V rails hold.
	{
		TiareOscillator<float_4> o;
		o.channels = 1;
		o.distX = 0.579046309f;
		o.distY = 0.499980778f;
		float peak = 0.f;
		for (int i = 0; i < 48000; i++) {
			o.setPitch(float_4(3.99f), 1);
			o.process(1.f / 48000.f, float_4(0.f), 15);
			for (int w = 0; w < TIARE_WAVES; w++)
				peak = std::max(peak, std::fabs(5.f * o.out[w][0]));
		}
		CHECK(peak < 8.f, "saw reset beside the knee at X: peak %.1f V", peak);
		unsigned seed = 1;
		auto rnd = [&]() { seed = seed * 1664525u + 1013904223u; return (seed >> 8) * (1.f / 16777216.f); };
		auto uni = [&](float a, float b) { return a + (b - a) * rnd(); };
		auto pick = [&](int n) { return std::min(n - 1, (int)(rnd() * n)); };
		float worst = 0.f;
		const float sr = 48000.f;
		for (int trial = 0; trial < 400; trial++) {
			TiareOscillator<float_4> v;
			v.channels = 4;
			v.analog = pick(2);
			v.soft = pick(2);
			v.syncEnabled = pick(3) > 0;
			const int pk = pick(4), xk = pick(4), yk = pick(4), pwk = pick(3), sk = pick(3);
			const float af = uni(100.f, 3000.f), p0 = uni(-4.5f, 4.5f), x0 = uni(0.01f, 0.99f), y0 = uni(0.01f, 0.99f), pw0 = uni(0.01f, 0.99f);
			float tw = 0.f;
			for (int i = 0; i < 12000; i++) {
				float_4 p, x, y, pw, s;
				for (int c = 0; c < 4; c++) {
					const float t = i / sr + 0.1f * c;
					p[c] = p0 + (pk == 1 ? uni(-5.f, 5.f) : pk == 2 ? 5.f * std::sin(2.f * (float)M_PI * 0.7f * t) : pk == 3 ? std::sin(2.f * (float)M_PI * af * t) : 0.f);
					x[c] = xk == 1 ? uni(0.01f, 0.99f) : xk == 2 ? 0.5f + 0.49f * std::sin(2.f * (float)M_PI * 1.3f * t) : xk == 3 ? 0.5f + 0.49f * std::sin(2.f * (float)M_PI * af * t) : x0;
					y[c] = yk == 1 ? uni(0.01f, 0.99f) : yk == 2 ? 0.5f + 0.49f * std::sin(2.f * (float)M_PI * 0.9f * t) : yk == 3 ? 0.5f + 0.49f * std::sin(2.f * (float)M_PI * af * 1.01f * t) : y0;
					pw[c] = pwk == 1 ? uni(0.01f, 0.99f) : pw0;
					s[c] = sk == 1 ? uni(-5.f, 5.f) : sk == 2 ? 5.f * std::sin(2.f * (float)M_PI * 200.f * t) : 0.f;
				}
				v.setPitch(p, 1);
				v.distX = x;
				v.distY = y;
				v.setPulseWidth(pw);
				v.process(1.f / sr, s, 15);
				for (int w = 0; w < TIARE_WAVES; w++)
					for (int c = 0; c < 4; c++) {
						const float a = std::fabs(5.f * v.out[w][c]);
						tw = std::max(tw, std::isfinite(a) ? a : 1e30f);
					}
			}
			worst = std::max(worst, tw);
			CHECK(tw < 15.f, "stress trial %d (analog %d soft %d sync %d, pitch %d X %d Y %d PW %d sync signal %d): peak %.1f V", trial, (int)v.analog, (int)v.soft, (int)v.syncEnabled, pk, xk, yk, pwk, sk, tw);
		}
		std::printf("stress, 400 trials: peak %.1f V\n", worst);
	}
	// VCV's voltage standards: audio +-5 V before band limiting. Played at C2 (65 Hz: the band-limited corners ring
	// only near them) at X, Y and PW across their ranges, both modes, the last 0.5 s of 1.5 s: the sine and triangle
	// (no jump) stay within 5.3 V, the saw and square within their edges' overshoot (the analog square also tilts
	// with its 20 Hz AC coupling at this low note: 8.9 V at PW 0.5, as in 2.7.12), and every wave is centred but the
	// digital square (its DC is its pulse width's). Unscaled, the waves reached 8.3 to 11.5 V on these.
	{
		const float sr = 48000.f;
		const float bound[TIARE_WAVES] = {5.3f, 5.3f, 7.5f, 9.f};
		const char *wn[TIARE_WAVES] = {"sin", "tri", "saw", "sqr"};
		float peakAll[TIARE_WAVES] = {}, meanAll[TIARE_WAVES] = {};
		const float xs[] = {0.05f, 0.3f, 0.5f, 0.7f, 0.95f};
		for (bool analog : {false, true})
			for (float x : xs)
				for (float y : xs)
					for (float pw : {0.1f, 0.5f, 0.9f}) {
						TiareOscillator<float_4> o;
						o.channels = 1;
						o.analog = analog;
						o.distX = x;
						o.distY = y;
						o.setPulseWidth(pw);
						float peak[TIARE_WAVES] = {};
						double sum[TIARE_WAVES] = {};
						const int n = (int)(1.5f * sr), from = (int)sr;
						for (int k = 0; k < n; k++) {
							o.setPitch(float_4(-2.f), 1);
							o.process(1.f / sr, float_4(0.f), 15);
							if (k < from)
								continue;
							for (int w = 0; w < TIARE_WAVES; w++) {
								const float v = 5.f * o.out[w][0];
								peak[w] = std::max(peak[w], std::fabs(v));
								sum[w] += v;
							}
						}
						for (int w = 0; w < TIARE_WAVES; w++) {
							const float mean = (float)std::fabs(sum[w] / (n - from));
							const bool centred = !(w == TIARE_SQR && !analog);
							CHECK(peak[w] <= bound[w], "%s %s X %.2f Y %.2f PW %.1f: peak %.2f V", wn[w], analog ? "analog" : "digital", x, y, pw, peak[w]);
							CHECK(!centred || mean < 0.1f, "%s %s X %.2f Y %.2f PW %.1f: mean %.3f V", wn[w], analog ? "analog" : "digital", x, y, pw, mean);
							peakAll[w] = std::max(peakAll[w], peak[w]);
							if (centred)
								meanAll[w] = std::max(meanAll[w], mean);
						}
					}
		std::printf("levels at C2, X / Y / PW across: peaks sin %.2f tri %.2f saw %.2f sqr %.2f V; |mean| up to %.3f %.3f %.3f %.3f V\n",
		            peakAll[0], peakAll[1], peakAll[2], peakAll[3], meanAll[0], meanAll[1], meanAll[2], meanAll[3]);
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
