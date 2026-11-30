// The sound sources (oscillators, voices, samplers, granular) in Rack's engine without a window: each one played from
// low to very high keys at 44.1, 48 and 96 kHz, its modes and waves as listed in kGens. Per held note: the
// inharmonic energy against the harmonics (aliasing), DC, non-finite samples; across rates: level and pitch at C4;
// a retrigger in the middle of a note (a click: the third difference after it against the held note's); and every
// knob moved as Rack's UI moves it (zipper, as knob_zipper.cpp). The samplers play a test sample written here (a
// band-limited saw at C4, 10 s, harmonics to 22 kHz at 48 kHz); SOUNAIRE records it through its inputs.
// Rack's engine runs its threads with flush-to-zero, so this does too (denormals cannot slow Rack down).
//
// Build and run as knob_zipper.cpp:
//   g++ -std=c++17 -O2 -D_USE_MATH_DEFINES -I G:/Rack-SDK/include -I G:/Rack-SDK/dep/include tools/tests/gen_bench.cpp
//       -L G:/Rack-SDK -lRack -o <dir>/gen_bench.exe
//   gen_bench.exe <user folder holding plugins-win-x64/Bidoo> [label ...]      (labels: the first column of kGens)
// Prints a table per source. NO_KNOBS=1 skips the knob moves; KEYS=a,b,c other keys (MIDI numbers, C4 = 60).
#include <common.hpp>
#include <context.hpp>
#include <asset.hpp>
#include <logger.hpp>
#include <settings.hpp>
#include <random.hpp>
#include <system.hpp>
#include <plugin.hpp>
#include <plugin/Plugin.hpp>
#include <plugin/Model.hpp>
#include <engine/Engine.hpp>
#include <engine/Module.hpp>
#include <engine/ParamQuantity.hpp>
#include <patch.hpp>
#include <history.hpp>
#include <jansson.h>
#include <xmmintrin.h>
#include <pmmintrin.h>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <complex>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <set>
#include <string>
#include <vector>

using namespace rack;

static int64_t frame = 0;
static std::string samplePath;
static const double kC4 = 261.6255653;

// One source to play. voct / gate: input ids (-1: none); trig: the gate is a trigger (one pulse per note);
// params: knob settings {id, value}; data: JSON merged into the module's data (a sample's path...); record: SOUNAIRE
// records the test sample through its inputs first.
struct Gen {
	const char *label, *slug;
	int voct, gate, out;
	std::vector<std::pair<int, float>> params;
	std::string data;
	bool record = false;
	int lowKey = 24, highKey = 120;
	bool trig = false;
};

static std::vector<Gen> gens() {
	const std::string s = "\"lastPath\": \"" + samplePath + "\"";
	std::vector<Gen> g = {
		{"TiARE-sine-pd", "TiARE", 0, -1, 0, {{2, 1.f}}},
		{"TiARE-tri-pd", "TiARE", 0, -1, 1, {{2, 1.f}}},
		{"TiARE-saw-pd", "TiARE", 0, -1, 2, {{2, 1.f}}},
		{"TiARE-sqr-pd", "TiARE", 0, -1, 3, {{2, 1.f}}},
		{"TiARE-sine-an", "TiARE", 0, -1, 0, {{2, 0.f}}},
		{"TiARE-tri-an", "TiARE", 0, -1, 1, {{2, 0.f}}},
		{"TiARE-saw-an", "TiARE", 0, -1, 2, {{2, 0.f}}},
		{"TiARE-sqr-an", "TiARE", 0, -1, 3, {{2, 0.f}}},
		{"TiARE-saw-pdXY", "TiARE", 0, -1, 2, {{2, 1.f}, {7, 0.15f}, {8, 0.85f}}},
		{"ACIDE-saw", "ACIDE", 0, 1, 0, {{1, 0.f}}, "", false, 24, 108},
		{"ACIDE-sqr", "ACIDE", 0, 1, 0, {{1, 1.f}}, "", false, 24, 108},
		{"ACIDE-open", "ACIDE", 0, 1, 0, {{1, 0.f}, {3, 1.f}, {4, 0.f}, {5, 0.f}}, "", false, 24, 108},
		{"ForK", "ForK", 0, -1, 0, {}},
		{"liMonADe", "liMonADe", 0, -1, 0, {}, "WAVETABLE"},
		{"EMILE", "EMILE", 2, -1, 0, {}, "\"lastPath\": \"plugin:res/emile/saw.png\""},
		{"PRISME", "PRISME", 0, 1, 0, {}},
		{"PRISME-bright", "PRISME", 0, 1, 0, {{2, 1.f}}},
		{"PRISME-stretch", "PRISME", 0, 1, 0, {{4, 1.f}}},
		{"PRISME-bright-stretch", "PRISME", 0, 1, 0, {{2, 1.f}, {4, 1.f}}},
		{"BanCau-cycle", "BanCau", 2, -1, 2, {{12, 1.f}}, "", false, 24, 96},
		{"OUAIve", "OUAIve", 4, 0, 0, {}, s + ", \"trigMode\": 1", false, 12, 108},
		{"eDsaroS", "eDsaroS", 1, 0, 0, {}, s, false, 12, 108},
		{"POUPRE", "POUPRE", 5, 0, 0, {{5, 0.f}}, s, false, 12, 108},
		{"MAGMA", "MAGMA", 5, 0, 0, {{4, 0.f}}, s, false, 12, 108},
		{"OAI", "OAI", 5, 0, 0, {{4, 0.f}}, "\"channel0\": {" + s + "}", false, 12, 108},
		{"cANARd", "cANARd", 7, 3, 0, {}, s, false, 12, 108},
		{"SOUNAIRE", "SOUNAIRE", 0, 1, 0, {}, "", true, 12, 108},   // 10 s recorded, no loop: plays through at +4 octaves
		{"PARTICULES", "PARTICULES", 12, -1, 2, {}, "", true, 36, 84},
	};
	return g;
}

