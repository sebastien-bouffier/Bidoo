// F-2152 / F-2154: SampleRead.hpp's reads faster than 1x (CANARD, OUAIVE, POUPRE / MAGMA / OAI's samplers, SPORE's
// grains). The source is noise flat to 0.45 of its rate but for notches that a read at `speed` maps to gaps of the
// output at [0.10,0.12], [0.25,0.27] and [0.38,0.40] of its rate: what lands in a gap is aliasing or images of the
// read. The band from 0.30 to 0.36 against its bottom (0.02 to 0.08) says the read keeps its top.
//   g++ -std=c++17 -O2 -D_USE_MATH_DEFINES -I src -I src/dep/bidoo-dsp tools/tests/sampleread_fast_test.cpp -o sampleread_fast_test && ./sampleread_fast_test
#include "SampleRead.hpp"
#include <chrono>
#include <complex>
#include <cstdio>
#include <limits>
#include <random>
#include <vector>

static int failures = 0;
#define CHECK(c, ...)                        \
	do {                                     \
		if (!(c)) {                          \
			std::printf("FAIL: " __VA_ARGS__); \
			std::printf("\n");               \
			failures++;                      \
		}                                    \
	} while (0)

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

// Welch, 4096-point Blackman-Harris segments, half overlap, summed into p
static void psdAdd(const std::vector<float> &x, std::vector<double> &p) {
	const int N = 4096;
	std::vector<double> w(N);
	for (int i = 0; i < N; i++) {
		double t = 2 * PI * i / N;
		w[i] = 0.35875 - 0.48829 * std::cos(t) + 0.14128 * std::cos(2 * t) - 0.01168 * std::cos(3 * t);
	}
	p.resize(N / 2 + 1, 0.0);
	for (size_t s = 0; s + N <= x.size(); s += N / 2) {
		std::vector<std::complex<double>> a(N);
		for (int i = 0; i < N; i++)
			a[i] = x[s + i] * w[i];
		fft(a);
		for (int k = 0; k <= N / 2; k++)
			p[k] += std::norm(a[k]);
	}
}

static double bandMean(const std::vector<double> &p, double f0, double f1) {
	int N = (int)(p.size() - 1) * 2;
	int k0 = (int)std::ceil(f0 * N), k1 = (int)std::floor(f1 * N);
	double acc = 0;
	for (int k = k0; k <= k1; k++)
		acc += p[k];
	return acc / std::max(k1 - k0 + 1, 1);
}

static const double GAPS[3][2] = {{0.10, 0.12}, {0.25, 0.27}, {0.38, 0.40}};

// Noise of n frames (a power of two), flat to 0.45 of its rate but for the notches that a read at `speed` maps to GAPS
static std::vector<float> gapNoise(int n, double speed, unsigned seed) {
	std::mt19937 rng(seed);
	std::normal_distribution<double> g(0.0, 1.0);
	std::vector<std::complex<double>> a(n);
	for (int k = 1; k < n / 2; k++) {
		double f = (double)k / n, fo = f * speed;
		bool keep = f <= 0.45;
		for (auto &gp : GAPS)
			if (fo > gp[0] && fo < gp[1])
				keep = false;
		if (keep) {
			a[k] = {g(rng), g(rng)};
			a[n - k] = std::conj(a[k]);
		}
	}
	fft(a);   // real, as the spectrum is Hermitian
	std::vector<float> x(n);
	double e = 0;
	for (int i = 0; i < n; i++)
		e += a[i].real() * a[i].real();
	double k = 0.3 / std::sqrt(e / n);
	for (int i = 0; i < n; i++)
		x[i] = (float)(a[i].real() * k);
	return x;
}

// The worst gap and the top of the band, dB against the bottom of the band
static void figures(const std::vector<double> &p, double &gap, double &top) {
	double ref = bandMean(p, 0.02, 0.08);
	gap = -300;
	for (auto &gp : GAPS)
		gap = std::max(gap, 10 * std::log10(bandMean(p, gp[0] + 0.003, gp[1] - 0.003) / ref));
	top = 10 * std::log10(bandMean(p, 0.30, 0.36) / ref);
}

