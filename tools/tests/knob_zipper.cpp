// The effects' knobs moved as Rack's UI moves them (a new value at each 60 Hz frame), a 1 kHz sine at 5 V on the
// audio inputs: does a knob move step the output (zipper)? The third difference of the output while the knob moves
// is compared with the still signal's, before and after the move (a smooth change of level or tone moves it little;
// a step jumps it). Also one NaN sample at the inputs: the outputs stay finite and come back to the signal.
// Rack's engine runs its threads with flush-to-zero, so this does too.
//
// Build and run as module_harness.cpp (tools/tests/module_harness.py shows the commands):
//   g++ -std=c++17 -O1 -D_USE_MATH_DEFINES -I G:/Rack-SDK/include -I G:/Rack-SDK/dep/include tools/tests/knob_zipper.cpp
//       -L G:/Rack-SDK -lRack -o <dir>/knob_zipper.exe
//   knob_zipper.exe <user folder holding plugins-win-x64/Bidoo (or its .vcvplugin)> [model slug ...]
// with C:/Program Files/VCV/Rack2Pro on PATH. Prints one line per knob whose move reads over the threshold
// (ZIPPER_DB, 10 dB: knobs that glide read about 0 dB, the steps found on 2026-11-30 +14 to +39 dB). ZIPPER_ALL=1
// prints every knob, NAN_ONLY=1 only the NaN check, CPU=1 only each module's cost (CPU_CHANNELS=n: n channels in) (ns a sample at its defaults:
// alternate runs of two builds, each in its own user folder, and keep the minimum). SOUND=1 only the sound checks
// below: aliasing of BAFIS's folds and fiLTRe's driven Ladder 24 and Phaser (a 7919 Hz sine, the power off its
// harmonics in dB under the total; run two builds to compare), and fiLTRe's audio FM on CUTOFF set up every 16
// samples against every sample (its saved rate): the same since F-1071.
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
#include <xmmintrin.h>
#include <pmmintrin.h>
#include <cstdio>
#include <cstdlib>
#include <cmath>
#include <map>
#include <set>
#include <vector>
#include <algorithm>
#include <chrono>
#include <complex>

using namespace rack;

static const float kRate = 48000.f;
// driven Ladder 24 and Phaser (DRIVE full, 7919 Hz at 5 V): at 2x the folded part stays under this
static const double kFiltreAliasDb = -40.0;
static int64_t frame = 0;

// slug -> audio inputs fed with the sine, the output read (as tools/vcv-rack-states.py in bidoo-doctor)
static const std::map<std::string, std::pair<std::vector<int>, int>> kEffects = {
	{"REI", {{0, 1}, 0}}, {"RICOCHET", {{8, 9}, 0}}, {"lIMbO", {{0, 1}, 0}}, {"pErCO", {{0}, 0}},
	{"BAFIS", {{0}, 0}}, {"FILTRE", {{0, 1}, 0}}, {"baR", {{0, 1}, 0}}, {"mINIBar", {{0}, 0}},
	{"ziNC", {{0, 1}, 0}}, {"HCTIP", {{0}, 0}}, {"SPORE", {{0}, 0}}, {"FREIN", {{0}, 0}},
	{"rabBIT", {{0, 1}, 0}}, {"BISTROT", {{0}, 0}}, {"MS", {{0, 1}, 2}}, {"COPIA", {{0, 1}, 0}},
	{"DOSE", {{0}, 0}}, {"fLAME", {{0, 1}, 0}},
	{"MIXETTE", {{0, 16}, 8}},   // track 1 left and right, MAIN L
};

// set before the NaN / inf check so the path under test runs: a compressor that compresses (ratio 4:1, -20 dB),
// fLAME's box over the whole display (its AMP outputs, a CV, are what the check reads)
static void nanSetup(const std::string &slug, engine::Module *m) {
	if (slug == "baR" || slug == "mINIBar") {
		m->params[0].setValue(-20.0f);
		m->params[1].setValue(4.0f);
	}
	if (slug == "fLAME") {
		json_t *j = m->dataToJson();
		json_object_set_new(j, "xBox", json_real(0.0));
		json_object_set_new(j, "yBox", json_real(0.0));
		json_object_set_new(j, "wBox", json_real(10000.0));
		json_object_set_new(j, "hBox", json_real(10000.0));
		m->dataFromJson(j);
		json_decref(j);
	}
}

