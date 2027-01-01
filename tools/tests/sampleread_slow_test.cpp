// SampleRead.hpp's reads slower than 1x (F-2021, F-2151): noise band-limited to 0.45 of the source rate, read at
// 0.5x and 0.8x, has nothing of its own above speed * 0.45 of the output rate; what lies there up to 0.5 is the
// images of the top of its band (Hermite left them 11 to 17 dB under the band). From 0.9x to 1x the read keeps the
// top of the band (flat to 0.41 of the source rate, where its images are 90 dB down; F-2151: Hermite left them 11 to
// 25 dB down): noise band-limited to 0.40, read at 0.92x to 0.99x. Through View<1> (with and without mip copies),
// View<2> and LiveMip's ring read. Then a speed crossing the blends at 0.88x, 0.9x and 1x, a read at 1x on whole
// frames (the frames themselves), a constant read at both ends of a sample, and the cost of a read.
//   g++ -std=c++17 -O2 -D_USE_MATH_DEFINES -I src -I src/dep/bidoo-dsp tools/tests/sampleread_slow_test.cpp -o sampleread_slow_test && ./sampleread_slow_test
#include "SampleRead.hpp"
#include <chrono>
#include <complex>
#include <cstdio>
#include <random>
#include <vector>

static int failures = 0;
#define CHECK(c, ...) do { if (!(c)) { failures++; std::printf("FAIL %s:%d: ", __FILE__, __LINE__); std::printf(__VA_ARGS__); std::printf("\n"); } } while (0)

static const double PI = 3.14159265358979323846;

static void fft(std::vector<std::complex<double>> &a) {
	size_t n = a.size();
	for (size_t i = 1, j = 0; i < n; i++) {
		size_t bit = n >> 1;
		for (; j & bit; bit >>= 1)
			j ^= bit;
		j ^= bit;
		if (i < j)
			std::swap(a[i], a[j]);
	}
	for (size_t len = 2; len <= n; len <<= 1) {
		double ang = -2 * PI / len;
		std::complex<double> wl(std::cos(ang), std::sin(ang));
		for (size_t i = 0; i < n; i += len) {
			std::complex<double> w(1);
			for (size_t j = 0; j < len / 2; j++) {
				auto u = a[i + j], v = a[i + j + len / 2] * w;
				a[i + j] = u + v;
				a[i + j + len / 2] = u - v;
				w *= wl;
			}
		}
	}
}

// Welch PSD: 4-term Blackman-Harris, 4096 points, half overlap
static std::vector<double> psd(const std::vector<float> &x) {
	const int N = 4096;
	std::vector<double> p(N / 2 + 1, 0.0), w(N);
	for (int i = 0; i < N; i++) {
		double t = 2 * PI * i / N;
		w[i] = 0.35875 - 0.48829 * std::cos(t) + 0.14128 * std::cos(2 * t) - 0.01168 * std::cos(3 * t);
	}
	int segs = 0;
	for (size_t s = 0; s + N <= x.size(); s += N / 2, segs++) {
		std::vector<std::complex<double>> a(N);
		for (int i = 0; i < N; i++)
			a[i] = x[s + i] * w[i];
		fft(a);
		for (int k = 0; k <= N / 2; k++)
			p[k] += std::norm(a[k]);
	}
	for (auto &v : p)
		v /= std::max(segs, 1);
	return p;
}

static double bandMean(const std::vector<double> &p, double f0, double f1) {
	int N = (int)(p.size() - 1) * 2;
	int k0 = (int)std::ceil(f0 * N), k1 = (int)std::floor(f1 * N);
	double acc = 0;
	int n = 0;
	for (int k = k0; k <= k1; k++, n++)
		acc += p[k];
	return acc / std::max(n, 1);
}

// White noise through a Kaiser sinc (511 taps, stop band from `band`, about -110 dB)
static std::vector<float> noise(int n, unsigned seed, double band = 0.45) {
	std::mt19937 rng(seed);
	std::normal_distribution<float> g(0.f, 0.3f);
	std::vector<float> x(n);
	for (auto &v : x)
		v = g(rng);
	const int half = 255;
	const double att = 110, beta = 0.1102 * (att - 8.7), trans = (att - 7.95) / (14.36 * (2 * half + 1));
	const double fc = band - 0.5 * trans;
	std::vector<double> h(2 * half + 1);
	double sum = 0;
	for (int k = -half; k <= half; k++) {
		double sinc = k == 0 ? 2 * fc : std::sin(2 * PI * fc * k) / (PI * k);
		double r = (double)k / half;
		h[k + half] = sinc * bidoo::dsp::fir::besselI0(beta * std::sqrt(std::max(0.0, 1 - r * r))) / bidoo::dsp::fir::besselI0(beta);
		sum += h[k + half];
	}
	std::vector<float> y(n, 0.f);
	for (int i = half; i + half < n; i++) {
		double acc = 0;
		for (int k = -half; k <= half; k++)
			acc += h[k + half] * x[i + k];
		y[i] = (float)(acc / sum);
	}
	return y;
}