// ---------------------------------------------------------------- signals

static float testSaw(double t) {
	// band limited at 22 kHz, 1/k harmonics, about 0.5 peak
	double y = 0.0;
	for (int k = 1; k * kC4 < 22000.0; k++)
		y += std::sin(2.0 * M_PI * kC4 * k * t) / k;
	return (float)(0.3 * y);
}

static void writeWav(const std::string &path) {
	const int sr = 48000, n = sr * 10;
	std::vector<float> x(n);
	for (int i = 0; i < n; i++)
		x[i] = testSaw((double)i / sr);
	FILE *f = std::fopen(path.c_str(), "wb");
	auto u32 = [&](uint32_t v) { std::fwrite(&v, 4, 1, f); };
	auto u16 = [&](uint16_t v) { std::fwrite(&v, 2, 1, f); };
	std::fwrite("RIFF", 1, 4, f); u32(36 + n * 4); std::fwrite("WAVEfmt ", 1, 8, f);
	u32(16); u16(3); u16(1); u32(sr); u32(sr * 4); u16(4); u16(32);
	std::fwrite("data", 1, 4, f); u32(n * 4);
	std::fwrite(x.data(), 4, n, f);
	std::fclose(f);
}

static std::string wavetableJson() {
	// one frame of 2048 samples: a saw, its harmonics to 1023
	std::vector<float> w(2048);
	for (int i = 0; i < 2048; i++) {
		double y = 0.0;
		for (int k = 1; k < 1024; k++)
			y += std::sin(2.0 * M_PI * k * i / 2048.0) / k;
		w[i] = (float)(0.55 * y);
	}
	return "\"nFrames\": 1, \"frameSize\": 2048, \"wavetable\": \"" +
	       rack::string::toBase64((const uint8_t *)w.data(), w.size() * sizeof(float)) + "\"";
}

// ---------------------------------------------------------------- analysis

static void fft(std::vector<std::complex<double>> &a) {
	const size_t n = a.size();
	for (size_t i = 1, j = 0; i < n; i++) {
		size_t bit = n >> 1;
		for (; j & bit; bit >>= 1)
			j ^= bit;
		j ^= bit;
		if (i < j)
			std::swap(a[i], a[j]);
	}
	for (size_t len = 2; len <= n; len <<= 1) {
		const double ang = -2.0 * M_PI / len;
		const std::complex<double> wl(std::cos(ang), std::sin(ang));
		for (size_t i = 0; i < n; i += len) {
			std::complex<double> w(1.0);
			for (size_t k = 0; k < len / 2; k++) {
				auto u = a[i + k], v = a[i + k + len / 2] * w;
				a[i + k] = u + v;
				a[i + k + len / 2] = u - v;
				w *= wl;
			}
		}
	}
}

struct NoteStats {
	double inharmDb = -200, audibleDb = -200, dcDb = -200, rmsDb = -200, f0 = 0, audibleLevelDb = -200;
	int nonFinite = 0;
	bool silent = true;
};

