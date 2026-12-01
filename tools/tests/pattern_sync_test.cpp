// HUITRE and SAISON driving the sequencers, in Rack's engine without a window (F-105): a pattern change sent on a clock
// is taken on that clock. Each cable carries its voltage to the next frame, as in Rack (cables step, then modules), and
// the clock reaches the controller's MEASURE and the sequencer's clock on the same frame, as from one clock module.
//
// For each sequencer, at 44.1, 48 and 96 kHz and three clock periods, the controller is asked for another pattern
// before clock k and sends it on clock k (its MEASURE), for several k:
//   zOu MAi, enCORE   the change waits for the pattern's end: on the first clock where the new pattern plays, it plays
//                     its first step, and a change sent on that clock is taken on it (S(S(k)) = S(k));
//                     no frame between that clock and the step shows the old pattern's first step
//   dTrOY, bordL      at once: the step clock k takes is the new pattern's next step (3 steps against 8)
//   rATEAU            at once (the cycle restarts): the new pattern's start count plays on clock k
//   rEgIStRE          a part cued by PART + GO starts at a loop end: S(S(k)) = S(k)
//   PILOT             a GO TOP trigger on clock k goes to the top scene sent on clock k
// and the controller's lights: the waiting slot red only, then green only once sent.
//
// Build and run: python tools/tests/pattern_sync_test.py (after make dist).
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
#include <cstdio>
#include <cstdlib>
#include <cmath>
#include <string>
#include <vector>
#include <functional>

using namespace rack;

#include "../../src/PatternSync.hpp"   // kPatternLead
static int failures = 0, checks = 0;
static std::string presetDir;

#define CHECK(cond, ...) do { checks++; if (!(cond)) { failures++; std::printf("FAIL "); std::printf(__VA_ARGS__); std::printf("\n"); std::fflush(stdout); } } while (0)

static plugin::Model *model(const char *slug) {
	plugin::Plugin *p = plugin::getPlugin("Bidoo");
	for (plugin::Model *m : p->models)
		if (m->slug == slug)
			return m;
	std::printf("no model %s\n", slug);
	std::_Exit(2);
}

static int findInput(engine::Module *m, const std::string &name) {
	for (size_t i = 0; i < m->inputInfos.size(); i++)
		if (m->inputInfos[i]->name.rfind(name, 0) == 0)
			return (int)i;
	std::printf("no input '%s'\n", name.c_str());
	std::_Exit(2);
}
static int findOutput(engine::Module *m, const std::string &name) {
	for (size_t i = 0; i < m->outputInfos.size(); i++)
		if (m->outputInfos[i]->name == name)
			return (int)i;
	std::printf("no output '%s'\n", name.c_str());
	std::_Exit(2);
}
static int findParam(engine::Module *m, const std::string &name) {
	for (size_t i = 0; i < m->paramQuantities.size(); i++)
		if (m->paramQuantities[i] && m->paramQuantities[i]->name == name)
			return (int)i;
	std::printf("no param '%s'\n", name.c_str());
	std::_Exit(2);
}

static json_t *presetData(const std::string &file) {
	json_error_t err;
	json_t *root = json_load_file((presetDir + "/" + file).c_str(), 0, &err);
	if (!root) {
		std::printf("no preset %s\n", file.c_str());
		std::_Exit(2);
	}
	json_t *d = json_incref(json_object_get(root, "data"));
	json_decref(root);
	return d;
}

// A patch of modules and cables stepped as Rack's engine steps it.
struct Rig {
	struct Cable { engine::Module *out; int o; engine::Module *in; int i; };
	std::vector<engine::Module *> mods;
	std::vector<Cable> cables;
	float sr;
	int64_t frame = 0;