// The images of a read at `speed` of noise band-limited to `band`, against its band, in dB
static double imagesDb(const std::vector<float> &out, double speed, double band) {
	auto p = psd(out);
	return 10 * std::log10(bandMean(p, speed * band + 0.01, 0.495) / bandMean(p, 0.02, speed * (band - 0.05)));
}

int main() {
	sampleread::prepareSlowReads();
	const int N = 1 << 16;
	const std::vector<float> a = noise(N, 1), b = noise(N, 2), a40 = noise(N, 1, 0.40), b40 = noise(N, 2, 0.40);
	std::vector<float> st(2 * (size_t)N), st40(2 * (size_t)N);
	for (int i = 0; i < N; i++) {
		st[2 * (size_t)i] = a[i];
		st[2 * (size_t)i + 1] = b[i];
		st40[2 * (size_t)i] = a40[i];
		st40[2 * (size_t)i + 1] = b40[i];
	}
	sampleread::Mip<1> mip1, mip1b;
	mip1.build(a.data(), N);
	mip1b.build(a40.data(), N);
	sampleread::Mip<2> mip2, mip2b;
	mip2.build(st.data(), N);
	mip2b.build(st40.data(), N);

	// the live ring (SPORE): the input written one sample at a time, read LATENCY + 64 frames behind it
	const long long R = 1 << 14;
	std::vector<float> ring((size_t)R, 0.f);
	sampleread::LiveMip live;
	live.resize(R);

	for (double speed : {0.5, 0.8, 0.92, 0.95, 0.98, 0.99}) {
		// from 0.9x the read keeps the top of the band: noise in its flat band (to 0.41)
		const double band = speed < 0.9 ? 0.45 : 0.40;
		const bool top = band < 0.45;
		const std::vector<float> &x = top ? a40 : a, &xs = top ? st40 : st;
		const int M = (int)((N - 2000) / speed) - 1000;
		std::vector<float> o1(M), o1m(M), oL(M), oR(M), oRing(M);
		sampleread::View<1> v1{x.data(), N, nullptr};
		sampleread::View<1> v1m{x.data(), N, top ? &mip1b : &mip1};
		sampleread::View<2> v2{xs.data(), N, top ? &mip2b : &mip2};
		for (int k = 0; k < M; k++) {
			double pos = 1000.0 + k * speed;
			v1.read(pos, (float)speed, &o1[k]);
			v1m.read(pos, (float)speed, &o1m[k]);
			float s2[2];
			v2.read(pos, (float)speed, s2);
			oL[k] = s2[0];
			oR[k] = s2[1];
		}
		// ring: write a, read it back slower, the newest read always LATENCY + 64 frames old
		long long now = 0;
		double head = 0.0;
		const int lag = sampleread::LiveMip::LATENCY + 64;
		for (int k = 0, w = 0; k < M; k++) {
			while (now < (long long)head + lag + 1) {
				ring[(size_t)(now & (R - 1))] = x[w++];
				live.push(ring.data(), R - 1, now);
				now++;
			}
			oRing[k] = live.read(ring.data(), R - 1, head, (float)speed);
			head += speed;
		}
		oRing.erase(oRing.begin(), oRing.begin() + 2000);   // the noise's own start
		struct {
			const char *name;
			const std::vector<float> *o;
		} reads[] = {{"View<1>", &o1}, {"View<1> with mip", &o1m}, {"View<2> left", &oL}, {"View<2> right", &oR}, {"LiveMip ring", &oRing}};
		for (auto &r : reads) {
			double db = imagesDb(*r.o, speed, band);
			std::printf("%-18s at %.2fx: images %7.1f dB (noise to %.2f)\n", r.name, speed, db, band);
			CHECK(db < -60.0, "%s at %.2fx: images %.1f dB, want under -60", r.name, speed, db);
		}
	}

	// A speed moving across the blends moves the read by little: no step at 0.88x, 0.9x or 1x
	{
		sampleread::View<1> v{a.data(), N, nullptr};
		double rms = 0;
		for (int i = 2000; i < 12000; i++)
			rms += (double)a[i] * a[i];
		rms = std::sqrt(rms / 10000);
		double worst = 0;
		for (double edge : {0.88, 0.9, 1.0}) {
			for (int k = 0; k < 2000; k++) {
				double pos = 2000.0 + k * 3.37;
				float lo, hi;
				v.read(pos, (float)(edge - 1e-4), &lo);
				v.read(pos, (float)(edge + 1e-4), &hi);
				worst = std::max(worst, (double)std::fabs(hi - lo));
			}
		}
		std::printf("speed 2e-4 either side of 0.88x, 0.9x and 1x: the read moves by %.4f of the signal's RMS at most\n", worst / rms);
		CHECK(worst < 0.05 * rms, "the read steps by %.4f of the RMS across the blend", worst / rms);
	}

	// At 1x on whole frames (a sample at its own pitch, fREIN's catch-up) the read is the frames themselves
	{
		sampleread::View<1> v{a.data(), N, &mip1};
		sampleread::View<2> v2{st.data(), N, &mip2};
		int off = 0;
		for (int i : {0, 1, 20, 1000, 40000, N - 20, N - 2, N - 1}) {
			float x, s2[2];
			v.read((double)i, 1.f, &x);
			v2.read((double)i, 1.f, s2);
			off += x != a[i];
			off += s2[0] != a[i] || s2[1] != b[i];
		}
		CHECK(off == 0, "%d reads at 1x on whole frames are not the frames", off);
	}

	// A constant sample reads as itself at both ends (the taps past an end repeat it, as Hermite's)
	{
		std::vector<float> one(300, 1.f), one2(600, 1.f);
		sampleread::View<1> v{one.data(), 300, nullptr};
		sampleread::View<2> v2{one2.data(), 300, nullptr};
		double worst = 0;
		for (double pos : {0.0, 0.3, 5.5, 150.25, 294.0, 298.7, 299.0}) {
			float x, s2[2];
			v.read(pos, 0.5f, &x);
			v2.read(pos, 0.5f, s2);
			worst = std::max({worst, (double)std::fabs(x - 1.f), (double)std::fabs(s2[0] - 1.f), (double)std::fabs(s2[1] - 1.f)});
		}
		std::printf("a constant read at its ends: off by %.2g at most\n", worst);
		CHECK(worst < 1e-3, "a constant sample reads %.3g off at its ends", worst);
		float z;
		sampleread::View<1> empty{nullptr, 0, nullptr};
		empty.read(3.0, 0.5f, &z);
		CHECK(z == 0.f, "an empty sample reads %g", z);
		// a position out of int's range, or NaN, reads an end of the sample, inside the buffer
		int broken = 0;
		for (double pos : {1e12, -1e12, (double)INFINITY, (double)NAN})
			for (float speed : {0.5f, 0.89f, 0.95f, 1.f, 1.01f, 1.5f, 3.f}) {
				float x, s2[2];
				v.read(pos, speed, &x);
				v2.read(pos, speed, s2);
				broken += std::fabs(x - 1.f) > 1e-3f || std::fabs(s2[0] - 1.f) > 1e-3f || std::fabs(s2[1] - 1.f) > 1e-3f;
			}
		CHECK(broken == 0, "%d reads at a position out of range are not an end of the sample", broken);
	}

	// The cost of a read, ns (mono and stereo, at 1x, 0.95x and 0.5x)
	{
		sampleread::View<1> v1{a.data(), N, &mip1};
		sampleread::View<2> v2{st.data(), N, &mip2};
		volatile float sink = 0.f;
		auto bench = [&](auto &&read) {
			const int reps = 4000000;
			auto t0 = std::chrono::steady_clock::now();
			double pos = 1000.0;
			for (int k = 0; k < reps; k++) {
				read(pos);
				pos += 0.37;
				if (pos > N - 1000)
					pos = 1000.0;
			}
			return std::chrono::duration<double, std::nano>(std::chrono::steady_clock::now() - t0).count() / reps;
		};
		for (float speed : {1.f, 0.95f, 0.5f}) {
			double m = bench([&](double pos) { float x; v1.read(pos, speed, &x); sink = sink + x; });
			double s = bench([&](double pos) { float o[2]; v2.read(pos, speed, o); sink = sink + o[0] + o[1]; });
			std::printf("a read at %.2fx: mono %.2f ns, stereo %.2f ns\n", speed, m, s);
		}
	}

	std::printf(failures ? "%d FAILED\n" : "all passed\n", failures);
	return failures ? 1 : 0;
}