// the last N samples of y (Blackman-Harris): the fundamental found near `expect` (or the lowest strong peak), each
// harmonic's peak marked +-6 bins, the rest above 20 Hz is inharmonic
static NoteStats analyse(const std::vector<float> &y, double sr, double expect) {
	NoteStats st;
	// about 0.34 s at every rate, so a voice that decays is read over the same time
	const size_t N = sr > 60000 ? 32768 : 16384;
	for (float v : y)
		st.nonFinite += !std::isfinite(v);
	const size_t from = y.size() - N;
	double sum = 0, sq = 0;
	for (size_t i = from; i < y.size(); i++) {
		const double v = std::isfinite(y[i]) ? y[i] : 0.0;
		sum += v;
		sq += v * v;
	}
	const double mean = sum / N, rms = std::sqrt(std::max(sq / N - mean * mean, 0.0));
	st.rmsDb = 20 * std::log10(rms + 1e-12);
	st.silent = rms < 1e-4;
	// DC: the mean over whole periods of the expected pitch (a part of a cycle would read as an offset), in dBV
	{
		const double period = sr / expect;
		const size_t len = std::max<size_t>(1, (size_t)(std::floor(N / period) * period));
		double s2 = 0;
		for (size_t i = y.size() - len; i < y.size(); i++)
			s2 += std::isfinite(y[i]) ? y[i] : 0.0;
		st.dcDb = 20 * std::log10(std::fabs(s2 / len) + 1e-12);
	}
	if (st.silent)
		return st;
	std::vector<std::complex<double>> a(N);
	for (size_t i = 0; i < N; i++) {
		const double t = 2.0 * M_PI * i / (N - 1);
		const double w = 0.35875 - 0.48829 * std::cos(t) + 0.14128 * std::cos(2 * t) - 0.01168 * std::cos(3 * t);
		const double v = std::isfinite(y[from + i]) ? y[from + i] - mean : 0.0;
		a[i] = v * w;
	}
	fft(a);
	const size_t half = N / 2;
	std::vector<double> p(half);
	for (size_t k = 0; k < half; k++)
		p[k] = std::norm(a[k]);
	const double binHz = sr / N;
	auto peakNear = [&](double hz, double tol) {
		size_t lo = (size_t)std::max(1.0, (hz * (1 - tol)) / binHz), hi = std::min(half - 2, (size_t)((hz * (1 + tol)) / binHz) + 1);
		size_t best = lo;
		for (size_t k = lo; k <= hi; k++)
			if (p[k] > p[best])
				best = k;
		return best;
	};
	double pmax = 0;
	for (size_t k = 2; k < half; k++)
		pmax = std::max(pmax, p[k]);
	size_t f0bin = peakNear(expect, 0.06);
	if (p[f0bin] < pmax * 1e-4) {
		// not tuned as expected: the lowest peak within 30 dB of the strongest
		for (size_t k = 3; k < half - 1; k++)
			if (p[k] > pmax * 1e-3 && p[k] >= p[k - 1] && p[k] >= p[k + 1]) {
				f0bin = k;
				break;
			}
	}
	// parabolic refinement on log power
	const double l = std::log(p[f0bin - 1] + 1e-30), c = std::log(p[f0bin] + 1e-30), r = std::log(p[f0bin + 1] + 1e-30);
	const double d = 0.5 * (l - r) / (l - 2 * c + r);
	st.f0 = (f0bin + (std::isfinite(d) ? d : 0.0)) * binHz;
	std::vector<char> harm(half, 0);
	for (int h = 1; h * st.f0 < sr / 2 - 6 * binHz; h++) {
		// within 40 % of the spacing, so a neighbour is never taken for it
		const size_t pk = peakNear(h * st.f0, std::min(0.02, 0.4 / h));
		for (size_t k = pk >= 6 ? pk - 6 : 0; k <= pk + 6 && k < half; k++)
			harm[k] = 1;
	}
	double ph = 0, pi = 0, pa = 0;
	const size_t audibleTop = (size_t)(16000.0 / binHz);
	for (size_t k = (size_t)(20.0 / binHz) + 1; k < half; k++) {
		(harm[k] ? ph : pi) += p[k];
		if (!harm[k] && k < audibleTop)
			pa += p[k];
	}
	st.inharmDb = 10 * std::log10((pi + 1e-30) / (ph + 1e-30));
	// what lands under 16 kHz: aliases folded into the top few kHz are not heard
	st.audibleDb = 10 * std::log10((pa + 1e-30) / (ph + 1e-30));
	// the level under 18 kHz (what is heard; partials kept above it at a high rate add level no one hears)
	double pAll = 0, pLow = 0;
	for (size_t k = 1; k < half; k++) {
		pAll += p[k];
		if (k * binHz < 18000.0)
			pLow += p[k];
	}
	st.audibleLevelDb = st.rmsDb + 10 * std::log10((pLow + 1e-30) / (pAll + 1e-30));
	if (std::getenv("SPECTRUM")) {
		// the strongest inharmonic bins, against the strongest bin
		std::vector<std::pair<double, size_t>> top;
		for (size_t k = (size_t)(20.0 / binHz) + 1; k < half; k++)
			if (!harm[k] && p[k] >= p[k - 1] && p[k] >= p[k + 1])
				top.push_back({p[k], k});
		std::sort(top.rbegin(), top.rend());
		std::printf("      f0 %.2f Hz; inharmonic peaks:", st.f0);
		for (size_t i = 0; i < std::min<size_t>(8, top.size()); i++)
			std::printf(" %.0f Hz %.0f dB,", top[i].second * binHz, 10 * std::log10(top[i].first / pmax));
		std::printf("\n");
	}
	return st;
}