	explicit Rig(float sampleRate) : sr(sampleRate) {
		APP->engine->setSampleRate(sampleRate);
	}
	~Rig() {
		for (engine::Module *m : mods) {
			APP->engine->removeModule(m);
			delete m;
		}
	}
	engine::Module *add(const char *slug) {
		engine::Module *m = model(slug)->createModule();
		APP->engine->addModule(m);
		for (engine::Output &o : m->outputs)
			o.channels = 1;
		mods.push_back(m);
		return m;
	}
	void connect(engine::Module *out, int o, engine::Module *in, int i) {
		cables.push_back({out, o, in, i});
		in->inputs[i].channels = 1;
	}
	// one frame: the cables carry what the modules wrote last frame, then every module runs
	void step() {
		for (Cable &c : cables)
			c.in->inputs[c.i].setVoltage(c.out->outputs[c.o].getVoltage());
		engine::Module::ProcessArgs args;
		args.sampleRate = sr;
		args.sampleTime = 1.f / sr;
		args.frame = frame++;
		for (engine::Module *m : mods)
			m->process(args);
	}
};

// HUITRE or SAISON, its slot n sending the pattern CV `cv(n)`
struct Controller {
	engine::Module *m;
	int measure, patternOut, nSlots;
	Controller(Rig &rig, const char *slug, std::function<float(int)> cv) {
		m = rig.add(slug);
		nSlots = std::string(slug) == "SAISON" ? 16 : 8;
		measure = findInput(m, "Measure");
		patternOut = findOutput(m, "Pattern CV (0.625 V per pattern)");   // HUITRE and SAISON: one module (PatternLauncher.hpp)
		for (int n = 0; n < nSlots; n++)
			m->params[findParam(m, "Pattern " + std::to_string(n + 1) + " CV")].setValue(cv(n));
		m->inputs[measure].channels = 1;
	}
	int button(int n) { return findParam(m, "Select Pattern " + std::to_string(n + 1)); }
	int gateOut(int n) { return findOutput(m, "Pattern " + std::to_string(n + 1) + " trigger (or gate)"); }
	float red(int n) { return m->lights[n * 3].getBrightness(); }
	float green(int n) { return m->lights[n * 3 + 1].getBrightness(); }
};

// The clock: one edge every `period` frames, high for half of it (at most 1 ms), its first edge at frame `first`.
struct Clock {
	int period, width, first;
	Clock(int p, float sr, int f = 64) : period(p), width(std::max(1, std::min(p / 2, (int)(sr / 1000.f)))), first(f) {}
	float at(int64_t frame) const { return frame >= first && (frame - first) % period < width ? 10.f : 0.f; }
	int64_t edge(int k) const { return first + (int64_t)k * period; }   // the frame clock k reaches the modules
};

// One run: the controller asked for slot `to` half a clock before clock k, sending it on clock k; `probe` called on
// every frame with the clock index of the last edge (frames before the first clock: -1).
struct Run {
	float sr;
	int period, k, to;
	const char *controller;
	int clocks;
};

static const char *ctl(int i) { return i ? "SAISON" : "HUITre"; }

// Runs `clocks` clocks; the sequencer clocked through `clockIn`, the controller's MEASURE pulsed on clock k only.
template <typename Setup, typename Probe>
static void runRig(const Run &r, Setup setup, Probe probe) {
	Rig rig(r.sr);
	Controller c(rig, r.controller, [](int n) { return 0.625f * n + 0.3f; });
	engine::Module *seq = nullptr;
	int clockIn = -1;
	setup(rig, c, seq, clockIn);
	Clock clock(r.period, r.sr);
	const int button = c.button(r.to);
	const int64_t press = clock.edge(r.k) - r.period / 2;
	const int64_t end = clock.edge(r.clocks);
	int last = -1;
	for (int64_t f = 0; f < end; f++) {
		const float v = clock.at(f);
		if (clockIn >= 0)
			seq->inputs[clockIn].setVoltage(v);
		c.m->inputs[c.measure].setVoltage(f >= clock.edge(r.k) && f < clock.edge(r.k) + clock.width ? 10.f : 0.f);
		c.m->params[button].setValue(f >= press && f < press + 64 ? 1.f : 0.f);
		if (f >= clock.first && (f - clock.first) % clock.period == 0)
			last = (int)((f - clock.first) / clock.period);
		rig.step();
		probe(rig, c, seq, f, last, clock);
	}
}

// ---- zOu MAi, enCORE: track 1 of pattern p plays V/O p - 2 + step / 12; every track `steps` steps long ----