struct Runner {
	engine::Module *m;
	std::vector<int> ins;
	int out;
	double phase = 0.0;
	bool nan = false;
	float bad = NAN;   // the value injected once: NaN, then inf
	int chans = 1;     // the input cables' channels (CPU_CHANNELS), the same sine on each

	float step() {
		const float x = nan ? bad : (float)(5.0 * std::sin(phase));
		nan = false;
		phase += 2.0 * M_PI * 1000.0 / kRate;
		if (phase > 2.0 * M_PI)
			phase -= 2.0 * M_PI;
		for (int i : ins) {
			m->inputs[i].channels = chans;
			for (int c = 0; c < chans; c++)
				m->inputs[i].setVoltage(x, c);
		}
		engine::Module::ProcessArgs args;
		args.sampleRate = kRate;
		args.sampleTime = 1.f / kRate;
		args.frame = frame++;
		m->process(args);
		return m->outputs[out].getVoltage(0);
	}
	std::vector<float> run(int n) {
		std::vector<float> y(n);
		for (int i = 0; i < n; i++)
			y[i] = step();
		return y;
	}
};

static double maxD3(const std::vector<float> &y, size_t from, size_t to) {
	double m = 0.0;
	for (size_t i = std::max<size_t>(from, 3); i < to && i < y.size(); i++)
		m = std::max(m, std::fabs((double)y[i] - 3.0 * y[i - 1] + 3.0 * y[i - 2] - y[i - 3]));
	return m;
}

// the complex amplitude of the f0 Hz tone in y (y's length a whole number of seconds)
static std::complex<double> toneAt(const std::vector<float> &y, int f0) {
	const int n = (int)y.size();
	const double w = 2.0 * M_PI * (double)f0 / kRate;
	std::complex<double> s = 0.0;
	for (int i = 0; i < n; i++)
		s += (double)y[i] * std::polar(1.0, -w * i);
	return s;
}

// The power that is not a harmonic of f0 (Hz, an integer: with 1 s at 48 kHz every harmonic and every alias falls
// on a bin), in dB under the total: what a non-linearity folded back.
static double aliasDb(const std::vector<float> &y, int f0) {
	const int n = (int)y.size();
	double mean = 0.0, total = 0.0, harm = 0.0;
	for (float v : y)
		mean += v;
	mean /= n;
	for (float v : y)
		total += (v - mean) * (v - mean);
	for (int k = 1; (int64_t)k * f0 < n / 2; k++) {
		const double w = 2.0 * M_PI * (double)k * f0 / n;
		double re = 0.0, im = 0.0;
		for (int i = 0; i < n; i++) {
			re += (y[i] - mean) * std::cos(w * i);
			im -= (y[i] - mean) * std::sin(w * i);
		}
		harm += 2.0 * (re * re + im * im) / n;
	}
	return 10.0 * std::log10(std::max(1e-30, total - harm) / std::max(1e-30, total));
}

// A module with a sine of f0 Hz at `volts` on input `in`, params set, CV inputs given a sine each; output `out`
static std::vector<float> runSine(engine::Module *m, int in, int out, int f0, float volts, int n,
                                  const std::vector<std::pair<int, float>> &params,
                                  const std::vector<std::pair<int, float>> &cvs = {}, int cvHz = 0, int chans = 1) {
	for (auto &p : params)
		m->params[p.first].setValue(p.second);
	m->inputs[in].channels = chans;
	for (auto &c : cvs)
		m->inputs[c.first].channels = 1;
	std::vector<float> y;
	for (int i = 0; i < 48000 + n; i++) {
		for (int c = 0; c < chans; c++)
			m->inputs[in].setVoltage(volts * (float)std::sin(2.0 * M_PI * f0 * (double)i / kRate), c);
		for (auto &c : cvs)
			m->inputs[c.first].setVoltage(c.second * (float)std::sin(2.0 * M_PI * cvHz * (double)i / kRate));
		engine::Module::ProcessArgs args;
		args.sampleRate = kRate;
		args.sampleTime = 1.f / kRate;
		args.frame = frame++;
		m->process(args);
		if (i >= 48000)
			y.push_back(m->outputs[out].getVoltage(0));
	}
	return y;
}

static engine::Module *fresh(plugin::Model *model);
static void drop(engine::Module *m);