int main() {
	// the half-band the levels and LiveMip are built with is the one HB_HALF (and LATENCY) assume
	CHECK(sampleread::halfBand().half == sampleread::HB_HALF);
	const int N = 1 << 18, M = 1 << 15;
	for (double speed : {1.05, 1.2, 1.41, 1.6, 1.99, 2.2, 2.83, 3.5, 6.0, 12.0}) {
		const auto a = gapNoise(N, speed, 7), b = gapNoise(N, speed, 11);
		std::vector<float> st(2 * (size_t)N);
		for (int i = 0; i < N; i++) {
			st[2 * i] = a[i];
			st[2 * i + 1] = b[i];
		}
		sampleread::Mip<1> mip1;
		sampleread::Mip<2> mip2;
		mip1.build(a.data(), N);
		mip2.build(st.data(), N);
		sampleread::View<1> v1{a.data(), N, &mip1}, v0{a.data(), N, nullptr};
		sampleread::View<2> v2{st.data(), N, &mip2};
		const int outs = std::min(M, (int)((N - 8192) / speed));
		std::vector<float> o1(outs), o0(outs), oL(outs), oR(outs);
		for (int k = 0; k < outs; k++) {
			double pos = 4096.0 + k * speed;
			v1.read(pos, (float)speed, &o1[k]);
			v0.read(pos, (float)speed, &o0[k]);
			float s2[2];
			v2.read(pos, (float)speed, s2);
			oL[k] = s2[0];
			oR[k] = s2[1];
		}
		// SPORE's ring (its speeds go to 4x): grains of 4096 outputs, each from frames at least LATENCY + 64 old
		std::vector<double> pring;
		if (speed <= 4.0) {
			const long long R = 1 << 16;
			std::vector<float> rb((size_t)R, 0.f);
			sampleread::LiveMip live;
			live.resize(R);
			long long now = 0;
			const int lag = sampleread::LiveMip::LATENCY + 64, G = 4096;
			const long long span = (long long)std::ceil(G * speed) + 8;
			auto write = [&](long long until) {
				for (; now < until; now++) {
					rb[(size_t)(now & (R - 1))] = a[(size_t)now];
					live.push(rb.data(), R - 1, now);
				}
			};
			write(4096);
			for (int grains = 0; grains < 24 && now + span + lag < N - 4096; grains++) {
				const long long g0 = now;
				write(g0 + span + lag);
				std::vector<float> gr(G);
				for (int k = 0; k < G; k++)
					gr[k] = live.read(rb.data(), R - 1, (double)g0 + k * speed, (float)speed);
				psdAdd(gr, pring);
			}
		}
		struct {
			const char *name;
			const std::vector<float> *o;
			bool check;
		} reads[] = {{"View<1> with mip", &o1, true}, {"View<1> no mip", &o0, speed <= 2.0}, {"View<2> left", &oL, true}, {"View<2> right", &oR, true}};
		for (auto &r : reads) {
			std::vector<double> p;
			psdAdd(*r.o, p);
			double gap, top;
			figures(p, gap, top);
			std::printf("%-17s at %5.2fx: gaps %7.1f dB, 0.30-0.36 %6.2f dB\n", r.name, speed, gap, top);
			if (!r.check)
				continue;
			CHECK(gap < -80.0, "%s at %.2fx: a gap at %.1f dB, want under -80", r.name, speed, gap);
			CHECK(top > -1.0, "%s at %.2fx: 0.30-0.36 of the output at %.2f dB, want over -1", r.name, speed, top);
		}
		if (!pring.empty()) {
			double gap, top;
			figures(pring, gap, top);
			std::printf("%-17s at %5.2fx: gaps %7.1f dB, 0.30-0.36 %6.2f dB\n", "LiveMip ring", speed, gap, top);
			CHECK(gap < -80.0, "LiveMip ring at %.2fx: a gap at %.1f dB, want under -80", speed, gap);
			CHECK(top > -1.0, "LiveMip ring at %.2fx: 0.30-0.36 of the output at %.2f dB, want over -1", speed, top);
		}
	}

	// A speed moving across 1x (into the kernel's blend), across the blend's end and from one level to the next (2x, 4x,
	// 8x) moves the read by little
	{
		const auto a = gapNoise(1 << 16, 1.0, 3);
		sampleread::Mip<1> mip;
		mip.build(a.data(), 1 << 16);
		sampleread::View<1> v{a.data(), 1 << 16, &mip};
		for (double edge : {1.0, 1.02, 2.0, 4.0, 8.0}) {
			double worst = 0;
			for (int k = 0; k < 2000; k++) {
				double pos = 2000.0 + k * 3.37;
				float lo, hi;
				v.read(pos, (float)(edge * (1 - 1e-4)), &lo);
				v.read(pos, (float)(edge * (1 + 1e-4)), &hi);
				worst = std::max(worst, (double)std::fabs(hi - lo));
			}
			std::printf("speed 1e-4 either side of %.2fx: the read moves by %.4f of the signal's RMS at most\n", edge, worst / 0.3);
			CHECK(worst < 0.01 * 0.3, "the read steps by %.4f of the RMS across %.2fx", worst / 0.3, edge);
		}
	}

	// LiveMip as SPORE reads it: a frame as young as LATENCY allows and one as old as SPORE's keep allows read exactly
	// as from a ring that holds the whole history (no frame not yet written, or already overwritten, is read)
	{
		const long long R = 1 << 14, BIG = 1 << 18;
		const auto a = gapNoise((int)BIG, 1.0, 13);
		sampleread::LiveMip small, big;
		small.resize(R);
		big.resize(BIG);
		std::vector<float> rs((size_t)R, 0.f), rb((size_t)BIG, 0.f);
		for (long long t = 0; t < BIG; t++) {
			rb[(size_t)t] = a[(size_t)t];
			big.push(rb.data(), BIG - 1, t);
		}
		const long long keep = R - 4 - sampleread::SLOW_BEFORE;   // SPORE's: a grain stops before its start gets older
		long long now = 0;
		auto writeTo = [&](long long last) {   // the ring holds frames up to last, as SPORE's does when it reads
			for (; now <= last; now++) {
				rs[(size_t)(now & (R - 1))] = a[(size_t)now];
				small.push(rs.data(), R - 1, now);
			}
		};
		double worst = 0;
		for (float speed : {0.5f, 0.95f, 1.f, 1.01f, 1.5f, 2.f, 2.5f, 3.5f, 4.f}) {
			for (long long T = 3 * R; T < 3 * R + 6000; T += 7) {
				writeTo(T);
				const double frac = (double)(T % 5) / 5.0;
				for (double pos : {(double)(T - sampleread::LiveMip::LATENCY) - frac, (double)(T - keep) + frac}) {
					float got = small.read(rs.data(), R - 1, pos, speed), want = big.read(rb.data(), BIG - 1, pos, speed);
					worst = std::max(worst, (double)std::fabs(got - want));
				}
			}
			now = 0;   // the next speed writes the same stretch again, into an empty ring
			std::fill(rs.begin(), rs.end(), 0.f);
			small.resize(R);
		}
		std::printf("LiveMip read LATENCY and keep frames old: %.3g off the whole history's read at most\n", worst);
		CHECK(worst < 1e-6, "LiveMip reads a frame not written yet or overwritten already (%.3g off)", worst);
	}

	// A NaN or an infinity in a sample does not get into its band-limited copies: a read over 2x stays finite
	{
		const int n = 1 << 14;
		auto a = gapNoise(n, 1.0, 17);
		a[5000] = std::numeric_limits<float>::quiet_NaN();
		a[9001] = std::numeric_limits<float>::infinity();
		sampleread::Mip<1> mip;
		mip.build(a.data(), n);
		sampleread::View<1> v{a.data(), n, &mip};
		int broken = 0;
		for (float speed : {2.5f, 5.f, 11.f})
			for (double pos = 0; pos < n - 1; pos += 0.7) {
				float x;
				v.read(pos, speed, &x);
				broken += !std::isfinite(x);
			}
		std::printf("a sample with a NaN and an infinity, read over 2x: %d broken reads\n", broken);
		CHECK(broken == 0, "%d reads over 2x of a sample with a NaN are not finite", broken);
	}

	// A mip that arrives while a View plays over 2x (a sample loading) is used from the next read
	{
		const int n = 1 << 14;
		const auto a = gapNoise(n, 1.0, 19);
		sampleread::Mip<1> mip;
		mip.build(a.data(), n);
		sampleread::View<1> v{a.data(), n, nullptr};
		float x, y;
		v.read(4000.3, 3.f, &x);
		v.mip = &mip;
		v.read(4000.3, 3.f, &x);
		sampleread::View<1>{a.data(), n, &mip}.read(4000.3, 3.f, &y);
		CHECK(x == y, "a View reads %.6f after its mip arrives, a new View %.6f", x, y);
	}

	// A constant sample reads as itself at both ends, on every level
	{
		const int n = 300;
		std::vector<float> one(n, 1.f), one2(2 * n, 1.f);
		sampleread::Mip<1> m1;
		sampleread::Mip<2> m2;
		m1.build(one.data(), n);
		m2.build(one2.data(), n);
		sampleread::View<1> v{one.data(), n, &m1};
		sampleread::View<2> v2{one2.data(), n, &m2};
		double worst = 0;
		for (float speed : {1.01f, 1.5f, 3.f, 7.f, 20.f})
			for (double pos : {0.0, 0.3, 5.5, 150.25, 294.0, 298.7, 299.0}) {
				float x, s2[2];
				v.read(pos, speed, &x);
				v2.read(pos, speed, s2);
				worst = std::max({worst, (double)std::fabs(x - 1.f), (double)std::fabs(s2[0] - 1.f), (double)std::fabs(s2[1] - 1.f)});
			}
		std::printf("a constant read faster than 1x at its ends: off by %.2g at most\n", worst);
		CHECK(worst < 1e-3, "a constant sample reads %.3g off at its ends", worst);
	}

	// The cost of a read, ns (mono and stereo), and the mip's memory against the sample's
	{
		const int n = 1 << 18;
		const auto a = gapNoise(n, 1.0, 5);
		std::vector<float> st(2 * (size_t)n);
		for (int i = 0; i < n; i++)
			st[2 * i] = st[2 * i + 1] = a[i];
		sampleread::Mip<1> mip1;
		sampleread::Mip<2> mip2;
		mip1.build(a.data(), n);
		mip2.build(st.data(), n);
		std::printf("the mip takes %.3f of the sample's memory\n", (double)mip1.bytes() / (n * sizeof(float)));
		sampleread::View<1> v1{a.data(), n, &mip1};
		sampleread::View<2> v2{st.data(), n, &mip2};
		volatile float sink = 0.f;
		auto bench = [&](auto &&read) {
			const int reps = 4000000;
			auto t0 = std::chrono::steady_clock::now();
			double pos = 1000.0;
			for (int k = 0; k < reps; k++) {
				read(pos);
				pos += 0.37;
				if (pos > n - 1000)
					pos = 1000.0;
			}
			return std::chrono::duration<double, std::nano>(std::chrono::steady_clock::now() - t0).count() / reps;
		};
		for (float speed : {1.f, 1.5f, 1.95f, 3.f}) {
			double m = bench([&](double pos) { float x; v1.read(pos, speed, &x); sink = sink + x; });
			double s = bench([&](double pos) { float o[2]; v2.read(pos, speed, o); sink = sink + o[0] + o[1]; });
			std::printf("a read at %.2fx: mono %.2f ns, stereo %.2f ns\n", speed, m, s);
		}
	}

	std::printf(failures ? "%d FAILED\n" : "all passed\n", failures);
	return failures ? 1 : 0;
}