static void zouPatterns(engine::Module *seq, int steps) {
	json_t *root = seq->dataToJson();
	// half a step: enCORE saves its times in steps, zOu MAi in ticks
	const json_int_t tps = json_integer_value(json_object_get(root, "ticksPerStep"));
	for (int p = 0; p < 4; p++) {
		json_t *patternJ = json_object();
		for (int t = 0; t < 8; t++) {
			json_t *trackJ = json_object();
			json_object_set_new(trackJ, "length", json_integer(steps));
			if (t == 0) {
				for (int s = 0; s < steps; s++) {
					json_t *trigJ = json_object();
					json_object_set_new(trigJ, "isActive", json_true());
					json_object_set_new(trigJ, "octave", json_integer(p - 2));
					json_object_set_new(trigJ, "semitones", json_integer(s));
					json_object_set_new(trigJ, "length", tps > 1000 ? json_real(0.5) : json_integer(tps / 2));
					json_object_set_new(trackJ, ("trig" + std::to_string(s)).c_str(), trigJ);
				}
			}
			json_object_set_new(patternJ, ("track" + std::to_string(t)).c_str(), trackJ);
		}
		json_object_set_new(root, ("pattern" + std::to_string(p)).c_str(), patternJ);
	}
	seq->dataFromJson(root);
	json_decref(root);
}

// zOu MAi takes a clock a step (4 steps a pattern), enCORE 32 (its fast clock, 2 steps a pattern: 64 clocks)
static void testZou(const char *slug, const Run &base, int clocksPerStep, int steps) {
	const int patternClocks = clocksPerStep * steps;
	const int clocks = 3 * patternClocks + 4;
	const int period = std::max(base.period / clocksPerStep, 16);   // watched kPatternLead + 3 frames after each clock
	// the clocks the change is sent on: around the first two pattern ends, and a few others
	std::vector<int> ks;
	for (int k = 1; k < clocks - patternClocks - 2; k++)
		if (clocksPerStep == 1 || std::abs(k % patternClocks - patternClocks / 2) > patternClocks / 2 - 3 || k % 13 == 0)
			ks.push_back(k);
	// S(k): the first clock where the new pattern (2) plays, and the step it plays there
	std::vector<int> S(clocks, -1), firstStep(clocks, -1);
	std::vector<bool> tried(clocks, false);
	bool glitch = false, ran = false;
	for (int k : ks) {
		Run r = base;
		r.k = k;
		r.to = 2;
		r.period = period;
		r.clocks = clocks;
		tried[k] = true;
		int voOut = -1;
		// what each clock's first frames play: (pattern, step)
		std::vector<std::vector<std::pair<int, int>>> early(clocks);
		runRig(r, [&](Rig &rig, Controller &c, engine::Module *&seq, int &clockIn) {
			seq = rig.add(slug);
			zouPatterns(seq, steps);
			clockIn = findInput(seq, "Clock");
			seq->inputs[clockIn].channels = 1;
			rig.connect(c.m, c.patternOut, seq, findInput(seq, "Pattern"));
			voOut = findOutput(seq, "Track 1 V/Oct");
		}, [&](Rig &rig, Controller &c, engine::Module *seq, int64_t f, int last, const Clock &clock) {
			if (f == 2)
				seq->params[findParam(seq, "Run")].setValue(1.f);
			if (f == 40)
				seq->params[findParam(seq, "Run")].setValue(0.f);
			if (last < 0)
				return;
			const int64_t at = f - clock.edge(last);
			const double vo = seq->outputs[voOut].getVoltage();
			if (std::getenv("PS_DEBUG") && at == kPatternLead + 3 && k == ks[0])
				std::printf("  %s clock %d V/O %g\n", slug, last, vo);
			const int pat = (int)std::floor(vo + 2.0 + 1e-3);
			const int st = (int)std::lround((vo + 2.0 - pat) * 12.0);
			if (at <= kPatternLead + 3)
				early[last].push_back({pat, st});
			if (at == kPatternLead + 3) {
				ran = ran || st != 0;   // the head moved
				if (pat == 2 && S[k] < 0) {
					S[k] = last;
					firstStep[k] = st;
				}
			}
		});
		// on the clock the new pattern starts: the old pattern's step (its last), then the new pattern's first, nothing else
		if (S[k] >= 0)
			for (auto ps : early[S[k]])
				glitch = glitch || !((ps.first == 0 && ps.second == steps - 1) || (ps.first == 2 && ps.second == 0));
	}
	CHECK(ran, "%s %s %.0f Hz period %d: no step played", slug, base.controller, base.sr, period);
	int onEnd = 0;
	for (int k : ks) {
		CHECK(S[k] >= k, "%s %s %.0f Hz period %d: change sent on clock %d taken on clock %d", slug, base.controller, base.sr, period, k, S[k]);
		CHECK(firstStep[k] == 0, "%s %s %.0f Hz period %d: the new pattern starts on step %d", slug, base.controller, base.sr, period, firstStep[k]);
		if (S[k] >= 0 && tried[S[k]]) {
			onEnd++;
			CHECK(S[S[k]] == S[k], "%s %s %.0f Hz period %d: a change sent on clock %d (a pattern end) waits until clock %d", slug, base.controller, base.sr, period, S[k], S[S[k]]);
		}
	}
	CHECK(onEnd > 0, "%s %s %.0f Hz period %d: no change sent on a pattern end", slug, base.controller, base.sr, period);
	CHECK(!glitch, "%s %s %.0f Hz period %d: something else than the old step or the new pattern's first step played on the change", slug, base.controller, base.sr, period);
}