static double maxD3(const std::vector<float> &y, size_t from, size_t to) {
	double m = 0.0;
	for (size_t i = std::max<size_t>(from, 3); i < to && i < y.size(); i++)
		m = std::max(m, std::fabs((double)y[i] - 3.0 * y[i - 1] + 3.0 * y[i - 2] - y[i - 3]));
	return m;
}

// ---------------------------------------------------------------- driving a module

struct Player {
	engine::Module *m;
	const Gen &g;
	float sr;
	float volts = 0.f;
	bool gateOn = true;
	int trigLeft = 0;      // samples left of a trigger pulse
	double recPhase = 0;   // the test signal, for recording

	float step(bool feedRec = false) {
		if (g.voct >= 0) {
			m->inputs[g.voct].channels = 1;
			m->inputs[g.voct].setVoltage(volts);
		}
		if (g.gate >= 0) {
			m->inputs[g.gate].channels = 1;
			const bool high = g.trig ? trigLeft > 0 : gateOn;
			m->inputs[g.gate].setVoltage(high ? 10.f : 0.f);
			if (trigLeft > 0)
				trigLeft--;
		}
		if (feedRec) {
			const float x = 5.f * testSaw(recPhase);
			recPhase += 1.0 / sr;
			if (std::string(g.slug) == "SOUNAIRE") {
				m->inputs[14].channels = 1;
				m->inputs[14].setVoltage(x);
				m->inputs[16].channels = 1;
				m->inputs[16].setVoltage(10.f);
			}
			else {   // PARTICULES: the input is recorded all the time
				m->inputs[10].channels = 1;
				m->inputs[10].setVoltage(x);
			}
		}
		engine::Module::ProcessArgs args;
		args.sampleRate = sr;
		args.sampleTime = 1.f / sr;
		args.frame = frame++;
		m->process(args);
		return m->outputs[g.out].getVoltage(0);
	}
	std::vector<float> run(int n, bool feedRec = false) {
		std::vector<float> y(n);
		for (int i = 0; i < n; i++)
			y[i] = step(feedRec);
		return y;
	}
	void note(int key) {
		volts = (float)(key - 60) / 12.f;
		if (g.gate >= 0) {
			gateOn = false;
			run(64);
			gateOn = true;
			trigLeft = 48;
		}
	}
};

static engine::Module *make(plugin::Model *model, const Gen &g, float sr, bool &failed) {
	APP->engine->setSampleRate(sr);
	engine::Module *m = model->createModule();
	APP->engine->addModule(m);
	for (engine::Output &o : m->outputs)
		o.channels = 1;
	for (auto &p : g.params)
		m->params[p.first].setValue(p.second);
	if (!g.data.empty()) {
		std::string d = g.data == "WAVETABLE" ? wavetableJson() : g.data;
		json_error_t err;
		json_t *data = json_loads(("{" + d + "}").c_str(), 0, &err);
		if (!data) {
			std::printf("  bad data for %s: %s\n", g.label, err.text);
			failed = true;
		}
		else {
			json_t *j = m->toJson();
			json_t *old = json_object_get(j, "data");
			if (old)
				json_object_update(old, data);
			else
				json_object_set(j, "data", data);
			m->fromJson(j);
			json_decref(j);
			json_decref(data);
		}
		for (auto &p : g.params)   // fromJson set the params back from toJson: again
			m->params[p.first].setValue(p.second);
		// samples load on a worker thread: give it time
		system::sleep(0.5);
	}
	return m;
}