static int soundChecks(plugin::Plugin *bidoo) {
	int flagged = 0;
	auto model = [&](const char *slug) -> plugin::Model * {
		for (plugin::Model *md : bidoo->models)
			if (md->slug == slug)
				return md;
		return nullptr;
	};
	if (plugin::Model *md = model("BAFIS")) {
		// band 4 (above 5 kHz, where the sine is), each fold type at full drive (GAIN 10), a 7919 Hz sine at 5 V;
		// on one channel, and on four (the SIMD path, its own shaper)
		const char *names[] = {"tanh", "sin", "clip"};
		for (int chans : {1, 4})
			for (int type = 0; type < 3; type++) {
				engine::Module *m = fresh(md);
				std::vector<std::pair<int, float>> p = {{7 + 3, 10.f}, {11 + 3, (float)type}};
				const double db = aliasDb(runSine(m, 0, 0, 7919, 5.f, 48000, p, {}, 0, chans), 7919);
				// sin(10 x) folded at -17 dB through 2x (F-1065): it must stay under -60 dB
				const bool bad = type == 1 && db > -60.0;
				std::printf("BAFIS     %s fold, drive 10, %d channel%s: aliases %.1f dB%s\n", names[type], chans, chans > 1 ? "s" : "",
				            db, bad ? "  ALIASES" : "");
				if (bad)
					flagged++;
				drop(m);
			}
		// F-1234: a shaper reset (module start, a channel coming in, a switch to sin) must not click. A sin band
		// (band 4, drive 10) and the 7919 Hz sine at 12 V, the events away from its zero crossings: the first 4x sample
		// after a reset is about 1e-4 of the input through the empty halfbands, past ADAA's 2e-3 midpoint only with a hot
		// input at high drive, and the reset left F0 = 0 for -cos, whose F(0) is -1 (about -cos(u)/u). The peak of the
		// 512 samples after the reset (on a switch, after the 2.5 ms duck down) against the still signal's
		struct Ev {
			const char *name;
			int chA, chB, typeA, watch;   // channels before and after, band 4's type before (then sin), channel watched
		};
		const Ev evs[] = {{"start, 1 channel", 1, 1, 1, 0}, {"start, 4 channels", 4, 4, 1, 3},
		                  {"channel 2 in", 1, 2, 1, 1},     {"channel 3 in", 2, 3, 1, 2},
		                  {"channel 6 in", 5, 6, 1, 5},     {"tanh to sin, 1 channel", 1, 1, 0, 0},
		                  {"tanh to sin, 4 channels", 4, 4, 0, 3}};
		for (const Ev &e : evs) {
			engine::Module *m = fresh(md);
			const bool start = e.chA == e.chB && e.typeA == 1;
			const int at = start ? 0 : 24000;
			const int from = at + (e.chA == e.chB && !start ? 120 : 0);   // the duck down before a switch
			m->params[7 + 3].setValue(10.f);
			m->params[11 + 3].setValue((float)e.typeA);
			double after = 0.0, still = 0.0;
			for (int i = 0; i < 72000; i++) {
				if (i == at) {
					m->params[11 + 3].setValue(1.f);
				}
				const int chans = i < at ? e.chA : e.chB;
				m->inputs[0].channels = chans;
				for (int c = 0; c < chans; c++)
					m->inputs[0].setVoltage(12.f * (float)std::sin(2.0 * M_PI * 7919 * (double)(i + 11) / kRate), c);
				engine::Module::ProcessArgs args;
				args.sampleRate = kRate;
				args.sampleTime = 1.f / kRate;
				args.frame = frame++;
				m->process(args);
				const double y = std::fabs(m->outputs[0].getVoltage(e.watch));
				if (i >= from && i < from + 512)
					after = std::max(after, y);
				if (i >= 48000)
					still = std::max(still, y);
			}
			// the folder's full scale (1 at norm 1) is 5 V out: the reset's spike pinned the soft limit (10 V), while
			// the 12 V sine cut in through band 4's filters peaks at 1.6 V (0.8 V still). On a switch the duck is at 0
			// on the reset's sample and hides the spike: checked all the same
			const bool bad = after > 5.0;
			std::printf("BAFIS     sin, drive 10, 12 V, %s: peak %.2f V after, %.2f V still%s\n", e.name, after, still,
			            bad ? "  CLICK" : "");
			if (bad)
				flagged++;
			drop(m);
		}
	}
	if (plugin::Model *md = model("FILTRE")) {
		// TYPE 4 Ladder 24, 58 Phaser; CUTOFF 0.9 (10.5 kHz); DRIVE full; RES 0.3
		const std::pair<int, const char *> types[] = {{4, "Ladder 24"}, {58, "Phaser"}};
		for (auto &t : types) {
			engine::Module *m = fresh(md);
			std::vector<std::pair<int, float>> p = {{0, (float)t.first}, {1, 0.9f}, {2, 0.3f}, {3, 1.f}};
			const double db = aliasDb(runSine(m, 0, 0, 7919, 5.f, 48000, p), 7919);
			const bool bad = db > kFiltreAliasDb;
			std::printf("FILTRE    %s, drive full: aliases %.1f dB%s\n", t.second, db, bad ? "  ALIASES" : "");
			if (bad)
				flagged++;
			drop(m);
		}
		// MIX below 100 %: the dry must come out in time with the filtered signal, or the mix combs. Ladder 24
		// (res 0, cutoff 20 kHz) and Phaser (res 0, morph 0, cutoff 1262 Hz), small signal: the phase of
		// wet (MIX 1) against dry (MIX 0) at 3001 Hz must be the filter's own, the TPT stages' prewarped
		// phase at the rate they run at, 1x or 2x (Ladder: 4 one-poles; Phaser: (1 + 6 allpasses) / 2). A dry
		// two samples early or late is 45 degrees off at 3 kHz.
		{
			const double f = 3001.0;
			const std::pair<int, double> cases[] = {{4, 20000.0}, {58, 20.0 * std::pow(1000.0, 0.6)}};
			for (auto &cs : cases) {
				const bool ladder = cs.first == 4;
				std::complex<double> h[2];
				for (int k = 0; k < 2; k++) {
					engine::Module *m = fresh(md);
					std::vector<std::pair<int, float>> p = {{0, (float)cs.first}, {1, ladder ? 1.f : 0.6f}, {2, 0.f}, {3, 0.f}, {4, 0.f}, {5, k == 0 ? 1.f : 0.f}};
					h[k] = toneAt(runSine(m, 0, 0, (int)f, 0.5f, 48000, p), (int)f);
					drop(m);
				}
				double err = 1e9;
				for (double fs : {(double)kRate, 2.0 * kRate}) {
					const double om = std::tan(M_PI * f / fs), gc = std::tan(M_PI * cs.second / fs);
					const std::complex<double> want = ladder ? std::polar(1.0, -4.0 * std::atan(om / gc))
					                                         : 0.5 * (1.0 + std::polar(1.0, -12.0 * std::atan(om / gc)));
					err = std::min(err, std::abs(std::arg((h[0] / h[1]) / want)) * 180.0 / M_PI);
				}
				const bool bad = err > 3.0;
				std::printf("FILTRE    %s, wet against dry at 3 kHz: %.1f deg off the filter's own phase%s\n", ladder ? "Ladder 24" : "Phaser", err,
				            bad ? "  COMBS" : "");
				if (bad)
					flagged++;
			}
		}
		// DRIVE crossing 0 (a 0.2 V CV at 3 Hz around DRIVE 0, Ladder 24, a 200 Hz sine at 2 V): the drive
		// must come in without a step. Its largest second difference against the same with DRIVE held at 0.
		{
			double peak[2];
			for (int k = 0; k < 2; k++) {
				engine::Module *m = fresh(md);
				std::vector<std::pair<int, float>> p = {{0, 4.f}, {1, 0.6f}, {2, 0.3f}, {3, 0.f}, {5, 1.f}, {9, 1.f}};
				std::vector<float> y = k == 0 ? runSine(m, 0, 0, 200, 2.f, 48000, p, {{5, 0.2f}}, 3) : runSine(m, 0, 0, 200, 2.f, 48000, p);
				peak[k] = 0.0;
				for (size_t i = 2; i < y.size(); i++)
					peak[k] = std::max(peak[k], (double)std::fabs(y[i] - 2.f * y[i - 1] + y[i - 2]));
				drop(m);
			}
			const double ratio = peak[0] / std::max(1e-12, peak[1]);
			const bool bad = ratio > 1.5;
			std::printf("FILTRE    DRIVE crossing 0: second difference %.2f x the steady one%s\n", ratio, bad ? "  CLICKS" : "");
			if (bad)
				flagged++;
		}
		// audio FM: CUTOFF CV a 2 V sine at 997 Hz, Low 24 (TYPE 3), RES 0.5; set up every 16 samples (rate 0)
		// against every sample (rate 2)
		std::vector<float> y[2];
		for (int k = 0; k < 2; k++) {
			engine::Module *m = fresh(md);
			json_t *j = json_object();
			json_object_set_new(j, "rate", json_integer(k == 0 ? 0 : 2));
			m->dataFromJson(j);
			json_decref(j);
			std::vector<std::pair<int, float>> p = {{0, 3.f}, {1, 0.6f}, {2, 0.5f}};
			y[k] = runSine(m, 0, 0, 1000, 5.f, 48000, p, {{3, 2.f}}, 997);
			drop(m);
		}
		double d = 0.0, e = 0.0;
		for (size_t i = 0; i < y[0].size(); i++) {
			d += (double)(y[0][i] - y[1][i]) * (y[0][i] - y[1][i]);
			e += (double)y[1][i] * y[1][i];
		}
		const double db = 10.0 * std::log10(std::max(1e-30, d) / std::max(1e-30, e));
		std::printf("FILTRE    audio FM on CUTOFF, every 16 samples against every sample: %.1f dB apart%s\n", db,
		            db > -60.0 ? "  STEPPED" : "");
		if (db > -60.0)
			flagged++;
	}
	return flagged;
}