// ---- dTrOY, bordL: pattern 0 has 3 steps, pattern 2 has 8; the step a clock takes, from the stage outputs ----

static void testMetro(const char *slug, const Run &base) {
	for (int k = 3; k < 9; k++) {
		Run r = base;
		r.k = k;
		r.to = 2;
		r.clocks = k + 2;
		std::vector<int> fired(r.clocks, -1);
		int stageOut[8];
		runRig(r, [&](Rig &rig, Controller &c, engine::Module *&seq, int &clockIn) {
			seq = rig.add(slug);
			json_t *root = seq->dataToJson();
			json_t *pats = json_object_get(root, "patterns");
			for (int p : {0, 2}) {
				json_t *pJ = json_array_get(pats, p);
				json_object_set_new(pJ, "numSteps", json_integer(p == 0 ? 3 : 8));
				json_object_set_new(pJ, "playMode", json_integer(0));
			}
			json_object_set_new(root, "running", json_true());
			seq->dataFromJson(root);
			json_decref(root);
			seq->params[findParam(seq, "Steps (or pulses in pulse count mode)")].setValue(3.f);   // pattern 0's, on the panel
			clockIn = findInput(seq, "External clock");
			seq->inputs[clockIn].channels = 1;
			rig.connect(c.m, c.patternOut, seq, findInput(seq, "Played pattern"));
			for (int i = 0; i < 8; i++)
				stageOut[i] = findOutput(seq, "Stage " + std::to_string(i + 1));
		}, [&](Rig &rig, Controller &c, engine::Module *seq, int64_t f, int last, const Clock &clock) {
			if (last < 0 || f - clock.edge(last) != kPatternLead + 3)
				return;
			for (int i = 0; i < 8; i++)
				if (seq->outputs[stageOut[i]].getVoltage() > 5.f)
					fired[last] = i;
		});
		// clock k (the change) and the next take pattern 2's steps on from where pattern 0 was
		CHECK(fired[k - 1] >= 0 && fired[k - 1] < 3, "%s %s %.0f Hz period %d: clock %d played stage %d", slug, base.controller, base.sr, base.period, k - 1, fired[k - 1] + 1);
		CHECK(fired[k] == fired[k - 1] + 1, "%s %s %.0f Hz period %d: change on clock %d: stage %d after stage %d (the old pattern's)", slug, base.controller, base.sr, base.period, k, fired[k] + 1, fired[k - 1] + 1);
		CHECK(fired[k + 1] == fired[k] + 1, "%s %s %.0f Hz period %d: clock %d after the change: stage %d", slug, base.controller, base.sr, base.period, k + 1, fired[k + 1] + 1);
	}
}

// ---- rATEAU: pattern 0 silent, pattern 2 the clock divider preset (fires on the start count) ----