static void drop(engine::Module *m) {
	APP->engine->removeModule(m);
	delete m;
}

int main(int argc, char **argv) {
	if (argc < 2) {
		std::printf("usage: gen_bench <user folder> [label ...]\n");
		return 2;
	}
	_MM_SET_FLUSH_ZERO_MODE(_MM_FLUSH_ZERO_ON);
	_MM_SET_DENORMALS_ZERO_MODE(_MM_DENORMALS_ZERO_ON);
	settings::headless = true;
	system::init();
	asset::systemDir = "C:/Program Files/VCV/Rack2Pro";
	asset::userDir = argv[1];
	logger::logPath = asset::user("log.txt");
	logger::init();
	random::init();
	settings::init();
	plugin::init();
	contextSet(new Context);
	APP->engine = new engine::Engine;
	APP->history = new history::State;
	APP->patch = new patch::Manager;
	APP->engine->setSampleRate(48000.f);
	plugin::Plugin *bidoo = plugin::getPlugin("Bidoo");
	if (!bidoo) {
		std::printf("Bidoo not loaded from %s\n", argv[1]);
		return 2;
	}
	samplePath = system::join(argv[1], "gen_bench_saw_c4.wav");
	for (char &c : samplePath)
		if (c == '\\')
			c = '/';
	writeWav(samplePath);
	std::set<std::string> only;
	for (int i = 2; i < argc; i++)
		only.insert(argv[i]);
	std::vector<int> keysOverride;
	if (const char *k = std::getenv("KEYS"))
		for (const std::string &t : string::split(k, ","))
			keysOverride.push_back(std::atoi(t.c_str()));
	const float rates[3] = {44100.f, 48000.f, 96000.f};

	for (const Gen &g : gens()) {
		if (!only.empty() && !only.count(g.label))
			continue;
		plugin::Model *model = bidoo->getModel(g.slug);
		if (!model)
			continue;
		std::printf("== %s\n", g.label);
		std::fflush(stdout);
		if (std::getenv("CPU")) {
			// ns a sample on a held C4 at 48 kHz, the best of 7 runs of 1 s (alternate two builds' user folders)
			bool failed = false;
			engine::Module *m = make(model, g, 48000.f, failed);
			Player pl{m, g, 48000.f};
			if (g.record)
				pl.run(48000 * 3, true);
			pl.note(60);
			pl.run(48000);
			double best = 1e30;
			for (int k = 0; k < 7; k++) {
				const auto t0 = std::chrono::steady_clock::now();
				pl.run(48000);
				best = std::min(best, std::chrono::duration<double, std::nano>(std::chrono::steady_clock::now() - t0).count() / 48000.0);
			}
			std::printf("  CPU %.1f ns a sample\n", best);
			drop(m);
			continue;
		}
		std::vector<int> keys = keysOverride;
		if (keys.empty())
			for (int k = g.lowKey; k <= g.highKey; k += 12)
				keys.push_back(k);
		double c4Level[3] = {0, 0, 0}, c4F0[3] = {0, 0, 0};
		for (int ri = 0; ri < 3; ri++) {
			const float sr = rates[ri];
			bool failed = false;
			engine::Module *m = make(model, g, sr, failed);
			Player pl{m, g, sr};
			if (g.record) {
				pl.run((int)((std::string(g.slug) == "SOUNAIRE" ? 10.f : 2.5f) * sr), true);   // the test sample recorded (SOUNAIRE: gate high; PARTICULES: always)
				if (std::string(g.slug) == "SOUNAIRE") {
					m->inputs[16].setVoltage(0.f);
					pl.run((int)(0.6f * sr));
					system::sleep(0.5);
				}
			}
			std::printf("  %5.1f kHz  key: inharmonic dB (under 16 kHz) / DC dBV / level dBV%s\n", sr / 1000.f, failed ? " (data failed)" : "");
			std::string line = "   ";
			int nonFinite = 0;
			for (int key : keys) {
				pl.note(key);
				auto y = pl.run((int)(0.25f * sr) + (sr > 60000 ? 32768 : 16384), g.record && std::string(g.slug) == "PARTICULES");
				const double expect = kC4 * std::pow(2.0, (key - 60) / 12.0);
				NoteStats st = analyse(y, sr, expect);
				nonFinite += st.nonFinite;
				char buf[96];
				if (st.silent)
					std::snprintf(buf, sizeof buf, " %d:silent", key);
				else
					std::snprintf(buf, sizeof buf, " %d:%.0f(%.0f)/%.0f/%.0f", key, st.inharmDb, st.audibleDb, st.dcDb, st.rmsDb);
				line += buf;
				if (key == 60) {
					c4Level[ri] = st.audibleLevelDb;
					c4F0[ri] = st.f0;
				}
			}
			std::printf("%s%s\n", line.c_str(), nonFinite ? "  NON-FINITE" : "");
			// a retrigger in the middle of a held C4: the third difference just after it against the held note's
			if (ri == 1 && g.gate >= 0) {
				pl.note(60);
				auto held = pl.run((int)(0.3f * sr));
				const double still = maxD3(held, held.size() / 2, held.size());
				std::vector<float> y;
				pl.gateOn = false;
				auto off = pl.run(1);
				pl.gateOn = true;
				pl.trigLeft = 48;
				y = pl.run((int)(0.02f * sr));
				const double hit = std::max(maxD3(off, 0, off.size()), maxD3(y, 0, (size_t)(0.005f * sr)));
				std::printf("  retrigger at C4: third difference %+.1f dB over the held note's\n", 20 * std::log10((hit + 1e-9) / (still + 1e-9)));
			}
			// one NaN sample at V/O on a held C4: the output finite after it, and sounding again
			if (ri == 1 && g.voct >= 0) {
				pl.note(60);
				pl.run((int)(0.2f * sr));
				pl.volts = NAN;
				pl.run(1);
				pl.volts = 0.f;
				auto y = pl.run((int)(0.5f * sr));
				int bad = 0;
				double tail = 0;
				for (size_t i = 0; i < y.size(); i++) {
					bad += !std::isfinite(y[i]);
					if (i > y.size() / 2 && std::isfinite(y[i]))
						tail = std::max(tail, (double)std::fabs(y[i]));
				}
				std::printf("  NaN at V/O: %d non-finite samples after, peak over the last 0.25 s %.2f V%s\n", bad, tail,
				            bad || tail < 0.01 ? "  STUCK" : "");
			}
			// the knobs, at 48 kHz, on a held C4
			if (ri == 1 && !std::getenv("NO_KNOBS")) {
				for (size_t p = 0; p < m->params.size(); p++) {
					engine::ParamQuantity *q = m->paramQuantities[p];
					if (!q || q->snapEnabled || q->getMaxValue() <= q->getMinValue())
						continue;
					const float lo = q->getMinValue(), hi = q->getMaxValue(), d = m->params[p].getValue();
					const float to = d + 0.25f * (hi - lo) <= hi ? d + 0.25f * (hi - lo) : d - 0.25f * (hi - lo);
					pl.note(60);
					std::vector<float> y = pl.run((int)(0.3f * sr));
					const size_t still0 = y.size() / 2, move0 = y.size();
					for (int f = 1; f <= 6; f++) {
						m->params[p].setValue(d + (to - d) * (float)f / 6);
						auto b = pl.run(800);
						y.insert(y.end(), b.begin(), b.end());
					}
					const size_t move1 = y.size();
					auto c = pl.run(9600);
					y.insert(y.end(), c.begin(), c.end());
					m->params[p].setValue(d);
					pl.run(4800);
					const double still = std::max(maxD3(y, still0, move0), maxD3(y, move1 + 960, y.size()));
					const double moving = maxD3(y, move0, move1 + 960);
					const double db = 20.0 * std::log10(std::max(moving, 1e-9) / std::max(still, 1e-9));
					if (db > 10.0 && still > 1e-6)
						std::printf("  knob %-34s %.3g -> %.3g: third difference %+.1f dB over the still signal\n",
						            q->getLabel().c_str(), d, to, db);
				}
			}
			drop(m);
		}
		std::printf("  C4 across rates: level under 18 kHz %.2f / %.2f / %.2f dBV, pitch %.2f / %.2f / %.2f Hz\n", c4Level[0], c4Level[1],
		            c4Level[2], c4F0[0], c4F0[1], c4F0[2]);
		std::fflush(stdout);
	}
	std::printf("done\n");
	std::fflush(stdout);
	std::_Exit(0);
}