static engine::Module *fresh(plugin::Model *model) {
	engine::Module *m = model->createModule();
	APP->engine->addModule(m);
	for (engine::Output &o : m->outputs)
		o.channels = 1;
	return m;
}

static void drop(engine::Module *m) {
	APP->engine->removeModule(m);
	delete m;
}

int main(int argc, char **argv) {
	if (argc < 2) {
		std::printf("usage: knob_zipper <user folder> [model slug ...]\n");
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
	APP->engine->setSampleRate(kRate);
	plugin::Plugin *bidoo = plugin::getPlugin("Bidoo");
	if (!bidoo) {
		std::printf("Bidoo not loaded from %s\n", argv[1]);
		return 2;
	}
	std::set<std::string> only;
	for (int i = 2; i < argc; i++)
		only.insert(argv[i]);
	const double threshold = std::getenv("ZIPPER_DB") ? std::atof(std::getenv("ZIPPER_DB")) : 10.0;
	int flagged = 0;
	if (std::getenv("SOUND")) {
		flagged = soundChecks(bidoo);
		std::printf("%d flagged\n", flagged);
		return flagged ? 1 : 0;
	}
	for (plugin::Model *model : bidoo->models) {
		if (std::getenv("DUMP")) {
			// the module's ports and knobs (ids, names, ranges), to write a generator's entry
			if (!only.empty() && !only.count(model->slug))
				continue;
			engine::Module *m = fresh(model);
			std::printf("== %s\n", model->slug.c_str());
			for (size_t i = 0; i < m->inputs.size(); i++)
				std::printf("  in  %2d %s\n", (int)i, m->inputInfos[i] ? m->inputInfos[i]->getName().c_str() : "");
			for (size_t i = 0; i < m->outputs.size(); i++)
				std::printf("  out %2d %s\n", (int)i, m->outputInfos[i] ? m->outputInfos[i]->getName().c_str() : "");
			for (size_t i = 0; i < m->params.size(); i++) {
				engine::ParamQuantity *q = m->paramQuantities[i];
				if (q)
					std::printf("  par %2d %-36s %g..%g def %g%s\n", (int)i, q->getLabel().c_str(), q->getMinValue(),
					            q->getMaxValue(), q->getDefaultValue(), q->snapEnabled ? " snap" : "");
			}
			drop(m);
			continue;
		}
		auto fx = kEffects.find(model->slug);
		if (fx == kEffects.end() || (!only.empty() && !only.count(model->slug)))
			continue;
		const char *slug = model->slug.c_str();
		// one NaN (then one inf) sample: finite after, and back to the level it had before (a CV output clamped
		// to a rail counts as stuck too)
		for (float badValue : {NAN, INFINITY}) {
			engine::Module *m = fresh(model);
			Runner r{m, fx->second.first, fx->second.second};
			r.bad = badValue;
			nanSetup(model->slug, m);
			auto before = r.run(24000);
			double pre = 0.0;
			for (size_t i = 12000; i < before.size(); i++)
				pre = std::max(pre, (double)std::fabs(before[i]));
			r.nan = true;
			auto y = r.run(48000);
			// the NaN sample itself may pass a dry path once; what counts is what is left after 0.25 s
			int bad = 0, badLate = 0;
			double tail = 0.0;
			for (size_t i = 0; i < y.size(); i++) {
				const bool ok = std::isfinite(y[i]);
				bad += !ok;
				if (i >= 36000) {
					badLate += !ok;
					if (ok)
						tail = std::max(tail, (double)std::fabs(y[i]));
				}
			}
			const bool stuck = badLate > 0 || tail < 0.01 || (pre > 0.01 && (tail > 2.0 * pre || tail < 0.5 * pre));
			std::printf("%-9s %s in: %d non-finite samples, %d in the last 0.25 s, its peak %.2f V (%.2f V before)%s\n", slug,
			            std::isnan(badValue) ? "NaN" : "inf", bad, badLate, tail, pre, stuck ? "  STUCK" : "");
			if (stuck)
				flagged++;
			drop(m);
		}
		if (std::getenv("CPU")) {
			// ns a sample at the defaults with the sine in, the best of 7 runs of 1 s (compare two builds run alternately)
			// CPU_SET="id:value,id:value" sets those params first (a filter type, a drive)
			engine::Module *m = fresh(model);
			if (const char *set = std::getenv("CPU_SET")) {
				int id = 0, n = 0;
				float v = 0.f;
				for (const char *s = set; std::sscanf(s, "%d:%f%n", &id, &v, &n) == 2;) {
					m->params[id].setValue(v);
					s += n;
					if (*s != ',')
						break;
					s++;
				}
			}
			Runner r{m, fx->second.first, fx->second.second};
			if (const char *c = std::getenv("CPU_CHANNELS"))
				r.chans = std::clamp(std::atoi(c), 1, 16);
			r.run(48000);
			double best = 1e30;
			for (int k = 0; k < 7; k++) {
				const auto t0 = std::chrono::steady_clock::now();
				r.run(48000);
				const double ns = std::chrono::duration<double, std::nano>(std::chrono::steady_clock::now() - t0).count() / 48000.0;
				best = std::min(best, ns);
			}
			std::printf("%-9s CPU %.1f ns a sample\n", slug, best);
			drop(m);
			continue;
		}
		if (std::getenv("NAN_ONLY"))
			continue;
		engine::Module *probe = fresh(model);
		const size_t nParams = probe->params.size();
		drop(probe);
		for (size_t p = 0; p < nParams; p++) {
			engine::Module *m = fresh(model);
			engine::ParamQuantity *q = m->paramQuantities[p];
			if (!q || q->snapEnabled || q->getMaxValue() <= q->getMinValue()) {
				drop(m);
				continue;
			}
			Runner r{m, fx->second.first, fx->second.second};
			const float lo = q->getMinValue(), hi = q->getMaxValue(), d = q->getDefaultValue();
			// a drag over a quarter of the range, in 6 frames of the UI (100 ms), towards the side with room
			const float to = d + 0.25f * (hi - lo) <= hi ? d + 0.25f * (hi - lo) : d - 0.25f * (hi - lo);
			std::vector<float> y = r.run(24000);   // 0.5 s settling
			const size_t still0 = y.size();
			auto a = r.run(9600);                  // 0.2 s still
			y.insert(y.end(), a.begin(), a.end());
			const size_t move0 = y.size();
			const int frames = 6, per = 800;
			for (int f = 1; f <= frames; f++) {
				m->params[p].setValue(d + (to - d) * (float)f / frames);
				auto b = r.run(per);
				y.insert(y.end(), b.begin(), b.end());
			}
			const size_t move1 = y.size();
			auto c = r.run(9600);                  // 0.2 s still at the new value
			y.insert(y.end(), c.begin(), c.end());
			const double still = std::max(maxD3(y, still0, move0), maxD3(y, move1 + 960, y.size()));
			const double moving = maxD3(y, move0, move1 + 960);
			const double db = 20.0 * std::log10(std::max(moving, 1e-9) / std::max(still, 1e-9));
			const bool silent = still < 1e-6 && moving < 1e-6;
			if (db > threshold && !silent) {
				flagged++;
				std::printf("%-9s %-40s %.3g -> %.3g: third difference %+.1f dB over the still signal\n", slug,
				            q->getLabel().c_str(), d, to, db);
			}
			else if (std::getenv("ZIPPER_ALL"))
				std::printf("%-9s %-40s %+.1f dB%s\n", slug, q->getLabel().c_str(), db, silent ? " (silent)" : "");
			drop(m);
		}
	}
	std::printf("%d flagged\n", flagged);
	std::fflush(stdout);
	std::_Exit(0);
}