static void testRateau(const Run &base) {
	json_t *preset = presetData("RATEAU/07_Clock divider.vcvm");
	for (int k = 2; k < 7; k++) {
		Run r = base;
		r.k = k;
		r.to = 2;
		r.clocks = k + 2;
		int64_t firstGate = -1;
		std::vector<int> gates;
		runRig(r, [&](Rig &rig, Controller &c, engine::Module *&seq, int &clockIn) {
			seq = rig.add("RATEAU");
			json_t *root = json_deep_copy(preset);
			json_t *banks = json_object_get(root, "riotBanks");
			json_t *empty = seq->dataToJson();
			json_array_set(banks, 2, json_array_get(banks, 0));
			json_array_set(banks, 0, json_array_get(json_object_get(empty, "riotBanks"), 0));
			json_decref(empty);
			seq->dataFromJson(root);
			json_decref(root);
			clockIn = findInput(seq, "Clock");
			seq->inputs[clockIn].channels = 1;
			rig.connect(c.m, c.patternOut, seq, findInput(seq, "Pattern"));
			for (int i = 0; i < 8; i++)
				gates.push_back(findOutput(seq, std::string("Output ") + (i < 4 ? "A" : "B") + std::to_string(i % 4 + 1)));
		}, [&](Rig &rig, Controller &c, engine::Module *seq, int64_t f, int last, const Clock &clock) {
			if (firstGate >= 0)
				return;
			for (int g : gates)
				if (seq->outputs[g].getVoltage() > 5.f)
					firstGate = f;
		});
		Clock clock(r.period, r.sr);
		CHECK(firstGate >= clock.edge(k) && firstGate <= clock.edge(k) + kPatternLead + 2,
			"rATEAU %s %.0f Hz period %d: pattern sent on clock %d: its start count plays %lld frames after it", base.controller, base.sr, base.period, k, (long long)(firstGate - clock.edge(k)));
	}
	json_decref(preset);
}

// ---- rEgIStRE: the verse and chorus preset; PART from the controller (0.1 V a part), GO from the slot's gate out ----

static void testRegistre(const Run &base) {
	json_t *preset = presetData("REGISTRE/07_Verse and chorus.vcvm");
	// its loops end every 64 clocks: cues around the first two ends, and a few others
	const int clocks = 140;
	const int ks[] = {1, 30, 61, 62, 63, 64, 65, 66, 100, 125, 126, 127, 128};
	std::vector<int> S(clocks, -1);
	std::vector<bool> tried(clocks, false);
	int startPart = -1;
	for (int k : ks) {
		tried[k] = true;
		Run r = base;
		r.clocks = clocks;
		r.period = std::min(base.period, 600);   // 140 clocks: kept short
		r.k = k;
		r.to = 2;
		runRig(r, [&](Rig &rig, Controller &c, engine::Module *&seq, int &clockIn) {
			for (int n = 0; n < c.nSlots; n++)
				c.m->params[findParam(c.m, "Pattern " + std::to_string(n + 1) + " CV")].setValue(0.1f * n + 0.05f);   // slot n: part n
			seq = rig.add("REGISTRE");
			seq->dataFromJson(preset);
			clockIn = findInput(seq, "Clock");
			seq->inputs[clockIn].channels = 1;
			rig.connect(c.m, c.patternOut, seq, findInput(seq, "Part"));
			rig.connect(c.m, c.gateOut(2), seq, findInput(seq, "Go"));
		}, [&](Rig &rig, Controller &c, engine::Module *seq, int64_t f, int last, const Clock &clock) {
			if (last < 0 || f - clock.edge(last) != kPatternLead + 3)
				return;
			json_t *d = seq->dataToJson();
			const int part = (int)json_integer_value(json_object_get(d, "playingPart"));
			json_decref(d);
			if (last == 0)
				startPart = part;
			if (part == 2 && S[k] < 0)
				S[k] = last;
		});
	}
	CHECK(startPart != 2, "rEgIStRE: the preset starts on part %d", startPart);
	int taken = 0;
	for (int k : ks) {
		if (k < 2 * 64)
			CHECK(S[k] >= k, "rEgIStRE %s %.0f Hz period %d: cue sent on clock %d started on clock %d", base.controller, base.sr, base.period, k, S[k]);
		if (S[k] < 0)
			continue;
		taken++;
		if (tried[S[k]])
			CHECK(S[S[k]] == S[k], "rEgIStRE %s %.0f Hz period %d: a cue sent on clock %d (a loop end) waits until clock %d", base.controller, base.sr, base.period, S[k], S[S[k]]);
	}
	CHECK(taken > 0, "rEgIStRE %s %.0f Hz period %d: no cue taken", base.controller, base.sr, base.period);
	json_decref(preset);
}

// ---- PILOT: scene s holds every control at s / 16; the bottom scene 9, the top scene from the controller (0, then 5
// sent on clock k), GO TOP on clock k: the controls go from scene 9 straight to scene 5, never through scene 0 ----

static void testPilot(const Run &base) {
	const int k = 3;
	Run r = base;
	r.k = k;
	r.to = 5;
	r.clocks = k + 2;
	int cvOut = -1, goIn = -1;
	float before = NAN;
	std::vector<float> seen;
	runRig(r, [&](Rig &rig, Controller &c, engine::Module *&seq, int &clockIn) {
		seq = rig.add("PILOT");
		json_t *root = seq->dataToJson();
		json_t *banksJ = json_array();
		for (int b = 0; b < 16; b++) {
			json_t *bJ = json_array();
			for (int s = 0; s < 16; s++) {
				json_t *sJ = json_array();
				for (int i = 0; i < 16; i++)
					json_array_append_new(sJ, json_real(s / 16.0));
				json_array_append_new(bJ, sJ);
			}
			json_array_append_new(banksJ, bJ);
		}
		json_object_set_new(root, "banks", banksJ);
		seq->dataFromJson(root);
		json_decref(root);
		seq->params[findParam(seq, "Bottom scene")].setValue(9.f);
		goIn = findInput(seq, "Go to the top scene");
		seq->inputs[goIn].channels = 1;
		rig.connect(c.m, c.patternOut, seq, findInput(seq, "Top scene"));
		cvOut = findOutput(seq, "Control 1");
	}, [&](Rig &rig, Controller &c, engine::Module *seq, int64_t f, int last, const Clock &clock) {
		// GO TOP for the next frame: clock k's pulse only
		seq->inputs[goIn].setVoltage(f + 1 >= clock.edge(k) && f + 1 < clock.edge(k) + clock.width ? 10.f : 0.f);
		if (f == clock.edge(k) - 1)
			before = seq->outputs[cvOut].getVoltage();
		if (f >= clock.edge(k) && f <= clock.edge(k) + kPatternLead + 60)
			seen.push_back(seq->outputs[cvOut].getVoltage());
	});
	const float after = seen.back();
	bool through = false;
	for (float v : seen)
		through = through || (v != before && v != after);
	CHECK(before != after && !through, "PILOT %s %.0f Hz period %d: GO TOP with the top scene sent on its clock: %g -> %g through another scene",
		base.controller, base.sr, base.period, before, after);
}

// ---- the controllers' lights: waiting red only, sent green only ----

static void testLights(const Run &base) {
	Run r = base;
	r.k = 3;
	r.to = 2;
	r.clocks = 5;
	bool pendingOk = false, sentOk = false, beforeOk = false;
	runRig(r, [&](Rig &, Controller &, engine::Module *&, int &) {
	}, [&](Rig &rig, Controller &c, engine::Module *, int64_t f, int last, const Clock &clock) {
		const int64_t press = clock.edge(r.k) - r.period / 2;
		if (f == press - 1)
			beforeOk = c.green(0) == 1.f && c.red(0) == 0.f && c.red(2) == 0.f && c.green(2) == 0.f;
		if (f == clock.edge(r.k) - 1)
			pendingOk = c.red(2) == 1.f && c.green(2) == 0.f && c.green(0) == 1.f;
		if (f == clock.edge(r.k) + 40)
			sentOk = c.green(2) == 1.f && c.red(2) == 0.f && c.green(0) == 0.f && c.red(0) == 0.f
				&& std::fabs(c.m->outputs[c.patternOut].getVoltage() - (0.625f * 2 + 0.3f)) < 1e-5f;
	});
	CHECK(beforeOk, "%s: the playing slot not green alone before the press", base.controller);
	CHECK(pendingOk, "%s: the waiting slot not red alone (the playing one green) before the measure", base.controller);
	CHECK(sentOk, "%s: the sent slot not green alone after the measure", base.controller);
}

// A HUITRE or SAISON state as 2.7.13 saved it (built here, not read from a file; HUITRE's PTN knobs were 1.25 V apart
// then) loads with its gate mode and its pattern, and that slot's saved PTN, CV1 and CV2 reach the outputs: the shared
// module (src/PatternLauncher.hpp) keeps the parameter ids and the saved keys.
static void testOldPatch(const char *slug, int slots) {
	Rig rig(48000.f);
	engine::Module *m = rig.add(slug);
	json_t *params = json_array();
	for (int i = 0; i < 4 * slots + 1; i++) {
		float v = 0.f;
		if (i >= slots && i < 2 * slots)
			v = (i - slots) * 10.f / 8.f;   // 2.7.13 HUITRE's PTN defaults
		else if (i >= 2 * slots && i < 4 * slots)
			v = 0.1f * (i % slots) + (i < 3 * slots ? 1.f : 2.f);
		json_t *pj = json_object();
		json_object_set_new(pj, "value", json_real(v));
		json_object_set_new(pj, "id", json_integer(i));
		json_array_append_new(params, pj);
	}
	json_t *root = json_object();
	json_object_set_new(root, "id", json_integer(m->id));
	json_object_set_new(root, "plugin", json_string("Bidoo"));
	json_object_set_new(root, "model", json_string(slug));
	json_object_set_new(root, "version", json_string("2.7.13"));
	json_object_set_new(root, "params", params);
	json_t *data = json_object();
	json_object_set_new(data, "panelTheme", json_integer(5));
	json_object_set_new(data, "mode", json_true());
	json_object_set_new(data, "currentPattern", json_integer(5));
	json_object_set_new(root, "data", data);
	m->fromJson(root);
	json_decref(root);
	for (int f = 0; f < 32; f++)
		rig.step();
	const float ptn = m->outputs[findOutput(m, "Pattern CV (0.625 V per pattern)")].getVoltage();
	const float cv1 = m->outputs[findOutput(m, "CV 1")].getVoltage();
	const float cv2 = m->outputs[findOutput(m, "CV 2")].getVoltage();
	CHECK(std::fabs(ptn - 6.25f) < 1e-5f, "%s old patch: PTN out %.4f, not slot 6's saved 6.25 V", slug, ptn);
	CHECK(std::fabs(cv1 - 1.5f) < 1e-5f && std::fabs(cv2 - 2.5f) < 1e-5f, "%s old patch: CV outs %.4f %.4f, not slot 6's saved 1.5 / 2.5 V", slug, cv1, cv2);
	for (int n = 0; n < slots; n++) {
		const float g = m->outputs[findOutput(m, "Pattern " + std::to_string(n + 1) + " trigger (or gate)")].getVoltage();
		CHECK(g == (n == 5 ? 10.f : 0.f), "%s old patch: gate %d at %.1f V (gate mode, slot 6 saved)", slug, n + 1, g);
	}
}

int main(int argc, char **argv) {
	if (argc < 3) {
		std::printf("usage: pattern_sync_test <user folder> <presets folder> [quick]\n");
		return 2;
	}
	presetDir = argv[2];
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
	if (!plugin::getPlugin("Bidoo")) {
		std::printf("Bidoo not loaded from %s\n", argv[1]);
		return 2;
	}
	const bool quick = argc > 3;
	for (float sr : {44100.f, 48000.f, 96000.f}) {
		for (int period : {(int)(sr / 8), 600, 150}) {
			for (int ci = 0; ci < 2; ci++) {
				if (quick && (sr != 48000.f || period != 600 || ci))
					continue;
				Run base {sr, period, 0, 2, ctl(ci), 20};
				std::printf("%.0f Hz, clock every %d frames, %s\n", sr, period, base.controller);
				std::fflush(stdout);
				testLights(base);
				testZou("ZOUMAI", base, 1, 4);
				testZou("ENCORE", base, 32, 2);
				testMetro("dTrOY", base);
				testMetro("bordL", base);
				testRateau(base);
				testRegistre(base);
				testPilot(base);
			}
		}
	}
	testOldPatch("HUITre", 8);
	testOldPatch("SAISON", 16);
	std::printf("%d checks, %d failures\n", checks, failures);
	std::fflush(stdout);
	std::_Exit(failures ? 1 : 0);
}
